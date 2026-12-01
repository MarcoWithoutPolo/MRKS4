// Host input (see host_input.hpp).

#include "host_input.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <sstream>
#include <stdexcept>

#include "dualsense.hpp"
#include "ps4/libScePad.h"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace ps4::padinput {
namespace pad = ps4::libScePad;

namespace {

bool headless() {
    const char* v = std::getenv("PS4RL_HEADLESS");
    return v != nullptr && *v != '\0' && std::strcmp(v, "0") != 0;
}

// XInput wButtons bits (Windows SDK XINPUT_GAMEPAD_* values).
constexpr uint16_t kXDpadUp = 0x0001, kXDpadDown = 0x0002, kXDpadLeft = 0x0004, kXDpadRight = 0x0008;
constexpr uint16_t kXStart = 0x0010, kXBack = 0x0020, kXLeftThumb = 0x0040, kXRightThumb = 0x0080;
constexpr uint16_t kXLeftShoulder = 0x0100, kXRightShoulder = 0x0200;
constexpr uint16_t kXA = 0x1000, kXB = 0x2000, kXX = 0x4000, kXY = 0x8000;
constexpr uint8_t kTriggerButton = 32;  // 1/8 of the travel

uint8_t axis(int16_t v, bool invert) {
    int u = (static_cast<int>(v) + 32768) >> 8;  // 0..255
    return static_cast<uint8_t>(invert ? 255 - u : u);
}

#if defined(_WIN32)
struct XState {
    DWORD packet;
    WORD buttons;
    BYTE left_trigger, right_trigger;
    SHORT lx, ly, rx, ry;
};
struct XVibration {
    WORD left_motor, right_motor;
};
using XInputGetStateFn = DWORD(WINAPI*)(DWORD, XState*);
using XInputSetStateFn = DWORD(WINAPI*)(DWORD, XVibration*);

HMODULE xinput_dll() {
    static HMODULE m = [] {
        for (const wchar_t* dll : {L"xinput1_4.dll", L"xinput9_1_0.dll"}) {
            if (HMODULE h = LoadLibraryW(dll)) return h;
        }
        return static_cast<HMODULE>(nullptr);
    }();
    return m;
}

XInputGetStateFn xinput() {
    static XInputGetStateFn fn = xinput_dll() == nullptr ? nullptr
        : reinterpret_cast<XInputGetStateFn>(reinterpret_cast<void*>(GetProcAddress(xinput_dll(), "XInputGetState")));
    return fn;
}

XInputSetStateFn xinput_set() {
    static XInputSetStateFn fn = xinput_dll() == nullptr ? nullptr
        : reinterpret_cast<XInputSetStateFn>(reinterpret_cast<void*>(GetProcAddress(xinput_dll(), "XInputSetState")));
    return fn;
}

bool our_window_has_focus() {
    HWND w = GetForegroundWindow();
    if (w == nullptr) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    return pid == GetCurrentProcessId();
}

bool down(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }

HostPad from_keyboard() {
    HostPad p;
    if (!our_window_has_focus()) return p;
    struct Key {
        int vk;
        uint32_t button;
    };
    static const Key keys[] = {
        {VK_UP, pad::kButtonUp},          {VK_DOWN, pad::kButtonDown},       {VK_LEFT, pad::kButtonLeft},
        {VK_RIGHT, pad::kButtonRight},    {VK_RETURN, pad::kButtonCross},    {VK_SPACE, pad::kButtonCross},
        {VK_ESCAPE, pad::kButtonCircle},  {VK_BACK, pad::kButtonCircle},     {'F', pad::kButtonSquare},
        {'R', pad::kButtonTriangle},      {'Q', pad::kButtonL1},             {'E', pad::kButtonR1},
        {'1', pad::kButtonL2},            {'3', pad::kButtonR2},             {'Z', pad::kButtonL3},
        {'C', pad::kButtonR3},            {VK_TAB, pad::kButtonOptions},     {'T', pad::kButtonTouchPad},
    };
    for (const Key& k : keys) {
        if (down(k.vk)) p.buttons |= k.button;
    }
    if ((p.buttons & pad::kButtonL2) != 0) p.l2 = 255;
    if ((p.buttons & pad::kButtonR2) != 0) p.r2 = 255;
    auto stick = [](int neg, int pos) { return static_cast<uint8_t>(down(neg) ? 0 : down(pos) ? 255 : 128); };
    p.lx = stick('A', 'D');
    p.ly = stick('W', 'S');
    p.rx = stick('J', 'L');
    p.ry = stick('I', 'K');
    return p;
}
#endif

}  // namespace

HostPad from_xinput(uint16_t b, uint8_t lt, uint8_t rt, int16_t lx, int16_t ly, int16_t rx, int16_t ry) {
    HostPad p;
    struct Map {
        uint16_t x;
        uint32_t button;
    };
    static const Map map[] = {
        {kXA, pad::kButtonCross},         {kXB, pad::kButtonCircle},      {kXX, pad::kButtonSquare},
        {kXY, pad::kButtonTriangle},      {kXLeftShoulder, pad::kButtonL1}, {kXRightShoulder, pad::kButtonR1},
        {kXLeftThumb, pad::kButtonL3},    {kXRightThumb, pad::kButtonR3}, {kXStart, pad::kButtonOptions},
        {kXBack, pad::kButtonTouchPad},   {kXDpadUp, pad::kButtonUp},     {kXDpadDown, pad::kButtonDown},
        {kXDpadLeft, pad::kButtonLeft},   {kXDpadRight, pad::kButtonRight},
    };
    for (const Map& m : map) {
        if ((b & m.x) != 0) p.buttons |= m.button;
    }
    p.l2 = lt;
    p.r2 = rt;
    if (lt >= kTriggerButton) p.buttons |= pad::kButtonL2;
    if (rt >= kTriggerButton) p.buttons |= pad::kButtonR2;
    p.lx = axis(lx, false);
    p.ly = axis(ly, true);
    p.rx = axis(rx, false);
    p.ry = axis(ry, true);
    return p;
}

void set_host_vibration(uint8_t large, uint8_t small) {
    if (headless()) return;
#if defined(_WIN32)
    if (XInputSetStateFn set = xinput_set()) {
        XVibration v{static_cast<WORD>(large * 257), static_cast<WORD>(small * 257)};
        set(0, &v);  // fails harmlessly when no controller is connected
    }
#else
    (void)large;
    (void)small;
#endif
}

namespace {

HostPad read_device() {
    if (headless()) return HostPad{};
    HostPad ds;
    if (read_dualsense(&ds)) return ds;  // a DualSense first: it has motion and touch
#if defined(_WIN32)
    if (XInputGetStateFn get = xinput()) {
        XState s{};
        if (get(0, &s) == 0) {  // ERROR_SUCCESS: a controller is connected
            return from_xinput(s.buttons, s.left_trigger, s.right_trigger, s.lx, s.ly, s.rx, s.ry);
        }
    }
    return from_keyboard();
#else
    return HostPad{};
#endif
}

}  // namespace

HostPad read_host_pad() {
    HostPad s = read_device();
    // PS4RL_PAD_SCRIPT=<file>: timed input on top (libScePad.h), from the first read on.
    static const pad::PadScript* script = []() -> const pad::PadScript* {
        const char* path = std::getenv("PS4RL_PAD_SCRIPT");
        if (path == nullptr || *path == '\0') return nullptr;
        std::ifstream in(path);
        if (!in) throw std::runtime_error(std::string("PS4RL_PAD_SCRIPT: cannot read ") + path);
        std::stringstream text;
        text << in.rdbuf();
        auto* s = new pad::PadScript(pad::parse_pad_script(text.str()));
        std::fprintf(stderr, "[ps4] pad script: %zu events from %s\n", s->events.size(), path);
        return s;
    }();
    static const auto start = std::chrono::steady_clock::now();
    const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    // PS4RL_PAD_LIVE=<file>: lines appended while the title runs, applied from when they are
    // read (append_pad_script); the file is looked at every 0.1 s, complete lines only.
    static const char* live_path = [] {
        const char* p = std::getenv("PS4RL_PAD_LIVE");
        return p != nullptr && *p != '\0' ? p : nullptr;
    }();
    if (live_path != nullptr) {
        static std::mutex live_lock;
        static pad::PadScript live;
        static std::streamoff read_to = 0;
        static double checked = -1.0;
        static std::size_t live_logged = 0;
        const std::lock_guard<std::mutex> guard(live_lock);
        if (t - checked >= 0.1) {
            checked = t;
            std::ifstream in(live_path, std::ios::binary);
            if (in) {
                in.seekg(0, std::ios::end);
                const std::streamoff size = in.tellg();
                if (size < read_to) read_to = 0;  // (the file was started over)
                if (size > read_to) {
                    in.seekg(read_to);
                    std::string more(static_cast<std::size_t>(size - read_to), '\0');
                    in.read(more.data(), static_cast<std::streamsize>(more.size()));
                    const std::size_t end = more.rfind('\n');
                    if (end != std::string::npos) {
                        more.resize(end + 1);
                        read_to += static_cast<std::streamoff>(more.size());
                        try {
                            pad::append_pad_script(live, more, t);
                        } catch (const std::exception& e) {
                            std::fprintf(stderr, "[ps4] pad live: %s (ignored)\n", e.what());
                        }
                    }
                }
            }
        }
        pad::apply_pad_script(live, t, s);
        while (live_logged < live.events.size() && live.events[live_logged].at <= t) {
            std::fprintf(stderr, "[ps4] pad live %.1f s: %s\n", t, live.events[live_logged].text.c_str());
            ++live_logged;
        }
    }
    if (script == nullptr) return s;
    pad::apply_pad_script(*script, t, s);
    static std::mutex log_lock;
    static std::size_t logged = 0;
    const std::lock_guard<std::mutex> guard(log_lock);
    while (logged < script->events.size() && script->events[logged].at <= t) {
        std::fprintf(stderr, "[ps4] pad script %.1f s: %s\n", t, script->events[logged].text.c_str());
        ++logged;
    }
    return s;
}

}  // namespace ps4::padinput
