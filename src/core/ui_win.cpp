// GENERIC (Windows). See ui_win.h.
#include "ui_win.h"

#include "engine/draw.h"
#include "log.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <mutex>
#include <unordered_map>

namespace shvi::uiwin {
namespace {

std::wstring Widen(std::string_view s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<std::size_t>(n > 0 ? n : 0), L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string Narrow(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<std::size_t>(n > 0 ? n : 0), '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

bool IsFile(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

std::mutex g_imgMu;
std::wstring g_root;
std::unordered_map<std::string, std::string> g_resolved;  // relative -> full UTF-8 path or ""
// When a missing picture was last looked for: looked for again after 3 s (the trainer's photo studio writes new ones).
std::unordered_map<std::string, unsigned long long> g_missedAt;

// ------------------------------------------------------------------ pointer
std::mutex g_mouseMu;
HWND g_hwnd = nullptr;
float g_viewW = 0, g_viewH = 0;
bool g_active = false;
ULONGLONG g_lastWant = 0;
RECT g_savedClip{};
bool g_savedPinned = false;  // the host had the cursor pinned (larp's 1x1 centre lock)
POINT g_prev{};              // client position last poll
bool g_prevLeft = false;
float g_nx = 0.5f, g_ny = 0.5f;
constexpr ULONGLONG kWantTimeoutMs = 1000;  // 250 let the camera go in a hitch; closing the menu ends it at once
int g_wheel = 0;  // WHEEL_DELTA units not yet handed out

// The pointer is the menu's until this tick (GetTickCount64; 0: not). Read lock-free by the raw-input guard,
// which runs on another component's thread up to thousands of times a second.
std::atomic<ULONGLONG> g_wantUntil{0};

// ------------------------------------------------------------------ raw mouse guard
// HookedWndProc (core_main.cpp) keeps WM_INPUT from the game window while a menu has the pointer. Some hosts
// read the raw mouse on a window of their own instead (VODKA 0.7: a message-only window on a thread of its
// own, RIDEV_INPUTSINK) and turn the camera from it, so the game window never sees that motion. A
// WH_GETMESSAGE hook on the thread owning the process's raw mouse target drops its mouse WM_INPUT while the
// menu has the pointer (DefWindowProc still frees the input), and lets everything else through untouched.
HHOOK g_rawHook = nullptr;  // under g_mouseMu
DWORD g_rawThread = 0;
DWORD g_rawFailed = 0;  // a thread that could not be hooked: not tried again
std::atomic<HWND> g_rawTarget{nullptr};

LRESULT CALLBACK RawMouseGuard(int code, WPARAM removed, LPARAM l) {
    if (code == HC_ACTION && removed == PM_REMOVE) {
        auto* m = reinterpret_cast<MSG*>(l);
        if (m->message == WM_INPUT && m->hwnd == g_rawTarget.load(std::memory_order_relaxed) &&
            GetTickCount64() <= g_wantUntil.load(std::memory_order_relaxed)) {
            RAWINPUTHEADER h{};
            UINT size = sizeof(h);
            if (GetRawInputData(reinterpret_cast<HRAWINPUT>(m->lParam), RID_HEADER, &h, &size, sizeof(h)) == sizeof(h) &&
                h.dwType == RIM_TYPEMOUSE) {
                DefWindowProcW(m->hwnd, WM_INPUT, m->wParam, m->lParam);
                m->message = WM_NULL;
            }
        }
    }
    return CallNextHookEx(nullptr, code, removed, l);
}

// Under g_mouseMu, while a menu has the pointer: hooks the thread of the raw mouse target when it is a window
// of this process other than the game window (that one HookedWndProc covers).
void GuardRawMouse(HWND game) {
    RAWINPUTDEVICE list[16];
    UINT count = 16;
    const UINT got = GetRegisteredRawInputDevices(list, &count, sizeof(RAWINPUTDEVICE));
    if (got == static_cast<UINT>(-1)) return;
    HWND target = nullptr;
    for (UINT i = 0; i < got; ++i)
        if (list[i].usUsagePage == 0x01 && list[i].usUsage == 0x02) target = list[i].hwndTarget;
    if (!target || target == game || GetAncestor(target, GA_ROOT) == game) {
        g_rawTarget = nullptr;
        return;
    }
    DWORD pid = 0;
    const DWORD tid = GetWindowThreadProcessId(target, &pid);
    if (!tid || pid != GetCurrentProcessId()) return;
    g_rawTarget = target;
    if ((g_rawHook && tid == g_rawThread) || tid == g_rawFailed) return;
    if (g_rawHook) UnhookWindowsHookEx(g_rawHook);
    // The hook procedure lives in this module: keep it loaded for the life of the process.
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                       reinterpret_cast<LPCWSTR>(&RawMouseGuard), &self);
    g_rawHook = SetWindowsHookExW(WH_GETMESSAGE, RawMouseGuard, self, tid);
    g_rawThread = g_rawHook ? tid : 0;
    if (!g_rawHook) g_rawFailed = tid;
    wchar_t cls[64] = {};
    GetClassNameW(target, cls, 64);
    SHVI_LOG("menu pointer: raw mouse goes to another window (%ls, thread %lu): %s", cls, tid,
             g_rawHook ? "its mouse motion is held back while a menu has the pointer" : "could not hook it");
}

bool OsCursorHidden() {
    CURSORINFO ci{sizeof(ci)};
    return GetCursorInfo(&ci) && !(ci.flags & CURSOR_SHOWING);
}
// Nothing of it on the screen: hidden, or shown without a picture (SetCursor(nullptr)).
bool OsCursorUnseen() {
    CURSORINFO ci{sizeof(ci)};
    return GetCursorInfo(&ci) && (!(ci.flags & CURSOR_SHOWING) || !ci.hCursor);
}
bool g_ownPointer = false;  // the menu draws its own pointer

bool Foreground(HWND hwnd) {
    HWND fg = GetForegroundWindow();
    return fg && (fg == hwnd || fg == GetAncestor(hwnd, GA_ROOT));
}

void FreeClip() {
    RECT cur{};
    if (!GetClipCursor(&cur)) return;
    const int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN), vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (cur.right - cur.left < vw || cur.bottom - cur.top < vh) ClipCursor(nullptr);
}

// The menu stopped asking: give the host its pin back, if it still wants it (it hides the cursor while it
// does; a host that let go, e.g. larp after F10 or focus loss, shows it again and gets nothing back).
void Release() {
    if (!g_active) return;
    g_active = false;
    g_ownPointer = false;
    g_wantUntil = 0;
    if (g_savedPinned && g_hwnd && Foreground(g_hwnd) && OsCursorHidden()) {
        SetCursorPos((g_savedClip.left + g_savedClip.right) / 2, (g_savedClip.top + g_savedClip.bottom) / 2);
        ClipCursor(&g_savedClip);
    }
    g_savedPinned = false;
}

}  // namespace

void SetImageRoot(const std::wstring& dir) {
    std::lock_guard<std::mutex> lock(g_imgMu);
    g_root = dir;
    if (!g_root.empty() && g_root.back() != L'\\' && g_root.back() != L'/') g_root += L'\\';
    g_resolved.clear();
}

std::string ResolveImage(std::string_view relative) {
    if (relative.empty() || relative.size() > 200) return {};
    if (relative.find("..") != std::string_view::npos || relative.find(':') != std::string_view::npos ||
        relative.front() == '/' || relative.front() == '\\')
        return {};
    std::lock_guard<std::mutex> lock(g_imgMu);
    if (g_root.empty()) return {};
    std::string key(relative);
    if (auto it = g_resolved.find(key); it != g_resolved.end()) {
        if (!it->second.empty()) return it->second;
        auto m = g_missedAt.find(key);
        if (m != g_missedAt.end() && GetTickCount64() - m->second < 3000) return it->second;
        g_resolved.erase(it);
    }
    std::wstring rel = Widen(relative);
    std::replace(rel.begin(), rel.end(), L'/', L'\\');
    std::string out;
    // game\<path>: renders from the player's own game files (chiev-game-pictures), before any other picture
    for (const std::wstring& base : {g_root + L"game\\" + rel, g_root + rel}) {
        const std::size_t slash = rel.find_last_of(L'\\');
        const bool hasExt = rel.find(L'.', slash == std::wstring::npos ? 0 : slash) != std::wstring::npos;
        if (hasExt) {
            if (IsFile(base)) out = Narrow(base);
        } else {
            for (const wchar_t* ext : {L".png", L".jpg", L".jpeg", L".webp", L".svg"}) {
                if (IsFile(base + ext)) {
                    out = Narrow(base + ext);
                    break;
                }
            }
        }
        if (!out.empty()) break;
    }
    if (g_resolved.size() > 4096) g_resolved.clear(), g_missedAt.clear();
    if (out.empty()) g_missedAt[key] = GetTickCount64();
    g_resolved.emplace(std::move(key), out);
    return out;
}

void SetView(HWND__* hwnd, float clientW, float clientH) {
    std::lock_guard<std::mutex> lock(g_mouseMu);
    g_hwnd = hwnd;
    g_viewW = clientW;
    g_viewH = clientH;
}

std::uint64_t PollMouse(bool want) {
    std::lock_guard<std::mutex> lock(g_mouseMu);
    if (!want) {
        Release();
        return 0;
    }
    HWND hwnd = g_hwnd;
    if (!hwnd || !IsWindow(hwnd) || g_viewW < 1 || g_viewH < 1) return 0;
    g_lastWant = GetTickCount64();
    g_wantUntil = g_lastWant + kWantTimeoutMs;
    GuardRawMouse(hwnd);
    const bool fg = Foreground(hwnd);
    if (!g_active) {
        g_active = true;
        g_savedPinned = false;
        if (GetClipCursor(&g_savedClip)) g_savedPinned = g_savedClip.right - g_savedClip.left <= 4 && g_savedClip.bottom - g_savedClip.top <= 4;
        g_prevLeft = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;  // a held button is not a click
        POINT p{};
        if (GetCursorPos(&p) && ScreenToClient(hwnd, &p)) g_prev = p;
    }
    if (fg) FreeClip();

    POINT p{};
    if (!GetCursorPos(&p) || !ScreenToClient(hwnd, &p)) return 0;
    const bool left = fg && (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
    const bool right = fg && (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0;
    if (left && !g_prevLeft) {
        // A click into a window the host has not captured makes it capture: the cursor jumps to the centre.
        // The click was meant where the pointer was; put it back there.
        RECT rc{};
        GetClientRect(hwnd, &rc);
        const LONG cx = (rc.left + rc.right) / 2, cy = (rc.top + rc.bottom) / 2;
        const bool jumped = std::abs(p.x - cx) <= 1 && std::abs(p.y - cy) <= 1 &&
                            (std::abs(g_prev.x - cx) > 4 || std::abs(g_prev.y - cy) > 4);
        if (jumped) {
            p = g_prev;
            POINT s = p;
            ClientToScreen(hwnd, &s);
            FreeClip();
            SetCursorPos(s.x, s.y);
        }
    }
    g_prev = p;
    g_prevLeft = left;
    g_nx = std::clamp(static_cast<float>(p.x) / g_viewW, 0.0f, 1.0f);
    g_ny = std::clamp(static_cast<float>(p.y) / g_viewH, 0.0f, 1.0f);
    const auto qx = static_cast<std::uint64_t>(g_nx * 65535.0f + 0.5f), qy = static_cast<std::uint64_t>(g_ny * 65535.0f + 0.5f);
    const int notches = std::clamp(g_wheel / WHEEL_DELTA, -127, 127);
    g_wheel -= notches * WHEEL_DELTA;
    return qx | (qy << 16) | (left ? draw::kMouseLeft : 0) | (right ? draw::kMouseRight : 0) | draw::kMouseValid |
           (static_cast<std::uint64_t>(static_cast<std::uint8_t>(static_cast<std::int8_t>(notches))) << 48);
}

bool AddWheel(int delta) {
    std::lock_guard<std::mutex> lock(g_mouseMu);
    if (!g_active || GetTickCount64() - g_lastWant > kWantTimeoutMs) return false;
    g_wheel = std::clamp(g_wheel + delta, -127 * WHEEL_DELTA, 127 * WHEEL_DELTA);
    return true;
}

bool WantsPointer() {
    std::lock_guard<std::mutex> lock(g_mouseMu);
    return g_active && GetTickCount64() - g_lastWant <= kWantTimeoutMs;
}

bool HideOsCursor() {
    std::lock_guard<std::mutex> lock(g_mouseMu);
    if (!g_active || !g_ownPointer || GetTickCount64() - g_lastWant > kWantTimeoutMs) return false;
    SetCursor(nullptr);
    return true;
}

bool CursorForPresent(float* nx, float* ny, bool own) {
    std::lock_guard<std::mutex> lock(g_mouseMu);
    if (!g_active) return false;
    if (GetTickCount64() - g_lastWant > kWantTimeoutMs) {
        Release();
        return false;
    }
    g_ownPointer = own;
    // where the mouse is now, not at the last script tick: the arrow does not trail at a low frame rate
    if (POINT p{}; g_hwnd && Foreground(g_hwnd) && GetCursorPos(&p) && ScreenToClient(g_hwnd, &p)) {
        *nx = std::clamp(static_cast<float>(p.x) / g_viewW, 0.0f, 1.0f);
        *ny = std::clamp(static_cast<float>(p.y) / g_viewH, 0.0f, 1.0f);
    } else {
        *nx = g_nx;
        *ny = g_ny;
    }
    return OsCursorUnseen();  // a visible OS cursor needs no second arrow
}

}  // namespace shvi::uiwin
