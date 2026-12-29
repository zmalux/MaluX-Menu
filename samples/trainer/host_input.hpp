// The game's input as the compatibility layer hands it over (Windows only).
//
// larp, VODKA and LarpCity Neo give the title its pad and keyboard through their own gameinput.dll: the title calls
// GameInputCreate (gameinput.dll, ordinal 1) and reads IGameInputReading objects. Every host pad lands there,
// joined into one gamepad: an Xbox pad over XInput, a DualSense or DualShock 4 over SDL3 or the layer's own HID
// reader, and the keyboard's stand-in presses (Enter = A, arrows = D-pad, WASD = left stick...).
//
// Two things are done with it:
//  - Gate: while the menu is open, the readings the title gets say the pad is at rest (or, with "Keep driving",
//    that no button is down) and hold no menu keys (or no keys). The layer's own F10 menu does the same. This works
//    whatever the pad is and however the layer reads it, where DISABLE_CONTROL_ACTION left the character walking.
//  - Pad: the joined gamepad, read through the original methods, for the menu. A DualSense then drives the menu
//    the way it drives the game, with no DS4Windows or Steam Input.
//
// The reading methods are the layer's: their v-table slots are pointed at the functions here (slot numbers from
// the public GameInput v0 interface, the layout the title uses). Nothing is changed in the title.
#pragma once
#if defined(_WIN32)
#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <cwchar>

namespace hostinput {

struct GiPad {  // GameInputGamepadState
    std::uint32_t buttons;
    float lt, rt, lx, ly, rx, ry;
};
struct GiKey {  // GameInputKeyState
    std::uint32_t scanCode, codePoint;
    std::uint8_t virtualKey;
    bool isDeadKey;
};
static_assert(sizeof(GiPad) == 28 && sizeof(GiKey) == 12);

namespace gi {  // GameInputGamepadButtons
inline constexpr std::uint32_t Menu = 0x1, View = 0x2, A = 0x4, B = 0x8, X = 0x10, Y = 0x20, Up = 0x40, Down = 0x80,
                               Left = 0x100, Right = 0x200, LB = 0x400, RB = 0x800;
inline constexpr std::uint32_t KindKeyboard = 0x10, KindGamepad = 0x40000;
}  // namespace gi

using CreateFn = HRESULT(__stdcall*)(void** out);
using CurrentReadingFn = HRESULT(__stdcall*)(void* input, std::uint32_t kind, void* device, void** out);
using ReleaseFn = std::uint32_t(__stdcall*)(void* obj);
using KeyCountFn = std::uint32_t(__stdcall*)(void* reading);
using KeyStateFn = std::uint32_t(__stdcall*)(void* reading, std::uint32_t count, GiKey* out);
using PadStateFn = bool(__stdcall*)(void* reading, GiPad* out);

// IGameInput: 0 QueryInterface, 1 AddRef, 2 Release, 3 GetCurrentTimestamp, 4 GetCurrentReading.
// IGameInputReading: 2 Release, 14 GetKeyCount, 15 GetKeyState, 22 GetGamepadState.
inline constexpr int kCurrentReading = 4, kRelease = 2, kKeyCount = 14, kKeyState = 15, kPadState = 22;

// 0 the title's pad as it is, 1 no buttons (sticks and triggers still drive), 2 the pad at rest, 3 only the right
// stick (the camera) left.
inline std::atomic<int> g_padGate{0};
// The menu's window has the mouse (2026-12-22): the layer makes the triggers, RB and R3 out of the mouse's buttons and can
// make the right stick out of its motion, whatever g_padGate lets through. The stick rests, and so do the triggers and
// buttons while a mouse button is down and a moment after.
inline std::atomic<bool> g_mouseGate{false};
inline std::atomic<unsigned long long> g_mouseHeld{0};  // GetTickCount64 when a mouse button was last seen down
inline bool MouseHeld() {
    for (const int vk : {VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_XBUTTON1, VK_XBUTTON2})
        if (GetAsyncKeyState(vk) & 0x8000) return true;
    return false;
}
inline void GateMouse(GiPad& p, bool held) {
    p.rx = p.ry = 0;
    if (held) p.lt = p.rt = 0, p.buttons = 0;
}
// Asks whether the title may see a key (virtual-key code) now: nullptr lets every key through.
inline std::atomic<bool (*)(int)> g_keyHidden{nullptr};

inline PadStateFn g_padOrig = nullptr;
inline KeyStateFn g_keyStateOrig = nullptr;
inline KeyCountFn g_keyCountOrig = nullptr;
inline void* g_input = nullptr;
inline CurrentReadingFn g_current = nullptr;

inline bool __stdcall PadDetour(void* reading, GiPad* out) {
    const bool ok = g_padOrig(reading, out);
    if (ok && out) {
        const int gate = g_padGate.load(std::memory_order_relaxed);
        if (gate == 2) *out = GiPad{};
        else if (gate == 1) out->buttons = 0;
        else if (gate == 3) *out = GiPad{0, 0, 0, 0, 0, out->rx, out->ry};
        if (g_mouseGate.load(std::memory_order_relaxed)) {
            const unsigned long long now = GetTickCount64();
            if (MouseHeld()) g_mouseHeld.store(now, std::memory_order_relaxed);
            GateMouse(*out, now - g_mouseHeld.load(std::memory_order_relaxed) < 150);
        }
    }
    return ok;
}
// The keys the title may see, packed to the front; returns how many.
inline std::uint32_t __stdcall KeyStateDetour(void* reading, std::uint32_t count, GiKey* out) {
    std::uint32_t n = g_keyStateOrig(reading, count, out);
    bool (*hidden)(int) = g_keyHidden.load(std::memory_order_relaxed);
    if (!hidden || !out) return n;
    std::uint32_t kept = 0;
    for (std::uint32_t i = 0; i < n; ++i)
        if (!hidden(out[i].virtualKey)) out[kept++] = out[i];
    return kept;
}
// The count of the keys the title may see, so a title that sizes its reading by it gets the same keys.
inline std::uint32_t __stdcall KeyCountDetour(void* reading) {
    const std::uint32_t n = g_keyCountOrig(reading);
    bool (*hidden)(int) = g_keyHidden.load(std::memory_order_relaxed);
    if (!hidden || n == 0 || !g_keyStateOrig) return n;
    GiKey keys[64];
    const std::uint32_t got = g_keyStateOrig(reading, n < 64 ? n : 64, keys);
    std::uint32_t kept = 0;
    for (std::uint32_t i = 0; i < got; ++i) kept += hidden(keys[i].virtualKey) ? 0 : 1;
    return kept + (n > got ? n - got : 0);
}

inline bool IsImageName(const wchar_t* name) {
    return _wcsnicmp(name, L"larp-image-", 11) == 0 || _wcsnicmp(name, L"darner-image-", 13) == 0 ||
           _wcsicmp(name, L"game_scarlett_master.exe") == 0;
}
// The title as mapped: the layer's prepared copy (larp-image-*.dll), or the process exe when the game runs itself.
inline HMODULE TitleModule() {
    HMODULE found = nullptr;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
    if (snap == INVALID_HANDLE_VALUE) return nullptr;
    MODULEENTRY32W me{sizeof(me)};
    for (BOOL ok = Module32FirstW(snap, &me); ok && !found; ok = Module32NextW(snap, &me))
        if (IsImageName(me.szModule)) found = me.hModule;
    CloseHandle(snap);
    return found;
}
inline CreateFn BoundGameInputCreate(HMODULE title);
inline CreateFn SlotCreate(HMODULE title);
// A hosted start (RecodeX, VODKA: victory_on_title_mapped) maps the title itself, so it is in no module list
// (2026-12-10: "no layer GameInput found" and the pad reached the game with the menu open). Then: the image in
// memory that is large like the title and imports gameinput.dll's GameInputCreate.
inline HMODULE ScanForTitle() {
    MEMORY_BASIC_INFORMATION mbi{};
    std::uint8_t* p = nullptr;
    while (VirtualQuery(p, &mbi, sizeof(mbi)) == sizeof(mbi)) {
        auto* base = static_cast<std::uint8_t*>(mbi.BaseAddress);
        if (mbi.State == MEM_COMMIT && mbi.BaseAddress == mbi.AllocationBase && !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) {
            bool big = false;
            __try {
                auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
                if (dos->e_magic == IMAGE_DOS_SIGNATURE && dos->e_lfanew > 0 && dos->e_lfanew < 0x1000) {
                    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
                    big = nt->Signature == IMAGE_NT_SIGNATURE && nt->OptionalHeader.SizeOfImage >= (32u << 20);
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                big = false;
            }
            if (big && SlotCreate(reinterpret_cast<HMODULE>(base))) return reinterpret_cast<HMODULE>(base);
        }
        std::uint8_t* next = base + mbi.RegionSize;
        if (next <= p) break;
        p = next;
    }
    return nullptr;
}
// The address the title's import of gameinput.dll's GameInputCreate (ordinal 1) was bound to.
inline CreateFn BoundGameInputCreate(HMODULE title) {
    auto* base = reinterpret_cast<std::uint8_t*>(title);
    __try {
        auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE) return nullptr;
        auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
        const IMAGE_DATA_DIRECTORY& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
        if (!dir.VirtualAddress) return nullptr;
        for (auto* d = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress); d->Name; ++d) {
            if (_stricmp(reinterpret_cast<const char*>(base + d->Name), "gameinput.dll") != 0) continue;
            auto* names = reinterpret_cast<IMAGE_THUNK_DATA64*>(base + (d->OriginalFirstThunk ? d->OriginalFirstThunk : d->FirstThunk));
            auto* slots = reinterpret_cast<IMAGE_THUNK_DATA64*>(base + d->FirstThunk);
            for (int i = 0; names[i].u1.AddressOfData; ++i) {
                const std::uint64_t v = names[i].u1.Ordinal;
                bool match = false;
                if (IMAGE_SNAP_BY_ORDINAL64(v)) match = IMAGE_ORDINAL64(v) == 1;
                else if (d->OriginalFirstThunk)
                    match = std::strcmp(reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(base + v)->Name, "GameInputCreate") == 0;
                if (match) return reinterpret_cast<CreateFn>(slots[i].u1.Function);
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return nullptr;
}

// The layer's prepared copy of the title has an empty import directory (larp-loader prepare.rs: it binds the slots
// itself), so the slot is found in the exe on disk: <game>\shvi\plugins\trainer.asi -> <game>\game_scarlett_master.exe.
inline std::uint32_t RvaToOffset(const IMAGE_NT_HEADERS64* nt, std::uint32_t rva) {
    const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
    for (int i = 0; i < nt->FileHeader.NumberOfSections; ++i)
        if (rva >= sec[i].VirtualAddress && rva < sec[i].VirtualAddress + (std::max)(sec[i].Misc.VirtualSize, sec[i].SizeOfRawData))
            return rva - sec[i].VirtualAddress + sec[i].PointerToRawData;
    return 0;
}
inline std::uint32_t SlotRvaInFile(const std::uint8_t* f, std::uint64_t size) {
    __try {
        auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(f);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE || static_cast<std::uint64_t>(dos->e_lfanew) + 0x200 > size) return 0;
        auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(f + dos->e_lfanew);
        const IMAGE_DATA_DIRECTORY& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
        const std::uint32_t at = dir.VirtualAddress ? RvaToOffset(nt, dir.VirtualAddress) : 0;
        if (!at) return 0;
        for (auto* d = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(f + at); d->Name; ++d) {
            const std::uint32_t name = RvaToOffset(nt, d->Name);
            if (!name || _stricmp(reinterpret_cast<const char*>(f + name), "gameinput.dll") != 0) continue;
            const std::uint32_t th = RvaToOffset(nt, d->OriginalFirstThunk ? d->OriginalFirstThunk : d->FirstThunk);
            if (!th) return 0;
            auto* names = reinterpret_cast<const IMAGE_THUNK_DATA64*>(f + th);
            for (int i = 0; names[i].u1.AddressOfData; ++i) {
                const std::uint64_t v = names[i].u1.Ordinal;
                bool match = false;
                if (IMAGE_SNAP_BY_ORDINAL64(v)) match = IMAGE_ORDINAL64(v) == 1;
                else if (const std::uint32_t o = RvaToOffset(nt, static_cast<std::uint32_t>(v)))
                    match = std::strcmp(reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(f + o)->Name, "GameInputCreate") == 0;
                if (match) return d->FirstThunk + static_cast<std::uint32_t>(i) * 8u;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return 0;
}
inline std::uint32_t DiskSlotRva() {
    static std::uint32_t rva = ~0u;
    if (rva != ~0u) return rva;
    rva = 0;
    HMODULE self = nullptr;
    wchar_t path[MAX_PATH * 2] = {};
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&DiskSlotRva), &self) ||
        !GetModuleFileNameW(self, path, MAX_PATH * 2))
        return rva;
    for (int up = 0; up < 3; ++up)
        if (wchar_t* cut = std::wcsrchr(path, L'\\')) *cut = 0;
    if (std::wcslen(path) + 32 >= MAX_PATH * 2) return rva;
    std::wcscat(path, L"\\game_scarlett_master.exe");
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) return rva;
    LARGE_INTEGER size{};
    GetFileSizeEx(file, &size);
    if (HANDLE map = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr)) {
        if (auto* view = static_cast<const std::uint8_t*>(MapViewOfFile(map, FILE_MAP_READ, 0, 0, 0))) {
            rva = SlotRvaInFile(view, static_cast<std::uint64_t>(size.QuadPart));
            UnmapViewOfFile(view);
        }
        CloseHandle(map);
    }
    CloseHandle(file);
    return rva;
}
// GameInputCreate as the layer bound it into the mapped title: from the title's own imports, else from the slot the
// exe on disk names (a non-null address outside the title).
inline CreateFn SlotCreate(HMODULE title) {
    if (!title) return nullptr;
    if (CreateFn c = BoundGameInputCreate(title)) return c;
    const std::uint32_t rva = DiskSlotRva();
    if (!rva) return nullptr;
    auto* base = reinterpret_cast<std::uint8_t*>(title);
    __try {
        auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
        if (rva + 8u > nt->OptionalHeader.SizeOfImage) return nullptr;
        auto* fn = *reinterpret_cast<std::uint8_t**>(base + rva);
        if (!fn || (fn >= base && fn < base + nt->OptionalHeader.SizeOfImage)) return nullptr;
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(fn, &mbi, sizeof(mbi)) != sizeof(mbi) || mbi.State != MEM_COMMIT ||
            !(mbi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)))
            return nullptr;
        return reinterpret_cast<CreateFn>(fn);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return nullptr;
}

struct Patched {
    void** slot;
    void* original;
};
inline Patched g_patched[8];
inline int g_patchedCount = 0;
inline bool WriteSlot(void** slot, void* value) {
    DWORD old = 0;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old)) return false;
    InterlockedExchangePointer(slot, value);
    VirtualProtect(slot, sizeof(void*), old, &old);
    return true;
}
// Points a v-table slot here; `original` gets what was there. False when the slot was already ours (a second
// reading sharing the v-table) or could not be written.
inline bool PatchSlot(void** slot, void* detour, void** original) {
    if (*slot == detour || g_patchedCount >= 8) return false;
    void* was = *slot;
    *original = was;  // before the slot points at the detour, which calls it
    if (!WriteSlot(slot, detour)) return false;
    g_patched[g_patchedCount++] = {slot, was};
    return true;
}
// Puts the layer's methods back (the plugin is being unloaded: the detours go with it).
inline void Restore() {
    g_padGate.store(0);
    g_mouseGate.store(false);
    g_keyHidden.store(nullptr);
    while (g_patchedCount > 0) {
        const Patched& p = g_patched[--g_patchedCount];
        WriteSlot(p.slot, p.original);
    }
}

inline void SetupKeys();
// The state of the setup, for the log: 0 not tried, 1 waiting for a reading, 2 on, -1 no gameinput import.
inline int g_state = 0;

// Finds the layer's GameInput and points the reading methods here. Call once per frame until it returns 2 or -1:
// the pad's first reading comes with the first poll after the title starts.
inline int Setup() {
    if (g_state == 2 || g_state == -1) return g_state;
    if (!g_input) {
        HMODULE title = TitleModule();
        CreateFn create = SlotCreate(title);
        if (!create && (title = ScanForTitle()) != nullptr) create = SlotCreate(title);
        if (!create) return g_state = -1;
        void* input = nullptr;
        if (create(&input) < 0 || !input) return g_state = -1;
        g_input = input;
        g_current = reinterpret_cast<CurrentReadingFn>((*reinterpret_cast<void***>(input))[kCurrentReading]);
    }
    g_state = 1;
    if (!g_padOrig) {
        void* reading = nullptr;
        if (g_current(g_input, gi::KindGamepad, nullptr, &reading) >= 0 && reading) {
            void** vt = *reinterpret_cast<void***>(reading);
            PatchSlot(&vt[kPadState], reinterpret_cast<void*>(&PadDetour), reinterpret_cast<void**>(&g_padOrig));
            reinterpret_cast<ReleaseFn>(vt[kRelease])(reading);
        }
    }
    SetupKeys();
    if (g_padOrig) g_state = 2;  // the keyboard's reading may come later (SetupKeys); the gate needs the pad's
    return g_state;
}
// The keyboard's methods, once a key reading exists (none until a key is pressed on some layers).
inline void SetupKeys() {
    if (g_keyStateOrig || !g_input) return;
    void* reading = nullptr;
    if (g_current(g_input, gi::KindKeyboard, nullptr, &reading) < 0 || !reading) return;
    void** vt = *reinterpret_cast<void***>(reading);
    if (PatchSlot(&vt[kKeyState], reinterpret_cast<void*>(&KeyStateDetour), reinterpret_cast<void**>(&g_keyStateOrig)))
        PatchSlot(&vt[kKeyCount], reinterpret_cast<void*>(&KeyCountDetour), reinterpret_cast<void**>(&g_keyCountOrig));
    reinterpret_cast<ReleaseFn>(vt[kRelease])(reading);
}

// The joined gamepad as the layer sees it (before the gate). False when there is none yet.
inline bool ReadPad(GiPad& out) {
    out = GiPad{};
    if (!g_padOrig || !g_current) return false;
    void* reading = nullptr;
    if (g_current(g_input, gi::KindGamepad, nullptr, &reading) < 0 || !reading) return false;
    void** vt = *reinterpret_cast<void***>(reading);
    const bool ok = g_padOrig(reading, &out);
    reinterpret_cast<ReleaseFn>(vt[kRelease])(reading);
    return ok;
}

// GameInput's buttons in XInput's bit layout (shvi::ui::pad), the left stick as the D-pad when asked.
inline std::uint16_t XButtons(const GiPad& p, bool stickAsDpad) {
    std::uint16_t b = 0;
    if (p.buttons & gi::Up) b |= 0x0001;
    if (p.buttons & gi::Down) b |= 0x0002;
    if (p.buttons & gi::Left) b |= 0x0004;
    if (p.buttons & gi::Right) b |= 0x0008;
    if (p.buttons & gi::LB) b |= 0x0100;
    if (p.buttons & gi::RB) b |= 0x0200;
    if (p.buttons & gi::A) b |= 0x1000;
    if (p.buttons & gi::B) b |= 0x2000;
    if (p.buttons & gi::X) b |= 0x4000;
    if (p.buttons & gi::Y) b |= 0x8000;
    if (stickAsDpad) {
        if (p.ly > 0.6f) b |= 0x0001;
        if (p.ly < -0.6f) b |= 0x0002;
        if (p.lx < -0.6f) b |= 0x0004;
        if (p.lx > 0.6f) b |= 0x0008;
    }
    return b;
}

}  // namespace hostinput
#endif
