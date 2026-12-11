#include "audio.h"

#include "common.h"

#include <android_native_app_glue.h>
#include <jni.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace fvr {

namespace {
constexpr double kTargetSeconds = 0.04; // buffered before (re)starting playback
constexpr double kMaxSeconds = 0.07;    // above this, drop back to the target (keeps sound in sync with video)
constexpr uint32_t kMicFramesPerPacket = 480; // 10 ms mono at 48 kHz = 960 bytes
}

// ---------------------------------------------------------------- playback

bool AudioPlayer::Open(uint32_t rate)
{
    AAudioStreamBuilder* b = nullptr;
    if (AAudio_createStreamBuilder(&b) != AAUDIO_OK)
        return false;
    AAudioStreamBuilder_setDirection(b, AAUDIO_DIRECTION_OUTPUT);
    AAudioStreamBuilder_setSampleRate(b, static_cast<int32_t>(rate));
    AAudioStreamBuilder_setChannelCount(b, 2);
    AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_I16);
    AAudioStreamBuilder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    AAudioStreamBuilder_setUsage(b, AAUDIO_USAGE_GAME);
    AAudioStreamBuilder_setDataCallback(b, &AudioPlayer::OnData, this);
    AAudioStreamBuilder_setErrorCallback(b, &AudioPlayer::OnError, this);
    AAudioStream* s = nullptr;
    const aaudio_result_t r = AAudioStreamBuilder_openStream(b, &s);
    AAudioStreamBuilder_delete(b);
    if (r != AAUDIO_OK) {
        LOGE("audio output open failed: %s", AAudio_convertResultToText(r));
        return false;
    }
    m_stream = s;
    m_rate = rate;
    m_ring.assign(static_cast<size_t>(rate) / 2 * 2, 0); // 0.5 s stereo
    m_read = m_fill = 0;
    m_primed = false;
    AAudioStream_requestStart(s);
    LOGI("audio output: %u Hz stereo, %d frames per burst", rate, AAudioStream_getFramesPerBurst(s));
    return true;
}

void AudioPlayer::Stop()
{
    std::lock_guard l(m_mutex);
    if (m_stream) {
        AAudioStream_requestStop(m_stream);
        AAudioStream_close(m_stream);
        m_stream = nullptr;
    }
    m_rate = 0;
}

void AudioPlayer::Push(const proto::AudioPacketHeader& h, const int16_t* samples)
{
    if (h.channels != 2 || h.frames == 0 || h.sampleRate < 8000)
        return;
    if (m_needsReopen.exchange(false))
        Stop(); // the output device changed (e.g. headphones plugged in): reopen below

    std::lock_guard l(m_mutex);
    if (!m_stream || m_rate != h.sampleRate) {
        if (m_stream) {
            AAudioStream_requestStop(m_stream);
            AAudioStream_close(m_stream);
            m_stream = nullptr;
        }
        if (!Open(h.sampleRate))
            return;
    }

    if (m_packets > 0 && h.sequence != m_nextSequence)
        m_lost += h.sequence - m_nextSequence;
    m_nextSequence = h.sequence + 1;
    ++m_packets;

    const size_t capFrames = m_ring.size() / 2;
    for (uint32_t i = 0; i < h.frames; ++i) {
        if (m_fill == capFrames) {
            m_read = (m_read + 1) % capFrames;
            --m_fill;
        }
        const size_t w = (m_read + m_fill) % capFrames;
        m_ring[w * 2] = samples[i * 2];
        m_ring[w * 2 + 1] = samples[i * 2 + 1];
        ++m_fill;
    }
    const size_t maxFrames = static_cast<size_t>(kMaxSeconds * m_rate);
    if (m_fill > maxFrames) {
        const size_t target = static_cast<size_t>(kTargetSeconds * m_rate);
        m_read = (m_read + (m_fill - target)) % capFrames;
        m_fill = target;
    }
}

aaudio_data_callback_result_t AudioPlayer::OnData(AAudioStream*, void* selfPtr, void* data, int32_t frames)
{
    auto* self = static_cast<AudioPlayer*>(selfPtr);
    auto* out = static_cast<int16_t*>(data);
    std::memset(out, 0, static_cast<size_t>(frames) * 4);

    // Never block the audio thread: if the network thread holds the lock, play silence.
    std::unique_lock l(self->m_mutex, std::try_to_lock);
    if (!l.owns_lock() || self->m_ring.empty())
        return AAUDIO_CALLBACK_RESULT_CONTINUE;

    const size_t capFrames = self->m_ring.size() / 2;
    if (!self->m_primed && self->m_fill >= static_cast<size_t>(kTargetSeconds * self->m_rate))
        self->m_primed = true;
    if (!self->m_primed)
        return AAUDIO_CALLBACK_RESULT_CONTINUE;

    for (int32_t i = 0; i < frames; ++i) {
        if (self->m_fill == 0) {
            self->m_primed = false; // ran dry: rebuffer before continuing
            ++self->m_underruns;
            break;
        }
        out[i * 2] = self->m_ring[self->m_read * 2];
        out[i * 2 + 1] = self->m_ring[self->m_read * 2 + 1];
        self->m_read = (self->m_read + 1) % capFrames;
        --self->m_fill;
    }
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

void AudioPlayer::OnError(AAudioStream*, void* selfPtr, aaudio_result_t error)
{
    LOGW("audio output error: %s", AAudio_convertResultToText(error));
    static_cast<AudioPlayer*>(selfPtr)->m_needsReopen = true;
}

void AudioPlayer::LogStats()
{
    std::lock_guard l(m_mutex);
    if (m_packets == 0)
        return;
    // To the PC's log only when sound broke up (lost packets / underruns = crackle); else logcat only.
    if (m_lost || m_underruns)
        LOGW("audio: %u packets, %u lost, %u underruns, buffered %.0f ms", m_packets, m_lost, m_underruns,
            m_rate ? m_fill * 1000.0 / m_rate : 0.0);
    else
        LOGV("audio: %u packets, %u lost, %u underruns, buffered %.0f ms", m_packets, m_lost, m_underruns,
            m_rate ? m_fill * 1000.0 / m_rate : 0.0);
    m_packets = m_lost = m_underruns = 0;
}

// ---------------------------------------------------------------- microphone

bool MicRecorder::Start(Sender send)
{
    m_send = std::move(send);
    AAudioStreamBuilder* b = nullptr;
    if (AAudio_createStreamBuilder(&b) != AAUDIO_OK)
        return false;
    AAudioStreamBuilder_setDirection(b, AAUDIO_DIRECTION_INPUT);
    AAudioStreamBuilder_setSampleRate(b, static_cast<int32_t>(proto::kAudioRate));
    AAudioStreamBuilder_setChannelCount(b, 1);
    AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_I16);
    AAudioStreamBuilder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    // Voice preset turns on the headset's echo cancellation, so game sound from its own
    // speakers doesn't get sent back into voice chat.
    AAudioStreamBuilder_setInputPreset(b, AAUDIO_INPUT_PRESET_VOICE_COMMUNICATION);
    AAudioStreamBuilder_setDataCallback(b, &MicRecorder::OnData, this);
    AAudioStreamBuilder_setErrorCallback(b, &MicRecorder::OnError, this);
    AAudioStream* s = nullptr;
    const aaudio_result_t r = AAudioStreamBuilder_openStream(b, &s);
    AAudioStreamBuilder_delete(b);
    if (r != AAUDIO_OK) {
        LOGE("microphone open failed: %s", AAudio_convertResultToText(r));
        return false;
    }
    m_failed = false;
    m_lastDataUs = NowUs();
    m_stream = s;
    m_rate = static_cast<uint32_t>(AAudioStream_getSampleRate(s));
    m_pending.clear();
    m_pending.reserve(kMicFramesPerPacket);
    AAudioStream_requestStart(s);
    LOGI("microphone: %u Hz mono", m_rate);
    return true;
}

void MicRecorder::Stop()
{
    if (m_stream) {
        AAudioStream_requestStop(m_stream);
        AAudioStream_close(m_stream);
        m_stream = nullptr;
    }
}

void MicRecorder::OnError(AAudioStream*, void* selfPtr, aaudio_result_t error)
{
    LOGW("microphone error: %s", AAudio_convertResultToText(error));
    static_cast<MicRecorder*>(selfPtr)->m_failed = true;
}

bool MicRecorder::Stalled() const
{
    return m_stream && (m_failed.load() || NowUs() - m_lastDataUs.load() > 2000000);
}

aaudio_data_callback_result_t MicRecorder::OnData(AAudioStream*, void* selfPtr, void* data, int32_t frames)
{
    auto* self = static_cast<MicRecorder*>(selfPtr);
    self->m_lastDataUs = NowUs();
    const auto* in = static_cast<const int16_t*>(data);
    uint8_t packet[sizeof(proto::AudioPacketHeader) + kMicFramesPerPacket * sizeof(int16_t)];
    uint64_t sum = 0, loud = 0;
    uint32_t peak = 0, clipped = 0;
    for (int32_t i = 0; i < frames; ++i) {
        const uint32_t a = static_cast<uint32_t>(std::abs(static_cast<int32_t>(in[i])));
        sum += static_cast<uint64_t>(a) * a;
        peak = std::max(peak, a);
        clipped += a >= 32000;
        loud += a >= 1036; // -30 dBFS
    }
    self->m_sumSquares += sum;
    self->m_samples += static_cast<uint64_t>(frames);
    self->m_clipped += clipped;
    self->m_loudSamples += loud;
    uint32_t prev = self->m_peak.load();
    while (peak > prev && !self->m_peak.compare_exchange_weak(prev, peak)) {
    }

    for (int32_t i = 0; i < frames; ++i) {
        self->m_pending.push_back(in[i]);
        if (self->m_pending.size() == kMicFramesPerPacket) {
            proto::AudioPacketHeader h{};
            h.type = static_cast<uint8_t>(proto::StreamType::Mic);
            h.channels = 1;
            h.frames = static_cast<uint16_t>(kMicFramesPerPacket);
            h.sequence = self->m_sequence++;
            h.sampleRate = self->m_rate;
            std::memcpy(packet, &h, sizeof(h));
            std::memcpy(packet + sizeof(h), self->m_pending.data(), kMicFramesPerPacket * sizeof(int16_t));
            if (self->m_send)
                self->m_send(packet, sizeof(packet));
            self->m_pending.clear();
        }
    }
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

void MicRecorder::LogLevels()
{
    const uint64_t n = m_samples.exchange(0);
    const uint64_t sum = m_sumSquares.exchange(0);
    const uint32_t peak = m_peak.exchange(0);
    const uint32_t clipped = m_clipped.exchange(0);
    const uint64_t loud = m_loudSamples.exchange(0);
    if (n == 0)
        return;
    auto dbfs = [](double v) { return v > 0.0 ? 20.0 * std::log10(v / 32768.0) : -120.0; };
    LOGV("mic level: average %.1f dBFS, peak %.1f dBFS, clipped %u samples, speech-level %.0f%% of the time",
        dbfs(std::sqrt(static_cast<double>(sum) / n)), dbfs(peak), clipped, 100.0 * loud / n);
}

// ---------------------------------------------------------------- permissions

namespace {
JNIEnv* Env(android_app* app)
{
    JNIEnv* env = nullptr;
    app->activity->vm->AttachCurrentThread(&env, nullptr); // no-op if already attached
    return env;
}
}

bool HasPermission(android_app* app, const char* permission)
{
    JNIEnv* env = Env(app);
    jobject activity = app->activity->clazz;
    jclass cls = env->GetObjectClass(activity);
    jmethodID check = env->GetMethodID(cls, "checkSelfPermission", "(Ljava/lang/String;)I");
    jstring p = env->NewStringUTF(permission);
    const jint result = env->CallIntMethod(activity, check, p);
    env->DeleteLocalRef(p);
    env->DeleteLocalRef(cls);
    return result == 0; // PackageManager.PERMISSION_GRANTED
}

bool ReadBattery(android_app* app, float* level, bool* charging)
{
    JNIEnv* env = Env(app);
    jobject activity = app->activity->clazz;
    // registerReceiver(null, new IntentFilter(ACTION_BATTERY_CHANGED)) returns the last
    // battery broadcast without registering anything.
    jclass filterCls = env->FindClass("android/content/IntentFilter");
    jmethodID filterCtor = env->GetMethodID(filterCls, "<init>", "(Ljava/lang/String;)V");
    jstring action = env->NewStringUTF("android.intent.action.BATTERY_CHANGED");
    jobject filter = env->NewObject(filterCls, filterCtor, action);
    jclass cls = env->GetObjectClass(activity);
    jmethodID reg = env->GetMethodID(cls, "registerReceiver",
        "(Landroid/content/BroadcastReceiver;Landroid/content/IntentFilter;)Landroid/content/Intent;");
    jobject intent = env->CallObjectMethod(activity, reg, nullptr, filter);
    bool ok = false;
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
    } else if (intent) {
        jclass intentCls = env->GetObjectClass(intent);
        jmethodID getInt = env->GetMethodID(intentCls, "getIntExtra", "(Ljava/lang/String;I)I");
        auto extra = [&](const char* name, int fallback) {
            jstring n = env->NewStringUTF(name);
            const jint v = env->CallIntMethod(intent, getInt, n, fallback);
            env->DeleteLocalRef(n);
            return v;
        };
        const int lvl = extra("level", -1), scale = extra("scale", -1), plugged = extra("plugged", 0);
        if (lvl >= 0 && scale > 0) {
            *level = static_cast<float>(lvl) / scale;
            *charging = plugged != 0;
            ok = true;
        }
        env->DeleteLocalRef(intentCls);
        env->DeleteLocalRef(intent);
    }
    env->DeleteLocalRef(cls);
    env->DeleteLocalRef(filter);
    env->DeleteLocalRef(action);
    env->DeleteLocalRef(filterCls);
    return ok;
}

bool ReadWifi(android_app* app, float* linkMbps, float* frequencyMhz, float* rssiDbm)
{
    JNIEnv* env = Env(app);
    jobject activity = app->activity->clazz;
    jclass cls = env->GetObjectClass(activity);
    jmethodID getService = env->GetMethodID(cls, "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;");
    jstring name = env->NewStringUTF("wifi");
    jobject wifi = env->CallObjectMethod(activity, getService, name);
    bool ok = false;
    if (!env->ExceptionCheck() && wifi) {
        jclass wifiCls = env->GetObjectClass(wifi);
        jmethodID getInfo = env->GetMethodID(wifiCls, "getConnectionInfo", "()Landroid/net/wifi/WifiInfo;");
        jobject info = env->CallObjectMethod(wifi, getInfo);
        if (!env->ExceptionCheck() && info) {
            jclass infoCls = env->GetObjectClass(info);
            auto call = [&](const char* method) {
                jmethodID m = env->GetMethodID(infoCls, method, "()I");
                return m ? env->CallIntMethod(info, m) : 0;
            };
            *linkMbps = static_cast<float>(call("getLinkSpeed"));
            *frequencyMhz = static_cast<float>(call("getFrequency"));
            *rssiDbm = static_cast<float>(call("getRssi"));
            ok = !env->ExceptionCheck() && *linkMbps > 0;
            env->DeleteLocalRef(infoCls);
            env->DeleteLocalRef(info);
        }
        env->DeleteLocalRef(wifiCls);
        env->DeleteLocalRef(wifi);
    }
    if (env->ExceptionCheck())
        env->ExceptionClear();
    env->DeleteLocalRef(name);
    env->DeleteLocalRef(cls);
    return ok;
}

void* AcquireWifiLock(android_app* app)
{
    // WifiManager.createWifiLock(WIFI_MODE_FULL_LOW_LATENCY, tag).acquire(): while held,
    // Android keeps Wi-Fi out of power save and holds off background scans, either of which
    // can stall the link for a few hundred ms and lose a burst of video.
    JNIEnv* env = Env(app);
    jobject activity = app->activity->clazz;
    jclass cls = env->GetObjectClass(activity);
    jmethodID getService = env->GetMethodID(cls, "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;");
    jstring name = env->NewStringUTF("wifi");
    jobject wifi = env->CallObjectMethod(activity, getService, name);
    jobject global = nullptr;
    if (!env->ExceptionCheck() && wifi) {
        jclass wifiCls = env->GetObjectClass(wifi);
        jmethodID create = env->GetMethodID(wifiCls, "createWifiLock", "(ILjava/lang/String;)Landroid/net/wifi/WifiManager$WifiLock;");
        jstring tag = env->NewStringUTF("FragmentsVR streaming");
        const int kLowLatency = 4, kHighPerf = 3; // WIFI_MODE_FULL_LOW_LATENCY (Android 10+), WIFI_MODE_FULL_HIGH_PERF
        for (int mode : { kLowLatency, kHighPerf }) {
            jobject lock = create ? env->CallObjectMethod(wifi, create, mode, tag) : nullptr;
            if (env->ExceptionCheck()) {
                env->ExceptionClear();
                continue;
            }
            if (!lock)
                continue;
            jclass lockCls = env->GetObjectClass(lock);
            jmethodID acquire = env->GetMethodID(lockCls, "acquire", "()V");
            env->CallVoidMethod(lock, acquire);
            if (env->ExceptionCheck()) {
                env->ExceptionClear();
            } else {
                global = env->NewGlobalRef(lock);
                LOGI("Wi-Fi lock held (%s)", mode == kLowLatency ? "low latency" : "high performance");
            }
            env->DeleteLocalRef(lockCls);
            env->DeleteLocalRef(lock);
            if (global)
                break;
        }
        if (!global)
            LOGE("couldn't take a Wi-Fi lock");
        env->DeleteLocalRef(tag);
        env->DeleteLocalRef(wifiCls);
        env->DeleteLocalRef(wifi);
    }
    if (env->ExceptionCheck())
        env->ExceptionClear();
    env->DeleteLocalRef(name);
    env->DeleteLocalRef(cls);
    return global;
}

void ReleaseWifiLock(android_app* app, void* lock)
{
    if (!lock)
        return;
    JNIEnv* env = Env(app);
    auto obj = static_cast<jobject>(lock);
    jclass cls = env->GetObjectClass(obj);
    env->CallVoidMethod(obj, env->GetMethodID(cls, "release", "()V"));
    if (env->ExceptionCheck())
        env->ExceptionClear();
    env->DeleteLocalRef(cls);
    env->DeleteGlobalRef(obj);
}

void RequestPermissions(android_app* app, const std::vector<const char*>& permissions)
{
    if (permissions.empty())
        return;
    JNIEnv* env = Env(app);
    jobject activity = app->activity->clazz;
    jclass cls = env->GetObjectClass(activity);
    jmethodID request = env->GetMethodID(cls, "requestPermissions", "([Ljava/lang/String;I)V");
    jclass stringCls = env->FindClass("java/lang/String");
    jobjectArray list = env->NewObjectArray(static_cast<jsize>(permissions.size()), stringCls, nullptr);
    for (size_t i = 0; i < permissions.size(); ++i) {
        jstring p = env->NewStringUTF(permissions[i]);
        env->SetObjectArrayElement(list, static_cast<jsize>(i), p);
        env->DeleteLocalRef(p);
        LOGI("asking for %s", permissions[i]);
    }
    env->CallVoidMethod(activity, request, list, 1); // one prompt for all of them
    env->DeleteLocalRef(list);
    env->DeleteLocalRef(stringCls);
    env->DeleteLocalRef(cls);
}

} // namespace fvr
