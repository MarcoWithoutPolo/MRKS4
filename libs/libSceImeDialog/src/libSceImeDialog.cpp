// libSceImeDialog: hand-written functions. Generated stubs live in libSceImeDialog_stubs.gen.cpp.

#include "ps4/libSceImeDialog.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace ps4::libSceImeDialog {

namespace {

std::mutex g_lock;
int32_t g_status = kStatusNone;
int32_t g_end = kEndOk;
char16_t* g_buffer = nullptr;   // the title's text buffer
uint32_t g_max = 0;
std::thread g_window_thread;
#if defined(_WIN32)
HWND g_window = nullptr;
#endif

// The dialog ends: `text` (when OK) into the title's buffer, cut to its length.
void finish(int32_t end, const std::u16string* text) {
    const std::lock_guard<std::mutex> g(g_lock);
    if (g_status != kStatusRunning) return;
    if (end == kEndOk && text != nullptr && g_buffer != nullptr) {
        const std::size_t n = std::min<std::size_t>(text->size(), g_max);
        std::memcpy(g_buffer, text->data(), n * sizeof(char16_t));
        g_buffer[n] = 0;
    }
    g_end = end;
    g_status = kStatusFinished;
}

std::u16string from_utf8(const char* s) {
    std::u16string out;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(s); *p != 0;) {
        uint32_t c = *p++;
        int more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
        c &= more == 3 ? 0x07u : more == 2 ? 0x0Fu : more == 1 ? 0x1Fu : 0x7Fu;
        for (; more > 0 && (*p & 0xC0u) == 0x80u; --more) c = (c << 6) | (*p++ & 0x3Fu);
        if (c >= 0x10000) {
            c -= 0x10000;
            out.push_back(static_cast<char16_t>(0xD800 + (c >> 10)));
            out.push_back(static_cast<char16_t>(0xDC00 + (c & 0x3FF)));
        } else {
            out.push_back(static_cast<char16_t>(c));
        }
    }
    return out;
}

#if defined(_WIN32)
struct WindowState {
    HWND edit = nullptr;
    std::u16string text;
    bool ok = false;
};

LRESULT CALLBACK window_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    auto* s = reinterpret_cast<WindowState*>(GetWindowLongPtrW(h, GWLP_USERDATA));
    switch (m) {
        case WM_COMMAND:
            if (LOWORD(w) == IDOK || LOWORD(w) == IDCANCEL) {
                if (LOWORD(w) == IDOK && s != nullptr) {
                    const int n = GetWindowTextLengthW(s->edit);
                    std::wstring t(static_cast<std::size_t>(n) + 1, L'\0');
                    GetWindowTextW(s->edit, t.data(), n + 1);
                    t.resize(static_cast<std::size_t>(n));
                    s->text.assign(t.begin(), t.end());
                    s->ok = true;
                }
                DestroyWindow(h);
                return 0;
            }
            break;
        case WM_CLOSE: DestroyWindow(h); return 0;
        case WM_DESTROY: PostQuitMessage(0); return 0;
        default: break;
    }
    return DefWindowProcW(h, m, w, l);
}

// The PC's keyboard: a small window with the title's text, OK and Cancel.
void run_window(std::u16string initial, std::u16string title, uint32_t max) {
    static const wchar_t* const kClass = L"ps4rl_ime_dialog";
    static const bool registered = [] {
        WNDCLASSW wc{};
        wc.lpfnWndProc = window_proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
        wc.lpszClassName = kClass;
        return RegisterClassW(&wc) != 0;
    }();
    WindowState state;
    const std::wstring caption = title.empty() ? std::wstring(L"Enter text") : std::wstring(title.begin(), title.end());
    HWND h = registered ? CreateWindowExW(WS_EX_TOPMOST | WS_EX_CONTROLPARENT, kClass, caption.c_str(), WS_CAPTION | WS_SYSMENU,
                                          CW_USEDEFAULT, CW_USEDEFAULT, 440, 140, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr)
                        : nullptr;
    if (h == nullptr) {
        std::fprintf(stderr, "[ps4] ImeDialog: no window (error %lu); the dialog is cancelled\n", GetLastError());
        finish(kEndCancel, nullptr);
        return;
    }
    SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&state));
    const std::wstring text(initial.begin(), initial.end());
    state.edit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", text.c_str(), WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL, 12, 14, 400,
                                 26, h, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.edit, EM_SETLIMITTEXT, max, 0);
    CreateWindowExW(0, L"BUTTON", L"OK", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, 232, 56, 86, 28, h,
                    reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDOK)), GetModuleHandleW(nullptr), nullptr);
    CreateWindowExW(0, L"BUTTON", L"Cancel", WS_CHILD | WS_VISIBLE | WS_TABSTOP, 326, 56, 86, 28, h,
                    reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDCANCEL)), GetModuleHandleW(nullptr), nullptr);
    {
        const std::lock_guard<std::mutex> g(g_lock);
        g_window = h;
    }
    ShowWindow(h, SW_SHOW);
    SetForegroundWindow(h);
    SetFocus(state.edit);
    SendMessageW(state.edit, EM_SETSEL, 0, -1);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(h, &msg)) {  // (Enter: OK, Escape: Cancel, Tab between fields)
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    {
        const std::lock_guard<std::mutex> g(g_lock);
        g_window = nullptr;
    }
    finish(state.ok ? kEndOk : kEndCancel, &state.text);
}
#endif

std::u16string text_of(const char16_t* s, uint32_t max) {
    std::u16string out;
    for (uint32_t i = 0; s != nullptr && s[i] != 0 && i < max; ++i) out.push_back(s[i]);
    return out;
}

}  // namespace

int32_t sceImeDialogInit(const Setting* setting, const void* /*extended*/) {
    if (setting == nullptr || setting->input_text == nullptr) throw std::invalid_argument("sceImeDialogInit: null setting or text buffer");
    if (setting->max_text_length == 0) throw std::invalid_argument("sceImeDialogInit: maximum text length 0");
    {
        const std::lock_guard<std::mutex> g(g_lock);
        if (g_status != kStatusNone) throw std::runtime_error("sceImeDialogInit: a dialog is already open (busy error not modelled)");
        g_status = kStatusRunning;
        g_end = kEndOk;
        g_buffer = setting->input_text;
        g_max = setting->max_text_length;
    }
    if (g_window_thread.joinable()) g_window_thread.join();
    if (const char* answer = std::getenv("PS4RL_IME_TEXT"); answer != nullptr) {
        const std::u16string text = from_utf8(answer);
        finish(kEndOk, &text);
        return PS4_OK;
    }
#if defined(_WIN32)
    g_window_thread = std::thread(run_window, text_of(setting->input_text, setting->max_text_length), text_of(setting->title, 256),
                                  setting->max_text_length);
#else
    finish(kEndCancel, nullptr);  // (no keyboard window on this host yet: the dialog is cancelled)
#endif
    return PS4_OK;
}

int32_t sceImeDialogGetStatus() {
    const std::lock_guard<std::mutex> g(g_lock);
    return g_status;
}

int32_t sceImeDialogGetResult(Result* result) {
    if (result == nullptr) throw std::invalid_argument("sceImeDialogGetResult: null result");
    const std::lock_guard<std::mutex> g(g_lock);
    if (g_status != kStatusFinished) throw std::runtime_error("sceImeDialogGetResult: the dialog has not finished (error not modelled)");
    *result = Result{};
    result->end_status = g_end;
    return PS4_OK;
}

int32_t sceImeDialogAbort() {
    {
        const std::lock_guard<std::mutex> g(g_lock);
        if (g_status != kStatusRunning) return PS4_OK;
#if defined(_WIN32)
        if (g_window != nullptr) PostMessageW(g_window, WM_CLOSE, 0, 0);
#endif
    }
    finish(kEndAborted, nullptr);
    return PS4_OK;
}

int32_t sceImeDialogTerm() {
    sceImeDialogAbort();
    if (g_window_thread.joinable()) g_window_thread.join();
    const std::lock_guard<std::mutex> g(g_lock);
    g_status = kStatusNone;
    g_buffer = nullptr;
    return PS4_OK;
}

}  // namespace ps4::libSceImeDialog

// ---- Guest entry points -------------------------------------------------------
namespace ime = ps4::libSceImeDialog;

extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceImeDialogInit(const ime::Setting* setting, const void* extended) {
    return ps4::guest_call<&ime::sceImeDialogInit>("sceImeDialogInit", setting, extended);
}
PS4_API int32_t PS4_SYSV_ABI sceImeDialogGetStatus(void) {
    return ps4::guest_call<&ime::sceImeDialogGetStatus>("sceImeDialogGetStatus");
}
PS4_API int32_t PS4_SYSV_ABI sceImeDialogGetResult(ime::Result* result) {
    return ps4::guest_call<&ime::sceImeDialogGetResult>("sceImeDialogGetResult", result);
}
PS4_API int32_t PS4_SYSV_ABI sceImeDialogAbort(void) {
    return ps4::guest_call<&ime::sceImeDialogAbort>("sceImeDialogAbort");
}
PS4_API int32_t PS4_SYSV_ABI sceImeDialogTerm(void) {
    return ps4::guest_call<&ime::sceImeDialogTerm>("sceImeDialogTerm");
}

PS4_REGISTER_NID("NUeBrN7hzf0", "sceImeDialogInit", sceImeDialogInit);
PS4_REGISTER_NID("IADmD4tScBY", "sceImeDialogGetStatus", sceImeDialogGetStatus);
PS4_REGISTER_NID("x01jxu+vxlc", "sceImeDialogGetResult", sceImeDialogGetResult);
PS4_REGISTER_NID("oBmw4xrmfKs", "sceImeDialogAbort", sceImeDialogAbort);
PS4_REGISTER_NID("gyTyVn+bXMw", "sceImeDialogTerm", sceImeDialogTerm);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceImeDialog)
