#pragma once
// GAME-SPECIFIC: GTA VI, Xbox build 1794606036 (1.0.2.1) only (image size 0x0B06D000).
//
// The game's three money containers (wallet, bank, stash), read and set through the game's own inventory code.
// Ported from Kerosene 0.10.1 src/wallet.cpp (MIT, Copyright (c) ACDevkit and the Kerosene contributors,
// https://github.com/ACDevkit/Kerosene), which credits KillianG/gta6-mod-sdk src/game/wallet.cpp (MIT) for the walk,
// the item checks and the HUD call, and letilav0/VISE plugins/vise-menu (MIT) for the same item, the addresses and the
// bucket hashes. LARP Trainer (Yoshi-233, GPL-3.0-or-later) set the stash through this same code; its "Set balance"
// for the stash is what Chiev VI's Money > Stash rows do.
//
// What keeps it from hurting anything (as in Kerosene): nothing is called unless the image has this build's size AND
// the first bytes of every game function used match; every call into the game and every raw read is under SEH, and a
// fault switches it off for the session; each cash item is checked before anything is written (its definition's type
// is the cash item, the amount is plausible); nothing runs until a menu row asks.
//
// Engine functions (bound in gta6_profile.cpp, plugin tick only):
//   VI_MONEY_BUCKET_SET(i32 bucket, i64 value) -> i32   bucket 0 wallet, 1 bank, 2 stash; makes it exactly `value`.
//                                                      0 ok, else a Result below (1 unsupported ... 7 faulted).
//   VI_MONEY_BALANCE(i32 which) -> i64                   the game's own getters: 0 cash, 1 bank, 2 stash, 3 total;
//                                                      < 0: a Result, negated.
#include <windows.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace shvi::gta6::kwallet {

enum Result : std::int32_t { Ok = 0, Unsupported, NoPlayer, NotReady, NoCashItem, Invalid, AtLimit, Faulted };
inline constexpr std::int32_t kNotGameThread = -7;
inline constexpr std::int64_t kBuckMeCap = 999999999;  // the most Kerosene puts in bank / stash (VISE's cap)
inline constexpr std::int64_t kWalletCap = 20000;      // pocket cash: the game caps it at $20,000 a character

inline constexpr std::uint32_t kImageSize = 0x0B06D000u;
inline constexpr std::uint32_t kMoneyItem = 0x7C407083u;  // joaat("currency_cash"): the item's type
inline constexpr std::uint32_t kBucketHash[3] = {0x96F2DE61u, 0x545AA73Au, 0xA1768710u};  // wallet, bank, stash
inline constexpr std::uint64_t kQtyOff = 0x18, kDefOff = 0x38, kDefHashOff = 0x08;
inline constexpr std::uint64_t kInfoRva = 0x0AB56E38;  // the local player's physical entity; +0x9C its ped handle
inline constexpr std::uint64_t kPedHandleOff = 0x9C;
inline constexpr std::uint64_t kEntityFromHandleRva = 0x050AB0D0;
inline constexpr std::uint64_t kBankRva = 0x00B7C910, kStashRva = 0x00B7C990, kCashRva = 0x00B7C9E0, kTotalRva = 0x00B7CA30;
inline constexpr std::uint64_t kReadyRva = 0x00129270;
inline constexpr std::uint64_t kCurrencyDefRva = 0x03338D40;
inline constexpr std::uint64_t kForEachRva = 0x02EB7360;
inline constexpr std::uint64_t kItemLookupRva = 0x02EB6CA0;
inline constexpr std::uint64_t kCopy16Rva = 0x008D04C0, kNoopRva = 0x00004380;
inline constexpr std::uint64_t kHudRva = 0x00B7CA60;

struct Sig { std::uint32_t rva; std::uint8_t b[12]; };
inline constexpr Sig kSigs[] = {
    {std::uint32_t(kHudRva), {0x48, 0x83, 0xEC, 0x48, 0x48, 0x8D, 0x44, 0x24, 0x40, 0x4C, 0x8D, 0x5C}},
    {std::uint32_t(kBankRva), {0x48, 0x83, 0xEC, 0x28, 0x48, 0x8B, 0x05, 0x1D, 0xA5, 0xFD, 0x09, 0x48}},
    {std::uint32_t(kStashRva), {0x48, 0x83, 0xEC, 0x28, 0x48, 0x8B, 0x05, 0x9D, 0xA4, 0xFD, 0x09, 0x48}},
    {std::uint32_t(kCashRva), {0x48, 0x83, 0xEC, 0x28, 0x48, 0x8B, 0x05, 0x4D, 0xA4, 0xFD, 0x09, 0x48}},
    {std::uint32_t(kTotalRva), {0x48, 0x83, 0xEC, 0x28, 0x48, 0x8B, 0x05, 0xFD, 0xA3, 0xFD, 0x09, 0x48}},
    {std::uint32_t(kReadyRva), {0x48, 0x89, 0xD0, 0x48, 0x85, 0xD2, 0x74, 0x0A, 0x89, 0xCA, 0x48, 0x89}},
    {std::uint32_t(kCurrencyDefRva), {0x56, 0x48, 0x8B, 0x05, 0x58, 0xE8, 0x87, 0x07, 0x48, 0x85, 0xC0, 0x74}},
    {std::uint32_t(kForEachRva), {0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x81, 0xEC, 0xF8, 0x00, 0x00, 0x00}},
    {std::uint32_t(kItemLookupRva), {0x56, 0x57, 0x66, 0x85, 0xD2, 0x74, 0x6D, 0x0F, 0xB7, 0xD2, 0xC1, 0xE2}},
    {std::uint32_t(kCopy16Rva), {0x48, 0x85, 0xC9, 0x74, 0x08, 0xC5, 0xF8, 0x10, 0x02, 0xC5, 0xF8, 0x11}},
    {std::uint32_t(kNoopRva), {0xC3, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC}},
    {std::uint32_t(kEntityFromHandleRva), {0x48, 0x83, 0xEC, 0x28, 0xE8, 0x17, 0x00, 0x00, 0x00, 0x48, 0x85, 0xC0}},
};

using BalanceFn = std::int64_t(__fastcall*)();
using ReadyFn = std::uint32_t(__fastcall*)(std::uint32_t id, std::uint64_t storage);
using CurrencyDefFn = void*(__fastcall*)(std::uint32_t hash);
using ForEachFn = void(__fastcall*)(std::uint64_t owner, void* definition, void* callback);
using ItemLookupFn = std::uint64_t(__fastcall*)(std::uint64_t items, std::uint16_t count, std::uint32_t type, std::uint32_t variant);
using HudFn = void(__fastcall*)(std::int64_t total, std::int64_t cash, std::int64_t stash, std::int64_t bank);
using EntityFn = std::uint64_t(__fastcall*)(std::uint32_t handle);

// The game's in-place callback object: a 0x50-byte buffer whose payload starts at the first 16-byte boundary,
// then invoke / copy / destroy pointers. invoke(payload, element, variant) returns nonzero to keep going.
struct alignas(16) Callback {
    void* payload[10];
    void* invoke;
    void* copy;
    void* destroy;
};
static_assert(offsetof(Callback, invoke) == 0x50, "callback layout");
static_assert(offsetof(Callback, destroy) == 0x60, "callback layout");

struct Scan {
    ItemLookupFn lookup;
    std::uint32_t count;
    std::uint64_t items[8];
};

inline std::uint64_t g_base = 0;
inline int g_state = 0;  // 0 not installed, 1 usable, -1 not usable
inline bool g_faulted = false;

inline bool Readable(std::uint64_t p, std::size_t n) {
    if (p < 0x10000 || p + n < p) return false;
    MEMORY_BASIC_INFORMATION mi;
    for (std::uint64_t q = p & ~0xFFFull; q < p + n; q += 0x1000)
        if (!VirtualQuery(reinterpret_cast<void*>(q), &mi, sizeof(mi)) || mi.State != MEM_COMMIT ||
            (mi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) || !(mi.Protect & 0xEE))
            return false;
    return true;
}
inline bool Writable(std::uint64_t p, std::size_t n) {
    if (p < 0x10000 || p + n < p) return false;
    MEMORY_BASIC_INFORMATION mi;
    for (std::uint64_t q = p & ~0xFFFull; q < p + n; q += 0x1000)
        if (!VirtualQuery(reinterpret_cast<void*>(q), &mi, sizeof(mi)) || mi.State != MEM_COMMIT ||
            (mi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) ||
            !(mi.Protect & (PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)))
            return false;
    return true;
}
inline bool Peek(std::uint64_t p, void* out, std::size_t n) {
    if (!Readable(p, n)) return false;
    std::memcpy(out, reinterpret_cast<const void*>(p), n);
    return true;
}

// Is this the build the addresses are for, and does every function start with the bytes recorded for it?
inline bool Install(std::uintptr_t base, std::size_t size) {
    g_base = base;
    g_state = -1;
    if (!base || size != kImageSize) {
        SHVI_LOG("gta6: wallet (Kerosene): image size %zX is not build 1.0.2.1; off", size);
        return false;
    }
    for (const Sig& s : kSigs) {
        std::uint8_t now[12] = {};
        if (!Peek(g_base + s.rva, now, 12) || std::memcmp(now, s.b, 12) != 0) {
            SHVI_LOG("gta6: wallet (Kerosene): locked: the bytes at RVA %08X don't match", s.rva);
            return false;
        }
    }
    g_state = 1;
    SHVI_LOG("gta6: wallet (Kerosene): bound (wallet, bank, stash)");
    return true;
}

// ---- guarded calls into the game. No C++ objects live in these functions (SEH rules).
inline bool GuardedBalance(std::uint64_t rva, std::int64_t* out) {
    __try {
        *out = reinterpret_cast<BalanceFn>(g_base + rva)();
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
inline bool GuardedHud(std::int64_t total, std::int64_t cash, std::int64_t stash, std::int64_t bank) {
    __try {
        reinterpret_cast<HudFn>(g_base + kHudRva)(total, cash, stash, bank);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
inline bool GuardedPed(std::uint64_t* out) {
    *out = 0;
    __try {
        const std::uint64_t info = *reinterpret_cast<const std::uint64_t*>(g_base + kInfoRva);
        if (!info) return false;
        const std::uint32_t handle = *reinterpret_cast<const std::uint32_t*>(info + kPedHandleOff);
        if (!handle) return false;
        *out = reinterpret_cast<EntityFn>(g_base + kEntityFromHandleRva)(handle);
        return *out != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *out = 0;
        return false;
    }
}
inline std::uint32_t __fastcall CollectItem(void* payload, std::uint64_t element, std::uint32_t variant) {
    Scan* scan = *static_cast<Scan**>(payload);
    const std::uint64_t list = *reinterpret_cast<const std::uint64_t*>(element + 0x08);
    const std::uint16_t count = *reinterpret_cast<const std::uint16_t*>(element + 0x10);
    const std::uint64_t item = scan->lookup(list, count, kMoneyItem, variant);
    if (item && scan->count < 8) scan->items[scan->count++] = item;
    return 1;
}
// 0 ok, 1 inventory not ready, 2 currency unknown, 3 fault.
inline int GuardedCollect(std::uint64_t ped, std::uint32_t bucketHash, Scan* scan) {
    __try {
        const std::uint32_t id = *reinterpret_cast<const std::uint32_t*>(ped + 0x0C);
        const std::uint64_t storage = *reinterpret_cast<const std::uint64_t*>(ped + 0x10);
        if (!reinterpret_cast<ReadyFn>(g_base + kReadyRva)(id, storage)) return 1;
        void* def = reinterpret_cast<CurrencyDefFn>(g_base + kCurrencyDefRva)(bucketHash);
        if (!def) return 2;
        Callback cb{};
        cb.payload[0] = scan;
        cb.invoke = reinterpret_cast<void*>(&CollectItem);
        cb.copy = reinterpret_cast<void*>(g_base + kCopy16Rva);
        cb.destroy = reinterpret_cast<void*>(g_base + kNoopRva);
        reinterpret_cast<ForEachFn>(g_base + kForEachRva)(ped, def, &cb);
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 3;
    }
}
inline bool GuardedWrite64(std::uint64_t address, std::int64_t value) {
    __try {
        *reinterpret_cast<volatile std::int64_t*>(address) = value;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
inline Result Fault(const char* where) {
    g_faulted = true;
    SHVI_LOG("gta6: wallet (Kerosene): %s faulted; money editing is off for this session", where);
    return Faulted;
}

// Make a bucket exactly `v` (Kerosene's apply with absolute = true). What the bucket holds now is what the game's own
// getter reports (cash for the wallet, bank for the bank); the wallet is held to kWalletCap, bank and stash to kBuckMeCap.
inline Result SetBucket(int bucket, std::int64_t v) {
    if (g_faulted) return Faulted;
    if (g_state <= 0 || bucket < 0 || bucket > 2) return Unsupported;
    if (v < 1) return Invalid;  // never 0: the game may delete an emptied item, and then there is nothing left to change
    const bool isWallet = bucket == 0;
    const std::int64_t limit = isWallet ? kWalletCap : kBuckMeCap;
    if (v > limit) v = limit;

    std::uint64_t ped = 0;
    if (!GuardedPed(&ped)) return NoPlayer;
    Scan scan{};
    scan.lookup = reinterpret_cast<ItemLookupFn>(g_base + kItemLookupRva);
    const int walked = GuardedCollect(ped, kBucketHash[bucket], &scan);
    if (walked == 3) return Fault("the inventory walk");
    if (walked != 0) return NotReady;
    if (scan.count == 0) return NoCashItem;

    // Every stack must be what we think it is before a byte is written.
    std::int64_t q[8] = {};
    for (std::uint32_t k = 0; k < scan.count; ++k) {
        std::uint64_t def = 0;
        std::uint32_t type = 0;
        if (!Peek(scan.items[k] + kDefOff, &def, 8) || !def || !Peek(def + kDefHashOff, &type, 4) || type != kMoneyItem ||
            !Peek(scan.items[k] + kQtyOff, &q[k], 8) || q[k] < 0 || q[k] > 1000000000000LL) {
            SHVI_LOG("gta6: wallet (Kerosene): blocked: a cash item failed its checks (type %08X)", type);
            return Invalid;
        }
    }
    const std::int64_t qty = q[0];
    std::int64_t sum = 0;
    for (std::uint32_t k = 0; k < scan.count; ++k) sum += q[k];
    std::int64_t now = qty;
    if (isWallet && !GuardedBalance(kCashRva, &now)) return Fault("the balance getter");
    if (bucket == 1 && !GuardedBalance(kBankRva, &now)) return Fault("the balance getter");
    const std::int64_t target = v;
    // Change the first stack by the difference. Bank and stash: when the amount is below what the other stacks hold,
    // they are lowered too (each keeps at least 1) so the total the game shows is the amount.
    std::int64_t nq[8] = {};
    for (std::uint32_t k = 0; k < scan.count; ++k) nq[k] = q[k];
    const std::int64_t delta = target - now;
    if (delta >= 0 || isWallet) {
        nq[0] = qty + delta;
        if (nq[0] < 1) return Invalid;
    } else {
        std::int64_t cut = -delta;
        for (int k = int(scan.count) - 1; k >= 0 && cut > 0; --k) {
            const std::int64_t take = std::min(nq[k] - 1, cut);
            if (take > 0) { nq[k] -= take; cut -= take; }
        }
        if (cut > 0) return Invalid;
    }
    for (std::uint32_t k = 0; k < scan.count; ++k) {
        if (nq[k] == q[k]) continue;
        if (!Writable(scan.items[k] + kQtyOff, 8) || !GuardedWrite64(scan.items[k] + kQtyOff, nq[k])) return Fault("the balance write");
    }
    std::int64_t cash = -1, bank = 0, stash = 0, total = 0;
    bool hud = false;
    if (GuardedBalance(kCashRva, &cash) && GuardedBalance(kBankRva, &bank) && GuardedBalance(kStashRva, &stash) &&
        GuardedBalance(kTotalRva, &total)) {
        // The "wallet updated" message is only posted for the wallet (after a bank change the screens showed about
        // double, Kerosene 2026-12-05).
        if (isWallet) hud = GuardedHud(total, cash, stash, bank);
    }
    SHVI_LOG("gta6: wallet (Kerosene): %s set %lld: %u item(s), stack %lld -> %lld; game cash %lld bank %lld stash %lld total %lld; HUD %s",
             isWallet ? "wallet" : bucket == 1 ? "bank" : "stash", static_cast<long long>(v), scan.count, static_cast<long long>(qty),
             static_cast<long long>(nq[0]), static_cast<long long>(cash), static_cast<long long>(bank), static_cast<long long>(stash),
             static_cast<long long>(total), hud ? "posted" : "not posted");
    return Ok;
}

// The game's own getters: 0 cash, 1 bank, 2 stash, 3 total. < 0: a Result, negated.
inline std::int64_t Balance(int which) {
    if (g_faulted) return -Faulted;
    if (g_state <= 0 || which < 0 || which > 3) return -Unsupported;
    static constexpr std::uint64_t kRvas[4] = {kCashRva, kBankRva, kStashRva, kTotalRva};
    std::uint64_t ped = 0;
    if (!GuardedPed(&ped)) return -NoPlayer;
    std::int64_t v = 0;
    if (!GuardedBalance(kRvas[which], &v)) return -Fault("the balance getter");
    return v;
}

}  // namespace shvi::gta6::kwallet
