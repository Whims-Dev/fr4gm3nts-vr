#pragma once

// The voice changer (Gadgets page, Voice changer section): one voice = layers (copies of the
// mic at their own pitch, volume and delay, played at once; Robot tune snaps them all to notes) + effects
// on their mix (crush, even out, tone, drive, phone, echo, reverb), then level matching to the dry voice and a limiter. Header-only: the
// driver runs it on the headset mic before Steam's virtual mic (soundboard sounds mix in after
// it, untouched) and the panel runs it on WAVs (--test-voice).
//
// A voice travels as text (Params::ToText / FromText): "on=1;L=-6,3,0,1;L=-4,0,0,1;crush=1,8,16000;..."
// Fields only get added; unknown ones are skipped, missing ones keep their defaults.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace voicefx {

constexpr int kMaxLayers = 6;
constexpr float kPi = 3.14159265358979f;

struct Layer
{
    float semitones = 0; // -12..+12
    float db = 0;        // -24..+6
    float delayMs = 0;   // 0..50
    bool on = true;
};

struct Params
{
    bool on = false; // "Change my voice"
    std::vector<Layer> layers{ Layer{} };
    bool crush = false;
    float crushBits = 8, crushRate = 16000;          // 4..16 bits, 2000..24000 Hz
    bool comp = false;
    float compAmount = 0.5f, compSpeed = 1;          // 0..1; 0 fast, 1 medium, 2 slow
    bool tone = false;
    float toneLow = 0, tonePresence = 0, toneAir = 0; // dB: -12..+6, -6..+12, -6..+12
    bool reverb = false;
    float revAmount = 0.25f, revSize = 0.5f, revBright = 0.6f; // 0..1
    bool tune = false;  // Robot tune: your pitch snapped to the nearest note (hard autotune)
    float tuneSpeed = 0; // 0 = instant (robotic) .. 1 = a slow glide (~100 ms)
    bool drive = false;
    float driveAmount = 0.4f; // 0..1: soft clipping, from warm to fuzzy
    bool echo = false;
    float echoMs = 180, echoRepeats = 0.4f, echoAmount = 0.35f; // 60..600 ms; 0..0.85 (how much each repeat feeds the next); 0..1
    bool phone = false;
    float phoneLow = 450, phoneHigh = 3800; // Hz kept: 200..1200 / 2000..8000 (a small, cheap speaker)
    float loudnessDb = 0;                            // -12..+12, vs the dry voice
    float gateDb = -50;                              // -80 (off) .. -20

    std::string ToText() const
    {
        std::string s;
        char b[160];
        snprintf(b, sizeof(b), "on=%d", on ? 1 : 0);
        s += b;
        for (const Layer& l : layers) {
            snprintf(b, sizeof(b), ";L=%g,%g,%g,%d", l.semitones, l.db, l.delayMs, l.on ? 1 : 0);
            s += b;
        }
        snprintf(b, sizeof(b), ";crush=%d,%g,%g;comp=%d,%g,%g;tone=%d,%g,%g,%g;rev=%d,%g,%g,%g;loud=%g;gate=%g", crush ? 1 : 0, crushBits,
            crushRate, comp ? 1 : 0, compAmount, compSpeed, tone ? 1 : 0, toneLow, tonePresence, toneAir, reverb ? 1 : 0, revAmount, revSize,
            revBright, loudnessDb, gateDb);
        s += b;
        snprintf(b, sizeof(b), ";tune=%d,%g;drive=%d,%g;phone=%d,%g,%g;echo=%d,%g,%g,%g", tune ? 1 : 0, tuneSpeed, drive ? 1 : 0, driveAmount,
            phone ? 1 : 0, phoneLow, phoneHigh, echo ? 1 : 0, echoMs, echoRepeats, echoAmount);
        s += b;
        return s;
    }

    static Params FromText(const std::string& text)
    {
        Params p;
        p.layers.clear();
        size_t at = 0;
        while (at <= text.size()) {
            size_t end = text.find(';', at);
            if (end == std::string::npos)
                end = text.size();
            const std::string part = text.substr(at, end - at);
            at = end + 1;
            const size_t eq = part.find('=');
            if (eq == std::string::npos)
                continue;
            const std::string k = part.substr(0, eq);
            float v[4] = {};
            int n = 0;
            for (const char* c = part.c_str() + eq + 1; n < 4 && *c;) {
                char* stop = nullptr;
                v[n++] = std::strtof(c, &stop);
                if (stop == c)
                    break;
                c = *stop == ',' ? stop + 1 : stop;
                if (!*stop)
                    break;
            }
            auto b = [&](int i) { return v[i] > 0.5f; };
            if (k == "on" && n >= 1) p.on = b(0);
            else if (k == "L" && n >= 3 && p.layers.size() < kMaxLayers)
                p.layers.push_back({ std::clamp(v[0], -12.0f, 12.0f), std::clamp(v[1], -24.0f, 6.0f), std::clamp(v[2], 0.0f, 50.0f), n < 4 || b(3) });
            else if (k == "crush" && n >= 3) p.crush = b(0), p.crushBits = std::clamp(v[1], 4.0f, 16.0f), p.crushRate = std::clamp(v[2], 2000.0f, 24000.0f);
            else if (k == "comp" && n >= 3) p.comp = b(0), p.compAmount = std::clamp(v[1], 0.0f, 1.0f), p.compSpeed = std::clamp(v[2], 0.0f, 2.0f);
            else if (k == "tone" && n >= 4)
                p.tone = b(0), p.toneLow = std::clamp(v[1], -12.0f, 6.0f), p.tonePresence = std::clamp(v[2], -6.0f, 12.0f), p.toneAir = std::clamp(v[3], -6.0f, 12.0f);
            else if (k == "rev" && n >= 4)
                p.reverb = b(0), p.revAmount = std::clamp(v[1], 0.0f, 1.0f), p.revSize = std::clamp(v[2], 0.0f, 1.0f), p.revBright = std::clamp(v[3], 0.0f, 1.0f);
            else if (k == "tune" && n >= 2) p.tune = b(0), p.tuneSpeed = std::clamp(v[1], 0.0f, 1.0f);
            else if (k == "drive" && n >= 2) p.drive = b(0), p.driveAmount = std::clamp(v[1], 0.0f, 1.0f);
            else if (k == "phone" && n >= 3)
                p.phone = b(0), p.phoneLow = std::clamp(v[1], 200.0f, 1200.0f), p.phoneHigh = std::clamp(v[2], 2000.0f, 8000.0f);
            else if (k == "echo" && n >= 4)
                p.echo = b(0), p.echoMs = std::clamp(v[1], 60.0f, 600.0f), p.echoRepeats = std::clamp(v[2], 0.0f, 0.85f), p.echoAmount = std::clamp(v[3], 0.0f, 1.0f);
            else if (k == "loud" && n >= 1) p.loudnessDb = std::clamp(v[0], -12.0f, 12.0f);
            else if (k == "gate" && n >= 1) p.gateDb = std::clamp(v[0], -80.0f, -20.0f);
        }
        if (p.layers.empty())
            p.layers.push_back(Layer{});
        return p;
    }
};

// The built-in voices (the panel can't overwrite them; changing one makes "<name> (edited)").
inline Params Exe()
{
    Params p;
    p.layers = { { -6, 3, 0, true }, { -4, 0, 0, true }, { -2, 0, 0, true } };
    p.crush = true, p.crushBits = 8, p.crushRate = 16000;
    return p;
}
inline Params Studio()
{
    Params p;
    p.layers = { { 0, 0, 0, true }, { 0.1f, -6, 18, true }, { -0.1f, -6, 25, true } };
    p.comp = true, p.compAmount = 0.5f, p.compSpeed = 1;
    p.tone = true, p.toneLow = -2, p.tonePresence = 3, p.toneAir = 4;
    p.reverb = true, p.revAmount = 0.25f, p.revSize = 0.5f, p.revBright = 0.6f;
    return p;
}

// A pitched-up, hard-autotuned, distorted voice out of a small speaker (after a certain salesman's big song).
inline Params InsaneSalesman()
{
    Params p;
    p.layers = { { 4, 0, 0, true }, { 12, -12, 0, true } };
    p.tune = true, p.tuneSpeed = 0;
    p.crush = true, p.crushBits = 8, p.crushRate = 12000;
    p.comp = true, p.compAmount = 0.6f, p.compSpeed = 0;
    p.drive = true, p.driveAmount = 0.45f;
    p.phone = true, p.phoneLow = 450, p.phoneHigh = 3800;
    p.echo = true, p.echoMs = 160, p.echoRepeats = 0.2f, p.echoAmount = 0.2f;
    p.reverb = true, p.revAmount = 0.4f, p.revSize = 0.7f, p.revBright = 0.5f;
    return p;
}

// ---- What the voice editors draw (the panel's Gadgets page and Voice Lab both build their Effects lists from these, so
// a new effect or slider added here shows up in both): each effect's switch, words and sliders, in processing order.
enum class Unit { Percent, Db, Ms, Hz, KHz, Bits, Named };
struct SliderInfo
{
    const char* label;
    float Params::*value;
    float min, max, fillFrom, def, snap;
    Unit unit;
    const char* const* names = nullptr; // Named: names[i] while value < cuts[i] (the last one past every cut)
    const float* cuts = nullptr;
    int count = 0;
};
struct EffectInfo
{
    const char* id;
    const char* title;
    const char* detail;
    const char* shortName; // in a voice's summary ("3 layers, crush")
    bool Params::*on;
    SliderInfo sliders[3];
    int sliderCount;
};

// The value as the slider shows it ("45%", "+3 dB", "Instant").
inline std::string Show(const SliderInfo& s, float v)
{
    char b[48];
    switch (s.unit) {
    case Unit::Percent: snprintf(b, sizeof(b), "%.0f%%", v * 100); break;
    case Unit::Db: snprintf(b, sizeof(b), std::fabs(v) < 0.5f ? "0 dB" : "%+.0f dB", v); break;
    case Unit::Ms: snprintf(b, sizeof(b), "%.0f ms", v); break;
    case Unit::Hz: snprintf(b, sizeof(b), "%.0f Hz", v); break;
    case Unit::KHz: snprintf(b, sizeof(b), v >= 10000 || std::fmod(v, 1000.0f) == 0 ? "%.0f kHz" : "%.1f kHz", v / 1000); break;
    case Unit::Bits: snprintf(b, sizeof(b), "%.0f bits", v); break;
    case Unit::Named: {
        int i = 0;
        while (i < s.count - 1 && v >= s.cuts[i])
            ++i;
        return s.names[i];
    }
    }
    return b;
}

inline const std::vector<EffectInfo>& Effects()
{
    static const char* const kTuneSpeed[] = { "Instant", "Fast", "Medium", "Slow" };
    static const float kTuneCuts[] = { 0.05f, 0.4f, 0.75f };
    static const char* const kCompSpeed[] = { "Fast", "Medium", "Slow" };
    static const float kCompCuts[] = { 0.5f, 1.5f };
    static const char* const kRoom[] = { "Small", "Medium", "Large", "Hall" };
    static const float kRoomCuts[] = { 0.25f, 0.6f, 0.85f };
    static const std::vector<EffectInfo> list = {
        { "tune", "Robot tune", "Snaps your voice to the nearest note, like hard autotune. Fast is robotic; slower glides.", "robot tune", &Params::tune,
            { { "Speed", &Params::tuneSpeed, 0, 1, 0, 0, 0.05f, Unit::Named, kTuneSpeed, kTuneCuts, 4 } }, 1 },
        { "crush", "Crush", "The rough, low-quality sound of an old game or a cheap mic.", "crush", &Params::crush,
            { { "Bits", &Params::crushBits, 4, 16, 4, 8, 1, Unit::Bits }, { "Sample rate", &Params::crushRate, 2000, 24000, 2000, 16000, 1000, Unit::KHz } }, 2 },
        { "comp", "Even out", "Brings quiet parts up and loud parts down, so your voice sits up front like a recording.", "even out", &Params::comp,
            { { "Amount", &Params::compAmount, 0, 1, 0, 0.5f, 0.05f, Unit::Percent },
              { "Speed", &Params::compSpeed, 0, 2, 0, 1, 1, Unit::Named, kCompSpeed, kCompCuts, 3 } }, 2 },
        { "tone", "Tone", "Shapes the voice: less boom, more clarity.", "tone", &Params::tone,
            { { "Low", &Params::toneLow, -12, 6, 0, 0, 1, Unit::Db }, { "Presence", &Params::tonePresence, -6, 12, 0, 0, 1, Unit::Db },
              { "Air", &Params::toneAir, -6, 12, 0, 0, 1, Unit::Db } }, 3 },
        { "drive", "Drive", "Distortion: from a warm edge to a fuzzy, blown-out speaker.", "drive", &Params::drive,
            { { "Amount", &Params::driveAmount, 0, 1, 0, 0.4f, 0.05f, Unit::Percent } }, 1 },
        { "phone", "Phone", "Only the middle of your voice, like a small, cheap speaker or an old phone.", "phone", &Params::phone,
            { { "Lowest", &Params::phoneLow, 200, 1200, 200, 450, 50, Unit::Hz }, { "Highest", &Params::phoneHigh, 2000, 8000, 2000, 3800, 100, Unit::KHz } }, 2 },
        { "echo", "Echo", "Your voice repeated, each time quieter, like shouting in a canyon.", "echo", &Params::echo,
            { { "Delay", &Params::echoMs, 60, 600, 60, 180, 10, Unit::Ms }, { "Repeats", &Params::echoRepeats, 0, 0.85f, 0, 0.4f, 0.05f, Unit::Percent },
              { "Amount", &Params::echoAmount, 0, 1, 0, 0.35f, 0.05f, Unit::Percent } }, 3 },
        { "reverb", "Reverb", "The sound of a room around your voice.", "reverb", &Params::reverb,
            { { "Amount", &Params::revAmount, 0, 1, 0, 0.25f, 0.05f, Unit::Percent },
              { "Room size", &Params::revSize, 0, 1, 0, 0.5f, 0.05f, Unit::Named, kRoom, kRoomCuts, 4 },
              { "Brightness", &Params::revBright, 0, 1, 0, 0.6f, 0.05f, Unit::Percent } }, 3 },
    };
    return list;
}

// The built-in voices, in the order both editors list them.
inline const std::vector<std::pair<const char*, Params>>& Builtins()
{
    static const std::vector<std::pair<const char*, Params>> list = { { "EXE", Exe() }, { "Studio", Studio() }, { "Insane Salesman", InsaneSalesman() } };
    return list;
}

inline float DbToGain(float db) { return std::pow(10.0f, db / 20.0f); }

// RBJ cookbook biquad (transposed direct form II).
struct Biquad
{
    float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
    void Shelf(bool high, float rate, float freq, float db)
    {
        const float A = std::pow(10.0f, db / 40.0f), w = 2 * kPi * freq / rate, c = std::cos(w), s = std::sin(w);
        const float alpha = s / 2 * std::sqrt(2.0f), sa = 2 * std::sqrt(A) * alpha; // slope 1
        float B0, B1, B2, A0, A1, A2;
        if (high) {
            B0 = A * ((A + 1) + (A - 1) * c + sa), B1 = -2 * A * ((A - 1) + (A + 1) * c), B2 = A * ((A + 1) + (A - 1) * c - sa);
            A0 = (A + 1) - (A - 1) * c + sa, A1 = 2 * ((A - 1) - (A + 1) * c), A2 = (A + 1) - (A - 1) * c - sa;
        } else {
            B0 = A * ((A + 1) - (A - 1) * c + sa), B1 = 2 * A * ((A - 1) - (A + 1) * c), B2 = A * ((A + 1) - (A - 1) * c - sa);
            A0 = (A + 1) + (A - 1) * c + sa, A1 = -2 * ((A - 1) + (A + 1) * c), A2 = (A + 1) + (A - 1) * c - sa;
        }
        Set(B0, B1, B2, A0, A1, A2);
    }
    void Peak(float rate, float freq, float q, float db)
    {
        const float A = std::pow(10.0f, db / 40.0f), w = 2 * kPi * freq / rate, alpha = std::sin(w) / (2 * q), c = std::cos(w);
        Set(1 + alpha * A, -2 * c, 1 - alpha * A, 1 + alpha / A, -2 * c, 1 - alpha / A);
    }
    void Pass(bool high, float rate, float freq) // 12 dB/octave low or high pass (Q 0.707)
    {
        const float w = 2 * kPi * freq / rate, c = std::cos(w), alpha = std::sin(w) / (2 * 0.7071f);
        if (high)
            Set((1 + c) / 2, -(1 + c), (1 + c) / 2, 1 + alpha, -2 * c, 1 - alpha);
        else
            Set((1 - c) / 2, 1 - c, (1 - c) / 2, 1 + alpha, -2 * c, 1 - alpha);
    }
    void Set(float B0, float B1, float B2, float A0, float A1, float A2)
    {
        b0 = B0 / A0, b1 = B1 / A0, b2 = B2 / A0, a1 = A1 / A0, a2 = A2 / A0;
    }
    float Run(float x)
    {
        const float y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
};

// Freeverb-style reverb (Jezar's public-domain design): 8 combs and 4 allpasses, mono.
class Reverb
{
public:
    void Init(float rate)
    {
        static const int kComb[8] = { 1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617 };
        static const int kAll[4] = { 556, 441, 341, 225 };
        const float k = rate / 44100.0f;
        for (int i = 0; i < 8; ++i)
            m_comb[i].Init(static_cast<int>(kComb[i] * k));
        for (int i = 0; i < 4; ++i)
            m_all[i].Init(static_cast<int>(kAll[i] * k));
    }
    void Set(float size, float bright)
    {
        m_feedback = 0.70f + 0.28f * size;
        m_damp = 0.05f + 0.45f * (1 - bright);
    }
    float Run(float x)
    {
        float out = 0;
        const float in = x * 0.015f;
        for (Comb& c : m_comb)
            out += c.Run(in, m_feedback, m_damp);
        for (Allpass& a : m_all)
            out = a.Run(out);
        return out;
    }

private:
    struct Comb
    {
        std::vector<float> buf;
        int at = 0;
        float store = 0;
        void Init(int n) { buf.assign(std::max(n, 1), 0.0f), at = 0, store = 0; }
        float Run(float x, float fb, float damp)
        {
            const float y = buf[at];
            store = y * (1 - damp) + store * damp;
            buf[at] = x + store * fb;
            at = (at + 1) % static_cast<int>(buf.size());
            return y;
        }
    };
    struct Allpass
    {
        std::vector<float> buf;
        int at = 0;
        void Init(int n) { buf.assign(std::max(n, 1), 0.0f), at = 0; }
        float Run(float x)
        {
            const float b = buf[at];
            buf[at] = x + b * 0.5f;
            at = (at + 1) % static_cast<int>(buf.size());
            return b - x;
        }
    };
    Comb m_comb[8];
    Allpass m_all[4];
    float m_feedback = 0.84f, m_damp = 0.2f;
};

// Runs a voice on mono samples at one rate. Set() may be called any time (between samples):
// filters and delay lines keep their state, so changing a slider doesn't click.
class Processor
{
public:
    void Init(float rate)
    {
        m_rate = rate;
        size_t n = 1;
        while (n < static_cast<size_t>(rate * 0.25f))
            n <<= 1;
        m_ring.assign(n, 0.0f);
        m_mask = n - 1;
        m_write = 0;
        m_window = 0.040f * rate; // the pitch shifter's grain: ~20 ms of added delay on average
        m_reverb.Init(rate);
        m_echoBuf.assign(static_cast<size_t>(rate * 0.61f) + 1, 0.0f);
        m_echoAt = 0;
        m_echoLp = 0;
        m_gateEnv = m_gateGain = 0;
        m_inPow = m_outPow = 1e-6f;
        m_match = 1;
        m_compEnv = 0;
        m_limit = 1;
        m_holdPhase = 1;
        m_held = 0;
        Set(m_p);
    }
    void Set(const Params& p)
    {
        m_p = p;
        if (m_rate <= 0)
            return;
        m_layers.resize(p.layers.size());
        float power = 0;
        for (size_t i = 0; i < p.layers.size(); ++i) {
            const Layer& l = p.layers[i];
            Run& r = m_layers[i];
            r.ratio = std::pow(2.0f, l.semitones / 12.0f);
            r.shift = std::fabs(l.semitones) > 0.001f;
            r.gain = l.on ? DbToGain(l.db) : 0.0f;
            r.delay = l.delayMs * 0.001f * m_rate;
            if (r.delay > 0)
                r.delay = std::max(r.delay, 2.0f); // (the cubic reads two samples ahead)
            power += r.gain * r.gain;
        }
        m_mixGain = power > 0 ? 1.0f / std::sqrt(power) : 0.0f; // copies at different pitches add up as power, not amplitude
        m_low.Shelf(false, m_rate, 220, p.toneLow);
        m_presence.Peak(m_rate, 3200, 0.9f, p.tonePresence);
        m_air.Shelf(true, m_rate, std::min(10000.0f, m_rate * 0.42f), p.toneAir);
        m_reverb.Set(p.revSize, p.revBright);
        for (int i = 0; i < 2; ++i) { // two of each: 24 dB/octave, a narrow little speaker
            m_phoneHp[i].Pass(true, m_rate, p.phoneLow);
            m_phoneLp[i].Pass(false, m_rate, std::min(p.phoneHigh, m_rate * 0.45f));
        }
        m_echoLen = std::clamp(static_cast<size_t>(p.echoMs * 0.001f * m_rate), size_t{ 1 }, m_echoBuf.empty() ? size_t{ 1 } : m_echoBuf.size());
        m_driveGain = 1.0f + 19.0f * p.driveAmount;
        m_driveNorm = 1.0f / std::tanh(m_driveGain);
        m_tuneCoef = p.tuneSpeed <= 0.001f ? 1.0f : Coef(0.1f * p.tuneSpeed);
        const float att[3] = { 0.002f, 0.008f, 0.025f }, rel[3] = { 0.06f, 0.15f, 0.40f };
        const int sp = std::clamp(static_cast<int>(p.compSpeed + 0.5f), 0, 2);
        m_compAtt = Coef(att[sp]), m_compRel = Coef(rel[sp]);
        m_compThresh = -10.0f - 30.0f * p.compAmount; // dBFS
        m_compRatio = 1.0f + 5.0f * p.compAmount;
        m_crushStep = 2.0f / std::pow(2.0f, std::round(p.crushBits));
        m_holdInc = std::min(1.0f, p.crushRate / m_rate);
        m_gateOpen = p.gateDb > -79.5f ? DbToGain(p.gateDb) : 0.0f;
        m_loud = DbToGain(p.loudnessDb);
    }
    const Params& Get() const { return m_p; }

    float Process(float x)
    {
        // Gate on the input: room noise and breaths don't go through the layers (crush would turn them to hiss).
        const float ax = std::fabs(x);
        m_gateEnv = ax > m_gateEnv ? ax : m_gateEnv * m_gateRel;
        const bool open = m_gateEnv >= m_gateOpen;
        if (open)
            m_gateHold = static_cast<int>(0.12f * m_rate);
        else if (m_gateHold > 0)
            --m_gateHold;
        const float target = open || m_gateHold > 0 ? 1.0f : 0.0f;
        m_gateGain += (target - m_gateGain) * (target > m_gateGain ? 0.02f : 0.0015f);
        const float in = x * m_gateGain;
        m_ring[m_write & m_mask] = in;
        if (m_p.tune) { // where your pitch is (every 10 ms), and how far to the nearest note
            if (++m_tuneHop >= static_cast<int>(m_rate * 0.01f)) {
                m_tuneHop = 0;
                const float f = DetectPitch();
                if (f > 0) {
                    const float midi = 69.0f + 12.0f * std::log2(f / 440.0f);
                    m_tuneTarget = std::pow(2.0f, (std::round(midi) - midi) / 12.0f);
                } else {
                    m_tuneTarget = 1; // no pitch (a breath, an "s"): left alone
                }
            }
            m_tune += (m_tuneTarget - m_tune) * m_tuneCoef;
        } else {
            m_tune = m_tuneTarget = 1;
        }

        // Layers. A shifted one reads the past through two taps half a grain apart, each faded in and
        // out (sin^2, so they sum to 1) while its delay sweeps: slower than real time = lower pitch.
        float mix = 0;
        for (Run& r : m_layers) {
            if (r.gain <= 0)
                continue;
            float v;
            if (!r.shift && !m_p.tune) {
                v = Read(r.delay);
            } else {
                r.phase += (1.0f - r.ratio * m_tune) / m_window;
                r.phase -= std::floor(r.phase);
                const float p2 = r.phase + 0.5f - (r.phase >= 0.5f ? 1.0f : 0.0f);
                const float g1 = std::sin(kPi * r.phase), g2 = std::sin(kPi * p2);
                v = Read(r.delay + 2 + r.phase * m_window) * g1 * g1 + Read(r.delay + 2 + p2 * m_window) * g2 * g2;
            }
            mix += v * r.gain;
        }
        ++m_write;
        float y = mix * m_mixGain;

        if (m_p.crush) { // fewer steps, and held for longer (a lower sample rate, its aliasing included)
            m_holdPhase += m_holdInc;
            if (m_holdPhase >= 1.0f) {
                m_holdPhase -= 1.0f;
                m_held = std::round(y / m_crushStep) * m_crushStep;
            }
            y = m_held;
        }
        if (m_p.comp) {
            const float a = std::fabs(y);
            m_compEnv += (a - m_compEnv) * (a > m_compEnv ? m_compAtt : m_compRel);
            const float db = 20.0f * std::log10(std::max(m_compEnv, 1e-6f));
            if (db > m_compThresh)
                y *= DbToGain((m_compThresh - db) * (1.0f - 1.0f / m_compRatio));
        }
        if (m_p.tone)
            y = m_air.Run(m_presence.Run(m_low.Run(y)));
        if (m_p.drive)
            y = std::tanh(y * m_driveGain) * m_driveNorm;
        if (m_p.phone)
            for (int i = 0; i < 2; ++i)
                y = m_phoneLp[i].Run(m_phoneHp[i].Run(y));
        if (m_p.echo && !m_echoBuf.empty()) { // repeats, each a little darker (a gentle low pass in the loop)
            if (m_echoAt >= m_echoLen)
                m_echoAt = 0;
            const float d = m_echoBuf[m_echoAt];
            m_echoLp += (d - m_echoLp) * 0.35f;
            m_echoBuf[m_echoAt] = y + m_echoLp * m_p.echoRepeats;
            ++m_echoAt;
            y += d * m_p.echoAmount * 1.5f;
        }
        if (m_p.reverb)
            y += m_reverb.Run(y) * m_p.revAmount * 3.0f;

        // Level matching: as loud as the dry voice (slow power followers, updated only while talking so
        // silence doesn't pump the gain up), then the Loudness slider, then a peak limiter at -1 dBFS.
        if (m_gateGain > 0.5f) {
            m_inPow += (x * x - m_inPow) * m_powCoef;
            m_outPow += (y * y - m_outPow) * m_powCoef;
        }
        const float want = std::clamp(std::sqrt(m_inPow / std::max(m_outPow, 1e-9f)), 0.1f, 8.0f);
        m_match += (want - m_match) * 0.0005f;
        y *= m_match * m_loud;
        const float ay = std::fabs(y) * m_limit;
        if (ay > kCeiling)
            m_limit *= kCeiling / ay; // instant attack
        else
            m_limit += (1.0f - m_limit) * 0.00005f;
        y *= m_limit;
        return std::clamp(y, -1.0f, 1.0f);
    }

private:
    static constexpr float kCeiling = 0.891f; // -1 dBFS
    struct Run
    {
        float ratio = 1, gain = 1, delay = 0, phase = 0;
        bool shift = false;
    };
    float Coef(float seconds) const { return 1.0f - std::exp(-1.0f / (seconds * m_rate)); }
    // The pitch of the last ~20 ms of the gated input, in Hz (0: none). YIN (de Cheveigne & Kawahara 2002) at half the
    // rate: 70..1000 Hz, ~16 M multiply-adds a second.
    float DetectPitch()
    {
        const int ds = m_rate > 32000 ? 2 : 1;
        const float rate = m_rate / ds;
        const int w = static_cast<int>(rate * 0.021f), minLag = static_cast<int>(rate / 1000.0f), maxLag = static_cast<int>(rate / 70.0f);
        const int n = w + maxLag + 2;
        m_pitchBuf.resize(static_cast<size_t>(n));
        m_yin.resize(static_cast<size_t>(maxLag + 2));
        double energy = 0;
        for (int i = 0; i < n; ++i) {
            const float s = m_ring[(m_write - static_cast<size_t>(n - 1 - i) * ds) & m_mask];
            m_pitchBuf[static_cast<size_t>(i)] = s;
            energy += s * s;
        }
        if (energy / n < 1e-6) // quieter than -60 dB
            return 0;
        const float* xb = m_pitchBuf.data();
        float sum = 0;
        m_yin[0] = 1;
        for (int tau = 1; tau <= maxLag + 1; ++tau) {
            float d = 0;
            for (int j = 0; j < w; ++j) {
                const float e = xb[j] - xb[j + tau];
                d += e * e;
            }
            sum += d;
            m_yin[static_cast<size_t>(tau)] = sum > 0 ? d * tau / sum : 1;
        }
        for (int tau = std::max(minLag, 2); tau <= maxLag; ++tau) {
            if (m_yin[tau] < 0.15f && m_yin[tau] <= m_yin[tau + 1]) {
                const float a = m_yin[tau - 1], b = m_yin[tau], c = m_yin[tau + 1], den = a - 2 * b + c;
                const float t = std::fabs(den) > 1e-9f ? tau + 0.5f * (a - c) / den : static_cast<float>(tau);
                return rate / t;
            }
        }
        return 0;
    }
    // `back` samples ago (fractional: cubic Hermite between the four nearest). The whole part is counted in integers:
    // float(m_write) - back lost the fraction once the sample count passed 2^24 (~6 min at 48 kHz), and then whole
    // samples (~12 min), so the voice buzzed more and more the longer it ran (Studio's 0.1-semitone layers most).
    float Read(float back) const
    {
        const float whole = std::floor(back);
        const float frac = back - whole; // pos = (m_write - whole) - frac
        size_t i = m_write - static_cast<size_t>(whole);
        float t = 0;
        if (frac > 0) {
            --i;
            t = 1.0f - frac;
        }
        i &= m_mask;
        const float y0 = m_ring[(i - 1) & m_mask], y1 = m_ring[i], y2 = m_ring[(i + 1) & m_mask], y3 = m_ring[(i + 2) & m_mask];
        const float c1 = 0.5f * (y2 - y0), c2 = y0 - 2.5f * y1 + 2 * y2 - 0.5f * y3, c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
        return ((c3 * t + c2) * t + c1) * t + y1;
    }

    Params m_p;
    float m_rate = 0;
    std::vector<float> m_ring;
    size_t m_mask = 0, m_write = 0;
    float m_window = 0;
    std::vector<Run> m_layers;
    float m_mixGain = 1;
    Biquad m_low, m_presence, m_air, m_phoneHp[2], m_phoneLp[2];
    float m_driveGain = 1, m_driveNorm = 1;
    std::vector<float> m_echoBuf;
    size_t m_echoAt = 0, m_echoLen = 1;
    float m_echoLp = 0;
    float m_tune = 1, m_tuneTarget = 1, m_tuneCoef = 1;
    int m_tuneHop = 0;
    std::vector<float> m_pitchBuf, m_yin;
    Reverb m_reverb;
    float m_gateEnv = 0, m_gateGain = 0, m_gateOpen = 0;
    const float m_gateRel = 0.9995f;
    int m_gateHold = 0;
    float m_crushStep = 0, m_holdInc = 1, m_holdPhase = 1, m_held = 0;
    float m_compEnv = 0, m_compAtt = 0, m_compRel = 0, m_compThresh = -25, m_compRatio = 3;
    float m_inPow = 1e-6f, m_outPow = 1e-6f, m_match = 1, m_loud = 1, m_limit = 1;
    const float m_powCoef = 0.00005f; // ~0.4 s at 48 kHz
};

inline FILE* OpenFile(const char* path, const char* mode)
{
#ifdef _MSC_VER
    FILE* f = nullptr;
    return fopen_s(&f, path, mode) == 0 ? f : nullptr;
#else
    return std::fopen(path, mode);
#endif
}

// Mono 16-bit PCM WAV in and out (the panel's test, the driver's "Record 5 s").
inline bool ReadWav(const char* path, std::vector<float>* out, int* rate)
{
    FILE* f = OpenFile(path, "rb");
    if (!f)
        return false;
    std::vector<unsigned char> d;
    unsigned char buf[65536];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0)
        d.insert(d.end(), buf, buf + n);
    std::fclose(f);
    if (d.size() < 44 || std::memcmp(d.data(), "RIFF", 4) || std::memcmp(d.data() + 8, "WAVE", 4))
        return false;
    int channels = 1, bits = 16;
    size_t at = 12;
    while (at + 8 <= d.size()) {
        const unsigned len = d[at + 4] | d[at + 5] << 8 | d[at + 6] << 16 | static_cast<unsigned>(d[at + 7]) << 24;
        const unsigned char* c = d.data() + at + 8;
        if (!std::memcmp(d.data() + at, "fmt ", 4) && len >= 16) {
            channels = c[2] | c[3] << 8;
            *rate = static_cast<int>(c[4] | c[5] << 8 | c[6] << 16 | static_cast<unsigned>(c[7]) << 24);
            bits = c[14] | c[15] << 8;
        } else if (!std::memcmp(d.data() + at, "data", 4)) {
            if (bits != 16 || channels < 1)
                return false;
            const size_t frames = std::min<size_t>(len, d.size() - at - 8) / (2u * channels);
            out->resize(frames);
            for (size_t i = 0; i < frames; ++i) {
                const unsigned char* s = c + i * 2 * channels;
                (*out)[i] = static_cast<short>(s[0] | s[1] << 8) / 32768.0f;
            }
            return true;
        }
        at += 8 + len + (len & 1);
    }
    return false;
}

inline bool WriteWav(const char* path, const std::vector<float>& samples, int rate)
{
    FILE* f = OpenFile(path, "wb");
    if (!f)
        return false;
    const unsigned data = static_cast<unsigned>(samples.size() * 2);
    auto u32 = [&](unsigned v) { unsigned char b[4] = { (unsigned char)v, (unsigned char)(v >> 8), (unsigned char)(v >> 16), (unsigned char)(v >> 24) }; std::fwrite(b, 1, 4, f); };
    auto u16 = [&](unsigned v) { unsigned char b[2] = { (unsigned char)v, (unsigned char)(v >> 8) }; std::fwrite(b, 1, 2, f); };
    std::fwrite("RIFF", 1, 4, f), u32(36 + data), std::fwrite("WAVEfmt ", 1, 8, f), u32(16), u16(1), u16(1), u32(rate), u32(rate * 2), u16(2), u16(16);
    std::fwrite("data", 1, 4, f), u32(data);
    for (float s : samples) {
        const int v = static_cast<int>(std::lround(std::clamp(s, -1.0f, 1.0f) * 32767.0f));
        u16(static_cast<unsigned>(v) & 0xffff);
    }
    const bool ok = std::ferror(f) == 0;
    std::fclose(f);
    return ok;
}

} // namespace voicefx
