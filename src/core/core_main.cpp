// shvi_core.dll: wires the generic core to a game profile and exposes the
// C ABI to plugins. Started by the proxy loader on its own thread (never
// under the loader lock).
//
// Game folder layout:
//   <game>\dinput8.dll                 proxy loader (or another proxy, see pick_proxy)
//   <game>\shvi\shvi_core.dll          this
//   <game>\shvi\shvi.log
//   <game>\shvi\crossmap\<build>.txt   optional hash crossmap
//   <game>\shvi\denylist.txt          optional natives plugins may never call
//   <game>\shvi\plugins\*.asi          plugins (C ABI, shvi.h)
//   <game>\shvi\shvi_crash.exe         crash report helper; reports go to shvi\crashes\
//
// Runner layout (a runner such as larp maps the game itself): the same files sit next to the
// runner exe, with a proxy it imports (xinput1_4.dll for larp) in place of dinput8.dll.
#include "callbacks.h"
#include "crash/crash_guard.h"
#include "crossmap.h"
#include "denylist.h"
#include "fiber_scheduler.h"
#include "game_profile.h"
#include "host_info.h"
#include "invoker.h"
#include "log.h"
#include "online_guard.h"
#include "title_finder.h"
#include "overlay_d3d12.h"
#include "ui_win.h"
#include "host_menu_share.h"
#include "engine/draw.h"
#include "shvi/shvi.h"

#include <windows.h>
#include <psapi.h>

#include <shellapi.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace shvi {
void RunBenchmarkPostPhysicsCallback();
namespace {

struct Core {
    HostInfo host;
    std::unique_ptr<GameProfile> profile;
    std::unique_ptr<Invoker> invoker;
    FiberScheduler scheduler;
    OnlineGuard guard;
    Crossmap crossmap;
    Denylist denylist;
    CallbackList<> tickCallbacks;              // ABI 1.1 tick_register
    ReadyGate ready;                           // T2.6: game in play + guard
    CallbackList<std::uint32_t, int> keys;     // keyboard_register
    std::atomic<HWND> window{nullptr};
    std::atomic<LONG_PTR> origWndProc{0};
    bool windowAnsi = false;
    std::vector<std::wstring_view> antiCheat;
    std::vector<HMODULE> plugins;
    std::uint64_t waitHash = 0;
    std::string gameName;
    // native_init/push/call state for the WAIT interception
    bool pendingWait = false;
    std::uint32_t pendingWaitMs = 0;
    int pushes = 0;
    std::uint32_t ticks = 0;
    std::atomic<bool> warnedOffThread{false};
};
Core* g = nullptr;
alignas(16) std::uint64_t g_zero[4] = {};
thread_local bool t_inTickCallback = false;  // natives allowed, WAIT not
using BenchmarkPostPhysicsCallback = void (*)();
std::atomic<BenchmarkPostPhysicsCallback> benchmarkPostPhysics{};
std::atomic<void*> benchmarkPostPhysicsOwner{};  // module that holds the callback, cleared when it unregisters

// ------------------------------------------------------------------ keyboard
LRESULT CALLBACK HookedWndProc(HWND hwnd, UINT msg, WPARAM w, LPARAM l) {
    auto orig = reinterpret_cast<WNDPROC>(g->origWndProc.load());
    if (msg == WM_MOUSEWHEEL && uiwin::AddWheel(GET_WHEEL_DELTA_WPARAM(w))) return 0;  // a menu's pointer has it
    // While a menu has the pointer, raw mouse motion and buttons do not reach the host: larp, vodka and Neo turn
    // the camera (and shoot) from WM_INPUT, so moving or clicking in the menu would move the game. DefWindowProc
    // still frees the input buffer.
    if (msg == WM_INPUT && uiwin::WantsPointer()) return DefWindowProcW(hwnd, msg, w, l);
    // Presses too: VODKA and RecodeX also latch the buttons from these. Releases go through, so none stays held.
    if ((msg == WM_LBUTTONDOWN || msg == WM_LBUTTONDBLCLK || msg == WM_RBUTTONDOWN || msg == WM_RBUTTONDBLCLK || msg == WM_MBUTTONDOWN ||
         msg == WM_MBUTTONDBLCLK || msg == WM_XBUTTONDOWN || msg == WM_XBUTTONDBLCLK) &&
        uiwin::WantsPointer())
        return 0;
    if (msg == WM_SETCURSOR && LOWORD(l) == HTCLIENT && uiwin::HideOsCursor()) return TRUE;  // the menu draws its own
    if (auto ev = TranslateKeyMessage(msg, w, l); ev && !g->guard.Latched()) {
        static std::atomic<int> logged{0};
        if (ev->down && logged.fetch_add(1) < 20) SHVI_LOG("keyboard: key 0x%02X down", ev->vk);
        g->keys.Run(ev->vk, ev->down ? 1 : 0);
    }
    return g->windowAnsi ? CallWindowProcA(orig, hwnd, msg, w, l) : CallWindowProcW(orig, hwnd, msg, w, l);
}

BOOL CALLBACK FindMainWindow(HWND hwnd, LPARAM out) {
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != GetCurrentProcessId() || !IsWindowVisible(hwnd) || GetWindow(hwnd, GW_OWNER)) return TRUE;
    *reinterpret_cast<HWND*>(out) = hwnd;
    return FALSE;
}

// Subclass the game window once it exists (it may appear after we start).
void TryInstallKeyboardHook() {
    if (g->window.load() || g->keys.Size() == 0) return;
    HWND hwnd = nullptr;
    EnumWindows(FindMainWindow, reinterpret_cast<LPARAM>(&hwnd));
    if (!hwnd) return;
    g->windowAnsi = !IsWindowUnicode(hwnd);  // keep an ANSI window ANSI
    // Publish the original proc BEFORE swapping it in: the window thread may
    // deliver a message to HookedWndProc as soon as the swap happens.
    LONG_PTR orig = g->windowAnsi ? GetWindowLongPtrA(hwnd, GWLP_WNDPROC) : GetWindowLongPtrW(hwnd, GWLP_WNDPROC);
    if (!orig) return;
    g->origWndProc = orig;
    auto hook = reinterpret_cast<LONG_PTR>(&HookedWndProc);
    LONG_PTR prev = g->windowAnsi ? SetWindowLongPtrA(hwnd, GWLP_WNDPROC, hook)
                                  : SetWindowLongPtrW(hwnd, GWLP_WNDPROC, hook);
    if (prev != orig) {  // changed under us (or failed): put back what was there, try later
        if (prev) {
            if (g->windowAnsi) SetWindowLongPtrA(hwnd, GWLP_WNDPROC, prev);
            else SetWindowLongPtrW(hwnd, GWLP_WNDPROC, prev);
        }
        return;
    }
    g->window = hwnd;
    SHVI_LOG("keyboard: subclassed window %p (%s)", static_cast<void*>(hwnd), g->windowAnsi ? "ANSI" : "Unicode");
}

// ------------------------------------------------------------------ tick
// Logged from the tick (every 300 ticks) only when something but the frame count changed.
void LogOverlayStatusIfChanged() {
    static overlay::Status last{};
    static bool logged = false;
    overlay::Status s = overlay::GetStatus();
    if (logged && s.attached == last.attached && s.source == last.source && s.width == last.width &&
        s.height == last.height && s.format == last.format && s.disabled == last.disabled)
        return;
    logged = true;
    last = s;
    const char* src = s.source == overlay::QueueSource::Creation          ? "creation hook"
                      : s.source == overlay::QueueSource::ExecuteFallback ? "ExecuteCommandLists"
                                                                          : "none";
    SHVI_LOG("overlay status: %s, queue via %s, %ux%u format %u, %llu frames drawn%s",
             s.attached ? "attached" : "not attached", src, s.width, s.height, s.format,
             static_cast<unsigned long long>(s.frames), s.disabled ? ", DISABLED" : "");
}

// The guard latched: drop the menu and stop all overlay GPU work (the core is inert from here on).
void OverlayOffForLatch() {
    draw::FinishTick(false);
    overlay::SetEnabled(false);
}

void OnTick() {  // game script thread, once per frame
    if (!g || g->guard.Latched()) return;

    // Cheap periodic re-check: an anti-cheat client that shows up later latches us.
    if (g->ticks % 60 == 0) TryInstallKeyboardHook();
    if (++g->ticks % 300 == 0) {
        for (auto m : g->antiCheat)
            if (GetModuleHandleW(std::wstring(m).c_str()))
                g->guard.Latch("anti-cheat client module appeared at runtime");
        LogOverlayStatusIfChanged();
    }
    if (!g->guard.Latched()) g->guard.Report(g->profile->QueryMode(*g->invoker));
    if (g->guard.Latched()) {
        g->scheduler.KillAll();
        g->scheduler.Tick();  // reaps the fibers
        OverlayOffForLatch();  // the guard just latched: the menu vanishes, the overlay goes inert
        return;
    }
    bool open = g->ready.Update(g->profile->GameReady(), g->guard.Allowed());
    if (g->ready.Changed())
        SHVI_LOG("game-ready gate %s", open ? "open: plugins run" : "closed: plugins paused");
    if (!open) {
        if (g->ready.Changed()) draw::FinishTick(false);  // gate just closed: drop the last frame
        hostshare::Update(false);
        return;
    }
    t_inTickCallback = true;
    g->tickCallbacks.Run();
    t_inTickCallback = false;
    if (g->guard.Latched()) {
        OverlayOffForLatch();
        return;
    }
    g->scheduler.Tick();
    hostshare::Update(!g->guard.Latched() && draw::MenuHoldingControls());  // the host holds the pad's menu buttons
    if (g->guard.Latched()) OverlayOffForLatch();
    else draw::FinishTick(true);
}

// ------------------------------------------------------------------ C ABI
void RemovePresentOwner(HMODULE owner);  // ABI 1.4, below
HMODULE ModuleOf(const void* address);    // below
// Plugins pass SHVI_THIS_MODULE: &__ImageBase, or (SDK >= the multi-platform SDK) a per-module
// anchor inside the image. Both name the same owner once mapped to the containing module.
void* OwnerOf(void* module) {
    HMODULE m = module ? ModuleOf(module) : nullptr;
    return m ? static_cast<void*>(m) : module;
}
void ApiLog(const char* m) { SHVI_LOG("[plugin] %s", m ? m : "(null)"); }
const char* ApiGameName() { return g ? g->gameName.c_str() : ""; }
std::uint32_t ApiGameBuild() { return g && g->profile ? g->profile->Build() : 0; }
int ApiIsBlocked() { return g && g->guard.Latched() ? 1 : 0; }

int ApiScriptRegister(void* module, shvi_script_fn fn, void* user) {
    if (!g || !fn) return SHVI_E_INVALID_ARG;
    if (g->guard.Latched()) return SHVI_E_BLOCKED;
    g->scheduler.Add(OwnerOf(module), fn, user);
    return SHVI_OK;
}
void ApiModuleUnregister(void* module) {
    if (!g) return;
    module = OwnerOf(module);
    g->scheduler.RemoveOwner(module);
    g->tickCallbacks.RemoveOwner(module);
    g->keys.RemoveOwner(module);
    RemovePresentOwner(static_cast<HMODULE>(module));
    // The post-physics callback is a raw pointer into the plugin: drop it before the plugin goes away.
    if (module && benchmarkPostPhysicsOwner.load(std::memory_order_acquire) == module) {
        benchmarkPostPhysics.store(nullptr, std::memory_order_release);
        benchmarkPostPhysicsOwner.store(nullptr, std::memory_order_release);
    }
}
// A plugin script ends its open script contexts before it yields (shvi.h script_context_enter).
void WaitInScript(std::uint32_t ms) {
    if (!FiberScheduler::InScript()) return;
    if (g && g->profile) g->profile->EndScriptContexts();
    FiberScheduler::Wait(ms);
}
void ApiScriptWait(std::uint32_t ms) { WaitInScript(ms); }

void ApiNativeInit(std::uint64_t hash) {
    if (!g || !g->invoker) return;
    g->pendingWait = g->waitHash && hash == g->waitHash;
    g->pendingWaitMs = 0;
    g->pushes = 0;
    g->invoker->Begin(hash);
}
void ApiNativePush64(std::uint64_t v) {
    if (!g || !g->invoker) return;
    if (g->pendingWait && g->pushes == 0) g->pendingWaitMs = static_cast<std::uint32_t>(v);
    ++g->pushes;
    g->invoker->Push64(v);
}
std::uint64_t* ApiNativeCall() {
    std::memset(g_zero, 0, sizeof(g_zero));
    if (!g || !g->invoker) return g_zero;
    if (!FiberScheduler::InScript() && !t_inTickCallback) {  // not on the game thread in a callback: refuse
        if (!g->warnedOffThread.exchange(true))
            SHVI_LOG("native_call outside a script callback refused (natives need the game's script thread)");
        return g_zero;
    }
    if (g->pendingWait) {
        g->pendingWait = false;
        WaitInScript(g->pendingWaitMs);
        // in a tick callback WAIT would stall the game thread: ignored (return instead)
        return g_zero;
    }
    return g->invoker->Call();
}
int ApiNativeExists(std::uint64_t hash) {
    if (!g || !g->invoker) return 0;
    return g->invoker->HasMapped(hash) ? 1 : 0;
}
std::uint64_t* ApiGlobalPtr(std::int32_t index) {
    if (!g || !g->profile || g->guard.Latched()) return nullptr;
    return g->profile->GlobalPtr(index);
}
HMODULE ModuleOf(const void* address) {
    HMODULE m = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       static_cast<LPCWSTR>(address), &m);
    return m;
}
int ApiKeyboardRegister(shvi_keyboard_fn fn, void* user) {
    if (!g || !fn) return SHVI_E_INVALID_ARG;
    if (g->guard.Latched()) return SHVI_E_BLOCKED;
    // ABI 1.0 passes no module: the owner is the module that contains fn.
    g->keys.Add(ModuleOf(reinterpret_cast<const void*>(fn)), fn, user);
    return SHVI_OK;
}
int ApiTickRegister(void* module, shvi_tick_fn fn, void* user) {
    if (!g || !fn) return SHVI_E_INVALID_ARG;
    if (g->guard.Latched()) return SHVI_E_BLOCKED;
    g->tickCallbacks.Add(OwnerOf(module), fn, user);
    return SHVI_OK;
}

bool InGameCallback(const char* what) {
    if (FiberScheduler::InScript() || t_inTickCallback) return true;
    if (!g->warnedOffThread.exchange(true))
        SHVI_LOG("%s outside a script callback refused (it needs the game's script thread)", what);
    return false;
}
int ApiWorldGetAll(std::uint32_t kind, shvi_entity_ref* out, int max) {
    if (!g || !g->profile || max < 0 || (max > 0 && !out)) return SHVI_E_INVALID_ARG;
    if (g->guard.Latched()) return SHVI_E_BLOCKED;
    if (!InGameCallback("world_get_all")) return SHVI_E_NOT_READY;
    static_assert(sizeof(shvi_entity_ref) == 2 * sizeof(std::uint64_t));
    return g->profile->WorldGetAll(kind, reinterpret_cast<std::uint64_t*>(out), max);
}
void* ApiEntityPtr(const shvi_entity_ref* ref) {
    if (!g || !g->profile || !ref || g->guard.Latched()) return nullptr;
    if (!InGameCallback("entity_ptr")) return nullptr;
    return g->profile->EntityPtr(reinterpret_cast<const std::uint64_t*>(ref));
}

void* ApiStaticPtr(std::uint32_t program, std::uint32_t module, std::uint32_t field) {
    if (!g || !g->profile || g->guard.Latched()) return nullptr;
    if (!InGameCallback("static_ptr")) return nullptr;
    return g->profile->StaticPtr(program, module, field);
}

int ApiScriptFunctionCall(std::uint32_t program, std::uint32_t offset, const std::uint64_t* args, std::uint32_t argc,
                          std::uint64_t* ret, std::uint32_t retc) {
    if (!g || !g->profile) return SHVI_E_NOT_READY;
    if (g->guard.Latched()) return SHVI_E_BLOCKED;
    if ((argc && !args) || (retc && !ret) || argc > 64 || retc > 64) return SHVI_E_INVALID_ARG;
    if (!InGameCallback("script_function_call")) return SHVI_E_NOT_READY;
    return g->profile->CallScriptFunction(program, offset, args, argc, ret, retc);
}

int ApiScriptObjectPin(std::uint64_t object, std::uint64_t* pin) {
    if (!g || !g->profile) return SHVI_E_NOT_READY;
    if (g->guard.Latched()) return SHVI_E_BLOCKED;
    if (!object || !pin) return SHVI_E_INVALID_ARG;
    if (!InGameCallback("script_object_pin")) return SHVI_E_NOT_READY;
    return g->profile->PinScriptObject(object, pin);
}
int ApiScriptObjectUnpin(std::uint64_t pin) {
    if (!g || !g->profile) return SHVI_E_NOT_READY;
    if (!pin) return SHVI_E_INVALID_ARG;
    if (!InGameCallback("script_object_unpin")) return SHVI_E_NOT_READY;
    return g->profile->UnpinScriptObject(pin);
}

int ApiHudSubtitleShow(const char* text, std::int32_t durationMs) {
    if (!g || !g->profile) return SHVI_E_NOT_READY;
    if (g->guard.Latched()) return SHVI_E_BLOCKED;
    if (!text) return SHVI_E_INVALID_ARG;
    if (!InGameCallback("hud_subtitle_show")) return SHVI_E_NOT_READY;
    return g->profile->ShowSubtitle(text, durationMs);
}
int ApiHudSubtitleClear() {
    if (!g || !g->profile) return SHVI_E_NOT_READY;
    if (g->guard.Latched()) return SHVI_E_BLOCKED;
    if (!InGameCallback("hud_subtitle_clear")) return SHVI_E_NOT_READY;
    return g->profile->ClearSubtitle();
}
int ApiHudHelpShow(const char* text, std::int32_t durationMs, std::uint64_t* id) {
    if (!g || !g->profile) return SHVI_E_NOT_READY;
    if (g->guard.Latched()) return SHVI_E_BLOCKED;
    if (!text || !id) return SHVI_E_INVALID_ARG;
    if (!InGameCallback("hud_help_show")) return SHVI_E_NOT_READY;
    return g->profile->ShowHelp(text, durationMs, id);
}
int ApiHudHelpClear(std::uint64_t id) {
    if (!g || !g->profile) return SHVI_E_NOT_READY;
    if (g->guard.Latched()) return SHVI_E_BLOCKED;
    if (!InGameCallback("hud_help_clear")) return SHVI_E_NOT_READY;
    return g->profile->ClearHelp(id);
}
int ApiScriptOwnerTick() {
    if (!g || !g->profile) return SHVI_E_NOT_READY;
    if (g->guard.Latched()) return SHVI_E_BLOCKED;
    if (!InGameCallback("script_owner_tick")) return SHVI_E_NOT_READY;
    return g->profile->OwnerTick();
}

int ApiScriptContextEnter(std::uint32_t program) {
    if (!g || !g->profile) return SHVI_E_NOT_READY;
    if (g->guard.Latched()) return SHVI_E_BLOCKED;
    if (!program) return SHVI_E_INVALID_ARG;
    if (!InGameCallback("script_context_enter")) return SHVI_E_NOT_READY;
    return g->profile->EnterScriptContext(program);
}
int ApiScriptNativeTask(std::uint64_t native, std::uint64_t taskType, const std::uint64_t* args, std::uint32_t argc,
                        std::uint64_t* task) {
    if (!g || !g->profile) return SHVI_E_NOT_READY;
    if (g->guard.Latched()) return SHVI_E_BLOCKED;
    if (!args || !task || argc == 0 || argc > 15 || !taskType) return SHVI_E_INVALID_ARG;
    *task = 0;
    if (!InGameCallback("script_native_task")) return SHVI_E_NOT_READY;
    return g->profile->CallNativeTask(native, taskType, args, argc, task);
}
int ApiScriptTaskIsCompleted(std::uint64_t task, std::int32_t* done) {
    if (!g || !g->profile) return SHVI_E_NOT_READY;
    if (g->guard.Latched()) return SHVI_E_BLOCKED;
    if (!task || !done) return SHVI_E_INVALID_ARG;
    *done = 0;
    if (!InGameCallback("script_task_is_completed")) return SHVI_E_NOT_READY;
    return g->profile->TaskIsCompleted(task, done);
}
int ApiScriptContextLeave() {
    if (!g || !g->profile) return SHVI_E_NOT_READY;
    if (!InGameCallback("script_context_leave")) return SHVI_E_NOT_READY;
    return g->profile->LeaveScriptContext();
}

// ABI 1.4: each plugin registration is its own overlay callback (a trampoline with
// {fn, user} as its user pointer), so a faulting plugin is dropped alone. Entries
// are never freed: a present in flight on this thread may still hold one.
struct PresentEntry {
    shvi_present_fn fn;
    void* user;
    HMODULE owner;
    bool active;
};
std::mutex g_presentMu;
std::vector<PresentEntry*> g_presents;

void PresentTrampoline(const overlay::PresentContext& c, void* p) {
    auto* e = static_cast<PresentEntry*>(p);
    if (!g || g->guard.Latched()) return;
    shvi_present_info info{};
    info.struct_size = sizeof(info);
    info.width = c.width;
    info.height = c.height;
    info.format = c.format;
    info.swap_chain = c.swapChain;
    info.device = c.device;
    info.queue = c.queue;
    info.command_list = c.list;
    info.back_buffer_index = c.backBufferIndex;
    e->fn(&info, e->user);
}

int ApiPresentRegister(shvi_present_fn fn, void* user) {
    if (!g || !fn) return SHVI_E_INVALID_ARG;
    if (g->guard.Latched()) return SHVI_E_BLOCKED;
    // The overlay's lock is taken outside g_presentMu: a present callback may call us.
    auto* e = new PresentEntry{fn, user, ModuleOf(reinterpret_cast<const void*>(fn)), true};
    {
        std::lock_guard<std::mutex> lock(g_presentMu);
        for (PresentEntry* o : g_presents)
            if (o->active && o->fn == fn && o->user == user) {
                delete e;
                return SHVI_E_INVALID_ARG;
            }
        g_presents.push_back(e);
    }
    int rc = overlay::RegisterPresent(&PresentTrampoline, e);
    if (rc != SHVI_OK) {
        std::lock_guard<std::mutex> lock(g_presentMu);
        e->active = false;
    }
    return rc;
}

// Marks matching entries inactive, then drops them from the overlay (outside g_presentMu).
template <class Match>
int DropPresents(Match match) {
    std::vector<PresentEntry*> drop;
    {
        std::lock_guard<std::mutex> lock(g_presentMu);
        for (PresentEntry* e : g_presents)
            if (e->active && match(*e)) {
                e->active = false;
                drop.push_back(e);
            }
    }
    for (PresentEntry* e : drop) overlay::UnregisterPresent(&PresentTrampoline, e);  // may be gone (faulted)
    return static_cast<int>(drop.size());
}

int ApiPresentUnregister(shvi_present_fn fn, void* user) {
    if (!g || !fn) return SHVI_E_INVALID_ARG;
    return DropPresents([&](const PresentEntry& e) { return e.fn == fn && e.user == user; }) ? SHVI_OK
                                                                                            : SHVI_E_INVALID_ARG;
}

void RemovePresentOwner(HMODULE owner) {
    DropPresents([&](const PresentEntry& e) { return e.owner == owner; });
}

const shvi_api g_api = {
    sizeof(shvi_api), SHVI_ABI_MAJOR, SHVI_ABI_MINOR,
    ApiLog, ApiGameName, ApiGameBuild, ApiIsBlocked,
    ApiScriptRegister, ApiModuleUnregister, ApiScriptWait,
    ApiNativeInit, ApiNativePush64, ApiNativeCall,
    ApiGlobalPtr, ApiKeyboardRegister,
    ApiTickRegister,  // 1.1
    ApiWorldGetAll, ApiEntityPtr,  // 1.2
    ApiStaticPtr,                  // 1.3
    ApiPresentRegister, ApiPresentUnregister,  // 1.4
    ApiNativeExists,                           // 1.5
    ApiScriptFunctionCall,                     // 1.6
    ApiScriptObjectPin, ApiScriptObjectUnpin,  // 1.7
    ApiHudSubtitleShow, ApiHudSubtitleClear, ApiHudHelpShow, ApiHudHelpClear,  // 1.8
    ApiScriptContextEnter, ApiScriptContextLeave,                              // 1.9
    ApiScriptNativeTask, ApiScriptTaskIsCompleted,                             // 1.9
    ApiScriptOwnerTick,                                                        // 1.10
};

// ------------------------------------------------------------------ startup
std::string Narrow(const std::wstring& w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string s(n > 0 ? n - 1 : 0, '\0');
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), n, nullptr, nullptr);
    return s;
}

void LoadPlugins() {
    std::wstring dir = g->host.shviDir + L"\\plugins\\";
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"*.asi").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) {
        SHVI_LOG("no plugins in %s", Narrow(dir).c_str());
        return;
    }
    do {
        std::wstring path = dir + fd.cFileName;
        HMODULE m = LoadLibraryExW(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (!m) {
            SHVI_LOG("plugin %s: LoadLibrary failed (%lu)", Narrow(fd.cFileName).c_str(), GetLastError());
            continue;
        }
        auto load = reinterpret_cast<shvi_plugin_load_fn>(GetProcAddress(m, "shvi_plugin_load"));
        if (!load) {
            SHVI_LOG("plugin %s: no shvi_plugin_load export, skipped",
                     Narrow(fd.cFileName).c_str());
            FreeLibrary(m);
            continue;
        }
        int rc = load(&g_api);
        SHVI_LOG("plugin %s: load returned %d", Narrow(fd.cFileName).c_str(), rc);
        if (rc != SHVI_OK) {
            g->scheduler.RemoveOwner(m);
            continue;  // kept loaded: it may have started threads; unloading is phase 2 (hot reload)
        }
        g->plugins.push_back(m);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

// Everything after the first Resolve: more tries while the code is still packed, then the
// invoker, plugins and the tick hook. Runs on the caller's thread, or on a background thread
// for a hosted start whose first Resolve asked for a retry.
int FinishStart(std::unique_ptr<Core> core, pe::Module exe, ResolveResult rr, std::string scanLog) {
    HostInfo& host = core->host;
    for (int attempt = 1; attempt < 240 && rr == ResolveResult::Retry; ++attempt) {  // ~2 min: packed code
        Sleep(500);
        rr = core->profile->Resolve(host, exe, &scanLog);
    }
    SHVI_LOG("signature scan:\n%s", scanLog.c_str());
    if (rr != ResolveResult::Ok) {
        SHVI_LOG("required signatures missing for %s build %u; staying inert", core->gameName.c_str(),
                 core->profile->Build());
        overlay::SetEnabled(false);
        return SHVI_E_UNSUPPORTED;
    }

    GameProfile* prof = core->profile.get();
    core->invoker = std::make_unique<Invoker>([prof](std::uint64_t h) { return prof->FindTarget(h); },
                                              prof->VectorFixup());
    Core* raw = core.get();
    core->invoker->SetGate([raw] { return raw->guard.Allowed(); });
    core->invoker->SetFaultRecovery(prof->NativeFaultRecovery());
    std::wstring cm = host.shviDir + L"\\crossmap\\" + std::to_wstring(prof->Build()) + L".txt";
    if (core->crossmap.LoadFile(cm)) {
        core->invoker->SetCrossmap(&core->crossmap);
        SHVI_LOG("crossmap: %zu entries", core->crossmap.size());
    }
    std::size_t badDeny = 0;
    if (core->denylist.LoadFile(host.shviDir + L"\\denylist.txt", &badDeny)) {
        core->invoker->SetDenylist(&core->denylist);
        SHVI_LOG("denylist: %zu natives denied (%zu bad lines)", core->denylist.size(), badDeny);
    }
    core->waitHash = prof->WaitNativeHash();

    g = core.release();  // lives for the process
    LoadPlugins();
    g_postPhysicsHook.store(&RunBenchmarkPostPhysicsCallback, std::memory_order_release);
    if (!g->profile->InstallTick(&OnTick)) {
        SHVI_LOG("tick hook failed; staying inert");
        overlay::SetEnabled(false);
        g->guard.Latch("tick hook failed");
        return SHVI_E_UNSUPPORTED;
    }
    SHVI_LOG("ready: %zu plugin(s); scripts start after %d offline ticks", g->plugins.size(), OnlineGuard::kArmTicks);
    return SHVI_OK;
}

// Proxy: the process image is the game. Hosted: the host (VIctory) calls us before title code
// runs, so Resolve runs once here and a Retry finishes on a background thread instead of
// blocking the host. Runner: a runner (larp) mapped the title itself and the log is open.
enum class StartKind { Proxy, Hosted, Runner, TequilaNative };

const char* StartKindName(StartKind kind) {
    switch (kind) {
    case StartKind::Hosted: return "hosted";
    case StartKind::TequilaNative: return "Tequila Native";
    case StartKind::Runner: return "runner";
    default: return "proxy";
    }
}

std::wstring ParentDir(const std::wstring& path) {
    auto slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring() : path.substr(0, slash);
}

// shvi\crash_report.off: no crash reports.
void StartCrashReports(const HostInfo& host, StartKind kind) {
    if (GetFileAttributesW((host.shviDir + L"\\crash_report.off").c_str()) != INVALID_FILE_ATTRIBUTES) {
        SHVI_LOG("crash reports: off (shvi\\crash_report.off)");
        return;
    }
    crash::GuardOptions o;
    o.helperPath = host.shviDir + L"\\shvi_crash.exe";
    o.shviDir = host.shviDir;
    o.titleBase = host.exe;
    o.titleName = host.exeName;
    std::string version = host.version.ToString();
    o.titleVersion.assign(version.begin(), version.end());
    o.coreVersion = L"ABI " + std::to_wstring(SHVI_ABI_MAJOR) + L"." + std::to_wstring(SHVI_ABI_MINOR);
    if (auto exe = pe::Module::FromLoaded(host.exe)) o.titleSize = exe->image.size;
    if (kind == StartKind::Runner) {
        wchar_t buf[MAX_PATH * 2];
        DWORD n = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
        std::wstring runnerDir = ParentDir(std::wstring(buf, n));
        o.logDirs = {runnerDir + L"\\logs", ParentDir(runnerDir) + L"\\logs"};
    }
    std::string error;
    if (crash::InstallGuard(o, &error)) SHVI_LOG("crash reports: on, saved to shvi\\crashes");
    else SHVI_LOG("crash reports: not started: %s", error.c_str());
}

int Start(HostInfo hostIn, StartKind kind, DWORD originalSize = 0) {
    const bool hosted = kind == StartKind::Hosted || kind == StartKind::TequilaNative;
    auto core = std::make_unique<Core>();
    core->host = std::move(hostIn);
    HostInfo& host = core->host;

    CreateDirectoryW(host.shviDir.c_str(), nullptr);
    if (kind != StartKind::Runner) log::Init(host.shviDir + L"\\shvi.log");
    SHVI_LOG("ScriptHook VI core, ABI %d.%d. Host %s %s (%s start)", SHVI_ABI_MAJOR, SHVI_ABI_MINOR,
             Narrow(host.exeName).c_str(), host.version.ToString().c_str(), StartKindName(kind));
    StartCrashReports(host, kind);

    std::vector<std::unique_ptr<GameProfile>> profiles = CreateGta6Profiles();
    for (auto& p : profiles)
        if (p->Matches(host)) { core->profile = std::move(p); break; }
    if (!core->profile) {
        SHVI_LOG("unsupported host executable; staying inert");
        return SHVI_E_UNSUPPORTED;
    }
    core->gameName = core->profile->Name();

    // Preflight guard: before touching any game code.
    core->antiCheat = core->profile->AntiCheatModules();
    auto flags = core->profile->OnlineCommandLineFlags();
    auto pre = OnlineGuard::Check(core->antiCheat, flags, GetCommandLineW(),
                                  [](std::wstring_view m) { return GetModuleHandleW(std::wstring(m).c_str()) != nullptr; });
    if (!pre.ok) {
        SHVI_LOG("preflight refused: %s", pre.reason.c_str());
        return SHVI_E_BLOCKED;
    }

    // T7.1 overlay: generic DXGI hooks, in before the host creates its swap chain when we can.
    // A failure is logged and the hook runs on without drawing.
    // shvi\overlay.off: no DXGI hooks at all (to tell the overlay's effects apart from the host's).
    if (GetFileAttributesW((host.shviDir + L"\\overlay.off").c_str()) != INVALID_FILE_ATTRIBUTES) {
        SHVI_LOG("overlay: off (shvi\\overlay.off)");
    } else if (overlay::Install(&draw::List())) {
        bool pattern = GetFileAttributesW((host.shviDir + L"\\overlay_test.on").c_str()) != INVALID_FILE_ATTRIBUTES;
        overlay::SetTestPattern(pattern);
        SHVI_LOG("overlay: installed%s", pattern ? "; test pattern on (shvi\\overlay_test.on)" : "");
    } else {
        SHVI_LOG("overlay: not installed; plugins run without drawing");
    }

    auto exe = pe::Module::FromLoaded(host.exe);
    if (!exe) {
        overlay::SetEnabled(false);
        return SHVI_E_UNSUPPORTED;
    }
    if (kind == StartKind::TequilaNative) {
        // Limit only our scanner's view. Leave the host's PE headers alone.
        exe->image.size = originalSize;
        std::erase_if(exe->sections, [&](const pe::Section& sec) {
            return !exe->image.Contains(sec.range.begin, sec.range.size);
        });
        SHVI_LOG("Tequila Native: original title layout, %lu bytes", originalSize);
    }
    std::string scanLog;
    ResolveResult rr = core->profile->Resolve(host, *exe, &scanLog);
    if (hosted && rr == ResolveResult::Retry) {
        SHVI_LOG("hosted start: signatures need runtime data; resolving on a background thread");
        std::thread(FinishStart, std::move(core), std::move(*exe), rr, std::move(scanLog)).detach();
        return SHVI_OK;
    }
    return FinishStart(std::move(core), std::move(*exe), rr, std::move(scanLog));
}

bool AnyProfileMatches(const std::wstring& exePath) {
    HostInfo probe;
    probe.exePath = exePath;
    auto slash = exePath.find_last_of(L"\\/");
    probe.exeName = slash == std::wstring::npos ? exePath : exePath.substr(slash + 1);
    for (auto& p : CreateGta6Profiles())
        if (p->Matches(probe)) return true;
    return false;
}

std::wstring CoreDir() {
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&CoreDir), &self);
    wchar_t buf[MAX_PATH * 2];
    DWORD n = GetModuleFileNameW(self, buf, static_cast<DWORD>(std::size(buf)));
    std::wstring path(buf, n);
    auto slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring() : path.substr(0, slash);
}

// Set when shvi_core_start or victory_on_title_mapped has taken the one start of this process.
std::atomic<bool> g_startClaimed{false};

// shvi_core_start and victory_on_title_mapped share one start per process. Nothing may wait
// for a long time inside it: the other caller would block behind the wait.
int StartOnce(int (*start)(const void*), const void* arg) {
    static std::once_flag once;
    static int rc = SHVI_E_NOT_READY;
    std::call_once(once, [&] {
        // One start per process across copies too (larp's mods folder and SHVI_LOAD_DLLS may
        // each load a different shvi_core.dll). The handle stays open for the run.
        wchar_t name[64];
        std::swprintf(name, std::size(name), L"Local\\shvi-core-started-%lu", GetCurrentProcessId());
        HANDLE m = CreateMutexW(nullptr, FALSE, name);
        if (m && GetLastError() == ERROR_ALREADY_EXISTS) {
            CloseHandle(m);
            OutputDebugStringW(L"shvi_core: another copy already started in this process; this one stays inert\n");
            rc = SHVI_E_BLOCKED;
            return;
        }
        g_startClaimed.store(true, std::memory_order_release);
        rc = start(arg);
    });
    return rc;
}

// ---------------------------------------------------------------- mods-folder start (larp, Darner)
// larp and Darner load every DLL in their mods folders before they map the title (Tequila 0.7: once it is
// mapped and bound, see RecordLoaded), and call nothing in them afterwards. So with no host patch we ask Windows to tell us about DLL loads, spot the
// prepared title copy (larp-image-* / clancy-image-* / darner-image-*.dll) matching the game exe (from the command
// line, LARP_GAME_DIR / DARNER_GAME_DIR, or shvi-game-dir.txt beside this DLL), wait for the host
// to bind its imports, then start hosted exactly as victory_on_title_mapped would.
// Off when SHVI_LOAD_DLLS / LARP_LOAD_DLLS / DARNER_LOAD_DLLS is set (a patched host calls us
// itself) or SHVI_NO_MODS_START=1.
namespace modsstart {

struct UnicodeStr { USHORT Length, MaximumLength; PWSTR Buffer; };
struct LoadedData { ULONG Flags; const UnicodeStr* FullDllName; const UnicodeStr* BaseDllName; PVOID DllBase; ULONG SizeOfImage; };
using NotifyFn = VOID(CALLBACK*)(ULONG reason, const LoadedData* data, PVOID ctx);
using RegisterFn = LONG(NTAPI*)(ULONG flags, NotifyFn fn, PVOID ctx, PVOID* cookie);
using UnregisterFn = LONG(NTAPI*)(PVOID cookie);

constexpr int kMaxImages = 32;
SRWLOCK g_lock = SRWLOCK_INIT;
void* g_bases[kMaxImages];
int g_count = 0;
HANDLE g_event = nullptr;
PVOID g_cookie = nullptr;

// Runs under the loader lock: record and signal only.
VOID CALLBACK OnDllNotify(ULONG reason, const LoadedData* d, PVOID) {
    if (reason != 1 /* loaded */ || !d || !d->BaseDllName || !d->BaseDllName->Buffer) return;
    if (!IsLarpImageName({d->BaseDllName->Buffer, d->BaseDllName->Length / sizeof(wchar_t)})) return;
    AcquireSRWLockExclusive(&g_lock);
    if (g_count < kMaxImages) g_bases[g_count++] = d->DllBase;
    ReleaseSRWLockExclusive(&g_lock);
    SetEvent(g_event);
}

// Tequila loads the mods folder after it has mapped the title: no notification comes for an image that is already
// there, so look through the loaded modules once. Call with the notification registered (none is missed in between;
// one seen twice does no harm) and outside the loader lock.
void RecordLoaded() {
    std::vector<HMODULE> mods(1024);
    DWORD need = 0;
    for (int tries = 0; tries < 4; ++tries) {
        const DWORD room = static_cast<DWORD>(mods.size() * sizeof(HMODULE));
        if (!K32EnumProcessModules(GetCurrentProcess(), mods.data(), room, &need)) return;
        if (need <= room) break;
        mods.resize(need / sizeof(HMODULE) + 64);
    }
    mods.resize(std::min<std::size_t>(mods.size(), need / sizeof(HMODULE)));
    bool any = false;
    for (HMODULE m : mods) {
        wchar_t path[MAX_PATH * 2];
        const DWORD n = GetModuleFileNameW(m, path, static_cast<DWORD>(std::size(path)));
        if (n == 0 || n >= std::size(path)) continue;
        std::wstring_view name(path, n);
        if (const auto slash = name.find_last_of(L"\\/"); slash != std::wstring_view::npos) name.remove_prefix(slash + 1);
        if (!IsLarpImageName(name)) continue;
        AcquireSRWLockExclusive(&g_lock);
        if (g_count < kMaxImages) g_bases[g_count++] = m, any = true;
        ReleaseSRWLockExclusive(&g_lock);
    }
    if (any) SetEvent(g_event);
}

void Unregister() {
    if (!g_cookie) return;
    if (auto fn = reinterpret_cast<UnregisterFn>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "LdrUnregisterDllNotification")))
        fn(g_cookie);
    g_cookie = nullptr;
}

bool ReadAt(HANDLE f, std::uint64_t off, void* buf, DWORD len) {
    LARGE_INTEGER li;
    li.QuadPart = static_cast<LONGLONG>(off);
    DWORD got = 0;
    return SetFilePointerEx(f, li, nullptr, FILE_BEGIN) && ReadFile(f, buf, len, &got, nullptr) && got == len;
}

// What we know of the original exe: to tell the title image from title DLLs, and when its imports are bound.
struct TitleFile : TitleLayout {
    DWORD slotRva = 0;          // first IAT slot of the last import descriptor; 0 = none
    std::uint64_t slotFile = 0;  // its value in the file (unbound)
};

bool ReadTitleFile(const std::wstring& path, TitleFile* out) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    bool ok = false;
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS64 nt{};
    if (ReadAt(f, 0, &dos, sizeof(dos)) && dos.e_magic == IMAGE_DOS_SIGNATURE &&
        ReadAt(f, static_cast<DWORD>(dos.e_lfanew), &nt, sizeof(nt)) && nt.Signature == IMAGE_NT_SIGNATURE &&
        nt.OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
        out->timeDateStamp = nt.FileHeader.TimeDateStamp;
        out->sizeOfImage = nt.OptionalHeader.SizeOfImage;
        ok = true;
        // RVA -> file offset through the section table.
        std::vector<IMAGE_SECTION_HEADER> secs(nt.FileHeader.NumberOfSections);
        std::uint64_t secOff = static_cast<std::uint64_t>(dos.e_lfanew) + offsetof(IMAGE_NT_HEADERS64, OptionalHeader) +
                               nt.FileHeader.SizeOfOptionalHeader;
        auto toFile = [&](DWORD rva) -> std::uint64_t {
            for (auto& s : secs)
                if (rva >= s.VirtualAddress && rva < s.VirtualAddress + s.SizeOfRawData)
                    return std::uint64_t(s.PointerToRawData) + (rva - s.VirtualAddress);
            return 0;
        };
        const auto& dir = nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
        if (!secs.empty() && ReadAt(f, secOff, secs.data(), DWORD(secs.size() * sizeof(IMAGE_SECTION_HEADER))) &&
            dir.VirtualAddress && dir.Size >= sizeof(IMAGE_IMPORT_DESCRIPTOR)) {
            for (const auto& sec : secs) {
                if (std::memcmp(sec.Name, ".text\0\0", IMAGE_SIZEOF_SHORT_NAME) != 0) continue;
                out->textRva = sec.VirtualAddress;
                out->textSize = sec.Misc.VirtualSize;
            }
            if (std::uint64_t at = toFile(dir.VirtualAddress)) {
                IMAGE_IMPORT_DESCRIPTOR last{}, d{};
                for (int i = 0; i < 4096 && ReadAt(f, at + i * sizeof(d), &d, sizeof(d)) && d.Name; ++i) last = d;
                std::uint64_t v = 0;
                if (last.FirstThunk) {
                    if (std::uint64_t slot = toFile(last.FirstThunk); slot && ReadAt(f, slot, &v, sizeof(v)) && v) {
                        out->slotRva = last.FirstThunk;
                        out->slotFile = v;
                    }
                }
            }
        }
    }
    CloseHandle(f);
    return ok;
}

bool Matches(void* base, const TitleFile& t) {
    auto* dos = static_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(static_cast<const char*>(base) + dos->e_lfanew);
    return nt->Signature == IMAGE_NT_SIGNATURE && nt->FileHeader.TimeDateStamp == t.timeDateStamp &&
           nt->OptionalHeader.SizeOfImage == t.sizeOfImage;
}

HMODULE g_self = nullptr;

bool IsFile(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring ExeInDir(std::wstring dir) {
    dir = CleanGameDirLine(dir);
    if (dir.empty()) return {};
    if (dir.back() != L'\\' && dir.back() != L'/') dir += L'\\';
    return dir + L"game_scarlett_master.exe";
}

// shvi-game-dir.txt beside this DLL (the installer writes it): for hosts started with no game on
// their command line (Darner's double-click). UTF-8, BOM or not.
std::wstring GameDirFromFileBesideCore() {
    wchar_t self[MAX_PATH * 2];
    DWORD n = GetModuleFileNameW(g_self, self, static_cast<DWORD>(std::size(self)));
    if (n == 0 || n >= std::size(self)) return {};
    std::wstring path(self, n);
    path = path.substr(0, path.find_last_of(L"\\/") + 1) + L"shvi-game-dir.txt";
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return {};
    char buf[2048];
    DWORD got = 0;
    BOOL ok = ReadFile(f, buf, sizeof(buf) - 1, &got, nullptr);
    CloseHandle(f);
    if (!ok || got == 0) return {};
    wchar_t wide[2048];
    int w = MultiByteToWideChar(CP_UTF8, 0, buf, static_cast<int>(got), wide, static_cast<int>(std::size(wide)));
    return w > 0 ? std::wstring(wide, w) : std::wstring();
}

std::wstring TitleExePath() {
    std::wstring exe;
    int argc = 0;
    if (wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc)) {
        std::vector<std::wstring_view> args(argv, argv + argc);
        exe = PickLarpTitleExe(args);
        for (int i = 1; exe.empty() && i < argc; ++i) {  // any existing .exe argument
            std::wstring a(argv[i]);
            if (AnyProfileMatches(a) && IsFile(a)) exe = a;
        }
        LocalFree(argv);
    }
    for (const wchar_t* var : {L"LARP_GAME_DIR", L"CLANCY_GAME_DIR", L"MOTHERCORE_GAME_DIR", L"LUNA_GAME_DIR", L"VICTORY_GAME_DIR", L"DARNER_GAME_DIR"}) {  // the host's game folder
        if (!exe.empty()) break;
        wchar_t dir[MAX_PATH * 2];
        DWORD n = GetEnvironmentVariableW(var, dir, static_cast<DWORD>(std::size(dir)));
        if (n > 0 && n < std::size(dir)) exe = ExeInDir(std::wstring(dir, n));
        if (!exe.empty() && !IsFile(exe)) exe.clear();
    }
    if (exe.empty()) exe = ExeInDir(GameDirFromFileBesideCore());
    if (exe.empty()) return {};
    wchar_t full[MAX_PATH * 2];
    DWORD n = GetFullPathNameW(exe.c_str(), static_cast<DWORD>(std::size(full)), full, nullptr);
    if (n > 0 && n < std::size(full)) exe.assign(full, n);
    return exe;
}

// The exe path must outlive the start: hosted Start keeps a copy, but keep ours too.
std::wstring g_exePath;

DWORD WINAPI Waiter(void*) {
    g_exePath = TitleExePath();
    TitleFile title;
    if (g_exePath.empty() || !ReadTitleFile(g_exePath, &title)) {
        OutputDebugStringW(L"shvi_core: not under larp `run <exe>` (or the exe is unreadable); mods-folder start off\n");
        Unregister();
        return 0;
    }
    // The native loader binds imports before loading mods, and uses its own
    // import directory. The classic wait for the original IAT is inapplicable.
    HMODULE main = GetModuleHandleW(nullptr);
    if (auto image = pe::Module::FromLoaded(main)) {
        auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(main);
        auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(image->image.begin + dos->e_lfanew);
        if (IsTequilaNative(*image, nt->FileHeader.TimeDateStamp, title)) {
            Unregister();
            return static_cast<DWORD>(StartOnce(
                [](const void* p) {
                    auto* layout = static_cast<const TitleFile*>(p);
                    auto host = HostInfoFromTitle(GetModuleHandleW(nullptr), g_exePath);
                    return Start(std::move(host), StartKind::TequilaNative, layout->sizeOfImage);
                }, &title));
        }
    }
    RecordLoaded();
    int seen = 0;
    for (;;) {
        WaitForSingleObject(g_event, INFINITE);
        void* found = nullptr;
        AcquireSRWLockShared(&g_lock);
        for (; seen < g_count && !found; ++seen)
            if (Matches(g_bases[seen], title)) found = g_bases[seen];
        ReleaseSRWLockShared(&g_lock);
        if (!found) continue;
        Unregister();
        // larp binds the title's import slots right after mapping it; start once they are bound
        // (the patch's moment), or after 60 s regardless.
        if (title.slotRva) {
            auto* slot = reinterpret_cast<volatile std::uint64_t*>(static_cast<char*>(found) + title.slotRva);
            for (int ms = 0; ms < 60000 && *slot == title.slotFile; ms += 2) Sleep(2);
        }
        return static_cast<DWORD>(StartOnce(
            [](const void* p) {
                return Start(HostInfoFromTitle(static_cast<HMODULE>(const_cast<void*>(p)), g_exePath), StartKind::Hosted);
            },
            found));
    }
}

void Arm() {
    wchar_t v[8];
    if (GetEnvironmentVariableW(L"SHVI_LOAD_DLLS", v, 8) || GetEnvironmentVariableW(L"LARP_LOAD_DLLS", v, 8) ||
        GetEnvironmentVariableW(L"DARNER_LOAD_DLLS", v, 8) || GetEnvironmentVariableW(L"VICTORY_LOAD_DLLS", v, 8))
        return;
    if (GetEnvironmentVariableW(L"SHVI_NO_MODS_START", v, 8) && v[0] == L'1') return;
    // A proxy start (the game exe is the process image) needs none of this.
    if (GetModuleHandleW(L"game_scarlett_master.exe") == GetModuleHandleW(nullptr)) return;
    auto reg = reinterpret_cast<RegisterFn>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "LdrRegisterDllNotification"));
    if (!reg) return;
    g_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!g_event) return;
    if (reg(0, OnDllNotify, nullptr, &g_cookie) != 0) { g_cookie = nullptr; return; }
    // Runs once the loader lock is released (after this DLL's load returns).
    if (HANDLE t = CreateThread(nullptr, 0, Waiter, nullptr, 0, nullptr)) CloseHandle(t);
    else Unregister();
}

}  // namespace modsstart

// The process image is a runner such as larp. It names the title on its command line and maps
// the title itself, so wait until that image is in memory with its imports bound. Runs outside
// StartOnce, and stops waiting once a hosted start (victory_on_title_mapped) has taken over.
int FindTitleInRunner(const std::wstring& runnerPath, HostInfo* out) {
    constexpr DWORD kPollMs = 100;
    constexpr DWORD kTimeoutMs = 10 * 60 * 1000;
    if (g_startClaimed.load(std::memory_order_acquire)) return SHVI_E_NOT_READY;
    std::wstring shviDir = CoreDir();
    CreateDirectoryW(shviDir.c_str(), nullptr);
    log::Init(shviDir + L"\\shvi.log");
    SHVI_LOG("ScriptHook VI core, ABI %d.%d. Runner %s; looking for the title on its command line", SHVI_ABI_MAJOR,
             SHVI_ABI_MINOR, Narrow(runnerPath).c_str());

    std::optional<title::TitleFile> file;
    for (const auto& arg : title::ExeArguments(GetCommandLineW())) {
        if (!AnyProfileMatches(arg)) continue;
        file = title::ReadTitleFile(arg);
        if (file) break;
        SHVI_LOG("title %s: cannot read its PE header", Narrow(arg).c_str());
    }
    if (!file) {
        SHVI_LOG("no supported title on the command line; staying inert");
        return SHVI_E_UNSUPPORTED;
    }
    SHVI_LOG("title %s (build %u); waiting for the runner to map it", Narrow(file->path).c_str(), file->timeDateStamp);

    std::uintptr_t base = 0;
    DWORD waited = 0;
    for (; waited < kTimeoutMs; waited += kPollMs) {
        if (g_startClaimed.load(std::memory_order_acquire)) {
            SHVI_LOG("another start took over; no longer waiting for the title");
            return SHVI_E_NOT_READY;
        }
        base = title::FindRunningTitle(*file);
        if (base) break;
        Sleep(kPollMs);
    }
    if (!base) {
        SHVI_LOG("title not found in memory after %lu s; staying inert", waited / 1000);
        return SHVI_E_UNSUPPORTED;
    }
    SHVI_LOG("title mapped at %p with imports bound, after %lu ms", reinterpret_cast<void*>(base), waited);
    *out = HostInfoFromTitle(reinterpret_cast<HMODULE>(base), file->path);
    out->shviDir = shviDir;
    return SHVI_OK;
}

// Proxy path: the process image is the game, or a runner that maps it.
int ProxyStart() {
    HMODULE exe = GetModuleHandleW(nullptr);
    wchar_t buf[MAX_PATH * 2];
    DWORD n = GetModuleFileNameW(exe, buf, static_cast<DWORD>(std::size(buf)));
    std::wstring exePath(buf, n);
    if (AnyProfileMatches(exePath)) {
        return StartOnce(
            [](const void* p) {
                auto* path = static_cast<const std::wstring*>(p);
                return Start(HostInfoFromTitle(GetModuleHandleW(nullptr), *path), StartKind::Proxy);
            },
            &exePath);
    }
    HostInfo host;
    int rc = FindTitleInRunner(exePath, &host);
    // On a lost race StartOnce hands back the winner's result.
    if (rc != SHVI_OK && !g_startClaimed.load(std::memory_order_acquire)) return rc;
    return StartOnce(
        [](const void* p) {
            auto* h = static_cast<const HostInfo*>(p);
            if (h->exePath.empty()) return SHVI_E_NOT_READY;  // only reached if the wait failed
            return Start(*h, StartKind::Runner);
        },
        &host);
}

}  // namespace
// Called by the profile on the game's script tick thread, never while a tick callback or a
// script fiber runs on it (the invoker's Begin/Push/Call state is not reentrant).
void RunBenchmarkPostPhysicsCallback() {
    const auto callback = benchmarkPostPhysics.load(std::memory_order_acquire);
    if (!callback || !g || !g->ready.Open() || !g->guard.Allowed()) return;
    if (t_inTickCallback || FiberScheduler::InScript()) return;
    struct CallbackGuard {
        CallbackGuard() { t_inTickCallback = true; }
        ~CallbackGuard() { t_inTickCallback = false; }
    } guard;
    callback();
}
}  // namespace shvi

extern "C" __declspec(dllexport) void shvi_benchmark_set_post_physics(void (*callback)()) {
    void* owner = callback ? static_cast<void*>(shvi::ModuleOf(reinterpret_cast<const void*>(callback))) : nullptr;
    shvi::benchmarkPostPhysicsOwner.store(owner, std::memory_order_release);
    shvi::benchmarkPostPhysics.store(callback, std::memory_order_release);
}

// For the host (larp): 1 while a menu has the pointer, so its mouse look lets go of the camera.
extern "C" __declspec(dllexport) int shvi_menu_wants_pointer() { return shvi::uiwin::WantsPointer() ? 1 : 0; }

// A plugin's menu is open (it holds the game's menu controls every tick): larp keeps the pad's D-pad and face /
// shoulder buttons from the game then, so D-pad down does not open the phone. The menu reads the pad itself.
extern "C" __declspec(dllexport) int shvi_menu_holds_pad() { return shvi::draw::MenuHoldingControls() ? 1 : 0; }

extern "C" __declspec(dllexport) int shvi_core_start() {
    return shvi::ProxyStart();
}

// Hosted start (spec §6.1): VIctory calls this once with the title image it mapped, before
// any title code runs. Nonzero = refused (VIctory logs it and runs on).
extern "C" __declspec(dllexport) int __cdecl victory_on_title_mapped(const shvi::VictoryTitleInfo* info) {
    if (int rc = shvi::ValidateTitleInfo(info); rc != SHVI_OK) return rc;
    return shvi::StartOnce(
        [](const void* p) {
            auto* i = static_cast<const shvi::VictoryTitleInfo*>(p);
            return shvi::Start(shvi::HostInfoFromTitle(static_cast<HMODULE>(i->image_base), i->exe_path),
                               shvi::StartKind::Hosted);
        },
        info);
}

extern "C" __declspec(dllexport) const shvi_api* shvi_get_api(std::uint32_t abiMajor) {
    return abiMajor == SHVI_ABI_MAJOR ? &shvi::g_api : nullptr;
}

// Only arms the larp mods-folder start (see modsstart): no other work under the loader lock.
BOOL WINAPI DllMain(HINSTANCE self, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(self);
        shvi::modsstart::g_self = self;
        shvi::hostshare::Arm();  // LARP_TRAINER=1 before the host's input starts (host_menu_share.h)
        shvi::modsstart::Arm();
    }
    return TRUE;
}
