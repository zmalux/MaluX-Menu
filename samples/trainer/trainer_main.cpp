// ScriptHook VI trainer plugin. One source, every platform:
//   PC: trainer.asi -> <game>\shvi\plugins\     PS5: trainer.so -> /data/shvi/plugins/
//
// F4 opens/closes. Numpad 8/2 or the arrows move, 4/6 or left/right change a value, 5 or Enter selects, 0 or
// Backspace goes back. While the menu is open its keys are hidden from the game (Settings > Keyboard). On a controller: RB + D-pad left opens, D-pad moves, A selects, B goes back. With no-clip on, W/S (or numpad 9/3) move along the camera.
//
// All game logic is in trainer.hpp. This file is the host glue: input, the frame loop and drawing
// through whatever the host binds behind shvi/vi_ui.hpp (the overlay draw list on the Xbox build).
// A feature is offered only when the installed native table binds every native it calls; install
// nativedb/db/<build>/native_table_full.json as <game>\shvi\natives\<build>.json to get the full set.
#include "trainer.hpp"

#include <shvi/platform.h>
#include <shvi/vi_ui.hpp>

#if defined(_WIN32)
#pragma comment(lib, "hid.lib")
#pragma comment(lib, "cfgmgr32.lib")
// hidsdi.h / cfgmgr32.h pull in commctrl.h, which clashes with the trainer's headers: the four calls, declared here.
extern "C" {
struct ShviHidAttributes { unsigned long Size; unsigned short VendorID, ProductID, VersionNumber; };
void __stdcall HidD_GetHidGuid(GUID* guid);
unsigned char __stdcall HidD_GetAttributes(void* device, ShviHidAttributes* attributes);
unsigned long __stdcall CM_Get_Device_Interface_List_SizeW(unsigned long* len, GUID* guid, wchar_t* devinst, unsigned long flags);
unsigned long __stdcall CM_Get_Device_Interface_ListW(GUID* guid, wchar_t* devinst, wchar_t* buffer, unsigned long len, unsigned long flags);
}
#include "host_input.hpp"
#include "photo.hpp"
#endif
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

namespace {

std::uint32_t NowMs() {
    using namespace std::chrono;
    return static_cast<std::uint32_t>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

// The numpad, and the arrows, Enter, Backspace and Page Up / Down. The arrows, Enter and Backspace were left to the
// game once (they walked the player while the menu was open, 2026-12-04 play test); they are now hidden from the
// game while the menu is open (keyhide below, and the layer's GameInput readings, host_input.hpp).
shvi::ui::KeyMap MenuKeys() {
    namespace vk = shvi::ui::vk;
    shvi::ui::KeyMap m;
    m.up = {vk::Numpad8, vk::Up};
    m.down = {vk::Numpad2, vk::Down};
    m.left = {vk::Numpad4, vk::Left};
    m.right = {vk::Numpad6, vk::Right};
    m.select = {vk::Numpad5, vk::Return};
    m.back = {vk::Numpad0, vk::Back};
    m.tabPrev = {vk::Numpad7, vk::PageUp};  // the tabs (when the style has them): 7 left, 9 right; 1 the main menu
    m.tabNext = {vk::Numpad9, vk::PageDown};
    m.rail = {vk::Numpad1};
    return m;
}
shvi::ui::InputQueue g_input{MenuKeys()};

#if defined(_WIN32)
// Keeping the menu's keys from the game. Under Darner the game reads the keyboard through Darner, which asks
// GetAsyncKeyState for every key each poll (darner-hle gameinput.rs); the numpad then also worked the car's
// turn signals. The host exe's import of GetAsyncKeyState is pointed here, and answers "up" for the keys the
// menu holds. The menu itself reads keys from window messages, which this does not touch.
namespace keyhide {
std::atomic<std::uint32_t> g_extraKey{0};  // trainer_settings.txt menu_key, hidden like F4
std::atomic<int> g_mode{0};  // 0 nothing hidden, 1 F4 only (menu closed), 2 F4 and the menu's keys, 3 the whole keyboard
using Fn = SHORT(WINAPI*)(int);
Fn g_real = nullptr;
bool Hidden(int vk, int mode) {
    if (mode <= 0) return false;
    if (vk == VK_F4) return true;
    if (vk && static_cast<std::uint32_t>(vk) == g_extraKey.load(std::memory_order_relaxed)) return true;
    if (mode == 1) return false;
    if (vk >= VK_NUMPAD0 && vk <= VK_DIVIDE) return true;
    if (vk == VK_UP || vk == VK_DOWN || vk == VK_LEFT || vk == VK_RIGHT || vk == VK_RETURN || vk == VK_BACK || vk == VK_PRIOR ||
        vk == VK_NEXT)
        return true;
    if (mode == 2) return false;
    // the whole keyboard: not the mouse buttons, not the function keys (Darner's own F1, F3, F7 to F9 menus)
    const bool mouse = vk == VK_LBUTTON || vk == VK_RBUTTON || vk == VK_MBUTTON || vk == VK_XBUTTON1 || vk == VK_XBUTTON2;
    const bool function = vk >= VK_F1 && vk <= VK_F24;
    return !mouse && !function;
}
// For the layer's GameInput keyboard readings (host_input.hpp): the same keys.
bool HiddenNow(int vk) { return Hidden(vk, g_mode.load(std::memory_order_relaxed)); }
SHORT WINAPI Hooked(int vk) {
    if (Hidden(vk, g_mode.load(std::memory_order_relaxed))) return 0;
    return g_real(vk);
}
// Points every import of GetAsyncKeyState in the host exe at Hooked. Returns how many it changed.
int Install() {
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    auto real = user32 ? reinterpret_cast<Fn>(GetProcAddress(user32, "GetAsyncKeyState")) : nullptr;
    auto* base = reinterpret_cast<std::uint8_t*>(GetModuleHandleW(nullptr));
    if (!real || !base) return 0;
    g_real = real;
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    const IMAGE_DATA_DIRECTORY& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress) return 0;
    int patched = 0;
    for (auto* d = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress); d->Name; ++d) {
        for (auto* t = reinterpret_cast<IMAGE_THUNK_DATA*>(base + d->FirstThunk); t->u1.Function; ++t) {
            if (reinterpret_cast<Fn>(t->u1.Function) != real) continue;
            DWORD old = 0;
            if (!VirtualProtect(&t->u1.Function, sizeof(t->u1.Function), PAGE_READWRITE, &old)) continue;
            t->u1.Function = reinterpret_cast<ULONG_PTR>(&Hooked);
            VirtualProtect(&t->u1.Function, sizeof(t->u1.Function), old, &old);
            ++patched;
        }
    }
    return patched;
}
}  // namespace keyhide
#endif
std::atomic<int> g_forward{0}, g_back{0};

void OnKey(std::uint32_t vk, int isDown, void* user) {
    if (vk == 'W' || vk == shvi::ui::vk::Numpad9) g_forward = isDown ? 1 : 0;
    if (vk == 'S' || vk == shvi::ui::vk::Numpad3) g_back = isDown ? 1 : 0;
    shvi::ui::InputQueue::OnKey(vk, isDown, user);
}

// The lines of a text file without their '\n' (like std::getline), or false if it cannot be opened. stdio, not
// <fstream>: iostreams pull libc++'s whole locale machinery into the PS5 image, which must fit in the few MiB
// GTA VI leaves free.
bool ReadLines(const std::string& path, std::vector<std::string>& out) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    std::string line;
    char buf[512];
    bool any = false;
    while (std::fgets(buf, sizeof(buf), f)) {
        line += buf;
        any = true;
        if (!line.empty() && line.back() == '\n') {
            line.pop_back();
            out.push_back(std::move(line));
            line.clear();
            any = false;
        }
    }
    if (any) out.push_back(std::move(line));
    std::fclose(f);
    return true;
}
// The first connected XInput controller's buttons (0 when there is none). The DLL is loaded at run time,
// and missing pads are looked for only every two seconds (asking a missing pad is slow).
#if defined(_WIN32)
// PS4 DualShock 4 and PS5 DualSense, USB or Bluetooth, read as HID on a thread of their own (a read waits for the
// next report). Reading shares the pad with the game. Looks for one every two seconds while there is none.
class SonyPad {
public:
    SonyPad() { g_sony = this; }
    ~SonyPad() { Stop(); }
    // Ends the reading thread. Also called when the plugin is unloaded: the script fiber that owns this pad is never
    // unwound, and a thread left running in an unloaded module crashed the process (ps5_dryrun_trainer, 2026-12-09).
    void Stop() {
        stop_ = true;
        if (HANDLE h = handle_.exchange(nullptr)) { CancelIoEx(h, nullptr); CloseHandle(h); }
        if (th_.joinable()) th_.join();
        if (g_sony == this) g_sony = nullptr;
    }
    static inline SonyPad* g_sony = nullptr;
    std::uint16_t Buttons() {
        if (!started_) { started_ = true; th_ = std::thread([this] { Run(); }); }
        return buttons_.load(std::memory_order_relaxed);
    }
    // 1 a PS4 pad, 2 a PS5 pad was found since the last call; 0 nothing new.
    int TakeFound() { return found_.exchange(0, std::memory_order_relaxed); }

private:
    static bool Sony(unsigned short pid, bool& dualSense) {
        dualSense = pid == 0x0CE6 || pid == 0x0DF2;          // DualSense, DualSense Edge
        return dualSense || pid == 0x05C4 || pid == 0x09CC || pid == 0x0BA0;  // DS4 v1, v2, wireless adapter
    }
    HANDLE Find(bool& dualSense) {
        GUID g;
        HidD_GetHidGuid(&g);
        unsigned long len = 0;
        if (CM_Get_Device_Interface_List_SizeW(&len, &g, nullptr, 0) != 0 || len < 2) return nullptr;
        std::vector<wchar_t> list(len);
        if (CM_Get_Device_Interface_ListW(&g, nullptr, list.data(), len, 0) != 0) return nullptr;  // 0: present only
        for (const wchar_t* path = list.data(); *path; path += wcslen(path) + 1) {
            HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
            if (h == INVALID_HANDLE_VALUE) continue;
            ShviHidAttributes a{sizeof(ShviHidAttributes), 0, 0, 0};
            if (HidD_GetAttributes(h, &a) && a.VendorID == 0x054C && Sony(a.ProductID, dualSense)) return h;
            CloseHandle(h);
        }
        return nullptr;
    }
    void Run() {
        std::uint8_t r[1024];
        while (!stop_) {
            bool dualSense = false;
            HANDLE h = Find(dualSense);
            if (h && stop_) { CloseHandle(h); break; }  // Stop() came while looking: it found no handle to cancel
            if (!h) {
                for (int i = 0; i < 20 && !stop_; ++i) Sleep(100);
                continue;
            }
            handle_ = h;
            if (stop_) {  // Stop() between the check above and the store: it cancelled nothing, so close here
                if (HANDLE o = handle_.exchange(nullptr)) CloseHandle(o);
                break;
            }
            found_.store(dualSense ? 2 : 1, std::memory_order_relaxed);  // logged by the script (TakeFound)
            DWORD got = 0;
            while (!stop_ && ReadFile(h, r, sizeof(r), &got, nullptr))
                buttons_.store(shvi::ui::SonyButtons(r, got, dualSense), std::memory_order_relaxed);
            buttons_.store(0, std::memory_order_relaxed);
            if (HANDLE o = handle_.exchange(nullptr)) CloseHandle(o);
        }
    }
    std::atomic<std::uint16_t> buttons_{0};
    std::atomic<int> found_{0};
    std::atomic<HANDLE> handle_{nullptr};
    std::atomic<bool> stop_{false};
    bool started_ = false;
    std::thread th_;
};

struct XPad {
    struct State {
        unsigned long packet;
        std::uint16_t buttons;
        std::uint8_t lt, rt;
        std::int16_t lx, ly, rx, ry;
    };
    using GetStateFn = unsigned long(__stdcall*)(unsigned long, State*);
    GetStateFn get = nullptr;
    bool tried = false;
    int index = -1;
    std::uint32_t lastScan = 0;
    // The layer's joined gamepad (host_input.hpp), the one the game itself reads: an Xbox pad, a DualSense or a
    // DualShock 4 alike, with no DS4Windows or Steam Input. Its keyboard stand-ins (Enter = A, the arrows = D-pad,
    // Backspace = B, Q / E = LB / RB, X, Y) are left out while the key is down: the menu reads the keys itself.
    bool host = false;
    hostinput::GiPad hostPad{};
    std::uint16_t HostButtons() {
        if (!hostinput::ReadPad(hostPad)) return 0;
        static constexpr struct { int vk; std::uint32_t bit; } kStandIns[] = {
            {VK_RETURN, hostinput::gi::A}, {VK_BACK, hostinput::gi::B},    {'X', hostinput::gi::X},
            {'Y', hostinput::gi::Y},       {VK_UP, hostinput::gi::Up},     {VK_DOWN, hostinput::gi::Down},
            {VK_LEFT, hostinput::gi::Left}, {VK_RIGHT, hostinput::gi::Right}, {'Q', hostinput::gi::LB},
            {'E', hostinput::gi::RB}};
        for (const auto& k : kStandIns)
            if ((hostPad.buttons & k.bit) && (GetAsyncKeyState(k.vk) & 0x8000)) hostPad.buttons &= ~k.bit;
        return hostinput::XButtons(hostPad, false);
    }
    std::uint16_t Buttons(std::uint32_t now) {
        if (host) return HostButtons();
        if (!tried) {
            tried = true;
            for (const char* dll : {"xinput1_4.dll", "xinput9_1_0.dll"})
                if (HMODULE m = LoadLibraryA(dll))
                    if ((get = reinterpret_cast<GetStateFn>(GetProcAddress(m, "XInputGetState"))) != nullptr) break;
        }
        return static_cast<std::uint16_t>(XButtons(now) | sony.Buttons());  // an Xbox pad and a PlayStation pad alike
    }
    SonyPad sony;
    // Left stick and triggers of the Xbox pad in use, for no-clip. False with no pad.
    bool Sticks(float& lx, float& ly, float& lt, float& rt) {
        if (host) {
            auto dz = [](float f) { return std::fabs(f) < 0.18f ? 0.0f : f; };
            lx = dz(hostPad.lx); ly = dz(hostPad.ly); lt = hostPad.lt; rt = hostPad.rt;
            return true;
        }
        State s{};
        if (!get || index < 0 || get(static_cast<unsigned long>(index), &s) != 0) return false;
        auto dz = [](std::int16_t v) { const float f = v / 32767.0f; return std::fabs(f) < 0.18f ? 0.0f : f; };
        lx = dz(s.lx); ly = dz(s.ly); lt = s.lt / 255.0f; rt = s.rt / 255.0f;
        return true;
    }
    std::uint16_t XButtons(std::uint32_t now) {
        if (!get) return 0;
        State s{};
        if (index >= 0 && get(static_cast<unsigned long>(index), &s) == 0) return s.buttons;
        index = -1;
        if (now - lastScan < 2000) return 0;
        lastScan = now;
        for (int i = 0; i < 4; ++i)
            if (get(static_cast<unsigned long>(i), &s) == 0) {
                index = i;
                return s.buttons;
            }
        return 0;
    }
};
#else
struct XPad {
    std::uint16_t Buttons(std::uint32_t) { return 0; }  // the PS5 runtime sends the pad as keys
};
#endif

// Unattended test: shvi\trainer_autorun.txt, one step per line: "<seconds> <feature id> [on|off|number]".
// Seconds count from the first frame in which the player ped exists. Each step and a status line every
// ten seconds go to shvi.log, so a run can be judged from the log alone.
struct AutoStep {
    float at = 0;
    std::string id, arg;
    bool done = false;
};
std::vector<AutoStep> LoadAutorun(const std::string& shviDir) {
    std::vector<AutoStep> steps;
    std::vector<std::string> lines;
    ReadLines(shviDir + "trainer_autorun.txt", lines);
    for (const std::string& line : lines) {
        if (line.empty() || line[0] == '#') continue;
        AutoStep st;
        char id[96] = {}, arg[64] = {};
        if (std::sscanf(line.c_str(), "%f %95s %63s", &st.at, id, arg) >= 2) {
            st.id = id;
            st.arg = arg;
            steps.push_back(st);
        }
    }
    return steps;
}

// One autorun or command step: a feature id with an optional value, or a settings pseudo step. Logs what it did.
void RunStep(trainer::Trainer& t, const std::string& id, const std::string& arg, const char* when) {
    char b[320];
    if (id == "settings.experimental") {
        t.SetExperimental(arg != "off");
        t.Refresh();
        std::snprintf(b, sizeof(b), "trainer: %s experimental features %s", when, t.settings.allowExperimental ? "allowed" : "locked");
        shvi::api()->log(b);
        return;
    }
    if (id == "settings.pintask") { t.settings.pinTask = arg != "off"; return; }
    if (id == "settings.runblocked") {
        t.settings.runBlocked = arg != "off";
        t.Refresh();
        std::snprintf(b, sizeof(b), "trainer: %s blocked features %s", when, t.settings.runBlocked ? "allowed" : "off");
        shvi::api()->log(b);
        return;
    }
    trainer::Feature* f = t.Find(id);
    if (!f) {
        std::snprintf(b, sizeof(b), "trainer: %s %s: no such feature", when, id.c_str());
        shvi::api()->log(b);
        return;
    }
    if (f->kind == trainer::Kind::Toggle) f->on = arg != "off";
    else if ((f->kind == trainer::Kind::Int || f->kind == trainer::Kind::Choice) && !arg.empty()) f->i = std::atoi(arg.c_str());
    else if (f->kind == trainer::Kind::Float && !arg.empty()) f->f = static_cast<float>(std::atof(arg.c_str()));
    bool ok = t.Activate(*f);
    std::snprintf(b, sizeof(b), "trainer: %s %s %s -> %s%s%s", when, id.c_str(), arg.c_str(), ok ? "called" : "refused",
                  f->available ? "" : " missing ", f->available ? "" : f->missing.c_str());
    shvi::api()->log(b);
}

// "call NAME arg..." in a command file: one native by name, for read-backs while testing a feature. Arguments:
// ped / veh (the player's ped or vehicle, two cells), i:N, u:HEX, f:X, b:0|1. Logs the first two return cells.
void CallNative(trainer::Trainer& t, const std::string& line) {
    char name[96] = {};
    int used = 0;
    if (std::sscanf(line.c_str(), "call %95s%n", name, &used) < 1) return;
    const shvi_api* a = shvi::api();
    std::uint64_t hash = shvi_engine_hash(name);
    char b[320];
    if (!a->native_exists || !a->native_exists(hash)) {
        std::snprintf(b, sizeof(b), "trainer: call %s: not bound", name);
        a->log(b);
        return;
    }
    a->native_init(hash);
    const char* p = line.c_str() + used;
    for (char tok[64]; std::sscanf(p, "%63s%n", tok, &used) == 1; p += used) {
        std::string s = tok;
        const auto& c = t.Context();
        if (s == "ped" || s == "veh") {
            const trainer::Ref& r = s == "ped" ? c.ped : c.veh;
            a->native_push64(r.lo);
            a->native_push64(r.hi);
        } else if (s.rfind("i:", 0) == 0) a->native_push64(static_cast<std::uint64_t>(static_cast<std::int64_t>(std::atoll(s.c_str() + 2))));
        else if (s.rfind("u:", 0) == 0) a->native_push64(std::strtoull(s.c_str() + 2, nullptr, 16));
        else if (s.rfind("f:", 0) == 0) a->native_push64(shvi_f2u(static_cast<float>(std::atof(s.c_str() + 2))));
        else if (s.rfind("b:", 0) == 0) a->native_push64(std::atoi(s.c_str() + 2) ? 1 : 0);
    }
    const std::uint64_t* r = a->native_call();
    std::snprintf(b, sizeof(b), "trainer: call %s -> 0x%llX 0x%llX (as float %.3f, as int %d)", line.c_str() + 5, (unsigned long long)r[0],
                  (unsigned long long)r[1], shvi_u2f(r[0]), static_cast<int>(static_cast<std::int32_t>(r[0])));
    a->log(b);
}

// Commands for a test run: shvi\trainer_cmd.txt, one "<feature id> [on|off|number]" per line, read and deleted
// when it appears. "wait <ms>" pauses between lines; "call ..." calls a native (CallNative). Nothing happens while
// the file does not exist.
struct CommandFile {
    std::string path;
    std::vector<std::pair<std::string, std::string>> queue;
    std::uint32_t lastPoll = 0, resumeAt = 0;
    void Step(trainer::Trainer& t, std::uint32_t now) {
        if (queue.empty() && now - lastPoll > 500) {
            lastPoll = now;
            std::vector<std::string> lines;
            if (!ReadLines(path, lines)) return;
            for (std::string& line : lines) {
                while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
                if (line.empty() || line[0] == '#') continue;
                char id[96] = {}, arg[64] = {};
                if (line.rfind("call ", 0) == 0) queue.emplace_back("call", line);
                else if (std::sscanf(line.c_str(), "%95s %63s", id, arg) >= 1) queue.emplace_back(id, arg);
            }
            std::remove(path.c_str());
        }
        while (!queue.empty() && now >= resumeAt) {
            auto [id, arg] = queue.front();
            queue.erase(queue.begin());
            if (id == "wait") { resumeAt = now + static_cast<std::uint32_t>(std::atoi(arg.c_str())); return; }
            if (id == "call") { CallNative(t, arg); continue; }
            if (id.rfind("photos.", 0) == 0) { t.PhotoCommand(id.substr(7)); continue; }
            if (id == "menu.open") { t.menuOpenCmd_ = arg == "off" ? 0 : 1; continue; }
            if (id == "menu.theme") {
                const int v = std::atoi(arg.c_str());
                if (v >= 0 && v <= 3) t.settings.theme = v;
                continue;
            }
            RunStep(t, id, arg, "cmd");
        }
    }
};

// The picture of the selected vehicle or weapon (Item::image, from shvi\images\ on this PC), in a card left
// of the menu, so you see what Enter will spawn. Nothing when the item has no picture.
void DrawPreview(shvi::vi::EngineBackend& backend, const shvi::ui::Menu& menu, const shvi::ui::Style& st, float size) {
    using namespace shvi;
    const auto& items = menu.Current().Items();
    const int cur = menu.Cursor();
    if (cur < 0 || cur >= static_cast<int>(items.size())) return;
    const ui::Item& it = items[static_cast<std::size_t>(cur)];
    const std::string image = it.imageFn ? it.imageFn() : it.image;
    if (image.empty() || !backend.HasImage(image)) return;
    // a choice (an outfit list) is named by its value, under the row's label
    const bool choice = it.kind == ui::Item::Choice && it.ival && *it.ival >= 0 && *it.ival < static_cast<int>(it.options.size());
    const std::string name = choice ? it.options[static_cast<std::size_t>(*it.ival)] : it.label;
    const std::string detail = choice ? it.label : it.detail;
    const float k = size > 0.0f ? size : 1.0f;
    const float w = 0.19f * k, gap = 0.010f * k, pad = 0.006f * k;
    const float picH = (w - 2 * pad) * st.aspect * (9.0f / 16.0f);
    const float nameScale = 0.30f * k, makeScale = 0.22f * k;
    const float textH = (nameScale + (detail.empty() ? 0.0f : makeScale)) * st.textHeight;
    const float h = pad + picH + pad + textH + pad * 1.5f;
    const float x = std::max(0.005f, st.x - gap - w), y = st.y;
    const float r = (st.rounding > 0 ? st.rounding : 0.008f) * k;

    ui::DrawCmd bg;
    bg.kind = ui::DrawCmd::Rect;
    bg.x = x, bg.y = y, bg.w = w, bg.h = h;
    bg.radius = r;
    ui::DrawCmd shadow = bg;
    shadow.x += 0.003f * k;
    shadow.y += 0.006f * k;
    shadow.color = st.shadow;
    backend.Draw(shadow);
    bg.color = st.glass ? st.glassTop : st.background;
    bg.color2 = st.glass ? st.glassBottom : st.background;
    bg.gradient = bg.vertical = true;
    backend.Draw(bg);
    ui::DrawCmd edge = bg;
    edge.color = st.glass ? st.sunset1 : st.accent;
    edge.color2 = st.glass ? st.sunset3 : st.accent;
    edge.vertical = false;
    edge.thickness = 0.0012f;
    backend.Draw(edge);

    ui::DrawCmd pic;
    pic.kind = ui::DrawCmd::Image;
    pic.text = image;
    pic.x = x + pad, pic.y = y + pad, pic.w = w - 2 * pad, pic.h = picH;
    pic.color = {255, 255, 255, 255};
    pic.radius = r * 0.6f;
    pic.fit = 1;  // the whole picture, centred
    backend.Draw(pic);

    float ty = y + pad + picH + pad;
    ui::DrawCmd t;
    t.kind = ui::DrawCmd::Text;
    t.x = x + pad * 1.5f;
    if (!detail.empty()) {
        t.text = ui::FitText(ui::Tr(detail), w - 3 * pad, makeScale, st.font, st);
        t.y = ty, t.scale = makeScale, t.font = st.font, t.color = st.textDim;
        backend.Draw(t);
        ty += makeScale * st.textHeight;
    }
    t.text = ui::FitText(choice ? name : ui::Tr(name), w - 3 * pad, nameScale, ui::font::Bold, st);
    t.y = ty, t.scale = nameScale, t.font = ui::font::Bold, t.color = st.text;
    backend.Draw(t);
}

// Settings > Theme > Pride: the cat over the menu's top left. Pictures in shvi\images\icons\ (shipped with the
// installer, or the player's own):
//   cat_00.png, cat_01.png ...: the frames of a dancing cat, shown one after the other (90 ms each), standing on the menu;
//   else cat_open.png (+ cat_blink.png, cat_happy.png): one picture peeking over the edge, breathing, swaying and blinking.
// Without either there is no cat. front = false draws the cat (before the menu, which hides its cut-off edge); true the
// hearts rising beside it.
// The mascot of the theme: Pride the cat (cat_NN), Bone the puppy girl (dog_NN, 2026-12-10).
const char* g_mascot = "cat";
int CatFrames(shvi::vi::EngineBackend& backend) {
    static int counts[4] = {-1, -1, -1, -1};
    int& n = counts[g_mascot[0] == 'd' ? 1 : g_mascot[0] == 'y' ? 2 : g_mascot[0] == 'h' ? 3 : 0];
    if (n < 0) {
        n = 0;
        char rel[32];
        for (int i = 0; i < 100; ++i) {
            std::snprintf(rel, sizeof(rel), "icons/%s_%02d", g_mascot, i);
            if (!backend.HasImage(rel)) break;
            n = i + 1;
        }
    }
    return n;
}
// Bone theme: bones floating up around the menu, swaying and fading (icons/bone.png). Behind the menu.
void DrawBones(shvi::vi::EngineBackend& backend, const shvi::ui::Style& st, float size, std::uint32_t now) {
    if (!backend.HasImage("icons/bone")) return;
    const float k = size > 0.0f ? size : 1.0f;
    const float top = std::max(0.0f, st.y - 0.10f * k), bottom = std::min(1.0f, st.y + 0.80f * k);
    static constexpr float kLane[8] = {-0.075f, -0.040f, 0.10f, 0.42f, 0.78f, 1.02f, 1.05f, 0.60f};  // of the width
    static constexpr std::uint32_t kPeriod[8] = {9100, 11300, 12700, 10400, 13900, 9700, 12100, 14800};
    for (int i = 0; i < 8; ++i) {
        const float f = static_cast<float>((now + static_cast<std::uint32_t>(i) * 2711u) % kPeriod[i]) / static_cast<float>(kPeriod[i]);
        const float w = (0.030f + 0.010f * static_cast<float>(i % 3)) * k, h = w * st.aspect * (80.0f / 176.0f);
        shvi::ui::DrawCmd d;
        d.kind = shvi::ui::DrawCmd::Image;
        d.text = "icons/bone";
        d.fit = 0;
        d.w = w, d.h = h;
        d.x = st.x + st.width * kLane[i] + 0.010f * k * std::sin(f * 6.2832f * 1.5f + static_cast<float>(i));
        d.y = bottom - (bottom - top) * f;
        const float fade = std::min(1.0f, std::min(f, 1.0f - f) * 6.0f);
        d.color = {255, 255, 255, static_cast<std::uint8_t>(200.0f * fade)};
        backend.Draw(d);
    }
}
// Watch Dogs theme (2026-12-10): glitch shapes (icons/glitch_0..3, from the player's clip) drifting up around the menu,
// flickering now and then. Behind the menu.
void DrawGlitches(shvi::vi::EngineBackend& backend, const shvi::ui::Style& st, float size, std::uint32_t now) {
    if (!backend.HasImage("icons/glitch_0")) return;
    const float k = size > 0.0f ? size : 1.0f;
    const float top = std::max(0.0f, st.y - 0.10f * k), bottom = std::min(1.0f, st.y + 0.80f * k);
    static constexpr float kLane[6] = {-0.080f, -0.045f, 1.02f, 1.06f, 0.55f, -0.060f};  // of the width
    static constexpr std::uint32_t kPeriod[6] = {10300, 12900, 11700, 9400, 14100, 13300};
    for (int i = 0; i < 6; ++i) {
        const std::uint32_t tt = now + static_cast<std::uint32_t>(i) * 3301u;
        const float f = static_cast<float>(tt % kPeriod[i]) / static_cast<float>(kPeriod[i]);
        const float w = (0.020f + 0.008f * static_cast<float>(i % 3)) * k, h = w * st.aspect;
        char rel[24];
        std::snprintf(rel, sizeof(rel), "icons/glitch_%d", static_cast<int>((tt / kPeriod[i] + static_cast<std::uint32_t>(i)) % 4u));
        shvi::ui::DrawCmd d;
        d.kind = shvi::ui::DrawCmd::Image;
        d.text = rel;
        d.fit = 0;
        d.w = w, d.h = h;
        const bool jump = (tt / 90u) % 37u == 0u;  // a glitch: a quick sideways jump
        d.x = st.x + st.width * kLane[i] + (jump ? 0.006f * k : 0.0f);
        d.y = bottom - (bottom - top) * f;
        const float fade = std::min(1.0f, std::min(f, 1.0f - f) * 6.0f);
        const bool magenta = i % 2 == 1;
        d.color = magenta ? shvi::ui::Color{255, 90, 200, 0} : shvi::ui::Color{90, 230, 255, 0};
        d.color.a = static_cast<std::uint8_t>((jump ? 120.0f : 190.0f) * fade);
        backend.Draw(d);
    }
}
// Watch Dogs theme: the player's animated logo clip (icons/wd_00..) at the banner's right end, over the menu.
void DrawBannerLogo(shvi::vi::EngineBackend& backend, const shvi::ui::Style& st, std::uint32_t now) {
    static int frames = -1;
    if (frames < 0) {
        frames = 0;
        char rel[24];
        for (int i = 0; i < 100; ++i) {
            std::snprintf(rel, sizeof(rel), "icons/wd_%02d", i);
            if (!backend.HasImage(rel)) break;
            frames = i + 1;
        }
    }
    if (!frames) return;
    const float h = st.headerHeight * 0.92f, w = h / st.aspect;
    shvi::ui::DrawCmd d;
    d.kind = shvi::ui::DrawCmd::Image;
    d.fit = 0;
    d.color = {255, 255, 255, 255};
    d.x = st.x + st.width - w - st.padX * 0.6f, d.y = st.y + (st.headerHeight - h) * 0.5f, d.w = w, d.h = h;
    char rel[24];
    for (int i = 0; i < frames; ++i) {  // every frame asked for as an unseen dot, so none is missing when its turn comes
        std::snprintf(rel, sizeof(rel), "icons/wd_%02d", i);
        shvi::ui::DrawCmd dot = d;
        dot.text = rel;
        dot.w = dot.h = 0.0005f;
        dot.color = {255, 255, 255, 1};
        backend.Draw(dot);
    }
    std::snprintf(rel, sizeof(rel), "icons/wd_%02u", static_cast<unsigned>((now / 66u) % static_cast<unsigned>(frames)));
    d.text = rel;
    backend.Draw(d);
}
// 2026-12-10: the mascot is a cut-out (no card, no edge) sitting behind the menu's top left, its lower part hidden
// by the menu like a sticker peeking over it. The cat shows its head and paw; the Bone girl down to her lap.
float MascotH(float k) { return (g_mascot[0] == 'd' ? 0.155f : g_mascot[0] == 'y' ? 0.20f : g_mascot[0] == 'h' ? 0.19f : 0.15f) * k; }
// Yoru: head and fists; the hooded figure of Watch Dogs: ears, hood and glowing face
float MascotShown() { return g_mascot[0] == 'd' ? 0.70f : g_mascot[0] == 'y' ? 0.50f : g_mascot[0] == 'h' ? 0.72f : 0.84f; }
// The cat's height on screen at that menu size, 0 without a cat.
float CatHeight(shvi::vi::EngineBackend& backend, float size) {
    const float k = size > 0.0f ? size : 1.0f;
    if (CatFrames(backend)) return MascotH(k) * MascotShown() / 0.86f;  // the part above the menu (see DrawCat)
    return backend.HasImage("icons/cat_open") ? 0.205f * k * 0.86f : 0.0f;
}
void DrawCat(shvi::vi::EngineBackend& backend, const shvi::ui::Style& st, float size, std::uint32_t now, bool front) {
    using namespace shvi;
    const int frames = CatFrames(backend);
    if (!frames && !backend.HasImage("icons/cat_open")) return;
    const float k = size > 0.0f ? size : 1.0f;
    const float t = static_cast<float>(now % 1000000u) * 0.001f;  // seconds
    float x, y, w, h, heartX, heartY;
    ui::DrawCmd d;
    d.kind = ui::DrawCmd::Image;
    d.color = {255, 255, 255, 255};
    d.fit = 0;
    if (frames) {
        h = MascotH(k), w = h / st.aspect;
        x = st.x + st.width * 0.02f;
        if (g_mascot[0] == 'h') x = st.x + st.width * 0.80f - w;  // Watch Dogs: off to the right, not like the others
        y = std::max(0.004f, st.y - h * MascotShown());
        char rel[32];
        // 2026-12-10: a frame still loading drew nothing, so the mascot flickered for the first seconds of a game. Every
        // frame is asked for each tick as a dot no one sees (loaded, and kept loaded), and the first stays up until
        // all had time to load.
        static const char* warmFor = nullptr;
        static std::uint32_t warmSince = 0;
        if (warmFor != g_mascot) warmFor = g_mascot, warmSince = now;
        if (!front)
            for (int i = 0; i < frames; ++i) {
                ui::DrawCmd dot = d;
                std::snprintf(rel, sizeof(rel), "icons/%s_%02d", g_mascot, i);
                dot.text = rel;
                dot.x = x + w * 0.5f, dot.y = y + h * 0.5f, dot.w = 0.0005f, dot.h = 0.0005f;
                dot.color = {255, 255, 255, 1};
                backend.Draw(dot);
            }
        // the girl: the 30 frames she moves in, no pause; Yoru: every 2nd frame of 23.65/s
        const unsigned ms = g_mascot[0] == 'd' ? 110u : g_mascot[0] == 'y' ? 85u : g_mascot[0] == 'h' ? 80u : 100u;
        const unsigned frame = now - warmSince < 2500u ? 0u : static_cast<unsigned>((now / ms) % static_cast<unsigned>(frames));
        std::snprintf(rel, sizeof(rel), "icons/%s_%02u", g_mascot, frame);
        d.text = rel;
        heartX = x + w * 0.84f, heartY = y + h * 0.12f;
    } else {
        const float h0 = 0.205f * k, w0 = h0 * (298.0f / 308.0f) / st.aspect;
        const float breathe = std::sin(t * 2.4f);
        h = h0 * (1.0f + 0.025f * breathe), w = w0 * (1.0f - 0.015f * breathe);
        const float cycle = std::fmod(t, 11.0f);  // every 11 s it ducks behind the menu and peeks up again
        float duck = 0.0f;
        if (cycle > 9.6f) {
            duck = std::sin((cycle - 9.6f) / 1.4f * 3.14159f);
            duck *= duck;
        }
        const float baseX = st.x + st.width * 0.06f, bottom = st.y + h0 * 0.14f;
        x = baseX + std::sin(t * 0.9f) * 0.0035f * k - (w - w0) * 0.5f;
        y = bottom - h + duck * h0 * 0.55f + std::sin(t * 1.7f) * 0.0018f * k;
        const std::uint32_t blink = now % 4300u, mood = now % 13000u;
        d.text = "icons/cat_open";
        if (mood > 11200u && mood < 12600u && backend.HasImage("icons/cat_happy")) d.text = "icons/cat_happy";
        else if ((blink < 140u || (blink > 300u && blink < 420u && (now / 4300u) % 3u == 0u)) && backend.HasImage("icons/cat_blink"))
            d.text = "icons/cat_blink";
        heartX = baseX + w0 * 0.95f, heartY = bottom - h0 * 0.80f;
        if (duck > 0.05f) heartX = -1.0f;
    }
    if (!front) {  // behind the menu: it hides the mascot's lower part
        d.x = x, d.y = y, d.w = w, d.h = h;
        backend.Draw(d);
    }
    if (!front) return;
    // a heart every 2.4 s, rising 0.06 of the screen over 1.6 s and fading, pink and blue in turn
    const std::uint32_t period = 2400u, life = 1600u, phase = now % period;
    if (phase < life && heartX >= 0.0f) {
        const float f = static_cast<float>(phase) / static_cast<float>(life);
        ui::DrawCmd heart;
        heart.kind = ui::DrawCmd::Text;
        heart.text = "\xE2\x99\xA5";
        if (g_mascot[0] == 'd') {  // Bone: a little bone rises instead of a heart
            const float bw = 0.026f * k;
            heart.kind = ui::DrawCmd::Image;
            heart.text = "icons/bone";
            heart.fit = 0;
            heart.w = bw, heart.h = bw * st.aspect * (80.0f / 176.0f);
            heart.color = {255, 255, 255, static_cast<std::uint8_t>(255.0f * (1.0f - f))};
            heart.x = heartX + 0.006f * std::sin(f * 6.0f);
            heart.y = heartY - 0.06f * k * f;
            backend.Draw(heart);
            return;
        }
        heart.font = ui::font::Bold;
        heart.scale = (0.30f + 0.10f * f) * k;
        const bool pink = (now / period) % 2u == 0u;
        heart.color = pink ? ui::Color{245, 138, 176, 255} : ui::Color{110, 196, 248, 255};
        if (g_mascot[0] == 'y') heart.color = pink ? ui::Color{20, 20, 22, 255} : ui::Color{205, 30, 45, 255};  // Yoru: ink and red
        if (g_mascot[0] == 'h') heart.color = pink ? ui::Color{255, 0, 160, 255} : ui::Color{0, 220, 255, 255};  // Watch Dogs neon
        heart.color.a = static_cast<std::uint8_t>(255.0f * (1.0f - f));
        heart.x = heartX + 0.006f * std::sin(f * 6.0f);
        heart.y = heartY - 0.06f * k * f;
        backend.Draw(heart);
    }
}

void ScriptMain(void*) {
    using namespace shvi;
    trainer::Trainer t;
    // Vice Glass by default. SHVI_TRAINER_LOOK=vi gives GTA VI's own settings look, =zrox the Z-ROX banner
    // menu in purple, =classic the first look of the trainer.
    const char* lookEnv = std::getenv("SHVI_TRAINER_LOOK");
    const std::string look = lookEnv ? lookEnv : "";
    ui::Style style = ui::ViceGlassStyle("MaluX", "\xE2\x99\xA5");
    style.maxVisible = 14;
    if (look == "vi") style = ui::ViStyle();
    if (look == "zrox") style = ui::BannerStyle("FRO TRAINER", {157, 92, 255, 255}, {96, 40, 176, 255});
    if (look == "classic") {
        style = ui::Style{};
        style.maxVisible = 16;
    }
    const ui::Style listStyle = style;                       // the list menu: the main one
    const ui::Style prideStyle = look.empty() ? ui::PrideStyle("MaluX", "\xE2\x99\xA5") : style;  // Settings > Theme > Pride
    const ui::Style boneStyle = look.empty() ? ui::BoneStyle("MaluX", "\xE2\x99\xA5") : style;    // Settings > Theme > Bone
    ui::Style watchStyle = look.empty() ? ui::WatchDogsStyle("MaluX", "\xE2\x99\xA5") : style;    // Settings > Theme > Watch Dogs
    const ui::Style yoruStyle = look.empty() ? ui::YoruStyle("MaluX", "\xE2\x99\xA5") : style;    // Settings > Theme > Yoru
    watchStyle.maxVisible = style.maxVisible;
    int drawnTheme = -1;  // none yet: the saved theme is applied on the first frame (theme 0 was never applied, 2026-12-10)
    const ui::Style sidebarStyle = ui::SidebarStyle("MaluX");  // Settings > Experimental UI
    ui::Style drawn = style;  // `style` at the menu size of the settings
    float drawnSize = 1.0f;
    bool drawnSidebar = false;
    vi::EngineBackend backend;
    XPad xpad;
    ui::PadInput padInput;
    std::uint32_t lastPad = 0;

    // The shvi folder, from this plugin's own path (<game>\shvi\plugins\trainer.asi, or /data/shvi/ on
    // PS5). Not from the process exe: under a host such as VIctory that is the host's exe, not the game's.
    std::string shviDir;
    {
        char dir[1024] = {};
        shvi_mod_data_dir(dir, sizeof(dir));
        shviDir = dir;
    }
    // Optional model list for the spawner: shvi\trainer_models.txt, one model name or 0xHASH per line.
    {
        std::vector<std::string> lines, models;
        ReadLines(shviDir + "trainer_models.txt", lines);
        for (std::string& line : lines) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
            if (!line.empty()) models.push_back(line);
        }
        t.SetModelList(models);
        t.SetModelFile(shviDir + "trainer_models.txt");
        std::vector<std::string> looks;
        ReadLines(shviDir + "trainer_looks.txt", looks);
        t.SetLooks(looks, shviDir + "trainer_looks.txt");
        t.SetFavoritesFile(shviDir + "trainer_favorites.txt");
        t.SetFavOptionsFile(shviDir + "trainer_favourite_options.txt");
        t.SetShviDir(shviDir);
        t.SetSettingsFile(shviDir + "trainer_settings.txt");
        t.SetModsFile(shviDir + "trainer_mods.txt");
        g_input.SetExtraOpenKey(t.settings.menuKey);
#if defined(_WIN32)
        keyhide::g_extraKey.store(t.settings.menuKey, std::memory_order_relaxed);
#endif
        t.SetLangDir(shviDir + "lang\\");
        t.SetImageDir(shviDir + "images\\");
#if defined(_WIN32)
        if (photo::Start(api(), [](const char* s) { api()->log(s); }))
            t.SetPhotoTaker([](const std::string& path, float x, float y, float w, float h) { return photo::Take(path, x, y, w, h); },
                            [] { return photo::Poll(); }, [] { photo::Cancel(); });
        else
            api()->log("trainer: photo: no present callbacks in this core; preview pictures off");
#endif
        t.SetLanguage(t.Language());
    }

    // Chiev VI never goes online: no web code is built in; new versions come from the releases page.

    std::vector<AutoStep> autorun = LoadAutorun(shviDir);
    CommandFile commands;
    commands.path = shviDir + "trainer_cmd.txt";
    std::uint32_t worldSince = 0, lastStatusLog = 0;
    if (!autorun.empty()) {
        char b[96];
        std::snprintf(b, sizeof(b), "trainer: autorun with %zu step(s)", autorun.size());
        api()->log(b);
    }

    auto menu = std::make_unique<ui::Menu>("MaluX");
    std::uint32_t lastRefresh = 0;
    bool built = false, lastExperimental = t.settings.allowExperimental;
    int lastCars = t.CarsVersion();
    int lastUsable = -1, keyLog = 0;
    // The availability check (every native of every feature, ~0.2-0.6 ms) runs every 2 s while the game is still
    // binding natives and reading its vehicle list, then every 10 s once nothing has changed for 5 checks.
    int stableChecks = 0;
    // Frame cost of the menu, for shvi.log: the work of one loop (not the wait), every 60 s, 30 lines a session.
    std::uint64_t workUs = 0, workMaxUs = 0, workFrames = 0;
    std::uint32_t workSince = 0;
    int workLogs = 0;

    api()->log("trainer: started, F4 opens the menu");
#if defined(_WIN32)
    {
        char b[112];
        std::snprintf(b, sizeof(b), "trainer: keyboard: %d import(s) of GetAsyncKeyState answer for the menu's keys", keyhide::Install());
        api()->log(b);
    }
    int hostState = 0;
#endif
    for (;;) {
#if defined(_WIN32)
        if (hostState != 2 && hostState != -1) {  // the layer's GameInput: the game's pad and keys (host_input.hpp)
            hostState = hostinput::Setup();
            if (hostState == 2) {
                xpad.host = true;
                hostinput::g_keyHidden.store(&keyhide::HiddenNow);
                api()->log("trainer: controller: read from the layer's GameInput (Xbox, DualSense, DualShock 4); the game gets "
                           "no pad input while the menu has it");
            } else if (hostState == -1) {
                api()->log("trainer: controller: no layer GameInput found, reading XInput and Sony HID");
            }
        } else if (hostState == 2) {
            hostinput::SetupKeys();
        }
#endif
        // The host binds its native table once the game is ready; look again every two seconds and
        // rebuild the menu when what is usable changed.
        std::uint32_t now = NowMs();
        const auto frameStart = std::chrono::steady_clock::now();
        if (!built || now - lastRefresh > (stableChecks >= 5 ? 10000u : 2000u) || lastExperimental != t.settings.allowExperimental || lastCars != t.CarsVersion()) {
            lastRefresh = now;
            t.Refresh();
            int usable = 0;
            for (auto& f : t.Features()) usable += t.Usable(f) ? 1 : 0;
            stableChecks = built && usable == lastUsable && lastCars == t.CarsVersion() && t.CarsVersion() > 0 ? stableChecks + 1 : 0;
            if (!built || usable != lastUsable || lastExperimental != t.settings.allowExperimental || lastCars != t.CarsVersion()) {
                lastCars = t.CarsVersion();
                bool wasOpen = built && menu->IsOpen();
                std::vector<int> path = built ? menu->Path() : std::vector<int>{};
                const auto buildStart = std::chrono::steady_clock::now();
                menu = std::make_unique<ui::Menu>("MaluX");
                t.BuildMenu(*menu);
                {
                    char b[96];
                    std::snprintf(b, sizeof(b), "trainer: menu built in %lld ms",
                                  static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - buildStart).count()));
                    api()->log(b);
                }
                menu->RestorePath(path);
                menu->SetOpen(wasOpen);
                if (usable != lastUsable) t.LogAvailability();
                lastUsable = usable;
                lastExperimental = t.settings.allowExperimental;
                built = true;
            }
        }

        {  // no-clip input (Kerosene's keys): WASD, Space/E up, Ctrl/Q down, Shift x4, Alt x0.25; pad left stick, triggers
            float fwd = static_cast<float>(g_forward.load() - g_back.load()), side = 0, up = 0, mult = 1;
#ifdef _WIN32
            if (!(t.settings.typeSearch && menu->Searching())) {
                auto down = [](int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; };
                fwd = (down('W') ? 1.0f : 0.0f) - (down('S') ? 1.0f : 0.0f);
                side = (down('D') ? 1.0f : 0.0f) - (down('A') ? 1.0f : 0.0f);
                up = ((down(VK_SPACE) || down('E')) ? 1.0f : 0.0f) - ((down(VK_CONTROL) || down('Q')) ? 1.0f : 0.0f);
                mult = (down(VK_SHIFT) ? 4.0f : 1.0f) * (down(VK_MENU) ? 0.25f : 1.0f);
            }
            float lx = 0, ly = 0, lt = 0, rt = 0;
            if (xpad.Sticks(lx, ly, lt, rt)) {
                fwd += ly;
                side += lx;
                up += rt - lt;
            }
#endif
            auto clamp1 = [](float v) { return v < -1.0f ? -1.0f : (v > 1.0f ? 1.0f : v); };
            t.SetNoclipInput(clamp1(fwd), clamp1(side), clamp1(up), mult);
#ifdef _WIN32
            {  // flying car (WorldSmith): W / RT throttle, S / LT brake, Down / stick back climbs, Left / Right banks
                auto k = [](int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0 ? 1.0f : 0.0f; };
                const bool typing = t.settings.typeSearch && menu->Searching();
                const float th = typing ? 0 : std::max(k('W'), rt), br = typing ? 0 : std::max(k('S'), lt);
                const float pull = typing ? 0 : clamp1(k(VK_DOWN) - k(VK_UP) - ly), bank = typing ? 0 : clamp1(k(VK_RIGHT) - k(VK_LEFT) + lx);
                t.SetFlyCarInput(th, br, pull, bank);
            }
#endif
        }
        t.SetAspect(style.aspect);
        t.Tick();
        {
            static bool openBefore = false;  // the criminal profile rows show the game's levels each time the menu opens
            if (menu->IsOpen() && !openBefore) t.SyncProfiles();
            openBefore = menu->IsOpen();
        }
        backend.Mute(t.PhotoShowing());  // Settings > Take preview pictures: the camera is on the subject, the menu off the screen
        for (const std::string& rel : t.TakeNewPictures()) backend.Forget(rel);
        if (t.PhotoBatchRunning() && menu->IsOpen()) t.StopPhotoBatch(true);
        if (t.TakeMenuClose()) menu->SetOpen(false);
        if (const int o = t.TakeMenuOpenCmd(); o >= 0) menu->SetOpen(o == 1);
        for (const auto& d : t.Overlay()) backend.Draw(d);  // Visuals (Kerosene's ESP, radar, info), under the menu
        menu->SetDock(style.dock && style.rail && style.glass);  // the icon rail replaces the root list (off)
        menu->SetTabs(style.dock && style.glass);                // Num 7 / 9, LB / RB: the page's tabs

        if (!autorun.empty() && trainer::Valid(t.Context().ped)) {
            if (!worldSince) {
                worldSince = now;
                api()->log("trainer: autorun clock started (player ped exists)");
            }
            float secs = (now - worldSince) / 1000.0f;
            if (now - lastStatusLog > 10000) {
                lastStatusLog = now;
                api()->log(("trainer: status " + t.Status()).c_str());
            }
            for (auto& st : autorun) {
                if (st.done || secs < st.at) continue;
                st.done = true;
                char when[32];
                std::snprintf(when, sizeof(when), "autorun t=%.0fs", secs);
                RunStep(t, st.id, st.arg, when);
            }
        }
        if (trainer::Valid(t.Context().ped)) commands.Step(t, now);

        for (ui::Action a; (a = g_input.Pop()) != ui::Action::None;) {
            menu->Handle(a);
            if (keyLog < 60) {  // the first key actions of a session, so a run shows the menu works from the keyboard
                ++keyLog;
                static const char* const kNames[] = {"none", "open", "up", "down", "left", "right", "select", "back", "tab-", "tab+", "rail"};
                const auto& items = menu->Current().Items();
                int cur = menu->Cursor();
                char b[256];
                std::snprintf(b, sizeof(b), "trainer: key %s -> menu %s, page '%s', item %d of %zu '%s'", kNames[static_cast<int>(a)],
                              menu->IsOpen() ? "open" : "closed", menu->Current().Title().c_str(), cur, items.size(),
                              cur >= 0 && cur < static_cast<int>(items.size()) ? items[static_cast<std::size_t>(cur)].label.c_str() : "");
                api()->log(b);
            }
        }
        for (char ch; (ch = g_input.PopChar()) != 0;)
            if (menu->IsOpen() && t.settings.typeSearch) menu->Type(ch);
        // controller: RB + D-pad left opens, D-pad moves, A selects, B goes back, Y the main menu
        std::vector<ui::Action> padActions;
        const std::uint16_t padNow = xpad.Buttons(now);
        padInput.Update(padNow, NowMs(), menu->IsOpen(), padActions);
#if defined(_WIN32)
        t.Hotkeys([](int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }, padNow, menu->IsOpen(),
                  t.settings.typeSearch && menu->Searching());  // favourites run from their own keys
#else
        t.Hotkeys(nullptr, padNow, menu->IsOpen(), false);
#endif
        if (padInput.AnyHeld()) lastPad = NowMs();
#if defined(_WIN32)
        if (const int sony = xpad.sony.TakeFound())
            api()->log(sony == 2 ? "trainer: PS5 DualSense found: it drives the menu" : "trainer: PS4 DualShock 4 found: it drives the menu");
#endif
        for (ui::Action a : padActions) menu->Handle(a);
        const bool typing = t.settings.typeSearch && menu->Searching();
        g_input.SetTyping(typing);
#if defined(_WIN32)
        // Settings > Keyboard: 0 the game gets every key, 1 the menu's keys stay in the menu, 2 the whole keyboard does
        keyhide::g_mode.store(t.settings.keyboard == 0 ? 0 : !menu->IsOpen() ? 1 : t.settings.keyboard == 1 ? 2 : 3,
                              std::memory_order_relaxed);
#endif
        if (menu->IsOpen()) vi::DisableMenuControls();
        // while the menu is driven by keys typed into a search, or by the controller, those buttons stay off the player
        const bool padDriving = menu->IsOpen() && lastPad && NowMs() - lastPad < 3000;
#if defined(_WIN32)
        // The game's pad (with the layer's keyboard stand-ins: WASD the left stick, Enter A...) while the menu is open:
        // at rest, or with "Keep driving" only its buttons off; in no-clip only the camera stick is left.
        hostinput::g_padGate.store(menu->IsOpen() ? (t.settings.pad == 1 ? 1 : (t.settings.keyboard == 0 && !padDriving) ? 0 : 2)
                                   : t.NoclipOn() ? 3
                                                  : 0,
                                   std::memory_order_relaxed);
#endif
        if (typing || t.NoclipOn() || (padDriving && t.settings.pad == 0)) vi::DisableTypingControls();  // no-clip: WASD must not walk or drive
        else if (padDriving) vi::DisablePadControls();  // Settings > Controller: Keep driving

        if (t.settings.sidebarUi != drawnSidebar || t.settings.theme != drawnTheme) {  // Settings > Experimental UI, Theme
            drawnSidebar = t.settings.sidebarUi;
            drawnTheme = t.settings.theme;
            style = drawnSidebar ? sidebarStyle
                    : drawnTheme == 1 ? prideStyle
                    : drawnTheme == 2 ? boneStyle
                    : drawnTheme == 3 ? yoruStyle
                                      : watchStyle;
            // Watch Dogs: the player's hooded figure (hood_NN, animated from her picture) off to the right
            g_mascot = drawnTheme == 2 ? "dog" : drawnTheme == 3 ? "yoru" : drawnTheme == 0 ? "hood" : "cat";
            drawnSize = -1.0f;
        }
        const bool pride = look.empty();  // Pride and Bone: the theme's pills, dark text on the light pills
        if (const std::string hello = t.StartupText(); !hello.empty()) {  // "Chiev VI is running: press F4", above the status pill
            ui::DrawCmd bg, d;
            d.kind = ui::DrawCmd::Text;
            d.text = hello;
            d.scale = 0.30f;
            d.font = ui::font::Bold;
            d.color = pride ? style.text : ui::Color{255, 255, 255, 255};
            const float padX = 0.008f, h = 0.032f;
            bg.kind = ui::DrawCmd::Rect;
            bg.x = 0.008f;
            bg.y = 1.0f - 0.026f - 0.008f - h - 0.006f;
            bg.w = ui::TextWidth(d.text, d.scale, d.font, style) + 2 * padX;
            bg.h = h;
            bg.color = {196, 80, 128, 235};
            if (pride) {  // 2026-12-10: the theme's banner colours (as the menu's top), its white title text
                bg.color = style.sunset1;
                bg.color2 = style.sunset3;
                bg.gradient = true;
                bg.vertical = false;
                d.color = style.title;
            }
            bg.radius = h * 0.5f;
            d.x = bg.x + padX;
            d.y = bg.y + (h - d.scale * style.textHeight) * 0.5f;
            backend.Draw(bg);
            backend.Draw(d);
        }
        if ((t.settings.showStatus || t.HasNotice()) && !t.Status().empty() && !(t.settings.cleanMode && !menu->IsOpen())) {  // a small pill at the bottom left, under the minimap
            ui::DrawCmd bg, d;
            d.kind = ui::DrawCmd::Text;
            d.text = t.Status();
            d.scale = 0.25f;
            d.font = ui::font::Bold;
            d.color = pride ? style.text : ui::Color{235, 235, 240, 255};
            const float padX = 0.006f, h = 0.026f;
            bg.kind = ui::DrawCmd::Rect;
            bg.x = 0.008f;
            bg.y = 1.0f - h - 0.008f;  // the top left has the layer's FPS line
            bg.w = ui::TextWidth(d.text, d.scale, d.font, style) + 2 * padX;
            bg.h = h;
            bg.color = {0, 0, 0, 170};
            d.x = bg.x + padX;
            d.y = bg.y + (h - d.scale * style.textHeight) * 0.5f;
            if (style.glass) {  // a smoked-glass pill with a sunset edge
                bg.color = style.glassTop;
                bg.color2 = style.glassBottom;
                bg.gradient = bg.vertical = true;
                bg.radius = h * 0.5f;
                ui::DrawCmd edge = bg;
                edge.color = style.sunset1;
                edge.color2 = style.sunset3;
                edge.vertical = false;
                edge.thickness = 0.0011f;
                backend.Draw(bg);
                backend.Draw(edge);
                backend.Draw(d);
            } else {
                ui::DrawCmd edge = bg;
                edge.w = 0.0018f;
                edge.color = style.accent;
                backend.Draw(bg);
                backend.Draw(edge);
                backend.Draw(d);
            }
        }
        if (!t.Speedo().empty()) {  // Vehicle > Speedometer: a larger pill at the bottom right
            ui::DrawCmd bg, d;
            d.kind = ui::DrawCmd::Text;
            d.text = t.Speedo();
            d.scale = 0.45f;
            d.font = ui::font::Bold;
            d.color = pride ? style.text : ui::Color{245, 245, 250, 255};
            const float padX = 0.010f, h = 0.045f;
            bg.kind = ui::DrawCmd::Rect;
            bg.w = ui::TextWidth(d.text, d.scale, d.font, style) + 2 * padX;
            bg.h = h;
            bg.x = 1.0f - bg.w - 0.012f;
            bg.y = 1.0f - h - 0.012f;
            bg.color = style.glass ? style.glassTop : ui::Color{0, 0, 0, 170};
            if (style.glass) {
                bg.color2 = style.glassBottom;
                bg.gradient = bg.vertical = true;
            }
            bg.radius = h * 0.5f;
            ui::DrawCmd edge = bg;
            edge.color = style.glass ? style.sunset1 : style.accent;
            edge.color2 = style.glass ? style.sunset3 : style.accent;
            edge.gradient = style.glass;
            edge.vertical = false;
            edge.thickness = 0.0011f;
            d.x = bg.x + padX;
            d.y = bg.y + (h - d.scale * style.textHeight) * 0.5f;
            backend.Draw(bg);
            backend.Draw(edge);
            backend.Draw(d);
        }
        if (t.settings.menuSize != drawnSize) {  // Settings > Menu size
            drawnSize = t.settings.menuSize;
            ui::Style base = style;
            // Pride: room above the menu for the cat (it was cut by the screen's top, 2026-12-10), and only the rows
            // that still fit under it
            const bool catRoom = !drawnSidebar && look.empty() && CatHeight(backend, drawnSize) > 0.0f;
            if (catRoom) base.y = std::max(base.y, CatHeight(backend, drawnSize) * 0.86f + 0.012f);
            drawn = ui::Scaled(base, drawnSize);
            if (catRoom) {
                const float fixed = drawn.headerHeight + drawn.accentHeight + drawn.subHeight + drawn.footerHeight + drawn.barHeight * drawnSize +
                                    drawn.itemHeight;
                const int fit = static_cast<int>((0.975f - drawn.y - fixed) / drawn.itemHeight);
                drawn.maxVisible = std::clamp(fit, 4, drawn.maxVisible);
            }
        }
        const bool cat = menu->IsOpen() && !drawnSidebar && look.empty();
        if (cat && drawnTheme == 2) DrawBones(backend, drawn, drawnSize, NowMs());
        if (cat && drawnTheme == 0) DrawGlitches(backend, drawn, drawnSize, NowMs());
        if (cat) DrawCat(backend, drawn, drawnSize, NowMs(), false);  // behind the menu: it peeks over the top edge
        ui::Submit(backend, menu->Layout(drawn));
        if (cat) DrawCat(backend, drawn, drawnSize, NowMs(), true);   // its hearts over the menu
        if (cat && drawnTheme == 0) DrawBannerLogo(backend, drawn, NowMs());
        {  // Experimental UI: the mouse (the host frees the pointer and draws it while the menu asks for it)
            const bool wantMouse = drawnSidebar && menu->IsOpen();
            static bool hadMouse = false;
            if (wantMouse || hadMouse) {
                const vi::Pointer mp = vi::Mouse(wantMouse);
                if (wantMouse && mp.valid) menu->Pointer(mp.x, mp.y, mp.left, mp.right, mp.wheel);
                hadMouse = wantMouse;
            }
        }
        if (menu->IsOpen() && !drawnSidebar) DrawPreview(backend, *menu, drawn, drawnSize);
        {
            const auto us = static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - frameStart).count());
            workUs += us;
            workMaxUs = us > workMaxUs ? us : workMaxUs;
            ++workFrames;
            if (!workSince) workSince = now;
            if (now - workSince > 60000 && workLogs < 30) {
                char b[160];
                std::snprintf(b, sizeof(b), "trainer: menu work per frame %llu us on average, %llu us at most (%llu frames, menu %s)",
                              static_cast<unsigned long long>(workUs / workFrames), static_cast<unsigned long long>(workMaxUs),
                              static_cast<unsigned long long>(workFrames), menu->IsOpen() ? "open" : "closed");
                api()->log(b);
                ++workLogs;
                workUs = workMaxUs = workFrames = 0;
                workSince = now;
            }
        }
        wait(0);
    }
}

}  // namespace

extern "C" SHVI_PLUGIN_EXPORT void shvi_plugin_unload() {
#if defined(_WIN32)
    hostinput::Restore();  // the layer's reading methods point into this module
    photo::Stop(shvi::api());  // the present callback is in this module too
#endif
    if (SonyPad* p = SonyPad::g_sony) p->Stop();
}

extern "C" SHVI_PLUGIN_EXPORT int shvi_plugin_load(const shvi_api* a) {
    if (!shvi_api_compatible(a)) return SHVI_E_ABI_MISMATCH;
    shvi::api() = a;
    int rc = a->keyboard_register(&OnKey, &g_input);
    if (rc != SHVI_OK) return rc;
    return a->script_register(SHVI_THIS_MODULE, ScriptMain, nullptr);
}
