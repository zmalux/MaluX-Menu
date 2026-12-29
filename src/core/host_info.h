// GENERIC. HostInfo for a hosted start: a host process (VIctory) that mapped the
// title image itself calls shvi_core's `victory_on_title_mapped` export with
// this struct before any title code runs (spec §6.1-6.2). The contract is the
// host's: it names no ScriptHook VI symbol. Header-only and pure.
#pragma once
#include "game_profile.h"
#include "pe.h"
#include "shvi/shvi.h"

#include <windows.h>

#include <cstdint>
#include <string>
#include <string_view>

namespace shvi {

struct VictoryTitleInfo {  // ABI with VIctory, version 1
    std::uint32_t struct_size;  // sizeof, for growth: larger is accepted
    std::uint32_t version;      // 1
    void* image_base;           // title exe as mapped
    std::uint64_t image_size;
    const wchar_t* exe_path;    // original path, e.g. ...\game_scarlett_master.exe
};
static_assert(sizeof(VictoryTitleInfo) == 32);

inline constexpr std::uint32_t kVictoryTitleInfoVersion = 1;

inline int ValidateTitleInfo(const VictoryTitleInfo* info) {
    if (!info) return SHVI_E_INVALID_ARG;
    if (info->struct_size < sizeof(VictoryTitleInfo)) return SHVI_E_ABI_MISMATCH;
    if (info->version != kVictoryTitleInfoVersion) return SHVI_E_ABI_MISMATCH;
    if (!info->image_base || !info->exe_path || !*info->exe_path) return SHVI_E_INVALID_ARG;
    return SHVI_OK;
}

// exe = the mapped image; exePath/exeName/exeDir from the original path (so
// <exeDir>\shvi\ lives next to the real exe); version from the image.
inline HostInfo HostInfoFromTitle(HMODULE base, std::wstring_view exePath) {
    HostInfo h;
    h.exe = base;
    h.exePath.assign(exePath);
    auto slash = h.exePath.find_last_of(L"\\/");
    h.exeDir = slash == std::wstring::npos ? std::wstring() : h.exePath.substr(0, slash);
    h.exeName = slash == std::wstring::npos ? h.exePath : h.exePath.substr(slash + 1);
    h.shviDir = h.exeDir + L"\\shvi";
    if (auto v = pe::GetModuleVersion(base)) h.version = *v;
    return h;
}

// Mods-folder start: larp and the larp forks (funk-larp, larp-amd, MiniXS, CNF, Luna, VODKA, Tequila, Neo keep larp's name;
// Clancy and mothercore rename it) and Darner map the title as a prepared copy named larp-image-<hash>.dll /
// clancy-image-<hash>.dll / mothercore-image-<hash>.dll / darner-image-<hash>[-p<hash>].dll. VIctory builds
// (VIctory-bogdy) name it victory-image-<hash>.dll; they have no mods folder, so the Chiev Launcher loads this DLL
// into them before they start.
inline bool StartsWithNoCase(std::wstring_view s, std::wstring_view prefix) {
    if (s.size() < prefix.size()) return false;
    for (std::size_t i = 0; i < prefix.size(); ++i) {
        wchar_t c = s[i];
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
        if (c != prefix[i]) return false;
    }
    return true;
}
inline bool IsLarpImageName(std::wstring_view baseName) {
    return StartsWithNoCase(baseName, L"larp-image-") || StartsWithNoCase(baseName, L"clancy-image-") ||
           StartsWithNoCase(baseName, L"mothercore-image-") || StartsWithNoCase(baseName, L"victory-image-") ||
           StartsWithNoCase(baseName, L"darner-image-");
}

// Tequila Native runs the prepared title as the process image. The loader
// may temporarily present the classic host's path and original image size.
// Check the build and code layout, plus the wrapper's two appended sections.
struct TitleLayout {
    DWORD timeDateStamp = 0;
    DWORD sizeOfImage = 0;
    DWORD textRva = 0;
    DWORD textSize = 0;
};

inline bool IsTequilaNative(const pe::Module& main, DWORD stamp, const TitleLayout& title) {
    if (!title.timeDateStamp || stamp != title.timeDateStamp || !title.sizeOfImage ||
        main.image.size < title.sizeOfImage || !title.textRva || !title.textSize) return false;
    const pe::Region game{main.image.begin, title.sizeOfImage};
    bool code = false, data = false, entry = false;
    for (const auto& s : main.sections) {
        if (s.range.begin < game.begin) return false;
        const auto rva = s.range.begin - game.begin;
        if (s.name == ".text")
            code = s.Executable() && rva == title.textRva && s.range.size == title.textSize &&
                   game.Contains(s.range.begin, s.range.size);
        if (s.name == ".pcdata") data = rva == title.sizeOfImage && s.range.size != 0;
        if (s.name == ".pctext") entry = rva > title.sizeOfImage && s.Executable() && s.range.size != 0;
    }
    return code && data && entry;
}

// The title exe from the host's command line (`larp.exe run "<game_exe>" --execute ...`,
// `darner.exe play "<game_exe>"`): the argument after the first `run` / `play`. Empty when there is none.
template <class Args>
std::wstring PickLarpTitleExe(const Args& args) {
    for (std::size_t i = 1; i + 1 < args.size(); ++i) {
        std::wstring_view a = args[i];
        if ((a.size() == 3 && StartsWithNoCase(a, L"run")) || (a.size() == 4 && StartsWithNoCase(a, L"play")))
            return std::wstring(args[i + 1]);
    }
    return {};
}

// A game folder written in a text file (shvi-game-dir.txt beside the core): first line, with any
// UTF-8 BOM, quotes, spaces and trailing slashes taken off.
inline std::wstring CleanGameDirLine(std::wstring_view s) {
    if (!s.empty() && s.front() == 0xFEFF) s.remove_prefix(1);
    if (auto nl = s.find_first_of(L"\r\n"); nl != std::wstring_view::npos) s = s.substr(0, nl);
    auto trim = [&] {
        while (!s.empty() && (s.front() == L' ' || s.front() == L'\t' || s.front() == L'"')) s.remove_prefix(1);
        while (!s.empty() && (s.back() == L' ' || s.back() == L'\t' || s.back() == L'"')) s.remove_suffix(1);
    };
    trim();
    while (s.size() > 3 && (s.back() == L'\\' || s.back() == L'/')) s.remove_suffix(1);
    return std::wstring(s);
}

}  // namespace shvi
