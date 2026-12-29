#include "host_menu_share.h"

#include <windows.h>

#include <atomic>
#include <cstdint>

#include "log.h"

namespace shvi::hostshare {
namespace {

constexpr std::uintptr_t kAddress = 0x5A524F580000ull;
constexpr std::uint32_t kMagic = 0x5A524F58u;

struct Page {
    std::atomic<std::uint32_t> magic, version, buttons, menuOpen, heartbeat;
};

Page* g_page = nullptr;
std::uint64_t g_nextLook = 0;
bool g_wasOpen = false;

Page* Find() {
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(reinterpret_cast<const void*>(kAddress), &mbi, sizeof(mbi)) != sizeof(mbi)) return nullptr;
    if (mbi.State != MEM_COMMIT || reinterpret_cast<std::uintptr_t>(mbi.BaseAddress) != kAddress ||
        (mbi.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE)) == 0 || mbi.RegionSize < sizeof(Page))
        return nullptr;
    auto* p = reinterpret_cast<Page*>(kAddress);
    return p->magic.load(std::memory_order_acquire) == kMagic ? p : nullptr;
}

}  // namespace

void Arm() {
    wchar_t v[8];
    // Clancy and mothercore (larp forks) read CLANCY_TRAINER / MOTHERCORE_TRAINER; the others LARP_TRAINER.
    for (const wchar_t* own : {L"CLANCY_TRAINER", L"MOTHERCORE_TRAINER"})
        if (!GetEnvironmentVariableW(own, v, 8)) SetEnvironmentVariableW(own, L"1");
    if (GetEnvironmentVariableW(L"LARP_TRAINER", v, 8) || GetEnvironmentVariableW(L"DARNER_TRAINER", v, 8)) return;
    SetEnvironmentVariableW(L"LARP_TRAINER", L"1");
}

void Update(bool menuOpen) {
    if (!g_page) {
        const std::uint64_t now = GetTickCount64();
        if (now < g_nextLook) return;
        g_nextLook = now + 3000;
        if ((g_page = Find()) == nullptr) return;
        SHVI_LOG("host menu page found (version %u): the host holds the pad's menu buttons while a menu is open",
                 g_page->version.load(std::memory_order_relaxed));
    }
    if (menuOpen) g_page->heartbeat.fetch_add(1, std::memory_order_release);
    if (menuOpen != g_wasOpen) {
        g_page->menuOpen.store(menuOpen ? 1u : 0u, std::memory_order_release);
        g_wasOpen = menuOpen;
    }
}

}  // namespace shvi::hostshare
