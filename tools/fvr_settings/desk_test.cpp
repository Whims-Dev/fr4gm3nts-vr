// Windows in VR, tried out without a headset: FVR_SHOT_DESKTEST=1 (nothing is sent to Windows) or 2 (a made-up hand really
// clicks, drags, scrolls and types, in small windows of its own; it refuses while someone is using the PC). Writes out.txt.
#include "desk.h"

#include <dwmapi.h>

#include <cmath>
#include <fstream>
#include <future>

namespace panel {

namespace {

struct TestWindow // on its own thread, like any other program's; writes down what reaches it
{
    HWND hwnd = nullptr;
    std::mutex mutex;
    std::vector<std::string> got;
    std::thread thread;

    static LRESULT CALLBACK Proc(HWND h, UINT m, WPARAM w, LPARAM l)
    {
        TestWindow* self = reinterpret_cast<TestWindow*>(GetWindowLongPtrW(h, GWLP_USERDATA));
        auto note = [&](std::string s) {
            if (self) {
                std::lock_guard lock(self->mutex);
                self->got.push_back(std::move(s));
            }
        };
        const std::string at = " " + std::to_string(static_cast<short>(LOWORD(l))) + " " + std::to_string(static_cast<short>(HIWORD(l)));
        switch (m) {
        case WM_LBUTTONDOWN: note("left down" + at); break;
        case WM_LBUTTONUP: note("left up" + at); break;
        case WM_RBUTTONDOWN: note("right down" + at); break;
        case WM_RBUTTONUP: note("right up" + at); break;
        case WM_MOUSEWHEEL: note("wheel " + std::to_string(GET_WHEEL_DELTA_WPARAM(w))); break;
        case WM_CHAR: note("char " + std::to_string(w)); break;
        case WM_KEYDOWN: note("key " + std::to_string(w) + (GetKeyState(VK_CONTROL) < 0 ? " ctrl" : "") + (GetKeyState(VK_SHIFT) < 0 ? " shift" : "")); break;
        case WM_DESTROY: PostQuitMessage(0); return 0;
        default: break;
        }
        return DefWindowProcW(h, m, w, l);
    }
    void Open(const wchar_t* title, int x, int y, int w, int h, bool visible, bool topmost)
    {
        std::promise<void> ready;
        thread = std::thread([&, this] {
            SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
            WNDCLASSW wc{};
            wc.lpfnWndProc = Proc;
            wc.hInstance = GetModuleHandleW(nullptr);
            wc.lpszClassName = L"FvrDeskTest";
            wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
            RegisterClassW(&wc);
            hwnd = CreateWindowExW(topmost ? WS_EX_TOPMOST : 0, L"FvrDeskTest", title, WS_OVERLAPPEDWINDOW, x, y, w, h, nullptr, nullptr, wc.hInstance, nullptr);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
            if (visible)
                ShowWindow(hwnd, SW_SHOWNOACTIVATE);
            ready.set_value();
            MSG m;
            while (GetMessageW(&m, nullptr, 0, 0) > 0) {
                TranslateMessage(&m);
                DispatchMessageW(&m);
            }
        });
        ready.get_future().wait();
    }
    std::vector<std::string> Take()
    {
        std::lock_guard lock(mutex);
        return std::exchange(got, {});
    }
    void Close()
    {
        if (thread.joinable()) {
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
            thread.join();
        }
    }
    ~TestWindow() { Close(); }
};

vr::HmdMatrix34_t Turned(float x, float y, float z, float yaw) // yaw: to the left
{
    const float c = std::cos(yaw), s = std::sin(yaw);
    return { { { c, 0, s, x }, { 0, 1, 0, y }, { -s, 0, c, z } } };
}

vr::HmdMatrix34_t LookAt(const float from[3], const float to[3])
{
    float z[3] = { from[0] - to[0], from[1] - to[1], from[2] - to[2] };
    const float l = std::sqrt(z[0] * z[0] + z[1] * z[1] + z[2] * z[2]);
    for (float& v : z)
        v /= l;
    const float n = std::sqrt(z[0] * z[0] + z[2] * z[2]), x[3] = { z[2] / n, 0, -z[0] / n };
    const float y[3] = { z[1] * x[2] - z[2] * x[1], z[2] * x[0] - z[0] * x[2], z[0] * x[1] - z[1] * x[0] };
    return { { { x[0], y[0], z[0], from[0] }, { x[1], y[1], z[1], from[1] }, { x[2], y[2], z[2], from[2] } } };
}

} // namespace

void RunDeskTest(ID3D11Device* device, ID3D11DeviceContext* context, const std::filesystem::path& file, bool real)
{
    std::ofstream log(file);
    int bad = 0;
    auto check = [&](bool ok, const std::string& what) {
        log << (ok ? "ok    " : "WRONG ") << what << std::endl;
        bad += !ok;
    };
    LASTINPUTINFO last{ sizeof(last) };
    GetLastInputInfo(&last);
    if (real && GetTickCount() - last.dwTime < 20000) {
        log << "someone is using the PC: not now\n";
        return;
    }
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const HWND front = GetForegroundWindow();
    POINT mouse{};
    GetCursorPos(&mouse);

    desk::Desk d;
    std::vector<std::string> sent;
    if (!real)
        d.dryRun = &sent;
    d.Start(device, context, false);
    TestWindow a, cover;
    a.Open(L"FragmentsVR window test", 200, 200, 900, 600, true, !real);

    desk::Desk::Frame f;
    f.headValid = true;
    f.head = Turned(0, 1.6f, 0, 0);
    f.hand[1] = true;
    f.device[1] = 2;
    desk::Desk::Result r;
    unsigned hold = 0;
    auto run = [&](int frames) {
        for (int i = 0; i < frames; ++i) {
            r = d.Update(f);
            hold |= r.hold[1];
            Sleep(11);
        }
    };
    auto aim = [&](const desk::Window& w, float u, float v) { // the right hand's laser at that spot of the picture (0..1)
        const float W = w.width, H = W * w.h / w.w, local[3] = { (u - 0.5f) * W, (0.5f - v) * H, 0 };
        float to[3];
        for (int i = 0; i < 3; ++i)
            to[i] = w.world.m[i][0] * local[0] + w.world.m[i][1] * local[1] + w.world.m[i][3];
        const float from[3] = { 0.2f, 1.25f, -0.2f };
        f.pose[1] = f.tip[1] = LookAt(from, to);
    };
    desk::Source s;
    s.hwnd = a.hwnd;
    s.title = "test";
    s.app = "Test";
    d.Toggle(s, true); // (before the headset is known)
    run(40);
    check(d.Windows().size() == 1 && d.Windows()[0]->picture.texture, "captured: " + std::to_string(d.Windows()[0]->w) + " x " + std::to_string(d.Windows()[0]->h));
    const desk::Window& w = *d.Windows()[0];
    if (!w.w) {
        log << "stopped\n";
        return;
    }
    auto list = [&] { // what reached the window (or would have been sent)
        std::string all;
        for (const std::string& g : real ? a.Take() : std::exchange(sent, {}))
            all += (all.empty() ? "" : ", ") + g;
        return all;
    };
    auto has = [](const std::string& all, const char* what) { return all.find(what) != std::string::npos; };

    // Point: the mouse goes there.
    aim(w, 0.5f, 0.5f);
    run(40);
    POINT at{};
    GetCursorPos(&at);
    RECT frame{};
    DwmGetWindowAttribute(a.hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &frame, sizeof(frame));
    const POINT mid{ (frame.left + frame.right) / 2, (frame.top + frame.bottom) / 2 };
    if (real)
        check(WindowFromPoint(mid) != a.hwnd || std::abs(at.x - mid.x) <= 2 && std::abs(at.y - mid.y) <= 2, "pointing: the mouse is " + std::to_string(at.x - mid.x) + ", " + std::to_string(at.y - mid.y) + " off" + (WindowFromPoint(mid) != a.hwnd ? " (covered: left alone until it's clicked)" : ""));
    check(r.owns[1] && (hold & 2) && d.BarFor() == w.id, "the laser is on it, the trigger is held back from the game, the bar shows");
    list();

    // A shaky hand held on one spot: the mouse wanders far less than the laser does (Desk::Steady).
    {
        uint32_t seed = 12345;
        auto rnd = [&] { seed = seed * 1664525u + 1013904223u; return (seed >> 8) / 16777216.0f - 0.5f; };
        LONG lo = LONG_MAX, hi = LONG_MIN;
        for (int i = 0; i < 90; ++i) {
            aim(w, 0.5f + rnd() * 0.012f, 0.5f);
            run(1);
            POINT c{};
            if (real) {
                GetCursorPos(&c);
            } else { // (the last move that would have been sent)
                for (const std::string& g : sent)
                    sscanf_s(g.c_str(), "move %ld %ld", &c.x, &c.y);
            }
            if (i >= 30 && (real || !sent.empty())) // (once it's settled)
                lo = std::min(lo, c.x), hi = std::max(hi, c.x);
        }
        const float raw = 0.012f * (real ? frame.right - frame.left : GetSystemMetrics(SM_CXSCREEN));
        check(hi - lo <= raw * 0.4f, "a shaky hand: the mouse wanders " + std::to_string(hi - lo) + " px, the laser " + std::to_string(static_cast<int>(raw)) + " px");
        // ... and a real move isn't held back: swept across a third of it in 20 frames, it's there 5 frames after stopping.
        auto mouseX = [&] {
            POINT c{};
            if (real)
                GetCursorPos(&c);
            else
                for (const std::string& g : sent)
                    sscanf_s(g.c_str(), "move %ld %ld", &c.x, &c.y);
            return c.x;
        };
        aim(w, 0.35f, 0.5f);
        run(40);
        const LONG start = mouseX();
        for (int i = 1; i <= 20; ++i) {
            aim(w, 0.35f + 0.3f * i / 20, 0.5f);
            run(1);
        }
        run(5);
        const LONG early = mouseX();
        run(60);
        const LONG end = mouseX();
        const float left = end != start ? static_cast<float>(end - early) / (end - start) : 0.0f;
        check(std::fabs(left) < 0.03f, "a quick move: " + std::to_string(static_cast<int>(left * 100)) + " % of it still to go 5 frames after stopping");
        aim(w, 0.5f, 0.5f);
        run(40);
        list();
    }

    // Click, with a shaky hand: it stays one click.
    f.trigger[1] = 1;
    for (int i = 0; i < 12; ++i) {
        aim(w, 0.5f + (i % 2 ? 0.002f : -0.002f), 0.5f);
        run(1);
    }
    f.trigger[1] = 0;
    run(6);
    std::string got = list();
    auto middle = [&](const std::string& all) { // a click within a few pixels of the window's middle
        int x = 0, y = 0;
        const size_t p = all.find("left down ");
        POINT c = mid;
        ScreenToClient(a.hwnd, &c);
        return p != std::string::npos && sscanf_s(all.c_str() + p, "left down %d %d", &x, &y) == 2 && std::abs(x - c.x) <= 4 && std::abs(y - c.y) <= 4;
    };
    check(real ? middle(got) && has(got, "left up") : has(got, "button 2") && has(got, "button 4"), "click: " + got);

    // A double click with a drifting hand (7 px between the presses): both land on the same spot (Desk::NearClick).
    {
        run(30);
        list();
        std::vector<std::string> presses; // where each press went
        auto press = [&](float u) {
            aim(w, u, 0.5f);
            run(3);
            f.trigger[1] = 1;
            run(3);
            f.trigger[1] = 0;
            run(3);
            const std::string all = list();
            if (real) {
                const size_t p = all.find("left down ");
                presses.push_back(p == std::string::npos ? "" : all.substr(p, all.find(',', p) - p));
            } else { // the last move before the press
                const size_t b = all.find("button 2");
                const size_t m = b == std::string::npos ? std::string::npos : all.rfind("move ", b);
                presses.push_back(m == std::string::npos ? "" : all.substr(m, all.find(',', m) - m));
            }
        };
        press(0.5f);
        press(0.5f + 7.0f / std::max(1, w.w));
        check(presses.size() == 2 && !presses[0].empty() && presses[0] == presses[1], "double click, the hand drifting: " + (presses.size() == 2 ? presses[0] + " / " + presses[1] : std::string("?")));
        run(60); // (past the double-click time)
        list();
    }

    // Drag.
    f.trigger[1] = 1;
    run(5);
    for (int i = 0; i < 30; ++i) {
        aim(w, 0.5f + i * 0.01f, 0.5f);
        run(1);
    }
    run(15);
    f.trigger[1] = 0;
    run(6);
    got = list();
    check(real ? has(got, "left down") && has(got, "left up") : has(got, "button 4"), "drag: " + (real ? got : std::string("sent")));

    // The stick: press it for a right click, push it to scroll.
    f.stickClick[1] = true;
    run(4);
    f.stickClick[1] = false;
    run(4);
    got = list();
    check(real ? has(got, "right down") && has(got, "right up") : has(got, "button 8") && has(got, "button 16"), "right click: " + got);
    f.stickY[1] = -1;
    run(20);
    f.stickY[1] = 0;
    run(4);
    got = list();
    check(real ? has(got, "wheel -") : has(got, "button 2048 -"), "scroll: " + got);

    // Type.
    d.Type(w.id, 0, L'H', {});
    d.Type(w.id, 0, L'\x00e9', {});
    d.Type(w.id, VK_RETURN, 0, {});
    d.Type(w.id, 0, L'a', { false, true, false, false });
    run(10);
    got = list();
    check(real ? has(got, "char 72") && has(got, "char 233") && has(got, "key 13") && has(got, "key 65 ctrl") : has(got, "key 0 72") && has(got, "ctrl"), "typing: " + got);

    // Another window over it: the click still lands in this one.
    if (real) {
        cover.Open(L"FragmentsVR window test (cover)", 250, 250, 800, 500, true, false);
        SetWindowPos(cover.hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        SetWindowPos(cover.hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        aim(w, 0.5f, 0.5f);
        run(20);
        list();
        cover.Take();
        f.trigger[1] = 1;
        run(30);
        f.trigger[1] = 0;
        run(10);
        got = list();
        const std::vector<std::string> wrong = cover.Take();
        check(middle(got) && std::none_of(wrong.begin(), wrong.end(), [](const std::string& g) { return g.find("down") != std::string::npos; }), "covered by another window: " + got);
        cover.Close();
    }

    // The bar under it: bigger, and away from the PC's mouse.
    const_cast<ImVec4&>(d.barRects[desk::kBarBigger]) = ImVec4(850, 38, 912, 112);
    {
        const float wide = w.width, barW = std::clamp(0.5f * std::hypot(std::hypot(w.world.m[0][3], w.world.m[1][3] - 1.6f), w.world.m[2][3]), 0.2f, 1.6f);
        const float down = w.width * w.h / w.w * 0.5f + barW * desk::kBarH / desk::kBarW * 0.5f, right = (881 - desk::kBarW * 0.5f) * barW / desk::kBarW;
        float to[3];
        for (int i = 0; i < 3; ++i)
            to[i] = w.world.m[i][0] * right - w.world.m[i][1] * down + w.world.m[i][2] * 0.03f + w.world.m[i][3];
        const float from[3] = { 0.2f, 1.25f, -0.2f };
        f.pose[1] = f.tip[1] = LookAt(from, to);
        run(3);
        const int on = d.barHover;
        list();
        for (int i = 0; i < 2; ++i) { // twice: the bar is still there the second time
            f.trigger[1] = 1;
            run(4);
            f.trigger[1] = 0;
            run(4);
        }
        got = list();
        check(on == desk::kBarBigger && std::fabs(w.width / wide - 1.3225f) < 0.01f && got.empty(), "the bar's plus: " + std::to_string(wide) + " to " + std::to_string(w.width) + " m" + (got.empty() ? "" : ", sent: " + got));
    }

    // Look: nothing reaches the PC, and the game keeps the trigger.
    const_cast<desk::Window&>(w).touch = false;
    aim(w, 0.5f, 0.4f);
    run(2);
    hold = 0;
    list();
    f.trigger[1] = 1;
    run(10);
    f.trigger[1] = 0;
    run(5);
    got = list();
    check(got.empty() && hold == 0, "Look: nothing sent" + (got.empty() ? "" : ": " + got));
    const_cast<desk::Window&>(w).touch = true;

    // Carry it, push it away, and it stays where it's let go.
    f.tip[1] = f.pose[1];
    f.grip[1] = 1;
    run(3);
    const float x0 = w.world.m[0][3];
    for (int i = 0; i < 20; ++i) {
        f.pose[1].m[0][3] += 0.01f;
        f.tip[1] = f.pose[1];
        run(1);
    }
    const float x1 = w.world.m[0][3], z1 = w.world.m[2][3];
    f.stickY[1] = 1;
    run(20);
    f.stickY[1] = 0;
    const float z2 = w.world.m[2][3];
    f.grip[1] = 0;
    run(5);
    check(std::fabs(x1 - x0 - 0.2f) < 0.03f && z2 < z1 - 0.1f && std::fabs(w.world.m[2][3] - z2) < 0.02f, "carried " + std::to_string(x1 - x0) + " m, pushed " + std::to_string(z1 - z2) + " m away, stayed");
    f.hand[1] = false;
    run(2);

    // Gliding along: a small look leaves it, turning round brings it, "Follow me" off leaves it.
    d.BringAll();
    run(45);
    auto where = [&] { return std::pair(w.world.m[0][3], w.world.m[2][3]); };
    const auto p0 = where();
    f.head = Turned(0, 1.6f, 0, 0.5f);
    run(120);
    const auto p1 = where();
    check(std::hypot(p1.first - p0.first, p1.second - p0.second) < 0.01f, "a small look: it holds still");
    f.head = Turned(0, 1.6f, 0, 1.7f);
    run(40);
    const auto p2 = where();
    run(260);
    const auto p3 = where();
    const float angle = std::atan2(-p3.first, -p3.second);
    check(std::hypot(p2.first - p0.first, p2.second - p0.second) < 0.01f && std::fabs(angle - 1.7f) < 0.1f, "turned away: waits, then in front again (" + std::to_string(angle) + " of 1.7)");
    f.follow = false;
    f.head = Turned(1.5f, 1.6f, 0, 0);
    run(160);
    const auto p4 = where();
    check(std::hypot(p4.first - p3.first, p4.second - p3.second) < 0.01f, "Follow me off: it stays");
    d.BringAll();
    run(45);
    check(std::fabs(w.world.m[0][3] - 1.5f) < 0.1f && std::fabs(w.world.m[2][3] + 1.3f) < 0.1f, "Bring all: in front again");

    // Many: none over another.
    TestWindow more[9];
    for (int i = 0; i < 9; ++i) {
        more[i].Open(L"FragmentsVR window test", 100, 100, 900, 500 + 40 * i, false, false);
        desk::Source q;
        q.hwnd = more[i].hwnd;
        q.title = q.app = "test";
        d.Toggle(q, true);
    }
    d.BringAll();
    run(45);
    int over = 0;
    for (const auto& i : d.Windows())
        for (const auto& j : d.Windows()) {
            if (i->id >= j->id || std::fabs(i->rel.m[1][3] - j->rel.m[1][3]) > 0.5f)
                continue;
            const float turn = std::fabs(std::atan2(i->rel.m[0][3], -i->rel.m[2][3]) - std::atan2(j->rel.m[0][3], -j->rel.m[2][3]));
            over += turn < std::atan(i->width / 2.6f) + std::atan(j->width / 2.6f);
        }
    check(d.Windows().size() == 10 && !over, std::to_string(d.Windows().size()) + " windows, " + std::to_string(over) + " over another");
    for (const auto& i : d.Windows())
        log << "        " << i->rel.m[0][3] << " " << i->rel.m[1][3] << " " << i->rel.m[2][3] << "  " << i->width << " m\n";
    for (TestWindow& m : more)
        m.Close();
    run(60);
    check(d.Windows().size() == 1, "closed on the PC: gone from VR");

    // Minimized, and brought back by pressing it.
    ShowWindow(a.hwnd, SW_SHOWMINNOACTIVE);
    run(60);
    const bool note = w.source.minimized;
    d.Draws();
    d.Submit();
    f.hand[1] = true;
    f.head = Turned(0.0f, 1.6f, 0, 0);
    d.BringAll();
    run(45);
    aim(w, 0.5f, 0.6f);
    run(3);
    f.trigger[1] = 1;
    run(5);
    f.trigger[1] = 0;
    run(60);
    check(note && (!real || !w.source.minimized), "minimized: its card shows, pressing it brings it back");

    d.HideAll();
    run(3);
    const bool fading = d.Busy(); // (it fades out over kFadeOut, 0.22 s)
    run(30);
    check(d.Shown() == 0 && fading && !d.Busy() && w.Picture(), "Hide all: hidden after fading out, its last picture kept");
    d.PutAllAway();
    check(d.Windows().empty() && IsWindow(a.hwnd), "Put all away: gone from VR, still open on the PC");
    d.Stop();
    a.Close();
    if (real) {
        SetCursorPos(mouse.x, mouse.y);
        SetForegroundWindow(front);
    }
    log << (bad ? std::to_string(bad) + " WRONG\n" : std::string("all ok\n"));
}

} // namespace panel
