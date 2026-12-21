#include "video_decoder.h"

#include <unistd.h>

#include "common.h"

#include <media/NdkMediaFormat.h>

#include <cstring>
#include <vector>

namespace fvr {

namespace {

// Splits an Annex-B access unit and returns just the VPS/SPS/PPS NAL units
// (with their start codes), which MediaCodec wants as "csd-0".
std::vector<uint8_t> ExtractParameterSets(const std::vector<uint8_t>& au)
{
    std::vector<uint8_t> out;
    const size_t n = au.size();
    size_t i = 0;
    auto findStart = [&](size_t from, size_t* codeLen) -> size_t {
        for (size_t k = from; k + 3 <= n; ++k) {
            if (au[k] == 0 && au[k + 1] == 0) {
                if (au[k + 2] == 1) { *codeLen = 3; return k; }
                if (k + 4 <= n && au[k + 2] == 0 && au[k + 3] == 1) { *codeLen = 4; return k; }
            }
        }
        return n;
    };
    size_t codeLen = 0;
    i = findStart(0, &codeLen);
    while (i < n) {
        const size_t body = i + codeLen;
        size_t nextLen = 0;
        const size_t next = findStart(body, &nextLen);
        if (body < n) {
            const int type = (au[body] >> 1) & 0x3F;
            if (type == 32 || type == 33 || type == 34) // VPS, SPS, PPS
                out.insert(out.end(), au.begin() + static_cast<ptrdiff_t>(i), au.begin() + static_cast<ptrdiff_t>(next));
        }
        i = next;
        codeLen = nextLen;
    }
    return out;
}

} // namespace

bool VideoDecoder::Start(uint32_t width, uint32_t height, std::function<void()> requestKeyframe)
{
    m_width = width;
    m_height = height;
    {
        std::lock_guard l(m_mutex); // (Submit calls it from the network thread)
        m_requestKeyframe = std::move(requestKeyframe);
        m_needKeyframe = false;
    }

    media_status_t st = AImageReader_newWithUsage(static_cast<int32_t>(width), static_cast<int32_t>(height),
        AIMAGE_FORMAT_PRIVATE, AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE, 6, &m_reader); // 3 held + room to acquire
    if (st != AMEDIA_OK) {
        LOGE("AImageReader_newWithUsage failed (%d)", st);
        m_reader = nullptr;
        return false;
    }
    AImageReader_getWindow(m_reader, &m_window);

    m_statsStartUs = NowUs();
    m_running = true;
    m_thread = std::thread(&VideoDecoder::ThreadMain, this);
    LOGI("decoder ready for %ux%u (waiting for keyframe)", width, height);
    return true;
}

void VideoDecoder::Stop()
{
    m_running = false;
    m_cv.notify_all();
    if (m_thread.joinable())
        m_thread.join();
    ReleaseCodec();
    for (AImage* held : m_heldImages)
        AImage_delete(held);
    m_heldImages.clear();
    if (m_reader) {
        AImageReader_delete(m_reader);
        m_reader = nullptr;
        m_window = nullptr;
    }
    std::lock_guard l(m_mutex);
    m_queue.clear();
}

void VideoDecoder::ReleaseCodec()
{
    if (m_codec) {
        AMediaCodec_stop(m_codec);
        AMediaCodec_delete(m_codec);
        m_codec = nullptr;
    }
}

void VideoDecoder::Submit(ReceivedFrame&& frame)
{
    {
        std::lock_guard l(m_mutex);
        // If decoding falls far behind, start over at the next keyframe instead of
        // building a backlog that would show up as lag.
        if (m_queue.size() > 6) {
            m_queue.clear();
            m_needKeyframe = true; // (the next P-frames would decode without the frames they build on)
            if (!frame.keyframe) {
                if (m_requestKeyframe)
                    m_requestKeyframe();
                return;
            }
        }
        m_queue.push_back(std::move(frame));
    }
    m_cv.notify_one();
}

bool VideoDecoder::ConfigureFromKeyframe(const ReceivedFrame& keyframe)
{
    const std::vector<uint8_t> csd = ExtractParameterSets(keyframe.data);
    if (csd.empty()) {
        LOGW("keyframe without parameter sets; waiting for another");
        return false;
    }

    m_codec = AMediaCodec_createDecoderByType("video/hevc");
    if (!m_codec) {
        LOGE("no HEVC decoder on this device");
        return false;
    }
    AMediaFormat* fmt = AMediaFormat_new();
    AMediaFormat_setString(fmt, AMEDIAFORMAT_KEY_MIME, "video/hevc");
    AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_WIDTH, static_cast<int32_t>(m_width));
    AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_HEIGHT, static_cast<int32_t>(m_height));
    AMediaFormat_setBuffer(fmt, "csd-0", csd.data(), csd.size());
    // Output each picture as soon as it's decoded instead of buffering for smoothness.
    AMediaFormat_setInt32(fmt, "low-latency", 1);
    AMediaFormat_setInt32(fmt, "vendor.qti-ext-dec-low-latency.enable", 1); // Qualcomm (Quest's chip)
    AMediaFormat_setInt32(fmt, "priority", 0);                              // realtime
    AMediaFormat_setInt32(fmt, "operating-rate", 120);

    media_status_t st = AMediaCodec_configure(m_codec, fmt, m_window, nullptr, 0);
    AMediaFormat_delete(fmt);
    if (st != AMEDIA_OK || AMediaCodec_start(m_codec) != AMEDIA_OK) {
        LOGE("decoder configure/start failed (%d)", st);
        ReleaseCodec();
        return false;
    }
    m_csd = csd;
    LOGI("HEVC decoder started (%zu bytes of parameter sets)", csd.size());
    return true;
}

void VideoDecoder::ThreadMain()
{
    uint64_t lastBusyUs = NowUs(); // a frame fed or a picture out: past ~0.5 s of neither, it waits longer
    while (m_running) {
        // Feed one waiting frame if the decoder has room.
        bool fed = false;
        ReceivedFrame frame;
        bool haveFrame = false;
        {
            std::lock_guard l(m_mutex);
            if (!m_queue.empty()) {
                if ((!m_codec || m_needKeyframe) && !m_queue.front().keyframe) {
                    // Can't start (or go on after a gap) mid-stream. Ask: the PC sends keyframes only when asked,
                    // and a keyframe lost before the decoder started would otherwise never come.
                    m_queue.pop_front();
                    if (m_requestKeyframe)
                        m_requestKeyframe(); // (at most every 100 ms: NetClient)
                } else {
                    if (m_queue.front().keyframe)
                        m_needKeyframe = false;
                    frame = std::move(m_queue.front());
                    m_queue.pop_front();
                    haveFrame = true;
                }
            }
        }
        // New parameter sets (the PC restarted its encoder or the stream was re-set up):
        // start a fresh decoder rather than feeding a codec configured for the old ones.
        if (haveFrame && m_codec && frame.keyframe) {
            const std::vector<uint8_t> csd = ExtractParameterSets(frame.data);
            if (!csd.empty() && csd != m_csd) {
                LOGI("parameter sets changed (%zu -> %zu bytes): rebuilding the decoder", m_csd.size(), csd.size());
                ReleaseCodec();
            }
        }
        if (haveFrame && !m_codec && !ConfigureFromKeyframe(frame)) {
            if (m_requestKeyframe)
                m_requestKeyframe();
            haveFrame = false;
        }
        if (haveFrame && m_codec) {
            const ssize_t idx = AMediaCodec_dequeueInputBuffer(m_codec, 5000);
            if (idx >= 0) {
                size_t cap = 0;
                uint8_t* buf = AMediaCodec_getInputBuffer(m_codec, static_cast<size_t>(idx), &cap);
                if (buf && cap >= frame.data.size()) {
                    std::memcpy(buf, frame.data.data(), frame.data.size());
                    {
                        std::lock_guard l(m_metaMutex);
                        const int slot = frame.frameIndex % kMetaRing;
                        m_metaIndex[slot] = frame.frameIndex;
                        m_metaTracking[slot] = frame.trackingTimeUs;
                        std::memcpy(m_metaFovea[slot], frame.foveaCenter, sizeof(m_metaFovea[slot]));
                        m_submitTimeUs[slot] = NowUs();
                    }
                    // Presentation timestamp = frame index, read back from the AImage.
                    AMediaCodec_queueInputBuffer(m_codec, static_cast<size_t>(idx), 0, frame.data.size(),
                        static_cast<uint64_t>(frame.frameIndex), 0);
                    fed = true;
                } else {
                    LOGW("decoder input buffer too small (%zu < %zu)", cap, frame.data.size());
                    AMediaCodec_queueInputBuffer(m_codec, static_cast<size_t>(idx), 0, 0, 0, 0);
                    std::lock_guard l(m_mutex);
                    m_needKeyframe = true; // (that frame is missing now)
                }
            } else if (idx <= AMEDIA_ERROR_BASE) {
                // The codec is broken (reclaimed in the background, mediaserver restarted, a fatal stream error):
                // it would fail at once forever. Start again at the next keyframe with a new one.
                LOGW("decoder failed (%zd): starting it again at the next keyframe", idx);
                ReleaseCodec();
                std::lock_guard l(m_mutex);
                m_queue.clear();
                if (m_requestKeyframe)
                    m_requestKeyframe();
            } else {
                // Decoder full: put the frame back and try again after draining output.
                std::lock_guard l(m_mutex);
                m_queue.push_front(std::move(frame));
            }
        }

        // Drain decoded pictures into the image reader.
        bool drained = false;
        if (m_codec) {
            AMediaCodecBufferInfo info;
            const bool idle = NowUs() - lastBusyUs > 500000;
            const ssize_t out = AMediaCodec_dequeueOutputBuffer(m_codec, &info, fed || idle ? 0 : 2000);
            if (out >= 0) {
                const uint32_t index = static_cast<uint32_t>(info.presentationTimeUs);
                {
                    std::lock_guard l(m_metaMutex);
                    const int slot = index % kMetaRing;
                    if (m_metaIndex[slot] == index) {
                        const uint64_t us = NowUs() - m_submitTimeUs[slot];
                        m_decodeLatencyUsTotal += us;
                        const float ms = us / 1000.0f, prev = m_decodeMsAvg.load();
                        m_decodeMsAvg = prev <= 0 ? ms : prev * 0.95f + ms * 0.05f;
                    }
                }
                ++m_decoded;
                AMediaCodec_releaseOutputBuffer(m_codec, static_cast<size_t>(out), true);
                drained = true;
            } else if (out == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
                AMediaFormat* f = AMediaCodec_getOutputFormat(m_codec);
                LOGI("decoder output format: %s", AMediaFormat_toString(f));
                AMediaFormat_delete(f);
            } else if (out <= AMEDIA_ERROR_BASE) { // (see the input side)
                LOGW("decoder output failed (%zd): starting it again at the next keyframe", out);
                ReleaseCodec();
                std::lock_guard l(m_mutex);
                m_queue.clear();
                if (m_requestKeyframe)
                    m_requestKeyframe();
            }
        }

        const uint64_t now = NowUs();
        if (now - m_statsStartUs > 5000000) {
            const double s = (now - m_statsStartUs) / 1e6;
            LOGV("decode: %.1f fps, %.2f ms submit->decoded", m_decoded / s,
                m_decoded ? m_decodeLatencyUsTotal / 1000.0 / m_decoded : 0.0);
            m_statsStartUs = now;
            m_decoded = 0;
            m_decodeLatencyUsTotal = 0;
        }

        if (fed || drained) {
            lastBusyUs = now;
        } else {
            // No video (no PC, paused, in the background): ~330 wake-ups a second kept a core from sleeping.
            // A new frame still wakes it at once (Submit notifies).
            const bool idle = now - lastBusyUs > 500000;
            std::unique_lock l(m_mutex);
            m_cv.wait_for(l, std::chrono::milliseconds(idle ? 50 : 1), [&] { return !m_queue.empty() || !m_running; });
        }
    }
}

void VideoDecoder::SetDrawFence(int fd)
{
    if (m_drawFence >= 0)
        close(m_drawFence);
    m_drawFence = fd;
}

bool VideoDecoder::AcquireLatest(Image* out)
{
    if (!m_reader)
        return false;
    AImage* image = nullptr;
    int acquireFence = -1;
    if (m_fences) {
        if (AImageReader_acquireLatestImageAsync(m_reader, &image, &acquireFence) != AMEDIA_OK || !image)
            return false;
    } else if (AImageReader_acquireLatestImage(m_reader, &image) != AMEDIA_OK || !image) {
        return false;
    }

    AHardwareBuffer* buffer = nullptr;
    int64_t timestampNs = 0;
    AImage_getHardwareBuffer(image, &buffer);
    AImage_getTimestamp(image, &timestampNs);
    if (!buffer) {
        if (acquireFence >= 0)
            close(acquireFence);
        AImage_delete(image);
        return false;
    }

    // Hand back older pictures (see m_heldImages): at once, or with fences, once the GPU has
    // finished the last frame drawn (the last one that could have read them).
    m_heldImages.push_back(image);
    while (static_cast<int>(m_heldImages.size()) > m_hold) {
        if (m_fences && m_drawFence >= 0)
            AImage_deleteAsync(m_heldImages.front(), dup(m_drawFence));
        else
            AImage_delete(m_heldImages.front());
        m_heldImages.pop_front();
    }
    out->acquireFence = acquireFence;

    out->buffer = buffer;
    out->frameIndex = static_cast<uint32_t>(timestampNs / 1000); // pts (= frame index) in microseconds
    {
        std::lock_guard l(m_metaMutex);
        const int slot = out->frameIndex % kMetaRing;
        const bool known = m_metaIndex[slot] == out->frameIndex;
        out->trackingTimeUs = known ? m_metaTracking[slot] : 0;
        if (known)
            std::memcpy(out->foveaCenter, m_metaFovea[slot], sizeof(out->foveaCenter));
        else
            std::memset(out->foveaCenter, 0, sizeof(out->foveaCenter));
    }
    return true;
}

} // namespace fvr
