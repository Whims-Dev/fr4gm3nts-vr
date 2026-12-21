// Where the wrist display sits: wrist.ini and the pose math.

#include "panel.h"

namespace panel {

WristSettings LoadWrist(const std::filesystem::path& folder)
{
    WristSettings w;
    for (int k = kCardAddon; k <= kCardMedia; ++k)
        w.cards[k].floating = true; // add-on panels and Now playing open in front of you unless sent to the wrist
    std::ifstream f(folder / "wrist.ini");
    bool sized = false;
    for (std::string line; std::getline(f, line);) {
        const size_t eq = line.find('=');
        if (eq == std::string::npos)
            continue;
        const std::string k = line.substr(0, eq);
        const float v = std::strtof(line.c_str() + eq + 1, nullptr);
        if (k == "hand") w.hand = v > 0.5f ? 1.0f : 0.0f;
        else if (k == "size") w.size = std::clamp(v, 5.0f, 25.0f);
        else if (k == "along") w.along = std::clamp(v, -5.0f, 30.0f);
        else if (k == "up") w.up = std::clamp(v, -10.0f, 15.0f);
        else if (k == "side") w.side = std::clamp(v, -10.0f, 10.0f);
        else if (k == "tilt") w.tilt = std::clamp(v, 0.0f, 90.0f);
        else if (k == "watch") w.watch = v > 0.5f;
        else if (k == "media") w.media = v > 0.5f;
        else if (k == "batteries") w.batteries = v > 0.5f;
        else if (k == "lyrics") w.lyrics = v > 0.5f;
        else if (k == "windows_follow") w.deskFollow = v > 0.5f;
        else if (k == "windows_touch") w.deskTouch = v > 0.5f;
        else if (k == "sky") w.hills = line.compare(eq + 1, 5, "hills") == 0;
        else if (k == "watch_size") w.watchSize = std::clamp(static_cast<int>(v + 0.5f), 0, 2), sized = true;
        else if (k == "look_to_show") w.lookToShow = v > 0.5f;
        else if (k == "photo") w.photo = v > 0.5f;
        else if (k == "photo_hold") w.photoHold = std::clamp(v, 0.3f, 1.5f);
        else if (k == "photo_sound") w.photoSound = v > 0.5f;
        else if (k == "photo_clipboard") w.photoClipboard = v > 0.5f;
        else if (k == "photo_show") w.photoShow = v > 0.5f;
        else if (k == "gifs") w.gifs = v > 0.5f;
        else if (k == "gif_seconds") w.gifSeconds = std::clamp(std::round(v), 3.0f, 20.0f);
        else if (k == "gif_fps") w.gifFps = std::clamp(static_cast<int>(v + 0.5f), 0, 2);
        else if (k == "gif_size") w.gifSize = std::clamp(static_cast<int>(v + 0.5f), 0, 2);
        else if (k == "gif_small") w.gifSmall = v > 0.5f;
        else if (k == "setup_done") w.setupDone = v > 0.5f;
        else if (k == "starred" || k == "unstarred") {
            std::vector<std::string>& list = k == "starred" ? w.starred : w.unstarred;
            std::istringstream keys(line.substr(eq + 1));
            for (std::string key; std::getline(keys, key, '|');)
                if (!key.empty())
                    list.push_back(key);
        }
        else if (k == "stats") w.cards[0].open = v > 0.5f; // (before cards had their own keys)
        else if (const size_t us = k.find('_'); k.rfind("card", 0) == 0 && us > 4 && us <= 7 && // (1-3 digits)
                 k.find_first_not_of("0123456789", 4) == us && std::atoi(k.c_str() + 4) < kCardCount) {
            // "card12_open": every digit up to the '_' (there are more than 10 cards)
            WristSettings::Card& c = w.cards[std::atoi(k.c_str() + 4)];
            const std::string field = k.substr(us + 1); // "card0_open" -> "open"
            if (field == "open") c.open = v > 0.5f;
            else if (field == "floating") c.floating = v > 0.5f;
            else if (field == "width") c.width = std::clamp(v, 0.12f, 2.5f);
            else if (field == "pose") {
                float* m = &c.pose[0][0];
                if (std::sscanf(line.c_str() + eq + 1, "%f %f %f %f %f %f %f %f %f %f %f %f", &m[0], &m[1], &m[2], &m[3], &m[4], &m[5],
                        &m[6], &m[7], &m[8], &m[9], &m[10], &m[11]) != 12)
                    c.floating = false;
            }
        }
        else if (k == "pose") {
            float* m = &w.pose[0][0];
            w.custom = std::sscanf(line.c_str() + eq + 1, "%f %f %f %f %f %f %f %f %f %f %f %f", &m[0], &m[1], &m[2], &m[3], &m[4],
                           &m[5], &m[6], &m[7], &m[8], &m[9], &m[10], &m[11]) == 12;
        }
    }
    if (!sized && w.lyrics) // (from before it had sizes: the lyrics showed on it)
        w.watchSize = 2;
    // Now playing has no place on the wrist (the watch shows the same player): one saved there
    // starts closed, and opens in front of you.
    if (!w.cards[kCardMedia].floating) {
        w.cards[kCardMedia].floating = true;
        w.cards[kCardMedia].open = false;
    }
    // The Files card only floats, and starts closed (whoever opens it says what it's for).
    w.cards[kCardFiles].floating = true;
    w.cards[kCardFiles].open = false;
    w.cards[kCardKeyboard].floating = true;
    w.cards[kCardKeyboard].open = false;
    w.cards[kCardPhoto].floating = true;
    w.cards[kCardPhoto].open = false;
    for (const int k : { kCardPopup, kCardAlerts, kCardVoice, kCardTalk, kCardWindows }) { // notifications: only float, start closed
        w.cards[k].floating = true;
        w.cards[k].open = false;
    }
    w.cards[kCardButtons].floating = w.cards[kCardButtons].open = false;
    return w;
}

void SaveWrist(const std::filesystem::path& folder, const WristSettings& w)
{
    std::ofstream f(folder / "wrist.ini");
    f << "# FragmentsVR wrist display (set on the Watch page)\n"
      << "hand=" << w.hand << "\nsize=" << w.size << "\nalong=" << w.along << "\nup=" << w.up << "\nside=" << w.side
      << "\ntilt=" << w.tilt << "\nwatch=" << w.watch << "\nmedia=" << w.media << "\nbatteries=" << w.batteries << "\nlyrics=" << w.lyrics
      << "\nwindows_follow=" << w.deskFollow << "\nwindows_touch=" << w.deskTouch << "\nsky=" << (w.hills ? "hills" : "city") << "\nwatch_size=" << w.watchSize << "\nlook_to_show=" << w.lookToShow << "\nphoto=" << w.photo << "\nphoto_hold=" << w.photoHold << "\nphoto_sound=" << w.photoSound
      << "\nphoto_clipboard=" << w.photoClipboard << "\nphoto_show=" << w.photoShow << "\ngifs=" << w.gifs << "\ngif_seconds=" << w.gifSeconds
      << "\ngif_fps=" << w.gifFps << "\ngif_size=" << w.gifSize << "\ngif_small=" << w.gifSmall << "\nsetup_done=" << w.setupDone << "\n";
    for (const auto& [name, list] : { std::pair{ "starred", &w.starred }, std::pair{ "unstarred", &w.unstarred } }) {
        f << name << "=";
        for (size_t i = 0; i < list->size(); ++i)
            f << (i ? "|" : "") << (*list)[i];
        f << "\n";
    }
    for (int i = 0; i < kCardCount; ++i) {
        const WristSettings::Card& c = w.cards[i];
        f << "card" << i << "_open=" << c.open << "\ncard" << i << "_floating=" << c.floating << "\ncard" << i << "_width=" << c.width
          << "\ncard" << i << "_pose=";
        for (int r = 0; r < 3; ++r)
            for (int col = 0; col < 4; ++col)
                f << c.pose[r][col] << (r == 2 && col == 3 ? "\n" : " ");
    }
    if (w.custom) {
        f << "pose=";
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 4; ++c)
                f << w.pose[r][c] << (r == 2 && c == 3 ? "\n" : " ");
    }
}

// Rigid transforms (rotation + translation) as OpenVR 3x4 matrices.
vr::HmdMatrix34_t Mul(const vr::HmdMatrix34_t& a, const vr::HmdMatrix34_t& b)
{
    vr::HmdMatrix34_t m{};
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 4; ++c)
            m.m[r][c] = a.m[r][0] * b.m[0][c] + a.m[r][1] * b.m[1][c] + a.m[r][2] * b.m[2][c];
        m.m[r][3] += a.m[r][3];
    }
    return m;
}

vr::HmdMatrix34_t Inverse(const vr::HmdMatrix34_t& a)
{
    vr::HmdMatrix34_t m{};
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            m.m[r][c] = a.m[c][r];
    for (int r = 0; r < 3; ++r)
        m.m[r][3] = -(m.m[r][0] * a.m[0][3] + m.m[r][1] * a.m[1][3] + m.m[r][2] * a.m[2][3]);
    return m;
}

// Between two rigid transforms: the turn `turn` of the way (quaternion blend), the position `move`
// of the way (may overshoot or undershoot 0..1, for eased motion).
vr::HmdMatrix34_t Blend(const vr::HmdMatrix34_t& a, const vr::HmdMatrix34_t& b, float turn, float move)
{
    auto toQuat = [](const vr::HmdMatrix34_t& m, float q[4]) { // w, x, y, z
        const float tr = m.m[0][0] + m.m[1][1] + m.m[2][2];
        if (tr > 0) {
            const float s = std::sqrt(tr + 1.0f) * 2;
            q[0] = 0.25f * s;
            q[1] = (m.m[2][1] - m.m[1][2]) / s;
            q[2] = (m.m[0][2] - m.m[2][0]) / s;
            q[3] = (m.m[1][0] - m.m[0][1]) / s;
        } else if (m.m[0][0] > m.m[1][1] && m.m[0][0] > m.m[2][2]) {
            const float s = std::sqrt(1.0f + m.m[0][0] - m.m[1][1] - m.m[2][2]) * 2;
            q[0] = (m.m[2][1] - m.m[1][2]) / s;
            q[1] = 0.25f * s;
            q[2] = (m.m[0][1] + m.m[1][0]) / s;
            q[3] = (m.m[0][2] + m.m[2][0]) / s;
        } else if (m.m[1][1] > m.m[2][2]) {
            const float s = std::sqrt(1.0f + m.m[1][1] - m.m[0][0] - m.m[2][2]) * 2;
            q[0] = (m.m[0][2] - m.m[2][0]) / s;
            q[1] = (m.m[0][1] + m.m[1][0]) / s;
            q[2] = 0.25f * s;
            q[3] = (m.m[1][2] + m.m[2][1]) / s;
        } else {
            const float s = std::sqrt(1.0f + m.m[2][2] - m.m[0][0] - m.m[1][1]) * 2;
            q[0] = (m.m[1][0] - m.m[0][1]) / s;
            q[1] = (m.m[0][2] + m.m[2][0]) / s;
            q[2] = (m.m[1][2] + m.m[2][1]) / s;
            q[3] = 0.25f * s;
        }
    };
    float qa[4], qb[4], q[4];
    toQuat(a, qa);
    toQuat(b, qb);
    const float dot = qa[0] * qb[0] + qa[1] * qb[1] + qa[2] * qb[2] + qa[3] * qb[3];
    const float sign = dot < 0 ? -1.0f : 1.0f; // the short way round
    float len = 0;
    for (int i = 0; i < 4; ++i) {
        q[i] = qa[i] + (sign * qb[i] - qa[i]) * turn;
        len += q[i] * q[i];
    }
    len = std::sqrt(len);
    for (float& v : q)
        v /= len;
    const float w = q[0], x = q[1], y = q[2], z = q[3];
    vr::HmdMatrix34_t m = { { { 1 - 2 * (y * y + z * z), 2 * (x * y - w * z), 2 * (x * z + w * y), 0 },
        { 2 * (x * y + w * z), 1 - 2 * (x * x + z * z), 2 * (y * z - w * x), 0 },
        { 2 * (x * z - w * y), 2 * (y * z + w * x), 1 - 2 * (x * x + y * y), 0 } } };
    for (int r = 0; r < 3; ++r)
        m.m[r][3] = a.m[r][3] + (b.m[r][3] - a.m[r][3]) * move;
    return m;
}

// The same placement on the other wrist: mirrored left/right.
void MirrorPose(float p[3][4])
{
    p[0][1] = -p[0][1];
    p[0][2] = -p[0][2];
    p[1][0] = -p[1][0];
    p[2][0] = -p[2][0];
    p[0][3] = -p[0][3];
}

// Wrist display pose relative to the controller (+Z toward you, +Y up): tilted back by
// `tilt` around X so it faces up toward your eyes.
vr::HmdMatrix34_t WristTransform(const WristSettings& w)
{
    if (w.custom) {
        vr::HmdMatrix34_t m;
        std::memcpy(m.m, w.pose, sizeof(m.m));
        return m;
    }
    const float a = -w.tilt * 3.14159265f / 180.0f, c = std::cos(a), sn = std::sin(a);
    const float side = (w.hand > 0.5f ? -1.0f : 1.0f) * w.side / 100.0f;
    return { { { 1, 0, 0, side }, { 0, c, -sn, w.up / 100.0f }, { 0, sn, c, w.along / 100.0f } } };
}

// The overlay itself: shifted so its first card (kHudAnchorY), not the texture's middle,
// sits where WristTransform says.
vr::HmdMatrix34_t HudOverlayTransform(const WristSettings& w)
{
    const float metersPerPixel = WatchWidth(w) / kHudWidth;
    const float up = (kHudHeight * 0.5f - kHudAnchorY) * metersPerPixel; // the anchor, above the middle
    const vr::HmdMatrix34_t shift = { { { 1, 0, 0, 0 }, { 0, 1, 0, -up }, { 0, 0, 1, 0 } } };
    return Mul(WristTransform(w), shift);
}

// A wrist card's overlay: same plane and scale as the wrist display, placed so its
// card (at the bottom of its texture) ends just above the watch card, whose top edge is
// `watchTop` pixels down the wrist display's texture.
vr::HmdMatrix34_t CardOverlayTransform(const WristSettings& w, int card, float watchTop)
{
    const float metersPerPixel = WatchWidth(w) / kHudWidth; // the same for both textures (same pixel width)
    const float centerPx = watchTop - 12 + 26 - CardH(card) * 0.5f; // in the wrist display's pixels
    const float up = (kHudHeight * 0.5f - centerPx) * metersPerPixel;
    const vr::HmdMatrix34_t shift = { { { 1, 0, 0, 0 }, { 0, 1, 0, up }, { 0, 0, 1, 0.001f } } }; // (a hair in front)
    return Mul(HudOverlayTransform(w), shift);
}

} // namespace panel
