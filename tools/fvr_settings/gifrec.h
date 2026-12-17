#pragma once

// Recording a GIF of what the viewfinder frames (see photo.h): Grabber cuts the frame out of
// SteamVR's mirror images on the GPU, already at the GIF's size, and reads it back a few loops
// later without waiting; Clip turns each picture into a GIF frame (its own 256 colors, LZW) on a
// thread of its own while the recording runs, so stopping is instant and memory stays small.

#include <d3d11.h>
#include <wrl/client.h>

#include <array>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace gifrec {

struct Frame
{
    int startCs = 0;                     // when it shows, hundredths of a second from the start
    std::array<uint32_t, 256> palette{}; // RGBA
    std::vector<uint8_t> index;          // width * height
    std::string lzw;                     // the same as the GIF's image data
};

class Clip
{
public:
    // `done` gets the whole GIF file's bytes once it's finished ("" if there was nothing in it),
    // on the clip's thread; never after Cancel.
    // `maxBytes`: a file bigger than this is made again smaller (0: never).
    static std::shared_ptr<Clip> Start(int w, int h, std::function<void(const std::string&)> done, size_t maxBytes = kDefaultMaxBytes);
    static constexpr size_t kDefaultMaxBytes = 9500u * 1024; // (Discord's free uploads stop at 10 MB)
    void Push(std::vector<uint32_t> rgba, int startCs);
    void Finish(int endCs);
    void Cancel();

    // (as recorded; the file may be smaller, see kMaxBytes)
    int Width() const { return m_w; }
    int Height() const { return m_h; }
    int LengthCs() const; // 0 until Finish
    // The frame showing `cs` after the start (round and round once finished), null if none is ready.
    std::shared_ptr<const Frame> At(int cs) const;

private:
    void Run();
    std::string File() const;
    void ShrinkTo(size_t bytes); // redoes every frame smaller, so the file comes out about that big
    int m_w = 0, m_h = 0;
    mutable std::mutex m_lock;
    std::condition_variable m_wake;
    struct Raw { std::vector<uint32_t> rgba; int startCs; };
    std::deque<Raw> m_queue;
    std::vector<std::shared_ptr<const Frame>> m_frames;
    int m_endCs = 0;
    bool m_ended = false, m_cancelled = false;
    std::string m_small; // the smaller file (ShrinkTo)
    std::function<void(const std::string&)> m_done;
    size_t m_maxBytes = kDefaultMaxBytes;
};

// Where the frame is, and how each eye sees it. The frame is fixed to the head here (like the
// outline), so the eyes' places are just their offsets from it.
struct View
{
    float x0 = 0, x1 = 0, y0 = 0, y1 = 0, depth = 1; // tangents from the head (x right, y up), metres ahead
    ID3D11ShaderResourceView* eye[2] = {};           // either may be missing
    float toEye[2][3][4] = {};                       // head -> eye
    float proj[2][4] = {};                           // OpenVR's raw left, right, top, bottom
};

class Grabber
{
public:
    bool Init(ID3D11Device* device);
    bool Start(ID3D11Device* device, const View& v, int w, int h);
    bool Grab(ID3D11DeviceContext* ctx, const View& v, int startCs); // false: all its buffers are still busy
    // A picture that has arrived (never waits).
    bool Poll(ID3D11DeviceContext* ctx, std::vector<uint32_t>* rgba, int* startCs);
    void Stop();

private:
    Microsoft::WRL::ComPtr<ID3D11VertexShader> m_vs;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> m_ps;
    Microsoft::WRL::ComPtr<ID3D11Buffer> m_cb;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> m_sampler;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_target, m_read[3];
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> m_rtv;
    int m_w = 0, m_h = 0;
    int m_time[3] = {};
    unsigned m_put = 0, m_got = 0; // pictures sent / read (m_read is used round and round)
};

// For a caption (caption.cpp): one GIF picture, `rgba` under a bar (0 white .. 255 ink, w * barH), as
// its 256 colors and image data. The bar has colors of its own, so it's clean white.
std::string EncodeUnderBar(const std::vector<uint32_t>& rgba, int w, int h, const std::vector<uint8_t>& bar, int barH);

// GIF image data (its code size and blocks) for pixels of up to 256 colors.
std::string Pack(const std::vector<uint8_t>& px);

} // namespace gifrec
