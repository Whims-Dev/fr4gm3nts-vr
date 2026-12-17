#include "hand_skeleton.h"

#include "log.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <string>

namespace fvr {

namespace {

// ---- just enough JSON to read a glTF header ----

struct Json
{
    enum Type { Null, Bool, Number, String, Array, Object } type = Null;
    double number = 0;
    std::string string;
    std::vector<Json> items;
    std::map<std::string, Json> fields;

    const Json& operator[](const char* key) const
    {
        static const Json none;
        auto it = fields.find(key);
        return it == fields.end() ? none : it->second;
    }
    const Json& operator[](size_t i) const
    {
        static const Json none;
        return i < items.size() ? items[i] : none;
    }
    int Int(int fallback = -1) const { return type == Number ? static_cast<int>(number) : fallback; }
};

class JsonParser
{
public:
    explicit JsonParser(const std::string& text) : m_s(text) {}

    bool Parse(Json* out)
    {
        return Value(out, 0);
    }

private:
    void Space()
    {
        while (m_i < m_s.size() && std::isspace(static_cast<unsigned char>(m_s[m_i])))
            ++m_i;
    }
    bool Value(Json* v, int depth)
    {
        if (depth > 64)
            return false;
        Space();
        if (m_i >= m_s.size())
            return false;
        const char c = m_s[m_i];
        if (c == '{') {
            v->type = Json::Object;
            ++m_i;
            Space();
            if (m_i < m_s.size() && m_s[m_i] == '}') {
                ++m_i;
                return true;
            }
            for (;;) {
                Json key;
                Space();
                if (!Str(&key))
                    return false;
                Space();
                if (m_i >= m_s.size() || m_s[m_i++] != ':')
                    return false;
                if (!Value(&v->fields[key.string], depth + 1))
                    return false;
                Space();
                if (m_i >= m_s.size())
                    return false;
                if (m_s[m_i] == ',') {
                    ++m_i;
                    continue;
                }
                if (m_s[m_i] == '}') {
                    ++m_i;
                    return true;
                }
                return false;
            }
        }
        if (c == '[') {
            v->type = Json::Array;
            ++m_i;
            Space();
            if (m_i < m_s.size() && m_s[m_i] == ']') {
                ++m_i;
                return true;
            }
            for (;;) {
                v->items.emplace_back();
                if (!Value(&v->items.back(), depth + 1))
                    return false;
                Space();
                if (m_i >= m_s.size())
                    return false;
                if (m_s[m_i] == ',') {
                    ++m_i;
                    continue;
                }
                if (m_s[m_i] == ']') {
                    ++m_i;
                    return true;
                }
                return false;
            }
        }
        if (c == '"')
            return Str(v);
        if (m_s.compare(m_i, 4, "true") == 0 || m_s.compare(m_i, 5, "false") == 0) {
            v->type = Json::Bool;
            v->number = m_s[m_i] == 't' ? 1 : 0;
            m_i += m_s[m_i] == 't' ? 4 : 5;
            return true;
        }
        if (m_s.compare(m_i, 4, "null") == 0) {
            m_i += 4;
            return true;
        }
        char* end = nullptr;
        v->number = std::strtod(m_s.c_str() + m_i, &end);
        if (end == m_s.c_str() + m_i)
            return false;
        v->type = Json::Number;
        m_i = end - m_s.c_str();
        return true;
    }
    bool Str(Json* v)
    {
        if (m_i >= m_s.size() || m_s[m_i] != '"')
            return false;
        ++m_i;
        v->type = Json::String;
        while (m_i < m_s.size() && m_s[m_i] != '"') {
            if (m_s[m_i] == '\\' && m_i + 1 < m_s.size()) {
                ++m_i; // names in these files are plain ASCII; keep escapes simple
                if (m_s[m_i] == 'u') {
                    m_i += 4;
                    v->string += '?';
                    ++m_i;
                    continue;
                }
            }
            v->string += m_s[m_i++];
        }
        if (m_i >= m_s.size())
            return false;
        ++m_i;
        return true;
    }

    const std::string& m_s;
    size_t m_i = 0;
};

// ---- glTF accessors (float data only, which is all an animation uses) ----

bool ReadFloats(const Json& gltf, const std::vector<char>& bin, int accessor, int* components, std::vector<float>* out)
{
    const Json& a = gltf["accessors"][static_cast<size_t>(accessor)];
    if (a["componentType"].Int() != 5126) // FLOAT
        return false;
    const std::string& type = a["type"].string;
    *components = type == "SCALAR" ? 1 : type == "VEC3" ? 3 : type == "VEC4" ? 4 : 0;
    const int count = a["count"].Int(0);
    const Json& view = gltf["bufferViews"][static_cast<size_t>(a["bufferView"].Int(0))];
    const size_t offset = static_cast<size_t>(view["byteOffset"].Int(0)) + static_cast<size_t>(a["byteOffset"].Int(0));
    const size_t bytes = static_cast<size_t>(count) * *components * sizeof(float);
    if (*components == 0 || count <= 0 || offset + bytes > bin.size() || view["byteStride"].Int(0) > 0)
        return false;
    out->resize(static_cast<size_t>(count) * *components);
    std::memcpy(out->data(), bin.data() + offset, bytes);
    return true;
}

std::filesystem::path SteamVrDir()
{
    // We run inside vrserver.exe: <SteamVR>\bin\win64\vrserver.exe
    wchar_t exe[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    return std::filesystem::path(exe).parent_path().parent_path().parent_path();
}

void Slerp(const float a[4], const float b[4], float t, float out[4])
{
    float d = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
    float bb[4] = { b[0], b[1], b[2], b[3] };
    if (d < 0) { // shortest way round
        d = -d;
        for (float& v : bb)
            v = -v;
    }
    float wa = 1 - t, wb = t;
    if (d < 0.9995f) {
        const float angle = std::acos(d), s = std::sin(angle);
        wa = std::sin((1 - t) * angle) / s;
        wb = std::sin(t * angle) / s;
    }
    float len = 0;
    for (int i = 0; i < 4; ++i) {
        out[i] = wa * a[i] + wb * bb[i];
        len += out[i] * out[i];
    }
    len = std::sqrt(len);
    for (int i = 0; i < 4; ++i)
        out[i] /= len;
}

// Value of a track at time t (clamped), linear between keys.
void Sample(const std::vector<float>& times, const std::vector<std::array<float, 4>>& values, bool rotation, float t, float out[4])
{
    if (t <= times.front()) {
        std::memcpy(out, values.front().data(), sizeof(float) * 4);
        return;
    }
    if (t >= times.back()) {
        std::memcpy(out, values.back().data(), sizeof(float) * 4);
        return;
    }
    const size_t k = std::upper_bound(times.begin(), times.end(), t) - times.begin(); // first key after t
    const float f = (t - times[k - 1]) / (times[k] - times[k - 1]);
    if (rotation) {
        Slerp(values[k - 1].data(), values[k].data(), f, out);
    } else {
        for (int i = 0; i < 4; ++i)
            out[i] = values[k - 1][i] + (values[k][i] - values[k - 1][i]) * f;
    }
}

} // namespace

const HandSkeleton& HandSkeleton::Get()
{
    static const std::unique_ptr<HandSkeleton> instance = [] {
        auto s = std::make_unique<HandSkeleton>();
        s->m_loaded = s->Load();
        return s;
    }();
    return *instance;
}

bool HandSkeleton::Load()
{
    const std::filesystem::path anims = SteamVrDir() / "resources" / "anims";
    const std::filesystem::path file = anims / "hand_right_closeanim.glb";
    std::ifstream in(file, std::ios::binary);
    std::vector<char> data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (data.size() < 28 || std::memcmp(data.data(), "glTF", 4) != 0) {
        Log("finger tracking: can't read %s", file.string().c_str());
        return false;
    }
    // GLB: 12-byte header, then a JSON chunk and a binary chunk.
    uint32_t jsonLen = 0;
    std::memcpy(&jsonLen, data.data() + 12, 4);
    if (20 + static_cast<size_t>(jsonLen) + 8 > data.size())
        return false;
    const std::string jsonText(data.data() + 20, jsonLen);
    uint32_t binLen = 0;
    std::memcpy(&binLen, data.data() + 20 + jsonLen, 4);
    const size_t binStart = 20 + static_cast<size_t>(jsonLen) + 8;
    if (binStart + binLen > data.size())
        return false;
    const std::vector<char> bin(data.begin() + binStart, data.begin() + binStart + binLen);

    Json gltf;
    if (!JsonParser(jsonText).Parse(&gltf)) {
        Log("finger tracking: bad glTF in %s", file.string().c_str());
        return false;
    }
    // Node 0 is the file's own root; nodes 1..31 are OpenVR's 31 hand bones, in order.
    const Json& nodes = gltf["nodes"];
    if (nodes.items.size() != kBones + 1)
        return false;
    for (int b = 0; b < kBones; ++b) {
        const Json& n = nodes[static_cast<size_t>(b + 1)];
        for (int i = 0; i < 3; ++i)
            m_bones[b].t[i] = static_cast<float>(n["translation"][i].number);
        if (n["rotation"].items.size() == 4) {
            for (int i = 0; i < 4; ++i)
                m_bones[b].r[i] = static_cast<float>(n["rotation"][i].number);
        }
    }
    const Json& anim = gltf["animations"][size_t{ 0 }];
    for (const Json& ch : anim["channels"].items) {
        const int bone = ch["target"]["node"].Int() - 1;
        const std::string& path = ch["target"]["path"].string;
        if (bone < 0 || bone >= kBones || (path != "translation" && path != "rotation"))
            continue;
        const Json& sampler = anim["samplers"][static_cast<size_t>(ch["sampler"].Int(0))];
        std::vector<float> times, values;
        int tc = 0, vc = 0;
        if (!ReadFloats(gltf, bin, sampler["input"].Int(), &tc, &times) || !ReadFloats(gltf, bin, sampler["output"].Int(), &vc, &values) ||
            tc != 1 || values.size() != times.size() * vc)
            continue;
        Track& track = path == "translation" ? m_bones[bone].translation : m_bones[bone].rotation;
        track.times = times;
        track.values.resize(times.size());
        for (size_t k = 0; k < times.size(); ++k) {
            track.values[k] = { 0, 0, 0, 1 };
            for (int i = 0; i < vc && i < 4; ++i)
                track.values[k][i] = values[k * vc + i];
        }
        m_duration = std::max(m_duration, times.back());
    }

    // Which finger moves which bone: SteamVR's bone masks, one 0/1 line per bone.
    const char* masks[FingerCount] = { "bonemask_thumb.txt", "bonemask_index.txt", "bonemask_middle.txt", "bonemask_ring.txt", "bonemask_pinky.txt" };
    for (int f = 0; f < FingerCount; ++f) {
        std::ifstream m(anims / masks[f]);
        std::string line;
        for (int b = 0; b < kBones && std::getline(m, line); ++b) {
            if (line.find('1') != std::string::npos)
                m_bones[b].finger = f;
        }
    }
    if (m_duration <= 0.0f) {
        Log("finger tracking: no animation in %s", file.string().c_str());
        return false;
    }
    Log("finger tracking: loaded SteamVR's hand animation (%.2f s)", m_duration);
    return true;
}

void HandSkeleton::Pose(bool left, const float curl[FingerCount], vr::VRBoneTransform_t out[kBones]) const
{
    for (int b = 0; b < kBones; ++b) {
        const Bone& bone = m_bones[b];
        const float c = bone.finger >= 0 ? std::clamp(curl[bone.finger], 0.0f, 1.0f) : 0.0f;
        const float time = c * m_duration;
        float t[4] = { bone.t[0], bone.t[1], bone.t[2], 0 };
        float r[4] = { bone.r[0], bone.r[1], bone.r[2], bone.r[3] };
        if (!bone.translation.times.empty())
            Sample(bone.translation.times, bone.translation.values, false, time, t);
        if (!bone.rotation.times.empty())
            Sample(bone.rotation.times, bone.rotation.values, true, time, r);

        if (b == 1 || b >= 26) {
            // Valve's animation is authored facing the other way: its wrist sits 16 cm in
            // front of the controller with the fingers pointing back at the user. SteamVR's
            // skeleton points the hand forward (-Z). Turn the root's children 180 degrees
            // about Y: pos (-x, y, -z), rot = Ry(180) * q = (z, w, -x, -y).
            t[0] = -t[0];
            t[2] = -t[2];
            const float q[4] = { r[2], r[3], -r[0], -r[1] };
            std::memcpy(r, q, sizeof(q));
        }
        if (left) {
            // Left = mirror(right), with each bone's local axes re-chosen so they stay
            // right-handed. Worked out from SteamVR's left/right reference skeletons:
            //   wrist:                     pos (-x, y, z), rot (x, -y, -z, w)
            //   bones on the wrist / root: pos (-x, y, z), rot (w, -z, y, -x)
            //   deeper finger bones:       pos (-x, -y, -z), rot unchanged
            const bool onWristOrRoot = b == 2 || b == 6 || b == 11 || b == 16 || b == 21 || b >= 26;
            if (b == 1) {
                t[0] = -t[0];
                r[1] = -r[1];
                r[2] = -r[2];
            } else if (onWristOrRoot) {
                t[0] = -t[0];
                const float q[4] = { r[3], -r[2], r[1], -r[0] };
                std::memcpy(r, q, sizeof(q));
            } else if (b != 0) {
                t[0] = -t[0];
                t[1] = -t[1];
                t[2] = -t[2];
            }
        }
        out[b].position = { t[0], t[1], t[2], 1.0f };
        out[b].orientation = { r[3], r[0], r[1], r[2] }; // OpenVR stores w first
    }
}

} // namespace fvr
