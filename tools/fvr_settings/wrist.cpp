// Where the wrist display sits: wrist.ini and the pose math.

#include "panel.h"

namespace panel {

WristSettings LoadWrist(const std::filesystem::path& folder)
{
    WristSettings w;
    for (int k = kCardAddon; k < kCardCount; ++k)
        w.cards[k].floating = true; // add-on panels open in front of you unless sent to the wrist
    std::ifstream f(folder / "wrist.ini");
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
        else if (k == "look_to_show") w.lookToShow = v > 0.5f;
        else if (k == "stats") w.cards[0].open = v > 0.5f; // (before cards had their own keys)
        else if (k.rfind("card", 0) == 0 && k.size() > 5 && k[4] >= '0' && k[4] - '0' < kCardCount) {
            WristSettings::Card& c = w.cards[k[4] - '0'];
            const std::string field = k.substr(6); // "card0_open" -> "open"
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
    return w;
}

void SaveWrist(const std::filesystem::path& folder, const WristSettings& w)
{
    std::ofstream f(folder / "wrist.ini");
    f << "# FragmentsVR wrist display (set on the Add-ons page)\n"
      << "hand=" << w.hand << "\nsize=" << w.size << "\nalong=" << w.along << "\nup=" << w.up << "\nside=" << w.side
      << "\ntilt=" << w.tilt << "\nwatch=" << w.watch << "\nmedia=" << w.media << "\nbatteries=" << w.batteries
      << "\nlook_to_show=" << w.lookToShow << "\n";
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
    const float metersPerPixel = w.size / 100.0f / kHudWidth;
    const float up = (kHudHeight * 0.5f - kHudAnchorY) * metersPerPixel; // the anchor, above the middle
    const vr::HmdMatrix34_t shift = { { { 1, 0, 0, 0 }, { 0, 1, 0, -up }, { 0, 0, 1, 0 } } };
    return Mul(WristTransform(w), shift);
}

// The performance card's overlay: same plane and scale as the wrist display, placed so its
// card (at the bottom of its texture) ends just above the watch card, whose top edge is
// `watchTop` pixels down the wrist display's texture.
vr::HmdMatrix34_t StatsOverlayTransform(const WristSettings& w, float watchTop)
{
    const float metersPerPixel = w.size / 100.0f / kHudWidth; // the same for both textures (same pixel width)
    const float centerPx = watchTop - 12 + 26 - kStatsHeight * 0.5f; // in the wrist display's pixels
    const float up = (kHudHeight * 0.5f - centerPx) * metersPerPixel;
    const vr::HmdMatrix34_t shift = { { { 1, 0, 0, 0 }, { 0, 1, 0, up }, { 0, 0, 1, 0.001f } } }; // (a hair in front)
    return Mul(HudOverlayTransform(w), shift);
}

} // namespace panel
