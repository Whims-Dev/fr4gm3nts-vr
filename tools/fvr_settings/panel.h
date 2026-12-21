// Shared by the settings panel's source files (fvr_settings). What each file holds:
//   main.cpp           entry point: picks the mode from the command line, test modes
//   common.cpp         logging, fonts and style, PNG load/save
//   widgets.cpp        drawing helpers and widgets shared by the pages
//   panel.cpp          the panel's frame: tab bar, page switching, bottom bars
//   page_*.cpp         one file per page (overview, settings, playspace, watch, notifications, addons, debug)
//   photo.cpp, keys.cpp, files.cpp, soundboard.cpp, media.cpp: the camera, keyboard, Files card, soundboard, media
//   addons.cpp, alerts.cpp, perf.cpp, playspace.cpp: Lua add-ons, notifications, the performance card, play space
//   hud.cpp            the wrist display and the watch's cards
//   wrist.cpp          where the wrist display sits (wrist.ini, pose math)
//   render.cpp         D3D11 / SteamVR setup shared by every mode, one ImGui frame
//   overlay.cpp        SteamVR mode: dashboard tab and wrist overlays (RunOverlay)
//   screenshot.cpp, desktop.cpp, vrview.cpp, restart.cpp: the other modes
//   driver_link.h, system_probe.h: the driver connection and the PC usage probe
//   text.h             UTF-8 <-> UTF-16
#pragma once

#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_win32.h>

#include "addons.h"
#include "discord_voice.h"
#include "lyrics.h"
#include "media.h"
#include "perf.h"
#include "playspace.h"
#include "updater.h"
#include "store.h"
#include "files.h"
#include "youtube.h"
#include "caption.h"
#include "keys.h"
#include "soundboard.h"
#include <voice_fx.h>

#include <openvr.h>

#include "driver_link.h"
#include "system_probe.h"

#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_4.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <psapi.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <wincodec.h>
#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <deque>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using Microsoft::WRL::ComPtr;

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace alerts {
class Store;
}

namespace panel {

constexpr int kPanelWidth = 1400;
constexpr int kPanelHeight = 900;
constexpr char kOverlayKey[] = "fragmentsvr.settings";
// The wrist display (add-ons): its own small overlay on the left controller. Its ImGui
// window is drawn in the same frame as the panel (left out of the panel's own image)
// and rendered into its own texture.
constexpr int kHudWidth = 640;
constexpr int kHudHeight = 880;    // the watch on top, add-on content below it (see DrawHudWindow)
constexpr float kHudAnchorY = 230; // the first card's center: the point placed on your wrist
// The watch's performance card: its own small overlay above the watch, drawn in the same
// ImGui frame off to the side (inside the panel's display, where ImGui draws it).
constexpr float kStatsX = 700.0f;
constexpr int kStatsWidth = 640;
constexpr int kStatsHeight = 400;
constexpr char kStatsKey[] = "fragmentsvr.stats";
// The watch's cards, each with its own overlay and texture (all kStatsWidth x kStatsHeight),
// drawn at these spots of the ImGui display.
// kCardAddon shows an add-on's own panel (panel.show), the most recently opened one.
// Cards 1.. are the add-on panel slots (up to kPanelSlots panels open at once); kCardMedia is
// Now playing (the watch's media block as its own card, with the lyrics).
constexpr int kPanelSlots = addons::Host::kPanelSlots;
// kCardSound is the soundboard, kCardFiles the Files card, kCardKeyboard the keyboard, kCardPhoto a
// photo opened from the Files card's picture grid (added last: wrist.ini keys are card<index>_...).
enum { kCardStats = 0, kCardAddon = 1, kCardMedia = 1 + kPanelSlots, kCardSound = 2 + kPanelSlots, kCardFiles = 3 + kPanelSlots, kCardKeyboard = 4 + kPanelSlots,
    kCardPhoto = 5 + kPanelSlots, kCardPopup = 6 + kPanelSlots, kCardAlerts = 7 + kPanelSlots, kCardVoice = 8 + kPanelSlots, kCardTalk = 9 + kPanelSlots, kCardButtons = 10 + kPanelSlots, kCardWindows = 11 + kPanelSlots,
    kCardCount = 12 + kPanelSlots };
// kCardPopup: a notification popping up in front of you (a chip that opens into a card);
// kCardAlerts: the notification list (the watch's bell). kCardVoice: the Discord voice channel (discord_voice.h; the
// watch's headset button, there while you're in a voice channel). kCardTalk: who's talking in Discord, a list down
// the left of your view (head-locked; Ui::talk), when the "in view" setting is on.
// kCardButtons: every watch button as a tile (the dots at the end of the watch's dock; dock.h). Only on the wrist.
// kCardWindows: what's open on the PC, to bring into VR (desk.h).
// Each card's texture size: all kStatsWidth x kStatsHeight, but the Files card, twice that each way
// (an Explorer with a side pane and columns; it only floats, never on the wrist).
// The keyboard is as wide as the Files card and as tall as its keys need.
// The photo card is as big as the Files card.
constexpr int CardW(int k) { return k == kCardFiles || k == kCardKeyboard || k == kCardPhoto ? 2 * kStatsWidth : k == kCardPopup ? 1000 : k == kCardAlerts ? 1000 : k == kCardVoice ? 600 : k == kCardTalk ? 400 : k == kCardWindows ? 1280 : kStatsWidth; }
constexpr int CardH(int k) { return k == kCardFiles || k == kCardPhoto ? 2 * kStatsHeight : k == kCardKeyboard ? 530 : k == kCardPopup ? 880 : k == kCardAlerts ? 860 : k == kCardVoice ? 900 : k == kCardTalk ? 600 : k == kCardButtons ? 620 : k == kCardWindows ? 830 : kStatsHeight; }
// Cards that only float in front of you (never on the wrist) and show even with the watch off.
constexpr bool IsFreeCard(int k) { return k == kCardFiles || k == kCardKeyboard || k == kCardPhoto || k == kCardPopup || k == kCardAlerts || k == kCardVoice || k == kCardTalk || k == kCardWindows; }
constexpr bool IsAddonCard(int k) { return k >= kCardAddon && k < kCardAddon + kPanelSlots; }
// The watch's pointer targets (Ui::watchButtons): 0-2 media buttons, 3 performance card, 4 progress bar,
// 5 the Now playing card's button, 6 mic mute, 7 the soundboard card, 8 notifications, 9 Discord voice, 10 the Buttons card. The Now playing card uses the
// same numbers for its own.
enum { kWatchStats = 3, kWatchSeek = 4, kWatchMediaCard = 5, kWatchMic = 6, kWatchSound = 7, kWatchAlerts = 8, kWatchVoice = 9, kWatchMore = 10, kWatchCorner = 11, kWatchWindows = 12, kWatchPage = 13, kWatchButtons = 24 };
// What's on the page open on the watch (kWatchPage + one of these): a window or a friend's volume first, then its buttons.
enum { kPageBring = 6, kPageHide = 7, kPageAdd = 8, kPageDeafen = 9, kPageLeave = 10 };
constexpr int kPageFriends = 5;
// The voice card's (CardView::media): your mute and deafen in Discord, and Connect (when Discord isn't signed in).
// kVoiceClose: its header's x, picked by the eyes (the pointer uses CardView::buttons[1]).
enum { kVoiceMute = 0, kVoiceDeaf = 1, kVoiceConnect = 2, kVoiceTargets = 3, kVoiceClose = 3 };
// The soundboard card's pointer targets (CardView::media): 0-7 pads, then stop, the volume bar,
// the "Hear it too" switch, the Edit / Done pill (removing sounds) and the playing sound's
// progress bar (drag along it to move through the sound). With more than one page, pad 7 is split:
// its right half (target 7) turns to the next page, its left half (kSoundPageBack) to the one before.
// kSoundAdd is the "+" in its header (add sounds: the Files card), left of the pop-out / back-to-watch button.
// kCardTargets sizes CardView::media for both cards.
enum { kSoundPads = 8, kSoundStop = 8, kSoundVolume = 9, kSoundHear = 10, kSoundEdit = 11, kSoundSeek = 12, kSoundPause = 13, kSoundPageBack = 14,
    kSoundAdd = 15, kCardTargets = 16 };
// The photo card's (CardView::media): previous, next, delete, copy.
enum { kPhotoPrev = 0, kPhotoNext = 1, kPhotoDelete = 2, kPhotoCopy = 3, kPhotoCaption = 4, kPhotoCancel = 5, kPhotoCrop = 6, kPhotoCropArea = 7, kPhotoTargets = 8 }; // (Caption, Crop: start one, then make it; CropArea: the frame is dragged there)
// The pop-up's (CardView::media): close, mute the app for an hour, open the list.
enum { kPopupClose = 0, kPopupMute = 1, kPopupList = 2, kPopupTargets = 3 };
// The notification list card's: the All / Windows / Apps tabs, Clear all, Unmute (the first muted
// app), the Pop up switch, the Hide message text switch. kListClose: its header's x, picked by the eyes.
enum { kListTabs = 0, kListClear = 3, kListUnmute = 4, kListPopup = 5, kListHide = 6, kListTargets = 7, kListClose = 7 };
constexpr double kLyricSlideSeconds = 0.4; // a lyric line sliding up to make way for the next
// Where each card's window sits in ImGui's display (they only need distinct spots: each is
// drawn into its own texture).
constexpr float kCardX[kCardCount] = { kStatsX, kStatsX, 0.0f, 0.0f, kStatsX, 0.0f, 60.0f, 60.0f, 60.0f, 200.0f, 100.0f, 100.0f, 100.0f, 100.0f, 60.0f };
constexpr float kCardY[kCardCount] = { 0.0f, 450.0f, 0.0f, 450.0f, 225.0f, 225.0f, 50.0f, 300.0f, 80.0f, 20.0f, 20.0f, 20.0f, 20.0f, 20.0f, 30.0f }; // (the pop-up: 880 tall, so it starts at the top)
constexpr const char* kCardKeys[kCardCount] = { kStatsKey, "fragmentsvr.addonpanel", "fragmentsvr.addonpanel2", "fragmentsvr.addonpanel3",
    "fragmentsvr.mediacard", "fragmentsvr.soundcard", "fragmentsvr.filescard", "fragmentsvr.keyboard", "fragmentsvr.photocard", "fragmentsvr.popup", "fragmentsvr.alerts", "fragmentsvr.voicecard", "fragmentsvr.talking", "fragmentsvr.buttons", "fragmentsvr.windows" };
constexpr double kTalkGray = 2.0, kTalkFade = 0.6; // the talking list: gray this long after someone stops, then fades out
constexpr float kFloatRange = 4.0f; // meters: popped-out cards can be pointed at from this far
constexpr float kPointerRange = 0.45f; // meters: aiming at the wrist display from closer than this shows the pointer
constexpr float kHudX = 0.0f; // inside the display (ImGui skips windows outside it); never in the panel's image
constexpr char kHudKey[] = "fragmentsvr.hud";
constexpr int kPullWidth = 512, kPullHeight = 300; // a button pulled off the watch, in its own overlay (moves.h)

// ---------------------------------------------------------------- look

namespace col {
// Glitch-pop look (2026-12-05 redesign): hot pink + acid green on near-black, pale lavender fills,
// periwinkle for the offset "sticker" shadows. Warnings are coral.
inline const ImVec4 Bg(0.047f, 0.039f, 0.071f, 1.0f);       // #0c0a12
inline const ImVec4 Card(0.0f, 0.0f, 0.0f, 0.0f);            // rows are flat now: no card fill
inline const ImVec4 CardHover(0.078f, 0.063f, 0.114f, 1.0f); // #14101d
inline const ImVec4 Line(0.149f, 0.133f, 0.216f, 1.0f);      // #262237
inline const ImVec4 Text(0.965f, 0.953f, 1.0f, 1.0f);        // #f6f3ff
inline const ImVec4 Dim(0.667f, 0.651f, 0.769f, 1.0f);       // #aaa6c4
inline const ImVec4 Accent(1.0f, 0.239f, 0.498f, 1.0f);      // hot pink #ff3d7f
inline const ImVec4 Accent2(0.561f, 0.608f, 1.0f, 1.0f);     // periwinkle #8f9bff
inline const ImVec4 Pale(0.847f, 0.859f, 0.941f, 1.0f);      // #d8dbf0, selected segments / outlines
inline const ImVec4 Ink(0.071f, 0.024f, 0.043f, 1.0f);       // #12060b, text on pink / pale
inline const ImVec4 Track(0.173f, 0.153f, 0.251f, 1.0f);     // #2c2740, empty slider tracks, inactive fills
inline const ImVec4 Good(0.651f, 0.902f, 0.0f, 1.0f);        // acid #a6e600
inline const ImVec4 Warn(1.0f, 0.416f, 0.302f, 1.0f);        // coral #ff6a4d
inline const ImVec4 Bad(1.0f, 0.298f, 0.357f, 1.0f);
inline const ImVec4 Tile(0.071f, 0.067f, 0.122f, 1.0f);      // #12111f, filled tiles (Overview stats, preset tiles)
} // namespace col

inline ImU32 U32(const ImVec4& c, float alpha = 1.0f)
{
    return ImGui::GetColorU32(ImVec4(c.x, c.y, c.z, c.w * alpha));
}

struct Fonts
{
    ImFont* regular = nullptr;
    ImFont* semibold = nullptr;
    ImFont* bold = nullptr; // the wrist display's big numbers
    ImFont* impact = nullptr; // a photo's caption, as it's typed
    float base = 18.0f; // regular text size; everything else scales from it
};
extern Fonts g_fonts; // common.cpp

inline float S() { return g_fonts.base / 18.0f; } // layout scale (1 on desktop, larger in VR)

constexpr size_t kHistory = 60; // sparkline length: 60 samples ~ 30 s

// Where the wrist display sits (saved as wrist.ini in the add-ons folder). Distances in
// cm, relative to the controller: along = back toward the elbow, up = above the arm,
// side = toward the thumb (mirrored for the right hand). Tilt = how far it faces up.
struct WristSettings
{
    float hand = 0;     // 0 left, 1 right
    float size = 11;    // width, cm
    float along = 13;
    float up = 2.5f;
    float side = 0;
    float tilt = 60;    // degrees
    bool preview = false; // show a sample even when no add-on shows anything
    // The watch (Watch page): time and date, plus what's playing and battery levels.
    bool watch = true;
    bool media = true;
    bool batteries = true;
    bool lyrics = false;    // timed lyrics under the song, from lrclib.net (sends it the song: off until asked)
    bool lookToShow = true; // fade in only while you look at it
    bool hills = false; // the sky behind the clock: over hills, or the city
    int watchSize = 1;  // 0 the clock and the song, 1 everything, 2 with the lyrics in the song box (stretched by its corner)
    bool deskFollow = true; // your PC's windows in VR glide after you (off: they stay in the room)
    bool deskTouch = true;  // new ones start in Touch (click, scroll and type), not Look
    // The frame gesture (photo.cpp), on the Watch page's Viewfinder card.
    bool photo = false; // off until turned on (it could go off by accident in games where you hold both grips)
    float photoHold = 0.6f; // seconds of holding still
    bool photoSound = true, photoClipboard = true, photoShow = true;
    // Its GIFs (Gadgets page, Viewfinder): on (else holding still takes a photo), longest, pictures a second
    // (index: 10, 17, 25), size (index: 480, 720, 960 px on the longer side), kept under 10 MB.
    bool gifs = true;
    float gifSeconds = 10;
    int gifFps = 1, gifSize = 1;
    bool gifSmall = true;
    // The watch's cards (kCardStats, kCardAddon): open above the watch, or popped out to
    // float in the room (world pose, standing space; width in meters).
    struct Card
    {
        bool open = false;
        bool floating = false;
        float pose[3][4] = {};
        float width = 0.30f;
    } cards[kCardCount];
    // The watch's favorite buttons, and those taken off it (keys: dock.h). In neither: not decided yet.
    std::vector<std::string> starred, unstarred;
    // Placed by grabbing it (see RunOverlay): the full pose relative to the controller,
    // used instead of along/up/side/tilt.
    bool custom = false;
    float pose[3][4] = {};
    bool setupDone = false; // the first-run setup was finished or skipped (page_setup.cpp)
};

// One problem the troubleshooting card found: what's wrong, why, and what to do.
struct Issue
{
    std::string title, detail;
    ImVec4 color;
    int action = 0; // 0 none, 1 run the connection test, 2 turn on auto bitrate, 3 show VRAM, 4 show GPU
};

namespace desk { class Desk; }

// Something small drawn with ImGui into its own texture. id: what (desk.h: -1 the bar, else a minimized window).
struct Extra
{
    ImDrawList* list = nullptr;
    ID3D11RenderTargetView* rtv = nullptr;
    int w = 0, h = 0, id = -1;
};

struct Ui
{
    float wheel = 0; // thumbstick scrolling since the panel was last drawn (RenderTo scrolls with it)
    ImTextureID logo = 0;
    ImVec2 logoSize{};
    ImTextureID texDots = 0;  // 12 px halftone tile, drawn tiled behind wrist cards (see DrawTiled)
    ImTextureID texNoise = 0; // 128 px static tile for the panel-appear effect
    ImTextureID texArt = 0;   // the playing song's cover (see SetMediaArt), 0 = none
    int page = 0; // index into kPages
    int breakdown = -1; // open resource breakdown: 0 CPU, 1 RAM, 2 GPU, 3 VRAM
    bool restarting = false; // the Restart SteamVR button was pressed
    double confirmUntil = -1;  // "this also closes <game>": waiting for a second press until then
    std::string confirmGame;

    // "Changed X · Undo" for a few seconds after any change.
    struct Toast
    {
        std::string text;
        std::vector<std::pair<std::string, float>> undo; // setting key -> value before
        double shownAt = -100.0;
    } toast;
    void Changed(std::string text, std::vector<std::pair<std::string, float>> undo)
    {
        toast = { std::move(text), std::move(undo), ImGui::GetTime() };
    }
    // Play space page: the engine (null where there is no SteamVR), the bindings editor and the
    // body-tracking view on the Overview.
    playspace::Engine* play = nullptr;
    struct BindEditor
    {
        int key = -1; // playspace::BindId being edited, -1 = closed
        playspace::Binding draft;
        std::string found; // "Detected: A on the right controller"
    } bindEdit;
    bool playAdvanced = false;
    std::string playNotice; // "Gravity on" etc., shown in the Play space page's title row
    double playNoticeAt = -100;
    // The standing-universe positions of everything SteamVR tracks, refreshed by RunOverlay (metres).
    // Where a body tracker sits, from its SteamVR role or name (never guessed from its position).
    enum TrackerRole { Hip = 0, LeftFoot, RightFoot, Unknown, Chest, LeftKnee, RightKnee, LeftElbow, RightElbow,
        LeftShoulder, RightShoulder, RoleCount };
    struct BodyView
    {
        bool valid = false;
        float head[3] = {}, headFwd[2] = { 0, -1 }; // facing direction in the floor plane (x, z)
        bool hand[2] = {};                          // left / right present
        float handPos[2][3] = {};
        struct Tracker
        {
            float p[3] = {};
            int role = 3;        // a TrackerRole
            float battery = -1;  // 0..1, -1 unknown
            std::string name;
        };
        std::vector<Tracker> trackers;
    } body;
    float viewYaw = 0, viewPitch = 0; // the body view's camera, degrees
    bool viewAuto = false;
    int selTracker = -1;
    std::map<std::string, float> dragStart; // a slider's value when the drag began
    // Settings pages whose "More settings" fold is open.
    std::map<std::string, bool> moreOpen;
    // Audio page's mic check: listening since (0 = not), the levels heard, and what it found.
    double micCheckAt = 0;
    std::vector<float> micCheckHeard;
    std::string micCheckResult;
    int tuneApplied = -1;                   // last connection-test run whose result was applied
    // Troubleshooting: each issue stays listed a while after it clears, so it doesn't flicker.
    std::map<std::string, std::pair<Issue, double>> issues; // key -> (issue, last seen)
    const SystemSnapshot* sys = nullptr; // set each frame from the driver link
    addons::Host* addons = nullptr;      // add-on scripts (null where they don't run)
    alerts::Store* alerts = nullptr;     // notifications (alerts.h; null where they don't run)
    discord::Client* discord = nullptr;  // Discord voice (discord_voice.h; null where it doesn't run)
    discord::Voice voice;                // its latest state, copied when it changes (the screenshot sets a made-up one)
    // Who's talking, for the list in view (kCardTalk): lit while they talk, gray once they stop, gone kTalkGray +
    // kTalkFade seconds later. Kept by RunOverlay from `voice` (you aren't listed).
    struct TalkRow
    {
        std::string id, name, avatarUrl;
        bool speaking = false;
        double stoppedAt = 0; // media::SteadyNow() when they stopped
    };
    std::vector<TalkRow> talk;
    float talkLook = 0; // 0..1: how far a look at the list has got to opening the Voice card (its chip fills)
    // Eye tracking: the headset has sent where your eyes are in the last 30 s (a Quest Pro with it turned on). Without
    // it the eye-only things are gone: their options on the Notifications page, the talking list in view (2026-12-10,
    // user). voiceInView: that list's setting and eyes both (the watch's headset button shows otherwise).
    bool eyesAvailable = false;
    bool voiceInView = false;
    ImDrawList* hudList = nullptr;       // this frame's wrist display (see DrawHudWindow)
    WristSettings wrist;
    uint64_t wristVersion = 1;           // bumped on every change: re-place and redraw
    bool wristAdjusting = false;         // SteamVR menu open on the Add-ons page: the sample shows the grab hint
    bool wristHot = false;               // a hand is close enough to grab it (brighter border)
    bool wristGrabbed = false;
    // The watch's content, refreshed by RunOverlay (or filled in for screenshots).
    struct Battery
    {
        int kind = 0; // 0 headset, 1 left controller, 2 right controller, 3 tracker
        float level = 0; // 0..1
        bool charging = false;
        bool operator==(const Battery&) const = default;
    };
    struct WatchState
    {
        std::string time, date;
        float hour = 12; // 0..24, for the sky
        std::string session; // time in VR so far ("1h 23m"), empty when unknown
        media::NowPlaying media;
        std::shared_ptr<const lyrics::Result> lyrics; // for media's song, when the Lyrics switch is on and they're found
        std::vector<Battery> batteries;
    } watch;
    media::Player* player = nullptr;
    // Mic mute (the driver's micMuted setting) and the mic's level for the button's glow;
    // the soundboard (null where it doesn't run) and which page of pads its card shows.
    bool micAvailable = false, micMuted = false;
    float micLevel = -100; // dBFS, as displayed (falls slowly)
    bool levelsForWatch = false; // the watch's mic button wants the meters
    sb::Board* board = nullptr;
    yt::Client* youtube = nullptr;   // YouTube search for the soundboard (RunOverlay's)
    std::string youtubePreview;      // a result whose sound link is being fetched, to play when it comes
    std::vector<sb::SoundInfo> sounds; // board->List(), refreshed by RunOverlay
    sb::PlayState soundState;
    int soundPage = 0;
    // Removing sounds. The watch card: Edit mode (each pad gets a trash badge; a pad's first tap
    // asks, the second removes); it ends by itself after a while untouched. Times: SteadyNow().
    bool soundEdit = false;
    double soundEditAt = 0;
    std::string soundAsk; // the sound file waiting for its second tap, "" = none
    double soundAskAt = 0;
    std::string soundNote; // "Removed X (it's in the Recycle Bin)", shown for a few seconds
    double soundNoteAt = -100;
    float soundScrub = -1; // the playing sound's bar being dragged: where to (0..1), -1 = not
    float soundVolumeDrag = -1; // the soundboard's volume bar being dragged: the volume shown (0..1), -1 = not
    // The Files card (files.h): what it shows and does is up to whoever opened it.
    files::Browser files;
    keys::Keyboard keyboard; // the keyboard card (whoever needs text opens it; RunOverlay shows it)
    bool photoFilesWanted = false; // the Viewfinder card's "Open folder": RunOverlay opens the Files card on the photos
    int gadget = 0; // the Gadgets page's section: 0 Viewfinder, 1 Voice changer
    int fix = -1;   // Home's "Something wrong?" fix that's open (page_fixes.cpp), -1 none
    int setupStep = -1;       // the first-run setup's screen (page_setup.cpp), -1 not showing
    bool setupChecked = false; // whether it was offered this run
    int tabLast[6] = { -1, -1, -1, -1, -1, -1 }; // each top tab's sub-page last open (kTabs; -1: its first)

    // The voice changer's voices (voices.ini next to wrist.ini; the built-in ones aren't saved), the one
    // picked and whether it's on. VoiceSync sends it to the driver whenever it changes.
    struct VoiceEntry
    {
        std::string name;
        voicefx::Params p;
        bool builtin = false;
    };
    struct VoiceLib
    {
        bool loaded = false, on = false, dirty = false;
        int64_t fileStamp = 0;     // voices.ini as we last read or wrote it (Voice Lab saves it too)
        double fileCheckedAt = 0;
        std::vector<VoiceEntry> voices;
        int selected = 0;
        std::string sent;       // the text last sent to the driver
        double sentAt = 0;
        bool wasConnected = false;
        int testCount = -1;     // the driver's finished tests when Record was pressed (-1: not waiting)
        double testAt = 0;
        double playingUntil = 0;
        bool hear = false;     // Hear yourself (not saved: it starts off, so it's never left on by surprise)
        float hearVolume = 0.7f; // (saved)
        std::string hearSent;
    } voiceFx;
    bool crashFilesWanted = false; // the Debug page's "Show in file browser": the Files card on the crash reports
    // The photo card: the pictures of the folder it was opened from (newest first) and the one shown.
    // Picking one in the Files card's grid fills it in and sets photoViewWanted (RunOverlay opens the card).
    struct PhotoView
    {
        std::vector<std::filesystem::path> list;
        int index = 0;
        double deleteArmedUntil = 0; // Delete was pressed once: a second press before this removes it
        std::string message;         // "Copied", for a moment
        double messageAt = -100;
        // A caption being typed for the picture shown (caption.h), then being made.
        bool captioning = false, caretOn = false;
        bool cropping = false;       // ... or the part to keep being dragged out
        caption::Part part;
        int cropGrab[2] = {};        // what each hand's laser is on (CropGrab's bits; lit)
        ImVec4 picture{};            // where the picture is on the card (its pixels)
        const char* made = "";       // what `job` does, done ("Captioned")
        keys::Field words;
        std::shared_ptr<caption::Job> job;
        const std::filesystem::path* Current() const { return index >= 0 && index < static_cast<int>(list.size()) ? &list[index] : nullptr; }
    } photoView;
    bool photoViewWanted = false;
    // The notification popping up in front of you (kCardPopup), run by RunOverlay: which one, how
    // far along (a chip first; pointed or looked at, it opens into the card; then it leaves), the
    // countdown ring (1 = full), and how many more are waiting behind it.
    struct Popup
    {
        enum Phase { None, Chip, Card, Leaving } phase = None;
        uint64_t id = 0;
        double phaseAt = 0; // media::SteadyNow() when this phase began
        float ring = 1;
        int more = 0;
        bool opened = false; // it's the card now (Leaving: shrink from the card, not the chip)
        bool folded = false; // eye mode: the card folded back into the chip when you looked away (Chip: shrink from the card)
        bool eyes = false;   // eye mode: placed at the left edge, opened by looking, pressed by look + trigger
    } popup;
    int alertsTab = 0; // the notification list card's tab: 0 all, 1 Windows, 2 apps
    bool alertsWanted = false; // the pop-up's "Open the list": RunOverlay opens the list card
    std::string folderForAddon, folderForSetting; // an add-on's folder setting being picked (its file, the setting's id): RunOverlay opens the Files card
    bool soundFilesWanted = false; // the Audio page's "Add sounds": RunOverlay opens the Files card for the soundboard
    // The watch's buttons this frame, in wrist-display pixels (previous, play/pause, next,
    // stats, the song's progress bar); zero-size when not shown. watchHover/watchPress: which one
    // the pointer is on.
    ImVec4 watchFace{}; // the watch's outline, in watchButtons' pixels (a held button's stretch stays inside it: moves.cpp)
    ImVec4 watchButtons[kWatchButtons] = {}; // ... 3 the performance card, 4 the progress bar (seek)
    perf::Stats perf;                   // the performance card's numbers
    // Each watch card this frame: its draw list (see DrawCardWindow), its rectangle and its
    // header buttons (0 pop out / put back on the wrist, 1 close) in its texture's pixels,
    // and the pointer on it.
    struct CardView
    {
        ImDrawList* list = nullptr;
        ImVec4 rect{}, buttons[2]{};
        // A pointer dot per hand ([0] left, [1] right), and the header button it's on.
        bool cursorOn[2] = {};
        ImVec2 cursor[2]{};
        float cursorDepth[2] = {};
        int handHover[2] = { -1, -1 };
        int hover = -1, press = -1; // a header button either hand is on (lit) / just pressed
        // The Now playing card's media targets (kWatch* numbers; card pixels) and which one a
        // hand is on / was just pressed.
        ImVec4 media[kCardTargets]{}; // (the soundboard card: its pads etc., kSound*)
        int mediaHover[2] = { -1, -1 }, mediaPress = -1;
        // Eye mode (the pop-up): where the eyes are on it (px) and the button they snap to.
        bool eyeOn = false;
        ImVec2 eye{};
        int eyeHover = -1;
        // How far below the texture's middle the card's middle sits when it's on the wrist (px),
        // so a card flying back can end exactly where it will be drawn.
        float wristDrop = 0;
    } cards[kCardCount];
    // Add-on buttons (style "button") drawn this frame, on the wrist display (surface 0) or
    // the add-on panel card (surface 1), in that surface's pixels; and which one the
    // pointer is on / was just pressed (indexes into this list).
    struct AddonButton
    {
        int surface = 0;
        ImVec4 rect{};
        addons::Addon* addon = nullptr;
        std::string id;
    };
    std::vector<AddonButton> addonButtons;
    // What can be pressed on the Buttons card this frame (card pixels): its Favorites / Done pill (no key), then the
    // tiles. An add-on's is kept by name: the add-on may be gone by the time it's pressed.
    struct ButtonTile
    {
        ImVec4 rect{};
        std::string key, addonFile, id;
        int target = -1; // FragmentsVR's own: its kWatch* number
    };
    std::vector<ButtonTile> buttonTiles;
    bool buttonsEdit = false;     // picking favorites
    double buttonsFullAt = -100;  // media::SteadyNow() when one too many was starred
    float buttonsScroll = 0, buttonsScrollMax = 0;
    std::string dockHover;        // the dock button pointed at, since when (ImGui time), and whether it's still lifting
    double dockHoverAt = -100;
    bool dockMoving = false;
    int tileBack = -1;     // a watch button pulled off and let go in the room: it grows back into its slot (from tileBackAt)
    double tileBackAt = 0;
    // Its size, 0..2 (WristSettings::watchSize; in between, and a little past the ends, while it's stretched or settles),
    // where its card ends at each size (pixels; DrawHudWindow), and whether a hand is stretching it.
    float watchLevel = 1;
    float watchEnds[3] = {};
    bool watchStretching = false;
    // A button being pulled off the watch (moves.h): which, what it's doing (0 nothing, 1 holding on, 2 loose in a hand,
    // 3 flying back), how far it's stretched (0..1), which way (and how much of that is along the watch), and whether
    // letting go gives it back. `glow`: the button whose card is being held near the watch (it would go back too).
    struct PullView
    {
        int target = -1, phase = 0;
        ImVec2 size{ 126, 60 };
        float stretch = 0, flat = 0;
        ImVec2 dir{ 1, 0 };
        double looseAt = 0;
        bool near_ = false;
        ImDrawList* list = nullptr;
    } pull;
    int pullGlow = -1;
    // Your PC's windows in VR (desk.h), what the picker's pointer can press, and how far it's scrolled.
    desk::Desk* desk = nullptr;
    struct DeskTarget
    {
        enum Kind { Tile, BringAll, Follow, HideAll, AwayAll };
        ImVec4 rect;
        int kind, index;
        uint64_t key = 0; // a tile's window (desk::Source::Key): the list is refreshed every few seconds
    };
    std::vector<DeskTarget> deskTargets;
    float deskScroll = 0, deskScrollMax = 0;
    std::vector<Extra> extras; // small textures of their own to draw this frame (the bar under a window)
    // The page open on the watch in place of the song and the batteries.
    enum { PageNone, PageWindows, PageVoice };
    int watchPage = PageNone;
    std::string voiceDrag;       // whose volume is being dragged, and where it is
    float voiceDragVolume = 100;
    double leaveAskUntil = 0;    // Leave call was pressed once
    int addonHover[2] = { -1, -1 }; // per hand
    float addonScroll[kPanelSlots] = {};    // each add-on panel's scroll offset, in px (when its lines don't all fit)
    float addonScrollMax[kPanelSlots] = {}; // how far it can scroll (0 = everything fits)
    int addonPress = -1;
    bool AddonButtonLit(int index) const { return index >= 0 && (addonHover[0] == index || addonHover[1] == index); }
    int watchHover = -1, watchPress = -1;
    // The media card's lyric line last drawn, the one before it and when it changed (steady
    // seconds; drives the slide, see kLyricSlideSeconds), and the song they belong to.
    int lyricLine = -1, lyricPrev = -1;
    double lyricChangedAt = -100;
    std::string lyricKey;
    // Where the other controller's tip lines up with the wrist display (pixels) and how far
    // in front of it (meters), while it's close: drawn as a pointer dot.
    ImVec4 hudCards[2] = {}; // the wrist display's cards this frame (watch, add-ons), in pixels
    bool cursorOn = false;
    ImVec2 cursor{};
    float cursorDepth = 0;
    const SystemSnapshot& system() const
    {
        static const SystemSnapshot none;
        return sys ? *sys : none;
    }
    uint64_t recorded = 0;
    std::map<std::string, std::vector<float>> history; // recent stats for the sparklines
    // Audio meters, as displayed: fast rise, slow fall. [0] mic, [1] game.
    float meterRms[2] = { -100, -100 }, meterPeak[2] = { -100, -100 };
    float peakHold[2] = { -100, -100 }, holdAge[2] = {};
    float talkPeak = -100; // the mic's recent loudest, decaying slowly: drives the hint

    void Record(DriverLink& link)
    {
        if (link.statsVersion == recorded)
            return;
        recorded = link.statsVersion;
        for (const char* key : { "sendFps", "mbps", "encodeMs", "trackingHz", "hsGpuPct", "hsAppFps", "hsDecodeMs" }) {
            std::vector<float>& h = history[key];
            h.push_back(link.StatF(key));
            if (h.size() > kHistory)
                h.erase(h.begin());
        }
    }
};

// The soundboard card's pads: up to 8 sounds; with more it pages, 7 sounds a page and the 8th pad
// turns the page (back on its left half, forward on its right). (Adding sounds is the "+" in the card's header.)
// SoundPadIndex: the sound on pad `pad`, or kPadMore / kPadNone (kPadAdd: no longer a pad).
enum { kPadNone = -1, kPadAdd = -2, kPadMore = -3 };
inline int SoundPages(const Ui& ui)
{
    const int n = static_cast<int>(ui.sounds.size()), per = kSoundPads - 1;
    return n <= kSoundPads ? 1 : (n + per - 1) / per;
}
// Where on the soundboard card's progress bar / volume bar (its pointer target `r`) the pointer
// at u is, 0..1: the targets reach a little past the bar's ends (10 / 8 px).
inline float SoundBarValue(const ImVec4& r, int target, float u)
{
    const float m = target == kSoundSeek ? 10.0f : 8.0f;
    const float f = (u - (r.x + m)) / std::max(1.0f, r.z - r.x - 2 * m);
    return f < 0 ? 0 : f > 1 ? 1 : f;
}
inline int SoundPadIndex(const Ui& ui, int pad)
{
    const int n = static_cast<int>(ui.sounds.size()), per = kSoundPads - 1;
    if (n <= kSoundPads)
        return pad < n ? pad : kPadNone;
    if (pad == per)
        return kPadMore;
    const int s = (ui.soundPage % SoundPages(ui)) * per + pad;
    return s < n ? s : kPadNone;
}

// The top bar's tabs, each a group of pages shown as pills under it (asked 2026-12-20: fewer tabs, sub-tabs like
// Gadgets'). ui.page stays an index into kPages, so anything that opens a page directly still works.
struct TabGroup
{
    const char* name;
    const char* icon; // DrawPageIcon's
    const char* pages[3];
};
inline constexpr TabGroup kTabs[6] = {
    { "Home", "Home", { "Overview", "Notifications", "Debug" } },
    { "Picture", "Picture", { "Picture", "Display", nullptr } },
    { "Sound", "Audio", { "Audio", "Soundboard", nullptr } },
    { "Body", "Controllers", { "Controllers", "Play space", "Face & eyes" } },
    { "Watch", "Watch", { "Watch", "Add-ons", nullptr } },
    { "Gadgets", "Gadgets", { "Gadgets", nullptr, nullptr } }, // (its own: unrelated to the watch, user 2026-12-20)
};
inline constexpr const char* kPages[] = { "Overview", "Picture", "Display", "Audio", "Controllers", "Play space", "Face & eyes", "Watch", "Gadgets", "Notifications", "Add-ons", "Debug",
    "Soundboard" }; // (new pages go at the end: screenshots and --page use the numbers)
inline int PageOf(const char* name) // kPages index (0 if none)
{
    for (int i = 0; i < static_cast<int>(sizeof(kPages) / sizeof(kPages[0])); ++i)
        if (std::strcmp(kPages[i], name) == 0)
            return i;
    return 0;
}

// ---------------------------------------------------------------- shared types

// Each add-on's lines, with the add-on they're from (so its buttons reach it).
using HudGroups = std::vector<std::pair<addons::Addon*, const std::vector<addons::HudLine>*>>;

struct Offscreen
{
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11RenderTargetView> rtv;
    bool Create(ID3D11Device* device, int width = kPanelWidth, int height = kPanelHeight)
    {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = width;
        td.Height = height;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        return SUCCEEDED(device->CreateTexture2D(&td, nullptr, &texture)) &&
               SUCCEEDED(device->CreateRenderTargetView(texture.Get(), nullptr, &rtv));
    }
};

// ---------------------------------------------------------------- functions, by the file that defines them

// common.cpp
void Log(const char* fmt, ...);
std::filesystem::path ExeDir();
void OpenLog(const wchar_t* name);
void InstallCrashHandler(); // (OpenLog calls it) minidump + log line on a crash
std::filesystem::path CrashFolder(); // Documents\FragmentsVR\Crash reports (driver and panel crash reports)
void SetupStyle(float baseSize);
ComPtr<ID3D11ShaderResourceView> LoadTexture(ID3D11Device* device, const std::filesystem::path& file, ImVec2* size);
bool SavePng(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11Texture2D* source, const std::filesystem::path& file);

// widgets.cpp
bool HasFaceEyes(const DriverLink& link);
ImVec4 Mix(const ImVec4& a, const ImVec4& b, float t);
void GradientBar(ImDrawList* dl, ImVec2 a, ImVec2 b, const ImVec4& c0, const ImVec4& c1);
// While alive, drawing is solid: a dimmed (disabled) control's colors are faded toward the background instead of
// see-through, so overlapping shapes (a slider's knob over its bar) don't show through each other. fade(c) gives the color.
struct SolidFade
{
    float amount, saved;
    explicit SolidFade(float extra = 1.0f) : saved(ImGui::GetStyle().Alpha)
    {
        amount = saved * extra;
        ImGui::GetStyle().Alpha = 1.0f;
    }
    ~SolidFade() { ImGui::GetStyle().Alpha = saved; }
    SolidFade(const SolidFade&) = delete;
    SolidFade& operator=(const SolidFade&) = delete;
    ImVec4 operator()(const ImVec4& c) const
    {
        ImVec4 m = Mix(col::Bg, c, amount * c.w);
        m.w = 1.0f;
        return m;
    }
};
void Text(ImFont* font, float size, const ImVec4& color, const char* text);
void GlitchText(ImFont* font, float size, const char* text);
bool Switch(const char* id, bool* on);
float LineHeightOf(ImFont* font, float size);
float CenteredY(float rowTop, float rowH, float h);
float CapsY(ImFont* font, float size, float centerY); // the y for AddText that puts the capitals' middle there (a line of text has spare room on top: centering it looks low)
bool PillButton(const char* label); // ImGui::Button with the label centered by CapsY
bool LabeledSwitch(const char* id, bool* on, const char* label, float rowH);
bool Segmented(const std::vector<std::string>& options, float* value, float right);
void DrawPageIcon(ImDrawList* dl, const char* page, ImVec2 c, float size, ImU32 color); // top-bar tab icons
// A pill under a title (Gadgets' sections, a tab's sub-pages): an icon (0 camera, 1 microphone, or `pageIcon`: a
// page's icon), the name, and a lime dot when `lit`. Returns true when pressed.
bool SectionPill(const char* label, int icon, bool selected, bool lit, const char* pageIcon = nullptr);
void DrawTrashIcon(ImDrawList* dl, ImVec2 c, float size, ImU32 color); // a bin with its lid, `size` tall (hud.cpp)
void DrawScissorsIcon(ImDrawList* dl, ImVec2 c, float size, ImU32 color); // open scissors, `size` tall (hud.cpp)
void Tag(const char* text, const ImVec4& color);
bool GhostButton(const char* label, ImVec2 padding = ImVec2(18, 10));
bool PrimaryButton(const char* label, ImVec2 padding = ImVec2(22, 12));
// The watch's square style, used by the panel's buttons, pills and boxes too (2026-12-20).
inline const ImVec4 kSquareFill(0.098f, 0.082f, 0.161f, 1.0f);   // a button's or pill's face
inline const ImVec4 kSquareHover(0.165f, 0.137f, 0.251f, 1.0f);  // ...pointed at
inline const ImVec4 kSquareShadow(0.169f, 0.153f, 0.282f, 1.0f); // the solid shadow down-right
inline constexpr float kSquareR = 10;                             // corner radius (times S())
void BeginCard(const char* id, float width, float height = 0);
void EndCard();
void BeginBox(const char* id, float width, float height = 0); // a section's card, boxed (square style); ends with EndCard
void CardLabel(const char* text, const ImVec4& color = col::Accent);
void StatCard(const char* id, const char* label, const char* value, const char* unit, const ImVec4& accent, float width,
    const std::vector<float>* history, const char* tag = nullptr, const ImVec4* tagColor = nullptr);
void DualCard(const char* id, const char* label, const char* a, bool aOn, const char* b, bool bOn, const char* onWord,
    const char* offWord, float width);
// A page's title row (name, dim note, pill buttons at the right); returns the button clicked or -1.
int PageTitleRow(const char* title, const char* sub, float width, std::initializer_list<std::pair<const char*, bool>> buttons);
// Set by the panel when a tab's pills are drawn above a page (y, where the pills end, their height): the page's
// PageTitleRow then puts its note and buttons on that row and leaves out the title, which the pill already says.
struct PillRow
{
    float y = -1, endX = 0, h = 0;
};
extern PillRow g_pillRow;
// Segmented sub-tabs (smaller than SectionPill): left-aligned at the cursor.
void SubTabs(std::initializer_list<const char*> labels, int* selected);
// A setting's help: its first sentence, the rest behind "More" (wraps at local x wrapX; size 0: the usual).
void BriefHelp(const char* id, const char* text, float wrapX, float size = 0);
const char* ValueWords(const std::string& key, float v); // a slider value in words ("brighter shadows"), or ""

// A filled rounded tile (Overview stats, preset tiles): content inside, then EndTile().
void BeginTile(const char* id, float width, float height, ImVec2 padding = ImVec2(26, 20));
void EndTile();
// A small rounded tag filled with its color at low alpha, text in the color (e.g. "steady").
void TagPill(ImDrawList* dl, ImVec2 topRight, const char* text, const ImVec4& color);
void Hint(const char* text);
bool ResetButton(const char* id);
void LevelsCard(DriverLink& link, Ui& ui, float width);
bool ResourceChip(const char* label, const char* value, float fill, ImVec2 size);

// page_overview.cpp
void DrawBreakdown(DriverLink& link, Ui& ui);
void DrawOverview(DriverLink& link, Ui& ui, float width);
void LaunchQuestInstall(); // page_overview.cpp: the installer's Your Quest page

// page_settings.cpp
bool StepButton(const char* id, bool plus);
SettingRow* FindSetting(DriverLink& link, const char* key);
void ApplyValues(DriverLink& link, Ui& ui, const std::vector<std::pair<const char*, float>>& values, std::string what);
void ApplyTuneResult(DriverLink& link, Ui& ui);   // page_settings.cpp: applies a finished connection test once
void TuneProgress(DriverLink& link, float width); // page_settings.cpp: the running test's step and progress bar
bool ApplyPresetNamed(DriverLink& link, Ui& ui, const char* name); // page_settings.cpp: "Sharpest", "Dark games", "Strong"...
void FixCard(DriverLink& link, Ui& ui, float width); // page_fixes.cpp: Home's "Something wrong?" guided fixes
void PictureChoice(DriverLink& link, Ui& ui, float inner); // page_settings.cpp: the picture presets and the connection test
void MicCheckBody(DriverLink& link, Ui& ui, float inner);  // page_settings.cpp: "Set my mic level" and its result
void DrawSetup(DriverLink& link, Ui& ui, float width);     // page_setup.cpp: the first-run setup (ui.setupStep >= 0)
void DrawSoundboardPage(Ui& ui, float width);             // page_settings.cpp: the Sound tab's Soundboard page
// The Files card set up for the soundboard: add sounds from the PC, or remove them from
// "Your sounds" (page_settings.cpp).
files::Request SoundFilesRequest(Ui& ui);
files::Request PhotoFilesRequest(Ui& ui);
files::Request AddonFolderRequest(Ui& ui, const std::string& addonFile, const std::string& setting); // page_addons.cpp
// page_watch.cpp: rows shared with the Gadgets page (wrist.ini is saved once a slider is let go)
void SaveWristSoon(Ui& ui);
void FlushWristSave(Ui& ui);
bool WristSlider(const char* label, float* v, float mn, float mx, float def, const char* fmt, float width);
void ToggleRow(const char* id, const char* title, const char* detail, bool* value, bool enabled, bool first);
bool SliderToggleRow(const char* id, const char* title, const char* detail, float* v, float lo, float hi, float def, const char* fmt, bool enabled);
// page_gadgets.cpp
void DrawGadgetsPage(DriverLink& link, Ui& ui, float width);
void VoiceSync(DriverLink& link, Ui& ui); // every frame: the voice changer to the driver
void DrawSettingsPage(DriverLink& link, Ui& ui, const char* group, float width);

// page_playspace.cpp
void DrawPlaySpacePage(Ui& ui, float width);

// page_debug.cpp: crash reports
void DrawDebugPage(Ui& ui, float width);
files::Request CrashFilesRequest(Ui& ui);

// panel.cpp
void DrawPanel(DriverLink& link, Ui& ui);

// hud.cpp
float DrawHudContent(const HudGroups& groups, ImDrawList* dl, ImVec2 p, float width, float scale);
void DrawBellIcon(ImDrawList* dl, ImVec2 c, float s, ImU32 color); // a bell about `s` tall, centered on c
void DrawHudWindow(Ui& ui);
void DrawPullWindow(Ui& ui); // a button pulled off the watch
void DrawExtraWindows(Ui& ui); // Ui::extras
// sky.cpp: the sky behind the watch's clock at `hour` (0..24, local), filling a..b with rounded top corners; the sun and
// the moon stand at bodyX. SkyInks: text colors that read on it.
struct SkyInk { ImVec4 clock, date, session; };
SkyInk SkyInks(float hour);
void DrawSky(ImDrawList* dl, ImVec2 a, ImVec2 b, float radius, float hour, bool hills, float bodyX, float fade = 0); // fade: how far the land sinks in below b.y
void DrawCardWindow(Ui& ui, int kind);

// wrist.cpp
WristSettings LoadWrist(const std::filesystem::path& folder);
void SaveWrist(const std::filesystem::path& folder, const WristSettings& w);
vr::HmdMatrix34_t Mul(const vr::HmdMatrix34_t& a, const vr::HmdMatrix34_t& b);
vr::HmdMatrix34_t Inverse(const vr::HmdMatrix34_t& a);
vr::HmdMatrix34_t Blend(const vr::HmdMatrix34_t& a, const vr::HmdMatrix34_t& b, float turn, float move);
void MirrorPose(float p[3][4]);
vr::HmdMatrix34_t WristTransform(const WristSettings& w);
// The watch's scale at its size (moves.h: small, medium, large), and its overlay's width in meters. The cards on the wrist share it.
inline float g_watchZoom = 1;
inline float WatchWidth(const WristSettings& w) { return w.size / 100.0f * g_watchZoom; }
vr::HmdMatrix34_t HudOverlayTransform(const WristSettings& w);
vr::HmdMatrix34_t CardOverlayTransform(const WristSettings& w, int card, float watchTop);

// page_watch.cpp
void DrawWatchPage(Ui& ui, float width);

// page_addons.cpp
void DrawAddonsPage(Ui& ui, float width);

// page_notifications.cpp
void DrawNotificationsPage(Ui& ui, float width);
// Moves what add-ons posted (notify.post) into the notification list. Call after addonHost.Update().
void TakeAddonNotifications(addons::Host& host, alerts::Store& store);

// render.cpp
bool CreateDevice(ComPtr<ID3D11Device>* device, ComPtr<ID3D11DeviceContext>* context);
bool InitVr(vr::EVRApplicationType type, int attempts);
void LoadLogo(ID3D11Device* device, Ui& ui);
extern ImTextureID g_iconSoundboard, g_iconSoundboardBig, g_iconControllers, g_iconAddons; // render.cpp: icons drawn from shapes, white, tinted when drawn
// The media card's cover: a texture for `art` in ui.texArt (null clears it).
void SetMediaArt(ID3D11Device* device, Ui& ui, const std::shared_ptr<const media::Art>& art);
// A web picture (thumbs.h) as a texture, 0 until it has arrived.
void SweepThumbTextures(); // once a second or so, from the main loop
ImTextureID ThumbTexture(const std::string& url, const media::Picture** picture = nullptr); // picture: its size (frames: animated, plays itself)
// Tiled images (halftone, static): ImGui's DX11 backend clamps textures, so a draw callback
// switches to a wrapping sampler for just those quads. TilingReady() is false until RenderTo
// has run once (then DrawTiled draws nothing rather than a stretched streak).
void UseWrapSampler(const ImDrawList* list, const ImDrawCmd* cmd);
bool TilingReady();
// (pullRtv: the button being pulled off the watch)
void RenderTo(ID3D11DeviceContext* context, ID3D11RenderTargetView* rtv, DriverLink& link, Ui& ui,
    ID3D11RenderTargetView* hudRtv = nullptr, bool drawPanel = true, ID3D11RenderTargetView* const* cardRtvs = nullptr, ID3D11RenderTargetView* pullRtv = nullptr);

// overlay.cpp
int RunOverlay();

// Cards play their turn-on effect when they open (only in the live overlay: screenshots and
// tests keep it off so their pictures stay the same).
inline bool g_cardFx = false;
// The turn-on timing (seconds), and which cards are still playing it (set by DrawCardWindow;
// RunOverlay redraws those every frame, since a card otherwise only redraws when it changes).
inline constexpr float kSpark = 0.03f, kSquash = 0.08f, kAppearTime = 0.2f;
inline bool g_cardAppearing[kCardCount] = {};
// When a card next needs a redraw by itself (media::SteadyNow(), 0 = no need): an animated GIF's
// next frame. RunOverlay redraws the card then and clears it; drawing it sets the next one.
inline double g_cardRedrawAt[kCardCount] = {};
// Set while drawing the panel by something on it that moves by itself (the Overview's turning body view):
// the panel is then redrawn every loop instead of once a second.
inline bool g_panelAnimating = false;
// Popping a card off the watch (its pop-out button): when (media::SteadyNow(), 0 = never), for the
// lift-off motion (RunOverlay) and the explosion (its first kLandTime), outline flash, light sweep and sparks (DrawCardWindow).
inline constexpr double kPopTime = 0.5;
inline double g_cardPopAt[kCardCount] = {};
inline bool CardPopping(int k) { return g_cardPopAt[k] > 0 && media::SteadyNow() - g_cardPopAt[k] < kPopTime; }
// Sending it back (the same button): it flies to its spot above the watch (kReturnTime, still
// drawn in its floating layout), then lands there with an explosion, a flash and sparks (kLandTime more).
inline constexpr double kReturnTime = 0.45, kLandTime = 0.28;
inline constexpr double kTakenTime = 0.18; // a card let go by the watch shrinks into its button (overlay.cpp)
inline double g_cardReturnAt[kCardCount] = {};
inline bool CardReturning(int k) { return g_cardReturnAt[k] > 0 && media::SteadyNow() - g_cardReturnAt[k] < kReturnTime; }
// Closing a card: an old TV switching off (it folds to a bright line, the line to a dot, the dot
// fades), kCloseTime long, from g_cardCloseAt[k]. It stays on screen meanwhile (RunOverlay), and
// an add-on's panel is only closed for real once it has played.
inline constexpr double kCloseTime = 0.35;
inline double g_cardCloseAt[kCardCount] = {};
inline bool CardClosing(int k) { return g_cardCloseAt[k] > 0 && media::SteadyNow() - g_cardCloseAt[k] < kCloseTime; }
inline bool CardLanding(int k)
{
    const double s = media::SteadyNow() - g_cardReturnAt[k];
    return g_cardReturnAt[k] > 0 && s >= kReturnTime && s < kReturnTime + kLandTime;
}
// Which of the hand-inked outline's drawings is shown (they swap a few times a second, like a
// hand-drawn line boiling). 0 outside the live overlay so screenshots stay the same.
inline constexpr int kInkFrames = 3;
inline int g_inkFrame = 0;

// screenshot.cpp
int RunScreenshot(const std::filesystem::path& out, int page, float baseSize, bool demo, int breakdown);

// desktop.cpp
int RunDesktop(HINSTANCE inst);

// vrview.cpp
int RunVrView(HINSTANCE inst);

// restart.cpp
int RunRestartSteamVr(const std::wstring& steamVrDir, DWORD gamePid);
bool StartRestartHelper(DWORD gamePid);
DWORD RunningGame(std::string* name); // the game SteamVR is running (its pid; 0 = none), and its name

// ---------------------------------------------------------------- globals
// Set from the command line (main.cpp) for --screenshot and the test modes; the updater and store.

extern Updater g_updater; // page_overview.cpp
extern Store g_store; // page_overview.cpp
extern bool g_updaterStarted; // page_overview.cpp
extern bool g_quitForUpdate; // page_overview.cpp: a panel-only update is waiting for this panel to quit
extern int g_shotScroll; // panel.cpp
extern bool g_shotNoToast; // panel.cpp
extern bool g_shotStore; // screenshot.cpp
extern int g_shotUpdate; // screenshot.cpp
extern int g_shotBindEdit; // screenshot.cpp
extern bool g_shotFloor; // screenshot.cpp
extern bool g_demoHealthy; // screenshot.cpp
extern bool g_demoOldQuest; // screenshot.cpp: --old-quest, a Quest app too old for this PC is searching
extern bool g_demoNoMic;    // screenshot.cpp: --no-mic, Steam's virtual microphone is missing
extern bool g_shotNoWatch, g_shotNoMedia, g_shotStats, g_shotLyrics, g_shotNoArt; // screenshot.cpp
extern int g_shotWatchButtons;
extern bool g_shotMediaCard;
extern bool g_shotSoundCard;
extern bool g_shotFloating; // screenshot.cpp
extern std::string g_shotPress; // screenshot.cpp
extern int g_shotHover; // screenshot.cpp
extern std::wstring g_wristReplayLog; // screenshot.cpp
extern double g_wristReplayAt; // screenshot.cpp

} // namespace panel
