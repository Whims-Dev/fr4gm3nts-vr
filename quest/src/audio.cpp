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
    m_buffer.Reset(rate); // (no callback runs yet)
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

    // How far past the expected packet this one is. Negative = a late or repeated packet (a few behind), or
    // the PC's audio started over (far behind): neither is a loss.
    const int32_t ahead = m_packets > 0 ? static_cast<int32_t>(h.sequence - m_nextSequence) : 0;
    const bool late = ahead < 0 && ahead >= -16;
    if (ahead > 0)
        m_lost += static_cast<uint32_t>(ahead);
    else if (late && ahead < -1 && m_lost > 0)
        --m_lost; // counted as lost when a later packet overtook it (-1 = the last packet again)
    if (!late)
        m_nextSequence = h.sequence + 1;
    ++m_packets;

    m_buffer.Write(samples, h.frames);
}

aaudio_data_callback_result_t AudioPlayer::OnData(AAudioStream*, void* selfPtr, void* data, int32_t frames)
{
    // No lock here: the buffer is lock-free, so this never waits for the network thread.
    static_cast<AudioPlayer*>(selfPtr)->m_buffer.Read(static_cast<int16_t*>(data), static_cast<uint32_t>(frames));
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
    const uint32_t underruns = m_buffer.TakeUnderruns();
    const uint32_t skips = m_buffer.TakeSkips();
    const uint32_t overflow = m_buffer.TakeOverflowFrames();
    // To the PC's log only when sound broke up (lost packets, ran dry, jumped, overflowed); else logcat only.
    if (m_lost || underruns || skips || overflow)
        LOGW("audio: %u packets, %u lost, %u underruns, %u skips, %u frames overflowed, buffered %.0f ms, speed %+.2f%%",
            m_packets, m_lost, underruns, skips, overflow, m_buffer.BufferedSeconds() * 1000.0, (m_buffer.LastSpeed() - 1.0) * 100.0);
    else
        LOGV("audio: %u packets, buffered %.0f ms, speed %+.2f%%", m_packets, m_buffer.BufferedSeconds() * 1000.0,
            (m_buffer.LastSpeed() - 1.0) * 100.0);
    m_packets = m_lost = 0;
}

// ---------------------------------------------------------------- microphone

bool MicRecorder::Start(Sender send, proto::MicMode mode)
{
    m_send = std::move(send);
    m_mode = mode;
    AAudioStreamBuilder* b = nullptr;
    if (AAudio_createStreamBuilder(&b) != AAUDIO_OK)
        return false;
    AAudioStreamBuilder_setDirection(b, AAUDIO_DIRECTION_INPUT);
    AAudioStreamBuilder_setSampleRate(b, static_cast<int32_t>(proto::kAudioRate));
    AAudioStreamBuilder_setChannelCount(b, 1);
    AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_I16);
    AAudioStreamBuilder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    // The voice call preset turns on the headset's echo cancellation, so game sound from its own speakers
    // doesn't get sent back into voice chat. The others (the PC's "Microphone mode") leave that processing out.
    const aaudio_input_preset_t preset = mode == proto::MicMode::Raw ? AAUDIO_INPUT_PRESET_UNPROCESSED
        : mode == proto::MicMode::Speech                             ? AAUDIO_INPUT_PRESET_VOICE_RECOGNITION
                                                                     : AAUDIO_INPUT_PRESET_VOICE_COMMUNICATION;
    AAudioStreamBuilder_setInputPreset(b, preset);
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
    const aaudio_input_preset_t got = AAudioStream_getInputPreset(s);
    LOGI("microphone: %u Hz mono, %s mode%s", m_rate,
        mode == proto::MicMode::Raw ? "raw" : mode == proto::MicMode::Speech ? "speech" : "voice call",
        got == preset ? "" : " (the headset opened another preset)");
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
