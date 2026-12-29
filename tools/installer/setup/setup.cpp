// Chiev VI setup: one .exe for people who have never installed a mod. It carries the Chiev VI files inside it. The
// user points it at two things: the game folder, and larp (its larp.exe, or the larp folder: the release's Larp\
// with bin\larp.exe, or a source build with target\release\larp.exe). It then puts:
//   <game>\shvi\...                       the menu (plugins\trainer.asi), languages, native table, the core's copy
//   <larp.exe folder>\mods\shvi_core.dll  the core. larp loads every DLL in <larp root>\mods, <exe dir>\mods and
//                                         %LOCALAPPDATA%\larp\mods (the first file of a name wins), so a copy already
//                                         in one of the others is replaced by the new one too.
// It goes online for one thing only, when the user presses "Check for updates": it asks GitHub for the latest
// release of zmalux/MaluX-Menu and, if that is newer and the user says yes, downloads its MaluX-Menu.exe,
// checks the SHA-256 published with the release, puts it in place of this program and starts it. Nothing about
// the PC is sent, and nothing runs in the background. The menu and the core in the game never go online.
//
// Without arguments (or with only --updated, after an update) it opens a window. For tests it also runs without one:
//   MaluX-Menu.exe --action install|uninstall|check --game DIR --larp EXE_OR_DIR [--localappdata DIR] [--log FILE] [--force]
//   MaluX-Menu.exe --action update-check              (asks GitHub for the latest version)
//   MaluX-Menu.exe --action update-fetch --out FILE   (downloads the latest Setup.exe and checks its SHA-256)
// (exit code 0 when everything is fine, 1 otherwise).
#ifndef UNICODE
#define UNICODE
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <tlhelp32.h>
#include <winhttp.h>
#include <bcrypt.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <cwctype>
#include <string>
#include <vector>

#include "payload_ids.h"

namespace {

constexpr wchar_t kExeName[] = L"game_scarlett_master.exe";
constexpr wchar_t kTitle[] = L"MaluX Menu " CHIEV_VERSION_W L" installer";
constexpr wchar_t kLarpFile[] = L"chiev-larp.txt";  // in <game>\shvi: the larp.exe picked, for Check and Uninstall

// ------------------------------------------------------------------ text helpers
std::wstring Widen(const std::string& s) {
    if (s.empty()) return {};
    UINT cp = CP_UTF8;
    int n = MultiByteToWideChar(cp, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) { cp = CP_ACP; n = MultiByteToWideChar(cp, 0, s.data(), static_cast<int>(s.size()), nullptr, 0); }
    std::wstring w(static_cast<std::size_t>(std::max(n, 0)), L'\0');
    if (n > 0) MultiByteToWideChar(cp, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}
std::string Narrow(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<std::size_t>(std::max(n, 0)), '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}
std::wstring Lower(std::wstring s) {
    for (wchar_t& c : s) c = static_cast<wchar_t>(std::towlower(c));
    return s;
}
bool EndsWith(const std::wstring& s, const std::wstring& tail) {
    return s.size() >= tail.size() && Lower(s.substr(s.size() - tail.size())) == Lower(tail);
}
std::wstring Join(const std::wstring& a, const std::wstring& b) {
    if (a.empty()) return b;
    return (a.back() == L'\\' || a.back() == L'/') ? a + b : a + L"\\" + b;
}
std::wstring Parent(const std::wstring& p) {
    const auto i = p.find_last_of(L"\\/");
    return i == std::wstring::npos ? std::wstring() : p.substr(0, i);
}
std::wstring Leaf(const std::wstring& p) {
    const auto i = p.find_last_of(L"\\/");
    return i == std::wstring::npos ? p : p.substr(i + 1);
}
// A path the way people actually write it: BOM, quotes, spaces, several lines, a trailing slash.
std::wstring CleanDir(std::wstring s) {
    if (!s.empty() && s[0] == 0xFEFF) s.erase(0, 1);
    const std::size_t start = s.find_first_not_of(L"\r\n");
    if (start == std::wstring::npos) return {};
    s = s.substr(start);
    s = s.substr(0, s.find_first_of(L"\r\n"));
    auto trim = [](std::wstring& t, const wchar_t* chars) {
        const auto a = t.find_first_not_of(chars);
        if (a == std::wstring::npos) { t.clear(); return; }
        t = t.substr(a, t.find_last_not_of(chars) - a + 1);
    };
    trim(s, L" \t");
    trim(s, L"\"");
    trim(s, L" \t");
    while (s.size() > 3 && (s.back() == L'\\' || s.back() == L'/')) s.pop_back();
    return s;
}

// ------------------------------------------------------------------ file helpers
bool IsFile(const std::wstring& p) {
    const DWORD a = GetFileAttributesW(p.c_str());
    return !p.empty() && a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}
bool IsDir(const std::wstring& p) {
    const DWORD a = GetFileAttributesW(p.c_str());
    return !p.empty() && a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}
bool IsGameDir(const std::wstring& d) { return !d.empty() && IsFile(Join(d, kExeName)); }
bool MakeDirs(const std::wstring& d) {
    if (d.empty() || IsDir(d)) return true;
    const int r = SHCreateDirectoryExW(nullptr, d.c_str(), nullptr);
    return r == ERROR_SUCCESS || r == ERROR_ALREADY_EXISTS || r == ERROR_FILE_EXISTS;
}
bool ReadAll(const std::wstring& p, std::string& out, long long limit = 64ll << 20) {
    HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    bool ok = GetFileSizeEx(h, &size) && size.QuadPart < limit;
    if (ok) {
        out.resize(static_cast<std::size_t>(size.QuadPart));
        DWORD got = 0;
        ok = out.empty() || (ReadFile(h, out.data(), static_cast<DWORD>(out.size()), &got, nullptr) && got == out.size());
    }
    CloseHandle(h);
    return ok;
}
DWORD WriteInPlace(const std::wstring& p, const void* data, std::size_t size, DWORD disposition) {
    HANDLE h = CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, disposition, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return GetLastError();
    DWORD put = 0;
    BOOL ok = size == 0 || WriteFile(h, data, static_cast<DWORD>(size), &put, nullptr);
    if (ok) ok = SetEndOfFile(h);
    const DWORD err = ok && put == size ? 0 : (GetLastError() ? GetLastError() : ERROR_WRITE_FAULT);
    CloseHandle(h);
    return err;
}
// Whether this user may delete (so also replace by rename) an existing file. Some game folders let users
// write and overwrite files but not delete or rename them.
bool CanDelete(const std::wstring& p) {
    HANDLE h = CreateFileW(p.c_str(), DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    CloseHandle(h);
    return true;
}
// A new file is written straight away. An existing one is replaced through a temporary file, so a failed write
// never leaves half a DLL behind, where the folder allows renames; elsewhere it is overwritten in place.
// Returns the Windows error.
DWORD WriteAll(const std::wstring& p, const void* data, std::size_t size) {
    if (!MakeDirs(Parent(p))) return GetLastError() ? GetLastError() : ERROR_PATH_NOT_FOUND;
    const std::wstring tmp = p + L".chiev-new";
    DeleteFileW(tmp.c_str());  // a leftover of an older installer, where it can go
    if (!IsFile(p)) return WriteInPlace(p, data, size, CREATE_NEW);
    if (!CanDelete(p)) return WriteInPlace(p, data, size, OPEN_EXISTING);
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return GetLastError();
    DWORD put = 0;
    const BOOL ok = size == 0 || WriteFile(h, data, static_cast<DWORD>(size), &put, nullptr);
    DWORD err = ok && put == size ? 0 : (GetLastError() ? GetLastError() : ERROR_WRITE_FAULT);
    CloseHandle(h);
    if (!err && !MoveFileExW(tmp.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) err = GetLastError();
    if (err) DeleteFileW(tmp.c_str());
    return err;
}
DWORD WriteText(const std::wstring& p, const std::wstring& text) {
    const std::string s = Narrow(text) + "\r\n";
    return WriteAll(p, s.data(), s.size());
}
std::wstring ReadDirFile(const std::wstring& f) {
    std::string bytes;
    if (!IsFile(f) || !ReadAll(f, bytes)) return {};
    if (bytes.size() >= 3 && static_cast<unsigned char>(bytes[0]) == 0xEF && static_cast<unsigned char>(bytes[1]) == 0xBB &&
        static_cast<unsigned char>(bytes[2]) == 0xBF)
        bytes.erase(0, 3);
    return CleanDir(Widen(bytes));
}
std::vector<std::wstring> SubDirs(const std::wstring& d) {
    std::vector<std::wstring> out;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileExW(Join(d, L"*").c_str(), FindExInfoBasic, &fd, FindExSearchLimitToDirectories, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) continue;
        const std::wstring n = fd.cFileName;
        if (n == L"." || n == L"..") continue;
        out.push_back(Join(d, n));
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return out;
}
std::wstring Env(const wchar_t* name) {
    wchar_t buf[2048];
    const DWORD n = GetEnvironmentVariableW(name, buf, static_cast<DWORD>(std::size(buf)));
    return n && n < std::size(buf) ? std::wstring(buf, n) : std::wstring();
}
std::wstring KnownFolder(REFKNOWNFOLDERID id) {
    PWSTR p = nullptr;
    std::wstring out;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p)) && p) out = p;
    CoTaskMemFree(p);
    return out;
}
bool RegValueSet(HKEY root, const wchar_t* key, const wchar_t* name) {
    DWORD size = 0;
    return RegGetValueW(root, key, name, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | RRF_NOEXPAND, nullptr, nullptr, &size) == ERROR_SUCCESS &&
           size > sizeof(wchar_t);
}
std::wstring ErrorText(DWORD e) {
    wchar_t* msg = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, e, 0,
                   reinterpret_cast<LPWSTR>(&msg), 0, nullptr);
    std::wstring s = msg ? msg : L"error " + std::to_wstring(e);
    LocalFree(msg);
    while (!s.empty() && (s.back() == L'\n' || s.back() == L'\r' || s.back() == L' ' || s.back() == L'.')) s.pop_back();
    return s;
}

// ------------------------------------------------------------------ larp and the layers built on it
// Three layers run the title and load Chiev VI's core from a mods folder, the same way (every .dll in the folder is
// loaded before the title is mapped as larp-image-<hash>.dll):
//   larp (larpcity/larp) 1.1.8+   larp.exe; mods in <root>\mods, <exe dir>\mods, %LOCALAPPDATA%\larp\mods
//   VODKA (skuza-oss/vodka)       vodka.exe, started by vodka-launcher.exe; mods in <exe dir>\mods only (and
//                                 LARP_MODS_DIR, which its launcher clears)
//   Tequila (built on VODKA)      tequila.exe, started by tequila-launcher.exe; mods as VODKA, loaded once the title
//                                 is mapped; its native version (native\tequila-native.exe) reads the same folder
//   LarpCity Neo (larpcity-neo)   LarpNeo\bin\larp.exe, started by LarpNeo\LarpNeo.exe; mods in <root>\mods,
//                                 <exe dir>\mods, %LOCALAPPDATA%\larp-neo\mods
enum class HostKind { Larp, Vodka, Neo };
const wchar_t* HostName(HostKind k) {
    return k == HostKind::Vodka ? L"VODKA" : k == HostKind::Neo ? L"LarpCity Neo" : L"larp";
}
// The same, by the names of the builds made from VODKA.
std::wstring HostName(HostKind k, const std::wstring& exe) {
    const std::wstring leaf = Lower(Leaf(exe));
    if (leaf.rfind(L"tequila", 0) == 0) return L"Tequila";
    if (leaf.rfind(L"recodex", 0) == 0) return L"RecodeX";
    return HostName(k);
}
// A wide (UTF-16) copy of an ASCII string, to find wide literals in an exe (C++ hosts keep L"..." strings).
std::string WideBytes(const char* s) {
    std::string w;
    for (; *s; ++s) { w += *s; w += '\0'; }
    return w;
}
bool HasText(const std::string& bytes, const char* s) {
    return bytes.find(s) != std::string::npos || bytes.find(WideBytes(s)) != std::string::npos;
}
// The layer's exe from what the user picked: the exe itself (a launcher is taken to the exe it starts), or a folder
// holding it: larp's release Larp\ -> bin\larp.exe, a source build -> target\release\larp.exe, VODKA's folder ->
// vodka.exe, LarpCity Neo's LarpNeo\ -> bin\larp.exe.
std::wstring ResolveLarp(const std::wstring& picked) {
    std::wstring p = CleanDir(picked);
    if (p.empty()) return {};
    if (IsFile(p)) {
        if (!EndsWith(p, L".exe")) return {};
        const std::wstring leaf = Lower(Leaf(p));
        if (leaf == L"vodka-launcher.exe" && IsFile(Join(Parent(p), L"vodka.exe"))) return Join(Parent(p), L"vodka.exe");
        // RecodeX (2026-12-10): VODKA renamed, RecodeX-Launcher.exe starting RecodeX.exe
        if (leaf == L"recodex-launcher.exe" && IsFile(Join(Parent(p), L"RecodeX.exe"))) return Join(Parent(p), L"RecodeX.exe");
        if (leaf == L"tequila-launcher.exe" && IsFile(Join(Parent(p), L"tequila.exe"))) return Join(Parent(p), L"tequila.exe");
        // Tequila's native version, native\tequila-native.exe (or its own copy native\tequila.exe): the mods are the classic one's
        if (Lower(Leaf(Parent(p))) == L"native" && leaf.rfind(L"tequila", 0) == 0 && IsFile(Join(Parent(Parent(p)), L"tequila.exe")))
            return Join(Parent(Parent(p)), L"tequila.exe");
        if (leaf == L"larpneo.exe" && IsFile(Join(Parent(p), L"bin\\larp.exe"))) return Join(Parent(p), L"bin\\larp.exe");
        return p;
    }
    // The native folder uses the same mods directory as the classic host.
    if (Lower(Leaf(p)) == L"native" && IsFile(Join(Parent(p), L"tequila.exe")) &&
        (IsFile(Join(p, L"tequila-native.exe")) || IsFile(Join(p, L"tequila.exe"))))
        return Join(Parent(p), L"tequila.exe");
    for (const wchar_t* rel : {L"larp.exe", L"bin\\larp.exe", L"vodka.exe", L"bin\\vodka.exe", L"target\\release\\larp.exe",
                               L"target\\release\\vodka.exe", L"release\\larp.exe", L"Larp\\bin\\larp.exe", L"LarpNeo\\bin\\larp.exe",
                               L"larp\\target\\release\\larp.exe", L"vodka-win64\\vodka.exe", L"RecodeX.exe", L"tequila.exe", L"tequila-win64\\tequila.exe"})
        if (IsFile(Join(p, rel))) return Join(p, rel);
    // 2026-12-11 (VODKA v0.5.4, LarpCity Neo Test 6): the zips are often extracted into a folder of their own name
    // (vodka-win64-v0.5.4\vodka-win64\, larpcity-neo-t6-windows-nvidia-FULL\LarpNeo\), so look up to two folders
    // down, as Neo Test 6's own launcher does for the game, and one up (a pick of LarpNeo\bin\mods or vodka\mods).
    const std::wstring up = Parent(p);
    if (!up.empty() && Lower(Leaf(p)) == L"mods") {
        const std::wstring r = ResolveLarp(up);
        if (!r.empty()) return r;
    }
    std::vector<std::wstring> level{p};
    for (int depth = 0; depth < 2; ++depth) {
        std::vector<std::wstring> next;
        for (const std::wstring& dir : level) {
            WIN32_FIND_DATAW fd{};
            HANDLE h = FindFirstFileW(Join(dir, L"*").c_str(), &fd);
            if (h == INVALID_HANDLE_VALUE) continue;
            do {
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == L'.') continue;
                const std::wstring sub = Join(dir, fd.cFileName);
                for (const wchar_t* rel : {L"vodka.exe", L"RecodeX.exe", L"tequila.exe", L"bin\\larp.exe", L"larp.exe"})
                    if (IsFile(Join(sub, rel))) { FindClose(h); return Join(sub, rel); }
                if (next.size() < 64) next.push_back(sub);
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        level.swap(next);
    }
    return {};
}
// Which layer an exe is: VODKA by its name (vodka.exe) or its own variable LARP_MODS_DIR with the VODKA name in it,
// LarpCity Neo by its own folder names (larp-neo, LarpNeo) in the exe, else larp.
HostKind HostOfBytes(const std::wstring& exe, const std::string& bytes) {
    const std::wstring leaf = Lower(Leaf(exe));
    if (leaf.rfind(L"vodka", 0) == 0 || leaf.rfind(L"recodex", 0) == 0 || leaf.rfind(L"tequila", 0) == 0) return HostKind::Vodka;
    if (HasText(bytes, "LARP_MODS_DIR") && HasText(bytes, "VODKA")) return HostKind::Vodka;
    if (HasText(bytes, "larp-neo") || HasText(bytes, "LarpCity Neo")) return HostKind::Neo;
    if (Lower(Leaf(Parent(Parent(exe)))) == L"larpneo") return HostKind::Neo;
    return HostKind::Larp;
}
// larp 1.1.8 and newer (and VODKA and LarpCity Neo) have the built-in mods\ loader; the name of its switch-off
// variable is in the exe (as a narrow string in the Rust builds, a wide one in Neo's C++).
enum class LarpKind { Missing, NoLoader, Ok };
struct LarpInfo {
    LarpKind state = LarpKind::Missing;
    HostKind kind = HostKind::Larp;
};
LarpInfo InspectLarp(const std::wstring& exe) {
    // The exe is read once per path and size (the window asks again on every key press in the path box).
    static std::wstring lastPath;
    static ULONGLONG lastSize = ~0ull;
    static LarpInfo last;
    LarpInfo info;
    if (!IsFile(exe)) return info;
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    ULONGLONG size = 0;
    if (GetFileAttributesExW(exe.c_str(), GetFileExInfoStandard, &fa))
        size = (ULONGLONG(fa.nFileSizeHigh) << 32) | fa.nFileSizeLow;
    if (Lower(exe) == Lower(lastPath) && size == lastSize) return last;
    std::string bytes;
    if (!ReadAll(exe, bytes, 1ll << 30)) return info;
    info.kind = HostOfBytes(exe, bytes);
    info.state = HasText(bytes, "LARP_NO_MODS") ? LarpKind::Ok : LarpKind::NoLoader;
    lastPath = exe;
    lastSize = size;
    last = info;
    return info;
}
LarpKind CheckLarp(const std::wstring& exe) { return InspectLarp(exe).state; }
HostKind HostOf(const std::wstring& exe) { return InspectLarp(exe).kind; }

// ------------------------------------------------------------------ what Chiev VI needs from the PC and the game
// Chiev VI is built with the C++ runtime inside it (no Visual C++ redistributable to install). Its core needs
// Direct3D 12, DXGI and the D3D shader compiler (d3dcompiler_47.dll), all part of Windows 10 and 11. The game must
// be the build its native table and signatures are for: build 1794606036, the Xbox Series 1.0.2.1 exe, whose PE
// header date stamp is 0x6AF783D4.
constexpr std::uint32_t kGameStamp = 0x6AF783D4u;
constexpr wchar_t kGameBuild[] = L"Xbox build 1.0.2.1";
bool PeStamp(const std::wstring& exe, std::uint32_t* stamp) {
    HANDLE h = CreateFileW(exe.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    unsigned char hdr[4096] = {};
    DWORD got = 0;
    const bool read = ReadFile(h, hdr, sizeof(hdr), &got, nullptr) && got >= 0x40;
    CloseHandle(h);
    if (!read || hdr[0] != 'M' || hdr[1] != 'Z') return false;
    std::uint32_t pe = 0;
    std::memcpy(&pe, hdr + 0x3C, 4);
    if (pe + 12 > got || std::memcmp(hdr + pe, "PE\0\0", 4) != 0) return false;
    std::memcpy(stamp, hdr + pe + 8, 4);
    return true;
}
enum class GameKind { Missing, Unreadable, Other, Ok };
GameKind CheckGame(const std::wstring& dir, std::uint32_t* stamp) {
    if (!IsGameDir(dir)) return GameKind::Missing;
    if (!PeStamp(Join(dir, kExeName), stamp)) return GameKind::Unreadable;
    return *stamp == kGameStamp ? GameKind::Ok : GameKind::Other;
}
DWORD WindowsBuild(DWORD* major) {
    using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
    OSVERSIONINFOW v{sizeof(v)};
    if (auto fn = reinterpret_cast<RtlGetVersionFn>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion"))) fn(&v);
    *major = v.dwMajorVersion;
    return v.dwBuildNumber;
}
std::wstring Hex8(std::uint32_t v) {
    wchar_t b[16];
    swprintf_s(b, L"%08X", v);
    return b;
}

// ------------------------------------------------------------------ the files inside this program
struct PayloadFile {
    int id;
    const wchar_t* rel;  // under <game>\shvi
};
constexpr PayloadFile kPayload[] = {
    {IDR_SHVI_CORE, L"shvi_core.dll"},
    {IDR_TRAINER, L"plugins\\trainer.asi"},
    {IDR_CRASH, L"shvi_crash.exe"},  // the core starts it for crash reports (shvi\\crashes)
    {IDR_NATIVES, L"natives\\1794606036.json"},
#ifdef IDR_LANG_AR
    {IDR_LANG_AR, L"lang\\ar.txt"},
    {IDR_LANG_ES, L"lang\\es.txt"},
    {IDR_LANG_FR, L"lang\\fr.txt"},
    {IDR_LANG_PT, L"lang\\pt.txt"},
    {IDR_LANG_ZH, L"lang\\zh.txt"},
#endif
};
// Modmee Character Editor and VISE: under the folder of larp.exe (VISE is loaded by larp through its xinput1_4.dll,
// Modmee is a VISE plugin). keep: the player's own settings, not replaced when there.
struct AddonFile {
    const wchar_t* rel;
    bool keep;
};
constexpr AddonFile kModmee[] = {
    {L"xinput1_4.dll", false},
    {L"vise_core.dll", false},
    {L"vise.ini", true},
    {L"vise-bundle.json", false},
    {L"profiles\\1.0.2.1.json", false},
    {L"profiles\\natives.1.0.2.1.json", false},
    {L"LICENSE-VISE.txt", false},
    {L"plugins\\modmee.asi", false},  // Modmee 0.20+ (before: lucia_mandy.asi, which modmee.asi switches off itself)
    {L"plugins\\modmee_core\\modmee_core.dll", false},
    {L"plugins\\modmee_people.txt", true},
    {L"plugins\\modmee_src_shape.txt", false},
    {L"plugins\\modmee_controls_default.txt", true},
    {L"plugins\\modmee_controls_default_072b3ff4.txt", true},
    {L"plugins\\Modmee-LICENSE.txt", false},
    {L"plugins\\Modmee-NOTICE.md", false},
    {L"plugins\\Modmee-NOTICE-Z-ROX.md", false},
};
#ifdef CHIEV_HAS_MODMEE
constexpr bool kHasModmee = true;
#else
constexpr bool kHasModmee = false;
#endif
bool Resource(int id, const void** data, std::size_t* size) {
    HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(id), MAKEINTRESOURCEW(10) /* RT_RCDATA */);
    if (!r) return false;
    HGLOBAL g = LoadResource(nullptr, r);
    if (!g) return false;
    *data = LockResource(g);
    *size = SizeofResource(nullptr, r);
    return *data != nullptr && *size > 0;
}

// The menu's pictures, when this installer has them (IDR_IMAGES, pack_images.py): written under `dir`. The number written,
// 0 without pictures, -1 when the pack is damaged.
// remove: delete the pack's pictures under `dir` instead (Uninstall); the number deleted.
int UnpackImages(const std::wstring& dir, bool remove = false) {
    const void* data = nullptr;
    std::size_t size = 0;
    if (!Resource(IDR_IMAGES, &data, &size)) return 0;
    const auto* p = static_cast<const unsigned char*>(data);
    const unsigned char* end = p + size;
    auto u16 = [&](std::uint32_t* v) { if (end - p < 2) return false; *v = p[0] | (p[1] << 8); p += 2; return true; };
    auto u32 = [&](std::uint32_t* v) {
        if (end - p < 4) return false;
        *v = p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
        p += 4;
        return true;
    };
    if (size < 12 || std::memcmp(p, "CHIVIMG1", 8) != 0) return -1;
    p += 8;
    std::uint32_t count = 0;
    if (!u32(&count)) return -1;
    // the cat's frames are counted from cat_00 up: an older install's extra frames would join the dance
    for (int i = 0; i < 100 && !remove; ++i) {
        wchar_t rel[32];
        swprintf_s(rel, L"icons\\cat_%02d.png", i);
        DeleteFileW(Join(dir, rel).c_str());
        swprintf_s(rel, L"icons\\dog_%02d.png", i);  // the Bone theme's card, the same way
        DeleteFileW(Join(dir, rel).c_str());
    }
    int put = 0;
    for (std::uint32_t i = 0; i < count; ++i) {
        std::uint32_t nameLen = 0, len = 0;
        if (!u16(&nameLen) || static_cast<std::size_t>(end - p) < nameLen) return -1;
        std::string name(reinterpret_cast<const char*>(p), nameLen);
        p += nameLen;
        if (!u32(&len) || static_cast<std::size_t>(end - p) < len) return -1;
        const unsigned char* bytes = p;
        p += len;
        if (name.empty() || name.find("..") != std::string::npos || name.find(':') != std::string::npos || name[0] == '/' ||
            name[0] == '\\')
            continue;
        const int n = MultiByteToWideChar(CP_UTF8, 0, name.c_str(), static_cast<int>(name.size()), nullptr, 0);
        std::wstring rel(static_cast<std::size_t>(n), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, name.c_str(), static_cast<int>(name.size()), rel.data(), n);
        for (wchar_t& c : rel) if (c == L'/') c = L'\\';
        if (remove) put += DeleteFileW(Join(dir, rel).c_str()) ? 1 : 0;
        else if (WriteAll(Join(dir, rel), bytes, len) == 0) ++put;
    }
    return put;
}

// ------------------------------------------------------------------ updates (only when the user asks)
constexpr wchar_t kLatestUrl[] = L"https://api.github.com/repos/zmalux/MaluX-Menu/releases/latest";
// 2026-12-11: the repository was renamed from chiev-vi to MaluX-Menu; downloads from either name are accepted.
constexpr char kDownloadPrefix[] = "https://github.com/zmalux/MaluX-Menu/releases/download/";
constexpr char kOldDownloadPrefix[] = "https://github.com/zmalux/chiev-vi/releases/download/";
constexpr char kSetupAsset[] = "MaluX-Menu.exe";

// An HTTPS GET (redirects followed: GitHub sends downloads on to its file host). The HTTP status, 0 when it failed.
int HttpsGet(const std::wstring& url, std::string& body, std::size_t limit, std::wstring* err) {
    body.clear();
    URL_COMPONENTS uc{sizeof(uc)};
    wchar_t host[256] = {}, path[2048] = {};
    uc.lpszHostName = host;
    uc.dwHostNameLength = static_cast<DWORD>(std::size(host));
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = static_cast<DWORD>(std::size(path));
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc) || uc.nScheme != INTERNET_SCHEME_HTTPS) { *err = L"not an https address"; return 0; }
    HINTERNET s = WinHttpOpen(L"MaluX-Menu/" CHIEV_VERSION_W, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                              WINHTTP_NO_PROXY_BYPASS, 0);
    if (!s) s = WinHttpOpen(L"MaluX-Menu/" CHIEV_VERSION_W, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    HINTERNET c = s ? WinHttpConnect(s, host, uc.nPort, 0) : nullptr;
    HINTERNET r = c ? WinHttpOpenRequest(c, L"GET", path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE) : nullptr;
    int status = 0;
    if (r && WinHttpSendRequest(r, L"Accept: application/vnd.github+json, application/octet-stream\r\n", static_cast<DWORD>(-1), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(r, nullptr)) {
        DWORD code = 0, size = sizeof(code);
        WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &code, &size, WINHTTP_NO_HEADER_INDEX);
        status = static_cast<int>(code);
        for (;;) {
            DWORD avail = 0;
            if (!WinHttpQueryDataAvailable(r, &avail)) { status = 0; break; }
            if (!avail) break;
            if (body.size() + avail > limit) { *err = L"the answer is too large"; status = 0; break; }
            const std::size_t at = body.size();
            body.resize(at + avail);
            DWORD got = 0;
            if (!WinHttpReadData(r, body.data() + at, avail, &got)) { status = 0; break; }
            body.resize(at + got);
        }
    }
    if (!status && err->empty()) {
        const DWORD e = GetLastError();
        *err = e ? L"no connection to " + std::wstring(host) + L" (" + std::to_wstring(e) + L")" : L"no answer from " + std::wstring(host);
    }
    if (r) WinHttpCloseHandle(r);
    if (c) WinHttpCloseHandle(c);
    if (s) WinHttpCloseHandle(s);
    return status;
}

// The string value of the first "key" at or after `from` in a JSON text (escapes decoded; \u only for ASCII).
// npos in *at when there is none.
std::string JsonString(const std::string& json, const char* key, std::size_t from, std::size_t* at = nullptr) {
    const std::string k = std::string("\"") + key + "\"";
    for (std::size_t p = json.find(k, from); p != std::string::npos; p = json.find(k, p + 1)) {
        std::size_t i = p + k.size();
        while (i < json.size() && (json[i] == ' ' || json[i] == '\t' || json[i] == '\r' || json[i] == '\n')) ++i;
        if (i >= json.size() || json[i] != ':') continue;
        ++i;
        while (i < json.size() && (json[i] == ' ' || json[i] == '\t' || json[i] == '\r' || json[i] == '\n')) ++i;
        if (i >= json.size() || json[i] != '"') continue;
        std::string out;
        for (++i; i < json.size() && json[i] != '"'; ++i) {
            if (json[i] != '\\' || i + 1 >= json.size()) { out += json[i]; continue; }
            const char e = json[++i];
            if (e == 'n') out += '\n';
            else if (e == 't') out += '\t';
            else if (e == 'r') out += '\r';
            else if (e == 'u' && i + 4 < json.size()) {
                const unsigned v = std::strtoul(json.substr(i + 1, 4).c_str(), nullptr, 16);
                out += v < 0x80 ? static_cast<char>(v) : '?';
                i += 4;
            } else out += e;
        }
        if (at) *at = p;
        return out;
    }
    if (at) *at = std::string::npos;
    return {};
}
bool IsHex(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
std::string UpperHex(std::string s) {
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}
// The SHA-256 the release notes give for a file: "`MaluX-Menu.exe`: `B746...`". Empty when there is none.
std::string NotesHash(const std::string& notes, const char* file) {
    for (std::size_t p = notes.find(file); p != std::string::npos; p = notes.find(file, p + 1)) {
        std::size_t i = p + std::strlen(file);
        while (i < notes.size() && std::strchr("`*: \t", notes[i])) ++i;
        std::size_t n = 0;
        while (i + n < notes.size() && IsHex(notes[i + n])) ++n;
        if (n == 64) return UpperHex(notes.substr(i, 64));
    }
    return {};
}
// "v0.5.1" or "0.5" -> {0, 5, 1}.
std::vector<int> VersionParts(const std::string& v) {
    std::vector<int> out;
    std::size_t i = (!v.empty() && (v[0] == 'v' || v[0] == 'V')) ? 1 : 0;
    if (i == 1 && i < v.size() && v[i] == '.') ++i;
    while (i < v.size() && std::isdigit(static_cast<unsigned char>(v[i]))) {
        int n = 0;
        while (i < v.size() && std::isdigit(static_cast<unsigned char>(v[i]))) n = n * 10 + (v[i++] - '0');
        out.push_back(n);
        if (i < v.size() && v[i] == '.') ++i;
        else break;
    }
    return out;
}
bool NewerVersion(const std::string& latest, const std::string& mine) {
    std::vector<int> a = VersionParts(latest), b = VersionParts(mine);
    if (a.empty()) return false;
    const std::size_t n = std::max(a.size(), b.size());
    a.resize(n, 0);
    b.resize(n, 0);
    return a > b;
}
std::string Sha256Hex(const std::string& data) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE h = nullptr;
    unsigned char digest[32] = {};
    bool ok = BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) >= 0 &&
              BCryptCreateHash(alg, &h, nullptr, 0, nullptr, 0, 0) >= 0 &&
              BCryptHashData(h, reinterpret_cast<PUCHAR>(const_cast<char*>(data.data())), static_cast<ULONG>(data.size()), 0) >= 0 &&
              BCryptFinishHash(h, digest, sizeof(digest), 0) >= 0;
    if (h) BCryptDestroyHash(h);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    if (!ok) return {};
    std::string out;
    char b[3];
    for (unsigned char d : digest) {
        std::snprintf(b, sizeof(b), "%02X", d);
        out += b;
    }
    return out;
}

struct Release {
    std::string version;   // "0.5.2"
    std::string url;       // the Setup.exe download
    std::string sha256;    // upper-case hex, from the release notes (or GitHub's own digest of the file)
    std::wstring error;    // why the check failed
    bool newer = false;    // newer than this installer
};
Release LatestRelease() {
    Release rel;
    std::string json;
    const int status = HttpsGet(kLatestUrl, json, 4u << 20, &rel.error);
    if (status != 200) {
        if (status) rel.error = L"GitHub answered " + std::to_wstring(status) + (status == 403 ? L" (too many checks: try again in an hour)" : L"");
        return rel;
    }
    std::string tag = JsonString(json, "tag_name", 0);
    rel.version = !tag.empty() && (tag[0] == 'v' || tag[0] == 'V') ? tag.substr(1) : tag;
    if (!rel.version.empty() && rel.version.front() == '.') rel.version.erase(0, 1);
    if (VersionParts(tag).empty()) { rel.error = L"the latest release has no version number"; return rel; }
    rel.newer = NewerVersion(tag, Narrow(CHIEV_VERSION_W));
    // The Setup.exe asset; GitHub's "digest" of an asset comes before its download address in the same object.
    std::size_t prev = 0, at = 0;
    for (std::size_t from = 0;; from = at + 1) {
        const std::string u = JsonString(json, "browser_download_url", from, &at);
        if (at == std::string::npos) break;
        if (u.size() > std::strlen(kSetupAsset) && u.compare(u.size() - std::strlen(kSetupAsset), std::string::npos, kSetupAsset) == 0 &&
            (u.rfind(kDownloadPrefix, 0) == 0 || u.rfind(kOldDownloadPrefix, 0) == 0)) {
            rel.url = u;
            std::size_t d = 0;
            const std::string digest = JsonString(json, "digest", prev, &d);
            if (d != std::string::npos && d < at && digest.rfind("sha256:", 0) == 0 && digest.size() == 71) rel.sha256 = UpperHex(digest.substr(7));
            break;
        }
        prev = at + 1;
    }
    const std::string notesHash = NotesHash(JsonString(json, "body", 0), kSetupAsset);
    if (!notesHash.empty()) rel.sha256 = notesHash;
    if (rel.url.empty()) rel.error = L"the latest release has no MaluX-Menu.exe";
    else if (rel.sha256.empty()) rel.error = L"the latest release gives no SHA-256 for MaluX-Menu.exe, so it can't be checked";
    return rel;
}
// Downloads the release's Setup.exe and checks it against the published SHA-256.
bool FetchSetup(const Release& rel, std::string& bytes, std::wstring* err) {
    const int status = HttpsGet(Widen(rel.url), bytes, 64u << 20, err);
    if (status != 200) {
        if (status) *err = L"the download answered " + std::to_wstring(status);
        return false;
    }
    if (bytes.size() < 2 || bytes[0] != 'M' || bytes[1] != 'Z') { *err = L"the download is not a program"; return false; }
    const std::string got = Sha256Hex(bytes);
    if (got != rel.sha256) {
        *err = L"the download's SHA-256 (" + Widen(got) + L") is not the one published (" + Widen(rel.sha256) + L"): not installed";
        return false;
    }
    return true;
}
std::wstring SelfPath() {
    wchar_t buf[MAX_PATH * 4] = {};
    const DWORD n = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    return n && n < std::size(buf) ? std::wstring(buf, n) : std::wstring();
}
// Puts the new Setup.exe where this one is (a running program can be renamed, not overwritten: this one becomes
// .old and is deleted on the next start). Where that folder can't be written, the new one goes to %TEMP%.
// Returns the program to start, empty on failure.
std::wstring PlaceSetup(const std::string& bytes, const std::string& version, std::wstring* err) {
    const std::wstring self = SelfPath();
    if (!self.empty()) {
        const std::wstring fresh = self + L".new", old = self + L".old";
        DeleteFileW(fresh.c_str());
        DeleteFileW(old.c_str());
        if (!WriteInPlace(fresh, bytes.data(), bytes.size(), CREATE_NEW)) {
            if (MoveFileExW(self.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING)) {
                if (MoveFileExW(fresh.c_str(), self.c_str(), MOVEFILE_WRITE_THROUGH)) return self;
                MoveFileExW(old.c_str(), self.c_str(), MOVEFILE_REPLACE_EXISTING);  // put this one back
            }
            DeleteFileW(fresh.c_str());
        }
    }
    wchar_t tmp[MAX_PATH + 1] = {};
    GetTempPathW(MAX_PATH, tmp);
    const std::wstring alt = Join(tmp, L"MaluX-Menu-v" + Widen(version) + L".exe");
    DeleteFileW(alt.c_str());
    if (const DWORD e = WriteInPlace(alt, bytes.data(), bytes.size(), CREATE_NEW)) { *err = L"could not save it: " + ErrorText(e); return {}; }
    return alt;
}

// ------------------------------------------------------------------ the installer itself
enum class Kind { Info, Ok, Note, Error, Head };

struct Installer {
    std::wstring localAppData, sharedMods;
    bool force = false;
    bool modmee = false;  // also put Modmee Character Editor (and VISE) next to larp.exe
    void (*sink)(Kind, const std::wstring&, void*) = nullptr;
    void* sinkUser = nullptr;
    int errors = 0;

    void Init(const std::wstring& lad) {
        localAppData = lad.empty() ? KnownFolder(FOLDERID_LocalAppData) : lad;
        sharedMods = Join(localAppData, L"larp\\mods");
    }
    void Say(Kind k, const std::wstring& t) {
        if (k == Kind::Error) ++errors;
        if (sink) sink(k, t, sinkUser);
    }
    // Mods folders of other hosts on this PC that may hold a Chiev VI core: VODKA as its own setup installs it
    // (HKCU\Software\VODKA InstallDir, or %LOCALAPPDATA%\VODKA), the Chiev Launcher's host copies
    // (%LOCALAPPDATA%\Chiev VI\hosts\<host>\<version>), and Clancy's shared folder.
    std::vector<std::wstring> OtherHostMods() const {
        std::vector<std::wstring> out;
        wchar_t b[1024] = {};
        DWORD n = sizeof(b);
        if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\VODKA", L"InstallDir", RRF_RT_REG_SZ, nullptr, b, &n) == ERROR_SUCCESS && b[0])
            out.push_back(Join(b, L"mods"));
        out.push_back(Join(localAppData, L"VODKA\\mods"));
        out.push_back(Join(localAppData, L"clancy\\mods"));
        out.push_back(Join(localAppData, L"mothercore\\mods"));
        out.push_back(Join(localAppData, L"luna\\mods"));
        out.push_back(Join(localAppData, L"larp-neo\\mods"));
        const std::wstring hosts = Join(localAppData, L"Chiev VI\\hosts");
        WIN32_FIND_DATAW h{}, v{};
        HANDLE fh = FindFirstFileW(Join(hosts, L"*").c_str(), &h);
        if (fh == INVALID_HANDLE_VALUE) return out;
        do {
            if (!(h.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || h.cFileName[0] == L'.') continue;
            const std::wstring host = Join(hosts, h.cFileName);
            HANDLE fv = FindFirstFileW(Join(host, L"*").c_str(), &v);
            if (fv == INVALID_HANDLE_VALUE) continue;
            do {
                if ((v.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && v.cFileName[0] != L'.') {
                    const std::wstring ver = Join(host, v.cFileName);
                    out.push_back(Join(ver, L"mods"));
                    out.push_back(Join(ver, L"bin\\mods"));
                }
            } while (FindNextFileW(fv, &v));
            FindClose(fv);
        } while (FindNextFileW(fh, &h));
        FindClose(fh);
        return out;
    }
    // Every folder this larp reads mods from, in larp's order: <root>\mods, <exe dir>\mods, %LOCALAPPDATA%\larp\mods.
    // Every folder this layer reads mods from, in its order. larp: <root>\mods, <exe dir>\mods,
    // %LOCALAPPDATA%\larp\mods. LarpCity Neo: the same with %LOCALAPPDATA%\larp-neo\mods. VODKA: <exe dir>\mods.
    std::vector<std::wstring> ModsFolders(const std::wstring& larpExe) const {
        std::vector<std::wstring> out;
        const HostKind kind = larpExe.empty() ? HostKind::Larp : HostOf(larpExe);
        if (!larpExe.empty()) {
            const std::wstring bin = Parent(larpExe);
            if (kind != HostKind::Vodka && !Parent(bin).empty()) out.push_back(Join(Parent(bin), L"mods"));
            out.push_back(Join(bin, L"mods"));
        }
        if (kind == HostKind::Neo) out.push_back(Join(localAppData, L"larp-neo\\mods"));
        else if (kind == HostKind::Larp) out.push_back(sharedMods);
        return out;
    }
    // The folder the core is put in: the one beside the exe; for LarpCity Neo's package (LarpNeo\bin\larp.exe) the
    // package's own mods folder, the one its launcher opens.
    std::wstring MainModsFolder(const std::wstring& larpExe) const {
        const std::wstring bin = Parent(larpExe);
        if (HostOf(larpExe) == HostKind::Neo && Lower(Leaf(bin)) == L"bin" && !Parent(bin).empty()) return Join(Parent(bin), L"mods");
        return Join(bin, L"mods");
    }

    // Game folders to offer: from the last install, larp's own settings, then two folders deep on every fixed drive.
    std::vector<std::wstring> FindGameDirs(const std::wstring& larpExe) const {
        std::vector<std::wstring> found;
        auto add = [&](const std::wstring& raw) {
            const std::wstring d = CleanDir(raw);
            if (!IsGameDir(d)) return;
            for (const auto& f : found)
                if (Lower(f) == Lower(d)) return;
            found.push_back(d);
        };
        add(Env(L"LARP_GAME_DIR"));
        for (const auto& m : ModsFolders(larpExe)) add(ReadDirFile(Join(m, L"shvi-game-dir.txt")));
        if (!larpExe.empty()) {
            const std::wstring bin = Parent(larpExe);
            for (const std::wstring& d : {bin, Parent(bin), Parent(Parent(bin))}) add(ReadDirFile(Join(d, L"game-dir.txt")));
        }
        wchar_t drives[512];
        const DWORD len = GetLogicalDriveStringsW(static_cast<DWORD>(std::size(drives)), drives);
        for (const wchar_t* d = drives; len && *d; d += wcslen(d) + 1) {
            if (GetDriveTypeW(d) != DRIVE_FIXED) continue;
            const std::wstring root = d;
            add(root);
            for (const auto& a : SubDirs(root)) {
                add(a);
                for (const auto& b : SubDirs(a)) add(b);
            }
        }
        return found;
    }

    static bool GameRunning() {
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap == INVALID_HANDLE_VALUE) return false;
        PROCESSENTRY32W pe{sizeof(pe)};
        bool running = false;
        for (BOOL ok = Process32FirstW(snap, &pe); ok && !running; ok = Process32NextW(snap, &pe)) {
            const std::wstring n = Lower(pe.szExeFile);
            running = n == L"larp.exe" || n == L"vodka.exe" || n == L"recodex.exe" || n == L"tequila.exe" || n == L"tequila-native.exe" || n == L"game_scarlett_master.exe";
        }
        CloseHandle(snap);
        return running;
    }
    // What the last install wrote down.
    std::wstring KnownGame() const { return ReadDirFile(Join(sharedMods, L"shvi-game-dir.txt")); }
    std::wstring KnownLarp(const std::wstring& game) const {
        return game.empty() ? std::wstring() : ReadDirFile(Join(game, std::wstring(L"shvi\\") + kLarpFile));
    }

    // Windows, its Direct3D 12 files and the game's version. True when nothing is missing.
    bool Requirements(const std::wstring& game) {
        Say(Kind::Head, L"What MaluX Menu needs:");
        bool ok = true;
        DWORD major = 0;
        const DWORD build = WindowsBuild(&major);
        if (major >= 10) Say(Kind::Ok, L"Windows " + std::wstring(build >= 22000 ? L"11" : L"10") + L", 64-bit (build " + std::to_wstring(build) + L")");
        else { Say(Kind::Error, L"MaluX Menu needs Windows 10 or 11 (64-bit)."); ok = false; }
        wchar_t sys[MAX_PATH] = {};
        GetSystemDirectoryW(sys, MAX_PATH);
        std::wstring missing;
        for (const wchar_t* f : {L"d3d12.dll", L"dxgi.dll", L"d3dcompiler_47.dll"})
            if (!IsFile(Join(sys, f))) missing += (missing.empty() ? L"" : L", ") + std::wstring(f);
        if (missing.empty()) Say(Kind::Ok, L"DirectX 12 files (d3d12, dxgi, d3dcompiler_47)");
        else { Say(Kind::Error, L"Windows files missing: " + missing + L". Run Windows Update, then try again."); ok = false; }
        Say(Kind::Ok, L"no Visual C++ runtime needed (it is built into MaluX Menu)");
        std::uint32_t stamp = 0;
        switch (CheckGame(game, &stamp)) {
        case GameKind::Ok: Say(Kind::Ok, std::wstring(L"game version: ") + kGameBuild + L" (the one MaluX Menu is made for)"); break;
        case GameKind::Other:
            Say(Kind::Error, std::wstring(L"your game is a different version (") + Hex8(stamp) + L"). MaluX Menu only works with " + kGameBuild +
                                 L" (" + Hex8(kGameStamp) + L").");
            ok = false;
            break;
        case GameKind::Unreadable: Say(Kind::Error, L"could not read the version of game_scarlett_master.exe (is the file complete?)"); ok = false; break;
        case GameKind::Missing: break;  // said by the caller
        }
        return ok;
    }

    bool Check(const std::wstring& game, const std::wstring& larpPicked) {
        bool okAll = Requirements(game);
        Say(Kind::Head, L"What is installed:");
        if (IsGameDir(game)) Say(Kind::Ok, L"game folder: " + game);
        else { Say(Kind::Error, L"no game folder (pick the one with game_scarlett_master.exe)"); okAll = false; }
        if (IsGameDir(game)) {
            for (const wchar_t* f : {L"shvi\\plugins\\trainer.asi", L"shvi\\shvi_core.dll"}) {
                if (IsFile(Join(game, f))) Say(Kind::Ok, std::wstring(f) + L" in the game folder");
                else { Say(Kind::Error, std::wstring(f) + L" missing from the game folder: press Install"); okAll = false; }
            }
        }
        std::wstring larp = ResolveLarp(larpPicked);
        if (larp.empty()) larp = KnownLarp(game);
        const LarpKind lk = CheckLarp(larp);
        if (lk == LarpKind::Missing) { Say(Kind::Error, L"no larp.exe / vodka.exe / tequila.exe picked"); okAll = false; }
        else if (lk == LarpKind::NoLoader) {
            Say(Kind::Error, L"this exe has no mods loader: MaluX Menu needs larp 1.1.8 or newer, VODKA or LarpCity Neo (" + larp + L")");
            okAll = false;
        } else {
            const std::wstring host = HostName(HostOf(larp), larp);
            Say(Kind::Ok, host + L": " + larp);
            if (Lower(Leaf(larp)) == L"tequila.exe") {
                const auto root = Parent(larp);
                if (IsFile(Join(root, L"native\\tequila-native.exe")))
                    Say(Kind::Info, L"Tequila Classic and Native share the same mods folder.");
                if (IsFile(Join(root, L"mods\\all-off.txt"))) {
                    Say(Kind::Error, L"Tequila has disabled all mods. Enable mods in the launcher.");
                    okAll = false;
                }
                if (IsFile(Join(root, L"native\\mods\\shvi_core.dll")))
                    Say(Kind::Note, L"Another MaluX core exists in native mods. Use only the shared mods folder.");
            }
            bool core = false;
            for (const auto& m : ModsFolders(larp)) {
                if (!IsFile(Join(m, L"shvi_core.dll"))) continue;
                Say(core ? Kind::Note : Kind::Ok, L"shvi_core.dll in " + m + (core ? L" (a second copy: " + host + L" uses the first one)" : L""));
                core = true;
            }
            if (!core) { Say(Kind::Error, L"shvi_core.dll is in none of " + host + L"'s mods folders: press Install"); okAll = false; }
            if ((IsFile(Join(Parent(larp), L"plugins\\modmee.asi")) || IsFile(Join(Parent(larp), L"plugins\\lucia_mandy.asi"))) &&
                IsFile(Join(Parent(larp), L"vise_core.dll")))
                Say(Kind::Ok, L"Modmee Character Editor: installed (Appearance > Character Editor in the menu)");
            else Say(Kind::Info, L"Modmee Character Editor: not installed (tick it, then press Install, to add it)");
        }
        for (const wchar_t* v : {L"SHVI_LOAD_DLLS", L"LARP_LOAD_DLLS"}) {
            if (RegValueSet(HKEY_CURRENT_USER, L"Environment", v) ||
                RegValueSet(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Environment", v))
                Say(Kind::Note, std::wstring(v) +
                                    L" is set in your Windows settings: that is the old patched-launcher way, and it turns the "
                                    L"mods-folder start off. Remove it (Start > \"Edit environment variables for your account\").");
        }
        if (IsGameDir(game)) {
            const std::wstring log = Join(game, L"shvi\\shvi.log");
            std::string bytes;
            if (IsFile(log) && ReadAll(log, bytes)) {
                std::string ready, why;
                std::size_t pos = 0;
                while (pos < bytes.size()) {
                    std::size_t end = bytes.find('\n', pos);
                    if (end == std::string::npos) end = bytes.size();
                    const std::string line = bytes.substr(pos, end - pos);
                    if (line.find("ready:") != std::string::npos) ready = line;
                    for (const char* w : {"refused", "staying inert", "failed", "unsupported"})
                        if (line.find(w) != std::string::npos) why = line;
                    pos = end + 1;
                }
                if (!ready.empty()) Say(Kind::Ok, L"last start: MaluX Menu was ready");
                else if (!why.empty()) Say(Kind::Error, L"last start: " + CleanDir(Widen(why)));
                else Say(Kind::Note, L"last start: no result in shvi\\shvi.log yet");
            } else {
                Say(Kind::Note, L"MaluX Menu has not started yet (no shvi\\shvi.log). Start the game once, then press Check.");
            }
        }
        return okAll;
    }

    bool Install(const std::wstring& game, const std::wstring& larpPicked) {
        errors = 0;
        if (GameRunning() && !force) {
            Say(Kind::Error, L"The game (larp or VODKA) is running. Close it first, then press Install again.");
            return false;
        }
        if (!IsGameDir(game)) {
            Say(Kind::Error, L"There is no game_scarlett_master.exe in " + (game.empty() ? std::wstring(L"(no folder picked)") : game) +
                                 L". Pick the folder that has it.");
            return false;
        }
        const std::wstring larp = ResolveLarp(larpPicked);
        const LarpKind lk = CheckLarp(larp);
        if (lk == LarpKind::Missing) {
            Say(Kind::Error, L"No larp.exe or vodka.exe found in " + (larpPicked.empty() ? std::wstring(L"(nothing picked)") : larpPicked) +
                                 L". Pick larp.exe / vodka.exe, or its folder (larp's Larp folder, the VODKA folder, LarpNeo, or a source build).");
            return false;
        }
        if (lk == LarpKind::NoLoader) {
            Say(Kind::Error, L"This exe has no mods loader: MaluX Menu needs larp 1.1.8 or newer, VODKA or LarpCity Neo. Update it, then try again. (" +
                                 larp + L")");
            return false;
        }
        const std::wstring host = HostName(HostOf(larp), larp);
        if (!Requirements(game)) {
            Say(Kind::Error, L"Nothing was installed: fix the lines marked above first.");
            return false;
        }
        Say(Kind::Head, L"Installing ...");
        Say(Kind::Info, L"game: " + game);
        Say(Kind::Info, host + L": " + larp);
        // 1. The menu, languages, native table and the core's own copy -> <game>\shvi (settings and logs stay).
        const std::wstring dest = Join(game, L"shvi");
        int put = 0;
        for (const PayloadFile& f : kPayload) {
            const void* data = nullptr;
            std::size_t size = 0;
            if (!Resource(f.id, &data, &size)) { Say(Kind::Error, std::wstring(L"this installer is damaged: ") + f.rel + L" is missing in it"); continue; }
            if (const DWORD e = WriteAll(Join(dest, f.rel), data, size)) {
                Say(Kind::Error, L"could not write " + Join(dest, f.rel) + L": " + ErrorText(e) +
                                     (e == ERROR_ACCESS_DENIED ? L" (right click the installer > Run as administrator)" : L""));
                continue;
            }
            ++put;
        }
        if (put == static_cast<int>(std::size(kPayload))) Say(Kind::Ok, L"menu and languages -> " + dest);
        if (const int pics = UnpackImages(Join(dest, L"images")); pics > 0)
            Say(Kind::Ok, std::to_wstring(pics) + L" pictures (vehicles, weapons, outfits) -> " + Join(dest, L"images"));
        if (const DWORD e = WriteText(Join(dest, kLarpFile), larp)) Say(Kind::Note, L"could not note the larp picked: " + ErrorText(e));
        // 2. The core -> the layer's main mods folder, and over any older copy in its other mods folders (the first one
        //    found wins).
        const void* core = nullptr;
        std::size_t coreSize = 0;
        if (Resource(IDR_SHVI_CORE, &core, &coreSize)) {
            const std::wstring main = MainModsFolder(larp);
            for (const auto& m : ModsFolders(larp)) {
                const bool isMain = Lower(m) == Lower(main);
                if (!isMain && !IsFile(Join(m, L"shvi_core.dll"))) continue;
                if (const DWORD e = WriteAll(Join(m, L"shvi_core.dll"), core, coreSize)) {
                    Say(Kind::Error, L"could not write " + Join(m, L"shvi_core.dll") + L": " + ErrorText(e) +
                                         (e == ERROR_ACCESS_DENIED ? L" (right click the installer > Run as administrator)" : L""));
                    continue;
                }
                WriteText(Join(m, L"shvi-game-dir.txt"), game);
                Say(Kind::Ok, isMain ? L"core -> " + m : L"older core replaced in " + m);
            }
            // 2b. Other hosts on this PC with an older core (VODKA installed by its own setup, the Chiev Launcher's host
            // copies, Clancy's shared mods folder): VODKA reads only the core beside vodka.exe, so an old one left
            // there runs a new menu with an old core and most options leave the menu.
            for (const auto& m : OtherHostMods()) {
                const std::wstring f = Join(m, L"shvi_core.dll");
                bool same = false;
                for (const auto& done : ModsFolders(larp)) same = same || Lower(done) == Lower(m);
                if (same || !IsFile(f)) continue;
                std::string have;
                if (ReadAll(f, have, 64ll << 20) && have.size() == coreSize && std::memcmp(have.data(), core, coreSize) == 0) continue;
                if (const DWORD e = WriteAll(f, core, coreSize)) { Say(Kind::Note, L"could not update the older core in " + m + L": " + ErrorText(e)); continue; }
                Say(Kind::Ok, L"older core replaced in " + m);
            }
            // Check and the next install find the game from here.
            MakeDirs(sharedMods);
            WriteText(Join(sharedMods, L"shvi-game-dir.txt"), game);
        }
        // 3. Common mix-ups from manual installs: the menu in a mods folder, or files loose in the game or larp folder.
        std::vector<std::wstring> suspects;
        for (const auto& m : ModsFolders(larp)) suspects.push_back(Join(m, L"trainer.asi"));
        suspects.push_back(Join(game, L"mods\\trainer.asi"));
        suspects.push_back(Join(game, L"trainer.asi"));
        suspects.push_back(Join(game, L"shvi_core.dll"));
        suspects.push_back(Join(Parent(larp), L"shvi_core.dll"));
        const std::wstring moved = Join(dest, L"misplaced-files");
        for (const auto& s : suspects) {
            if (!IsFile(s)) continue;
            MakeDirs(moved);
            const std::wstring to = Join(moved, Leaf(Parent(s)) + L"-" + Leaf(s));
            if (MoveFileExW(s.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED))
                Say(Kind::Note, L"moved a misplaced " + Leaf(s) + L" out of the way: " + s + L" -> " + to);
            else Say(Kind::Note, L"a misplaced " + Leaf(s) + L" is in " + Parent(s) + L": delete it by hand.");
        }
        if (modmee) InstallModmee(Parent(larp));
        if (IsDir(Join(dest, L"shvi")))
            Say(Kind::Note, dest + L"\\shvi is a leftover from a manual install (a shvi folder inside shvi). It is not used; you can delete it.");
        const int installErrors = errors;
        Check(game, larp);
        return installErrors == 0;
    }

    // Modmee Character Editor and VISE -> the folder of larp.exe. An xinput1_4.dll that is not VISE's is kept aside.
    void InstallModmee(const std::wstring& bin) {
        if (!kHasModmee) {
            Say(Kind::Error, L"this installer was built without Modmee Character Editor: get the full MaluX-Menu.exe");
            return;
        }
        const std::wstring proxy = Join(bin, L"xinput1_4.dll");
        if (IsFile(proxy) && !IsFile(Join(bin, L"vise_core.dll"))) {
            const std::wstring aside = proxy + L".before-vise";
            if (MoveFileExW(proxy.c_str(), aside.c_str(), MOVEFILE_REPLACE_EXISTING))
                Say(Kind::Note, L"another xinput1_4.dll was next to larp.exe: kept as " + aside);
        }
        int put = 0;
        for (int i = 0; i < static_cast<int>(std::size(kModmee)); ++i) {
            const AddonFile& f = kModmee[i];
            const std::wstring to = Join(bin, f.rel);
            if (f.keep && IsFile(to)) { ++put; continue; }  // the player's own settings
            const void* data = nullptr;
            std::size_t size = 0;
            if (!Resource(IDR_MM_FIRST + i, &data, &size)) { Say(Kind::Error, std::wstring(L"this installer is damaged: ") + f.rel + L" is missing in it"); continue; }
            if (const DWORD e = WriteAll(to, data, size)) {
                Say(Kind::Error, L"could not write " + to + L": " + ErrorText(e) +
                                     (e == ERROR_ACCESS_DENIED ? L" (right click the installer > Run as administrator)" : L""));
                continue;
            }
            ++put;
        }
        if (put == static_cast<int>(std::size(kModmee)))
            Say(Kind::Ok, L"Modmee Character Editor (by Modmee, on VISE by letilav0) -> " + bin + L"\\plugins");
    }

    bool Uninstall(const std::wstring& gamePicked, const std::wstring& larpPicked) {
        errors = 0;
        if (GameRunning() && !force) {
            Say(Kind::Error, L"The game (larp or VODKA) is running. Close it first, then press Uninstall again.");
            return false;
        }
        const std::wstring g = IsGameDir(gamePicked) ? gamePicked : KnownGame();
        std::wstring larp = ResolveLarp(larpPicked);
        if (larp.empty()) larp = KnownLarp(g);
        Say(Kind::Head, L"Taking MaluX Menu out ...");
        for (const auto& m : ModsFolders(larp)) {
            for (const wchar_t* f : {L"shvi_core.dll", L"shvi-game-dir.txt"}) {
                const std::wstring p = Join(m, f);
                if (!IsFile(p)) continue;
                if (DeleteFileW(p.c_str())) Say(Kind::Ok, L"removed " + p);
                else Say(Kind::Error, L"could not remove " + p + L": " + ErrorText(GetLastError()));
            }
        }
        if (IsGameDir(g)) {
            for (const std::wstring f : {std::wstring(L"shvi\\plugins\\trainer.asi"), std::wstring(L"shvi\\shvi_core.dll"),
                                         std::wstring(L"shvi\\shvi_crash.exe"),
                                         std::wstring(L"shvi\\") + kLarpFile}) {
                const std::wstring p = Join(g, f);
                if (!IsFile(p)) continue;
                if (DeleteFileW(p.c_str())) Say(Kind::Ok, L"removed " + p);
                else Say(Kind::Error, L"could not remove " + p + L": " + ErrorText(GetLastError()));
            }
            // 2026-12-11: also the languages, the native table and the pictures this installer put there (pictures made
            // on this PC by the menu stay).
            int gone = 0;
            for (const PayloadFile& f : kPayload) gone += DeleteFileW(Join(Join(g, L"shvi"), f.rel).c_str()) ? 1 : 0;
            const int pics = UnpackImages(Join(Join(g, L"shvi"), L"images"), true);
            if (gone + (pics > 0 ? pics : 0) > 0)
                Say(Kind::Ok, L"removed the menu's languages, native table and " + std::to_wstring(pics > 0 ? pics : 0) + L" pictures");
            Say(Kind::Info, L"Your MaluX Menu settings and logs stay in " + g + L"\\shvi (delete that folder too if you want).");
        }
        if (!errors) Say(Kind::Ok, L"MaluX Menu is off. The game runs as before.");
        return errors == 0;
    }
};

// ------------------------------------------------------------------ without a window (tests)
struct Headless {
    HANDLE log = INVALID_HANDLE_VALUE;
    static void Sink(Kind k, const std::wstring& t, void* user) {
        auto* self = static_cast<Headless*>(user);
        const wchar_t* tag = k == Kind::Ok ? L"  OK    " : k == Kind::Note ? L"  NOTE  " : k == Kind::Error ? L"  ERROR " : L"";
        const std::string line = Narrow(tag + t) + "\r\n";
        DWORD put = 0;
        if (self->log != INVALID_HANDLE_VALUE) WriteFile(self->log, line.data(), static_cast<DWORD>(line.size()), &put, nullptr);
        HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
        if (out && out != INVALID_HANDLE_VALUE) WriteFile(out, line.data(), static_cast<DWORD>(line.size()), &put, nullptr);
    }
};
int RunHeadless(int argc, wchar_t** argv) {
    std::wstring action = L"install", game, larp, lad, logPath, outPath;
    bool force = false, modmee = false;
    for (int i = 1; i < argc; ++i) {
        const std::wstring a = argv[i];
        auto next = [&]() { return i + 1 < argc ? std::wstring(argv[++i]) : std::wstring(); };
        if (a == L"--action") action = Lower(next());
        else if (a == L"--game") game = CleanDir(next());
        else if (a == L"--larp") larp = CleanDir(next());
        else if (a == L"--localappdata") lad = CleanDir(next());
        else if (a == L"--log") logPath = next();
        else if (a == L"--force") force = true;
        else if (a == L"--modmee") modmee = true;
        else if (a == L"--out") outPath = next();
    }
    AttachConsole(ATTACH_PARENT_PROCESS);
    Headless h;
    if (!logPath.empty())
        h.log = CreateFileW(logPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    Installer ins;
    ins.Init(lad);
    ins.force = force;
    ins.modmee = modmee;
    ins.sink = &Headless::Sink;
    ins.sinkUser = &h;
    bool ok = false;
    if (action == L"update-check" || action == L"update-fetch") {
        const Release rel = LatestRelease();
        ok = rel.error.empty();
        if (!ok) Headless::Sink(Kind::Error, rel.error, &h);
        else {
            Headless::Sink(Kind::Ok, L"latest release: " + Widen(rel.version) + (rel.newer ? L" (newer than " : L" (this is ") + CHIEV_VERSION_W L")", &h);
            Headless::Sink(Kind::Info, L"  " + Widen(rel.url) + L"\r\n  SHA-256 " + Widen(rel.sha256), &h);
        }
        if (ok && action == L"update-fetch") {
            std::string bytes;
            std::wstring err;
            ok = FetchSetup(rel, bytes, &err) && !outPath.empty();
            if (ok) {
                const DWORD e = WriteAll(outPath, bytes.data(), bytes.size());
                ok = e == 0;
                if (!ok) err = ErrorText(e);
            }
            Headless::Sink(ok ? Kind::Ok : Kind::Error,
                           ok ? L"downloaded, SHA-256 matches: " + outPath : (err.empty() ? std::wstring(L"give --out FILE") : err), &h);
        }
    } else if (action == L"uninstall") ok = ins.Uninstall(game, larp);
    else if (action == L"check") ok = ins.Check(game.empty() ? ins.KnownGame() : game, larp);
    else ok = ins.Install(game, larp);
    if (h.log != INVALID_HANDLE_VALUE) CloseHandle(h.log);
    return ok ? 0 : 1;
}

// ------------------------------------------------------------------ the window
enum : int {
    IDC_GAME = 100, IDC_BROWSE, IDC_STATUS, IDC_LARP, IDC_LARPEXE, IDC_LARPDIR, IDC_LARPSTATUS,
    IDC_INSTALL, IDC_UNINSTALL, IDC_CHECK, IDC_LOG, IDC_CLOSE, IDC_LINK, IDC_UPDATE, IDC_MODMEE
};
constexpr UINT WM_APP_SEARCH = WM_APP + 1;
constexpr UINT WM_APP_RELEASE = WM_APP + 2;  // lParam: Release* (the check's answer)
constexpr UINT WM_APP_FETCHED = WM_APP + 3;  // lParam: Fetch* (the download's result)

struct Fetch {
    Release rel;
    std::string bytes;
    std::wstring error;
    bool ok = false;
};

struct Ui {
    HWND wnd = nullptr, game = nullptr, status = nullptr, larp = nullptr, larpStatus = nullptr, log = nullptr;
    HFONT font = nullptr, bold = nullptr, big = nullptr;
    int dpi = 96;
    bool gameOk = false, larpOk = false;
    bool updated = false;  // started by the update of an older installer
    Installer ins;
    int S(int v) const { return MulDiv(v, dpi, 96); }
};
Ui g_ui;

// The network part runs on its own thread so the window keeps answering; the result comes back as a message.
DWORD WINAPI CheckThread(LPVOID wnd) {
    PostMessageW(static_cast<HWND>(wnd), WM_APP_RELEASE, 0, reinterpret_cast<LPARAM>(new Release(LatestRelease())));
    return 0;
}
DWORD WINAPI FetchThread(LPVOID p) {
    auto* f = static_cast<Fetch*>(p);
    f->ok = FetchSetup(f->rel, f->bytes, &f->error);
    PostMessageW(g_ui.wnd, WM_APP_FETCHED, 0, reinterpret_cast<LPARAM>(f));
    return 0;
}
void RunThread(LPTHREAD_START_ROUTINE fn, void* arg) {
    if (HANDLE t = CreateThread(nullptr, 0, fn, arg, 0, nullptr)) CloseHandle(t);
}

void AppendLog(Kind k, const std::wstring& t, void*) {
    const wchar_t* tag = k == Kind::Ok ? L"\x2714  " : k == Kind::Note ? L"\x2139  " : k == Kind::Error ? L"\x2716  " : L"";
    const std::wstring line = (k == Kind::Head ? L"\r\n" : L"") + std::wstring(tag) + t + L"\r\n";
    const int len = GetWindowTextLengthW(g_ui.log);
    SendMessageW(g_ui.log, EM_SETSEL, len, len);
    SendMessageW(g_ui.log, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(line.c_str()));
}
std::wstring Text(HWND c) {
    const int n = GetWindowTextLengthW(c);
    std::wstring s(static_cast<std::size_t>(n) + 1, L'\0');
    GetWindowTextW(c, s.data(), n + 1);
    s.resize(static_cast<std::size_t>(n));
    return CleanDir(s);
}
void UpdateStatus() {
    const std::wstring d = Text(g_ui.game);
    std::uint32_t stamp = 0;
    const GameKind gk = CheckGame(d, &stamp);
    g_ui.gameOk = gk == GameKind::Ok;
    if (g_ui.gameOk) SetWindowTextW(g_ui.status, (std::wstring(L"\x2714  Game found: ") + kGameBuild + L", the version MaluX Menu is made for.").c_str());
    else if (d.empty()) SetWindowTextW(g_ui.status, L"Pick your game folder with Browse (the folder that has game_scarlett_master.exe).");
    else if (gk == GameKind::Other)
        SetWindowTextW(g_ui.status, (L"\x2716  This game is a different version (" + Hex8(stamp) + L"). MaluX Menu only works with " + kGameBuild + L".").c_str());
    else if (gk == GameKind::Unreadable) SetWindowTextW(g_ui.status, L"\x2716  Could not read game_scarlett_master.exe (is the file complete?).");
    else SetWindowTextW(g_ui.status, L"\x2716  No game_scarlett_master.exe in that folder. Use Browse to pick the right one.");

    const std::wstring lp = Text(g_ui.larp);
    const std::wstring exe = ResolveLarp(lp);
    const LarpKind lk = CheckLarp(exe);
    g_ui.larpOk = lk == LarpKind::Ok;
    if (lp.empty()) SetWindowTextW(g_ui.larpStatus, L"Pick larp.exe, vodka.exe, RecodeX.exe or tequila.exe, or its folder (LarpNeo or a source build work too).");
    else if (lk == LarpKind::Missing) SetWindowTextW(g_ui.larpStatus, L"\x2716  No larp.exe, vodka.exe, RecodeX.exe or tequila.exe there. Pick the exe itself, or the folder that has it.");
    else if (lk == LarpKind::NoLoader) SetWindowTextW(g_ui.larpStatus, L"\x2716  Too old (no mods loader). MaluX Menu needs larp 1.1.8 or newer, VODKA or LarpCity Neo.");
    else SetWindowTextW(g_ui.larpStatus, (L"\x2714  " + HostName(HostOf(exe), exe) + L" found: " + exe).c_str());
    EnableWindow(GetDlgItem(g_ui.wnd, IDC_INSTALL), g_ui.gameOk && g_ui.larpOk);
    InvalidateRect(g_ui.status, nullptr, TRUE);
    InvalidateRect(g_ui.larpStatus, nullptr, TRUE);
}
std::wstring PickPath(bool folder, const wchar_t* title) {
    std::wstring out;
    IFileOpenDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return out;
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | (folder ? FOS_PICKFOLDERS : FOS_FILEMUSTEXIST));
    dlg->SetTitle(title);
    if (!folder) {
        const COMDLG_FILTERSPEC filter[] = {{L"larp.exe, vodka.exe, RecodeX.exe, tequila.exe", L"larp*.exe;vodka*.exe;LarpNeo.exe;RecodeX*.exe;tequila*.exe"}, {L"Programs (*.exe)", L"*.exe"}};
        dlg->SetFileTypes(2, filter);
    }
    if (SUCCEEDED(dlg->Show(g_ui.wnd))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item))) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                out = path;
                CoTaskMemFree(path);
            }
            item->Release();
        }
    }
    dlg->Release();
    return out;
}

HWND Make(const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y, int w, int h, int id, DWORD ex = 0, HFONT f = nullptr) {
    HWND c = CreateWindowExW(ex, cls, text, WS_CHILD | WS_VISIBLE | style, g_ui.S(x), g_ui.S(y), g_ui.S(w), g_ui.S(h), g_ui.wnd,
                             reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
    SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(f ? f : g_ui.font), TRUE);
    return c;
}

LRESULT CALLBACK WndProc(HWND wnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        g_ui.wnd = wnd;
        HDC dc = GetDC(wnd);
        g_ui.dpi = GetDeviceCaps(dc, LOGPIXELSY);
        ReleaseDC(wnd, dc);
        auto mk = [](int pt, int weight) {
            return CreateFontW(-MulDiv(pt, g_ui.dpi, 72), 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
        };
        g_ui.font = mk(9, FW_NORMAL);
        g_ui.bold = mk(9, FW_SEMIBOLD);
        g_ui.big = mk(16, FW_BOLD);
        Make(L"STATIC", L"MaluX Menu " CHIEV_VERSION_W, 0, 16, 12, 560, 34, -1, 0, g_ui.big);
        Make(L"STATIC",
             L"Free mod menu for GTA VI story mode, for larp 1.1.8+, VODKA, RecodeX, Tequila or LarpCity Neo. Point this installer at your game and at your larp; "
             L"it puts the menu in the right places. It only goes online when you press Check for updates.",
             0, 16, 50, 568, 36, -1);
        // Step 1: the game.
        Make(L"STATIC", L"1.  Your game folder (the one with game_scarlett_master.exe in it):", 0, 16, 96, 568, 18, -1, 0, g_ui.bold);
        g_ui.game = Make(L"COMBOBOX", L"", CBS_DROPDOWN | CBS_AUTOHSCROLL | WS_VSCROLL | WS_TABSTOP, 16, 116, 466, 200, IDC_GAME);
        Make(L"BUTTON", L"Browse...", BS_PUSHBUTTON | WS_TABSTOP, 490, 115, 94, 26, IDC_BROWSE);
        g_ui.status = Make(L"STATIC", L"Looking for your game...", SS_PATHELLIPSIS, 16, 146, 568, 18, IDC_STATUS);
        // Step 2: larp.
        Make(L"STATIC", L"2.  Your larp, VODKA, RecodeX, Tequila or LarpCity Neo: pick its exe, or its folder:", 0, 16, 178, 568, 18, -1, 0, g_ui.bold);
        g_ui.larp = Make(L"EDIT", L"", ES_AUTOHSCROLL | WS_TABSTOP, 16, 198, 356, 24, IDC_LARP, WS_EX_CLIENTEDGE);
        Make(L"BUTTON", L"Pick the exe...", BS_PUSHBUTTON | WS_TABSTOP, 380, 197, 102, 26, IDC_LARPEXE);
        Make(L"BUTTON", L"Pick folder...", BS_PUSHBUTTON | WS_TABSTOP, 490, 197, 94, 26, IDC_LARPDIR);
        g_ui.larpStatus = Make(L"STATIC", L"", SS_PATHELLIPSIS, 16, 228, 568, 18, IDC_LARPSTATUS);
        // Optional: Modmee Character Editor.
        HWND mm = Make(L"BUTTON", L"Also install Modmee Character Editor (by Modmee, free, GPL): opens from Appearance in the menu",
                       BS_AUTOCHECKBOX | WS_TABSTOP, 16, 254, 568, 22, IDC_MODMEE);
        if (kHasModmee) SendMessageW(mm, BM_SETCHECK, BST_CHECKED, 0);
        else EnableWindow(mm, FALSE);
        // Step 3: install.
        Make(L"STATIC", L"3.", 0, 16, 292, 20, 18, -1, 0, g_ui.bold);
        Make(L"BUTTON", L"Install", BS_DEFPUSHBUTTON | WS_TABSTOP, 40, 284, 150, 34, IDC_INSTALL, 0, g_ui.bold);
        Make(L"BUTTON", L"Uninstall", BS_PUSHBUTTON | WS_TABSTOP, 200, 284, 110, 34, IDC_UNINSTALL);
        Make(L"BUTTON", L"Check", BS_PUSHBUTTON | WS_TABSTOP, 320, 284, 110, 34, IDC_CHECK);
        Make(L"BUTTON", L"Check for updates", BS_PUSHBUTTON | WS_TABSTOP, 440, 284, 144, 34, IDC_UPDATE);
        g_ui.log = Make(L"EDIT", L"", ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL | WS_TABSTOP, 16, 330, 568, 170, IDC_LOG, WS_EX_CLIENTEDGE);
        Make(L"STATIC", L"github.com/zmalux/MaluX-Menu  \x00B7  free and open source (GPL-3.0)  \x00B7  story mode only", 0, 16, 514, 460, 18, IDC_LINK);
        Make(L"BUTTON", L"Close", BS_PUSHBUTTON | WS_TABSTOP, 490, 508, 94, 28, IDC_CLOSE);
        g_ui.ins.sink = &AppendLog;
        AppendLog(Kind::Info, L"After installing: close this, start larp / VODKA / LarpCity Neo as usual, load your story save, press F4.", nullptr);
        AppendLog(Kind::Info, L"Not working? Start the game once, open this installer again and press Check.", nullptr);
        if (g_ui.updated)
            AppendLog(Kind::Ok, L"Updated to MaluX Menu " CHIEV_VERSION_W L". Close the game if it runs, then press Install to put this version in it.", nullptr);
        PostMessageW(wnd, WM_APP_SEARCH, 0, 0);
        return 0;
    }
    case WM_APP_RELEASE: {
        std::unique_ptr<Release> rel(reinterpret_cast<Release*>(lp));
        if (!rel->error.empty()) {
            AppendLog(Kind::Error, L"Could not check for updates: " + rel->error, nullptr);
            EnableWindow(GetDlgItem(wnd, IDC_UPDATE), TRUE);
            return 0;
        }
        if (!rel->newer) {
            AppendLog(Kind::Ok, L"You have the latest version (" CHIEV_VERSION_W L"; GitHub's latest is " + Widen(rel->version) + L").", nullptr);
            EnableWindow(GetDlgItem(wnd, IDC_UPDATE), TRUE);
            return 0;
        }
        AppendLog(Kind::Note, L"MaluX Menu " + Widen(rel->version) + L" is out (you have " CHIEV_VERSION_W L").", nullptr);
        const std::wstring ask = L"MaluX Menu " + Widen(rel->version) + L" is out (you have " CHIEV_VERSION_W L").\n\n"
                                 L"Download it from GitHub and restart this installer with it?\n"
                                 L"The file is checked against the SHA-256 published with the release.";
        if (MessageBoxW(wnd, ask.c_str(), kTitle, MB_YESNO | MB_ICONQUESTION) != IDYES) {
            EnableWindow(GetDlgItem(wnd, IDC_UPDATE), TRUE);
            return 0;
        }
        AppendLog(Kind::Info, L"Downloading MaluX-Menu.exe " + Widen(rel->version) + L" ...", nullptr);
        auto* f = new Fetch;
        f->rel = *rel;
        RunThread(FetchThread, f);
        return 0;
    }
    case WM_APP_FETCHED: {
        std::unique_ptr<Fetch> f(reinterpret_cast<Fetch*>(lp));
        EnableWindow(GetDlgItem(wnd, IDC_UPDATE), TRUE);
        if (!f->ok) {
            AppendLog(Kind::Error, L"Update stopped: " + f->error, nullptr);
            return 0;
        }
        AppendLog(Kind::Ok, L"Downloaded; its SHA-256 matches the release.", nullptr);
        std::wstring err;
        const std::wstring exe = PlaceSetup(f->bytes, f->rel.version, &err);
        if (exe.empty()) {
            AppendLog(Kind::Error, L"Update stopped: " + err, nullptr);
            return 0;
        }
        if (reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", exe.c_str(), L"--updated", nullptr, SW_SHOWNORMAL)) <= 32) {
            AppendLog(Kind::Error, L"The new installer is saved but could not start: open it yourself: " + exe, nullptr);
            return 0;
        }
        DestroyWindow(wnd);
        return 0;
    }
    case WM_APP_SEARCH: {
        HCURSOR old = SetCursor(LoadCursorW(nullptr, IDC_WAIT));
        // What the last install used comes first; then a search for the game. larp is never guessed: the user picks it.
        const std::wstring knownGame = g_ui.ins.KnownGame();
        const std::wstring knownLarp = g_ui.ins.KnownLarp(knownGame);
        std::vector<std::wstring> dirs = g_ui.ins.FindGameDirs(knownLarp);
        if (IsGameDir(knownGame)) {
            dirs.erase(std::remove_if(dirs.begin(), dirs.end(), [&](const std::wstring& d) { return Lower(d) == Lower(knownGame); }), dirs.end());
            dirs.insert(dirs.begin(), knownGame);
        }
        for (const auto& d : dirs) SendMessageW(g_ui.game, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(d.c_str()));
        if (!dirs.empty()) SendMessageW(g_ui.game, CB_SETCURSEL, 0, 0);
        if (IsFile(knownLarp)) SetWindowTextW(g_ui.larp, knownLarp.c_str());
        SetCursor(old);
        UpdateStatus();
        if (dirs.size() > 1 && g_ui.gameOk) SetWindowTextW(g_ui.status, L"\x2714  Found more than one game folder: check the one above (click the arrow to change it).");
        return 0;
    }
    case WM_CTLCOLORSTATIC: {
        HWND c = reinterpret_cast<HWND>(lp);
        HDC dc = reinterpret_cast<HDC>(wp);
        if (c == g_ui.log) break;
        SetBkMode(dc, TRANSPARENT);
        if (c == g_ui.status) SetTextColor(dc, g_ui.gameOk ? RGB(0, 128, 60) : RGB(190, 40, 40));
        if (c == g_ui.larpStatus) SetTextColor(dc, g_ui.larpOk ? RGB(0, 128, 60) : RGB(190, 40, 40));
        return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_WINDOW));
    }
    case WM_COMMAND: {
        const int id = LOWORD(wp);
        const int code = HIWORD(wp);
        if (id == IDC_GAME && (code == CBN_EDITCHANGE || code == CBN_SELCHANGE)) {
            if (code == CBN_SELCHANGE) {
                const LRESULT i = SendMessageW(g_ui.game, CB_GETCURSEL, 0, 0);
                if (i != CB_ERR) {
                    wchar_t buf[MAX_PATH * 2] = {};
                    SendMessageW(g_ui.game, CB_GETLBTEXT, static_cast<WPARAM>(i), reinterpret_cast<LPARAM>(buf));
                    SetWindowTextW(g_ui.game, buf);
                }
            }
            UpdateStatus();
        } else if (id == IDC_LARP && code == EN_CHANGE) {
            UpdateStatus();
        } else if (id == IDC_BROWSE) {
            const std::wstring p = PickPath(true, L"Pick your GTA VI folder (the one with game_scarlett_master.exe in it)");
            if (!p.empty()) SetWindowTextW(g_ui.game, p.c_str());
            UpdateStatus();
        } else if (id == IDC_LARPEXE) {
            const std::wstring p = PickPath(false, L"Pick your larp.exe or vodka.exe");
            if (!p.empty()) SetWindowTextW(g_ui.larp, p.c_str());
        } else if (id == IDC_LARPDIR) {
            const std::wstring p = PickPath(true, L"Pick your larp, VODKA or LarpNeo folder (or your source build)");
            if (!p.empty()) SetWindowTextW(g_ui.larp, p.c_str());
        } else if (id == IDC_INSTALL) {
            SetWindowTextW(g_ui.log, L"");
            HCURSOR old = SetCursor(LoadCursorW(nullptr, IDC_WAIT));
            g_ui.ins.modmee = SendMessageW(GetDlgItem(wnd, IDC_MODMEE), BM_GETCHECK, 0, 0) == BST_CHECKED;
            const bool ok = g_ui.ins.Install(Text(g_ui.game), Text(g_ui.larp));
            SetCursor(old);
            if (ok)
                MessageBoxW(wnd,
                            L"MaluX Menu is installed!\n\n1. Start larp / VODKA / LarpCity Neo the way you always do.\n2. Load your story save.\n"
                            L"3. Press F4 (controller: RB + D-pad left) for the menu.\n\nNot working? Start the game once, then open "
                            L"this installer again and press Check.",
                            kTitle, MB_OK | MB_ICONINFORMATION);
            else MessageBoxW(wnd, L"Something went wrong: read the lines marked \x2716 in the box below.", kTitle, MB_OK | MB_ICONWARNING);
        } else if (id == IDC_UNINSTALL) {
            if (MessageBoxW(wnd, L"Take MaluX Menu out? Your settings and logs are kept.", kTitle, MB_YESNO | MB_ICONQUESTION) == IDYES) {
                SetWindowTextW(g_ui.log, L"");
                g_ui.ins.Uninstall(Text(g_ui.game), Text(g_ui.larp));
            }
        } else if (id == IDC_CHECK) {
            SetWindowTextW(g_ui.log, L"");
            std::wstring g = Text(g_ui.game);
            if (!IsGameDir(g)) g = g_ui.ins.KnownGame();
            g_ui.ins.Check(g, Text(g_ui.larp));
        } else if (id == IDC_UPDATE) {
            EnableWindow(GetDlgItem(wnd, IDC_UPDATE), FALSE);
            AppendLog(Kind::Head, L"Asking GitHub for the latest MaluX Menu release ...", nullptr);
            RunThread(CheckThread, wnd);
        } else if (id == IDC_CLOSE) {
            DestroyWindow(wnd);
        }
        return 0;
    }
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(wnd, msg, wp, lp);
}

int RunWindow(HINSTANCE inst, int show, bool updated) {
    g_ui.updated = updated;
    // What an update left: the old installer, renamed. It may still be closing, so try for a moment.
    const std::wstring old = SelfPath() + L".old";
    for (int i = 0; i < 20 && IsFile(old) && !DeleteFileW(old.c_str()); ++i) Sleep(100);
    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);
    g_ui.ins.Init(L"");
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
    wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wc.hIconSm = wc.hIcon;
    wc.lpszClassName = L"ChievViSetup";
    RegisterClassExW(&wc);
    HDC dc = GetDC(nullptr);
    const int dpi = GetDeviceCaps(dc, LOGPIXELSY);
    ReleaseDC(nullptr, dc);
    RECT r{0, 0, MulDiv(600, dpi, 96), MulDiv(550, dpi, 96)};
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    AdjustWindowRect(&r, style, FALSE);
    const int w = r.right - r.left, h = r.bottom - r.top;
    HWND wnd = CreateWindowExW(0, wc.lpszClassName, kTitle, style, (GetSystemMetrics(SM_CXSCREEN) - w) / 2,
                               (GetSystemMetrics(SM_CYSCREEN) - h) / 2, w, h, nullptr, nullptr, inst, nullptr);
    ShowWindow(wnd, show);
    UpdateWindow(wnd);
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        if (IsDialogMessageW(wnd, &m)) continue;
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    return 0;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    const bool updated = argv && argc == 2 && std::wstring(argv[1]) == L"--updated";
    const int rc = argv && argc > 1 && !updated ? RunHeadless(argc, argv) : RunWindow(inst, show, updated);
    if (argv) LocalFree(argv);
    CoUninitialize();
    return rc;
}
