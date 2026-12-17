#pragma once

// Plays the stems of one song (drums, bass, vocals... as separate files) in step with each other, each
// with its own volume that fades to where it's told: what add-ons get as stems.* (addons/README.md).
// Heard by you only (the Windows default output, like everything else on the PC). One thread per
// player; it sleeps, with the song held where it was, while every stem is silent.

#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace stems {

struct Stem
{
    std::string id;             // the add-on's name for it ("drums")
    std::filesystem::path path;
};

// The sound file in `folder` for each (id, word): the one whose name has the word nearest its end
// ("Song - Bass.wav"), so a song title with the word in it doesn't confuse it. Missing ones are left out.
std::vector<Stem> Find(const std::filesystem::path& folder, const std::vector<std::pair<std::string, std::string>>& words);

// The decoding and mixing, without a device: stereo float at the first file's rate, looping when the
// longest stem ends.
class Mixer
{
public:
    Mixer();
    ~Mixer();
    bool Open(const std::vector<Stem>& stems); // false: none could be opened
    int Rate() const { return m_rate; }
    void SetMix(const std::map<std::string, float>& gains, float fadeSec); // (not listed = silent)
    bool Silent() const; // every stem is at 0 and staying there
    void Seek(double seconds); // all of them, to there in the song
    void SetLoop(bool loop) { m_loop = loop; } // false: silent once the longest one ends
    bool Mix(float* out, int frames); // false: nothing left to play (unreadable files)

private:
    struct Track;
    std::vector<std::unique_ptr<Track>> m_tracks;
    std::vector<float> m_part;
    int m_rate = 0;
    bool m_loop = true;
};

// How long a sound file is, in seconds (0 = it can't be opened).
double Length(const std::filesystem::path& file);

class Player
{
public:
    // `problem` is called on the player's thread. loop = false: the song plays once.
    explicit Player(std::function<void(const std::string&)> problem, bool loop = true);
    ~Player();
    void Load(std::vector<Stem> stems);
    void SetMix(std::map<std::string, float> gains, float fadeSec);
    void Restart(); // the song from its beginning
    void Play(std::map<std::string, float> gains, double from, float fadeSec); // from `from` seconds in

private:
    void Run();

    std::function<void(const std::string&)> m_problem;
    std::mutex m_mutex;
    std::condition_variable m_cv;
    bool m_stop = false, m_loadNew = false, m_mixNew = false, m_restart = false;
    std::vector<Stem> m_stems;
    std::map<std::string, float> m_gains;
    float m_fade = 1;
    double m_from = 0;
    const bool m_loop;
    std::thread m_thread;
};

} // namespace stems
