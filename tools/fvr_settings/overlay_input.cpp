// SteamVR mode: the controllers' lasers on the watch, its cards and your windows: pointing, pressing, dragging,
// resizing and typing (Overlay::Pointers, once a turn).

#include "overlay.h"
#include "moves.h"
#include "desk.h"
#include "dock.h"
#include "thumbs.h"
#include "photo.h"
#include "alerts.h"

namespace panel {

void Overlay::Pointers()
{
    const int wearHand = ui.wrist.hand > 0.5f ? 1 : 0;
    vr::TrackedDeviceIndex_t handDev[2] = {
        vr::VRSystem()->GetTrackedDeviceIndexForControllerRole(vr::TrackedControllerRole_LeftHand),
        vr::VRSystem()->GetTrackedDeviceIndexForControllerRole(vr::TrackedControllerRole_RightHand),
    };
    // Where everything will be when this frame reaches your eyes, as SteamVR draws the
    // controllers: so pointers and resizing keep up instead of trailing.
    vr::TrackedDevicePose_t poses[vr::k_unMaxTrackedDeviceCount];
    vr::VRSystem()->GetDeviceToAbsoluteTrackingPose(vr::TrackingUniverseStanding, SecondsToPhotons(), poses, vr::k_unMaxTrackedDeviceCount);
    auto valid = [&](vr::TrackedDeviceIndex_t d) { return d < vr::k_unMaxTrackedDeviceCount && poses[d].bPoseIsValid; };
    if (valid(vr::k_unTrackedDeviceIndex_Hmd)) {
        headNow = poses[vr::k_unTrackedDeviceIndex_Hmd].mDeviceToAbsoluteTracking;
        headNowValid = true;
    }
    const vr::TrackedDeviceIndex_t wearer = handDev[wearHand];
    const vr::HmdMatrix34_t H = valid(wearer) ? poses[wearer].mDeviceToAbsoluteTracking : vr::HmdMatrix34_t{};
    bool anyFloating = false;
    for (int k = 0; k < kCardCount; ++k)
        anyFloating |= (ui.wrist.watch || IsFreeCard(k)) && ui.wrist.cards[k].open && ui.wrist.cards[k].floating;

    // Controller input from our driver (always: the frame gesture can start any time).
    float in[8] = {};
    unsigned buttons[2] = {};
    {
        const char* reply = gripsReply;
        std::sscanf(reply, "%f %f %f %f %f %f %f %f %u %u", &in[0], &in[1], &in[2], &in[3], &in[4], &in[5], &in[6], &in[7], &buttons[0],
            &buttons[1]);
        // Newer drivers end with the gaze: after 10 numbers and 3 poses of 8, "valid x y z".
        const char* p = reply;
        int field = 0;
        float g[4] = {};
        while (*p && field < 38) {
            char* end = nullptr;
            const float x = std::strtof(p, &end);
            if (end == p)
                break;
            if (field >= 34)
                g[field - 34] = x;
            ++field;
            p = end;
        }
        if (field == 38 && g[0] > 0.5f) {
            gazeDir[0] = g[1], gazeDir[1] = g[2], gazeDir[2] = g[3];
            gazeAt = media::SteadyNow();
        }
    }
    const float grip[2] = { in[0], in[1] }, stickY[2] = { in[5], in[7] };
    float trigger[2] = { in[2], in[3] };
    {
        photo::Input pin;
        for (int h = 0; h < 2; ++h) {
            pin.valid[h] = valid(handDev[h]);
            pin.device[h] = handDev[h];
            if (pin.valid[h])
                pin.hand[h] = poses[handDev[h]].mDeviceToAbsoluteTracking;
            pin.grip[h] = grip[h];
            pin.trigger[h] = trigger[h];
            pin.buttons[h] = buttons[h];
            pin.laserOk[h] = pin.valid[h];
            if (pin.valid[h])
                pin.laser[h] = Mul(pin.hand[h], tipOffset[h]); // (the same laser the cards use)
        }
        if (valid(vr::k_unTrackedDeviceIndex_Hmd))
            pin.head = poses[vr::k_unTrackedDeviceIndex_Hmd].mDeviceToAbsoluteTracking;
        else
            pin.valid[0] = pin.valid[1] = false;
        pin.blocked = ui.wristGrabbed || dashboardOpen;
        for (int k = 0; k < kCardCount; ++k)
            pin.blocked |= cardRt[k].holder >= 0 || cardRt[k].scaler >= 0;
        {
            static constexpr double kSteps[3] = { 0.10, 0.06, 0.04 };
            static constexpr int kSizes[3] = { 480, 720, 960 };
            const WristSettings& w = ui.wrist;
            camera.Set({ w.photo, w.photoHold, w.photoSound, w.photoClipboard, w.photoShow, w.gifs, w.gifSeconds, kSteps[w.gifFps], kSizes[w.gifSize],
                w.gifSmall });
        }
        camera.Update(pin, std::chrono::duration<double>(now.time_since_epoch()).count());
        cameraBusy = camera.Busy() || (grip[0] > 0.3f && grip[1] > 0.3f);
        for (int h = 0; h < 2; ++h)
            if (camera.OwnsTrigger(h)) // (stopping a recording mustn't press a card behind it)
                trigger[h] = 0;
        const std::string said = camera.TakeMessage();
        if (said == "photo")
            Log("photo: taken");
        if (said == "deleted" && ui.files.IsOpen()) { // (the Files card shows it gone)
            ui.files.Refresh();
            ++cardRt[kCardFiles].version;
        }
    }
    auto driver = [](const char* cmd) {
        // A "hold" lasts 300 ms per button in the driver: the same one again within 100 ms changes nothing, and each
        // ask is a blocking round trip through vrserver (pointing at things asked 2-4 times a turn).
        if (std::strncmp(cmd, "hold ", 5) == 0) {
            static std::map<std::string, Clock::time_point> sent;
            const Clock::time_point t = Clock::now();
            auto [it, fresh] = sent.try_emplace(cmd, t);
            if (!fresh && t - it->second < std::chrono::milliseconds(100))
                return;
            it->second = t;
        }
        char reply[16];
        if (vr::IVRDebug* debug = vr::VRDebug())
            debug->DriverDebugRequest(vr::k_unTrackedDeviceIndex_Hmd, cmd, reply, sizeof(reply));
    };
    auto buzz = [&](int hand) { driver(hand ? "buzz 1" : "buzz 0"); };

    // Fade in while you look at it (always shown while the SteamVR menu is open).
    float target = 1.0f;
    if (hudShown && valid(wearer) && valid(vr::k_unTrackedDeviceIndex_Hmd) && ui.wrist.lookToShow && !dashboardOpen) {
        const vr::HmdMatrix34_t anchor = Mul(H, WristTransform(ui.wrist));
        const vr::HmdMatrix34_t& E = poses[vr::k_unTrackedDeviceIndex_Hmd].mDeviceToAbsoluteTracking;
        float v[3] = { E.m[0][3] - anchor.m[0][3], E.m[1][3] - anchor.m[1][3], E.m[2][3] - anchor.m[2][3] };
        const float len = std::max(1e-4f, std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]));
        const float facing = (anchor.m[0][2] * v[0] + anchor.m[1][2] * v[1] + anchor.m[2][2] * v[2]) / len;
        target = facing > 0.57f ? 1.0f : 0.0f; // facing your eyes within ~55 degrees
    }
    if (hudShown) {
        const float dt = std::min(0.1f, std::chrono::duration<float>(now - lastFade).count());
        hudAlpha = hudAlpha < 0 ? target : target > hudAlpha ? std::min(target, hudAlpha + dt * 6.0f) : std::max(target, hudAlpha - dt * 4.0f);
        const float show = hudAlpha * camera.Others(); // (gone while the viewfinder takes its shot)
        if (std::fabs(show - hudSent) > 0.001f || (show != hudSent && (show == 0 || show == 1))) {
            hudSent = show;
            vr::VROverlay()->SetOverlayAlpha(hud, show);
        }
    }
    const float dt = std::min(0.1f, std::chrono::duration<float>(now - lastFade).count());
    lastFade = now;

    ui.levelsForWatch = ui.wrist.watch && hudShown && hudAlpha > 0.5f; // the mic button's glow

    // What can be pointed at: [0] the wrist display, [1 + k] card k.
    struct Target
    {
        bool on = false;
        vr::HmdMatrix34_t world{};
        float widthM = 0, texW = 0, texH = 0, range = 0;
        int onlyHand = -1; // the hand not wearing the watch, for things on the wrist
    } targets[1 + kCardCount];
    const bool here = camera.Others() > 0.5f; // (faded away for the viewfinder: nothing to point at)
    targets[0] = { here && hudShown && valid(wearer) && hudAlpha > 0.5f, Mul(H, HudOverlayTransform(ui.wrist)), WatchWidth(ui.wrist),
        static_cast<float>(kHudWidth), static_cast<float>(kHudHeight), kPointerRange, 1 - wearHand };
    for (int k = 0; k < kCardCount; ++k) {
        const WristSettings::Card& c = ui.wrist.cards[k];
        Target& t = targets[1 + k];
        if (!here || !cardRt[k].shown || !c.open || (!ui.wrist.watch && !IsFreeCard(k)))
            continue;
        t.texW = static_cast<float>(CardW(k));
        t.texH = static_cast<float>(CardH(k));
        if ((k == kCardTalk || (k == kCardVoice && voiceHeadLocked)) && valid(vr::k_unTrackedDeviceIndex_Hmd)) {
            t.on = true; // (riding the headset, like the pop-up below)
            t.world = Mul(poses[vr::k_unTrackedDeviceIndex_Hmd].mDeviceToAbsoluteTracking,
                k == kCardTalk ? HeadOffset(kTalkSide, kTalkUp, kTalkAhead) : HeadOffset(kVoiceLookSide, kVoiceLookUp, kTalkAhead));
            t.widthM = k == kCardTalk ? kTalkWidth : kVoiceLookWidth;
            t.range = kFloatRange;
        } else if (k == kCardPopup && popHead && valid(vr::k_unTrackedDeviceIndex_Hmd)) {
            // Riding the headset: where it is this frame (kept in its card too, for anything that reads it).
            t.on = true;
            t.world = Mul(poses[vr::k_unTrackedDeviceIndex_Hmd].mDeviceToAbsoluteTracking, EyePopupOffset());
            std::memcpy(ui.wrist.cards[k].pose, t.world.m, sizeof(t.world.m));
            t.widthM = c.width;
            t.range = kFloatRange;
        } else if (c.floating) {
            t.on = true;
            std::memcpy(t.world.m, c.pose, sizeof(c.pose));
            t.widthM = c.width;
            t.range = kFloatRange;
        } else {
            t.on = valid(wearer) && hudAlpha > 0.5f && cardRt[k].placedTop >= 0;
            t.world = Mul(H, CardOverlayTransform(ui.wrist, k, cardRt[k].placedTop));
            t.widthM = WatchWidth(ui.wrist) * kStatsWidth / kHudWidth;
            t.range = kPointerRange;
            t.onlyHand = 1 - wearHand;
        }
    }

    // Each hand's laser: the nearest thing it points at.
    struct Hit
    {
        int target = -1;
        float u = 0, v = 0, t = 0;
    } hit[2];
    // What each hand's ray did with each target this frame (logged on a trigger pull, to
    // find out why cards on the wrist sometimes stop taking presses): 0 = skipped (off,
    // other hand), 1 = behind / not aimed at, 2 = aimed at but outside the card, 3 = hit.
    struct RayNote { int what = 0; float u = 0, v = 0, t = 0; } rayNote[2][1 + kCardCount];
    vr::HmdMatrix34_t handPose[2]{};
    for (int h = 0; h < 2; ++h) {
        if (!valid(handDev[h]))
            continue;
        handPose[h] = poses[handDev[h]].mDeviceToAbsoluteTracking;
        if (handDev[h] != tipDevice[h] || (!tipFound[h] && now - tipTried > std::chrono::seconds(3))) {
            tipDevice[h] = handDev[h];
            tipTried = now;
            tipFound[h] = ControllerTip(handDev[h], h == 1, &tipOffset[h]);
            Log("watch: %s pointer aims from %s", h ? "right" : "left",
                tipFound[h] ? "the controller's laser tip" : "the controller's front (no tip found)");
        }
        const vr::HmdMatrix34_t T = Mul(handPose[h], tipOffset[h]);
        for (int i = 0; i < 1 + kCardCount; ++i) {
            const Target& tg = targets[i];
            if (!tg.on || (tg.onlyHand >= 0 && tg.onlyHand != h))
                continue;
            const vr::HmdMatrix34_t L = Inverse(tg.world);
            float o[3], d[3]; // the ray in the target's own coordinates
            for (int r = 0; r < 3; ++r) {
                o[r] = L.m[r][0] * T.m[0][3] + L.m[r][1] * T.m[1][3] + L.m[r][2] * T.m[2][3] + L.m[r][3];
                d[r] = -(L.m[r][0] * T.m[0][2] + L.m[r][1] * T.m[1][2] + L.m[r][2] * T.m[2][2]);
            }
            if (!(o[2] > -0.03f && d[2] < -0.05f)) {
                rayNote[h][i].what = 1;
                continue; // behind it, or not aiming at it
            }
            const float t = -o[2] / d[2];
            const float heightM = tg.widthM * tg.texH / tg.texW;
            const float u = ((o[0] + d[0] * t) / tg.widthM + 0.5f) * tg.texW, v = (0.5f - (o[1] + d[1] * t) / heightM) * tg.texH;
            // Only over a card itself (the rest of the image is see-through): the
            // watch's / add-ons' cards on the wrist display, or this card.
            auto over = [&](const ImVec4& r) { return r.z > r.x && u > r.x && u < r.z && v > r.y && v < r.w; };
            const bool inside = i > 0 ? over(ui.cards[i - 1].rect) : over(ui.hudCards[0]) || over(ui.hudCards[1]);
            rayNote[h][i] = { inside && t > -0.03f && t < tg.range ? 3 : 2, u, v, t };
            if (inside && t > -0.03f && t < tg.range && (hit[h].target < 0 || t < hit[h].t))
                hit[h] = { i, u, v, t };
        }
    }
    // Your PC's windows: whatever each laser reaches first, a card or a window, has it.
    bool deskHas[2] = {};
    {
        desk::Desk::Frame df;
        df.dt = dt;
        for (int h = 0; h < 2; ++h) {
            df.hand[h] = valid(handDev[h]);
            df.device[h] = handDev[h];
            df.pose[h] = handPose[h];
            df.tip[h] = Mul(handPose[h], tipOffset[h]);
            df.trigger[h] = trigger[h];
            df.grip[h] = grip[h];
            df.stickY[h] = stickY[h];
            df.stickClick[h] = (buttons[h] & (1u << 4)) != 0; // proto::ButtonStickClick
            bool busy = moves.Holds(h) || scrubHand == h || cropHand == h || filesHand == h || voiceHand == h;
            for (const CardRuntime& rt : cardRt)
                busy |= rt.holder == h || rt.scaler == h;
            df.other[h] = busy ? -1.0f : hit[h].target >= 0 ? hit[h].t : 1e9f;
        }
        df.headValid = valid(vr::k_unTrackedDeviceIndex_Hmd);
        df.head = headNow;
        df.alpha = camera.Others();
        df.blocked = dashboardOpen || ui.wristGrabbed || camera.Busy();
        df.follow = ui.wrist.deskFollow && deskKeys < 0; // (they hold still over the keyboard)
        const desk::Desk::Result dr = desk.Update(df);
        for (int h = 0; h < 2; ++h) {
            deskHas[h] = dr.owns[h];
            if (dr.owns[h])
                hit[h] = Hit();
            if (dr.hold[h]) {
                char cmd[32];
                snprintf(cmd, sizeof(cmd), "hold %d %u", h, dr.hold[h]);
                driver(cmd);
            }
            if (dr.buzz[h])
                buzz(h);
        }
        if (dr.save && dr.touch != ui.wrist.deskTouch) {
            ui.wrist.deskTouch = dr.touch;
            SaveWristFile();
        }
        if (dr.picker) {
            PlaceInFront(kCardWindows, 0.0f);
            g_cardCloseAt[kCardWindows] = 0;
            ui.wrist.cards[kCardWindows].open = true;
            ++cardRt[kCardWindows].version;
        }
        if (dr.keyboard >= 0 && deskKeys == dr.keyboard) {
            ui.keyboard.Close(); // (again: away)
        } else if (const desk::Window* w = dr.keyboard >= 0 ? desk.Find(dr.keyboard) : nullptr) {
            keys::Request kr;
            kr.raw = [this, id = w->id](int code, wchar_t character, bool shift, bool ctrl, bool alt, bool win) { desk.Type(id, code, character, { shift, ctrl, alt, win }); };
            kr.closed = [this] { deskKeys = -1; };
            if (ui.keyboard.IsOpen())
                ui.keyboard.Close();
            ui.keyboard.Open(std::move(kr));
            deskKeys = w->id;
            const float width = std::clamp(w->width * 0.8f, 0.45f, 0.75f), mPerPx = width / CardW(kCardKeyboard);
            PlaceUnder(kCardKeyboard, w->world.m, mPerPx, w->width * w->h / std::max(1, w->w) * 0.5f + 0.09f + CardH(kCardKeyboard) * 0.5f * mPerPx, 0.22f);
            g_cardCloseAt[kCardKeyboard] = 0;
            ui.wrist.cards[kCardKeyboard].open = true;
            ++cardRt[kCardKeyboard].version;
            Log("keyboard: opened for a window");
        }
        if (const desk::Window* w = deskKeys >= 0 ? desk.Find(deskKeys) : nullptr; deskKeys >= 0 && (!w || w->hidden))
            ui.keyboard.Close();
        desk.WantList(ui.wrist.cards[kCardWindows].open);
        if (desk.Windows().empty() && ui.watchPage == Ui::PageWindows)
            ui.watchPage = Ui::PageNone, ++watchVersion;
        if (ui.voice.kind != discord::Voice::InCall && ui.watchPage == Ui::PageVoice)
            ui.watchPage = Ui::PageNone, ++watchVersion;
        if (desk.Version() != deskSeen) {
            deskSeen = desk.Version();
            ++watchVersion;
            ++cardRt[kCardWindows].version;
        }
    }
    for (int h = 0; h < 2; ++h)
        aimsAtFloatingCard[h] = deskHas[h] || hit[h].target >= 1 && ui.wrist.cards[hit[h].target - 1].floating;
    auto pointedBy = [&](int i) { // the hand pointing at target i (the nearer if both), or -1
        int best = -1;
        for (int h = 0; h < 2; ++h)
            if (hit[h].target == i && (best < 0 || hit[h].t < hit[best].t))
                best = h;
        return best;
    };
    auto inButton = [](const ImVec4& b, float u, float v, float margin) {
        return b.z > b.x && u > b.x - margin && u < b.z + margin && v > b.y - margin && v < b.w + margin;
    };

    WatchMoves::Frame mf;
    mf.dt = dt;
    mf.watch = targets[0].on && !ui.wristGrabbed;
    mf.wearer = wearer;
    mf.wearerPose = H;
    mf.overlay = targets[0].world;
    mf.widthM = targets[0].widthM;
    for (int h = 0; h < 2; ++h) {
        mf.hand[h] = valid(handDev[h]);
        mf.tip[h] = Mul(handPose[h], tipOffset[h]);
        mf.trigger[h] = trigger[h];
        mf.aims[h] = h != wearHand && rayNote[h][0].what >= 2;
        mf.u[h] = rayNote[h][0].u;
        mf.v[h] = rayNote[h][0].v;
    }
    mf.headValid = headNowValid;
    mf.head = headNow;

    // The pointer dots and what they're on: the watch's own buttons, the cards' header
    // buttons, and add-on buttons (on the wrist display: surface 0; on the add-on
    // panel card: surface 1). Each hand has its own dot and presses what it's on.
    auto findAddonButton = [&](int surface, float u, float v) {
        for (size_t j = 0; j < ui.addonButtons.size(); ++j)
            if (ui.addonButtons[j].surface == surface && inButton(ui.addonButtons[j].rect, u, v, 4))
                return static_cast<int>(j);
        return -1;
    };
    int handButton[2] = { -1, -1 }; // the watch / card header button each hand is on
    int handAddon[2] = { -1, -1 };  // the add-on button each hand is on
    int handMedia[2] = { -1, -1 };  // the Now playing card's media target each hand is on
    {
        // The wrist display: only the hand not wearing it points there, so one dot.
        const int h = pointedBy(0);
        const bool on = h >= 0;
        const float u = on ? hit[h].u : 0, v = on ? hit[h].v : 0, depth = on ? hit[h].t : 0;
        if (on != ui.cursorOn || (on && (std::fabs(u - ui.cursor.x) > 1.0f || std::fabs(v - ui.cursor.y) > 1.0f ||
                                            std::fabs(depth - ui.cursorDepth) > 0.002f))) {
            ui.cursorOn = on;
            ui.cursor = ImVec2(u, v);
            ui.cursorDepth = depth;
            ++watchVersion;
        }
        int hover = -1;
        for (int b = 0; on && b < kWatchButtons; ++b)
            if (inButton(ui.watchButtons[b], u, v, 5))
                hover = b;
        if (hover != ui.watchHover) {
            ui.watchHover = hover;
            ++watchVersion;
        }
        if (on) {
            handButton[h] = hover;
            if (hover < 0)
                handAddon[h] = findAddonButton(0, u, v);
        }
    }
    for (int k = 0; k < kCardCount; ++k) {
        Ui::CardView& view = ui.cards[k];
        int anyHover = -1;
        for (int h = 0; h < 2; ++h) {
            const bool on = hit[h].target == 1 + k;
            const float u = on ? hit[h].u : 0, v = on ? hit[h].v : 0, depth = on ? hit[h].t : 0;
            if (on != view.cursorOn[h] || (on && (std::fabs(u - view.cursor[h].x) > 1.0f || std::fabs(v - view.cursor[h].y) > 1.0f ||
                                                     std::fabs(depth - view.cursorDepth[h]) > 0.004f))) {
                view.cursorOn[h] = on;
                view.cursor[h] = ImVec2(u, v);
                view.cursorDepth[h] = depth;
                ++cardRt[k].version;
            }
            int hover = -1;
            for (int b = 0; on && b < 2; ++b)
                if (inButton(view.buttons[b], u, v, 4))
                    hover = b;
            if (hover != view.handHover[h]) {
                view.handHover[h] = hover;
                ++cardRt[k].version;
            }
            int mhover = -1; // the Now playing card's media buttons / bar, the soundboard's pads, the Files card's targets
            for (int b = 0; on && hover < 0 && (k == kCardMedia ? b <= kWatchMediaCard : k == kCardSound ? b < kCardTargets : k == kCardPhoto ? b < kPhotoTargets : k == kCardPopup ? b < kPopupTargets : (k == kCardAlerts ? b < kListTargets : k == kCardVoice && b < kVoiceTargets)); ++b)
                if (view.media[b].z > view.media[b].x && inButton(view.media[b], u, v, 5))
                    mhover = b;
            for (int b = 0; on && hover < 0 && k == kCardFiles && b < static_cast<int>(ui.files.targets.size()); ++b)
                if (inButton(ui.files.targets[b].rect, u, v, 2))
                    mhover = b;
            for (int b = 0; on && hover < 0 && k == kCardWindows && b < static_cast<int>(ui.deskTargets.size()); ++b)
                if (inButton(ui.deskTargets[b].rect, u, v, 2))
                    mhover = b;
            for (int b = 0; on && hover < 0 && k == kCardButtons && b < static_cast<int>(ui.buttonTiles.size()); ++b)
                if (inButton(ui.buttonTiles[b].rect, u, v, 2))
                    mhover = b;
            if (on && hover < 0 && k == kCardKeyboard) {
                // Keys are small: the one you're on stays until you're well onto another
                // (no flicker at the edges), and the gaps between keys count for the nearest.
                const auto& kt = ui.keyboard.targets;
                const int was = view.mediaHover[h];
                if (was >= 0 && was < static_cast<int>(kt.size()) && inButton(kt[was].rect, u, v, 9))
                    mhover = was;
                for (int b = 0; mhover < 0 && b < static_cast<int>(kt.size()); ++b)
                    if (inButton(kt[b].rect, u, v, 4.5f))
                        mhover = b;
            }
            if (mhover != view.mediaHover[h]) {
                view.mediaHover[h] = mhover;
                ++cardRt[k].version;
            }
            if (on) {
                handButton[h] = hover;
                handMedia[h] = mhover;
                if (hover < 0 && IsAddonCard(k))
                    handAddon[h] = findAddonButton(k, u, v);
            }
            if (hover >= 0)
                anyHover = hover;
        }
        view.hover = anyHover;
    }

    // Eye mode: where the eyes meet the pop-up (its pixels), and the button they snap to.
    // Eyes are only good to ~2 degrees (~3 cm, ~50 px here), so the nearest button within
    // reach lights up rather than only the one exactly under the gaze.
    const bool eyesFresh = gazeAt > 0 && media::SteadyNow() - gazeAt < 0.3;
    int eyeButton = -1;
    {
        Ui::CardView& view = ui.cards[kCardPopup];
        const Target& tg = targets[1 + kCardPopup];
        bool on = false;
        float u = 0, v = 0;
        if (popEyes && eyesFresh && tg.on && valid(vr::k_unTrackedDeviceIndex_Hmd)) {
            const vr::HmdMatrix34_t& E = poses[vr::k_unTrackedDeviceIndex_Hmd].mDeviceToAbsoluteTracking;
            float w[3];
            for (int r = 0; r < 3; ++r)
                w[r] = E.m[r][0] * gazeDir[0] + E.m[r][1] * gazeDir[1] + E.m[r][2] * gazeDir[2];
            const vr::HmdMatrix34_t L = Inverse(tg.world);
            float o[3], d[3];
            for (int r = 0; r < 3; ++r) {
                o[r] = L.m[r][0] * E.m[0][3] + L.m[r][1] * E.m[1][3] + L.m[r][2] * E.m[2][3] + L.m[r][3];
                d[r] = L.m[r][0] * w[0] + L.m[r][1] * w[1] + L.m[r][2] * w[2];
            }
            if (o[2] > 0.05f && d[2] < -0.05f) {
                const float t = -o[2] / d[2];
                const float heightM = tg.widthM * tg.texH / tg.texW;
                u = ((o[0] + d[0] * t) / tg.widthM + 0.5f) * tg.texW;
                v = (0.5f - (o[1] + d[1] * t) / heightM) * tg.texH;
                const ImVec4& r = view.rect;
                constexpr float kSlack = 70; // (px, ~1.4 degrees: the eyes are less exact this far out)
                on = r.z > r.x && u > r.x - kSlack && u < r.z + kSlack && v > r.y - kSlack && v < r.w + kSlack;
            }
        }
        if (on) {
            float best = 70; // px from a button's edge
            for (int b = 0; b < kPopupTargets; ++b) {
                const ImVec4& br = view.media[b];
                if (br.z <= br.x)
                    continue;
                const float dx = std::max({ br.x - u, 0.0f, u - br.z }), dy = std::max({ br.y - v, 0.0f, v - br.w });
                const float dist = std::sqrt(dx * dx + dy * dy);
                if (dist < best)
                    best = dist, eyeButton = b;
            }
        }
        if (on != view.eyeOn || eyeButton != view.eyeHover || (on && (std::fabs(u - view.eye.x) > 3 || std::fabs(v - view.eye.y) > 3))) {
            view.eyeOn = on;
            view.eye = ImVec2(u, v);
            view.eyeHover = eyeButton;
            ++cardRt[kCardPopup].version;
        }
        // A hand's trigger / grip is ours only once the pop-up has opened (1 s of looking at the chip,
        // see kEyeOpenSeconds), and only if it was let go while the eyes were on it. A glance at the
        // chip takes nothing from the game.
        const bool eyeOpen = ui.popup.phase == Ui::Popup::Card;
        for (int h = 0; h < 2; ++h) {
            eyeTrigArmed[h] = eyeOpen && eyeButton >= 0 && hit[h].target < 0 && (eyeTrigArmed[h] || trigger[h] < 0.3f);
            eyeGripArmed[h] = eyeOpen && on && hit[h].target < 0 && (eyeGripArmed[h] || grip[h] < 0.3f);
        }
    }
    // The talking list (kCardTalk) and the Voice card opened from it: where the eyes meet them (their pixels),
    // like the pop-up above. A second on the list opens the card in its spot; on the card, the eyes pick a
    // button for the trigger (Mute, Deafen); 1.2 s looking elsewhere turns it back into the list.
    int voiceEyeButton = -1, listEyeButton = -1;
    {
        auto gazeUV = [&](int k, float& u, float& v) {
            const Target& tg = targets[1 + k];
            if (!eyesFresh || !tg.on || !valid(vr::k_unTrackedDeviceIndex_Hmd))
                return false;
            const vr::HmdMatrix34_t& E = poses[vr::k_unTrackedDeviceIndex_Hmd].mDeviceToAbsoluteTracking;
            float w[3];
            for (int r = 0; r < 3; ++r)
                w[r] = E.m[r][0] * gazeDir[0] + E.m[r][1] * gazeDir[1] + E.m[r][2] * gazeDir[2];
            const vr::HmdMatrix34_t L = Inverse(tg.world);
            float o[3], d[3];
            for (int r = 0; r < 3; ++r) {
                o[r] = L.m[r][0] * E.m[0][3] + L.m[r][1] * E.m[1][3] + L.m[r][2] * E.m[2][3] + L.m[r][3];
                d[r] = L.m[r][0] * w[0] + L.m[r][1] * w[1] + L.m[r][2] * w[2];
            }
            if (o[2] <= 0.05f || d[2] >= -0.05f)
                return false;
            const float t = -o[2] / d[2];
            u = ((o[0] + d[0] * t) / tg.widthM + 0.5f) * tg.texW;
            v = (0.5f - (o[1] + d[1] * t) / (tg.widthM * tg.texH / tg.texW)) * tg.texH;
            return true;
        };
        auto inRect = [](const ImVec4& r, float u, float v, float slack) {
            return r.z > r.x && u > r.x - slack && u < r.z + slack && v > r.y - slack && v < r.w + slack;
        };
        float u = 0, v = 0;
        if (ui.wrist.cards[kCardTalk].open) {
            const bool looked = (gazeUV(kCardTalk, u, v) && inRect(ui.cards[kCardTalk].rect, u, v, 60)) || pointedBy(1 + kCardTalk) >= 0;
            talkLook = looked && camera.Others() > 0.5f ? talkLook + dt : 0.0f;
            const float shown = std::clamp(talkLook, 0.0f, 1.0f);
            if (shown != ui.talkLook) { // (the chip fills while you look: every frame then)
                ui.talkLook = shown;
                ++cardRt[kCardTalk].version;
            }
            if (talkLook > 1.0f) { // (kEyeOpenSeconds, like the pop-up)
                Log("voice: opened with a look");
                talkLook = 0;
                voiceAway = 0;
                voiceByLook = true;
                voiceHeadLocked = true;
                WristSettings::Card& vc = ui.wrist.cards[kCardVoice];
                vc.floating = true;
                vc.open = true;
                g_cardCloseAt[kCardVoice] = 0;
                ui.wrist.cards[kCardTalk].open = false;
                ui.talkLook = 0;
                ++cardRt[kCardVoice].version;
                ++cardRt[kCardTalk].version;
            }
        } else {
            talkLook = 0;
            ui.talkLook = 0;
        }
        Ui::CardView& view = ui.cards[kCardVoice];
        bool on = false;
        if (voiceByLook && ui.wrist.cards[kCardVoice].open) {
            on = gazeUV(kCardVoice, u, v) && inRect(view.rect, u, v, 60);
            if (on) {
                float best = 60; // px from a button's edge
                for (int b = 0; b <= kVoiceClose; ++b) {
                    const ImVec4& br = b == kVoiceClose ? view.buttons[1] : view.media[b];
                    if (br.z <= br.x)
                        continue;
                    const float dx = std::max({ br.x - u, 0.0f, u - br.z }), dy = std::max({ br.y - v, 0.0f, v - br.w });
                    const float dist = std::sqrt(dx * dx + dy * dy);
                    if (dist < best)
                        best = dist, voiceEyeButton = b;
                }
            }
            voiceAway = on || pointedBy(1 + kCardVoice) >= 0 ? 0.0f : voiceAway + dt;
            if (voiceAway > 1.2f) { // looked away: back into the list
                Log("voice: folded back into the list");
                voiceByLook = false;
                g_cardCloseAt[kCardVoice] = media::SteadyNow();
                ui.wrist.cards[kCardVoice].open = false;
                on = false;
                voiceEyeButton = -1;
            }
        }
        if (on != view.eyeOn || voiceEyeButton != view.eyeHover || (on && (std::fabs(u - view.eye.x) > 3 || std::fabs(v - view.eye.y) > 3))) {
            view.eyeOn = on;
            view.eye = ImVec2(u, v);
            view.eyeHover = voiceEyeButton;
            ++cardRt[kCardVoice].version;
        }
        // The trigger is ours only once your eyes are on a button, and only if it was let go there.
        for (int h = 0; h < 2; ++h)
            voiceTrigArmed[h] = voiceByLook && voiceEyeButton >= 0 && hit[h].target < 0 && (voiceTrigArmed[h] || trigger[h] < 0.3f);

        // The notification list (kCardAlerts), however it was opened: a second of looking wakes it, then the
        // eyes pick a button for the trigger, like the pop-up; 1.2 s looking elsewhere and it sleeps again.
        // It stays open: it's closed with its x. The pop-up and the Voice card go first where they overlap.
        Ui::CardView& list = ui.cards[kCardAlerts];
        const bool listOpen = ui.wrist.cards[kCardAlerts].open && !CardClosing(kCardAlerts) && alertStore.Get().eyes;
        const bool listLooked = listOpen && !ui.cards[kCardPopup].eyeOn && !view.eyeOn && gazeUV(kCardAlerts, u, v) && inRect(list.rect, u, v, 40);
        listLook = listLooked ? std::min(listLook + dt, 10.0f) : 0.0f;
        listAway = listLooked ? 0.0f : std::min(listAway + dt, 10.0f);
        if (!listOpen || listAway > 1.2f)
            listAwake = false;
        else if (!listAwake && listLook > 1.0f) { // (kEyeOpenSeconds)
            listAwake = true;
            Log("notify: list: eyes on it");
        }
        const bool listOn = listAwake && listLooked;
        if (listOn) {
            float best = 45; // px from a button's edge (~2 degrees: this card is nearer than the pop-up)
            for (int b = 0; b <= kListClose; ++b) {
                const ImVec4& br = b == kListClose ? list.buttons[1] : list.media[b];
                if (br.z <= br.x)
                    continue;
                const float dx = std::max({ br.x - u, 0.0f, u - br.z }), dy = std::max({ br.y - v, 0.0f, v - br.w });
                const float dist = std::sqrt(dx * dx + dy * dy);
                if (dist < best)
                    best = dist, listEyeButton = b;
            }
        }
        if (listOn != list.eyeOn || listEyeButton != list.eyeHover || (listOn && (std::fabs(u - list.eye.x) > 3 || std::fabs(v - list.eye.y) > 3))) {
            list.eyeOn = listOn;
            list.eye = ImVec2(u, v);
            list.eyeHover = listEyeButton;
            ++cardRt[kCardAlerts].version;
        }
        for (int h = 0; h < 2; ++h)
            listTrigArmed[h] = listEyeButton >= 0 && hit[h].target < 0 && (listTrigArmed[h] || trigger[h] < 0.3f);
    }
    auto redrawPanels = [&] { // (add-on buttons live on the panel cards too)
        for (int k = kCardAddon; k < kCardAddon + kPanelSlots; ++k)
            ++cardRt[k].version;
    };
    for (int h = 0; h < 2; ++h)
        if (handAddon[h] != ui.addonHover[h]) {
            ui.addonHover[h] = handAddon[h];
            ++watchVersion;
            redrawPanels();
        }

    // ---- A notification popping up in front of you (kCardPopup): a chip first, low in your
    // view; pointing at it, or looking at it for half a second, opens it into the card.
    // It leaves when its ring runs out (8 s, paused while you point at it or read it). One
    // at a time: newer ones wait their turn (the newest 3; the rest are just in the list).
    {
        constexpr float kPopSeconds = 8.0f, kEyeSeconds = 20.0f;
        constexpr float kEyeOpenSeconds = 1.0f; // eye mode: looking this long opens it (2026-12-09, user; was 0.3)
        Ui::Popup& pop = ui.popup;
        const double at = media::SteadyNow();
        auto setPhase = [&](Ui::Popup::Phase ph) {
            pop.phase = ph;
            pop.phaseAt = at;
            ++cardRt[kCardPopup].version;
        };
        for (const uint64_t id : alertStore.TakeFresh()) {
            if (id == pop.id && (pop.phase == Ui::Popup::Chip || pop.phase == Ui::Popup::Card)) {
                popLeft = pop.eyes ? kEyeSeconds : kPopSeconds; // the one showing came again (x2): it stays longer
                ++cardRt[kCardPopup].version;
            } else if (std::find(popQueue.begin(), popQueue.end(), id) == popQueue.end()) {
                popQueue.push_back(id);
            }
        }
        while (popQueue.size() > 3)
            popQueue.pop_front();
        if (!alertStore.Get().popup)
            popQueue.clear();
        WristSettings::Card& pc = ui.wrist.cards[kCardPopup];
        // An add-on says you're busy (a chase, a round): new ones wait in the queue (and the list).
        // So does the viewfinder while it takes its shot (everything's faded away then).
        const bool holding = camera.Others() < 1 || (alertStore.Get().quietBusy && !addonHost.Busy().empty());
        while (pop.phase == Ui::Popup::None && !popQueue.empty() && !holding) {
            const uint64_t id = popQueue.front();
            popQueue.pop_front();
            const alerts::Alert* al = alertStore.Find(id);
            if (!al || alertStore.Muted(al->app))
                continue;
            pop.id = id;
            pop.opened = false;
            pop.folded = false;
            pop.ring = 1;
            popLeft = kPopSeconds;
            popLook = 0;
            popAway = 0;
            // Eye mode: at the left edge, out of the way (waits longer there: 20 s).
            popEyes = pop.eyes = alertStore.Get().eyes && eyesFresh;
            popHead = popEyes && alertStore.Get().eyesFollow;
            if (pop.eyes)
                popLeft = kEyeSeconds;
            PlaceInFront(kCardPopup, pop.eyes ? kEyePopSide : 0.0f);
            g_cardCloseAt[kCardPopup] = 0;
            pc.open = true;
            setPhase(Ui::Popup::Chip);
            Log("notify: pop-up (%s)", al->source == alerts::Source::Windows ? "Windows" : al->source == alerts::Source::Apps ? "an app" : "an add-on");
        }
        if (pop.more != static_cast<int>(popQueue.size())) {
            pop.more = static_cast<int>(popQueue.size());
            ++cardRt[kCardPopup].version;
        }
        if (pop.phase != Ui::Popup::None) {
            const bool exists = alertStore.Find(pop.id) != nullptr; // (cleared, or pushed out of the list)
            const bool pointed = pointedBy(1 + kCardPopup) >= 0;
            // Looking at it: your head's forward within ~9 degrees of its middle (eye mode: your eyes on it).
            bool looked = pop.eyes && ui.cards[kCardPopup].eyeOn;
            if (!pop.eyes && cardRt[kCardPopup].shown && valid(vr::k_unTrackedDeviceIndex_Hmd)) {
                const vr::HmdMatrix34_t& E = poses[vr::k_unTrackedDeviceIndex_Hmd].mDeviceToAbsoluteTracking;
                float v[3] = { pc.pose[0][3] - E.m[0][3], pc.pose[1][3] - E.m[1][3], pc.pose[2][3] - E.m[2][3] };
                const float len = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
                if (len > 0.05f)
                    looked = -(E.m[0][2] * v[0] + E.m[1][2] * v[1] + E.m[2][2] * v[2]) / len > 0.988f;
            }
            if (camera.Others() < 0.5f) { // (hidden for the viewfinder: it waits)
                looked = false;
                popLeft += dt;
            }
            popLook = looked ? popLook + dt : 0.0f;
            popAway = looked || pointed || camera.Others() < 0.5f ? 0.0f : popAway + dt;
            const float total = pop.eyes ? kEyeSeconds : kPopSeconds;
            if (pop.eyes && (pop.phase == Ui::Popup::Chip || pop.phase == Ui::Popup::Card)) {
                // Grip (squeezed while your eyes are on it) puts it away; the game doesn't get that squeeze.
                for (int h = 0; h < 2; ++h)
                    if (eyeGripArmed[h]) {
                        driver(h ? "hold 1 4" : "hold 0 4");
                        if (grip[h] > 0.75f) {
                            buzz(h);
                            Log("notify: pop-up put away with a look and grip");
                            setPhase(Ui::Popup::Leaving);
                            break;
                        }
                    }
            }
            if (pop.phase == Ui::Popup::Leaving) {
            } else if (!exists) {
                setPhase(Ui::Popup::Leaving);
            } else if (pop.eyes && pop.phase == Ui::Popup::Card && popAway > 1.2f) {
                // Looked away: it folds back into the chip, which waits out the rest of its time (a look
                // opens it again). 2026-12-09, user: closing on a look away made the card's ring pointless.
                pop.opened = false;
                pop.folded = true;
                popLook = 0;
                setPhase(Ui::Popup::Chip);
            } else if (pop.phase == Ui::Popup::Chip && at - pop.phaseAt > 0.25 && (pointed || popLook > (pop.eyes ? kEyeOpenSeconds : 0.5f))) {
                pop.opened = true;
                pop.folded = false;
                popLeft = total;
                alertStore.MarkRead(pop.id);
                setPhase(Ui::Popup::Card);
            }
            if (pop.phase == Ui::Popup::Chip || pop.phase == Ui::Popup::Card) {
                if (!pointed && !(pop.phase == Ui::Popup::Card && looked))
                    popLeft -= dt;
                const float ring = std::clamp(popLeft / total, 0.0f, 1.0f);
                if (std::floor(ring * 90) != std::floor(pop.ring * 90)) { // (~11 redraws a second)
                    pop.ring = ring;
                    ++cardRt[kCardPopup].version;
                }
                if (popLeft <= 0)
                    setPhase(Ui::Popup::Leaving);
            } else if (pop.phase == Ui::Popup::Leaving && at - pop.phaseAt > 0.32) {
                pc.open = false;
                pop.phase = Ui::Popup::None;
                pop.id = 0;
                ++cardRt[kCardPopup].version;
            }
        }
    }

    // Opening a card on the wrist puts any other wrist card away (they share the spot).
    // An add-on's own: closing it tells the add-on, once its turn-off has played (above).
    auto closePanelCard = [&](int k) {
        if (addonHost.PanelAt(k - kCardAddon).panel && !addonClosePending[k - kCardAddon]) {
            addonClosePending[k - kCardAddon] = true;
            g_cardCloseAt[k] = media::SteadyNow();
        }
    };
    auto openCard = [&](int k, bool open) {
        if (IsAddonCard(k)) {
            if (!open)
                closePanelCard(k);
        } else {
            if (!open && ui.wrist.cards[k].open && cardRt[k].shown)
                g_cardCloseAt[k] = media::SteadyNow(); // switches off like an old TV
            if (open)
                g_cardCloseAt[k] = 0;
            ui.wrist.cards[k].open = open;
        }
        if (open && !ui.wrist.cards[k].floating)
            for (int j = 0; j < kCardCount; ++j)
                if (j != k && !ui.wrist.cards[j].floating && ui.wrist.cards[j].open) {
                    if (IsAddonCard(j)) {
                        closePanelCard(j);
                    } else {
                        if (cardRt[j].shown)
                            g_cardCloseAt[j] = media::SteadyNow();
                        ui.wrist.cards[j].open = false;
                    }
                }
        SaveWristFile();
        ++watchVersion;
    };

    // A media button / the progress bar pressed, on the watch or the Now playing card:
    // `bar` is the bar's rectangle and `u` the pointer, in the same pixels.
    auto pressMedia = [&](int button, const ImVec4& bar, float u) {
        static const char* const kNames[] = { "previous", "play/pause", "next", "performance", "progress bar", "now playing card", "mic", "soundboard" };
        Log("watch: pressed %s", kNames[button]);
        if (button == kWatchSeek) { // jump to where the pointer is on the bar
            media::NowPlaying& m = ui.watch.media;
            const double f = std::clamp((u - bar.x) / std::max(1.0f, bar.z - bar.x), 0.0f, 1.0f);
            if (ui.player && m.duration > 0) {
                ui.player->Send(media::Command::Seek, f * m.duration);
                m.position = f * m.duration; // show it right away; the real one follows
                m.positionAt = media::SteadyNow();
            }
        } else if (button < 3 && ui.player) {
            ui.player->Send(button == 0 ? media::Command::Previous : button == 1 ? media::Command::PlayPause : media::Command::Next);
            if (button == 1) // show the new state right away; the real one follows
                ui.watch.media.playing = !ui.watch.media.playing;
        }
        ++watchVersion;
        ++cardRt[kCardMedia].version;
    };

    // One of FragmentsVR's own watch buttons, pressed on the watch or on the Buttons card.
    auto pressWatchButton = [&](int button) {
        if (button == kWatchStats) {
            Log("watch: pressed performance");
            openCard(kCardStats, !ui.wrist.cards[kCardStats].open);
        } else if (button == kWatchMic) {
            if (SettingRow* r = FindSetting(link, "micMuted")) {
                r->value = ui.micMuted ? 0.0f : 1.0f;
                link.Set(*r);
                ui.micMuted = !ui.micMuted;
                Log("watch: mic %s", ui.micMuted ? "muted" : "live");
            }
        } else if (button == kWatchAlerts) {
            Log("watch: pressed notifications");
            if (ui.wrist.cards[kCardAlerts].open)
                openCard(kCardAlerts, false);
            else
                ui.alertsWanted = true;
        } else if (button == kWatchVoice) {
            Log("watch: pressed voice");
            if (ui.wrist.cards[kCardVoice].open) {
                openCard(kCardVoice, false);
                voiceByLook = false;
            } else {
                voiceByLook = false;
                voiceHeadLocked = false; // (in front of you, in the room)
                PlaceInFront(kCardVoice, 0.0f);
                openCard(kCardVoice, true);
            }
        } else if (button == kWatchSound) {
            Log("watch: pressed soundboard");
            openCard(kCardSound, !ui.wrist.cards[kCardSound].open);
        } else if (button == kWatchWindows) {
            Log("watch: pressed windows");
            if (!ui.wrist.cards[kCardWindows].open)
                PlaceInFront(kCardWindows, 0.0f);
            openCard(kCardWindows, !ui.wrist.cards[kCardWindows].open);
        } else if (button == kWatchMore) {
            Log("watch: pressed buttons");
            openCard(kCardButtons, !ui.wrist.cards[kCardButtons].open);
        } else if (button == kWatchMediaCard) {
            Log("watch: pressed now playing card");
            WristSettings::Card& c = ui.wrist.cards[kCardMedia];
            if (c.open) {
                openCard(kCardMedia, false);
            } else {
                if (c.floating)
                    PlaceInFront(kCardMedia, 0.0f); // in front of you, for reading the lyrics
                openCard(kCardMedia, true);
            }
        }
        ++watchVersion;
    };

    // ... and what it does on the watch itself: Windows and Voice open their page there.
    auto pressOnWatch = [&](int button, int h) {
        const int page = button == kWatchWindows ? Ui::PageWindows : button == kWatchVoice ? Ui::PageVoice : Ui::PageNone;
        if (page && !(page == Ui::PageWindows && desk.Windows().empty())) {
            ui.watchPage = ui.watchPage == page ? Ui::PageNone : page;
            ui.leaveAskUntil = 0;
            ++watchVersion;
            return;
        }
        if (button < kWatchPage) {
            pressWatchButton(button);
            return;
        }
        const int i = button - kWatchPage;
        if (ui.watchPage == Ui::PageWindows) {
            if (i == kPageBring) {
                desk.BringAll();
            } else if (i == kPageHide) {
                desk.Shown() ? desk.HideAll() : desk.BringAll();
            } else if (i == kPageAdd || (i == 5 && desk.Windows().size() > 6)) {
                if (!ui.wrist.cards[kCardWindows].open)
                    pressWatchButton(kWatchWindows);
            } else if (i < static_cast<int>(desk.Windows().size())) {
                desk.ToggleHidden(desk.Windows()[i]->id);
            }
        } else if (ui.watchPage == Ui::PageVoice) {
            if (i == kPageDeafen) {
                Log("voice: Deafen pressed on the watch");
                discordVoice.PressDeaf();
            } else if (i == kPageLeave) { // (asks once: there's no undo)
                if (ui.leaveAskUntil > media::SteadyNow()) {
                    Log("voice: leaving the call");
                    discordVoice.Leave();
                    ui.leaveAskUntil = 0;
                } else {
                    ui.leaveAskUntil = media::SteadyNow() + 3;
                }
            } else if (i < kPageFriends && voiceHand < 0) {
                int row = 0;
                for (const discord::Member& m : ui.voice.members)
                    if (!m.me && row++ == i) {
                        ui.voiceDrag = m.id;
                        ui.voiceDragVolume = m.volume;
                        voiceHand = h;
                        voiceRow = i;
                    }
            }
        }
        ++watchVersion;
    };
    if (voiceHand >= 0) { // a friend's volume follows the laser along its bar
        const int h = voiceHand;
        const ImVec4 bar = ui.watchButtons[kWatchPage + voiceRow];
        const bool held = trigger[h] > 0.3f && valid(handDev[h]) && bar.z > bar.x;
        const float before = ui.voiceDragVolume;
        if (held) {
            driver(h ? "hold 1 2" : "hold 0 2");
            if (rayNote[h][0].what >= 2) {
                const float v = std::clamp((rayNote[h][0].u - bar.x - 10) / std::max(1.0f, bar.z - bar.x - 20), 0.0f, 1.0f) * 200;
                ui.voiceDragVolume = std::fabs(v - 100) < 6 ? 100.0f : std::round(v); // (100% is easy to find)
            }
        }
        if (!held || (ui.voiceDragVolume != before && now - voiceSentAt > std::chrono::milliseconds(120))) {
            discordVoice.SetVolume(ui.voiceDrag, ui.voiceDragVolume);
            voiceSentAt = now;
        }
        if (ui.voiceDragVolume != before || !held)
            ++watchVersion;
        if (!held) {
            voiceHand = voiceRow = -1;
            ui.voiceDrag.clear();
        }
    }

    for (int h = 0; h < 2; ++h) { // what each hand is on, on the keyboard, frame by frame
        if (trigger[h] > 0.15f) // (the squeeze has started: from here the laser may dip)
            continue;
        keyTrail[h][keyTrailAt[h]] = { hit[h].target == 1 + kCardKeyboard ? handMedia[h] : -1, now };
        keyTrailAt[h] = (keyTrailAt[h] + 1) % kKeyTrail;
    }
    // The crop frame: an edge, a corner or (inside it) all of it follows the laser while the trigger's held.
    if (Ui::PhotoView& pv = ui.photoView; pv.cropping) {
        for (int h = 0; h < 2; ++h) { // what each laser is on lights up
            const int on = cropHand == h ? cropGrab : hit[h].target == 1 + kCardPhoto && handMedia[h] == kPhotoCropArea ? CropGrab(pv, hit[h].u, hit[h].v) : 0;
            if (on != pv.cropGrab[h]) {
                pv.cropGrab[h] = on;
                ++cardRt[kCardPhoto].version;
            }
        }
        if (cropHand >= 0) {
            const int h = cropHand;
            if (trigger[h] > 0.3f && valid(handDev[h])) {
                driver(h ? "hold 1 2" : "hold 0 2");
                if (hit[h].target == 1 + kCardPhoto) {
                    const ImVec4& r = pv.picture;
                    const caption::Part next = DragCrop(cropWas, cropGrab, (hit[h].u - cropFrom.x) / std::max(1.0f, r.z - r.x), (hit[h].v - cropFrom.y) / std::max(1.0f, r.w - r.y));
                    if (std::memcmp(&next, &pv.part, sizeof(next)) != 0) {
                        pv.part = next;
                        ++cardRt[kCardPhoto].version;
                    }
                }
            } else {
                cropHand = -1;
            }
        }
    } else {
        cropHand = -1;
    }
    // Dragging the soundboard's progress bar or volume bar: the knob follows the laser
    // along the bar (even off its ends), and the sound / volume follows the knob.
    if (scrubHand >= 0) {
        const int h = scrubHand;
        const bool seek = scrubTarget == kSoundSeek;
        float& value = seek ? ui.soundScrub : ui.soundVolumeDrag;
        const ImVec4& r = ui.cards[kCardSound].media[scrubTarget];
        const bool held = trigger[h] > 0.3f && valid(handDev[h]) && r.z > r.x;
        if (held) {
            driver(h ? "hold 1 2" : "hold 0 2");
            if (hit[h].target == 1 + kCardSound) {
                const float f = SoundBarValue(r, scrubTarget, hit[h].u);
                if (std::fabs(f - value) > 0.0005f) {
                    value = f;
                    ++cardRt[kCardSound].version;
                }
            }
        }
        if (value >= 0 && value != scrubSent && (!held || now - scrubSentAt > std::chrono::milliseconds(seek ? 120 : 80))) {
            if (seek)
                board.SeekPlaying(value);
            else
                board.SetVolume(value);
            scrubSent = value;
            scrubSentAt = now;
        }
        if (!held) {
            scrubHand = scrubTarget = -1;
            ui.soundScrub = ui.soundVolumeDrag = -1;
            ++cardRt[kCardSound].version;
        }
    }

    // Trigger presses: each hand acts on what its own laser is on. While it's on one
    // of our buttons, games don't see that trigger (no shooting while changing songs).
    for (int h = 0; h < 2; ++h) { // (see RayNote) one line per trigger pull near the watch or a card
        if (!(trigger[h] > 0.7f && !triggerWasDown[h]))
            continue;
        bool aimedNear = false;
        for (int i = 0; i <= kCardCount; ++i)
            aimedNear |= rayNote[h][i].what >= 2;
        if (!aimedNear)
            continue;
        char line[1024];
        int at = snprintf(line, sizeof(line), "press: %s hand on %d (button %d media %d) wear %d alpha %.2f |", h ? "right" : "left", hit[h].target,
            handButton[h], handMedia[h], wearHand, hudAlpha);
        for (int i = 0; i <= kCardCount && at < static_cast<int>(sizeof(line)) - 120; ++i) {
            const Target& tg = targets[i];
            const RayNote& n = rayNote[h][i];
            if (i > 0 && !ui.wrist.cards[i - 1].open && !cardRt[i - 1].shown)
                continue;
            const ImVec4 r = i > 0 ? ui.cards[i - 1].rect : ui.hudCards[0];
            at += snprintf(line + at, sizeof(line) - at, " [%d on%d %s%s shown%d top%.0f ray%d u%.0f v%.0f t%.3f rect %.0f,%.0f-%.0f,%.0f]", i,
                tg.on ? 1 : 0, i > 0 && ui.wrist.cards[i - 1].floating ? "float" : "wrist", i > 0 && ui.wrist.cards[i - 1].open ? "" : " closed",
                i > 0 ? (cardRt[i - 1].shown ? 1 : 0) : 1, i > 0 ? cardRt[i - 1].placedTop : 0.0f, n.what, n.u, n.v, n.t, r.x, r.y, r.z, r.w);
        }
        Log("%s", line);
    }
    for (int h = 0; h < 2; ++h) {
        const bool pulled = trigger[h] > 0.7f && !triggerWasDown[h];
        triggerWasDown[h] = trigger[h] > 0.7f || (triggerWasDown[h] && trigger[h] > 0.3f);
        // Eye mode: a hand aimed at nothing presses the pop-up button your eyes are on.
        const bool byEye = !deskHas[h] && hit[h].target < 0 && eyeButton >= 0 && eyeTrigArmed[h];
        // ... or the Voice card button they're on (opened by a look at the talking list).
        const bool byEyeVoice = !byEye && !deskHas[h] && hit[h].target < 0 && voiceEyeButton >= 0 && voiceTrigArmed[h];
        // ... or the notification list's.
        const bool byEyeList = !byEye && !deskHas[h] && !byEyeVoice && hit[h].target < 0 && listEyeButton >= 0 && listTrigArmed[h];
        if (byEye)
            handMedia[h] = eyeButton;
        if (byEyeVoice)
            handMedia[h] = voiceEyeButton;
        if (byEyeList)
            handMedia[h] = listEyeButton;
        const int i = byEye ? 1 + kCardPopup : byEyeVoice ? 1 + kCardVoice : byEyeList ? 1 + kCardAlerts : hit[h].target;
        const int button = handButton[h];
        const bool onAddonButton = handAddon[h] >= 0;
        if (i < 0 || (button < 0 && !onAddonButton && handMedia[h] < 0))
            continue;
        driver(h ? "hold 1 2" : "hold 0 2");
        if (trigger[h] < 0.3f)
            keyHeld[h] = -1;
        if (!pulled) {
            // A key held down types again: after 0.45 s, about 16 times a second.
            if (i == 1 + kCardKeyboard && keyHeld[h] >= 0 && keyHeld[h] == handMedia[h] && ui.keyboard.Repeats(keyHeld[h])) {
                const float held = std::chrono::duration<float>(now - keyHeldAtHand[h]).count();
                const int want = held < 0.45f ? 0 : 1 + static_cast<int>((held - 0.45f) / 0.06f);
                for (int n = 0; keyRepeats[h] < want && n < 3; ++n, ++keyRepeats[h])
                    ui.keyboard.Press(keyHeld[h]);
                keyRepeats[h] = std::max(keyRepeats[h], want - 0);
                ++cardRt[kCardKeyboard].version;
            }
            continue;
        }
        buzz(h);
        if (onAddonButton) { // the add-on's own button: its on_button(id) runs
            const Ui::AddonButton b = ui.addonButtons[handAddon[h]];
            Log("watch: pressed %s's \"%s\"", b.addon->fileName.c_str(), b.id.c_str());
            addonHost.PressButton(*b.addon, b.id);
            ui.addonPress = handAddon[h];
            pressedAt = now;
            ++watchVersion;
            redrawPanels();
        } else if (handMedia[h] >= 0 && i == 1 + kCardSound) { // on the soundboard card
            Ui::CardView& view = ui.cards[kCardSound];
            const int t = handMedia[h];
            if (ui.soundEdit)
                ui.soundEditAt = media::SteadyNow(); // (still being used)
            if (t < kSoundPads) {
                const int s = SoundPadIndex(ui, t);
                if (s >= 0 && ui.soundEdit) { // removing: the first tap asks, the second removes
                    const std::string& file = ui.sounds[s].file;
                    if (ui.soundAsk == file) {
                        Log("soundboard: removing %s", ui.sounds[s].name.c_str());
                        board.RemoveFile(board.Folder() / std::filesystem::path(reinterpret_cast<const char8_t*>(file.c_str())));
                        ui.soundAsk.clear();
                    } else {
                        ui.soundAsk = file;
                        ui.soundAskAt = media::SteadyNow();
                    }
                } else if (s >= 0) {
                    Log("soundboard: %s", ui.sounds[s].name.c_str());
                    board.Play(s);
                } else if (s == kPadAdd) { // the Files card, in front of you
                    ui.soundFilesWanted = true;
                } else if (s == kPadMore) {
                    ui.soundPage = (ui.soundPage + 1) % SoundPages(ui);
                }
            } else if (t == kSoundAdd) { // the header's "+": the Files card, in front of you
                Log("watch: soundboard card: add sounds");
                ui.soundFilesWanted = true;
            } else if (t == kSoundPageBack) {
                const int pages = SoundPages(ui);
                ui.soundPage = (ui.soundPage % pages + pages - 1) % pages;
            } else if (t == kSoundStop) {
                board.StopAll();
            } else if ((t == kSoundVolume || t == kSoundSeek) && scrubHand < 0) { // jump there, and follow the laser while held
                float& value = t == kSoundSeek ? ui.soundScrub : ui.soundVolumeDrag;
                value = SoundBarValue(view.media[t], t, hit[h].u);
                if (t == kSoundSeek)
                    board.SeekPlaying(value);
                else
                    board.SetVolume(value);
                scrubSent = value;
                scrubSentAt = now;
                scrubHand = h;
                scrubTarget = t;
            } else if (t == kSoundHear) {
                board.SetHearToo(!board.HearToo());
            } else if (t == kSoundPause) {
                board.TogglePause();
            } else if (t == kSoundEdit) {
                ui.soundEdit = !ui.soundEdit;
                ui.soundEditAt = media::SteadyNow();
                ui.soundAsk.clear();
                Log("soundboard: edit %s", ui.soundEdit ? "on" : "off");
            }
            view.mediaPress = t;
            cardPressedAt = now;
            ++cardRt[kCardSound].version;
        } else if (handMedia[h] >= 0 && i == 1 + kCardFiles) { // on the Files card
            const bool row = handMedia[h] < static_cast<int>(ui.files.targets.size()) && ui.files.targets[handMedia[h]].kind == files::Spot::Row;
            if (row && !ui.files.MenuOpen())
                continue; // (rows: pressed when the trigger is let go, see the list code below)
            ui.files.Press(handMedia[h]);
            ui.cards[kCardFiles].mediaPress = handMedia[h];
            cardPressedAt = now;
            ++cardRt[kCardFiles].version;
        } else if (handMedia[h] >= 0 && i == 1 + kCardKeyboard) { // on the keyboard
            // Squeezing the trigger dips the laser a little: press the key you were on
            // just before the squeeze started (the last one seen with the trigger let go,
            // if that was within 0.3 s), not the one the squeeze moved you onto.
            int key = handMedia[h];
            const KeyAim& lastAim = keyTrail[h][(keyTrailAt[h] + kKeyTrail - 1) % kKeyTrail];
            if (lastAim.key >= 0 && now - lastAim.at < std::chrono::milliseconds(300))
                key = lastAim.key;
            handMedia[h] = key;
            ui.keyboard.Press(key);
            ui.cards[kCardKeyboard].mediaPress = key;
            keyHeld[h] = key;
            keyHeldAtHand[h] = now;
            keyRepeats[h] = 0;
            cardPressedAt = now;
            ++cardRt[kCardKeyboard].version;
        } else if (handMedia[h] >= 0 && i == 1 + kCardPhoto) { // on the photo card
            Ui::PhotoView& pv = ui.photoView;
            const int t = handMedia[h];
            const double at = media::SteadyNow();
            if (t == kPhotoPrev || t == kPhotoNext) {
                pv.index = std::clamp(pv.index + (t == kPhotoNext ? 1 : -1), 0, std::max(0, static_cast<int>(pv.list.size()) - 1));
                pv.deleteArmedUntil = 0;
                pv.message.clear();
            } else if (t == kPhotoCaption) {
                (pv.captioning ? captionMake : captionWanted) = !pv.captioning || !pv.words.Text().empty();
            } else if (t == kPhotoCancel) {
                pv.captioning = pv.cropping = false;
            } else if (t == kPhotoCrop) {
                if (pv.cropping) {
                    cropMake = true;
                } else if (!pv.job) {
                    pv.cropping = true;
                    pv.part = {};
                    pv.deleteArmedUntil = 0;
                    pv.message.clear();
                    Log("photo: cropping");
                }
            } else if (t == kPhotoCropArea) {
                if (const int grab = CropGrab(pv, hit[h].u, hit[h].v)) { // (the other hand can take over)
                    cropHand = h;
                    cropGrab = grab;
                    cropFrom = ImVec2(hit[h].u, hit[h].v);
                    cropWas = pv.part;
                }
            } else if (const std::filesystem::path* p = pv.Current(); p && t == kPhotoCopy) {
                const bool ok = photo::CopyFileToClipboard(*p);
                pv.message = ok ? "Copied: paste it anywhere" : "Couldn't copy that picture";
                pv.messageAt = at;
                Log("photo: %s %s", ok ? "copied" : "couldn't copy", Utf8(p->filename().c_str()).c_str());
            } else if (p && t == kPhotoDelete) {
                if (pv.deleteArmedUntil > at) { // the second press: to the Recycle Bin
                    const std::filesystem::path gone = *p;
                    const bool ok = photo::RecycleFile(gone);
                    Log("photo: %s %s", ok ? "deleted (Recycle Bin)" : "couldn't delete", Utf8(gone.filename().c_str()).c_str());
                    pv.deleteArmedUntil = 0;
                    if (ok) {
                        pv.list.erase(pv.list.begin() + pv.index);
                        pv.index = std::min(pv.index, std::max(0, static_cast<int>(pv.list.size()) - 1));
                        pv.message = "Deleted: it's in the Recycle Bin";
                        ui.files.Refresh();
                        if (pv.list.empty()) { // nothing left to show
                            g_cardCloseAt[kCardPhoto] = at;
                            ui.wrist.cards[kCardPhoto].open = false;
                        }
                    } else {
                        pv.message = "Couldn't delete that picture";
                    }
                    pv.messageAt = at;
                } else {
                    pv.deleteArmedUntil = at + 3.0;
                }
            }
            ui.cards[kCardPhoto].mediaPress = t;
            cardPressedAt = now;
            ++cardRt[kCardPhoto].version;
        } else if (handMedia[h] >= 0 && i == 1 + kCardPopup) { // the pop-up's buttons
            const int t = handMedia[h];
            if (const alerts::Alert* al = alertStore.Find(ui.popup.id)) {
                const std::string app = al->app;
                if (t == kPopupMute) {
                    alertStore.Mute(app, 60);
                    popQueue.erase(std::remove_if(popQueue.begin(), popQueue.end(), [&](uint64_t id) {
                        const alerts::Alert* o = alertStore.Find(id);
                        return o && o->app == app;
                    }), popQueue.end());
                    Log("notify: pop-up: muted that app for 1 h");
                } else if (t == kPopupList) {
                    ui.alertsWanted = true;
                }
            }
            ui.popup.phase = Ui::Popup::Leaving;
            ui.popup.phaseAt = media::SteadyNow();
            ui.cards[kCardPopup].mediaPress = t;
            cardPressedAt = now;
            ++cardRt[kCardPopup].version;
        } else if (handMedia[h] >= 0 && i == 1 + kCardVoice) { // the voice card: mute, deafen, connect
            const int t = handMedia[h];
            if (t == kVoiceMute) {
                Log("voice: Mute pressed (%s)", ui.voice.selfDeaf ? "undeafens" : ui.voice.selfMute ? "unmutes" : "mutes");
                discordVoice.PressMute();
            } else if (t == kVoiceDeaf) {
                Log("voice: Deafen pressed (%s)", ui.voice.selfDeaf ? "undeafens" : "deafens");
                discordVoice.PressDeaf();
            } else if (t == kVoiceConnect) {
                discordVoice.AuthorizeAgain();
                Log("voice: asking Discord again");
            } else if (t == kVoiceClose) { // (the x, by eye)
                Log("voice: closed with a look");
                voiceByLook = false;
                openCard(kCardVoice, false);
                ui.cards[kCardVoice].eyeOn = false;
                ui.cards[kCardVoice].eyeHover = -1;
            }
            ui.cards[kCardVoice].mediaPress = t;
            cardPressedAt = now;
            ++cardRt[kCardVoice].version;
        } else if (handMedia[h] >= 0 && i == 1 + kCardAlerts) { // the list card's tabs, Clear all, Unmute, switches
            const int t = handMedia[h];
            alerts::Settings s = alertStore.Get();
            if (t == kListClose) { // (the x, by eye)
                Log("notify: list closed with a look");
                openCard(kCardAlerts, false);
            } else if (t < kListClear) {
                ui.alertsTab = t - kListTabs;
            } else if (t == kListClear) {
                alertStore.Clear();
                Log("notify: list cleared");
            } else if (t == kListUnmute) {
                const int64_t unixNow = static_cast<int64_t>(std::time(nullptr));
                for (const auto& [app, until] : s.mutedUntil)
                    if (until > unixNow) {
                        alertStore.Unmute(app);
                        break;
                    }
            } else if (t == kListPopup || t == kListHide) {
                (t == kListPopup ? s.popup : s.hideText) = !(t == kListPopup ? s.popup : s.hideText);
                alertStore.Set(s);
                Log("notify: %s %s", t == kListPopup ? "pop-ups" : "hide message text", (t == kListPopup ? s.popup : s.hideText) ? "on" : "off");
            }
            ui.cards[kCardAlerts].mediaPress = t;
            cardPressedAt = now;
            ++cardRt[kCardAlerts].version;
        } else if (handMedia[h] >= 0 && i == 1 + kCardButtons) { // a tile, or the Favorites / Done pill
            const Ui::ButtonTile t = ui.buttonTiles[handMedia[h]];
            if (t.key.empty()) {
                ui.buttonsEdit = !ui.buttonsEdit;
                Log("watch: picking favorites %s", ui.buttonsEdit ? "on" : "off");
            } else if (ui.buttonsEdit) {
                const bool done = dock::Toggle(ui.wrist, dock::Items(ui), t.key);
                Log("watch: favorite %s%s", t.key.c_str(), done ? "" : ": no room");
                if (done)
                    SaveWristFile();
                else
                    ui.buttonsFullAt = media::SteadyNow();
            } else if (t.target >= 0) {
                pressWatchButton(t.target);
            } else {
                Log("watch: pressed %s's \"%s\"", t.addonFile.c_str(), t.id.c_str());
                for (const auto& a : addonHost.List())
                    if (a->fileName == t.addonFile && a->enabled)
                        addonHost.PressButton(*a, t.id);
                redrawPanels();
            }
            ui.cards[kCardButtons].mediaPress = handMedia[h];
            cardPressedAt = now;
            ++cardRt[kCardButtons].version;
            ++watchVersion;
        } else if (handMedia[h] >= 0 && i == 1 + kCardWindows) { // the picker
            const Ui::DeskTarget t = ui.deskTargets[handMedia[h]];
            if (t.kind == Ui::DeskTarget::Tile) { // (by window: the list may have been refreshed since it was drawn)
                for (const desk::Entry& e : desk.List())
                    if (e.source.Key() == t.key) {
                        desk.Toggle(e.source, ui.wrist.deskTouch);
                        break;
                    }
            } else if (t.kind == Ui::DeskTarget::BringAll) {
                desk.BringAll();
            } else if (t.kind == Ui::DeskTarget::HideAll) {
                desk.Shown() ? desk.HideAll() : desk.BringAll();
            } else if (t.kind == Ui::DeskTarget::AwayAll) {
                desk.PutAllAway();
            } else if (t.kind == Ui::DeskTarget::Follow) {
                ui.wrist.deskFollow = !ui.wrist.deskFollow;
                Log("windows: follow %s", ui.wrist.deskFollow ? "on" : "off");
                SaveWristFile();
            }
            ui.cards[kCardWindows].mediaPress = handMedia[h];
            cardPressedAt = now;
            ++cardRt[kCardWindows].version;
        } else if (handMedia[h] >= 0) { // on the Now playing card
            Ui::CardView& view = ui.cards[kCardMedia];
            pressMedia(handMedia[h], view.media[kWatchSeek], hit[h].u);
            view.mediaPress = handMedia[h];
            cardPressedAt = now;
        } else if (i == 0 && moves.Grab(ui, mf, h, button)) { // the corner, or a button with a card: pressed once it's let go
            ui.watchPress = button;
            pressedAt = now;
            ++watchVersion;
        } else if (i == 0) {
            if (button < kWatchStats || button == kWatchSeek)
                pressMedia(button, ui.watchButtons[kWatchSeek], hit[h].u);
            else
                pressOnWatch(button, h);
            ui.watchPress = button;
            pressedAt = now;
            ++watchVersion;
        } else {
            const int k = i - 1;
            WristSettings::Card& c = ui.wrist.cards[k];
            Log("watch: %s card: %s", k == kCardStats ? "performance" : k == kCardMedia ? "now playing" : k == kCardSound ? "soundboard" : k == kCardAlerts ? "notifications" : k == kCardVoice ? "voice" : k == kCardButtons ? "buttons" : "add-on",
                button == 1 ? "closed" : c.floating ? "back on the wrist" : "popped out");
            if (button == 1) {
                openCard(k, false);
                if (k == kCardVoice) // (opened by a look: the talking list comes back)
                    voiceByLook = false;
            } else if (!c.floating) { // pop out: stays exactly where it is, now in the room
                // Floating cards are drawn in the middle of their image, not at its
                // bottom: move the overlay down by that much so the card stays put.
                const ImVec4& r = ui.cards[k].rect;
                const float shiftM = ((r.y + r.w) * 0.5f - CardH(k) * 0.5f) * targets[i].widthM / kStatsWidth;
                const vr::HmdMatrix34_t down = { { { 1, 0, 0, 0 }, { 0, 1, 0, -shiftM }, { 0, 0, 1, 0 } } };
                const vr::HmdMatrix34_t placed = Mul(targets[i].world, down);
                // It lifts off toward you (5 cm along its face), animated (g_cardPopAt).
                const vr::HmdMatrix34_t lift = { { { 1, 0, 0, 0 }, { 0, 1, 0, 0 }, { 0, 0, 1, 0.05f } } };
                const vr::HmdMatrix34_t lifted = Mul(placed, lift);
                std::memcpy(c.pose, lifted.m, sizeof(c.pose));
                cardRt[k].popFrom = placed;
                g_cardPopAt[k] = media::SteadyNow();
                c.width = targets[i].widthM;
                c.floating = true;
                SaveWristFile();
            } else { // back on the wrist: it flies there from where it is (g_cardReturnAt)
                std::memcpy(cardRt[k].returnFrom.m, c.pose, sizeof(c.pose));
                cardRt[k].returnWidth = c.width;
                g_cardReturnAt[k] = media::SteadyNow();
                g_cardPopAt[k] = 0;
                c.floating = false;
                openCard(k, true);
            }
            cardRt[k].moved = true;
            ui.cards[k].press = button;
            cardPressedAt = now;
            ++cardRt[k].version;
        }
    }
    // The corner being stretched, a button being pulled off (moves.h).
    {
        for (int h = 0; h < 2; ++h)
            if (moves.Holds(h))
                driver(h ? "hold 1 2" : "hold 0 2");
        const WatchMoves::Result m = moves.Update(ui, mf);
        for (int h = 0; h < 2; ++h)
            if (m.buzz[h])
                buzz(h);
        if (m.press >= 0)
            pressOnWatch(m.press, 1 - wearHand);
        if (m.open >= 0) { // let go in the room: its card opens right there
            WristSettings::Card& c = ui.wrist.cards[m.open];
            if (m.open == kCardVoice)
                voiceByLook = voiceHeadLocked = false;
            if (m.open == kCardAlerts)
                ui.alertsTab = 0;
            c.floating = true;
            std::memcpy(c.pose, m.openAt.m, sizeof(c.pose));
            cardRt[m.open].popFrom = m.openAt;
            cardRt[m.open].moved = true;
            g_cardPopAt[m.open] = media::SteadyNow();
            g_cardReturnAt[m.open] = 0;
            openCard(m.open, true);
            ++cardRt[m.open].version;
        }
        if (m.save)
            SaveWristFile();
        if (m.redraw)
            ++watchVersion;
        if (m.place && hud != vr::k_ulOverlayHandleInvalid && valid(wearer) && !ui.wristGrabbed) {
            const vr::HmdMatrix34_t pose = Mul(HudOverlayTransform(ui.wrist), m.lean);
            vr::VROverlay()->SetOverlayWidthInMeters(hud, WatchWidth(ui.wrist));
            vr::VROverlay()->SetOverlayTransformTrackedDeviceRelative(hud, wearer, &pose);
        }
    }
    if ((ui.watchPress >= 0 || ui.addonPress >= 0) && now - pressedAt > std::chrono::milliseconds(250)) {
        ui.watchPress = ui.addonPress = -1;
        ++watchVersion;
        redrawPanels();
    }
    for (int k = 0; k < kCardCount; ++k)
        if ((ui.cards[k].press >= 0 || ui.cards[k].mediaPress >= 0) && now - cardPressedAt > std::chrono::milliseconds(250)) {
            ui.cards[k].press = ui.cards[k].mediaPress = -1;
            ++cardRt[k].version;
        }

    // Pointing at an add-on panel or the Buttons card with more on it than fits: the stick scrolls it
    // (and games don't see that stick meanwhile).
    for (int h = 0; h < 2; ++h) {
        const int card = hit[h].target - 1;
        if (!IsAddonCard(card) && card != kCardButtons && card != kCardWindows)
            continue;
        float& scroll = card == kCardWindows ? ui.deskScroll : card == kCardButtons ? ui.buttonsScroll : ui.addonScroll[card - kCardAddon];
        const float most = card == kCardWindows ? ui.deskScrollMax : card == kCardButtons ? ui.buttonsScrollMax : ui.addonScrollMax[card - kCardAddon];
        if (!ui.wrist.cards[card].open || most <= 0 || cardRt[card].holder == h || grip[h] > 0.4f)
            continue;
        driver(h ? "hold 1 1" : "hold 0 1");
        const float s = std::fabs(stickY[h]) > 0.15f ? stickY[h] : 0.0f;
        if (s != 0.0f) {
            const float before = scroll;
            scroll = std::clamp(scroll - s * 520.0f * dt, 0.0f, most); // stick up = earlier lines
            if (scroll != before)
                ++cardRt[card].version;
        }
    }

    // The Files card's list: pull the trigger on a file and let go = press it (select /
    // open, as before); move while holding = a rectangle that selects every file it
    // touches (the list scrolls near its top / bottom edge). Pulling on empty space and
    // letting go clears the selection.
    for (int h = 0; h < 2; ++h) {
        const bool down = trigger[h] > 0.7f || (filesTrigWas[h] && trigger[h] > 0.3f);
        const bool pulledNow = down && !filesTrigWas[h];
        filesTrigWas[h] = down;
        const bool onCard = hit[h].target == 1 + kCardFiles && ui.files.IsOpen();
        const ImVec2 at(hit[h].u, hit[h].v);
        const ImVec4 lr = ui.files.listRect;
        const bool inList = onCard && at.x >= lr.x && at.x <= lr.z && at.y >= lr.y && at.y <= lr.w;
        const int t = handMedia[h];
        const bool onRow = onCard && t >= 0 && t < static_cast<int>(ui.files.targets.size()) && ui.files.targets[t].kind == files::Spot::Row;
        if (pulledNow && onCard && ui.files.MenuOpen() && t < 0) {
            ui.files.CloseMenu(); // (pulling on nothing closes the menu)
        } else if (pulledNow && inList && (onRow || t < 0) && !ui.files.MenuOpen() && filesHand < 0 && ui.files.SourceShown() < 0) {
            filesHand = h;
            filesFrom = at;
            filesRow = onRow ? ui.files.targets[t].index : -1;
            if (onRow) {
                buzz(h);
                ui.cards[kCardFiles].mediaPress = t;
                cardPressedAt = now;
                ++cardRt[kCardFiles].version;
            }
        }
        if (filesHand != h)
            continue;
        if (down) {
            driver(h ? "hold 1 2" : "hold 0 2");
            if (!ui.files.Dragging() && onCard && std::hypot(at.x - filesFrom.x, at.y - filesFrom.y) > 16.0f) {
                ui.files.DragStart(filesFrom);
                ui.cards[kCardFiles].mediaPress = -1;
            }
            if (ui.files.Dragging() && onCard) {
                const float edge = 48.0f; // near the list's top / bottom: it scrolls, faster the further in
                if (at.y < lr.y + edge)
                    ui.files.Scroll(-900.0f * dt * std::min(1.0f, (lr.y + edge - at.y) / edge));
                else if (at.y > lr.w - edge)
                    ui.files.Scroll(900.0f * dt * std::min(1.0f, (at.y - (lr.w - edge)) / edge));
                ui.files.DragMove(at);
            }
        } else {
            if (ui.files.Dragging()) {
                ui.files.DragEnd();
                Log("files: rectangle selected %d", ui.files.MarkedCount());
            } else if (filesRow >= 0) {
                for (int b = 0; b < static_cast<int>(ui.files.targets.size()); ++b)
                    if (ui.files.targets[b].kind == files::Spot::Row && ui.files.targets[b].index == filesRow) {
                        ui.files.Press(b);
                        break;
                    }
            } else {
                ui.files.ClearMarks();
            }
            filesHand = -1;
            ++cardRt[kCardFiles].version;
        }
    }
    // The right thumbstick click on the Files card opens its menu there (on the file
    // under the pointer), or closes it. Games don't get the click while pointing at it.
    {
        constexpr unsigned kStickClick = 1u << 4; // proto::ButtonStickClick
        const bool onCard = hit[1].target == 1 + kCardFiles && ui.files.IsOpen();
        const bool click = (buttons[1] & kStickClick) != 0;
        if (onCard)
            driver("hold 1 8");
        if (click && !filesStickWas && onCard && !ui.files.Dragging()) {
            if (ui.files.MenuOpen()) {
                ui.files.CloseMenu();
            } else {
                const int t = handMedia[1];
                const int row = t >= 0 && t < static_cast<int>(ui.files.targets.size()) && ui.files.targets[t].kind == files::Spot::Row ? ui.files.targets[t].index : -1;
                ui.files.OpenMenu(ImVec2(hit[1].u, hit[1].v), row);
                buzz(1);
            }
            ++cardRt[kCardFiles].version;
        }
        filesStickWas = click;
    }

    // Pointing at the Files card: the stick scrolls its list (not while gripping it: then
    // the stick pushes / pulls the card).
    for (int h = 0; h < 2; ++h) {
        if (hit[h].target != 1 + kCardFiles || ui.files.scrollMax <= 0 || cardRt[kCardFiles].holder == h || grip[h] > 0.4f)
            continue;
        driver(h ? "hold 1 1" : "hold 0 1");
        const float s = std::fabs(stickY[h]) > 0.15f ? stickY[h] : 0.0f;
        if (s != 0.0f)
            ui.files.Scroll(-s * 700.0f * dt); // stick up = toward the top
    }

    // Grip a popped-out card while pointing at it to drag it; the stick pushes it away
    // or pulls it in along the laser. Gripping it with the other hand too: each hand
    // pins the spot its pointer is on, and the card moves, turns and scales so both
    // spots stay under their pointers.
    auto toHand = [](const vr::HmdMatrix34_t& hand, const float world[3], float out[3]) { // a world point, in hand coordinates
        const vr::HmdMatrix34_t inv = Inverse(hand);
        for (int r = 0; r < 3; ++r)
            out[r] = inv.m[r][0] * world[0] + inv.m[r][1] * world[1] + inv.m[r][2] * world[2] + inv.m[r][3];
    };
    auto toWorld = [](const vr::HmdMatrix34_t& m, const float p[3], float out[3]) {
        for (int r = 0; r < 3; ++r)
            out[r] = m.m[r][0] * p[0] + m.m[r][1] * p[1] + m.m[r][2] * p[2] + m.m[r][3];
    };
    auto hitPoint = [&](int h, float out[3]) { // where hand h's pointer is on its target, in the room
        const Target& tg = targets[hit[h].target];
        const float heightM = tg.widthM * tg.texH / tg.texW;
        const float local[3] = { (hit[h].u / tg.texW - 0.5f) * tg.widthM, (0.5f - hit[h].v / tg.texH) * heightM, 0.0f };
        toWorld(tg.world, local, out);
    };
    auto startTwoHands = [&](CardRuntime& rt, const WristSettings::Card& c) {
        std::memcpy(rt.twoHandStart.m, c.pose, sizeof(c.pose));
        rt.twoHandStartWidth = c.width;
        toWorld(handPose[rt.holder], rt.pin[rt.holder], rt.pinStart[rt.holder]);
        toWorld(handPose[rt.scaler], rt.pin[rt.scaler], rt.pinStart[rt.scaler]);
    };
    for (int h = 0; h < 2; ++h) {
        const bool gripped = grip[h] > 0.75f && !gripWasDownHand[h];
        gripWasDownHand[h] = grip[h] > 0.75f || (gripWasDownHand[h] && grip[h] > 0.4f);
        const int i = hit[h].target;
        if (!gripped || i < 1 || !ui.wrist.cards[i - 1].floating)
            continue;
        if (ui.wristGrabbed && h == 1 - wearHand) // that hand is holding the watch
            continue;
        const int k = i - 1;
        CardRuntime& rt = cardRt[k];
        float spot[3];
        hitPoint(h, spot);
        if (rt.holder < 0) {
            rt.holder = h;
            rt.holderDevice = handDev[h];
            rt.grabOffset = Mul(Inverse(handPose[h]), targets[i].world);
            toHand(handPose[h], spot, rt.pin[h]);
            buzz(h);
        } else if (rt.holder != h && rt.scaler < 0) {
            rt.scaler = h;
            toHand(handPose[h], spot, rt.pin[h]);
            // The holder's pin: where its pointer is now (or, if it's off the card,
            // where it gripped).
            if (hit[rt.holder].target == i) {
                float other[3];
                hitPoint(rt.holder, other);
                toHand(handPose[rt.holder], other, rt.pin[rt.holder]);
            }
            startTwoHands(rt, ui.wrist.cards[k]);
            buzz(h);
        }
    }
    // The watch button a held card would go back into: its own, while any part of the card is by the watch. (It was the
    // card's middle: with a big card held by the laser that was nearly impossible to hit, 2026-12-20, user.)
    auto backTo = [&](int k) {
        if (!mf.watch || moves.Busy() || cardRt[k].holder == wearHand)
            return -1;
        const vr::HmdMatrix34_t face = Mul(H, WristTransform(ui.wrist));
        const WristSettings::Card& c = ui.wrist.cards[k];
        const float (*pose)[4] = c.pose;
        const float d[3] = { face.m[0][3] - pose[0][3], face.m[1][3] - pose[1][3], face.m[2][3] - pose[2][3] };
        // the watch's spot in the card's plane, kept on the card's image (its overlay: c.width wide), and how far that is
        const float halfW = c.width * 0.5f, halfH = halfW * CardH(k) / CardW(k);
        const float u = std::clamp(d[0] * pose[0][0] + d[1] * pose[1][0] + d[2] * pose[2][0], -halfW, halfW);
        const float v = std::clamp(d[0] * pose[0][1] + d[1] * pose[1][1] + d[2] * pose[2][1], -halfH, halfH);
        float gap2 = 0;
        for (int a = 0; a < 3; ++a) {
            const float e = d[a] - u * pose[a][0] - v * pose[a][1];
            gap2 += e * e;
        }
        if (gap2 > 0.12f * 0.12f)
            return -1;
        for (const int b : { int(kWatchStats), int(kWatchSound), int(kWatchAlerts), int(kWatchVoice), int(kWatchWindows) })
            if (CardOfButton(b) == k && ui.watchButtons[b].z > ui.watchButtons[b].x)
                return b;
        return -1;
    };
    int glow = -1;
    for (int k = 0; k < kCardCount; ++k) {
        if (cardRt[k].holder < 0) {
            cardRt[k].wasAway = cardRt[k].inZone = false;
            continue;
        }
        const int b = backTo(k);
        if (b < 0)
            cardRt[k].wasAway = true; // (one you only adjust next to the watch isn't taken)
        else if (cardRt[k].wasAway)
            glow = b;
        // In the spot where letting go puts it away: say so (a tick, and the card eases smaller: overlay.cpp).
        if (const bool zone = b >= 0 && cardRt[k].wasAway && cardRt[k].scaler < 0; zone != cardRt[k].inZone) {
            cardRt[k].inZone = zone;
            cardRt[k].zoneAt = media::SteadyNow();
            if (zone)
                buzz(cardRt[k].holder);
        }
    }
    if (glow != ui.pullGlow) {
        ui.pullGlow = glow;
        ++watchVersion;
    }
    for (int k = 0; k < kCardCount; ++k) {
        CardRuntime& rt = cardRt[k];
        WristSettings::Card& c = ui.wrist.cards[k];
        if (rt.holder < 0)
            continue;
        if (!c.floating || !c.open) {
            rt.holder = rt.scaler = -1;
            continue;
        }
        // One of two hands letting go: the other keeps holding it, from where it is now.
        if (rt.scaler >= 0 && (grip[rt.scaler] < 0.4f || !valid(handDev[rt.scaler])))
            rt.scaler = -1;
        if (grip[rt.holder] < 0.4f || !valid(handDev[rt.holder])) {
            if (rt.scaler < 0 && backTo(k) >= 0 && rt.wasAway) { // ... by the watch: it takes it back
                Log("watch: took card %d back", k);
                vr::HmdMatrix34_t from;
                std::memcpy(from.m, c.pose, sizeof(c.pose));
                rt.takenAt = media::SteadyNow(); // (the card shrinks away where it is; overlay.cpp)
                rt.takenFrom = from;
                rt.takenWidth = c.width;
                rt.holder = -1;
                c.open = false; // (no turn-off: its button flies on from here)
                g_cardCloseAt[k] = 0;
                if (!IsFreeCard(k))
                    c.floating = false; // (the next press opens it above the watch again)
                if (k == kCardVoice)
                    voiceByLook = false;
                moves.TakeBack(ui, backTo(k), from);
                SaveWristFile();
                ++watchVersion;
                continue;
            }
            if (rt.scaler < 0) { // let go: stays there
                rt.holder = -1;
                rt.moved = true; // back to a fixed spot in the room
                SaveWristFile();
                continue;
            }
            rt.holder = rt.scaler;
            rt.scaler = -1;
            rt.holderDevice = handDev[rt.holder];
            vr::HmdMatrix34_t now_;
            std::memcpy(now_.m, c.pose, sizeof(c.pose));
            rt.grabOffset = Mul(Inverse(handPose[rt.holder]), now_); // the other hand carries on from here
        }
        const int h = rt.holder;
        if (rt.scaler < 0) {
            // One hand: it rides that hand (see the placement below).
            rt.holderDevice = handDev[h];
            // The stick pushes / pulls along where the laser points (its direction in
            // the hand's own coordinates), and games don't see that stick meanwhile.
            driver(h ? "hold 1 1" : "hold 0 1");
            const float s = std::fabs(stickY[h]) > 0.15f ? stickY[h] : 0.0f;
            if (s != 0.0f) {
                const float dir[3] = { -tipOffset[h].m[0][2], -tipOffset[h].m[1][2], -tipOffset[h].m[2][2] };
                const float step = s * 1.5f * dt; // up to 1.5 m/s
                float p[3] = { rt.grabOffset.m[0][3] + dir[0] * step, rt.grabOffset.m[1][3] + dir[1] * step,
                    rt.grabOffset.m[2][3] + dir[2] * step };
                const float dist = std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
                if ((dist > 0.12f || s > 0) && (dist < 5.0f || s < 0)) {
                    for (int r = 0; r < 3; ++r) {
                        rt.pin[h][r] += p[r] - rt.grabOffset.m[r][3]; // the grabbed spot moves with it
                        rt.grabOffset.m[r][3] = p[r];
                    }
                }
            }
            const vr::HmdMatrix34_t held = Mul(handPose[h], rt.grabOffset);
            std::memcpy(c.pose, held.m, sizeof(c.pose));
            rt.moved = true;
            continue;
        }
        // Two hands: from the card as it was when both gripped, turn by how the line
        // between the two pinned spots turned, scale by how much it stretched, and
        // anchor at the holder's spot. Both spots then land exactly under their hands.
        const int g = rt.scaler;
        float a[3], b[3];
        toWorld(handPose[h], rt.pin[h], a);
        toWorld(handPose[g], rt.pin[g], b);
        const float* a0 = rt.pinStart[h];
        const float* b0 = rt.pinStart[g];
        float v0[3] = { b0[0] - a0[0], b0[1] - a0[1], b0[2] - a0[2] }, v[3] = { b[0] - a[0], b[1] - a[1], b[2] - a[2] };
        const float l0 = std::sqrt(v0[0] * v0[0] + v0[1] * v0[1] + v0[2] * v0[2]);
        const float l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        if (l0 < 0.01f || l < 0.01f)
            continue;
        const float stretch = std::clamp(l / l0, 0.12f / rt.twoHandStartWidth, 2.5f / rt.twoHandStartWidth);
        for (float& x : v0)
            x /= l0;
        for (float& x : v)
            x /= l;
        // The rotation taking v0 onto v (Rodrigues).
        const float axis[3] = { v0[1] * v[2] - v0[2] * v[1], v0[2] * v[0] - v0[0] * v[2], v0[0] * v[1] - v0[1] * v[0] };
        const float sn = std::sqrt(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);
        const float cs = v0[0] * v[0] + v0[1] * v[1] + v0[2] * v[2];
        float R[3][3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
        if (sn > 1e-5f) {
            const float kx = axis[0] / sn, ky = axis[1] / sn, kz = axis[2] / sn;
            const float K[3][3] = { { 0, -kz, ky }, { kz, 0, -kx }, { -ky, kx, 0 } };
            float K2[3][3];
            for (int r = 0; r < 3; ++r)
                for (int col2 = 0; col2 < 3; ++col2)
                    K2[r][col2] = K[r][0] * K[0][col2] + K[r][1] * K[1][col2] + K[r][2] * K[2][col2];
            for (int r = 0; r < 3; ++r)
                for (int col2 = 0; col2 < 3; ++col2)
                    R[r][col2] += sn * K[r][col2] + (1 - cs) * K2[r][col2];
        }
        const vr::HmdMatrix34_t& P0 = rt.twoHandStart;
        vr::HmdMatrix34_t P{};
        for (int r = 0; r < 3; ++r) {
            for (int col2 = 0; col2 < 3; ++col2)
                P.m[r][col2] = R[r][0] * P0.m[0][col2] + R[r][1] * P0.m[1][col2] + R[r][2] * P0.m[2][col2];
            const float d[3] = { P0.m[0][3] - a0[0], P0.m[1][3] - a0[1], P0.m[2][3] - a0[2] };
            P.m[r][3] = a[r] + stretch * (R[r][0] * d[0] + R[r][1] * d[1] + R[r][2] * d[2]);
        }
        std::memcpy(c.pose, P.m, sizeof(c.pose));
        c.width = rt.twoHandStartWidth * stretch;
        // When one hand lets go, the other carries on holding it from here.
        rt.grabOffset = Mul(Inverse(handPose[h]), P);
        rt.moved = true;
    }
}

} // namespace panel
