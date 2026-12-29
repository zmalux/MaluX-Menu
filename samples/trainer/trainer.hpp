// ScriptHook VI trainer: the mod-menu logic (no rendering, no D3D hook).
//
//   Trainer        a registry of features in categories (player, weapons, vehicle, teleport, time,
//                  weather, world, misc). Each feature names the natives it needs.
//   Refresh()      asks the host which of those natives are bound in the running build
//                  (ABI 1.5 native_exists) and enables only the features it can serve.
//   Tick()         once per frame from a script fiber: refreshes the player/vehicle context and
//                  re-applies the toggles that have to be held (every frame or every interval).
//   BuildMenu()    fills a shvi::ui::Menu; drawing is whatever ui::Backend the plugin picks.
//
// Natives are called through the generated NativeDB wrappers (shvi/natives_full.hpp). Every name has
// a confidence (shvi/natives_meta.inc). A feature is "experimental" when its weakest native is not at
// least corroborated by the code layout, or when the meaning of an argument is a guess; experimental
// features stay off until the user allows them (Settings).
//
// Story mode / offline only: the host's online guard still applies to every call made here.
#pragma once
#include <shvi/natives_full.hpp>
#include <shvi/shvi.hpp>
#include <shvi/ui.hpp>

#include "lang.hpp"

#include "clothes.hpp"
#include <algorithm>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#undef near
#undef far
#endif
#include <chrono>
#include <cmath>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace trainer {

namespace A = shvi::nativedb::all;
namespace AU = shvi::nativedb::_UNNAMED;
namespace AP = shvi::nativedb::PLAYER;
using shvi::nativedb::Vec3;
using Ref = shvi_entity_ref;

// ------------------------------------------------------------------ data
struct HashName {
    std::uint32_t hash;
    const char* name;
    int uses;
};
#include "trainer_data.inc"
#include "trainer_vehicle_names.inc"
#include "real_vehicle_names.inc"
#include "real_weapon_names.inc"
#include "trainer_ped_models.inc"
#include "trainer_weather_types.inc"
#include "trainer_icons.inc"
#include "trainer_interiors.inc"
namespace anims {  // the scenario animation table, from Kerosene (MIT, see the file's header and NOTICE)
struct AnimEntry {
    std::uint32_t hash;
    std::uint8_t group;
    const char* name;
};
#include "trainer_animations.inc"
inline constexpr int kCount = static_cast<int>(sizeof(kAnims) / sizeof(kAnims[0]));
inline constexpr int kGroupCount = static_cast<int>(sizeof(kGroups) / sizeof(kGroups[0]));
}  // namespace anims
#include "trainer_weapon_parts.inc"  // weapon parts by weapon (2026-12-11)

// Reads and writes of script objects the trainer does not own (the experimental task features). On MSVC
// they run under SEH; elsewhere there is no portable fault guard yet, so they are refused (return false)
// and those features report "unreadable" instead of risking a crash.
namespace guarded {
#if defined(_MSC_VER)
inline bool Copy(void* dst, std::uintptr_t src, std::size_t n) {
    __try {
        std::memcpy(dst, reinterpret_cast<const void*>(src), n);
        return true;
    } __except (1) {
        return false;
    }
}
inline bool Bump16(std::uintptr_t at) {
    __try {
        ++*reinterpret_cast<std::uint16_t*>(at);
        return true;
    } __except (1) {
        return false;
    }
}
inline bool Store32(std::uintptr_t at, std::uint32_t v) {
    __try {
        *reinterpret_cast<volatile std::uint32_t*>(at) = v;
        return true;
    } __except (1) {
        return false;
    }
}
#else
inline bool Copy(void*, std::uintptr_t, std::size_t) { return false; }
inline bool Bump16(std::uintptr_t) { return false; }
inline bool Store32(std::uintptr_t, std::uint32_t) { return false; }
#endif
}  // namespace guarded

enum class Conf : std::uint8_t { Verified = 0, Corroborated = 1, Inferred = 2, Guide = 3, Conflict = 4, Denied = 5, Unknown = 6 };

struct NativeMeta {
    const char* name;
    int conf;
};
inline constexpr NativeMeta kNativeMeta[] = {
#include <shvi/natives_meta.inc>
};

inline Conf ConfidenceOf(const char* name) {
    std::size_t lo = 0, hi = sizeof(kNativeMeta) / sizeof(kNativeMeta[0]);
    while (lo < hi) {
        std::size_t mid = (lo + hi) / 2;
        int c = std::strcmp(kNativeMeta[mid].name, name);
        if (c == 0) return static_cast<Conf>(kNativeMeta[mid].conf);
        if (c < 0) lo = mid + 1;
        else hi = mid;
    }
    return Conf::Unknown;
}
inline const char* ConfName(Conf c) {
    switch (c) {
        case Conf::Verified: return "verified";
        case Conf::Corroborated: return "corroborated";
        case Conf::Inferred: return "inferred";
        case Conf::Guide: return "guide";
        case Conf::Conflict: return "conflict";
        case Conf::Denied: return "denied";
        default: return "unknown";
    }
}

// Menyoo DX12's catalogues (menyoo_data.inc, generated from its names.json; MIT, see NOTICE), as FRO Trainer uses them.
struct MenyooPlace {
    const char* category;
    const char* name;
    float x, y, z;
};
struct MenyooOutfit {
    std::uint32_t hash;
    char gender;  // 'M' Jason's, 'F' Lucia's, 'U' either
    const char* name;
};
struct MenyooMorph {
    std::uint32_t expression;
    const char* region;
    const char* name;
    float min, max;
};
struct MenyooModCategory {
    const char* name;
    std::uint32_t hash;
};
struct MenyooItem {
    const char* group;  // wardrobe slot or tattoo zone
    const char* name;
    std::uint32_t item, category;
    char gender;  // 'M', 'F' or 'U'
};
#include "menyoo_data.inc"
#include "part_names.inc"

// Attribute ranks (Gym page): a port of gta6master (MIT, see NOTICE) as FRO Trainer has it. Neither project checked it
// in game. Four ranks 0..100; the rank command _0xC9441974E6FA0BD7 takes the character key and is called for attribute
// a and its pair a + kAttributePair; each attribute also has a "rank" and a "points" stat under the character's scope.
namespace attributes {
struct Character {
    const char* name;
    std::uint32_t key;    // joaat("jason") / joaat("lucia")
    std::uint32_t scope;  // joaat("charjason") / joaat("charlucia")
};
inline constexpr Character kJason{"Jason", 0x257E5BACu, 0x25350E5Cu};
inline constexpr Character kLucia{"Lucia", 0x2FE5AF54u, 0xB3634B85u};
inline const Character* CharacterOf(std::uint32_t hash) {
    if (hash == kJason.key || hash == 0x072B3FF4u) return &kJason;
    if (hash == kLucia.key || hash == 0xD058819Fu) return &kLucia;
    return nullptr;
}
// joaat of "healthmax", "staminamax", "meleestaminamax", "specialabilitymax"
inline constexpr std::uint32_t kItems[] = {0x9DCAFF51u, 0xBCE54899u, 0x5370CE85u, 0x3FCF821Au};
inline constexpr int kPair = 30;
inline constexpr std::uint32_t kStatRank = 0xE118B47Eu, kStatPoints = 0x87F41B44u;  // joaat("rank"), joaat("points")
struct StatId {
    std::uint32_t kind, item, scope;
    std::int32_t index;  // -1
};
static_assert(sizeof(StatId) == 16, "a stat id is 16 bytes");
}  // namespace attributes

// ------------------------------------------------------------------ helpers
inline bool Valid(const Ref& r) { return r.lo != 0 || r.hi != 0; }
inline bool Same(const Ref& a, const Ref& b) { return a.lo == b.lo && a.hi == b.hi; }
// Headings are radians in GTA VI: seen in game (3.8 for a forward vector at 219 degrees) and in the code of both natives.
inline constexpr float kRadToDeg = 57.29578f, kDegToRad = 0.017453292f;
inline Vec3 V(float x, float y, float z) { return Vec3{x, y, z, 0.0f}; }
inline Vec3 Add(const Vec3& a, const Vec3& b) { return V(a.x + b.x, a.y + b.y, a.z + b.z); }
inline Vec3 Mul(const Vec3& a, float s) { return V(a.x * s, a.y * s, a.z * s); }
inline float Dist2(const Vec3& a, const Vec3& b) {
    float dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
    return dx * dx + dy * dy + dz * dz;
}

// joaat of a lower-cased name: how the game hashes model, weapon and weather names.
inline std::uint32_t HashName32(std::string_view s) {
    std::uint32_t h = 0;
    for (char ch : s) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
        h += static_cast<std::uint8_t>(ch); h += h << 10; h ^= h >> 6;
    }
    h += h << 3; h ^= h >> 11; h += h << 15;
    return h;
}

// Cash carried, found the way the game's balance native (_0x816B3FF0E9A2B799) finds it, build 1794606036.
// The inventory manager (pointer at image+0xA922BD8) maps inventory ids to inventories: group count u32 at
// +0x77C8, groups at +0x77D0, a group = 16 control bytes then 16 slots {u32 id, u64 inventory}. An inventory
// holds its tag at +0x0C and its item map at +0x10 (group count +0x60, groups +0x68, slots {16-byte GUID,
// u64 item}). An item: amount +0x18, GUID +0x28, parent item +0x30, definition +0x38 (name hash at +0x08,
// category at +0x10), its slot in the parent +0x40. Jason (inventory 0xC0000003) shares the item map with
// another inventory: his cash is the "currency_cash" item filed under the container whose slot is his tag.
// Seen 2026-12-01: that item held the 10 $ on screen, another currency_cash item held 20 000 $ elsewhere.
// The GUID differs between saves (…B0F6 on 2026-11-29, …B0F8 now), so it is not a key.
// Lucia (inventory 0xC0000002) shares that item map; her cash is filed the same way under her own tag.
//
// The bank account (BuckMe "Compte courant"), matched on 2026-12-02 against the balance the game showed (48 609 $ =
// 5 983 + 42 626): a container of definition 0x33D93B8C ("bank_checking"), filed at slot 0xC83AE766 right under the
// root of that item map, holds parts (slot 0x58DD14DA) that each hold one currency_cash item. The balance is their
// sum. The game pays from the 0x26457C8E part first, then from the 0x33894998 part; a part whose item reaches 0 is
// removed. The account has a limit set by the BuckMe level (player guides: 15 000, 100 000, 500 000, 2 000 000 $).
// Seen in game on 2026-12-02, at the 100 000 $ level: with 1 999 994 017 $ in the 0x33894998 part, payments and
// ATM withdrawals that needed it were refused and the app showed "Solde maximum atteint"; with 44 899 $ or more in
// the 0x26457C8E part they were refused too; with 99 999 $ in the 0x33894998 part alone the app showed no warning,
// 499 000 $ brought it back, and lowering the amount made the account usable again in the same session.
// So the trainer writes the 0x33894998 part only, and never above the level the player picks.
namespace cash {
inline constexpr std::uint32_t kBuild = 1794606036u;
inline constexpr std::uintptr_t kManagerRva = 0xA922BD8;
inline constexpr std::uint32_t kJason = 0xC0000003u;
inline constexpr std::uint32_t kLucia = 0xC0000002u;
inline constexpr std::uint32_t kCap = 20000;  // the game's cap on cash carried
inline constexpr std::uint32_t kBankDef = 0x33D93B8Cu, kBankMainPart = 0x33894998u;
inline constexpr std::uint32_t kHolderSlot = 0xC83AE766u, kPartSlot = 0x58DD14DAu;
// The account's limit at each BuckMe level, lowest first. Above it, the game stops paying from the account.
inline constexpr std::uint64_t kBankLimits[] = {15000, 100000, 500000, 2000000};

template <class T>
inline bool Read(std::uintptr_t at, T& out) { return at > 0xFFFF && guarded::Copy(&out, at, sizeof(T)); }

// The value of the slot whose 32-bit key is `id`, in a map of `groups` groups of 16 slots of `slot` bytes.
inline std::uintptr_t MapFind32(std::uintptr_t groups, std::uint32_t count, std::size_t slot, std::uint32_t id,
                                std::size_t valueAt) {
    if (!groups || count == 0 || count > 4096) return 0;
    std::uint8_t g[16 + 16 * 24];
    for (std::uint32_t i = 0; i < count; ++i) {
        if (!guarded::Copy(g, groups + i * (16 + 16 * slot), 16 + 16 * slot)) return 0;
        for (int s = 0; s < 16; ++s) {
            if (g[s] & 0x80) continue;  // empty or deleted
            std::uint32_t key;
            std::uint64_t value;
            std::memcpy(&key, g + 16 + s * slot, 4);
            std::memcpy(&value, g + 16 + s * slot + valueAt, 8);
            if (key == id) return static_cast<std::uintptr_t>(value);
        }
    }
    return 0;
}

// Calls fn(item) for each currency_cash item in the item map of inventory `id` until fn returns true. `tag` gets
// the inventory's tag before the first call. False when the inventory or its map cannot be read.
template <class Fn>
inline bool ForEachCash(std::uintptr_t manager, std::uint32_t id, std::uint32_t& tag, Fn fn) {
    std::uint32_t invCount = 0, itemCount = 0;
    std::uint64_t invGroups = 0, items = 0, itemGroups = 0;
    if (!Read(manager + 0x77C8, invCount) || !Read(manager + 0x77D0, invGroups)) return false;
    std::uintptr_t inv = MapFind32(static_cast<std::uintptr_t>(invGroups), invCount, 16, id, 8);
    if (!inv || !Read(inv + 0x0C, tag) || !Read(inv + 0x10, items)) return false;
    if (!Read(static_cast<std::uintptr_t>(items) + 0x60, itemCount) ||
        !Read(static_cast<std::uintptr_t>(items) + 0x68, itemGroups) || itemCount == 0 || itemCount > 4096)
        return false;
    const std::uint32_t name = HashName32("currency_cash"), category = HashName32("currency");
    std::uint8_t g[16 + 16 * 24];
    for (std::uint32_t i = 0; i < itemCount; ++i) {
        if (!guarded::Copy(g, static_cast<std::uintptr_t>(itemGroups) + i * sizeof(g), sizeof(g))) return false;
        for (int s = 0; s < 16; ++s) {
            if (g[s] & 0x80) continue;
            std::uint64_t item;
            std::memcpy(&item, g + 16 + s * 24 + 16, 8);
            std::uint64_t def = 0;
            std::uint32_t defName = 0, defCategory = 0;
            if (!Read(static_cast<std::uintptr_t>(item) + 0x38, def) || !Read(static_cast<std::uintptr_t>(def) + 0x08, defName) ||
                !Read(static_cast<std::uintptr_t>(def) + 0x10, defCategory) || defName != name || defCategory != category)
                continue;
            if (fn(static_cast<std::uintptr_t>(item))) return true;
        }
    }
    return true;
}

// The amount field of inventory `id`'s carried cash, or 0. `manager` is the inventory manager.
inline std::uintptr_t Carried(std::uintptr_t manager, std::uint32_t id = kJason) {
    std::uintptr_t found = 0;
    std::uint32_t tag = 0;
    ForEachCash(manager, id, tag, [&](std::uintptr_t item) {
        std::uintptr_t at = item;
        for (int depth = 0; depth < 8; ++depth) {  // up the containers to the one filed under the tag
            std::uint64_t parent = 0;
            std::uint32_t slotHash = 0;
            if (!Read(at + 0x30, parent) || !parent) break;
            if (Read(static_cast<std::uintptr_t>(parent) + 0x40, slotHash) && slotHash == tag) {
                found = item + 0x18;
                return true;
            }
            at = static_cast<std::uintptr_t>(parent);
        }
        return false;
    });
    return found;
}

// The bank account: the sum of its parts, and the amount field of its main part (0 unless exactly one).
struct Bank {
    std::uint64_t total = 0;
    int parts = 0;
    std::uintptr_t main = 0;
};
inline Bank FindBank(std::uintptr_t manager) {
    Bank b;
    int mains = 0;
    std::uint32_t tag = 0;
    ForEachCash(manager, kJason, tag, [&](std::uintptr_t item) {
        std::uint64_t part = 0, holder = 0, root = 0, above = 1, partDef = 0, holderDef = 0, amount = 0;
        std::uint32_t partSlot = 0, holderSlot = 0, partName = 0, holderName = 0;
        // item <- part (slot kPartSlot) <- holder (definition kBankDef, slot kHolderSlot) <- root of the map
        if (!Read(item + 0x30, part) || !part || !Read(static_cast<std::uintptr_t>(part) + 0x30, holder) || !holder ||
            !Read(static_cast<std::uintptr_t>(holder) + 0x30, root) || !root ||
            !Read(static_cast<std::uintptr_t>(root) + 0x30, above) || above != 0)
            return false;
        if (!Read(static_cast<std::uintptr_t>(holder) + 0x38, holderDef) ||
            !Read(static_cast<std::uintptr_t>(holderDef) + 0x08, holderName) || holderName != kBankDef ||
            !Read(static_cast<std::uintptr_t>(holder) + 0x40, holderSlot) || holderSlot != kHolderSlot ||
            !Read(static_cast<std::uintptr_t>(part) + 0x40, partSlot) || partSlot != kPartSlot ||
            !Read(static_cast<std::uintptr_t>(part) + 0x38, partDef) ||
            !Read(static_cast<std::uintptr_t>(partDef) + 0x08, partName) || !Read(item + 0x18, amount))
            return false;
        b.total += amount;
        ++b.parts;
        if (partName == kBankMainPart) b.main = item + 0x18, ++mains;
        return false;
    });
    if (mains != 1) b.main = 0;
    return b;
}

// Base of the title image (the mapped exe whose PE timestamp is `build`), or 0.
inline std::uintptr_t GameImage(std::uint32_t build) {
#ifdef _WIN32
    static std::uintptr_t cached = 0;
    if (cached) return cached;
    MEMORY_BASIC_INFORMATION m{};
    for (std::uintptr_t a = 0x10000; VirtualQuery(reinterpret_cast<void*>(a), &m, sizeof(m));) {
        std::uintptr_t base = reinterpret_cast<std::uintptr_t>(m.BaseAddress);
        if (m.Type == MEM_IMAGE && m.AllocationBase == m.BaseAddress && m.State == MEM_COMMIT &&
            !(m.Protect & (PAGE_NOACCESS | PAGE_GUARD))) {
            IMAGE_DOS_HEADER dos{};
            IMAGE_NT_HEADERS64 nt{};
            if (Read(base, dos) && dos.e_magic == IMAGE_DOS_SIGNATURE && dos.e_lfanew > 0 && dos.e_lfanew < 0x1000 &&
                Read(base + static_cast<std::uintptr_t>(dos.e_lfanew), nt) && nt.Signature == IMAGE_NT_SIGNATURE &&
                nt.FileHeader.TimeDateStamp == build)
                return cached = base;
        }
        std::uintptr_t next = base + m.RegionSize;
        if (next <= a) break;
        a = next;
    }
#else
    (void)build;
#endif
    return 0;
}
}  // namespace cash
#include "trainer_vehmods.inc"

// The parts the game keeps on a weapon object, build 1794606036 (read 2026-12-11 for the weapon parts page; the
// parts natives _0x7EB4D8252084C7E1 add / _0x6F96CA1470CDD36D remove go the same way): the object handle gives the
// entity (0x133BBD0, takes a pointer to the 16-byte handle), [entity+0x9C] gives the weapon record (0x4F39FD0),
// [record+0x1F08] the parts component: count u32 at +0x1C4, 8-byte item entries from +0x1C8, kept sorted by slot.
// An item entry: definition at +0x10 (slot hash at +0x0C), name hash at +0x20. The list holds one part per slot:
// an add whose slot is taken is dropped without a word, so a part is swapped by taking the old one off first.
// Seen in game: taking off the barrel and the suppressor made them vanish from the rifle at once.
namespace wparts {
inline constexpr std::uintptr_t kEntityRva = 0x133BBD0, kRecordRva = 0x4F39FD0;
inline constexpr std::uintptr_t kItemsRva = 0xA922F88, kItemPoolRva = 0xAB83EC0;  // item database (see itemdump)
struct Part { std::uint32_t hash, slot; };

#if defined(_WIN32) && defined(_MSC_VER)
inline int SehParts(std::uintptr_t image, const std::uint64_t* handle, Part* out, int cap) {
    __try {
        const auto* fr = reinterpret_cast<const std::uint8_t*>(image + kEntityRva);
        const auto* fa = reinterpret_cast<const std::uint8_t*>(image + kRecordRva);
        if (fr[0] != 0x56 || fr[1] != 0x48 || fr[2] != 0x83 || fr[3] != 0xEC) return -1;  // push rsi; sub rsp
        if (fa[0] != 0x89 || fa[1] != 0xC8) return -1;                                      // mov eax, ecx
        const std::uintptr_t ent = reinterpret_cast<std::uintptr_t (*)(const std::uint64_t*)>(image + kEntityRva)(handle);
        if (!ent) return -2;
        const std::uintptr_t rec =
            reinterpret_cast<std::uintptr_t (*)(std::uint32_t)>(image + kRecordRva)(*reinterpret_cast<const std::uint32_t*>(ent + 0x9C));
        if (!rec) return -3;
        const std::uintptr_t comp = *reinterpret_cast<const std::uintptr_t*>(rec + 0x1F08);
        if (!comp) return -4;
        const std::uint32_t n = *reinterpret_cast<const std::uint32_t*>(comp + 0x1C4);
        if (n > 256) return -5;
        int got = 0;
        for (std::uint32_t i = 0; i < n && got < cap; ++i) {
            const std::uintptr_t e = *reinterpret_cast<const std::uintptr_t*>(comp + 0x1C8 + i * 8);
            if (!e) continue;
            const std::uintptr_t def = *reinterpret_cast<const std::uintptr_t*>(e + 0x10);
            out[got].hash = *reinterpret_cast<const std::uint32_t*>(e + 0x20);
            out[got].slot = def ? *reinterpret_cast<const std::uint32_t*>(def + 0x0C) : 0;
            ++got;
        }
        return got;
    } __except (1) { return -9; }
}
#endif

// The parts on the weapon object `handle` (lo, hi), or false when they cannot be read on this build.
inline bool Current(std::uint64_t lo, std::uint64_t hi, std::vector<Part>& out) {
    out.clear();
#if defined(_WIN32) && defined(_MSC_VER)
    const std::uintptr_t image = cash::GameImage(cash::kBuild);
    if (!image) return false;
    const std::uint64_t h[2] = {lo, hi};
    Part buf[256];
    const int n = SehParts(image, h, buf, 256);
    if (n < 0) return false;
    out.assign(buf, buf + n);
    return true;
#else
    (void)lo; (void)hi;
    return false;
#endif
}

// A finish or material part from the item database (the parts page offers them for every weapon).
struct Look { std::uint32_t hash; bool material; };
// Slot hashes: joaat("weaponmodslot_" + name). FD5AC13D is unnamed (the "Modelo tático ..." finishes).
inline bool IsFinishSlot(std::uint32_t s) {
    return s == 0xFD5AC13Du || s == 0x8357FA5Au /*finish*/ || s == 0x6915AB38u /*camo*/ || s == 0xBB597CADu /*paint*/ ||
           s == 0xE750DD44u /*livery*/ || s == 0x2C22135Bu /*skin*/ || s == 0xFE5084EAu /*tint*/;
}
inline bool IsMaterialSlot(std::uint32_t s) {
    switch (s) {  // weaponmodslot_material[_wood|_metal|_polymer|_plastic|_body|_frame|_receiver|_furniture|_grip|_stock|_slide|_barrel|_handguard|_finish|_paint|_camo]
        case 0x61F20AB9u: case 0x3AFDC8ECu: case 0x75E661A1u: case 0xF8E71BADu: case 0x52C97059u: case 0x6DC2E2F9u:
        case 0xB60A3F9Au: case 0xE75542F7u: case 0x2AEA909Eu: case 0x8980CEFFu: case 0x1D2F9745u: case 0xFAED5392u:
        case 0x6D6F234Au: case 0x02127C48u: case 0xE1B6B43Bu: case 0x140A620Fu: case 0x5091A979u: return true;
        default: return false;
    }
}
#ifdef _WIN32
// True when [at, at+n) is committed readable memory without a guard page (a guard page hit breaks the game later).
// The last region asked about is kept: the item database lies in a few regions, so this asks Windows a few times only
// (asking for every item froze the parts page for seconds, 2026-12-12).
inline bool Readable(std::uintptr_t at, std::size_t n) {
    static std::uintptr_t okFrom = 0, okTo = 0;
    if (at >= okFrom && at + n <= okTo) return true;
    MEMORY_BASIC_INFORMATION m{};
    if (at < 0x10000 || !VirtualQuery(reinterpret_cast<void*>(at), &m, sizeof(m)) || m.State != MEM_COMMIT) return false;
    if (m.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return false;
    if (!(m.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE))) return false;
    okFrom = reinterpret_cast<std::uintptr_t>(m.BaseAddress);
    okTo = okFrom + m.RegionSize;
    return at + n <= okTo;
}
#endif
// One pass over the item database: the slot of every weapon part, and the finish and material parts.
struct Index {
    bool built = false;
    std::unordered_map<std::uint32_t, std::uint32_t> slot;
    std::vector<Look> looks;
};
inline Index& Parts() {
    static Index ix;
#ifdef _WIN32
    if (ix.built) return ix;
    const std::uintptr_t image = cash::GameImage(cash::kBuild);
    std::uint64_t mgr = 0, pool = 0, offs = 0;
    std::uint32_t n = 0;
    if (!image || !cash::Read(image + kItemsRva, mgr) || !cash::Read(image + kItemPoolRva, pool) || !mgr || !pool) return ix;
    if (!cash::Read(static_cast<std::uintptr_t>(mgr) + 0x14, n) || !cash::Read(static_cast<std::uintptr_t>(mgr) + 0x18, offs) ||
        !offs || n == 0 || n > 200000 || !Readable(static_cast<std::uintptr_t>(offs), n * 4u))
        return ix;
    std::vector<std::uint32_t> off(n);
    if (!guarded::Copy(off.data(), static_cast<std::uintptr_t>(offs), n * 4u)) return ix;
    for (std::uint32_t o : off) {
        if (!o) continue;
        const std::uintptr_t e = static_cast<std::uintptr_t>(pool) + o;
        std::uint8_t head[0x28];
        if (!Readable(e, sizeof(head)) || !guarded::Copy(head, e, sizeof(head)) || head[0x19] != 1) continue;
        std::uint64_t def = 0;
        std::uint32_t key = 0, d[2] = {};
        std::memcpy(&def, head + 0x10, 8);
        std::memcpy(&key, head + 0x20, 4);
        if (!def || !Readable(static_cast<std::uintptr_t>(def) + 0x08, 8) || !guarded::Copy(d, static_cast<std::uintptr_t>(def) + 0x08, 8))
            continue;
        if (d[0] != key) continue;  // a part's definition names it; other items have something else there
        ix.slot[key] = d[1];
        if (IsFinishSlot(d[1])) ix.looks.push_back({key, false});
        else if (IsMaterialSlot(d[1])) ix.looks.push_back({key, true});
    }
    ix.built = !ix.slot.empty();
#endif
    return ix;
}
// Every finish and material part in the item database (empty until the database is there).
inline const std::vector<Look>& Looks() { return Parts().looks; }
// The slot of the part item `hash`, or 0.
inline std::uint32_t SlotOf(std::uint32_t hash) {
    const Index& ix = Parts();
    const auto it = ix.slot.find(hash);
    return it == ix.slot.end() ? 0 : it->second;
}
}  // namespace wparts

// First-person view: a script camera at the player's eyes that turns with the gameplay camera. The idea is
// Z-ROX's "First Person Toggle" (GPL-3.0); none of its code is used, and every place below was read in the
// 1.0.2.1 executable.
//   - The natives that set up and move a camera (SET_CAM_*, ATTACH_CAM_TO_ENTITY, DOES_CAM_EXIST,
//     IS_CAM_RENDERING) only look the camera up by its handle in the script camera director: they work
//     from the trainer.
//   - CREATE_CAMERA and DESTROY_CAM do not. They file the camera with the calling script's resources
//     (0x140A54D90 reads the current script thread, 0x140D3B910 calls through it). The trainer runs outside
//     any script, so they would call through a null pointer. RENDER_SCRIPT_CAMS goes through the script
//     director's override, which only forwards inside a script's update.
// So the camera is made, shown and removed by the director's own functions, under the script lock that
// every command handler takes. Nothing is called unless the bytes of each function are as read.
//
// CreateCamera first refuses (-1) unless a byte the game raises while its scripts run is 1 (0x14AB7F998: set
// by the update step 0x1429ECEC0, cleared by 0x1429ED340). The trainer ticks outside that window: in game on
// 2026-12-02 every try was refused with it at 0. So, as Z-ROX does, the call enters the function after that
// test, with the frame its prologue builds (CreateEntry). What the test guards against is the camera list
// changing while the camera update reads it; the camera is made once when the option is switched on.
namespace fpcam {
inline constexpr std::uint32_t kBuild = 1794606036u;
inline constexpr std::uint32_t kDefaultScripted = 0x019286A9u;  // joaat("DEFAULT_SCRIPTED_CAMERA"): the camera metadata
inline constexpr int kOff = 3;                                   // director render state: 0 in, 1 on, 2 out, 3 off
inline constexpr std::uintptr_t kDirectorGlobal = 0x99FECF0;     // the script camera director (what kDirector reads)
inline constexpr std::uintptr_t kScriptLock = 0xAAD44E0;         // the lock every command handler takes (recursive)
inline constexpr std::uintptr_t kRenderState = 0x258;            // u32 in the director
inline constexpr std::uintptr_t kCreateBody = 0x0F;              // in kCreate: the code after the script-window test

struct Site {
    std::uintptr_t rva;
    std::uint8_t bytes[32];
    std::size_t n;
};
inline constexpr Site kDirector{0x4EE7630, {0x48, 0x8B, 0x05, 0xB9, 0x76, 0xB1, 0x04, 0xC3}, 8};  // mov rax,[rip+X]; ret
// i32 CreateCamera(director, u32 metadata): handle, or -1. push rsi; push rdi; sub rsp,28h; cmp byte [rip+X],1;
// jne; then the body: mov rdi,rcx; mov ecx,edx; mov edx,0FE12CE88h; call (the camera factory).
inline constexpr Site kCreate{0x5A734C0,
                              {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x80, 0x3D, 0xCB, 0xC4, 0x10, 0x05, 0x01, 0x75, 0x66,
                               0x48, 0x89, 0xCF, 0x89, 0xD1, 0xBA, 0x88, 0xCE, 0x12, 0xFE, 0xE8},
                              26};
// Its only way out: add rsp,28h; pop rdi; pop rsi; ret (the -1 path jumps here too).
inline constexpr Site kCreateEnd{0x5A7352E, {0x48, 0x83, 0xC4, 0x28, 0x5F, 0x5E, 0xC3}, 7};
// void DestroyCamera(director, i32 handle)
inline constexpr Site kDestroy{0x57F3240, {0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x48, 0x89, 0xCE, 0x89, 0xD1, 0xE8}, 13};
// void StartRendering(director, u32 blend ms, u8): state 1 at once when the blend is 0
inline constexpr Site kStart{0x5B7EDC0,
                             {0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x85, 0xD2, 0x75, 0x15, 0xC7, 0x81, 0x58, 0x02, 0x00, 0x00, 0x01},
                             21};
// void StopRendering(director, u32 blend ms, u8): state 3 at once when the blend is 0
inline constexpr Site kStop{0x18EDFA0,
                            {0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x28, 0x85, 0xD2, 0x75, 0x17, 0xC7, 0x81, 0x58, 0x02, 0x00, 0x00, 0x03},
                            23};
// Lock enter / leave (the bytes stop before enter's gs:[58h] read, which a host may rewrite).
inline constexpr Site kLockEnter{0x0004B40, {0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x28, 0x8B, 0x69, 0x1C, 0x48, 0x8B, 0x19}, 18};
inline constexpr Site kLockLeave{0x4D9DAB0, {0x48, 0x8B, 0x01, 0xFF, 0x49, 0x10, 0x75}, 7};

// What the feature needs from the camera director. Tests replace it.
struct Engine {
    std::function<std::string()> problem;       // why a camera cannot be made now, or empty
    std::function<int(std::uint32_t)> create;   // a camera from this metadata: its handle, or < 0
    std::function<void(int)> destroy;
    std::function<void(bool)> render;           // true: the active script camera takes the screen at once
    std::function<int()> state;                 // the director's render state, -1 when unknown
};

inline bool Matches(std::uintptr_t image, const Site& s) {
    std::uint8_t b[24] = {};
    return guarded::Copy(b, image + s.rva, s.n) && std::memcmp(b, s.bytes, s.n) == 0;
}

#if defined(_MSC_VER)
// entry(director, metadata, body): builds CreateCamera's frame (push rsi; push rdi; sub rsp,28h), then jumps
// to `body`. The body ends with the function's own epilogue, which returns to entry's caller. Nine bytes in
// a page of their own, made executable once.
using EntryFn = int (*)(std::uintptr_t, std::uint32_t, std::uintptr_t);
inline EntryFn CreateEntry() {
    static const EntryFn entry = []() -> EntryFn {
        static const std::uint8_t code[] = {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x41, 0xFF, 0xE0};  // ...; jmp r8
        void* p = VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!p) return nullptr;
        std::memcpy(p, code, sizeof(code));
        DWORD old = 0;
        if (!VirtualProtect(p, 4096, PAGE_EXECUTE_READ, &old)) return nullptr;
        FlushInstructionCache(GetCurrentProcess(), p, sizeof(code));
        return reinterpret_cast<EntryFn>(p);
    }();
    return entry;
}
using DestroyFn = void (*)(std::uintptr_t, int);
using RenderFn = void (*)(std::uintptr_t, std::uint32_t, std::uint8_t);
using LockFn = void (*)(std::uintptr_t);
// A fault inside the game's function must not leave the script lock held: the callers leave it after these.
inline int GuardedCreate(EntryFn entry, std::uintptr_t dir, std::uint32_t meta, std::uintptr_t body) {
    __try {
        return entry(dir, meta, body);
    } __except (1) {
        return -2;
    }
}
inline bool GuardedDestroy(DestroyFn f, std::uintptr_t dir, int handle) {
    __try {
        f(dir, handle);
        return true;
    } __except (1) {
        return false;
    }
}
inline bool GuardedRender(RenderFn f, std::uintptr_t dir) {
    __try {
        f(dir, 0, 1);
        return true;
    } __except (1) {
        return false;
    }
}
#endif

// The game's own functions, found once in the title image (build kBuild only).
inline Engine RealEngine() {
    struct Live {
        bool looked = false;
        std::uintptr_t image = 0;  // 0: not this build, or a function is not as read
    };
    auto live = std::make_shared<Live>();
    auto image = [live]() -> std::uintptr_t {
        if (!live->looked) {
            std::uint32_t build = shvi::api() && shvi::api()->game_build ? shvi::api()->game_build() : 0;
            if (build == 0) return 0;  // the host does not know yet: look again later
            live->looked = true;
            std::uintptr_t img = build == kBuild ? cash::GameImage(build) : 0;
            bool ok = img != 0;
            for (const Site* s : {&kDirector, &kCreate, &kCreateEnd, &kDestroy, &kStart, &kStop, &kLockEnter, &kLockLeave})
                ok = ok && Matches(img, *s);
            live->image = ok ? img : 0;
        }
        return live->image;
    };
    auto director = [image]() -> std::uintptr_t {
        std::uint64_t d = 0;
        std::uintptr_t img = image();
        return img && cash::Read(img + kDirectorGlobal, d) ? static_cast<std::uintptr_t>(d) : 0;
    };
    Engine e;
    e.problem = [image, director]() -> std::string {
        std::uintptr_t img = image();
        if (!img) return "this game build is not supported, or its camera functions are not as read";
        if (!director()) return "the game's script camera director is not there yet";
#if defined(_MSC_VER)
        if (!CreateEntry()) return "no executable page for the camera call";
#endif
        return {};
    };
#if defined(_MSC_VER)
    // Runs `fn` on the director under the script lock; false when anything is missing or faults.
    auto locked = [image, director](auto&& fn) -> bool {
        std::uintptr_t img = image(), dir = director();
        if (!img || !dir) return false;
        reinterpret_cast<LockFn>(img + kLockEnter.rva)(img + kScriptLock);
        bool ok = fn(img, dir);
        reinterpret_cast<LockFn>(img + kLockLeave.rva)(img + kScriptLock);
        return ok;
    };
    e.create = [locked](std::uint32_t meta) {
        int h = -3;
        locked([&](std::uintptr_t img, std::uintptr_t dir) {
            h = GuardedCreate(CreateEntry(), dir, meta, img + kCreate.rva + kCreateBody);
            return h >= 0;
        });
        return h;
    };
    e.destroy = [locked](int handle) {
        locked([&](std::uintptr_t img, std::uintptr_t dir) { return GuardedDestroy(reinterpret_cast<DestroyFn>(img + kDestroy.rva), dir, handle); });
    };
    e.render = [locked](bool on) {
        locked([&](std::uintptr_t img, std::uintptr_t dir) {
            return GuardedRender(reinterpret_cast<RenderFn>(img + (on ? kStart.rva : kStop.rva)), dir);
        });
    };
#else
    e.create = [](std::uint32_t) { return -3; };
    e.destroy = [](int) {};
    e.render = [](bool) {};
#endif
    e.state = [director]() {
        std::uint32_t s = 0;
        std::uintptr_t dir = director();
        return dir && cash::Read(dir + kRenderState, s) ? static_cast<int>(s) : -1;
    };
    return e;
}
}  // namespace fpcam

// "name" or "0xHEX" -> hash (a user list entry)
inline std::uint64_t ParseHashEntry(const std::string& e) {
    if (e.size() > 2 && e[0] == '0' && (e[1] == 'x' || e[1] == 'X')) return std::strtoull(e.c_str() + 2, nullptr, 16);
    // "name  0xKEY": a display name followed by the 64-bit key (names alone do not resolve in GTA VI)
    std::size_t k = e.rfind(" 0x");
    if (k != std::string::npos) return std::strtoull(e.c_str() + k + 3, nullptr, 16);
    return HashName32(e);
}
inline std::uint64_t PackXY(const Vec3& v) { return shvi_f2u(v.x) | (shvi_f2u(v.y) << 32); }

// GTA VI model keys are 64 bits and neither half is the name's joaat (model info +0x68 holds that) (seen in game
// 2026-11-26: the player's model is 0x6B13B6B43F959856; IS_MODEL_A_PED is 1 for it and 0 for 0x3F959856). The
// generated wrappers type models as a 32-bit Hash and drop the high half, so model natives go through these.
using ModelKey = std::uint64_t;
inline ModelKey ModelOf(const Ref& r) {
    return shvi::invoke<std::uint64_t>(shvi::sdk::EngineHash("GET_ENTITY_MODEL"), r.lo, r.hi);
}
inline bool ModelQuery(std::string_view native, ModelKey m) {
    return (shvi::invoke<std::uint64_t>(shvi::sdk::EngineHash(native), m) & 0xFF) != 0;
}

// Async natives build a script Task before they do anything and take its type as their last argument:
// a token for Task<T> in the calling script program's type space. A plugin is not a script program.
// Both built-in types were tried in game on 2026-11-25 and neither works:
//   0x8000002F  System.Threading.Tasks.Task`1 (run 8): the native returned a task, and seconds later the
//               garbage collector crashed on it. An object of the open generic type has no runtime type.
//   0x8000002E  System.Threading.Tasks.Task (run 9): the native faulted inside task setup; the game exited.
// So these calls need a real instantiated Task<T> from a loaded program. The way to get one is to call the
// game's own script wrappers (module "native": func_018247 creates a ped, func_01BE38 an object) through
// the VM instead of the native. Until the hook can call script functions, the features are blocked.
inline constexpr std::int32_t kTaskTypeToken = static_cast<std::int32_t>(0x8000002Eu);
// Argument forms: where a native takes flags whose meaning is not known, the trainer passes the form shipped
// scripts use most (tally of literal call sites, 2026-11-25). SET_WEATHER_TYPE only worked in game in that form.
inline constexpr const char* kAsyncBlocked = "needs a script-side Task<T>: crashed the game in runs 8 and 9";
// Weapons by name: every WEAPONSPEC_<class>_<model>_DEFAULT of nativedb names/weapons.tsv (generated from the game
// files, with the game's English display names), animals left out, plus a few joaat matches. `uses` is the group
// index in WeaponGroups().
inline constexpr HashName kWeaponPicks[] = {
    {0x63701876u, "Duke 1922", 0},
    {0x29EB8AE0u, "Fairview Kalinga .50", 0},
    {0x362C337Eu, "Girardi ES9", 0},
    {0x5875B5DCu, "Klose K17", 0},
    {0x9FCAD864u, "Schlamm DRX", 0},
    {0xA0F6D6A7u, "Scorpio Nipper .38", 0},
    {0x63900E61u, "Duke Mustang .357", 1},
    {0xB0942FB7u, "Hawk & Little .38", 1},
    {0x796A1F2Au, "Hawk & Little Morgan", 1},
    {0xA96D4140u, "Scorpio Akulus", 1},
    {0x40C2BFB8u, "Wortham WCR1", 1},
    {0x78F78BADu, "AdB PD-90", 2},
    {0x5EA6E528u, "BZI Vatra", 2},
    {0x3B209582u, "Deever Tech DSG", 2},
    {0x42A2194Au, "Schlamm DW-9", 2},
    {0x9B877501u, "Vom Feuer VF5", 2},
    {0x241C85A2u, "Wortham W-10", 2},
    {0x817F229Bu, "Zhang Wu Type 9", 2},
    {0xD20C3144u, "AdB FRA", 3},
    {0x298D4E30u, "Duke 556", 3},
    {0xE685E32Fu, "Hawk & Little Mediator", 3},
    {0x1CDD313Eu, "Hillinger Heathen", 3},
    {0xACBF3E81u, "Hillinger M306", 3},
    {0x5DD5E66Du, "Kozlov KZ-59", 3},
    {0xB371B958u, "Vom Feuer VF-G1", 3},
    {0x77080F3Eu, "Wortham W-14", 3},
    {0x5694B416u, "Wortham W-22", 3},
    {0xF238661Cu, "Fortune & Son Moreland 850", 4},
    {0x2E40179Cu, "Girardi AZ1200", 4},
    {0xA4C51AAEu, "Girardi Super400", 4},
    {0x8A47693Cu, "Goodwin Comshot 12", 4},
    {0x62315124u, "Kozlov KVGA-12", 4},
    {0x6EE185ACu, "Mason & Keen Longshot", 4},
    {0x3A7F4DE1u, "Shrewsbury Drifter", 4},
    {0xF6F083A9u, "Fairview FF-50", 5},
    {0x2F824957u, "Fairview FF-SR", 5},
    {0x13A8DC79u, "Fortune & Son Laird 350", 5},
    {0x3DB03763u, "Shrewsbury SM-69", 5},
    {0xD1882243u, "AdB M350", 6},
    {0xF2FB85F4u, "Goodwin LMG 6", 6},
    {0x7115D13Au, "Deever Tech GLR40", 7},
    {0x1FEF3CBDu, "Hauners H-AT", 7},
    {0x9A605B86u, "Hillinger Boomer", 7},
    {0x82ACE2D4u, "Flash Grenade", 8},
    {0xC24E18BFu, "Frag Grenade", 8},
    {0x517AB3F0u, "Molotov", 8},
    {0x25EAE03Cu, "Sticky Bomb", 8},
    {0xCECD88ABu, "Flare gun", 9},
    {0xF591E1D5u, "Stun gun", 9},
    {0x29E48687u, "Baseball Bat", 10},
    {0xE9578D10u, "Brass Knuckles", 10},
    {0x6B992EEEu, "Hunting Knife", 10},
    {0xED6E6008u, "Machete", 10},
    {0x25DCBACCu, "Pool Cue", 10},
    {0x673FE88Au, "Golfclub", 10},
    {0xDFD9E0BAu, "Hammer", 10},
    {0xE107D85Au, "Pipewrench", 10},
    {0xF575FF13u, "Switchblade", 10},
    {0x0208AC5Fu, "Golf Club (golf driver)", 11},
    {0x2B14D923u, "Golf Club (golf iron)", 11},
    {0x1D1EABBBu, "Golf Club (golf putter)", 11},
    {0x6D3C24F6u, "Golf Club (golf wedge)", 11},
    {0xD17E2826u, "Metal Detector", 11},
    {0xA6023444u, "Camera", 11},
    {0xEBA4BBDEu, "Flashlight", 11},
    {0x74FBF8D2u, "Mini golf putter", 11},
    {0x9C7767FEu, "Unknown 0x9C7767FE", 12},
    {0x9F8BDBF9u, "Unknown 0x9F8BDBF9", 12},
    {0x0555971Du, "Unknown 0x0555971D", 12},
    {0x5AAE9333u, "Unknown 0x5AAE9333", 12},
    {0x59AF43D5u, "Unknown 0x59AF43D5", 12},
    {0xD39BACD9u, "Unknown 0xD39BACD9", 12},
    {0xA120AF7Bu, "Unknown 0xA120AF7B", 12},
    {0x163B0DF6u, "Unknown 0x163B0DF6", 12},
    {0x4E585B87u, "Unknown 0x4E585B87", 12},
    {0x85E41350u, "Unknown 0x85E41350", 12},
    {0x1F1A340Cu, "Unknown 0x1F1A340C", 12},
    {0x6AF53031u, "Unknown 0x6AF53031", 12},
};
// 2026-12-10: the real gun each one looks like, shown on the right of its row (the weapons have no pictures). Only
// where the game's name and look clearly follow one; the rest show nothing.
inline const char* RealWeapon(std::uint32_t hash) {
    for (const RealWeaponName& w : kRealWeaponNames)
        if (w.hash == hash) return w.name;
    return "";
}
// The Weapons page groups kWeaponPicks by the start of each name.
struct WeaponGroup {
    const char* title;
    const char* hint;
    bool inGiveAll;  // "Give every weapon" includes this group
};
inline const std::vector<WeaponGroup>& WeaponGroups() {  // index = kWeaponPicks[].uses
    static const std::vector<WeaponGroup> g = {
        {"Pistols", "Handguns.", true},
        {"Revolvers", "", true},
        {"SMGs", "Submachine guns.", true},
        {"Rifles", "Assault, battle and marksman rifles.", true},
        {"Shotguns", "", true},
        {"Snipers", "Long range rifles.", true},
        {"Heavy", "Machine guns.", true},
        {"Launchers", "Rocket and grenade launchers.", true},
        {"Thrown", "Grenades, molotovs, sticky bombs, flash grenades.", true},
        {"Special", "Stun gun and flare gun.", true},
        {"Melee", "Knives, bats, machete, hammer...", true},
        {"Tools and sports", "Golf clubs, flashlight, camera, metal detector.", false},
        {"Unknown", "Hashes the game's scripts give that are not weapon specs. Tell us what you get.", false},
    };
    return g;
}
inline bool InWeaponGroup(std::size_t group, const HashName& w) { return w.uses == static_cast<int>(group); }
// Creation through the script wrappers (runs 10-15): with every flag zero the wrapper returns a task and
// nothing is created; with the flags a shipped script sets, the engine allocates a pooled object and
// faults in the allocator (0x1406728F0), because the per-thread table it registers objects in (script
// heap +0x17D8) is not valid on the worker thread at tick time. Entering the engine's script scope first
// is the likely fix; that path crashed on its first try and is now only fail-safe, not working.
inline constexpr const char* kSpawnBlocked = "the ped is not created (flags zero) or the engine faults (script flags): runs 10-15";
// What unblocked it (2026-11-26): the native registers its task under a weak GC handle, so the task was reclaimed
// and the request died with it; ABI 1.7 script_object_pin holds a strong one. And the model must be the full
// 64-bit key: with the 32-bit hash the creation fails its model check and completes at once with no entity.
inline constexpr const char* kSpawnChecked = "2026-11-26: ped and object creation through the script wrappers completes with the new entity once the task is pinned (ABI 1.7) and the model is the full 64-bit key";

enum class Category { Player, Police, Appearance, Gym, Animations, Weapons, Vehicle, Tuning, Spawn, Teleport, Time, Weather, World, Misc, Mission, Money, Npcs, Beta, Count };
inline const char* CategoryName(Category c) {
    static const char* n[] = {"PLAYER", "POLICE", "APPEARANCE", "BODY AND GYM", "ANIMATIONS", "WEAPONS", "VEHICLE", "TUNING", "SPAWN", "TELEPORT", "TIME AND WEATHER", "WEATHER", "WORLD", "CAMERA, HUD AND SCREEN", "STORY AND MISSIONS", "MONEY", "PEOPLE", "BETA TEST"};
    return n[static_cast<int>(c)];
}

// What a feature sees each frame.
struct Ctx {
    Ref ped{};             // player ped
    Ref veh{};             // vehicle the player uses, or zero
    bool inVehicle = false;
    std::uint32_t nowMs = 0;
    float dt = 0.0f;
    Ref Target() const { return inVehicle ? veh : ped; }  // what "teleport me" moves
};

enum class Kind { Action, Toggle, Int, Float, Choice };
enum class Hold { None, Interval, Frame };  // how a switched-on toggle is kept applied

struct Feature {
    std::string id, label;
    Category cat = Category::Misc;
    Kind kind = Kind::Action;
    Hold hold = Hold::None;
    std::vector<const char*> needs;  // every native the feature calls
    bool guess = false;              // an argument's meaning is assumed (GTA V analogy), not checked
    const char* blocked = nullptr;   // set when the feature is known not to work: never run, the label says why
    bool scriptCall = false;         // goes through a script function (ABI 1.6 script_function_call)
    const char* checked = nullptr;   // confirmed by read-back in the running game (which run, what it showed):
                                     // lifts "experimental" whatever the names' confidence
    const char* hidden = nullptr;    // left out of the menu (why); still runs from autorun and trainer_cmd.txt
    bool alwaysShown = false;        // experimental but listed without Settings > Show experimental options
    // state
    bool on = false;
    int i = 0, imin = 0, imax = 0, istep = 1;
    float f = 0, fmin = 0, fmax = 0, fstep = 0.1f;
    std::vector<std::string> options;
    // behaviour
    std::function<void(Ctx&, Feature&)> run;   // Action: do it. Toggle: apply current `on`. Value: apply the value.
    std::function<void(Ctx&, Feature&)> tick;  // optional: every frame while on (Hold::Frame)
    std::function<std::string()> image;        // optional: the picture beside the menu while this row is selected
    // computed by Refresh()
    bool available = false, experimental = false;
    Conf weakest = Conf::Unknown;
    std::string missing;
    std::uint32_t lastApply = 0;
    bool pendingOff = false;  // switched off while its off path could not run (no ped, or it failed): run again later
};

struct Settings {
    bool allowExperimental = true;   // run features whose natives are not corroborated (EXP badge); off only
                                     // through the autorun step "settings.experimental off"
    int reapplyMs = 750;             // Hold::Interval period
    bool showStatus = true;
    bool pinTask = false;            // run-22 experiment, autorun step settings.pintask
    bool runBlocked = false;         // run features marked blocked anyway: for tests and for retrying them in a run, not in the menu
    bool getIn = false;              // Vehicles: seat the player in a vehicle once it has spawned (off by default;
                                     // kept in trainer_settings.txt: get_in)
    bool keepPrevious = false;       // Vehicles: a new cheat vehicle does not remove the last one
    int theme = 0;                   // Settings > Theme: 0 the default (Vice glass), 1 Pride (light panel, pink and blue,
                                     // the cat on top) (trainer_settings.txt theme)
    bool realNames = true;           // Settings > Vehicle names: the real vehicle each looks like, or the game's name (real_names)
    bool tryOn = false;              // Change clothes: the garment under the cursor is put on by itself (try_on)
    int menuSounds = 2;              // Settings > Menu sounds: 0 off, 1 low, 2 medium, 3 high (menu_sounds)
    bool menuBlur = false;           // off in MaluX: her menu keeps its look (2026-12-15). Settings > Blur behind the menu: the game's pause-menu blur and a dark layer (menu_blur)
    int menuBlurStrength = 100;      // Settings > Blur strength: 10..100 % of the blur and the dark layer (menu_blur_strength)
    int menuSlow = 0;                // Settings > While the menu is open: 0 normal, 1 slow 50%, 2 slow 25%, 3 paused (menu_slow)
    bool sidebarUi = false;          // Settings > Window with the mouse: the sidebar window instead of the list menu (sidebar_ui)
    bool showExperimental = false;   // menu: experimental rows and the Beta test page shown (trainer_settings.txt: show_experimental)
    int spawnLimit = 10;
    // Player > Criminal profile (2026-12-10): the levels chosen (-1 none) and the lock that keeps them (on at start
    // when it was on: trainer_settings.txt profile_lock / profile_jason / profile_lucia)
    bool profileLock = false;
    int profileJason = -1, profileLucia = -1;             // Vehicles, with keepPrevious: the most spawned vehicles kept (Kerosene's Spawn Limit)
    bool experimentalNoticed = false;  // the "options are hidden" hint was shown once (experimental_notice)
    bool cleanMode = false;          // Kerosene's Clean Recording Mode: no notices or status while the menu is closed;
                                     // always starts off, so a fresh game never hides the menu's messages
    bool spawnOnRoad = true;         // Vehicles: a new vehicle is set on its wheels a moment after it appears (the
                                     // setting's old name is kept in trainer_settings.txt: spawn_on_road)
    bool ownSpawned = true;          // Vehicles: a new vehicle is marked as the player's, not stolen (no wanted level, no tracker)
    int keyboard = 2;                // (2 by default since 2026-12-10: everything stays in the menu) while the menu is open: 0 the game still gets every key, 1 the menu's keys
                                     // (numpad, F4) are hidden from the game, 2 the whole keyboard is
    int pad = 0;                     // while a controller drives the menu: 0 the character stops (sticks and
                                     // triggers held back too), 1 keep driving (only the menu's buttons are)
    bool photos = true;              // Settings > Take preview pictures: a picture of a new vehicle, outfit or weapon for
                                     // the window beside the menu, taken in game (trainer_settings.txt photos)
    bool typeSearch = false;         // letters and digits typed on a vehicle list search it (off: the numpad only moves)
    bool rememberMods = true;        // Settings > Remember my mods: kept toggles switch back on at the next start
                                     // (trainer_settings.txt remember_mods; the toggles are in trainer_mods.txt)
    int menuStyle = 0;               // Settings > Menu style: 0 Vice Glass, 1 GTA VI, 2 Banner, 3 Classic, 4 Sidebar (menu_style)
    float menuSize = 1.0f;           // Settings > Menu size: the menu drawn this many times as large (0.6 to 1.6),
                                     // kept in shvi\trainer_settings.txt
    std::uint32_t menuKey = 0;       // a second key that opens the menu besides F4 (trainer_settings.txt menu_key);
                                     // 0 none. For laptops where F4 is a media key.
    std::string language = "en";     // Settings > Language: en, fr, es, pt, zh, ar (shvi\lang\<code>.txt)
    int quickKey = 0, quickMod = 0, quickPad = 0;  // Favourites > Quick menu: KeyChoices / ModChoices / PadChoices (0 none)
    bool rememberValues = true;      // Settings > Remember menu values: sliders and lists kept (trainer_options.txt)
};

class Trainer {
public:
    using Exists = std::function<bool(const char*)>;
    using Clock = std::function<std::uint32_t()>;

    Trainer() {
        exists_ = [](const char* n) { return shvi::native_exists(std::string_view(n)); };
        canScriptCall_ = [] { return shvi::api() && SHVI_API_HAS(shvi::api(), script_function_call); };
        callScript_ = [](std::uint32_t prog, std::uint32_t off, const std::uint64_t* args, std::uint32_t argc, std::uint64_t* ret, std::uint32_t retc) {
            return shvi::script_function_call(prog, off, args, argc, ret, retc);
        };
        pinScript_ = [](std::uint64_t obj, std::uint64_t* pin) { return shvi::script_object_pin(obj, pin); };
        unpinScript_ = [](std::uint64_t pin) { return shvi::script_object_unpin(pin); };
        clock_ = [] {
            using namespace std::chrono;
            return static_cast<std::uint32_t>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
        };
        Register();
    }
    // Test seams: replace how natives are probed and how time is read.
    void SetExists(Exists e) { exists_ = std::move(e); }
    void SetClock(Clock c) { clock_ = std::move(c); }
    using ScriptCall = std::function<int(std::uint32_t, std::uint32_t, const std::uint64_t*, std::uint32_t, std::uint64_t*, std::uint32_t)>;
    void SetScriptCall(std::function<bool()> can, ScriptCall call) { canScriptCall_ = std::move(can); callScript_ = std::move(call); }
    using PinFn = std::function<int(std::uint64_t, std::uint64_t*)>;
    using UnpinFn = std::function<int(std::uint64_t)>;
    void SetPin(PinFn pin, UnpinFn unpin) { pinScript_ = std::move(pin); unpinScript_ = std::move(unpin); }
    // Where the cash button finds the inventory manager (default: the title image, see trainer::cash).
    void SetCashManager(std::function<std::uintptr_t()> m) { cashManager_ = std::move(m); }
    // The game's inventory manager, or 0 (logged) when the build is not the one read.
    std::uintptr_t CashManager() {
        std::uint64_t m = 0;
        if (cashManager_) {
            m = cashManager_();
        } else {
            std::uint32_t build = shvi::api() && shvi::api()->game_build ? shvi::api()->game_build() : 0;
            std::uintptr_t image = build == cash::kBuild ? cash::GameImage(build) : 0;
            if (!image || !cash::Read(image + cash::kManagerRva, m)) {
                Log("trainer: cash: game build " + std::to_string(build) + " not supported or image not found");
                return 0;
            }
        }
        if (!m) Log("trainer: cash: the game's inventory is not there yet");
        return static_cast<std::uintptr_t>(m);
    }
    void SetCamEngine(fpcam::Engine e) { cam_ = std::move(e); }
    int FirstPersonCamera() const { return fp_.cam; }

    Settings settings;
    std::vector<Feature>& Features() { return features_; }
    Feature* Find(const std::string& id) {
        for (auto& f : features_)
            if (f.id == id) return &f;
        return nullptr;
    }
    const Ctx& Context() const { return ctx_; }
    bool HasNotice() const { return !notice_.empty() && ctx_.nowMs - noticeTime_ < noticeMs_; }
    // menu_key names: keys larp and the game leave alone (larp: F5 on-foot mode, F8 auto-centre, F9 overlay, F10 menu).
    struct MenuKeyEntry { const char* name; std::uint32_t vk; };
    static constexpr MenuKeyEntry kMenuKeys[] = {{"F1", 0x70}, {"F2", 0x71}, {"F3", 0x72}, {"F6", 0x75}, {"F7", 0x76},
                                                 {"F11", 0x7A}, {"F12", 0x7B}, {"Insert", 0x2D}, {"Home", 0x24}, {"End", 0x23},
                                                 {"PageUp", 0x21}, {"PageDown", 0x22}, {"Pause", 0x13}};
    static std::uint32_t MenuKeyCode(const char* name) {
        for (const auto& k : kMenuKeys) {
            std::size_t i = 0;
            while (k.name[i] && name[i] && std::tolower(static_cast<unsigned char>(k.name[i])) == std::tolower(static_cast<unsigned char>(name[i]))) ++i;
            if (!k.name[i] && !name[i]) return k.vk;
        }
        return 0;
    }
    static const char* MenuKeyName(std::uint32_t vk) {
        for (const auto& k : kMenuKeys)
            if (k.vk == vk) return k.name;
        return "none";
    }
    // Once the player is in the game: say the menu is there and how to open it, for 12 s. If this never shows,
    // Chiev VI did not load or cannot draw (not a key problem).
    void StartupNotice() {
        if (startupShown_ || !Valid(ctx_.ped)) return;
        startupShown_ = true;
        std::string keys = "F4 (laptop: Fn+F4)";
        if (settings.menuKey) keys += std::string(" or ") + MenuKeyName(settings.menuKey);
        startupText_ = shvi::ui::Tr("MaluX is running: press " + keys + ", or RB + D-pad left on a controller.");
        startupAt_ = ctx_.nowMs;
        Log("trainer: startup notice shown (" + keys + ")");
    }
    // The startup line, for 12 s (drawn above the status line by trainer_main); empty after.
    std::string StartupText() {
        if (startupText_.empty()) return {};
        const std::uint32_t since = ctx_.nowMs - startupAt_;
        if (oldCore_ && since < 30000)
            return shvi::ui::Tr("Chiev VI: your shvi_core.dll is older than the menu, so most options are hidden. Close the "
                                "game and run Chiev-VI-Setup.exe again (it puts the new core next to larp.exe / vodka.exe).");
        if (someMissing_ && since < 30000)
            return shvi::ui::Tr("Chiev VI: some options are hidden because your shvi_core.dll is older than the menu. Close the "
                                "game and run Chiev-VI-Setup.exe again.");
        if (since < 12000) return startupText_;
        // Once per install, after the startup line: where the experimental options are (they are off by default).
        if (!settings.showExperimental && !settings.experimentalNoticed && since < 24000) {
            if (const int n = HiddenExperimental(); n > 0) {
                char t[256];
                std::snprintf(t, sizeof t, shvi::ui::Tr("Chiev VI: %d more options are hidden. Settings > Show experimental options shows them.").c_str(), n);
                if (!experimentalNoticeAt_) experimentalNoticeAt_ = ctx_.nowMs;
                if (ctx_.nowMs - experimentalNoticeAt_ > 10000) {
                    settings.experimentalNoticed = true;
                    SaveSettings();
                }
                return t;
            }
        }
        return {};
    }
    const std::string& Status() const { return HasNotice() ? notice_ : status_; }
    const std::string& Speedo() const { return speedo_; }  // Vehicle > Speedometer, empty when off or on foot
    void Notify(const std::string& message) {
        if (settings.cleanMode) { Log("trainer: " + message); return; }  // Kerosene: clean recording shows nothing
        notice_ = shvi::ui::Tr(message);
        noticeTime_ = ctx_.nowMs;
        noticeMs_ = 5000;
        Log("trainer: " + message);
        shownLog_ = logCount_;  // already on screen
    }
    // On screen only: a result that is already in the log.
    void Show(const std::string& message) {
        if (settings.cleanMode) return;
        notice_ = shvi::ui::Tr(message);
        noticeTime_ = ctx_.nowMs;
        noticeMs_ = 5000;
    }

    // Which features can run in this build. Call once the host has bound its native table, and again
    // whenever that may have changed (cheap: one lookup per needed native).
    void Refresh() {
        PollCatalog();
        haveCore_ = exists_("PLAYER_PED_ID");
        ApplyPlayTest();
        ApplyMoves();
        ApplyBeta();
        for (auto& f : features_) {
            f.missing.clear();
            f.weakest = Conf::Verified;
            for (const char* n : f.needs) {
                if (!exists_(n)) {
                    if (!f.missing.empty()) f.missing += ", ";
                    f.missing += n;
                }
                Conf c = ConfidenceOf(n);
                if (static_cast<int>(c) > static_cast<int>(f.weakest)) f.weakest = c;
            }
            if (f.scriptCall && !canScriptCall_()) {
                if (!f.missing.empty()) f.missing += ", ";
                f.missing += "script_function_call (host ABI 1.6)";
            }
            f.available = f.missing.empty() && haveCore_ && f.weakest != Conf::Denied && (!f.blocked || settings.runBlocked);
            f.experimental = !f.checked && (f.guess || f.scriptCall || static_cast<int>(f.weakest) > static_cast<int>(Conf::Inferred));
            // the squad is made with M0's creation (VI_SPAWN_PED) when the core has it: not the guessed script path
            if (f.id.rfind("spawn.", 0) == 0 && f.scriptCall && exists_("VI_SPAWN_PED") &&
                (f.id == "spawn.bodyguard" || f.id == "spawn.attacker" || f.id == "spawn.gangwar" || f.id == "spawn.zombies"))
                f.experimental = false;
        }
        // A core older than this menu (an update that left the old shvi_core.dll in the host's mods folder: VODKA
        // reads only the one next to vodka.exe) lacks the natives most rows need, and they all leave the menu.
        // Say so, rather than show a near-empty menu.
        int listed = 0, lacking = 0;
        std::string firstMissing;
        for (const auto& f : features_) {
            if (f.hidden) continue;
            ++listed;
            if (!f.missing.empty()) {
                ++lacking;
                if (firstMissing.empty()) firstMissing = f.missing;
            }
        }
        const bool old = haveCore_ && listed > 0 && lacking * 3 > listed;
        if (old && !oldCore_)
            Log("trainer: " + std::to_string(lacking) + " of " + std::to_string(listed) +
                " options need natives this core lacks (first: " + firstMissing +
                "): shvi_core.dll is older than the menu. Close the game and run Chiev-VI-Setup.exe (or copy "
                "shvi_core.dll into the mods folder next to larp.exe / vodka.exe / clancy.exe).");
        oldCore_ = old;
        // 2026-12-15: a core a little behind (or a game build the core knows less of) took some options away without a
        // word. More than 1 in 10 missing is told on screen too; this build lacks under 2 % (7 of 528).
        someMissing_ = haveCore_ && !old && listed > 0 && lacking * 10 > listed;
        // One line a change, so a player's shvi.log says why options are not in their menu.
        if (haveCore_ && (lacking != menuLacking_ || settings.showExperimental != menuLoggedShow_)) {
            menuLacking_ = lacking;
            menuLoggedShow_ = settings.showExperimental;
            Log("trainer: menu: " + std::to_string(listed - lacking) + " of " + std::to_string(listed) + " options can run; " +
                std::to_string(lacking) + " need natives this core lacks" + (firstMissing.empty() ? "" : " (first: " + firstMissing + ")") +
                "; " + std::to_string(HiddenExperimental()) + " experimental, " +
                (settings.showExperimental ? "shown" : "hidden (Settings > Show experimental options)"));
        }
    }
    // True when most options can't run because the core is older than this menu (see Refresh).
    bool OldCore() const { return oldCore_; }
    bool Usable(const Feature& f) const { return f.available && (!f.experimental || settings.allowExperimental); }

    // The 2026-12-04 play test, option by option (chiev-vi-test-results.txt with shvi.log): what worked in the
    // game is confirmed, what did nothing or is not wanted leaves the menu.
    // Beta test page: features not tried in game yet, on their own page until they are. A feature listed here
    // leaves its usual page (and is shown even when the play test hid it); once it works, take it off the list.
    // 2026-12-08: everything left on it worked in game (spawn people, undo teleport, become someone, factory versions):
    // all back on their own pages. The list is kept for the next new features.
    static constexpr const char* kBeta[] = {"",
        // (spawn people, undo teleport, become someone, factory versions passed the test of 2026-12-08)
        // (nearest person, riot, freeze traffic, ghost mode, speedometer, weapon loadouts passed the test of 2026-12-08)
        // become another ped, Kerosene's method (2026-12-07)
        // (animations passed the test of 2026-12-08: their own page now)
        // v0.6 (2026-12-08): Kerosene 0.9 and Menyoo DX12's list
        // (first person, weather, super punch, six stars, launch, fill clip and clear spare passed the test of 2026-12-08)
        // (police versions, clothes in place passed the test of 2026-12-08)
        };
        // v0.65: sky colour passed the test of 2026-12-08; the rainbomizer was taken out at the user's request
    // Rows moved to another page than the one they are declared on.
    void ApplyMoves() {
        static const std::pair<const char*, Category> kMoves[] = {
            {"player.clearwanted", Category::Police}, {"player.neverwanted", Category::Police}, {"player.setwanted", Category::Police},
            {"player.maxwanted", Category::Police}, {"player.wantedoff", Category::Police}, {"player.ignored", Category::Police},
            {"player.policeignore", Category::Police}, {"player.ghost", Category::Police}, {"player.profilelock", Category::Mission},
            {"player.profilejason", Category::Mission}, {"player.profilelucia", Category::Mission}, {"player.profileread", Category::Mission},
            {"player.sixstars", Category::Police}, {"player.firstperson", Category::Misc}, {"player.firstpersonveh", Category::Misc}};
        for (const auto& [id, cat] : kMoves)
            if (Feature* f = Find(id)) f->cat = cat;
        // 2026-12-10 menu: a Mission page; police versions only in Spawn vehicle > Police & military.
        for (const char* id : {"skip.cutscene", "skip.auto", "skip.opening", "misc.skipstage", "misc.restartstage", "misc.restartmission",
                               "misc.quitmission", "misc.forcefail", "player.storytake", "player.storyswitch", "player.bringsecond",
                               "player.stoptasks", "rel.value", "rel.set", "rel.lock", "rel.show", "crim.who", "crim.profile", "crim.apply",
                               "crim.score", "crim.lock", "crim.show", "teleport.tosecond", "spawn.other", "spawn.character",
                               "spawn.charspawn", "spawn.charlist", "spawn.charinfo", "spawn.charbring", "spawn.chardespawn", "misc.character"})
            if (Feature* f = Find(id)) f->cat = Category::Mission;
        for (const char* id : {"money.stashamount", "money.stashset", "money.balances", "money.amount", "money.give", "money.fill", "money.keepfull", "money.nolimit", "money.show", "money.bankstep", "money.bankadd", "money.banktake", "money.lockcash", "money.lockbank"})
            if (Feature* f = Find(id)) f->cat = Category::Money;
        for (const char* id : {"player.becomeas", "player.becomenear", "player.playnpc", "player.becomestory", "npc.freeze", "npc.unfreeze", "npc.attack", "npc.handsup", "npc.kill", "npc.launch", "world.protectpeds", "world.killpeds", "world.revive", "world.pedcash", "world.givepedcash", "world.freezepeds", "world.deletepeds", "world.restrain", "world.release", "world.surrender", "world.launchpeds", "world.stripnearby", "world.riot", "world.freezetraffic", "spawn.bodyguard", "squad.arm", "squad.dismiss", "spawn.squadmodel", "spawn.squadinvincible", "spawn.attacker", "spawn.gangwar", "spawn.zombies", "spawn.waves", "spawn.guardsattack", "spawn.cleansquad", "squad.recruit", "squad.attackaimed", "squad.defend", "squad.follow", "squad.hold", "squad.bring", "squad.ride", "squad.keepup", "spawn.ped", "spawn.pedcopy", "spawn.clone", "spawn.deletepeds"})
            if (Feature* f = Find(id)) f->cat = Category::Npcs;
        for (const char* id : {"veh.policever", "veh.policespawn"})
            if (Feature* f = Find(id)) f->hidden = "in Spawn vehicle > Police & military";
        // 2026-12-16 (Malu: remove duplicate options, keep ours): each of these is done better by another row
        static const std::pair<const char*, const char*> kDup[] = {
            {"player.wardslot", "Change clothes"},  // 2026-12-22
            {"player.wardlist", "Change clothes"},
            {"player.warditem", "Change clothes"},
            {"player.wardwear", "Change clothes"},
            {"player.outfitluciawear", "Lucia's outfits: Enter wears the one picked"},
            {"player.outfitjasonwear", "Jason's outfits: Enter wears the one picked"},
            {"veh.removetracker", "Car editor > Tracker (None)"},
            {"money.show", "Show wallet, bank and stash"},
            {"vis.fps", "Info panel (it shows the FPS)"},
            {"player.nodamage", "Invincible (does both)"},
            {"player.autoheal", "Keep all vitals full"},
            {"player.heal", "Restore all vitals"},
            {"player.entitygravity", "No gravity (does both)"}};
        for (const auto& d : kDup)
            if (Feature* f = Find(d.first)) f->hidden = d.second;
        // 2026-12-13: Kerosene's paint and nitrous rows are on the Car editor page; its colour presets, paint catalog and
        // nitrous fit are left out there (the editor's own part rows fit the game's paints and nitrous).
        for (const char* id : {"veh.vmlive", "veh.vmr1", "veh.vmg1", "veh.vmb1", "veh.vmr2", "veh.vmg2", "veh.vmb2", "veh.vmsame",
                               "veh.vmapply", "veh.vmrestore", "veh.vmnitrostate", "veh.vmunlimited", "veh.vmrefill"})
            if (Feature* f = Find(id)) f->hidden = "on the Car editor page";
        for (const char* id : {"veh.vmpreset", "veh.vmcatalog", "veh.vmnitrous"})
            if (Feature* f = Find(id)) f->hidden = "replaced by the Car editor's own part rows";
    }
    void ApplyBeta() {
        for (const char* id : kBeta)
            if (Feature* f = Find(id)) {
                f->cat = Category::Beta;
                f->hidden = nullptr;
            }
    }
    void ApplyPlayTest() {
        static const char* const kWorked[] = {
            "player.setwanted", "player.wantedoff", "player.stamina", "player.breath", "weapon.refill", "weapon.autorefill",
            "player.abilitycharge", "player.abilityfull",
            "weapon.hide", "weapon.keepdrop", "veh.fixtyres", "veh.bursttyres", "veh.delete", "veh.power", "veh.maxspeed",
            "veh.burnout", "veh.nogravity", "veh.fullbeam", "veh.hazards", "tp.waypoint", "tp.noclip", "tp.streamed",
            "world.holdpeds", "world.holdambient"};
        struct Gone { const char* id; const char* why; };
        static const Gone kGone[] = {
            // 2026-12-09: the Z-ROX Give weapons page (the game's list, with pictures) replaces our own weapon picker
            {"weapon.pick", "replaced by Give weapons (Z-ROX) at the user's request (2026-12-09)"},
            {"weapon.give", "replaced by Give weapons (Z-ROX) at the user's request (2026-12-09)"},
            {"weapon.bestcollection", "replaced by Give weapons (Z-ROX) at the user's request (2026-12-09)"},
            {"weapon.equip", "replaced by Give weapons (Z-ROX) at the user's request (2026-12-09)"},
            {"weapon.givecount", "replaced by Give weapons (Z-ROX) at the user's request (2026-12-09)"},
            {"weapon.giveall", "replaced by Give weapons (Z-ROX) at the user's request (2026-12-09)"},
            {"weapon.saveloadout", "replaced by Give weapons (Z-ROX) at the user's request (2026-12-09)"},
            {"weapon.loadloadout", "replaced by Give weapons (Z-ROX) at the user's request (2026-12-09)"},
            {"player.fly", "keyboard only, taken off at the user's request (2026-12-09)"},
            {"player.strength", "keyboard only, taken off at the user's request (2026-12-09)"},
            // the 2026-12-06 larp 1.1.8 retest (the squad rows came back on 2026-12-09: people spawn again)
            {"veh.maxupgrade", "wrecked the car, and Repair did not fix it (2026-12-06)"},
            {"player.handsup", "did nothing on the player (2026-12-06)"},
            {"player.cower", "did nothing on the player (2026-12-06)"},
            {"player.bag", "the character disappeared (2026-12-06)"},
            {"player.bagwear", "the character disappeared (2026-12-06)"},
            {"player.bagremove", "the character disappeared (2026-12-06)"},
            {"player.strip", "not wanted: the naked outfit does it better (2026-12-06)"},
            {"player.gymfat", "the body weight level did not change (2026-12-06); Apply leaves it as read"},
            // the game refuses objects, people and items made from outside its scripts (same wall for all of these)
            {"weapon.collection", "gives no weapon: the game keeps weapon items to its own scripts"},
            {"weapon.bestcollection", "gives no weapon: the game keeps weapon items to its own scripts"},
            {"weapon.equip", "did nothing in the test"},
            {"player.ability", "not wanted: the controller does it (2026-12-04)"},
            {"player.abilityoff", "did nothing in the test (2026-12-04)"},
            {"weapon.givecount", "not wanted"},
            {"weapon.drop", "not wanted"},
            {"player.stoptasks", "not wanted (can crash scripted scenes)"},
            {"player.looknear", "the game never applies SET_PLAYER_MODEL: its request queue is never read"},
            {"player.lookother", "the game never applies SET_PLAYER_MODEL: its request queue is never read"},
            {"player.lookown", "the game never applies SET_PLAYER_MODEL: its request queue is never read"},
            {"player.lookwear", "the game never applies SET_PLAYER_MODEL: its request queue is never read"},
            {"player.lookcollect", "only useful with the looks above"},
            {"player.looks", "only useful with the looks above"},
            {"spawn.model", "the Vehicles page spawns vehicles"},
            {"spawn.distance", "the Vehicles page spawns vehicles"},
            {"spawn.vehicle", "the Vehicles page spawns vehicles"},
            {"spawn.vehiclecopy", "the Vehicles page spawns vehicles"},
            {"spawn.collectvehicles", "the Vehicles page spawns vehicles"},
            {"spawn.object", "the game refuses objects made from the menu"},
            {"spawn.objectcopy", "the game refuses objects made from the menu"},
            {"spawn.character", "story characters have no handle the menu can use"},
            {"spawn.charspawn", "story characters have no handle the menu can use"},
            {"spawn.charlist", "story characters have no handle the menu can use"},
            {"spawn.charinfo", "story characters have no handle the menu can use"},
            {"spawn.charbring", "story characters have no handle the menu can use"},
            {"spawn.chardespawn", "story characters have no handle the menu can use"},
            {"spawn.deletepeds", "the game keeps people the menu does not own"},
            {"spawn.deletevehicles", "the game kept 8 of 8 vehicles"},
            {"world.deletevehicles", "the game kept 8 of 8 vehicles"},
            {"weather.rain", "did nothing in the test"},
            {"weather.wind", "did nothing in the test"},
            {"weather.winddir", "did nothing in the test"},
            {"world.gravity", "did nothing in the test"},
            {"veh.alarm", "did nothing in the test"},
            {"veh.own", "on the Vehicles page now"},
            {"misc.fpfov", "needs first person, which this build does not have"},
            {"misc.fpheight", "needs first person, which this build does not have"},
            {"veh.neon", "did nothing in the 2026-12-06 test"},
            {"veh.paint", "writes a colour slot that read 0x1F1E1D on three different cars: not the body paint (2026-12-06)"},
            {"veh.paintprimary", "see veh.paint"},
            {"veh.paintsecondary", "see veh.paint"},
            {"player.wet", "did nothing in the 2026-12-06 test, per frame either"},
            {"world.lod", "crashed the game in the 2026-12-06 test (render code, with the lowered stream budget)"},
            {"world.holdlod", "see world.lod"},
            {"misc.camshake", "did nothing in the 2026-12-06 test"},
            {"misc.stopshake", "only useful with misc.camshake"},
            {"misc.tcstrength", "did nothing in the 2026-12-06 test"},
            {"veh.neoncolour", "did nothing in the 2026-12-06 test"},
        };
        for (const char* id : kWorked)
            if (Feature* f = Find(id); f && !f->checked) f->checked = "worked in the 2026-12-04 play test";
        // 2026-12-13 play test (VODKA): the Car editor's custom colour and nitrous rows worked
        for (const char* id : {"veh.vmlive", "veh.vmr1", "veh.vmg1", "veh.vmb1", "veh.vmr2", "veh.vmg2", "veh.vmb2", "veh.vmsame", "veh.vmapply",
                               "veh.vmrestore", "veh.vmnitrostate", "veh.vmunlimited", "veh.vmrefill"})
            if (Feature* f = Find(id); f && !f->checked) f->checked = "worked in the 2026-12-13 play test";
        for (const char* id : {"veh.dirt", "veh.removetracker", "player.drunk", "weapon.explosive", "weapon.oneshot", "player.outfitjasonwear",
                               "player.outfitluciawear", "player.outfitrandom", "time.dayspeed", "player.outfitjason", "player.outfitlucia",
                               "player.morphreset"})
            if (Feature* f = Find(id); f && !f->checked) f->checked = "worked in the 2026-12-06 play test";
        for (int i = 0; i < static_cast<int>(std::size(kMenyooMorphs)); ++i)
            if (Feature* f = Find("body." + std::to_string(i)); f && !f->checked) f->checked = "body changed in the 2026-12-06 play test";
        // The v0.4 retest on larp 1.1.8 (2026-12-06, afternoon).
        for (const char* id : {"player.stamina", "player.accuracy", "player.breath", "player.abilitycharge", "player.abilityfull",
                               "player.abilityreset", "player.stopemote", "player.scenario", "player.shockwave", "player.forcefield",
                               "player.underwear", "player.defaultoutfit", "player.height", "player.scale", "player.holdscale",
                               "player.tatzone", "player.tattoo", "player.tatlist", "player.tatadd", "player.tatremove", "player.wardslot",
                               "player.warditem", "player.wardlist", "player.wardwear", "player.gymmuscle", "player.gymcardio",
                               "player.gymfocus", "player.gymread", "player.gymapply", "player.attrhealth", "player.attrstamina",
                               "player.attrmelee", "player.attrfocus", "player.attrapply"})
            if (Feature* f = Find(id); f && !f->checked) f->checked = "worked in the 2026-12-06 larp 1.1.8 retest";
        for (const char* id : {"crim.who", "crim.profile", "crim.apply", "crim.read", "crim.score", "crim.lock", "crim.show"})
            if (Feature* f = Find(id); f && !f->checked) f->checked = "worked in the 2026-12-11 VODKA 0.5.5 play test";

        if (Feature* f = Find("body.method"); f && !f->hidden) f->hidden = "a test switch, not for players";
        // The full list (all 166 weathers) is "Weather" now; the old short list and its hold left the menu (2026-12-08).
        for (const char* id : {"weather.type", "weather.hold"})
            if (Feature* f = Find(id); f && !f->hidden) f->hidden = "replaced by the full weather list";
        if (!BecomeOn())
            for (const char* id : {"player.become", "player.becomeback"})
                if (Feature* f = Find(id); f && !f->hidden) f->hidden = "turned on by SHVI_EXPERIMENTAL_BECOME=1";
        for (const Gone& g : kGone) {
            const std::string id = g.id;
            if (ModelWrapperOn() && id.rfind("player.look", 0) == 0) {
                // the model experiment brings them back, on the Appearance page: each one reads the model back
                if (Feature* f = Find(g.id); f && !f->checked) f->checked = "reads the player's model back and shows the result";
                continue;
            }
            if (Feature* f = Find(g.id); f && !f->hidden) f->hidden = g.why;
        }
    }

    // A list whose value is used by the button under it: picking from the list's own page runs that button too, so
    // an outfit or item is worn in one step (2026-12-15, Malu: "easier than looking one by one").
    const shvi::ui::Page* SearchAllPage() const { return searchAll_; }
    const shvi::ui::Page* searchAll_ = nullptr;
    std::function<void()> PickThen(const Feature& f) {
        static const std::pair<const char*, const char*> kThen[] = {
            {"player.outfits", "player.outfitwear"}, {"player.outfitjason", "player.outfitjasonwear"},
            {"player.outfitlucia", "player.outfitluciawear"}, {"player.warditem", "player.wardwear"}, {"player.tattoo", "player.tatadd"}};
        for (const auto& [list, run] : kThen)
            if (f.id == list)
                if (Feature* r = Find(run); r && r->available) return [this, r] { NoteRecent(r->id); Activate(*r); };
        return nullptr;
    }
    // The label a menu shows: availability and confidence are visible, never silent.
    std::string Label(const Feature& f) const {
        if (f.blocked && !settings.runBlocked) return "[blocked] " + f.label;
        if (!f.available) return "[n/a] " + f.label;
        if (f.experimental && !settings.allowExperimental) return "[locked] " + f.label;  // on: no badge (Malu, 2026-12-12)
        return f.label;
    }

    // ------------------------------------------------ ported from FRO Trainer (MIT, see NOTICE)
    // The entity the player shoots at this frame (what they aim at while the ped is shooting), once per tick.
    Ref ShotTarget(const Ctx& c) {
        if (shotAt_ == c.nowMs) return shot_;
        shotAt_ = c.nowMs;
        shot_ = Ref{};
        if (!A::IS_PED_SHOOTING(c.ped)) return shot_;
        alignas(16) Ref target{};  // the native writes the entity's 16-byte reference here
        if (A::GET_ENTITY_PLAYER_IS_FREE_AIMING_AT(A::GET_PLAYER_INDEX(), shvi_p2u(&target)) && Valid(target) && !Same(target, c.ped) &&
            !Same(target, c.veh))
            shot_ = target;
        return shot_;
    }
    // Logs the first hits after a toggle is switched on, and the total when it goes off.
    void LogShot(const char* what, int& hits, const Ref& t) {
        if (++hits > 3) return;
        char b[128];
        std::snprintf(b, sizeof(b), "trainer: %s: target %llX:%llX", what, static_cast<unsigned long long>(t.lo),
                      static_cast<unsigned long long>(t.hi));
        Log(b);
    }
    void LogShotToggle(const char* what, const Feature& f, int& hits) {
        char b[128];
        if (f.on) std::snprintf(b, sizeof(b), "trainer: %s on: acts on what you aim at while you shoot", what);
        else std::snprintf(b, sizeof(b), "trainer: %s off after %d hit(s)", what, hits);
        Log(b);
        hits = 0;
    }
    // The vehicle's items and paint (core vi_vehicle_items.h).
    static const char* VehicleItemsError(std::int64_t rc) {
        switch (rc) {
            case -1: return "not available in this game build";
            case -2: return "this is not a vehicle the game knows";
            case -3: return "the game keeps no items or paint for this vehicle";
            case -4: return "the car's data could not be read";
            case -5: return "the game faulted (caught); nothing more was done";
            case -6: return "the game kept the tracker";
            case -7: return "asked outside the game's script thread";
            case -9: return "an item that is not a known tracker fills the tracker slot; nothing was removed";
            default: return "unexpected answer";
        }
    }
    static std::int32_t VehicleCount(const char* name, const Ref& v) {
        return shvi::invoke<std::int32_t>(shvi::sdk::EngineHash(name), v.lo, v.hi);
    }
    // 1 when the game's own lookup finds the component the native uses (core vi_ped_guard.h); without it
    // SET_ENTITY_HEALTH can fault while the game holds a lock.
    static bool PedTakes(const char* check, const Ref& p) {
        return shvi::invoke<std::int32_t>(shvi::sdk::EngineHash(check), p.lo, p.hi) == 1;
    }
    // Two presses: the first reads how many trackers the car has and asks again; a second press within 5 s, in the
    // same car, removes them. The count is read again afterwards.
    void RemoveTracker(const Ctx& c) {
        const Ref asked = trackerConfirm_;
        trackerConfirm_ = Ref{};
        if (!c.inVehicle) {
            Notify("Get in the car first.");
            return;
        }
        const std::int32_t before = VehicleCount("VI_VEHICLE_TRACKER_COUNT", c.veh);
        if (before < 0) {
            Notify(std::string("Tracker: ") + VehicleItemsError(before) + ".");
            return;
        }
        if (before == 0) {
            Notify("No tracker on this car.");
            return;
        }
        if (!Same(asked, c.veh) || c.nowMs - trackerConfirmAt_ > 5000) {
            trackerConfirm_ = c.veh;
            trackerConfirmAt_ = c.nowMs;
            Notify(std::to_string(before) + " tracker(s) on this car. Select Remove tracker again within 5 s to remove it (changes your save).");
            return;
        }
        const std::int32_t removed = VehicleCount("VI_VEHICLE_REMOVE_TRACKERS", c.veh);
        const std::int32_t after = VehicleCount("VI_VEHICLE_TRACKER_COUNT", c.veh);
        char b[160];
        std::snprintf(b, sizeof(b), "trainer: tracker: %d before, removal returned %d, %d after (read back)", before, removed, after);
        Log(b);
        if (removed < 0) Notify(std::string("Tracker not removed: ") + VehicleItemsError(removed) + ".");
        else if (after == 0) Notify("Tracker removed (read back: none left). Back up your save before you save the game.");
        else Notify(std::to_string(removed) + " tracker(s) removed, but " + (after < 0 ? std::string("the count cannot be read again")
                                                                                    : std::to_string(after) + " still read back") + ".");
    }
    struct PaintPreset {
        const char* name;
        std::uint32_t rgb;
    };
    static const std::vector<PaintPreset>& PaintPresets() {
        static const std::vector<PaintPreset> kPresets = {
            {"Black", 0x0A0A0A}, {"Graphite", 0x2B2B2E}, {"Silver", 0xA8ABB0}, {"White", 0xF2F2F2}, {"Red", 0xB01010},
            {"Orange", 0xE0600A}, {"Yellow", 0xF0C010}, {"Green", 0x1E7A2E}, {"Blue", 0x1640B0}, {"Navy", 0x101E46},
            {"Purple", 0x5A1E8C}, {"Pink", 0xE0559A},
        };
        return kPresets;
    }
    static std::vector<std::string> PaintOptions() {
        std::vector<std::string> o{"Unchanged"};
        for (const PaintPreset& p : PaintPresets()) o.emplace_back(p.name);
        return o;
    }
    // Writes the colours picked above (the core marks the paint changed), each read before and after.
    void ApplyPaint(const Ctx& c) {
        if (!c.inVehicle) {
            Notify("Get in the car first.");
            return;
        }
        const char* const which[] = {"primary", "secondary"};
        const int picked[] = {Find("veh.paintprimary")->i, Find("veh.paintsecondary")->i};
        int done = 0, failed = 0;
        std::int64_t error = 0;
        for (int k = 0; k < 2; ++k) {
            if (picked[k] <= 0 || picked[k] > static_cast<int>(PaintPresets().size())) continue;
            const PaintPreset& p = PaintPresets()[static_cast<std::size_t>(picked[k] - 1)];
            const auto get = shvi::sdk::EngineHash("VI_VEHICLE_GET_PAINT");
            const std::int64_t old = shvi::invoke<std::int64_t>(get, c.veh.lo, c.veh.hi, k);
            const std::int32_t rc = shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_VEHICLE_SET_PAINT"), c.veh.lo, c.veh.hi, k, p.rgb);
            const std::int64_t now = shvi::invoke<std::int64_t>(get, c.veh.lo, c.veh.hi, k);
            char b[192];
            std::snprintf(b, sizeof(b), "trainer: paint %s %s 0x%06X: before %s0x%06llX, set returned %d, read back %s0x%06llX", which[k], p.name,
                          p.rgb, old < 0 ? "-" : "", static_cast<unsigned long long>(old < 0 ? -old : old), rc, now < 0 ? "-" : "",
                          static_cast<unsigned long long>(now < 0 ? -now : now));
            Log(b);
            if (rc == 1 && now == static_cast<std::int64_t>(p.rgb)) ++done;
            else {
                ++failed;
                error = rc < 0 ? rc : now < 0 ? now : 0;
            }
        }
        if (!done && !failed) Notify("Pick a primary or a secondary colour first.");
        else if (failed) Notify(std::string("Paint not applied: ") + VehicleItemsError(error) + ".");
        else Notify("Paint written (read back). If the car keeps its old look, it changes once the game loads the car again.");
    }
    // The pause menu's mission commands (core VI_MISSION_UI_ACTION).
    void SendMissionAction(int action) {
        static const char* const names[] = {"Skip stage", "Restart stage", "Restart mission", "Quit mission"};
        const auto r = shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_MISSION_UI_ACTION"), action);
        char b[96];
        if (r == 1) std::snprintf(b, sizeof(b), "%s: sent to the game (it acts only during a mission).", names[action]);
        else if (r == 0) std::snprintf(b, sizeof(b), "%s: the game refused it.", names[action]);
        else std::snprintf(b, sizeof(b), "%s: not available (%d).", names[action], static_cast<int>(r));
        Notify(b);
    }
    // Day cycle speed: the game's own value is read before the first change and put back by "Game's own". The game sets
    // its own speed at times (0x1433469C8): the chosen one is held, and the game's new value becomes the one put back.
    void SetDaySpeed(int option) {
        static const std::uint32_t kMs[] = {0, 15000, 60000, 1000, 150};
        const auto speed = shvi::sdk::EngineHash("VI_CLOCK_MS_PER_MINUTE");
        const auto now = shvi::invoke<std::int64_t>(speed, 0u);
        if (now <= 0) { Notify("Day cycle speed is not available."); return; }
        if (!dayMsWanted_ || static_cast<std::uint32_t>(now) != dayMsWanted_) dayMsOriginal_ = static_cast<std::uint32_t>(now);
        const bool own = option <= 0 || option >= 5;
        const std::uint32_t want = own ? dayMsOriginal_ : kMs[option];
        dayMsWanted_ = own ? 0 : want;
        const auto r = shvi::invoke<std::int64_t>(speed, want);
        char b[96];
        if (r > 0) std::snprintf(b, sizeof(b), "A game minute now lasts %.2f s.", static_cast<double>(r) / 1000.0);
        else std::snprintf(b, sizeof(b), "Day cycle speed: not available (%lld).", static_cast<long long>(r));
        Notify(b);
    }
    void StepDaySpeed(std::uint32_t now) {
        if (!dayMsWanted_ || now - dayCheckAt_ < 1000) return;
        dayCheckAt_ = now;
        const auto speed = shvi::sdk::EngineHash("VI_CLOCK_MS_PER_MINUTE");
        const auto v = shvi::invoke<std::int64_t>(speed, 0u);
        if (v <= 0 || static_cast<std::uint32_t>(v) == dayMsWanted_) return;
        dayMsOriginal_ = static_cast<std::uint32_t>(v);  // the game's own new speed: the one "Game's own" puts back
        shvi::invoke<std::int64_t>(speed, dayMsWanted_);
    }
    // The outfits one character can wear: their own ('M' Jason, 'F' Lucia), then the ones listed for either ('U').
    static const std::vector<const MenyooOutfit*>& OutfitsOf(char who) {
        static std::vector<const MenyooOutfit*> lists[2];
        auto& l = lists[who == 'F' ? 1 : 0];
        if (l.empty()) {
            for (const MenyooOutfit& o : kMenyooOutfits)
                if (o.gender == who) l.push_back(&o);
            for (const MenyooOutfit& o : kMenyooOutfits)
                if (o.gender == 'U') l.push_back(&o);
        }
        return l;
    }
    static std::vector<std::string> OutfitOptions(char who) {
        std::vector<std::string> out;
        for (const MenyooOutfit* o : OutfitsOf(who)) out.emplace_back(o->name);
        return out;
    }
    // Wears the outfit picked in that character's list; refuses when the other character is played.
    void WearOutfitOf(const Ctx& c, char who, const char* listId) {
        const std::uint32_t me = MyCharacter();
        const bool jason = me == 0x072B3FF4u, lucia = me == 0xD058819Fu;
        if ((who == 'M' && lucia) || (who == 'F' && jason)) {
            Notify(who == 'M' ? "Switch to Jason to wear Jason's outfits." : "Switch to Lucia to wear Lucia's outfits.");
            return;
        }
        const auto& l = OutfitsOf(who);
        const int i = Find(listId)->i;
        if (i >= 0 && i < static_cast<int>(l.size())) WearOutfit(c, l[static_cast<std::size_t>(i)]->hash);
    }
    // The picture of the outfit picked in that list ("" when it has none yet).
    std::string OutfitPicture(char who, const char* listId) {
        const auto& l = OutfitsOf(who);
        const Feature* f = Find(listId);
        if (!f || f->i < 0 || f->i >= static_cast<int>(l.size())) return {};
        const std::string rel = OutfitPhoto(l[static_cast<std::size_t>(f->i)]->hash);
        return HavePhoto(rel) ? rel : std::string();
    }
    // Outfits: one at a time, a second apart (Menyoo: switching outfits quickly froze the game).
    void WearOutfit(const Ctx& c, std::uint32_t hash) {
        if (outfitWorn_ && c.nowMs - lastOutfitMs_ < 1000) { Notify("Wait a second between two outfits."); return; }
        const auto r = shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_PED_APPLY_OUTFIT"), c.ped.lo, c.ped.hi, hash, true);
        if (r == 1) {
            lookOn_ = false;  // Change clothes starts again from this
            outfitWorn_ = true;
            lastOutfitMs_ = c.nowMs;
            if (!morphKept_.empty() && Same(morphPed_, c.ped)) morphRewriteAt_ = c.nowMs + 1500;  // once the outfit has streamed
            if (hash) QueuePhoto(ShotKind::Outfit, c.ped, OutfitPhoto(hash), 1500);  // the preview beside the outfit lists
            wornOutfit_ = hash;
            wornOutfitPed_ = c.ped;
            Notify(hash ? "Outfit on." : "Random outfit on.");
        } else if (r == 0) {
            Notify(hash ? "That outfit is not one of this character's." : "No outfit found for this character.");
        } else {
            char b[80];
            std::snprintf(b, sizeof(b), "Outfits: not available here (%d).", static_cast<int>(r));
            Notify(b);
        }
    }
    // Body: one slider per part (body.N = kMenyooMorphs[N]). The core writes a part (mode 0), rebinds the body
    // (mode 2: the model's own values back) or does both (mode 1: write, rebind, write). The values read back but
    // the body did not change in game (2026-12-06): the method is a choice (Gym > Body apply method) until the one
    // that shows is known. A slider is applied 150 ms after it stops moving, not 30 times a second while held.
    static constexpr std::uint32_t kMorphSettleMs = 150;
    // Menyoo's sliders stop at 1.5: on 2026-12-06 only the arms showed a change at that; the others go to 3 (the
    // core takes -3 to 5) to see how far the game follows.
    static constexpr float kMorphMax = 3.0f;
    void SetMorph(const Ctx& c, int i, float value) {
        if (i < 0 || i >= static_cast<int>(std::size(kMenyooMorphs))) return;
        const MenyooMorph& m = kMenyooMorphs[i];
        if (!Same(morphPed_, c.ped)) morphKept_.clear();  // another character (or model): its own parts
        morphPed_ = c.ped;
        const float v = std::clamp(value, m.min, kMorphMax);
        auto it = std::find_if(morphKept_.begin(), morphKept_.end(), [&](const auto& k) { return k.first == m.expression; });
        if (it != morphKept_.end()) it->second = v;
        else morphKept_.emplace_back(m.expression, v);
        morphLast_ = m.expression;
        morphApplyAt_ = c.nowMs + kMorphSettleMs;
        morphPhase_ = 0;
    }
    int MorphMethod() {
        Feature* f = Find("body.method");
        return f ? f->i : 0;
    }
    std::int32_t MorphWrite(std::uint32_t expression, float v, std::int32_t mode) {
        return shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_PED_SET_BODY_MORPH"), ctx_.ped.lo, ctx_.ped.hi, expression, v, mode);
    }
    void MorphWriteAll() {
        for (const auto& k : morphKept_) MorphWrite(k.first, k.second, 0);
    }
    // Methods: 0 write, rebind, write (Menyoo) then the others written; 1 all written, the body rebound on the next
    // frame; 2 all written only; 3 all written, rebound on the next frame, all written again on the one after.
    // 0 and 3 keep writing the values for 2 s after (a late rebind would put the model's back).
    void StepMorphApply() {
        if (!morphApplyAt_ || static_cast<std::int32_t>(ctx_.nowMs - morphApplyAt_) < 0) return;
        if (morphKept_.empty() || !Valid(ctx_.ped) || !Same(morphPed_, ctx_.ped)) { morphApplyAt_ = 0; return; }
        const int method = MorphMethod();
        std::int32_t r = 1;
        if (morphPhase_ == 0) {
            if (method == 0) {
                const auto it = std::find_if(morphKept_.begin(), morphKept_.end(), [&](const auto& k) { return k.first == morphLast_; });
                if (it != morphKept_.end()) r = MorphWrite(it->first, it->second, 1);
                for (const auto& k : morphKept_)
                    if (k.first != morphLast_) MorphWrite(k.first, k.second, 0);
            } else {
                MorphWriteAll();
                r = morphKept_.empty() ? 1 : MorphWrite(morphKept_.front().first, morphKept_.front().second, 0);
            }
            if (r != 1) {
                char b[80];
                std::snprintf(b, sizeof(b), "Body: not available here (%d).", static_cast<int>(r));
                Notify(b);
                morphApplyAt_ = 0;
                return;
            }
            if (method == 1 || method == 3) { morphPhase_ = 1; return; }  // the rebind on the next frame
        } else if (morphPhase_ == 1) {
            MorphWrite(0, 0.0f, 2);
            if (method == 3) { morphPhase_ = 2; return; }
        } else {
            MorphWriteAll();
        }
        morphApplyAt_ = 0;
        morphPhase_ = 0;
        if (method == 0 || method == 3) morphRefreshUntil_ = ctx_.nowMs + 2000;
        char b[160];
        std::snprintf(b, sizeof(b), "trainer: body applied, method %d, %zu part(s)", method, morphKept_.size());
        Log(b);
    }
    void StepMorphRefresh() {
        StepMorphApply();
        if (morphApplyAt_ || morphKept_.empty() || ctx_.nowMs >= morphRefreshUntil_ || !Valid(ctx_.ped) || !Same(morphPed_, ctx_.ped))
            return;
        MorphWriteAll();
    }
    void HoldMapFog(Feature& f) {
        const auto reveal = shvi::sdk::EngineHash("VI_MAP_FOG_REVEAL");
        std::int32_t r = 1;
        if (!f.on) {
            r = shvi::invoke<std::int32_t>(reveal, false);
            if (r < 0 && r != -1) f.pendingOff = true;  // the fog is not put back yet: tried again (-1: not bound)
        } else {
            const auto state = shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_MAP_FOG_STATE"));
            if (state < 0 || (state & 3) != 3) r = shvi::invoke<std::int32_t>(reveal, true);
        }
        const std::int32_t told = r < 0 ? r : f.on ? 2 : 3;  // 2 revealed, 3 put back, < 0 the core's error
        if (told == mapFogLast_) return;
        mapFogLast_ = told;
        char b[96];
        if (r >= 0) std::snprintf(b, sizeof(b), "Map fog %s.", f.on ? "revealed" : "put back");
        else std::snprintf(b, sizeof(b), "Map fog: not available yet (%d); trying again.", static_cast<int>(r));
        Notify(b);
    }
    // A core hook switch (vi_combat_hooks.h): told every frame while on (the core reads the player's ped again), once
    // when it goes off. A refusal turns the feature off.
    void SendHook(Feature& f, const char* set, const char* counts, bool& sent, const char* note) {
        if (!f.on) {
            if (!sent) return;
            shvi::invoke<int>(shvi::sdk::EngineHash(set), false);
            sent = false;
            const auto n = shvi::invoke<std::uint64_t>(shvi::sdk::EngineHash(counts));
            char b[128];
            std::snprintf(b, sizeof(b), "trainer: %s off: %u of %u acted on", f.id.c_str(), static_cast<unsigned>(n >> 32),
                          static_cast<unsigned>(n & 0xFFFFFFFFu));
            Log(b);
            return;
        }
        if (shvi::invoke<int>(shvi::sdk::EngineHash(set), true) != 1) {
            f.on = false;
            sent = false;
            Notify(f.label + ": the game's hook could not be switched on (see shvi.log)");
            return;
        }
        if (!sent) Notify(note);
        sent = true;
    }

    // Attributes: the four ranks and their pairs, then the two stats of each, stopping at the first stat refused.
    void ApplyAttributes(const Ctx& c) {
        const auto hash = static_cast<std::uint32_t>(A::VI_GET_PLAYER_CHARACTER_HASH(A::GET_PLAYER_INDEX()));
        const attributes::Character* who = attributes::CharacterOf(hash);
        if (!who) { Notify("Skill ranks: play as Jason or Lucia."); return; }
        static const char* const kIds[] = {"player.attrhealth", "player.attrstamina", "player.attrmelee", "player.attrfocus"};
        int rank[4];
        for (int a = 0; a < 4; ++a) rank[a] = std::clamp(Find(kIds[a])->i, 0, 100);
        const auto key = static_cast<std::int32_t>(who->key);
        char b[256];
        int stats = 0;
        for (int a = 0; a < 4; ++a) {
            shvi::nativedb::_UNNAMED::_0xC9441974E6FA0BD7(key, a, rank[a]);
            shvi::nativedb::_UNNAMED::_0xC9441974E6FA0BD7(key, a + attributes::kPair, rank[a]);
            for (std::uint32_t kind : {attributes::kStatRank, attributes::kStatPoints}) {
                alignas(16) attributes::StatId id{kind, attributes::kItems[a], who->scope, -1};
                if (A::STAT_ID_SET_INT(shvi_p2u(&id), rank[a])) { ++stats; continue; }
                std::snprintf(b, sizeof(b), "trainer: skill ranks of %s: stat 0x%08X/0x%08X refused rank %d after %d stats; stopped",
                              who->name, kind, attributes::kItems[a], rank[a], stats);
                Log(b);
                Notify("Skill ranks: the game refused a stat; see the log.");
                return;
            }
        }
        int back[4];
        for (int a = 0; a < 4; ++a) back[a] = A::GET_ATTRIBUTE_RANK(c.ped, a);
        std::snprintf(b, sizeof(b),
                      "trainer: skill ranks of %s sent: health %d, stamina %d, melee stamina %d, focus %d (8 ranks, %d stats taken); "
                      "GET_ATTRIBUTE_RANK 0..3 reads %d %d %d %d",
                      who->name, rank[0], rank[1], rank[2], rank[3], stats, back[0], back[1], back[2], back[3]);
        Log(b);
        Notify(std::string("Skill ranks sent for ") + who->name + ".");
    }

    // ------------------------------------------------ FRO Trainer v0.6.0 ports (MIT, see NOTICE; Menyoo DX12 features)
    // Player > Criminal profile: the level shown in the pause menu, 0 Professional .. 4 Irredeemable, -1 not known.
    static int ProfileLevel(const attributes::Character& who) {
        const auto key = static_cast<std::int32_t>(who.key);
        if (AP::_0x8E7E5529D775CC9F(key) == 3) return 4;
        switch (AP::_0x6FD083FFCF8D1155(who.key)) {
            case 7: return 0;
            case 5: return 1;
            case 4: return 2;
            case 2: return 3;
            default: return -1;
        }
    }
    static constexpr const char* kProfileNames[5] = {"Professional", "Hardened", "Violent", "Psycho", "Irredeemable"};
    void SetProfile(const attributes::Character& who, int level, bool quiet = false) {
        if (level < 0 || level > 4) return;
        static const float kScore[5] = {10.0f, -25.0f, -55.0f, -85.0f, -100.0f};
        const auto key = static_cast<std::int32_t>(who.key);
        if (level == 4) {
            AP::_0x4FA3A918D3A62600(who.key, kScore[4]);
            AP::_0xB99BA0E3611EFFBB(key, 3);
        } else {
            if (AP::_0x8E7E5529D775CC9F(key) == 3) AP::_0xB99BA0E3611EFFBB(key, 0);  // out of Irredeemable first
            AP::_0x4FA3A918D3A62600(who.key, kScore[level]);
        }
        const int now = ProfileLevel(who);
        if (quiet) return;
        char b[160];
        if (now == level)
            std::snprintf(b, sizeof(b), "%s's criminal profile: %s", who.name, shvi::ui::Tr(kProfileNames[level]).c_str());
        else
            std::snprintf(b, sizeof(b), "%s's criminal profile did not change (the game shows %s)", who.name,
                          now >= 0 ? shvi::ui::Tr(kProfileNames[now]).c_str() : "?");
        Notify(b);
        char l[160];
        std::snprintf(l, sizeof(l), "trainer: criminal profile %s: asked %d, score now %.1f, level %d, state %d", who.name, level,
                      static_cast<double>(AP::_0xDBC5FD94E329B1B7(key)), static_cast<int>(AP::_0x6FD083FFCF8D1155(who.key)),
                      static_cast<int>(AP::_0x8E7E5529D775CC9F(key)));
        Log(l);
    }
    void SyncProfiles() {  // the menu was opened
        const Feature* f = Find("player.profilejason");
        if (f && Usable(*f) && haveCore_) ReadProfiles(false);
    }
    // The rows follow the game's levels (when the menu opens and on "Show the criminal profiles").
    void ReadProfiles(bool say) {
        std::string text;
        for (const attributes::Character* who : {&attributes::kJason, &attributes::kLucia}) {
            const int lv = ProfileLevel(*who);
            if (Feature* f = Find(who == &attributes::kJason ? "player.profilejason" : "player.profilelucia"); f && lv >= 0) f->i = lv;
            char b[96];
            std::snprintf(b, sizeof(b), "%s: %s (%.0f)", who->name, lv >= 0 ? shvi::ui::Tr(kProfileNames[lv]).c_str() : "?",
                          static_cast<double>(AP::_0xDBC5FD94E329B1B7(static_cast<std::int32_t>(who->key))));
            if (!text.empty()) text += "   ";
            text += b;
        }
        if (say) Notify(text);
    }
    const attributes::Character* Played(const char* what) {
        const auto hash = static_cast<std::uint32_t>(A::VI_GET_PLAYER_CHARACTER_HASH(A::GET_PLAYER_INDEX()));
        const attributes::Character* who = attributes::CharacterOf(hash);
        if (!who && hash != playedLogged_) {  // once per character, not every interval
            char b[128];
            std::snprintf(b, sizeof(b), "trainer: %s: playing neither Jason nor Lucia (character 0x%08X)", what, hash);
            Log(b);
        }
        playedLogged_ = who ? 0 : hash;
        return who;
    }
    // The XY direction an entity faces, normalised ((0, 1) when it has none).
    static Vec3 FlatForward(const Ref& e) {
        const Vec3 f = A::GET_ENTITY_FORWARD_VECTOR(e);
        const float len = std::sqrt(f.x * f.x + f.y * f.y);
        return len > 0.01f ? V(f.x / len, f.y / len, 0.0f) : V(0.0f, 1.0f, 0.0f);
    }
    void ReleaseRestrained() {
        if (!Valid(restrained_)) return;
        if (A::DOES_ENTITY_EXIST(restrained_)) {
            A::SET_ENABLE_HANDCUFFS(restrained_, false, false);
            A::SET_ENABLE_BOUND_ANKLES(restrained_, false);
            A::FREEZE_ENTITY_POSITION(restrained_, false);
            A::CLEAR_PED_TASKS(restrained_, true, true);
        }
        restrained_ = Ref{};
    }
    // The living person closest to the player within 20 m (never the player or the second playable character).
    // People the menu spawned are skipped: they belong to the game script that made them and ignored freeze,
    // hands up, attack and launch from the menu (2026-12-07), while passers-by obeyed.
    Ref NearestPerson(const Ctx& c) {
        const Ref other = exists_("VI_GET_SECONDARY_PLAYER_PED") ? A::VI_GET_SECONDARY_PLAYER_PED() : Ref{};
        const Vec3 me = A::GET_ENTITY_COORDS(c.ped, true);
        for (const Ref& p : Nearby(c, SHVI_ENTITY_PED, 20.0f, true)) {
            if (Same(p, other) || !A::IS_PED_HUMAN(p) || A::IS_PED_DEAD_OR_DYING(p, true)) continue;
            if (std::any_of(menuPeds_.begin(), menuPeds_.end(), [&](const Ref& m) { return Same(m, p); })) continue;
            char b[160];
            std::snprintf(b, sizeof(b), "trainer: nearest person %llX:%llX, model 0x%llX, %.1f m away",
                          static_cast<unsigned long long>(p.lo), static_cast<unsigned long long>(p.hi),
                          static_cast<unsigned long long>(ModelOf(p)), std::sqrt(Dist2(A::GET_ENTITY_COORDS(p, false), me)));
            Log(b);
            return p;
        }
        Notify("No living person within 20 m (people the menu spawned are left out).");
        return Ref{};
    }
    void UnfreezePeople() {
        for (const Ref& p : frozenPeople_)
            if (A::DOES_ENTITY_EXIST(p)) A::FREEZE_ENTITY_POSITION(p, false);
        frozenPeople_.clear();
    }
    void UnfreezeTraffic() {
        for (const Ref& v : frozenTraffic_)
            if (A::DOES_ENTITY_EXIST(v)) A::FREEZE_ENTITY_POSITION(v, false);
        frozenTraffic_.clear();
    }
    std::string LoadoutFile() const {
        const std::size_t slash = settingsFile_.find_last_of("\\/");
        return slash == std::string::npos ? std::string() : settingsFile_.substr(0, slash + 1) + "trainer_loadout.txt";
    }
    // Pushes the vehicles and peds around the player away from it (not the player's own car).
    void PushAway(const Ctx& c, float radius, float strength, float up, int limit) {
        const Vec3 me = A::GET_ENTITY_COORDS(c.ped, true);
        for (std::uint32_t kind : {static_cast<std::uint32_t>(SHVI_ENTITY_VEHICLE), static_cast<std::uint32_t>(SHVI_ENTITY_PED)}) {
            int n = 0;
            for (const Ref& e : Nearby(c, kind, radius, true)) {
                if (n++ >= limit) break;
                const Vec3 p = A::GET_ENTITY_COORDS(e, true);
                float dx = p.x - me.x, dy = p.y - me.y;
                const float d = std::max(std::sqrt(dx * dx + dy * dy), 0.5f);
                A::SET_ENTITY_VELOCITY(e, V(dx / d * strength, dy / d * strength, up));
            }
        }
    }
    // Vehicle stunts: a velocity along the car's facing (Menyoo's VehicleStunt and VehicleHopNow).
    void VehicleKick(const Ctx& c, float forward, float side, float up) {
        if (!c.inVehicle) { Notify("Get in a vehicle first."); return; }
        const Vec3 f = FlatForward(c.veh);
        const Vec3 right = V(f.y, -f.x, 0.0f);
        A::SET_ENTITY_VELOCITY(c.veh, V(f.x * forward + right.x * side, f.y * forward + right.y * side, up));
    }
    static std::vector<std::string> PlaceCategories() {
        std::vector<std::string> out;
        for (const MenyooPlace& p : kMenyooPlaces)
            if (std::find(out.begin(), out.end(), p.category) == out.end()) out.emplace_back(p.category);
        return out;
    }
    static std::vector<const MenyooPlace*> PlacesIn(const std::string& category) {
        std::vector<const MenyooPlace*> out;
        for (const MenyooPlace& p : kMenyooPlaces)
            if (category == p.category) out.push_back(&p);
        return out;
    }
    std::string CurrentPlaceCategory() {
        const Feature* f = Find("tp.placecat");
        return f && f->i >= 0 && f->i < static_cast<int>(f->options.size()) ? f->options[static_cast<std::size_t>(f->i)] : "";
    }
    void RefillPlaces() {
        Feature* f = Find("tp.place");
        if (!f) return;
        f->options.clear();
        for (const MenyooPlace* p : PlacesIn(CurrentPlaceCategory())) f->options.emplace_back(p->name);
        if (f->options.empty()) f->options.emplace_back("(none)");
        f->i = 0;
        OptionsChanged();
    }
    // Freeze the world (Menyoo's Freeze World): pedestrians and vehicles around, not the player nor the car in use.
    void HoldFrozenWorld(const Ctx& c, Feature& f) {
        if (!f.on) {
            for (const Ref& e : frozenWorld_)
                if (A::DOES_ENTITY_EXIST(e)) A::FREEZE_ENTITY_POSITION(e, false);
            frozenWorld_.clear();
            return;
        }
        // The car the player is in now is not frozen (it may have been while the player was on foot); gone ones dropped.
        frozenWorld_.erase(std::remove_if(frozenWorld_.begin(), frozenWorld_.end(),
                                          [&](const Ref& e) {
                                              if (c.inVehicle && Same(e, c.veh)) {
                                                  A::FREEZE_ENTITY_POSITION(e, false);
                                                  return true;
                                              }
                                              return !A::DOES_ENTITY_EXIST(e);
                                          }),
                           frozenWorld_.end());
        for (std::uint32_t kind : {static_cast<std::uint32_t>(SHVI_ENTITY_PED), static_cast<std::uint32_t>(SHVI_ENTITY_VEHICLE)}) {
            int n = 0;
            for (const Ref& e : Nearby(c, kind, 95.0f, true)) {
                if (n++ >= 24) break;
                // 2026-12-11: what the menu spawns is left alone (frozen in the air where it appeared)
                if (std::any_of(spawned_.begin(), spawned_.end(), [&](const Ref& r) { return Same(r, e); })) continue;
                A::FREEZE_ENTITY_POSITION(e, true);
                if (std::none_of(frozenWorld_.begin(), frozenWorld_.end(), [&](const Ref& k) { return Same(k, e); }))
                    frozenWorld_.push_back(e);
            }
        }
    }
    // Undressing (Menyoo's StripPlayerClothes): the core removes the clothing categories, then the bare body parts the
    // clothes hid are fitted back one at a time, each streamed first (polled every 4 frames, kItemPolls times at most;
    // the core asks for it again after 16 polls, its kRequestRepeat).
    static constexpr int kItemPolls = 90 / 4;
    static constexpr std::uint32_t kBaseOutfit = 0x64A56FFBu, kUnderwearOutfit = 0x0B06CC3Au, kDefaultOutfit = 0x2F6863DDu;
    static constexpr std::uint32_t kDefaultVariation = 0x44E21C90u;
    void StartStrip(const Ctx& c) {
        const auto removed = shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_PED_STRIP_CLOTHES"), c.ped.lo, c.ped.hi);
        if (removed < 0) {
            char b[80];
            std::snprintf(b, sizeof(b), "Undress: not available here (%d).", static_cast<int>(removed));
            Notify(b);
            return;
        }
        itemQueue_.clear();
        itemWait_ = 0;
        for (int part = 0; part < 3; ++part) {
            const auto item = shvi::invoke<std::int64_t>(shvi::sdk::EngineHash("VI_PED_BASE_BODY_ITEM"), c.ped.lo, c.ped.hi, part);
            if (item > 0) itemQueue_.push_back({static_cast<std::uint32_t>(item), true, "Undressed."});  // stacked on what is left
        }
        if (removed == 0 && itemQueue_.empty()) {
            WearOutfit(c, kBaseOutfit);  // Menyoo's fallback: the model's bare outfit
            return;
        }
        itemQueueDone_ = "Undressed.";
        Notify("Undressing...");
    }
    // A wardrobe item or a tattoo: fitted through the same queue (streamed first). Clothes replace the slot's item.
    // For Chiev Core, the roleplay resource of SixM servers: its character page asks through trainer_cmd.txt (SixM's
    // chiev.run). "rp.wear <item hex>" puts one wardrobe item on the story character played; "rp.story jason|lucia"
    // takes control of that story character unless already playing them.
    void RpWear(std::uint32_t item) {
        for (const MenyooItem& it : kMenyooWardrobe)
            if (it.item == item) {
                if (BlockedSlot(it.group)) return;
                if (!WearFromWardrobe(item)) WearItem(it, true, "Item on.");
                return;
            }
        Log("trainer: rp.wear: not a wardrobe item");
    }
    // "rp.clear <category hex>": takes off what the story character wears in one wardrobe category (a slot left
    // empty in the character page). Only the wardrobe's own categories, never a blocked slot's.
    void RpClear(std::uint32_t cat) {
        bool known = false;
        for (const MenyooItem& it : kMenyooWardrobe)
            if (it.category == cat) { known = !BlockedSlot(it.group) && std::string(it.group) != "underwear" && std::string(it.group) != "hair"; break; }
        const std::uint32_t me = MyCharacter();
        if (!known || !Valid(ctx_.ped) || (me != 0x072B3FF4u && me != 0xD058819Fu)) return;
        std::uint32_t cats[1] = {cat};
        shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_PED_REMOVE_CATEGORIES"), ctx_.ped.lo, ctx_.ped.hi, cats, 1, 1);
    }
    // rp.cam on|off: Chiev Core's character page. A camera in front of the player, facing them, moved to
    // their right so they stand in the right half of the screen (the page covers the left half). Made with the
    // first-person camera's engine (cam_), the only way a camera is safe from the trainer.
    void RpCam(bool on) { rpCamWant_ = on; }
    void StepRpCam(Ctx& c) {
        if (!rpCamWant_) {
            if (rpCam_.cam >= 0) {
                if (A::IS_CAM_RENDERING(rpCam_.cam)) cam_.render(false);
                cam_.destroy(rpCam_.cam);
                rpCam_ = {};
                Log("trainer: rp.cam off");
            }
            return;
        }
        if (rpCam_.cam < 0) {
            if (fp_.cam >= 0) StopFirstPerson("Chiev Core's character camera");
            if (c.nowMs - rpCam_.tried < 2000) return;
            rpCam_.tried = c.nowMs;
            std::string why = cam_.problem ? cam_.problem() : "no camera engine";
            if (why.empty() && cam_.state() != fpcam::kOff) why = "a script camera is already on screen";
            if (!why.empty()) {
                if (!rpCam_.said) Log("trainer: rp.cam waits: " + why);
                rpCam_.said = true;
                return;
            }
            const int cam = cam_.create(fpcam::kDefaultScripted);
            if (cam < 0) return;
            const std::uint32_t tried = rpCam_.tried;
            rpCam_ = {};
            rpCam_.cam = cam;
            rpCam_.tried = tried;
            A::SET_CAM_FOV(cam, 42.0f);
            A::SET_CAM_ACTIVE(cam, true);
            cam_.render(true);
            Log("trainer: rp.cam on, camera " + std::to_string(cam));
        }
        if (!A::DOES_CAM_EXIST(rpCam_.cam)) {
            rpCam_ = {};
            return;
        }
        if (!rpCam_.attached || !Same(c.ped, rpCam_.ped)) {
            // from the ped's middle: x right, y forward, z up
            A::ATTACH_CAM_TO_ENTITY(rpCam_.cam, c.ped, V(0.85f, 2.8f, 0.15f), true);
            rpCam_.attached = true;
            rpCam_.ped = c.ped;
        }
        A::SET_CAM_ROT(rpCam_.cam, V(-3.0f, 0.0f, A::GET_ENTITY_HEADING(c.ped) + 180.0f), 2, false);
    }
    void RpStory(bool jason) {
        const std::uint32_t want = jason ? 0x072B3FF4u : 0xD058819Fu;
        if (MyCharacter() == want) return;
        // One switch at a time, and none within 10 s of the last: five asked in 2 s closed the game (2026-12-14).
        const std::uint32_t now = clock_();
        if (takeAt_ || takeCheck_ || (rpStoryAt_ && now - rpStoryAt_ < 10000)) {
            Log("trainer: rp.story: a switch is already under way; not asked again");
            return;
        }
        rpStoryAt_ = now;
        if (Feature* f = Find("player.storytake")) Activate(*f);
    }
    void WearItem(const MenyooItem& it, bool stack, const char* done) {
        itemQueue_.push_back({it.item, stack, done});
        itemQueueDone_ = done;
        char b[160];
        std::snprintf(b, sizeof(b), "Putting on %s...", it.name);
        Notify(b);
    }
    // The body parts set, written again after an outfit (Menyoo does it too): the outfit's rebind put the model's back.
    void StepMorphRewrite() {
        if (!morphRewriteAt_ || static_cast<std::int32_t>(ctx_.nowMs - morphRewriteAt_) < 0) return;
        morphRewriteAt_ = 0;
        if (!Same(morphPed_, ctx_.ped)) return;
        const auto set = shvi::sdk::EngineHash("VI_PED_SET_BODY_MORPH");
        // The first one written, rebound and written again (mode 1); the others written after the rebind (mode 0).
        for (std::size_t k = 0; k < morphKept_.size(); ++k)
            shvi::invoke<std::int32_t>(set, ctx_.ped.lo, ctx_.ped.hi, morphKept_[k].first, morphKept_[k].second, k == 0 ? 1 : 0);
    }
    void StepStrip() {
        if (itemQueue_.empty() || frame_ % 4 != 0) return;
        const QueuedItem q = itemQueue_.front();
        const auto r = shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_PED_EQUIP_METAPED_ITEM"), ctx_.ped.lo, ctx_.ped.hi, q.item,
                                                  kDefaultVariation, true, q.stack);
        // Still streaming: polled kItemPolls times (the core asks for it again every 16, kRequestRepeat, so once in a try).
        if (r == 2 && ++itemWait_ < kItemPolls) return;
        if (r != 1) {
            char b[96];
            std::snprintf(b, sizeof(b), "trainer: MetaPed item 0x%08X not fitted (%d)", q.item, static_cast<int>(r));
            Log(b);
            if (r == 2) itemQueueDone_ = "An item did not load in time: try again.";
            else if (itemQueue_.size() == 1 && r == 0) itemQueueDone_ = "That item is not one of this character's.";
            else if (itemQueue_.size() == 1 && r < 0) itemQueueDone_ = "Not available here.";
        }
        itemQueue_.erase(itemQueue_.begin());
        itemWait_ = 0;
        if (itemQueue_.empty()) Notify(itemQueueDone_);
    }
    // Wardrobe and tattoo lists: the items of the slot or zone picked, for the character played (both when neither).
    char PlayedGender() {
        const auto hash = static_cast<std::uint32_t>(A::VI_GET_PLAYER_CHARACTER_HASH(A::GET_PLAYER_INDEX()));
        const attributes::Character* who = attributes::CharacterOf(hash);
        return !who ? 'U' : who->key == attributes::kJason.key ? 'M' : 'F';
    }
    template <std::size_t N>
    static std::vector<std::string> Groups(const MenyooItem (&items)[N]) {
        std::vector<std::string> out;
        for (const MenyooItem& it : items)
            if (!BlockedSlot(it.group) && std::find(out.begin(), out.end(), it.group) == out.end()) out.emplace_back(it.group);
        return out;
    }
    // Wardrobe slots that made the character disappear in the 2026-12-06 larp 1.1.8 test: left out of the slot list.
    static bool BlockedSlot(const std::string& group) { return group == "haircolor" || group == "bags"; }
    template <std::size_t N>
    void ListItems(const MenyooItem (&items)[N], const char* groupId, const char* listId, std::vector<int>& index) {
        Feature* g = Find(groupId);
        Feature* f = Find(listId);
        index.clear();
        f->options.clear();
        f->i = 0;
        const std::string group = g->i >= 0 && g->i < static_cast<int>(g->options.size()) ? g->options[static_cast<std::size_t>(g->i)] : "";
        if (BlockedSlot(group)) {
            f->options.emplace_back("(blocked: it made the character disappear)");
            OptionsChanged();
            return;
        }
        const char gender = haveCore_ && exists_("VI_GET_PLAYER_CHARACTER_HASH") ? PlayedGender() : 'U';
        for (std::size_t k = 0; k < N; ++k) {
            const MenyooItem& it = items[k];
            if (group != it.group || (gender != 'U' && it.gender != 'U' && it.gender != gender)) continue;
            index.push_back(static_cast<int>(k));
            f->options.emplace_back(it.name);
        }
        if (f->options.empty()) f->options.emplace_back("(none)");
        OptionsChanged();
    }
    // Fitting a spoiler crashed the game once (larp 1.1.8, 2026-12-06). The category is allowed again so the crash can
    // be traced: every fit and removal in it is logged step by step (FitPart), with the car's item list before and after.
    static constexpr std::uint32_t kSpoilerCategory = 0x8CB81681u;
    // Fits (fit true) or removes one part, with a log line before and after each game call: the log is flushed line by
    // line, so after a crash the last "begin" line without its "end" names the call that was running. (Spoilers were
    // kept out of the editor after a crash; fitted this way they worked in game, 2026-12-13.)
    void FitPart(const Ref& veh, std::uint32_t cat, std::uint32_t item, bool fit, const char* who) {
        const bool spoiler = cat == kSpoilerCategory;
        char b[200];
        std::snprintf(b, sizeof(b), "trainer: %s: %s part 0x%08X (category 0x%08X%s) on car %016llX:%016llX: begin", who,
                      fit ? "fit" : "remove", item, cat, spoiler ? ", spoiler" : "", static_cast<unsigned long long>(veh.hi),
                      static_cast<unsigned long long>(veh.lo));
        EdLog(b);
        if (fit) AU::_0xF8D9720AB9633C40(veh, static_cast<std::int32_t>(item));
        else AU::_0xBAF45734DD937C4E(veh, static_cast<std::int32_t>(item));
        std::snprintf(b, sizeof(b), "trainer: %s: %s part 0x%08X: end", who, fit ? "fit" : "remove", item);
        EdLog(b);
    }
    // The car's look applied again after parts changed, logged the same way (begin / end).
    void ApplyVariationLogged(const Ref& veh, const char* who) {
        char b[120];
        std::snprintf(b, sizeof(b), "trainer: %s: refresh the car: begin", who);
        EdLog(b);
        shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_VEHICLE_APPLY_VARIATION"), veh.lo, veh.hi);
        std::snprintf(b, sizeof(b), "trainer: %s: refresh the car: end", who);
        EdLog(b);
    }
    // Vehicle tuning (Menyoo's LSC page): the core lists a category's items for this car; the natives fit and remove one.
    std::vector<std::uint32_t> ModItems(const Ref& veh, std::uint32_t category, std::int32_t* total) {
        std::vector<std::uint32_t> items(256);
        auto n = shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_VEHICLE_MOD_LIST"), veh.lo, veh.hi, category, items.data(),
                                            static_cast<std::int32_t>(items.size()));
        // The call says how many there are, writing at most max: a car had more than 256 categories (2026-12-11),
        // so read again with room for all of them (bounded: a bad count does not allocate without end).
        if (n > static_cast<std::int32_t>(items.size()) && n <= 65536) {
            items.assign(static_cast<std::size_t>(n), 0u);
            n = shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_VEHICLE_MOD_LIST"), veh.lo, veh.hi, category, items.data(),
                                           static_cast<std::int32_t>(items.size()));
        }
        *total = n;
        items.resize(static_cast<std::size_t>(std::clamp<std::int32_t>(n, 0, static_cast<std::int32_t>(items.size()))));
        return items;
    }
    void ListModItems(const Ctx& c) {
        Feature* f = Find("veh.moditem");
        modItems_.clear();
        f->options.clear();
        f->i = 0;
        if (!c.inVehicle) {
            f->options.emplace_back("(get in a vehicle)");
            OptionsChanged();
            return;
        }
        const int cat = Find("veh.modcat")->i;
        if (cat < 0 || cat >= static_cast<int>(modCats_.size())) return;
        const std::uint32_t catHash = modCats_[static_cast<std::size_t>(cat)];
        std::int32_t total = 0;
        modItems_ = ModItems(c.veh, catHash, &total);
        char b[64];
        std::string line = "trainer: parts of category ";
        std::snprintf(b, sizeof(b), "0x%08X:", catHash);
        line += b;
        for (std::size_t k = 0; k < modItems_.size(); ++k) {
            std::snprintf(b, sizeof(b), "%zu of %zu (0x%08X)", k + 1, modItems_.size(), modItems_[k]);
            f->options.emplace_back(b);
            std::snprintf(b, sizeof(b), " 0x%08X", modItems_[k]);
            line += b;
        }
        Log(line.c_str());
        if (modItems_.empty()) f->options.emplace_back(total < 0 ? "(not available)" : "(none for this car)");
        modVeh_ = modItems_.empty() ? Ref{} : c.veh;
        OptionsChanged();
    }
    // Only on the car the parts were listed for: another car may not have the item slot these natives write to.
    void FitModItem(const Ctx& c, bool fit) {
        const int i = Find("veh.moditem")->i;
        if (!c.inVehicle || i < 0 || i >= static_cast<int>(modItems_.size())) { Notify("List the parts first (in the car)."); return; }
        if (!Same(modVeh_, c.veh)) { Notify("Those parts were listed for another car: list them again."); return; }
        const int cat = Find("veh.modcat")->i;
        const std::uint32_t catHash = cat >= 0 && cat < static_cast<int>(modCats_.size()) ? modCats_[static_cast<std::size_t>(cat)] : 0;
        FitPart(c.veh, catHash, modItems_[static_cast<std::size_t>(i)], fit, "tuning");
        char b[96];
        std::snprintf(b, sizeof(b), "trainer: part 0x%08X %s", modItems_[static_cast<std::size_t>(i)], fit ? "fitted" : "removed");
        Log(b);
        Notify(fit ? "Part fitted." : "Part removed.");
    }
    // The car's own part categories (VI_VEHICLE_MOD_LIST with category 0), in place of Menyoo's GTA V list: VI has
    // categories that list does not name (lights, for one). Known ones keep their name, the others show their hash.
    void ListCarCategories(const Ctx& c) {
        if (!c.inVehicle) { Notify("Get in a vehicle first."); return; }
        std::int32_t total = 0;
        const auto cats = ModItems(c.veh, 0, &total);
        if (cats.empty()) { Notify(total < 0 ? "Part categories: not available." : "This car has no part categories."); return; }
        Feature* f = Find("veh.modcat");
        modCats_ = cats;
        f->options.clear();
        f->i = 0;
        char b[64];
        std::string line = "trainer: this car's part categories:";
        for (std::uint32_t h : cats) {
            const char* known = nullptr;
            for (const MenyooModCategory& m : kMenyooModCategories)
                if (m.hash == h) known = m.name;
            if (known) std::snprintf(b, sizeof(b), "%s", known);
            else std::snprintf(b, sizeof(b), "Unnamed 0x%08X", h);
            f->options.emplace_back(b);
            std::snprintf(b, sizeof(b), " 0x%08X%s", h, known ? "" : "?");
            line += b;
        }
        Log(line.c_str());
        modItems_.clear();
        Feature* items = Find("veh.moditem");
        items->options.assign(1, "(list the parts first)");
        items->i = 0;
        OptionsChanged();
        std::snprintf(b, sizeof(b), "%zu part categories read from this car.", cats.size());
        Notify(b);
    }

    // ---------------------------------------------------------------- Car editor
    // Every part category the car has (VI_VEHICLE_MOD_LIST, category 0), one row each: Left/Right fits the
    // category's parts one after the other on the car (the game's own fit native, no garage, so nothing is locked),
    // "Stock" takes off the one fitted here. Category names are joaat hashes: the known ones (part_names.inc,
    // shvi\trainer_partnames.txt) show by name, under a heading by kind; the others by hash.
    void SetPartNamesFile(std::string path) {
        partNamesFile_ = std::move(path);
        userPartNames_.clear();
        std::FILE* f = partNamesFile_.empty() ? nullptr : std::fopen(partNamesFile_.c_str(), "r");
        if (!f) return;
        char line[256];
        while (std::fgets(line, sizeof(line), f)) {
            unsigned h = 0;
            char name[200] = {};
            if (std::sscanf(line, "0x%x %199[^\r\n]", &h, name) == 2 && name[0]) userPartNames_[h] = name;
        }
        std::fclose(f);
    }
    // Specialist mod shops. VI's mod shops each serve a kind of vehicle (donks, lowriders, off-road, tuners...) and
    // sell parts the others do not. The game's catalog gives each part (its item flags) and each car (its vehicle
    // info flags) a set of these kinds, one bit each. The bits were matched to the kinds by the cars that carry them
    // and by each specialist's own build packages, which carry its bit. The car editor fits any part, whatever the
    // shop, so this only names where a part comes from and lets the list be cut down to one kind.
    // The flags themselves are the player's game data: shvi\trainer_partshops.txt, made on their PC, not this source.
    struct ShopKind { int bit; const char* name; };
    static constexpr ShopKind kShopKinds[] = {{0, "Donk"},       {2, "Luxury"},      {3, "Hot rod"},     {4, "Lowrider"},
                                              {5, "Muscle"},     {6, "Off-road"},    {7, "Racing"},      {9, "Retro"},
                                              {10, "Tuner"},     {11, "Car shops"},  {12, "Chopper"},    {13, "Dirt bike"},
                                              {14, "Sports bike"}, {16, "Bike shops"}};
    static const char* ShopKindName(int bit) {
        for (const ShopKind& k : kShopKinds)
            if (k.bit == bit) return k.name;
        return "Special";  // a bit no shop above is known to use (a few off-road tyres carry one)
    }
    // "Tuner", "Tuner, Luxury", "Tuner, Luxury +2": at most `most` kinds by name; empty for no bit.
    static std::string ShopKindsText(std::uint64_t flags, std::size_t most = 2) {
        std::string out;
        std::size_t shown = 0, more = 0;
        for (int b = 0; b < 64; ++b) {
            if (!((flags >> b) & 1)) continue;
            if (shown < most) {
                out += (shown ? ", " : "");
                out += ShopKindName(b);
                ++shown;
            } else {
                ++more;
            }
        }
        if (more) out += " +" + std::to_string(more);
        return out;
    }
    // "0xHASH 0xBITS" lines: under "# Parts" a part's 32-bit hash, under "# Cars" a car's 64-bit model key.
    void SetPartShopsFile(std::string path) {
        partShopsFile_ = std::move(path);
        partShops_.clear();
        carShops_.clear();
        std::FILE* f = partShopsFile_.empty() ? nullptr : std::fopen(partShopsFile_.c_str(), "r");
        if (!f) return;
        char line[128];
        bool cars = false;
        while (std::fgets(line, sizeof(line), f)) {
            if (line[0] == '#') {
                if (std::strncmp(line, "# Cars", 6) == 0) cars = true;
                if (std::strncmp(line, "# Parts", 7) == 0) cars = false;
                continue;
            }
            unsigned long long h = 0, bits = 0;
            if (std::sscanf(line, "0x%llx 0x%llx", &h, &bits) != 2 || !bits) continue;
            if (cars) carShops_[h] = bits;
            else if (h <= 0xFFFFFFFFull) partShops_[static_cast<std::uint32_t>(h)] = bits;
        }
        std::fclose(f);
    }
    std::uint64_t PartShops(std::uint32_t item) const {
        auto it = partShops_.find(item);
        return it == partShops_.end() ? 0 : it->second;
    }
    // The "Show parts from" filter: -1 every part, -2 the parts no specialist is tied to, else one kind's bit.
    bool EdShows(std::uint32_t item) const {
        const int bit = edShop_ >= 0 && edShop_ < static_cast<int>(edShopBits_.size()) ? edShopBits_[static_cast<std::size_t>(edShop_)] : -1;
        if (bit == -1) return true;
        const std::uint64_t f = PartShops(item);
        return bit == -2 ? f == 0 : ((f >> bit) & 1) != 0;
    }
    // The filter's choices for the car just read: every kind its parts carry, with how many, the car's own first.
    void EdShopChoices() {
        edShop_ = 0;
        edShopBits_.assign(1, -1);
        edShopOpts_.assign(1, "Every shop");
        if (partShops_.empty()) return;
        std::map<int, std::size_t> perBit;
        std::size_t untagged = 0;
        for (const EdCat& e : ed_)
            for (std::uint32_t it : e.items) {
                const std::uint64_t f = PartShops(it);
                if (!f) ++untagged;
                for (int b = 0; b < 64; ++b)
                    if ((f >> b) & 1) ++perBit[b];
            }
        char b[96];
        auto add = [&](int bit, std::size_t n) {
            std::snprintf(b, sizeof(b), "%s%s (%zu)", ShopKindName(bit), ((edCarShops_ >> bit) & 1) ? ", this car's" : "", n);
            edShopBits_.push_back(bit);
            edShopOpts_.emplace_back(b);
        };
        for (const auto& [bit, n] : perBit)
            if ((edCarShops_ >> bit) & 1) add(bit, n);
        for (const auto& [bit, n] : perBit)
            if (!((edCarShops_ >> bit) & 1)) add(bit, n);
        if (untagged) {
            std::snprintf(b, sizeof(b), "No specialist (%zu)", untagged);
            edShopBits_.push_back(-2);
            edShopOpts_.emplace_back(b);
        }
    }
    std::string PartCategoryName(std::uint32_t h) const {
        if (auto it = userPartNames_.find(h); it != userPartNames_.end()) return it->second;
        for (const PartName& p : kPartNames)
            if (p.hash == h) return p.name;
        return {};
    }
    static std::string PrettyPart(const std::string& raw) {
        std::string out;
        std::size_t i = 0;
        while (i <= raw.size()) {
            std::size_t j = raw.find('_', i);
            if (j == std::string::npos) j = raw.size();
            std::string w = raw.substr(i, j - i);
            if (w == "f") w = "front";
            else if (w == "r") w = "rear";
            else if (w == "l") w = "left";
            if (!w.empty()) out += (out.empty() ? "" : " ") + w;
            i = j + 1;
        }
        if (!out.empty() && out[0] >= 'a' && out[0] <= 'z') out[0] = static_cast<char>(out[0] - 'a' + 'A');
        return out;
    }
    static const char* const* EdGroups() {
        // Wheel size and fitment first (GitHub issue #12, 2026-12-15: tyre size and wheel offset asked for)
        static const char* const k[] = {"Wheel size and fitment", "Lights", "Not named yet", "Body", "Paint and materials", "Wheels and brakes",
                                        "Stickers, plates and livery", "Interior", "Performance and security", "Wear and dirt",
                                        "Other", nullptr};
        return k;
    }
    static std::string PartGroup(const std::string& name) {
        if (name.empty()) return "Not named yet";
        std::string n = name;  // internal names are lower case, display names (the garage's) are not
        for (char& ch : n)
            if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
        auto has = [&](std::initializer_list<const char*> ws) {
            for (const char* w : ws)
                if (n.find(w) != std::string::npos) return true;
            return false;
        };
        // the game's own size and fitment categories: rim size, camber, tyre wall, tyre presets (front and rear)
        if (has({"rim_size", "camber", "tyres_wall", "tyre_presets"})) return "Wheel size and fitment";
        if (has({"light", "lamp", "neon", "led", "xenon", "glow", "beam"})) return "Lights";
        if (has({"wear", "dirt"})) return "Wear and dirt";
        if (has({"interior", "seat", "dash", "steering", "speaker", "shifter", "upholstery", "leather", "cloth", "suede",
                 "alcantara", "stitch", "headliner", "carpet"}))
            return "Interior";
        if (has({"rim", "wheel", "tyre", "tire", "caliper", "brakedisc", "hubcap"})) return "Wheels and brakes";
        if (has({"sticker", "badge", "plate", "livery", "plaque", "decal", "stripe", "vinyl", "wrap", "sunstrip"}))
            return "Stickers, plates and livery";
        if (has({"engine", "boost", "handling", "drive", "brake", "suspension", "transmission", "audio", "armour", "immobilizer",
                 "tracker", "alarm"}))
            return "Performance and security";
        if (has({"bumper", "bonnet", "boot", "grill", "skirt", "wing", "roof", "door", "spoiler", "splitter", "mirror", "exhaust",
                 "snorkel", "aerial", "chassis", "window", "cargo", "hood", "trim", "style", "tint", "mudguard", "handguard",
                 "sissybar", "catches", "diffuser", "fender", "bullbar", "toolbox"}))
            return "Body";
        // after Body, so a carbon hood stays a body part: what a row of colours or finishes is made of
        if (has({"paint", "gloss", "matte", "metallic", "pearl", "chrome", "carbon", "plastic", "anodized", "flake", "glitter",
                 "colour", "color", "finish", "material"}))
            return "Paint and materials";
        return "Other";
    }
    void ScanCarEditor(const Ref& veh) {
        ed_.clear();
        std::fill(std::begin(edSel_), std::end(edSel_), 0);
        ++edGen_;
        edVeh_ = veh;
        edCarShops_ = 0;
        edModel_ = exists_("GET_ENTITY_MODEL") ? ModelOf(veh) : 0;
        if (auto it = carShops_.find(edModel_); it != carShops_.end()) edCarShops_ = it->second;
        std::int32_t total = 0;
        const auto cats = ModItems(veh, 0, &total);
        std::size_t parts = 0, named = 0;
        for (std::uint32_t h : cats) {
            if (ed_.size() >= kEdMax) break;
            EdCat e;
            e.hash = h;
            e.name = PartCategoryName(h);
            e.group = PartGroup(e.name);
            std::int32_t n = 0;
            e.items = ModItems(veh, h, &n);
            parts += e.items.size();
            named += e.name.empty() ? 0 : 1;
            ed_.push_back(std::move(e));
        }
        EdShopChoices();
        EdFindBuilds();
        EdFindLooks();
        char b[160];
        std::snprintf(b, sizeof(b), "trainer: car editor read %zu part categories (%zu named), %zu parts", ed_.size(), named, parts);
        EdLog(b);
        EdReadOriginal();
        std::string line;  // every category and its parts, to name them later
        for (const EdCat& e : ed_) {
            std::snprintf(b, sizeof(b), "trainer: car editor 0x%08X %s:", e.hash, e.name.empty() ? "?" : e.name.c_str());
            line = b;
            for (std::uint32_t it : e.items) {
                std::snprintf(b, sizeof(b), " 0x%08X", it);
                line += b;
            }
            EdLog(line);
        }
        OptionsChanged();
    }
    // Reads the car the player is in while the Car editor page is open (twice a second at most), so getting in a
    // car costs nothing otherwise; the list stays for the last car after getting out.
    void StepCarEditor(std::uint32_t now) {
        EdStepPending(now);
        if (now - edLook_ < 500) return;
        edLook_ = now;
        if (!edPage_ || !menu_ || !menu_->IsOpen() || &menu_->Current() != edPage_) return;
        if (!ctx_.inVehicle || Same(ctx_.veh, edVeh_) || !exists_("VI_VEHICLE_MOD_LIST")) return;
        ScanCarEditor(ctx_.veh);
    }
    // The editor's own lines go to shvi.log only (Log would also show them on screen as a feature's result).
    static void EdLog(const std::string& s) {
        if (shvi::api() && shvi::api()->log) shvi::api()->log(s.c_str());
    }
    // The editor changes parts only on the car it read, with the player in it, and with the fit natives bound.
    bool EdReady() {
        if (!ctx_.inVehicle || !Same(ctx_.veh, edVeh_) || ed_.empty()) {
            Notify("Get back in the car these parts were read from.");
            return false;
        }
        if (!exists_("_0xF8D9720AB9633C40") || !exists_("_0xBAF45734DD937C4E")) {
            Notify("Fitting parts is not available in this build.");
            return false;
        }
        return true;
    }
    // The parts on the car now, category -> part (VI_VEHICLE_ITEMS_READ: the game's own list, read only). False when
    // that list cannot be read; then the editor knows only the parts it fitted itself.
    bool EdCarParts(std::unordered_map<std::uint32_t, std::uint32_t>* out) {
        out->clear();
        if (!exists_("VI_VEHICLE_ITEMS_READ")) return false;
        std::vector<std::uint32_t> buf(2 * 512);
        const auto n = shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_VEHICLE_ITEMS_READ"), edVeh_.lo, edVeh_.hi, buf.data(),
                                                  static_cast<std::int32_t>(buf.size() / 2));
        if (n < 0) {
            char b[96];
            std::snprintf(b, sizeof(b), "trainer: car editor: the car's parts could not be read (%d)", n);
            EdLog(b);
            return false;
        }
        for (std::int32_t k = 0; k < n && k < 512; ++k) (*out)[buf[2 * static_cast<std::size_t>(k)]] = buf[2 * static_cast<std::size_t>(k) + 1];
        return true;
    }
    // Undo, saved looks and putting one on need the car's own parts: without them they would leave rows empty (the
    // game, 2026-12-13: a look kept one part and putting it on undid nothing). They refuse instead.
    bool EdCanReadCar() {
        if (exists_("VI_VEHICLE_ITEMS_READ")) return true;
        Notify("Needs the newer Chiev core (shvi_core.dll): this one cannot read the car's parts.");
        return false;
    }
    static int IndexOf(const std::vector<std::uint32_t>& v, std::uint32_t x) {
        for (std::size_t k = 0; k < v.size(); ++k)
            if (v[k] == x) return static_cast<int>(k);
        return -1;
    }
    // Each row's part as the car came (what "Stock" puts back), read once when the editor reads the car.
    void EdReadOriginal() {
        std::unordered_map<std::uint32_t, std::uint32_t> on;
        if (!EdCarParts(&on)) return;
        std::size_t inRows = 0, offered = 0;
        for (EdCat& e : ed_) {
            auto it = on.find(e.hash);
            if (it == on.end()) continue;
            e.orig = it->second;
            e.origAt = IndexOf(e.items, e.orig);
            e.fitted = e.origAt;
            ++inRows;
            offered += e.origAt >= 0 ? 1 : 0;
        }
        char b[160];
        std::snprintf(b, sizeof(b), "trainer: car editor: the car has %zu parts on, %zu in the editor's categories (%zu of them in their row)",
                      on.size(), inRows, offered);
        EdLog(b);
    }
    // Row i gets part `at` (an index into its items; -1: none). The part on the car in that row is taken off first,
    // unless it is the car's own: fitting a part puts it in the place of the one there (the game does that itself).
    // Each game call is logged (FitPart).
    void EdFit(std::size_t i, int at, const char* who) {
        EdCat& e = ed_[i];
        if (e.fitted >= 0 && e.fitted < static_cast<int>(e.items.size()) && (at < 0 || e.fitted != e.origAt)) {
            FitPart(edVeh_, e.hash, e.items[static_cast<std::size_t>(e.fitted)], false, who);
            e.fitted = -1;
        }
        if (at >= 0 && at < static_cast<int>(e.items.size())) {
            FitPart(edVeh_, e.hash, e.items[static_cast<std::size_t>(at)], true, who);
            e.fitted = at;
        }
    }
    // Row i back as the car came (its part when the editor read it, or none). True when a part changed.
    bool EdStock(std::size_t i, const char* who) {
        EdCat& e = ed_[i];
        if (e.origAt >= 0) {
            if (e.fitted == e.origAt) return false;
            EdFit(i, e.origAt, who);
            return true;
        }
        if (e.fitted < 0) return false;  // nothing fitted here, or the car's own part (one the row does not offer) still on
        EdFit(i, -1, who);
        if (e.orig) FitPart(edVeh_, e.hash, e.orig, true, who);
        return true;
    }
    void EdRefresh(const char* who) {
        if (edRefresh_ && exists_("VI_VEHICLE_APPLY_VARIATION")) ApplyVariationLogged(edVeh_, who);
    }
    // A row's Left / Right changes are spaced out. The game loads a part's models after it is fitted, and changing the same
    // row again before that faulted it (2026-12-13 08:52: three pro builds in 0.9 s, a read of -1 in a game job). A row
    // changed again too soon is fitted once its gap has passed, with the choice the row shows then: scrolling fast
    // through a row fits only where it stops.
    static constexpr int kBuildRow = -2;
    static constexpr std::uint32_t kRowGapMs = 300, kBuildGapMs = 1200;
    std::map<int, std::uint32_t> edLastFit_;  // row (or kBuildRow) -> when it was last fitted
    std::map<int, int> edPending_;            // row (or kBuildRow) -> the editor generation it was asked in
    bool EdTooSoon(int row, std::uint32_t now) const {
        auto it = edLastFit_.find(row);
        return it != edLastFit_.end() && now - it->second < (row == kBuildRow ? kBuildGapMs : kRowGapMs);
    }
    void EdApply(int row, int gen, std::uint32_t now) {
        edPending_.erase(row);
        edLastFit_[row] = now;
        if (row == kBuildRow) EdApplyBuild(gen);
        else EdApplyRow(static_cast<std::size_t>(row), gen);
    }
    void EdRequest(int row, int gen) {
        const std::uint32_t now = clock_();
        if (EdTooSoon(row, now)) { edPending_[row] = gen; return; }
        EdApply(row, gen, now);
    }
    void EdStepPending(std::uint32_t now) {
        std::vector<std::pair<int, int>> due;
        for (const auto& [row, gen] : edPending_)
            if (!EdTooSoon(row, now)) due.emplace_back(row, gen);
        for (const auto& [row, gen] : due) EdApply(row, gen, now);
    }
    void EdChanged(std::size_t i, int gen) { EdRequest(static_cast<int>(i), gen); }
    void EdApplyRow(std::size_t i, int gen) {
        if (gen != edGen_ || i >= ed_.size() || !EdReady()) return;
        EdCat& e = ed_[i];
        // the row's choices are the parts the shop filter shows (e.shown, indexes into e.items), after "Stock"
        const int sel = std::clamp(edSel_[i], 0, static_cast<int>(e.shown.size()));
        const int at = sel > 0 ? e.shown[static_cast<std::size_t>(sel - 1)] : -1;
        if (at >= 0) EdFit(i, at, "car editor");
        else EdStock(i, "car editor");
        char b[160];
        if (at >= 0)
            std::snprintf(b, sizeof(b), "trainer: car editor 0x%08X %s: part %d of %zu (0x%08X) fitted", e.hash,
                          e.name.empty() ? "?" : e.name.c_str(), at + 1, e.items.size(), e.items[static_cast<std::size_t>(at)]);
        else
            std::snprintf(b, sizeof(b), "trainer: car editor 0x%08X %s: back to stock", e.hash, e.name.empty() ? "?" : e.name.c_str());
        EdLog(b);
        EdRefresh("car editor");
    }
    // A part's display name from shvi\trainer_partnames.txt, or empty.
    std::string EdPartName(std::uint32_t item) const {
        auto it = userPartNames_.find(item);
        return it == userPartNames_.end() ? std::string() : it->second;
    }
    static bool NameHas(std::string s, const char* w) {
        for (char& ch : s)
            if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
        return s.find(w) != std::string::npos;
    }
    // A specialist shop's whole package ("<Kind> Build - Standard / Advanced / Elite" in the game's text).
    bool IsBuild(std::uint32_t item) const { return EdPartName(item).find(" Build - ") != std::string::npos; }

    // ---- Quick actions
    // Every row back as the car came when the editor read it (without the game's list of the car's parts: every part
    // this editor fitted taken off).
    void EdAllStock() {
        if (!EdReady() || !EdCanReadCar()) return;
        int n = 0;
        for (std::size_t i = 0; i < ed_.size(); ++i)
            if (EdStock(i, "undo every change")) ++n;
        edBuildSel_ = 0;
        if (n) EdRefresh("undo every change");
        OptionsChanged();
        char b[96];
        std::snprintf(b, sizeof(b), "%d part(s) put back as the car came.", n);
        Notify(n ? b : "Nothing to undo: the car is as it came.");
    }
    // A random part in every row of two parts or more (under the shop filter): no builds, no wear or dirt, and no
    // spoiler (spoilers are fitted from their own row while their crash is traced).
    void EdRandomLook() {
        if (!EdReady()) return;
        if (!edRng_) edRng_ = static_cast<std::uint32_t>(std::chrono::steady_clock::now().time_since_epoch().count()) | 1u;
        auto next = [this] {
            edRng_ ^= edRng_ << 13;
            edRng_ ^= edRng_ >> 17;
            edRng_ ^= edRng_ << 5;
            return edRng_;
        };
        int n = 0;
        for (std::size_t i = 0; i < ed_.size(); ++i) {
            EdCat& e = ed_[i];
            if (e.hash == kSpoilerCategory || e.group == "Wear and dirt") continue;
            std::vector<int> pick;
            for (int at : e.shown)
                if (!IsBuild(e.items[static_cast<std::size_t>(at)])) pick.push_back(at);
            if (pick.size() < 2) continue;
            EdFit(i, pick[next() % pick.size()], "random look");
            ++n;
        }
        if (n) EdRefresh("random look");
        OptionsChanged();
        char b[96];
        std::snprintf(b, sizeof(b), "Random look: %d part(s) fitted.", n);
        Notify(b);
    }
    // The first red LED headlight part this car takes (by name, or the Cypher's, 0xAA305136, seen in game).
    int edTrackerRow_ = -1, edTrackerSel_ = 0;
    std::vector<std::string> edTrackerOpts_;
    void EdTracker(int gen) {
        if (gen != edGen_ || !EdReady() || edTrackerRow_ < 0 || edTrackerRow_ >= static_cast<int>(ed_.size())) return;
        const auto i = static_cast<std::size_t>(edTrackerRow_);
        const int n = static_cast<int>(ed_[i].items.size());
        if (edTrackerSel_ == 0) EdStock(i, "tracker");
        else if (edTrackerSel_ <= n) EdFit(i, edTrackerSel_ - 1, "tracker");
        else {
            EdFit(i, -1, "tracker");
            if (exists_("VI_VEHICLE_REMOVE_TRACKERS")) VehicleCount("VI_VEHICLE_REMOVE_TRACKERS", edVeh_);  // the car's own one too
        }
        EdRefresh("tracker");
        const std::int32_t left = exists_("VI_VEHICLE_TRACKER_COUNT") ? VehicleCount("VI_VEHICLE_TRACKER_COUNT", edVeh_) : -1;
        char b[120];
        std::snprintf(b, sizeof(b), "trainer: tracker row set to %d, %d tracker item(s) on the car now", edTrackerSel_, static_cast<int>(left));
        Log(b);
        Notify(left == 0 ? "No tracker on this car now." : left > 0 ? "Tracker changed." : "Tracker changed (the game did not say how many are on).");
    }
    void EdRedLeds() {
        if (!EdReady()) return;
        for (std::size_t i = 0; i < ed_.size(); ++i)
            for (std::size_t k = 0; k < ed_[i].items.size(); ++k) {
                const std::uint32_t item = ed_[i].items[k];
                if (item != 0xAA305136u && !NameHas(EdPartName(item), "red led")) continue;
                EdFit(i, static_cast<int>(k), "red leds");
                EdRefresh("red leds");
                OptionsChanged();
                Notify("Red LED headlights fitted.");
                return;
            }
        Notify("This car has no red LED headlights part (or its parts have no names yet).");
    }

    // ---- Pro builds: each specialist's packages, gathered from the rows that hold them.
    void EdFindBuilds() {
        edBuilds_.clear();
        edBuildOpts_.assign(1, "None");
        edBuildSel_ = 0;
        for (std::size_t i = 0; i < ed_.size(); ++i)
            for (std::size_t k = 0; k < ed_[i].items.size(); ++k)
                if (IsBuild(ed_[i].items[k])) edBuilds_.push_back({i, static_cast<int>(k)});
        std::stable_sort(edBuilds_.begin(), edBuilds_.end(), [this](const auto& a, const auto& b) {
            return EdPartName(ed_[a.first].items[static_cast<std::size_t>(a.second)]) <
                   EdPartName(ed_[b.first].items[static_cast<std::size_t>(b.second)]);
        });
        for (const auto& [i, k] : edBuilds_) edBuildOpts_.push_back(EdPartName(ed_[i].items[static_cast<std::size_t>(k)]));
    }
    void EdBuildChanged(int gen) { EdRequest(kBuildRow, gen); }
    void EdApplyBuild(int gen) {
        if (gen != edGen_ || !EdReady()) return;
        const int sel = std::clamp(edBuildSel_, 0, static_cast<int>(edBuilds_.size()));
        if (sel == 0) {  // take off whichever build this editor fitted
            for (const auto& [i, k] : edBuilds_)
                if (ed_[i].fitted == k) EdStock(i, "pro build");
        } else {
            const auto [i, k] = edBuilds_[static_cast<std::size_t>(sel - 1)];
            for (const auto& [j, m] : edBuilds_)  // a build fitted from another row comes off first
                if (j != i && ed_[j].fitted == m) EdFit(j, -1, "pro build");
            EdFit(i, k, "pro build");
        }
        EdRefresh("pro build");
        OptionsChanged();
    }

    // ---- Saved looks: shvi\trainer_carlooks.txt, one line a look: "0xMODELKEY|name|[full|] 0xCATEGORY:0xPART ...".
    // A full look is every part the car had (read from the game): putting it on also takes off what it did not have.
    // Without "full" it holds only the parts the editor had fitted (the game's list could not be read).
    struct CarLook {
        ModelKey model = 0;
        std::string name;
        bool full = false;
        std::vector<std::pair<std::uint32_t, std::uint32_t>> parts;  // category, part
    };
    void SetCarLooksFile(std::string path) {
        carLooksFile_ = std::move(path);
        carLooks_.clear();
        std::FILE* f = carLooksFile_.empty() ? nullptr : std::fopen(carLooksFile_.c_str(), "r");
        if (!f) return;
        char line[8192];
        while (std::fgets(line, sizeof(line), f)) {
            std::string s(line);
            while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
            const auto a = s.find('|'), b = a == std::string::npos ? a : s.find('|', a + 1);
            if (b == std::string::npos) continue;
            CarLook look;
            unsigned long long m = 0;
            if (std::sscanf(s.c_str(), "0x%llx", &m) != 1) continue;
            look.model = m;
            look.name = s.substr(a + 1, b - a - 1);
            const char* p = s.c_str() + b + 1;
            if (std::strncmp(p, "full|", 5) == 0) {
                look.full = true;
                p += 5;
            }
            unsigned c = 0, it = 0;
            int used = 0;
            while (std::sscanf(p, " 0x%x:0x%x%n", &c, &it, &used) == 2) {
                look.parts.push_back({c, it});
                p += used;
            }
            if (!look.parts.empty()) carLooks_.push_back(std::move(look));
        }
        std::fclose(f);
    }
    void SaveCarLooks() {
        if (carLooksFile_.empty()) return;
        std::FILE* f = std::fopen(carLooksFile_.c_str(), "w");
        if (!f) { Notify("Could not write shvi\\trainer_carlooks.txt."); return; }
        for (const CarLook& l : carLooks_) {
            std::fprintf(f, "0x%016llX|%s|%s", static_cast<unsigned long long>(l.model), l.name.c_str(), l.full ? "full|" : "");
            for (const auto& [c, it] : l.parts) std::fprintf(f, " 0x%08X:0x%08X", c, it);
            std::fputc('\n', f);
        }
        std::fclose(f);
    }
    // The saved looks of the car the editor read (indexes into carLooks_), and the "Saved look" choices.
    void EdFindLooks() {
        edLooks_.clear();
        edLookOpts_.clear();
        edLookSel_ = 0;
        char b[96];
        for (std::size_t n = 0; n < carLooks_.size(); ++n)
            if (carLooks_[n].model == edModel_) {
                edLooks_.push_back(n);
                std::snprintf(b, sizeof(b), "%s (%zu parts)", carLooks_[n].name.c_str(), carLooks_[n].parts.size());
                edLookOpts_.emplace_back(b);
            }
        if (edLookOpts_.empty()) edLookOpts_.emplace_back("(none saved for this car)");
    }
    void EdSaveLook() {
        if (!EdReady() || !EdCanReadCar()) return;
        CarLook look;
        look.model = edModel_;
        std::unordered_map<std::uint32_t, std::uint32_t> on;
        if (EdCarParts(&on)) {  // the whole car, as it is now, in the editor's categories
            look.full = true;
            for (const EdCat& e : ed_)
                if (auto it = on.find(e.hash); it != on.end()) look.parts.push_back({e.hash, it->second});
        } else {
            for (const EdCat& e : ed_)
                if (e.fitted >= 0 && e.fitted != e.origAt) look.parts.push_back({e.hash, e.items[static_cast<std::size_t>(e.fitted)]});
        }
        if (look.parts.empty()) { Notify("Fit parts with this editor first: the look keeps the parts fitted here."); return; }
        for (const CarLook& l : carLooks_)  // the same car twice is one look
            if (l.model == edModel_ && l.full == look.full && l.parts == look.parts) {
                Notify("This look is already saved as " + l.name + ".");
                EdLog("trainer: car editor: not saved, the same as " + l.name);
                return;
            }
        int num = 0;
        for (const CarLook& l : carLooks_)
            if (l.model == edModel_) {
                int k = 0;
                if (std::sscanf(l.name.c_str(), "Look %d", &k) == 1) num = std::max(num, k);
            }
        look.name = "Look " + std::to_string(num + 1);
        const std::string name = look.name;
        const std::size_t parts = look.parts.size();
        carLooks_.push_back(std::move(look));
        SaveCarLooks();
        savedDirty_ = true;
        EdFindLooks();
        edLookSel_ = static_cast<int>(edLooks_.size()) - 1;
        OptionsChanged();
        char b[128];
        std::snprintf(b, sizeof(b), "%s saved (%zu parts).", name.c_str(), parts);
        Notify(b);
        std::snprintf(b, sizeof(b), "trainer: car editor: %s saved, %zu parts%s", name.c_str(), parts,
                      carLooks_.back().full ? " (the whole car)" : " (the parts fitted here)");
        EdLog(b);
    }
    // A full look puts every row as it was saved: its part, or none. The car's parts are read first, so a part already
    // there is left alone. An older look (parts fitted here only) fits its parts and leaves the other rows.
    void EdLoadLook() {
        if (!EdReady() || !EdCanReadCar()) return;
        if (edLookSel_ < 0 || edLookSel_ >= static_cast<int>(edLooks_.size())) { Notify("No saved look for this car."); return; }
        const CarLook& l = carLooks_[edLooks_[static_cast<std::size_t>(edLookSel_)]];
        std::unordered_map<std::uint32_t, std::uint32_t> want(l.parts.begin(), l.parts.end()), on;
        const bool read = EdCarParts(&on);
        int fitted = 0, removed = 0, kept = 0;
        for (std::size_t i = 0; i < ed_.size(); ++i) {
            EdCat& e = ed_[i];
            auto w = want.find(e.hash);
            if (w == want.end() && !l.full) continue;
            const std::uint32_t target = w == want.end() ? 0u : w->second;
            std::uint32_t now = 0;  // the part on the car in this row
            if (read) {
                if (auto it = on.find(e.hash); it != on.end()) now = it->second;
            } else {
                now = e.fitted >= 0 ? e.items[static_cast<std::size_t>(e.fitted)] : e.orig;
            }
            if (want.count(e.hash)) want.erase(e.hash);
            if (now == target) {
                e.fitted = target ? IndexOf(e.items, target) : -1;
                ++kept;
                continue;
            }
            if (!target) {
                FitPart(edVeh_, e.hash, now, false, "saved look");
                e.fitted = -1;
                ++removed;
            } else {
                FitPart(edVeh_, e.hash, target, true, "saved look");  // in the place of the part there
                e.fitted = IndexOf(e.items, target);
                ++fitted;
            }
        }
        const int missing = static_cast<int>(want.size());  // categories this car does not have
        if (fitted || removed) EdRefresh("saved look");
        OptionsChanged();
        char b[160];
        std::snprintf(b, sizeof(b), "trainer: car editor: %s put on: %d fitted, %d taken off, %d already there, %d not on this car",
                      l.name.c_str(), fitted, removed, kept, missing);
        EdLog(b);
        if (missing) std::snprintf(b, sizeof(b), "%s: %d part(s) changed, %d this car no longer offers.", l.name.c_str(), fitted + removed, missing);
        else std::snprintf(b, sizeof(b), "%s: %d part(s) changed.", l.name.c_str(), fitted + removed);
        Notify(b);
    }
    void EdDeleteLook() {
        if (edLookSel_ < 0 || edLookSel_ >= static_cast<int>(edLooks_.size())) { Notify("No saved look for this car."); return; }
        const std::string name = carLooks_[edLooks_[static_cast<std::size_t>(edLookSel_)]].name;
        carLooks_.erase(carLooks_.begin() + static_cast<std::ptrdiff_t>(edLooks_[static_cast<std::size_t>(edLookSel_)]));
        SaveCarLooks();
        savedDirty_ = true;
        EdFindLooks();
        OptionsChanged();
        Notify((name + " deleted.").c_str());
    }
    // Menu rows for features shown on the Car editor instead of their own page (they are hidden there).
    void EdFeatureRows(shvi::ui::Page& p, const char* section, std::initializer_list<const char*> ids) {
        bool any = false;
        for (const char* id : ids) {
            Feature* fp = Find(id);
            if (!fp || !fp->available || !ShownInMenu(*fp)) continue;
            Feature& f = *fp;
            if (!any) p.Section(section), any = true;
            switch (f.kind) {
                case Kind::Action: p.Button(f.label, [this, fp] { NoteRecent(fp->id); Activate(*fp); }); break;
                case Kind::Toggle: p.Toggle(f.label, &f.on, [this, fp] { NoteRecent(fp->id); Activate(*fp); }); break;
                case Kind::Int: p.Int(f.label, &f.i, f.imin, f.imax, f.istep, [this, fp] { Activate(*fp); }); break;
                case Kind::Float: p.Float(f.label, &f.f, f.fmin, f.fmax, f.fstep, 2, [this, fp] { Activate(*fp); }); break;
                case Kind::Choice: p.Choice(f.label, &f.i, f.options, [this, fp] { Activate(*fp); }).OnPick(PickThen(f)).OptionImages(OptionPictures(f)); break;
            }
            std::string tag = Tag(f);
            if (!tag.empty()) p.Tag(tag, TagColor(f));
            p.Hint(Hint(f)).Dim(!Usable(f));
        }
    }
    void BuildCarEditor(shvi::ui::Menu& menu, shvi::ui::Page& p) {
        p.Button("Read this car again", [this] {
            if (!ctx_.inVehicle) { Notify("Get in a car first."); return; }
            ScanCarEditor(ctx_.veh);
            Notify("Parts read again.");
        }).Hint("The list is read by itself when you get in a car. Stock then means the parts the car has at that moment.");
        p.Toggle("Show categories with one part", &edShowSingles_, [this] { OptionsChanged(); })
            .Hint("Off: categories with a single part (mostly the one already on the car) are left out.");
        p.Toggle("Refresh the car after each part", &edRefresh_)
            .Hint("Applies the car's look again after a change, as Menyoo does. Turn it off if a part does not show or the game stutters.");
        // Kerosene's Vehicle Mods (MIT) live here now: any colour and unlimited nitrous, which the part rows can't do.
        // Its colour presets, paint catalog and nitrous fit are left out: the part rows below fit the game's own paints
        // and its nitrous (2026-12-13, with 4Sitam4's editor).
        EdFeatureRows(p, "Custom colour (any colour)", {"veh.vmlive", "veh.vmr1", "veh.vmg1", "veh.vmb1", "veh.vmr2", "veh.vmg2", "veh.vmb2",
                                                       "veh.vmsame", "veh.vmapply", "veh.vmrestore"});
        EdFeatureRows(p, "Nitrous", {"veh.vmnitrostate", "veh.vmunlimited", "veh.vmrefill"});
        if (ed_.empty()) {
            p.Button(exists_("VI_VEHICLE_MOD_LIST") ? "(get in a car: its parts are read then)" : "(not available in this build)", [] {});
            return;
        }
        const int gen = edGen_;
        char b[160];
        if (!partShops_.empty()) {
            p.Section("Mod shops");
            const std::string kinds = ShopKindsText(edCarShops_, 3);
            std::snprintf(b, sizeof(b), "This car's specialist: %s", kinds.empty() ? "none" : kinds.c_str());
            p.Button(b, [] {}).Hint("The mod shop kind that serves this car in the game. Here every part fits, whatever the shop.");
            p.Choice("Show parts from", &edShop_, edShopOpts_, [this] { OptionsChanged(); })
                .Hint("Only the parts a kind of specialist shop sells (from shvi\\trainer_partshops.txt). Each part shows its shops.");
        }
        p.Section("Quick");
        p.Button("Red LED headlights", [this] { EdRedLeds(); }).Hint("Fits this car's red LED headlights, if it takes them.");
        p.Button("Random look", [this] { EdRandomLook(); })
            .Hint("A random part in every category (under the shop filter). No builds, wear, dirt or spoiler.");
        p.Button("Undo every change", [this] { EdAllStock(); })
            .Hint("Puts every part back as the car was when the editor read it (Stock in a row does it for that row).");
        // 2026-12-15 (Malu): the tracker level in one row: as the car came, each tracker part the car takes, or none.
        edTrackerRow_ = -1;
        for (std::size_t i = 0; i < ed_.size(); ++i)
            if (ed_[i].hash == 0x8C570222u) edTrackerRow_ = static_cast<int>(i);  // joaat("tracker")
        if (edTrackerRow_ >= 0) {
            const EdCat& t = ed_[static_cast<std::size_t>(edTrackerRow_)];
            edTrackerOpts_.assign(1, "As the car came");
            for (std::uint32_t item : t.items) {
                // seen on a Tempesta, 2026-12-15: 0x3A402C7E, joaat("advanced_tracker"), joaat("military_tracker")
                if (item == 0xBCD8A25Fu) edTrackerOpts_.emplace_back("Advanced (high)");
                else if (item == 0x6CFDDD3Eu) edTrackerOpts_.emplace_back("Military (highest)");
                else if (item == 0x3A402C7Eu) edTrackerOpts_.emplace_back("Standard");
                else edTrackerOpts_.push_back(EdPartName(item));
            }
            edTrackerOpts_.emplace_back("None");
            edTrackerSel_ = t.fitted >= 0 && t.fitted != t.origAt ? t.fitted + 1 : 0;
            p.Choice("Tracker", &edTrackerSel_, edTrackerOpts_, [this, gen] { EdTracker(gen); })
                .Hint("Standard, Advanced or Military: the higher, the harder the car is to hide. None takes it off (also in your save).");
        }
        if (!edBuilds_.empty()) {
            p.Section("Pro builds");
            p.Choice("Pro build", &edBuildSel_, edBuildOpts_, [this, gen] { EdBuildChanged(gen); })
                .Hint("A specialist shop's whole package. None takes off the one fitted here.");
        }
        p.Section("Saved looks");
        p.Button("Save this look", [this] { EdSaveLook(); })
            .Hint("Keeps every part the car has now, for this car model (shvi\\trainer_carlooks.txt).");
        if (!edLooks_.empty()) {
            p.Choice("Saved look", &edLookSel_, edLookOpts_, [] {});
            p.Button("Put it on", [this] { EdLoadLook(); }).Hint("Puts this car back as it was when the look was saved.");
            p.Button("Delete it", [this] { EdDeleteLook(); }).Hint("Removes the saved look from the file.");
        }
        // Each row lists the parts the shop filter keeps; a part fitted here keeps its place in the row.
        for (std::size_t i = 0; i < ed_.size(); ++i) {
            EdCat& e = ed_[i];
            e.shown.clear();
            for (std::size_t k = 0; k < e.items.size(); ++k)
                if (EdShows(e.items[k])) e.shown.push_back(static_cast<int>(k));
            edSel_[i] = 0;  // Stock: the car's own part
            for (std::size_t s = 0; s < e.shown.size(); ++s)
                if (e.shown[s] == e.fitted && e.fitted != e.origAt) edSel_[i] = static_cast<int>(s) + 1;
        }
        // Categories without a name go on their own page, so the main one lists what can be read.
        shvi::ui::Page* unnamed = nullptr;
        std::size_t unnamedCount = 0;
        for (const char* const* g = EdGroups(); *g; ++g) {
            const bool isUnnamed = std::string(*g) == "Not named yet";
            shvi::ui::Page* target = &p;
            bool heading = false;
            for (std::size_t i = 0; i < ed_.size(); ++i) {
                const EdCat& e = ed_[i];
                if (e.group != *g) continue;
                if (e.shown.empty() || (e.shown.size() < 2 && !edShowSingles_)) continue;
                if (isUnnamed) {
                    if (!unnamed) unnamed = &menu.AddPage("Categories not named yet");
                    target = unnamed;
                    ++unnamedCount;
                } else if (!heading) {
                    p.Section(*g);
                    heading = true;
                }
                std::vector<std::string> opts{"Stock"};
                for (std::size_t s = 0; s < e.shown.size(); ++s) {
                    const std::uint32_t item = e.items[static_cast<std::size_t>(e.shown[s])];
                    // a part named in shvi\trainer_partnames.txt (same "0xHASH name" lines as the categories): name first
                    if (auto it = userPartNames_.find(item); it != userPartNames_.end())
                        std::snprintf(b, sizeof(b), "%s (%zu/%zu)", it->second.c_str(), s + 1, e.shown.size());
                    else
                        std::snprintf(b, sizeof(b), "Part %zu/%zu", s + 1, e.shown.size());
                    std::string opt = b;
                    if (const std::string shops = ShopKindsText(PartShops(item)); !shops.empty()) opt += " [" + shops + "]";
                    opts.emplace_back(std::move(opt));
                }
                std::string label;
                if (e.name.empty()) {
                    std::snprintf(b, sizeof(b), "Category %08X", e.hash);
                    label = b;
                } else {
                    label = PrettyPart(e.name);
                }
                std::snprintf(b, sizeof(b), "0x%08X%s%s, %zu parts. Left/Right fits them on the car.", e.hash, e.name.empty() ? "" : " ",
                              e.name.c_str(), e.items.size());
                target->Choice(label, &edSel_[i], opts, [this, i, gen] { EdChanged(i, gen); }).Hint(b);
            }
        }
        if (unnamed) {
            std::snprintf(b, sizeof(b), "Categories not named yet (%zu)", unnamedCount);
            p.Section("More");
            p.Submenu(b, *unnamed).Hint("Part categories whose name is not known yet, by hash.");
        }
    }
    // Menyoo's MaxOutVehicleLscMods: the last item of each performance and body category (Menyoo takes the last as the
    // top one; not checked).
    struct MaxPartRow { const char* id; const char* label; const char* name; std::uint32_t cat; };
    static constexpr MaxPartRow kMaxParts[] = {{"veh.maxengine", "Max engine", "Engine", 0x1324C9DAu},
                                               {"veh.maxbrakes", "Max brakes", "Brakes", 0x3A25339Au},
                                               {"veh.maxgearbox", "Max gearbox", "Gearbox", 0x03BC4FB4u},
                                               {"veh.maxsuspension", "Max suspension", "Suspension", 0xE6DE018Fu}};
    // The top part of one category on this car (the last of its list, as Menyoo takes it).
    void MaxPart(const Ctx& c, std::uint32_t cat, const char* name) {
        if (!c.inVehicle) { Notify("Get in a vehicle first."); return; }
        std::int32_t total = 0;
        const auto items = ModItems(c.veh, cat, &total);
        char b[96];
        if (items.empty()) { std::snprintf(b, sizeof(b), "%s: this car has no parts to fit.", name); Notify(b); return; }
        FitPart(c.veh, cat, items.back(), true, "max part");
        std::snprintf(b, sizeof(b), "%s: top part fitted.", name);
        Notify(b);
    }
    void MaxUpgrade(const Ctx& c) {
        if (!c.inVehicle) { Notify("Get in a vehicle first."); return; }
        // No spoiler: fitting one crashed the game on larp 1.1.8 (2026-12-06 play test); spoilers are fitted from their
        // own row in the Car editor, logged, while that is traced.
        static const std::uint32_t kCats[] = {0x1324C9DAu, 0x3A25339Au, 0x03BC4FB4u, 0xE6DE018Fu,
                                              0x80116E55u, 0xE7A4B1F5u, 0x8D48FD33u, 0x659DA09Bu, 0xA0E3AB7Fu};
        int fitted = 0;
        for (std::uint32_t cat : kCats) {
            std::int32_t total = 0;
            const auto items = ModItems(c.veh, cat, &total);
            if (items.empty()) continue;
            FitPart(c.veh, cat, items.back(), true, "max upgrade");
            ++fitted;
        }
        char b[64];
        std::snprintf(b, sizeof(b), "Max upgrade: %d part(s) fitted.", fitted);
        Notify(b);
    }
    void ApplyVariation(const Ctx& c) {
        shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_VEHICLE_APPLY_VARIATION"), c.veh.lo, c.veh.hi);
    }
    // The extras and tyre smoke natives write into the vehicle's extras component without checking it is there (a
    // fault inside the native's handler): the core says first whether this vehicle has one (road vehicles only).
    bool HasExtras(const Ctx& c) {
        if (!c.inVehicle) { Notify("Get in a vehicle first."); return false; }
        const auto r = shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_VEHICLE_HAS_EXTRAS"), c.veh.lo, c.veh.hi);
        if (r == 1) return true;
        Notify(r == 0 ? "This vehicle has no extras." : "Extras: not available here.");
        return false;
    }
    // Vehicle gravity put back to the world's (its gravity scale x 9.8, any vehicle type, as the game's world gravity
    // setter does); 9.8 with a core that does not have it.
    static void ResetVehicleGravity(const Ref& v) {
        const auto set = shvi::sdk::EngineHash("VI_VEHICLE_ENGINE_SET");
        const auto r = shvi::invoke<std::int32_t>(set, v.lo, v.hi, 3, 0.0f);
        if (r == -1 || r == -3) shvi::invoke<std::int32_t>(set, v.lo, v.hi, 2, 9.8f);
    }
    // Adds a car to a list of cars a row changed, dropping the ones that no longer exist.
    static void Remember(std::vector<Ref>& cars, const Ref& v) {
        cars.erase(std::remove_if(cars.begin(), cars.end(), [](const Ref& r) { return !A::DOES_ENTITY_EXIST(r); }), cars.end());
        if (std::none_of(cars.begin(), cars.end(), [&](const Ref& r) { return Same(r, v); })) cars.push_back(v);
    }
    // Fun guns (Menyoo's fun gun modes and gravity gun), on what the player shoots or aims at (the same target as the
    // explosive bullets). The gravity gun: aiming grabs the target and holds it 8.5 m along the camera; a shot throws it.
    static Vec3 CameraDirection() {
        const Vec3 rot = A::GET_GAMEPLAY_CAM_ROT(2);
        const float yaw = rot.z * 0.0174532925f, pitch = rot.x * 0.0174532925f;
        return V(-std::sin(yaw) * std::cos(pitch), std::cos(yaw) * std::cos(pitch), std::sin(pitch));
    }
    // What the fun guns leave alone: the other protagonist, the car she uses, and the player's last car (most often
    // the personal vehicle, parked).
    bool FunGunProtected(const Ref& t) {
        if (exists_("VI_GET_SECONDARY_PLAYER_PED")) {
            const Ref other = A::VI_GET_SECONDARY_PLAYER_PED();
            if (Valid(other) && (Same(t, other) ||
                                 (exists_("GET_VEHICLE_PED_IS_USING") && Same(t, A::GET_VEHICLE_PED_IS_USING(other, false)))))
                return true;
        }
        return exists_("GET_PLAYERS_LAST_VEHICLE") && Same(t, A::GET_PLAYERS_LAST_VEHICLE());
    }
    void ReleaseFunFrozen() {
        for (const Ref& e : funFrozen_)
            if (A::DOES_ENTITY_EXIST(e)) A::FREEZE_ENTITY_POSITION(e, false);
        funFrozen_.clear();
    }
    void StepFunGun() {
        const Feature* mode = Find("weapon.fungun");
        const int m = mode && Usable(*mode) ? mode->i : 0;
        if (m != 2 && !funFrozen_.empty()) ReleaseFunFrozen();  // freezes last while that mode is picked
        if (m <= 0) {
            gravityHeld_ = Ref{};
            return;
        }
        if (gravityCooldown_ > 0) --gravityCooldown_;
        if (m == 5) { StepGravityGun(); return; }
        const Ref t = ShotTarget(ctx_);
        if (!Valid(t) || FunGunProtected(t)) return;
        switch (m) {
            case 1: {  // delete
                Ref e = t;
                A::SET_ENTITY_AS_MISSION_ENTITY(e, true, true);
                if (A::IS_ENTITY_A_PED(e)) A::DELETE_PED(shvi_p2u(&e));
                else if (A::IS_ENTITY_A_VEHICLE(e)) A::DELETE_VEHICLE(shvi_p2u(&e));
                else A::DELETE_OBJECT(shvi_p2u(&e));
                break;
            }
            case 2:
                if (std::none_of(funFrozen_.begin(), funFrozen_.end(), [&](const Ref& r) { return Same(r, t); })) {
                    A::FREEZE_ENTITY_POSITION(t, true);
                    funFrozen_.push_back(t);
                }
                break;
            case 3: {  // slingshot
                const Vec3 d = CameraDirection();
                A::SET_ENTITY_VELOCITY(t, V(d.x * 55.0f, d.y * 55.0f, std::clamp(d.z * 55.0f + 12.0f, 4.0f, 48.0f)));
                break;
            }
            case 4: {  // teleport to it: once a second at most (a burst is many frames of shooting), the checked way
                if (static_cast<std::int32_t>(ctx_.nowMs - funTeleportAt_) < 1000 && funTeleportAt_) break;
                funTeleportAt_ = ctx_.nowMs;
                const Vec3 p = A::GET_ENTITY_COORDS(t, true);
                MoveTo(ctx_, V(p.x, p.y, p.z + 1.0f));
                break;
            }
            default: break;
        }
    }
    void StepGravityGun() {
        if (ctx_.inVehicle || !A::IS_PLAYER_FREE_AIMING(A::GET_PLAYER_INDEX())) {
            gravityHeld_ = Ref{};
            return;
        }
        if (!Valid(gravityHeld_) || !A::DOES_ENTITY_EXIST(gravityHeld_)) {
            gravityHeld_ = Ref{};
            if (gravityCooldown_ > 0) return;
            alignas(16) Ref target{};
            if (A::GET_ENTITY_PLAYER_IS_FREE_AIMING_AT(A::GET_PLAYER_INDEX(), shvi_p2u(&target)) && Valid(target) &&
                !Same(target, ctx_.ped) && !Same(target, ctx_.veh) && !FunGunProtected(target))
                gravityHeld_ = target;
            return;
        }
        const Vec3 d = CameraDirection();
        if (A::IS_PED_SHOOTING(ctx_.ped)) {  // throw
            A::SET_ENTITY_VELOCITY(gravityHeld_, V(d.x * 65.0f, d.y * 65.0f, std::clamp(d.z * 65.0f + 4.0f, -45.0f, 65.0f)));
            gravityHeld_ = Ref{};
            gravityCooldown_ = 18;
            return;
        }
        const Vec3 me = A::GET_ENTITY_COORDS(ctx_.ped, true), at = A::GET_ENTITY_COORDS(gravityHeld_, true);
        Vec3 want = Add(me, Mul(d, 8.5f));
        want.z = std::max(want.z + 1.0f, me.z + 0.5f);
        Vec3 v = Mul(V(want.x - at.x, want.y - at.y, want.z - at.z), 12.0f);
        v.z += 0.35f;
        const float len = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
        if (len > 42.0f) v = Mul(v, 42.0f / len);
        A::SET_ENTITY_VELOCITY(gravityHeld_, v);
    }
    // Gym levels (Menyoo's SetGymFitnessLevels): the "current level" stat of each fitness track, for the character played
    // (its stat scope is the stat id's prefix). Stat ids are Menyoo's (rvas.json hooks section).
    static constexpr std::uint32_t kStatCurrentLevel = 0x29BF0DEEu;
    static constexpr std::uint32_t kGymTracks[4] = {0x9C0E774Cu, 0xBA36579Au, 0x151FA137u, 0xE391E9E5u};  // weight, muscle, cardio, focus
    void ReadGym() {
        const attributes::Character* who = Played("gym levels");
        if (!who) { Notify("Gym levels: play as Jason or Lucia."); return; }
        static const char* const ids[4] = {"player.gymfat", "player.gymmuscle", "player.gymcardio", "player.gymfocus"};
        char b[160];
        int got[4];
        for (int k = 0; k < 4; ++k) {
            const auto v = shvi::invoke<std::int64_t>(shvi::sdk::EngineHash("VI_STAT_GET_INT"), kStatCurrentLevel, kGymTracks[k], who->scope);
            got[k] = v < -0x7FFFFFFFll ? -1 : static_cast<int>(v);
            if (got[k] >= 1 && got[k] <= 5) Find(ids[k])->i = got[k];
            gymRead_[k] = Find(ids[k])->i;  // what the row shows after the read: Apply writes a row that differs from it
        }
        gymReadKey_ = who->key;
        std::snprintf(b, sizeof(b), "Gym levels of %s: weight %d, muscle %d, cardio %d, focus %d.", who->name, got[0], got[1], got[2], got[3]);
        Notify(b);
    }
    void ApplyGym() {
        const attributes::Character* who = Played("gym levels");
        if (!who) { Notify("Gym levels: play as Jason or Lucia."); return; }
        // Only after a read for this character, and only the levels changed since (a level read and left alone is not
        // written back: the game may have changed it meanwhile; a row's default is not a level).
        if (gymReadKey_ != who->key) { Notify("Gym levels: read them first (Read the gym levels)."); return; }
        static const char* const ids[4] = {"player.gymfat", "player.gymmuscle", "player.gymcardio", "player.gymfocus"};
        int done = 0, wanted = 0;
        bool gated = false;
        for (int k = 0; k < 4; ++k) {
            const int v = std::clamp(Find(ids[k])->i, 1, 5);
            if (v == gymRead_[k]) continue;
            ++wanted;
            const auto r = shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_STAT_SET_INT"), kStatCurrentLevel, kGymTracks[k], who->scope, v);
            if (r == 1) { ++done; gymRead_[k] = v; }
            gated = gated || r == -2;
        }
        char b[128];
        if (!wanted) std::snprintf(b, sizeof(b), "Gym levels of %s: nothing changed.", who->name);
        else if (gated && !done) std::snprintf(b, sizeof(b), "Gym levels: the game does not take stat writes now; try again later.");
        else std::snprintf(b, sizeof(b), "Gym levels of %s: %d of %d written.", who->name, done, wanted);
        Notify(b);
    }
    // Squads (Menyoo's SpawnPedEx roles, gang war and zombie horde), on the trainer's own ped spawn: one ped at a time;
    // when the game confirms it (lastSpawned_), its role. Bodyguards: the companion relationship group (Menyoo's
    // 0x880E50D5) and the player's group; attackers and zombies: the group that hates the player (0x84DCFAAD; zombies
    // 0x00F2BFE2) and a combat task on the player (Menyoo's 0, 16, 120000, 0).
    enum class Role { Bodyguard, Attacker, Zombie };
    struct SquadSpawn {
        ModelKey model;
        Role role;
        bool wave;  // queued by "Survival waves" (dropped when it is switched off)
    };
    static constexpr ModelKey kZombieModels[3] = {0xFBC06C02C6060292ull, 0xCF33E8150110E5C8ull, 0x45AB7E764CE674A0ull};
    ModelKey SquadModel(const Ctx& c) {
        const int pick = Find("spawn.squadmodel")->i;
        if (pick == 1 && squadPick_) return squadPick_;  // the last one picked in Spawn a bodyguard
        return ModelOf(c.ped);  // a copy of the player
    }
    void QueueSquad(const Ctx& c, Role role, int count, bool wave = false) {
        for (int k = 0; k < count; ++k)
            squadQueue_.push_back({role == Role::Zombie ? kZombieModels[k % 3] : SquadModel(c), role, wave});
        char b[80];
        std::snprintf(b, sizeof(b), "Spawning %d ped(s)...", count);
        Notify(b);
    }
    void ApplyRole(const Ref& p, Role role) {
        const bool invincible = Find("spawn.squadinvincible")->on;
        if (role == Role::Bodyguard) {
            SetUpGuard(p);
            A::SET_ENTITY_INVINCIBLE(p, invincible);
            guards_.push_back(p);
        } else {
            A::SET_PED_RELATIONSHIP_GROUP_HASH(p, role == Role::Zombie ? 0x00F2BFE2u : 0x84DCFAADu);
            A::SET_ENTITY_INVINCIBLE(p, false);
            A::TASK_COMBAT_PED(p, ctx_.ped, 0u, 16, 120000, 0);
            attackers_.push_back(p);
        }
    }
    // A bodyguard, VISE 0.3.2's way (vise-menu configure_bodyguard, MIT, letilav0): the player's own group (made if the
    // player has none), the player's own relationship group as the ped's default too (police and SWAT went back to
    // theirs at the first crime and turned on the player), never leaves the group, no fleeing, fights well, and the
    // game's buddy link. The unnamed natives are called only where the table has them.
    // Bodyguard weapons (squad.arm): option 0 is off, then kWeaponCollections without the "LoadOut" type constant.
    void ArmGuard(const Ref& g) {
        const Feature* f = Find("squad.arm");
        if (!f || f->i <= 0 || !exists_("_GIVE_WEAPON_COLLECTION_TO_PED")) return;
        int k = 0;
        for (const HashName& h : kWeaponCollections) {
            if (h.hash == 0x066532DDu) continue;
            if (++k == f->i) { A::_GIVE_WEAPON_COLLECTION_TO_PED(g, h.hash, 0x066532DDu); return; }
        }
    }
    void SetUpGuard(const Ref& g) {
        ArmGuard(g);
        Ref group = A::GET_PED_GROUP_INDEX(ctx_.ped);
        if ((!Valid(group) || (exists_("DOES_GROUP_EXIST") && !A::DOES_GROUP_EXIST(group))) && exists_("CREATE_GROUP")) {
            group = A::CREATE_GROUP(0);
            if (Valid(group) && exists_("SET_PED_AS_GROUP_LEADER")) A::SET_PED_AS_GROUP_LEADER(ctx_.ped, group, true);
        }
        if (Valid(group)) {
            if (exists_("SET_GROUP_SEPARATION_RANGE")) A::SET_GROUP_SEPARATION_RANGE(group, 250.0f);
            A::SET_PED_AS_GROUP_MEMBER(g, group);
        }
        KeepGuardLoyal(g);
        if (exists_("SET_PED_CONFIG_FLAG")) {
            A::SET_PED_CONFIG_FLAG(g, 7, true);    // don't influence the wanted level (police guards don't report you)
            A::SET_PED_CONFIG_FLAG(g, 31, true);   // keep the relationship group after clean-up
            A::SET_PED_CONFIG_FLAG(g, 41, false);  // rides in the player's vehicles
            A::SET_PED_CONFIG_FLAG(g, 50, false);  // police: not only when the player is wanted
            A::SET_PED_CONFIG_FLAG(g, 59, true);   // no explosion reactions
            A::SET_PED_CONFIG_FLAG(g, 222, true);  // never leaves the group
        }
        if (exists_("SET_PED_KEEP_TASK")) A::SET_PED_KEEP_TASK(g, true);
        if (exists_("SET_PED_FLEE_ATTRIBUTES")) A::SET_PED_FLEE_ATTRIBUTES(g, 0, false);
        if (exists_("SET_PED_COMBAT_ATTRIBUTES")) {
            for (int a : {6, 7, 36, 38, 42, 43, 107}) A::SET_PED_COMBAT_ATTRIBUTES(g, a, true);
            for (int a : {8, 65}) A::SET_PED_COMBAT_ATTRIBUTES(g, a, false);  // always flee, flee in a vehicle
        }
        if (exists_("SET_PED_COMBAT_ABILITY")) A::SET_PED_COMBAT_ABILITY(g, 2);
        if (exists_("SET_PED_ACCURACY")) A::SET_PED_ACCURACY(g, 100);
        if (exists_("_0xCB3636BCC4F7AAC1"))  // BUDDY_ADD_PED (player, buddy)
            shvi::invoke<std::uint64_t>(shvi::sdk::EngineHash("_0xCB3636BCC4F7AAC1"), ctx_.ped.lo, ctx_.ped.hi, g.lo, g.hi);
        if (exists_("_0xBF113FA5B6CEF325"))  // SET_ENABLE_BUDDY_MODE (ped, on)
            shvi::invoke<std::uint64_t>(shvi::sdk::EngineHash("_0xBF113FA5B6CEF325"), g.lo, g.hi, std::uint64_t{1});
    }
    // The player's relationship group, as the guard's group and its default; never attacks a friend.
    void KeepGuardLoyal(const Ref& g) {
        const std::uint32_t rel = exists_("GET_PED_RELATIONSHIP_GROUP_HASH") ? A::GET_PED_RELATIONSHIP_GROUP_HASH(ctx_.ped) : 0u;
        const std::uint32_t use = rel ? rel : 0x880E50D5u;
        if (exists_("SET_PED_RELATIONSHIP_GROUP_DEFAULT_HASH"))
            shvi::invoke<std::uint64_t>(shvi::sdk::EngineHash("SET_PED_RELATIONSHIP_GROUP_DEFAULT_HASH"), g.lo, g.hi, std::uint64_t{use});
        A::SET_PED_RELATIONSHIP_GROUP_HASH(g, use);
        if (exists_("SET_PED_CONFIG_FLAG")) A::SET_PED_CONFIG_FLAG(g, 33, false);  // can't attack friendly
    }
    // Once a second: dead or gone guards leave the list; the rest are kept loyal and stopped if they start to flee.
    void StepGuards(std::uint32_t now) {
        if (guards_.empty() || now - lastGuardTick_ < 1000) return;
        lastGuardTick_ = now;
        guards_.erase(std::remove_if(guards_.begin(), guards_.end(), [](const Ref& g) { return !A::DOES_ENTITY_EXIST(g); }),
                      guards_.end());
        for (const Ref& g : guards_) {
            KeepGuardLoyal(g);
            if (exists_("IS_PED_FLEEING") && A::IS_PED_FLEEING(g)) A::CLEAR_PED_TASKS_IMMEDIATELY(g, false, false);
        }
        RideAlong();
        KeepUp();
    }
    std::uint32_t lastGuardTick_ = 0;
    bool guardHold_ = false;
    Ref aimed_{};
    std::uint32_t aimedAt_ = 0;
    Vec3 lastPlayerPos_{};
    bool havePlayerPos_ = false;
    // The person the player aims at, remembered for 20 s so the menu can be opened to give an order (Kerosene).
    // The person picked with L2 (the talk / taunt lock-on, so they do not run) or aimed at with a gun.
    void TrackAim(const Ctx& c) {
        if (!exists_("IS_ENTITY_A_PED")) return;
        auto take = [&](const Ref& target) {
            if (!Valid(target) || Same(target, c.ped) || !A::IS_ENTITY_A_PED(target)) return false;
            aimed_ = target;
            aimedAt_ = c.nowMs;
            return true;
        };
        Ref target{};
        if (exists_("GET_PLAYER_TARGET_ENTITY") && A::GET_PLAYER_TARGET_ENTITY(A::GET_PLAYER_INDEX(), shvi_p2u(&target)) && take(target))
            return;
        target = Ref{};
        if (exists_("GET_ENTITY_PLAYER_IS_FREE_AIMING_AT") && A::GET_ENTITY_PLAYER_IS_FREE_AIMING_AT(A::GET_PLAYER_INDEX(), shvi_p2u(&target)))
            take(target);
    }
    Ref AimedPed() {
        if (!Valid(aimed_) || ctx_.nowMs - aimedAt_ > 20000 || !A::DOES_ENTITY_EXIST(aimed_) || A::IS_PED_DEAD_OR_DYING(aimed_, true))
            return Ref{};
        return aimed_;
    }
    // A place beside and behind the player for guard number `slot` (two to a row).
    static Vec3 GuardSlot(const Ctx& c, int slot) {
        const Vec3 at = A::GET_ENTITY_COORDS(c.ped, true);
        const Vec3 f = A::GET_ENTITY_FORWARD_VECTOR(c.ped);
        const float side = (slot % 2 == 0) ? 1.5f : -1.5f, back = 1.5f + 1.5f * static_cast<float>(slot / 2);
        return V(at.x - f.x * back + f.y * side, at.y - f.y * back - f.x * side, at.z);
    }
    // Kerosene's Ride With You: guards get into the free seats of the player's vehicle, and out when the player gets out.
    void RideAlong() {
        const Feature* f = Find("squad.ride");
        if (!f || !f->on || guardHold_ || !exists_("TASK_ENTER_VEHICLE") || !exists_("IS_VEHICLE_SEAT_FREE")) return;
        if (ctx_.inVehicle) {
            const int seats = exists_("GET_VEHICLE_MAX_NUMBER_OF_PASSENGERS") ? A::GET_VEHICLE_MAX_NUMBER_OF_PASSENGERS(ctx_.veh) : 3;
            int seat = 0;
            for (const Ref& g : guards_) {
                if (!A::DOES_ENTITY_EXIST(g) || A::IS_PED_DEAD_OR_DYING(g, true) || A::IS_PED_IN_ANY_VEHICLE(g, false, false, true)) continue;
                while (seat < seats && !A::IS_VEHICLE_SEAT_FREE(ctx_.veh, seat)) ++seat;
                if (seat >= seats) break;
                A::TASK_ENTER_VEHICLE(g, ctx_.veh, 10000, seat++, 2.0f, 1);
            }
            rodeWith_ = ctx_.veh;
        } else if (Valid(rodeWith_) && exists_("TASK_LEAVE_VEHICLE")) {
            for (const Ref& g : guards_)
                if (A::DOES_ENTITY_EXIST(g) && A::IS_PED_IN_ANY_VEHICLE(g, false, false, false))
                    A::TASK_LEAVE_VEHICLE(g, rodeWith_, 0, Ref{}, 0, 0);
            rodeWith_ = Ref{};
        }
    }
    Ref rodeWith_{};
    // Kerosene's Keep Up: a guard left more than 80 m behind after the player jumped (a teleport) is put back beside them.
    void KeepUp() {
        const Feature* f = Find("squad.keepup");
        const Vec3 now = A::GET_ENTITY_COORDS(ctx_.ped, true);
        const bool jumped = havePlayerPos_ && Dist2(now, lastPlayerPos_) > 60.0f * 60.0f;
        lastPlayerPos_ = now;
        havePlayerPos_ = true;
        if (!f || !f->on || guardHold_ || !jumped || ctx_.inVehicle) return;
        int slot = 0;
        for (const Ref& g : guards_) {
            if (!A::DOES_ENTITY_EXIST(g) || A::IS_PED_IN_ANY_VEHICLE(g, false, false, true)) continue;
            if (Dist2(A::GET_ENTITY_COORDS(g, true), now) > 80.0f * 80.0f)
                A::SET_ENTITY_COORDS(g, GuardSlot(ctx_, slot++), false, false, false, false, -1.0f);
        }
    }
    // ---- No ragdoll (Kerosene 0.10, MIT)
    static constexpr std::int32_t kRagdollBlock = 0x3FFFF & ~(1 << 12);
    Ref heldUp_{};
    float airPeakZ_ = 0.0f, lastZ_ = 0.0f;
    bool wasInAir_ = false, haveLastZ_ = false;
    std::uint32_t highLandAt_ = 0, fallClearUntil_ = 0;
    void LetRagdoll(const Ref& p) {
        if (!Valid(p) || !A::DOES_ENTITY_EXIST(p)) return;
        A::SET_PED_CAN_RAGDOLL(p, true);
        if (exists_("SET_PED_CAN_RAGDOLL_FROM_PLAYER_IMPACT")) A::SET_PED_CAN_RAGDOLL_FROM_PLAYER_IMPACT(p, true);
        if (exists_("CLEAR_RAGDOLL_BLOCKING_FLAGS")) A::CLEAR_RAGDOLL_BLOCKING_FLAGS(p, static_cast<std::uint32_t>(kRagdollBlock));
        heldUp_ = Ref{};
        wasInAir_ = haveLastZ_ = false;
        highLandAt_ = 0;
    }
    void HoldUp(const Ctx& c) {
        if (Valid(heldUp_) && !Same(heldUp_, c.ped)) LetRagdoll(heldUp_);  // switched character: the one left behind can fall
        heldUp_ = c.ped;
        A::SET_PED_CAN_RAGDOLL(c.ped, false);
        if (exists_("SET_PED_CAN_RAGDOLL_FROM_PLAYER_IMPACT")) A::SET_PED_CAN_RAGDOLL_FROM_PLAYER_IMPACT(c.ped, false);
        if (exists_("SET_RAGDOLL_BLOCKING_FLAGS")) A::SET_RAGDOLL_BLOCKING_FLAGS(c.ped, kRagdollBlock);
        // A high fall: with ragdoll blocked, the landing can stay in the falling loop; clear it just after touchdown.
        if (c.inVehicle || !exists_("IS_ENTITY_IN_AIR") || A::IS_ENTITY_DEAD(c.ped) || A::IS_ENTITY_IN_WATER(c.ped)) {
            wasInAir_ = haveLastZ_ = false;
            return;
        }
        const bool inAir = A::IS_ENTITY_IN_AIR(c.ped);
        const float z = A::GET_ENTITY_COORDS(c.ped, true).z;
        if (haveLastZ_ && std::fabs(z - lastZ_) > 15.0f) { wasInAir_ = false; highLandAt_ = 0; }  // a teleport, not a fall
        lastZ_ = z;
        haveLastZ_ = true;
        if (inAir) {
            if (!wasInAir_) { airPeakZ_ = z; wasInAir_ = true; highLandAt_ = 0; }
            else if (z > airPeakZ_) airPeakZ_ = z;
            return;
        }
        if (wasInAir_) {
            wasInAir_ = false;
            if (airPeakZ_ - z >= 3.5f) highLandAt_ = c.nowMs;
        }
        if (highLandAt_ && c.nowMs >= fallClearUntil_ && c.nowMs - highLandAt_ >= 100) {
            A::CLEAR_PED_TASKS_IMMEDIATELY(c.ped, false, false);
            A::SET_ENTITY_VELOCITY(c.ped, V(0.0f, 0.0f, 0.0f));
            highLandAt_ = 0;
            fallClearUntil_ = c.nowMs + 350;
        }
    }
    // ---- Run speed (Kerosene 0.10, MIT): a small controller pushing toward the target speed.
    struct Boost { Ref ped{}; float integ = 0.0f, ramp = 0.0f, groundSpeed = 0.0f, sincePush = 0.0f; };
    Boost boost_{};
    static Vec3 SpeedVector(const Ref& p) {  // GET_ENTITY_SPEED_VECTOR(entity, false): world space
        namespace D = shvi::nativedb::detail;
        const shvi_api* a = shvi::api();
        a->native_init(shvi::sdk::EngineHash("GET_ENTITY_SPEED_VECTOR"));
        D::p(a, p.lo); D::p(a, p.hi); D::p(a, 0);
        const std::uint64_t* r = a->native_call();
        return r ? D::ret<Vec3>(r) : Vec3{};
    }
    void RunBoost(const Ctx& c, float mult) {
        constexpr float kPerUnit = 0.8f, kMaxForce = 70.0f, kIntegral = 2.5f, kRampTime = 0.3f;
        Boost& b = boost_;
        if (!Same(c.ped, b.ped)) { b = Boost{}; b.ped = c.ped; }
        const float dt = std::clamp(c.dt, 0.0f, 0.1f);
        b.sincePush += dt;
        A::SET_PED_MOVE_RATE_OVERRIDE(c.ped, std::min(mult, 1.15f));
        if (c.inVehicle || !exists_("GET_ENTITY_SPEED_VECTOR")) { b.integ = b.ramp = 0.0f; return; }
        const Vec3 v = SpeedVector(c.ped);
        const float hs = std::sqrt(v.x * v.x + v.y * v.y);
        const bool air = A::IS_ENTITY_IN_AIR(c.ped) || A::IS_PED_FALLING(c.ped) || A::IS_PED_JUMPING(c.ped);
        if (air || !A::IS_PED_ON_FOOT(c.ped) || A::IS_PED_RAGDOLL(c.ped) || A::IS_PED_SWIMMING(c.ped) || A::IS_PED_CLIMBING(c.ped) ||
            A::IS_PED_VAULTING(c.ped) || A::IS_PED_DIVING(c.ped) || A::IS_PED_GETTING_UP(c.ped)) {
            b.integ = b.ramp = 0.0f;
            if (air && b.sincePush < 0.6f && hs > b.groundSpeed + 0.5f && hs > 0.1f) {  // just jumped: no extra speed
                const float k = b.groundSpeed / hs;
                A::SET_ENTITY_VELOCITY(c.ped, V(v.x * k, v.y * k, v.z));
            }
            return;
        }
        b.groundSpeed = hs;
        const float base = A::IS_PED_SPRINTING(c.ped) ? 7.0f : A::IS_PED_RUNNING(c.ped) ? 4.5f : A::IS_PED_WALKING(c.ped) ? 1.6f : 0.0f;
        if (base <= 0.0f || hs < 0.5f * base) { b.integ = b.ramp = 0.0f; return; }  // standing, stopping or blocked
        const float target = base * mult;
        b.groundSpeed = std::min(hs, target);
        const float ff = (target - base) / kPerUnit;
        b.integ = std::clamp(b.integ + kIntegral * (target - hs) * dt / kPerUnit, -ff, kMaxForce);
        b.ramp = std::min(1.0f, b.ramp + dt / kRampTime);
        const float force = std::clamp((ff + b.integ) * b.ramp, 0.0f, kMaxForce);
        if (force <= 0.0f) return;
        const Vec3 fw = A::GET_ENTITY_FORWARD_VECTOR(c.ped);
        const float lx = (v.x * fw.y - v.y * fw.x) / hs, ly = (v.x * fw.x + v.y * fw.y) / hs;
        A::APPLY_FORCE_TO_ENTITY(c.ped, 1, V(lx * force, ly * force, 0.0f), V(0.0f, 0.0f, 0.0f), 0, true, true, true, false, true);
        b.sincePush = 0.0f;
    }
    void StepSquad() {
        StepGuards(clock_());
        if (squadSpawning_ && !watch_.active && !retry_.active) {
            squadSpawning_ = false;
            // Only the ped this spawn asked for: another row's spawn can end the watch and leave its entity there.
            if (Valid(lastSpawned_) && !Same(lastSpawned_, squadBefore_) && A::IS_ENTITY_A_PED(lastSpawned_) &&
                ModelOf(lastSpawned_) == squadModel_)
                ApplyRole(lastSpawned_, squadRole_);
            else Log("trainer: squad: the ped was not confirmed; skipped");
            if (squadQueue_.empty()) Notify("Squad ready.");
        }
        if (squadSpawning_ || squadQueue_.empty() || watch_.active || retry_.active) return;
        const SquadSpawn next = squadQueue_.front();
        squadQueue_.erase(squadQueue_.begin());
        squadBefore_ = lastSpawned_;
        squadRole_ = next.role;
        squadModel_ = next.model;
        squadSpawning_ = true;
        SpawnPed(ctx_, next.model);
    }
    // The one writer of the time scale (game speed, its hold, bullet time). Above 1 the core's max mode is written on
    // every call (the game sets and clears that flag itself too); once back to 1 or less, cleared once.
    void ApplyGameSpeed(float v) {
        const bool core = exists_("VI_TIME_SCALE_MAX_MODE");
        const bool fast = v > 1.0f && core;
        if (core && (fast || timeMaxMode_)) {
            shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_TIME_SCALE_MAX_MODE"), fast);
            timeMaxMode_ = fast;
        }
        scaleWritten_ = fast ? v : std::min(v, 1.0f);
        A::SET_TIME_SCALE(scaleWritten_);
    }
    // The speed wanted when bullet time is not slowing the game: the held one, else the last one asked.
    float SpeedWanted() {
        const Feature* hold = Find("time.holdscale");
        return hold && hold->on ? Find("time.scale")->f : gameSpeed_;
    }
    // ============================================================ Beta, v0.6 (2026-12-08): from Kerosene 0.9 and
    // Menyoo DX12's feature list. Kerosene (MIT) gave the method of each Kerosene row; the Menyoo DX12 rows are our
    // own code for features its changelog lists (no Menyoo code). All untested in game: they live on the Beta page.
    struct PoliceCar { const char* name; ModelKey model; std::uint32_t presets[6]; };
    // Kerosene data/vehicles.txt "Police & Service" (MIT): the plain model and its police / service presets.
    static constexpr PoliceCar kPoliceCars[] = {
        {"Police APC", 0x3E44C05A19E2EBBDull, {0xC1445B20}},
        {"Police Bison 1800", 0x090032E09079F6FEull, {0x272B583F, 0x916E4C03}},
        {"Police Blast", 0xFDA9BEA1D416F987ull, {0x825481B7}},
        {"Police Brigade", 0x813B4B530E463889ull, {0x86A3B6ED}},
        {"Police Buffalo", 0x006FB8715D528CAEull, {0x845C4327, 0x84F29776, 0x6FCFC207}},
        {"Police Buffalo Classic", 0x4A107770FE63D53Aull, {0x1FD2CC6C}},
        {"Police Buzzard", 0x964E35F77D2E6F77ull, {0xFB5578D8, 0xE1681937, 0xA9D7B3AF, 0xEDACB07B, 0x5630C72C}},
        {"Police Coquette", 0x96F79E5E3405B7E9ull, {0x5E3E0034}},
        {"Police Gauntlet", 0x1E4C5B339626C217ull, {0x087D0BC4, 0x829DF565}},
        {"Police Granger", 0x1226EFAFEE3CCE80ull, {0xF6263CCA}},
        {"Police Landstalker", 0x0969E976D376E60Bull, {0x82D4A58C}},
        {"Police Lowline", 0xE72C86983FEF4C16ull, {0x25A217E7, 0xFEB8CA15, 0xF8C7DE61, 0xA8CE1EF9, 0x8FAD92A8, 0xAA183385}},
        {"Police Lurepredator (boat)", 0x4788466D317AC90Cull, {0x283E04D0}},
        {"Police Montagne", 0xAB8A9425D879B1C4ull, {0xB6213FB3}},
        {"Police Riot", 0x0BB9FDEFC4BDE3DBull, {0x0948AC66, 0x178648E1, 0x07EC61DC}},
        {"Police Stanier", 0xBF0A70C52349C98Full, {0x8BDE041C, 0x2CA274DE, 0x7F8AE636, 0xD75192A7}},
        {"Police Stockade", 0xBD6121AD56729DC4ull, {0x526BC3A0}},
        {"Police Tempesta", 0xC5DFEB180225A12Aull, {0x691E2C3B}},
        {"Coast Guard Granger 3600LX", 0xEAA63C6E490A96D5ull, {0x09BB8533}},
        {"Military Patriot", 0x4F973E5E23201EB3ull, {0x17F1455E, 0x72D8A125, 0x97AB04DB, 0x177A4C8A}},
        {"Taxi Minivan", 0xAFB9906D03F76A66ull, {0x1E3584FF}},
        {"Taxi Stanier", 0xBF0A70C52349C98Full, {0x56C55834, 0x9B0D3072, 0x6A501E37}},
    };
    // Kerosene src/metaped.cpp: clothing categories (joaat of the game's category names). Body layers never go.
    static constexpr std::uint32_t kCoverCats[] = {
        0x768BC00Au, 0x3E3E663Eu, 0xC78A7E1Bu, 0xA997270Cu, 0x05028601u, 0xF8B760F6u, 0xB26E035Du, 0x156C4292u, 0x8BE5B104u,
        0x1FA32872u, 0x12E116B2u, 0xDBF778A1u, 0x1B3E549Cu, 0xD0C4E8D3u, 0xC4F25EB5u, 0xB7174333u, 0x2530336Du, 0x1D36A415u,
        0x3F50F104u, 0xCDC8E407u, 0xC18815D6u, 0x690FFEE0u, 0x2CAA4535u, 0x332E92D8u, 0x70D4BE6Au, 0x0818A780u, 0x7C3C43E7u,
        0xB82D0DBAu, 0xAD664D61u, 0x53D302D9u, 0xE06D30CEu, 0xECE2D351u, 0x9DEBFCC2u, 0x485EE834u, 0x52B16A2Eu, 0x995B4F19u,
        0xAC641C9Au, 0x69BE105Fu, 0x58FED40Cu, 0xE067789Fu, 0xF6DA9DB6u, 0x98647411u, 0x596DBAB8u, 0xF6D4976Du, 0x1D4C528Au,
        0xC9A23663u, 0xAED56539u, 0x917311A8u, 0x49C12CE0u, 0xF5D208E9u, 0xA0E3AB7Fu, 0xDAB87ACEu, 0xFC364CF7u, 0xD7C6BADDu,
        0xC694E875u, 0xF861E7CAu, 0x777EC6EFu, 0x2393DFC8u, 0xABDEF141u, 0x7B420F92u, 0x0F8C1911u, 0x6034E61Eu, 0xEABE0032u,
        0xBF41715Du, 0x8947A41Cu, 0xF8BB65BEu, 0xD61925EEu, 0x67C09EC8u, 0x23858DCEu, 0xDF42DDF8u, 0x12805080u, 0x8E88BCDEu,
        0xF31023B4u, 0xD8814344u};
    static constexpr std::uint32_t kAccessoryCats[] = {
        0x9925C067u, 0x1D79B81Cu, 0xF9C3EB12u, 0x119F1244u, 0xFC12C26Eu, 0x6AA98185u, 0x7505EF42u, 0xAD29236Eu, 0xD06BD5B2u,
        0xD49A5421u, 0xBE054C73u, 0x1C1DD8CEu, 0x7A4CDFC3u, 0xBD36AE49u, 0x3599A872u, 0xBCC9A791u, 0xC721C2ABu, 0x29972BF5u,
        0xCDD4AEB5u, 0x1B59D99Eu, 0x589AD0AEu, 0x83258230u, 0x515C25F5u, 0xD252B18Fu, 0xB8F8D0AEu, 0x2406AF37u, 0x5519B61Au,
        0x5FC29285u, 0xFE75E818u, 0xE55253E8u, 0x284F1925u, 0xC9789984u, 0x357638EAu, 0x7939AA29u, 0x804BC50Du, 0x7B434C9Au,
        0xE42FA6F7u, 0x7FE84E9Eu, 0xFA35111Fu, 0x5B72184Au, 0x1B2AE76Cu, 0x0F334493u, 0x4835F342u, 0x3F7F3587u, 0x35BC0933u,
        0x3ABFC3EEu, 0xF833735Au, 0xF463F569u, 0x3620668Eu, 0x5374A87Eu, 0x98C1C4CEu, 0xAE0CADF3u,
        0x2BBA24D3u, 0x71C2EC23u, 0x041E206Du, 0x877A2CF7u, 0x81332D8Cu, 0x507C807Du, 0x76F0E272u, 0x35C97FE3u, 0x1D59E7C9u,
        0x9BD332FBu, 0x2BEF17A5u, 0x3EFBF17Au, 0xE193801Eu, 0xF6C29CF8u, 0x423D8367u, 0xECA1A362u, 0x95C392B3u, 0x813B3D06u,
        0xA0D27180u, 0x874E227Fu, 0x1C25FCFFu, 0x8D150D40u, 0xB699A081u, 0x5FA93914u, 0xB57E3AA1u, 0x9B20585Au, 0x6A3525F3u,
        0xBC87A0F7u, 0xF8F6EA7Du, 0xB6AA477Fu, 0x36F78B53u, 0x198C9A6Eu, 0xBB96160Du, 0x1ED4D745u, 0x75060BEDu, 0x9899D996u,
        0xA478703Eu, 0x6D7004FEu, 0x3E433B5Fu, 0xEF9F3DC2u, 0x46B0D46Fu, 0x25EDE02Au, 0xBF718B3Au, 0xD2F55047u, 0x398A31B5u};
    std::uint32_t policePreset_ = 0;          // applied to the next car the player sits in (a police spawn)
    ModelKey policeModel_ = 0;
    Ref policeOld_{};                         // the vehicle the player was in when asking
    std::uint32_t policeUntil_ = 0;
    int policeNext_[std::size(kPoliceCars)] = {};
    // Vehicle presets read from shvi\trainer_presets.txt (the player's game data, made on their PC, not this source):
    // "kind<TAB>0xMODEL<TAB>0xPRESET<TAB>base car<TAB>name" lines. kind: service (police and service versions the table
    // above lacks), unique (the game's named unique vehicles), mission (unnamed mission versions). Each spawns the base
    // model, then the game's own preset (the same _APPLY_VEHICLE_PRESET_BY_HASH as the police versions) fits it.
    struct PresetCar {
        std::string kind, base, name;
        ModelKey model = 0;
        std::vector<std::uint32_t> presets;  // several for a service version: each spawn takes the next
        std::size_t next = 0;
    };
    std::vector<PresetCar> presetCars_;
    std::uint32_t weatherWant_ = 0;           // Beta > every weather: the type asked for
    std::uint32_t tcHash_ = 0;                // our script timecycle modifier (rain, snow)
    std::int32_t tcIndex_ = -1;
    int snowOn_ = 0;
    int fpLast_ = 0;

    static void SetWeatherNow(std::uint32_t hash) {
        // Kerosene 0.9.2: (hash, now, persist, no transition, 0 s, flags 2 = the clouds switch at once, 0)
        const shvi_api* a = shvi::api();
        a->native_init(shvi::sdk::EngineHash("SET_WEATHER_TYPE"));
        for (std::uint64_t v : {static_cast<std::uint64_t>(hash), 1ull, 1ull, 0ull, static_cast<std::uint64_t>(shvi_f2u(0.0f)), 2ull, 0ull})
            a->native_push64(v);
        a->native_call();
    }
    void TimecycleSet(const char* name, float strength) {
        tcHash_ = name ? HashName32(name) : 0;
        if (!tcHash_) return;
        A::SET_TRANSITION_TIMECYCLE_MODIFIER(static_cast<std::int32_t>(tcHash_), 1.0f);
        A::SET_TIMECYCLE_MODIFIER_STRENGTH(strength);
        tcIndex_ = A::GET_TIMECYCLE_MODIFIER_INDEX();
    }
    void TimecycleClear() {
        if (!tcHash_) return;
        if (A::GET_TIMECYCLE_MODIFIER_INDEX() == tcIndex_) A::CLEAR_TIMECYCLE_MODIFIER();  // only ours
        tcHash_ = 0;
        tcIndex_ = -1;
    }
    std::vector<std::uint32_t> WornCategories(const Ref& ped) {
        std::vector<std::uint32_t> out(512);
        const std::int32_t n = shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_METAPED_LIST"), ped.lo, ped.hi,
                                                          shvi_p2u(out.data()), static_cast<std::int32_t>(out.size()));
        out.resize(n > 0 ? static_cast<std::size_t>(n) : 0);
        return out;
    }
    // Kerosene's plan: accessories always; the clothes only when both body layers are under them.
    bool UndressInPlace(const Ref& ped, bool quiet) {
        const std::vector<std::uint32_t> worn = WornCategories(ped);
        if (worn.empty()) {
            if (!quiet) { Log("trainer: undress in place: the clothes list can't be read"); Notify("Undress in place: this person's clothes can't be read."); }
            return false;
        }
        auto has = [&](std::uint32_t h) { return std::find(worn.begin(), worn.end(), h) != worn.end(); };
        // Kerosene 0.9.2: Jason and Lucia wear their body from the wardrobe, not as the two base layers: theirs is known.
        const std::uint32_t me = MyCharacter();
        const bool story = Same(ped, ctx_.ped) && (me == 0x072B3FF4u || me == 0xD058819Fu);
        const bool body = story || (has(HashName32("basetops")) && has(HashName32("basebottoms")));
        std::vector<std::uint32_t> cats;
        for (std::uint32_t h : kAccessoryCats) if (has(h)) cats.push_back(h);
        if (body) for (std::uint32_t h : kCoverCats) if (has(h)) cats.push_back(h);
        if (cats.empty()) {
            if (!quiet) {
                char b[96];
                std::snprintf(b, sizeof(b), "trainer: undress in place: nothing to take off (%zu worn categories)", worn.size());
                Log(b);
                Notify("Nothing left to take off.");
            }
            return true;
        }
        const std::int32_t r = shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_METAPED_REMOVE"), ped.lo, ped.hi, shvi_p2u(cats.data()),
                                                          static_cast<std::int32_t>(cats.size()));
        char b[128];
        std::snprintf(b, sizeof(b), "trainer: undress in place: %zu of %zu worn categories off (body layers %s) -> %d", cats.size(),
                      worn.size(), body ? "found" : "missing: accessories only", r);
        Log(b);
        if (!quiet && !body) Notify("Only the accessories came off: this person wears their body in their clothes.");
        return r > 0;
    }
    float launchSpeed_ = 0.0f, launchZ_ = 0.0f;
    std::uint32_t launchLastMs_ = 0;
    void StepLaunch(const Ctx& c) {
        if (launchSpeed_ <= 0.0f) return;
        // SET_ENTITY_COORDS takes the feet and GET_ENTITY_COORDS gives the centre: the height is kept here.
        const float dt = std::clamp(static_cast<float>(c.nowMs - launchLastMs_) / 1000.0f, 0.0f, 0.1f);
        launchLastMs_ = c.nowMs;
        launchZ_ += launchSpeed_ * dt;
        const Vec3 p = A::GET_ENTITY_COORDS(c.ped, true);
        A::SET_ENTITY_COORDS(c.ped, V(p.x, p.y, launchZ_), true, false, false, false, -1.0f);
        launchSpeed_ -= 9.8f * dt;
    }
    void SpawnPoliceVersion(int i) {
        if (i < 0 || i >= static_cast<int>(std::size(kPoliceCars))) return;
        const PoliceCar& p = kPoliceCars[i];
        int count = 0;
        while (count < 6 && p.presets[count]) ++count;
        if (!count) return;
        const std::uint32_t preset = p.presets[policeNext_[i] % count];
        policeNext_[i] = (policeNext_[i] + 1) % count;  // each spawn takes the next one
        SpawnPreset(p.model, preset);
    }
    // Spawns `model`, then fits the game's preset `preset` on it (the spawned car, or the next one the player sits in).
    void SpawnPreset(ModelKey model, std::uint32_t preset) {
        if (!model || !preset) return;
        const Ctx& c = ctx_;
        policePreset_ = preset;
        policeModel_ = model;
        policeUntil_ = c.nowMs + 20000;
        policeOld_ = c.inVehicle ? c.veh : Ref{};
        CheatVehicle(model);
    }
    void SetPresetsFile(const std::string& path) {
        presetCars_.clear();
        std::FILE* f = path.empty() ? nullptr : std::fopen(path.c_str(), "r");
        if (!f) return;
        char line[512];
        while (std::fgets(line, sizeof(line), f)) {
            if (line[0] == '#') continue;
            std::vector<std::string> cols;
            std::string cur;
            for (const char* p = line; *p && *p != '\r' && *p != '\n'; ++p) {
                if (*p == '\t') { cols.push_back(cur); cur.clear(); } else cur += *p;
            }
            cols.push_back(cur);
            if (cols.size() < 5 || cols[4].empty()) continue;
            const ModelKey model = std::strtoull(cols[1].c_str(), nullptr, 16);
            const std::uint32_t preset = static_cast<std::uint32_t>(std::strtoul(cols[2].c_str(), nullptr, 16));
            if (!model || !preset || (cols[0] != "service" && cols[0] != "unique" && cols[0] != "mission")) continue;
            auto same = std::find_if(presetCars_.begin(), presetCars_.end(), [&](const PresetCar& p) {
                return p.kind == "service" && cols[0] == "service" && p.model == model && p.name == cols[4];
            });
            if (same != presetCars_.end()) { same->presets.push_back(preset); continue; }
            PresetCar p;
            p.kind = cols[0];
            p.model = model;
            p.base = cols[3];
            p.name = cols[4];
            p.presets.push_back(preset);
            presetCars_.push_back(std::move(p));
        }
        std::fclose(f);
        char b[96];
        std::snprintf(b, sizeof(b), "trainer: %zu vehicle presets read (service, unique and mission versions)", presetCars_.size());
        Log(b);
    }
    std::size_t PresetCount(const char* kind) const {
        std::size_t n = 0;
        for (const PresetCar& p : presetCars_) n += p.kind == kind ? 1 : 0;
        return n;
    }
    void SpawnPresetCar(std::size_t i) {
        if (i >= presetCars_.size()) return;
        PresetCar& p = presetCars_[i];
        const std::uint32_t preset = p.presets[p.next % p.presets.size()];
        p.next = (p.next + 1) % p.presets.size();
        char b[200];
        std::snprintf(b, sizeof(b), "trainer: spawning %s (%s), preset 0x%08X", p.name.c_str(), p.base.c_str(), preset);
        Log(b);
        SpawnPreset(p.model, preset);
    }
    void StepPolicePreset(const Ctx& c) {
        if (!policePreset_) return;
        if (c.nowMs > policeUntil_) { policePreset_ = 0; Log("trainer: police version: no new car to fit within 20 s"); return; }
        if (!c.inVehicle || Same(c.veh, policeOld_)) return;
        A::_APPLY_VEHICLE_PRESET_BY_HASH(c.veh, static_cast<std::int32_t>(policePreset_));
        char b[96];
        std::snprintf(b, sizeof(b), "trainer: police version: preset 0x%08X applied", policePreset_);
        Log(b);
        policePreset_ = 0;
    }
    // ---- Saved vehicles (the idea of Kerosene 0.11.1's Saved Vehicles, MIT; none of its code): every car saved with the
    // Car editor's "Save this look" (shvi\trainer_carlooks.txt) on one page, for any model. Spawning one gets the player
    // in the new car, then the Car editor reads it and puts the saved parts on, as "Put on the saved look" does.
    static constexpr std::uint32_t kSavedSpawnMs = 20000;
    std::string SavedCarName(const CarLook& l) const {
        const Car* car = FindCar(l.model);
        std::string name = car && !car->name.empty() ? car->name : Hex(l.model);
        return name + "  -  " + l.name;
    }
    // The car the player is in, read by the Car editor and saved as a look of its model.
    void SaveCarIn() {
        if (!ctx_.inVehicle || !Valid(ctx_.veh)) { Notify("Get in the car you want to save."); return; }
        if (!exists_("VI_VEHICLE_MOD_LIST") || !EdCanReadCar()) { Notify("Saving a car is not available in this build."); return; }
        if (!Same(ctx_.veh, edVeh_)) ScanCarEditor(ctx_.veh);
        const std::size_t before = carLooks_.size();
        EdSaveLook();
        if (carLooks_.size() != before) savedDirty_ = true;
    }
    void SpawnSavedCar(std::size_t i) {
        if (i >= carLooks_.size()) return;
        const CarLook& l = carLooks_[i];
        savedSpawn_ = static_cast<int>(i);
        savedSpawnModel_ = l.model;
        savedSpawnUntil_ = ctx_.nowMs + kSavedSpawnMs;
        savedSpawnOld_ = ctx_.inVehicle ? ctx_.veh : Ref{};
        Log("trainer: saved vehicles: spawning " + SavedCarName(l));
        const bool getIn = settings.getIn;
        settings.getIn = true;  // the look goes on the car the player sits in
        CheatVehicle(l.model);
        settings.getIn = getIn;
    }
    // Every frame until the player sits in a new car of that model, or kSavedSpawnMs pass.
    void StepSavedSpawn(const Ctx& c) {
        if (savedSpawn_ < 0) return;
        if (c.nowMs > savedSpawnUntil_ || static_cast<std::size_t>(savedSpawn_) >= carLooks_.size()) {
            savedSpawn_ = -1;
            Notify("Saved vehicle: the new car did not show up; its parts were not put on.");
            return;
        }
        if (!c.inVehicle || Same(c.veh, savedSpawnOld_) || ModelOf(c.veh) != savedSpawnModel_) return;
        const std::size_t want = static_cast<std::size_t>(savedSpawn_);
        savedSpawn_ = -1;
        ScanCarEditor(c.veh);
        for (std::size_t k = 0; k < edLooks_.size(); ++k)
            if (edLooks_[k] == want) edLookSel_ = static_cast<int>(k);
        if (edLookSel_ < 0 || edLookSel_ >= static_cast<int>(edLooks_.size()) || edLooks_[static_cast<std::size_t>(edLookSel_)] != want) return;
        EdLoadLook();
    }
    // Put a saved look on the car the player is in (the same model).
    void PutSavedOnCar(std::size_t i) {
        if (i >= carLooks_.size()) return;
        if (!ctx_.inVehicle || ModelOf(ctx_.veh) != carLooks_[i].model) { Notify("Get in a car of the same model first."); return; }
        if (!Same(ctx_.veh, edVeh_)) ScanCarEditor(ctx_.veh);
        for (std::size_t k = 0; k < edLooks_.size(); ++k)
            if (edLooks_[k] == i) edLookSel_ = static_cast<int>(k);
        EdLoadLook();
    }
    void DeleteSavedCar(std::size_t i) {
        if (i >= carLooks_.size()) return;
        const std::string name = SavedCarName(carLooks_[i]);
        if (savedDelArm_ != static_cast<int>(i) || ctx_.nowMs - savedDelAt_ > 5000) {  // a second Left within 5 s deletes
            savedDelArm_ = static_cast<int>(i);
            savedDelAt_ = ctx_.nowMs;
            Notify("Press Left again within 5 s to delete " + name + ".");
            return;
        }
        savedDelArm_ = -1;
        carLooks_.erase(carLooks_.begin() + static_cast<std::ptrdiff_t>(i));
        SaveCarLooks();
        if (Valid(edVeh_)) EdFindLooks();
        savedDirty_ = true;
        Notify(name + " deleted.");
    }
    void FillSavedVehicles(shvi::ui::Page& page) {
        page.Button("Save the car I'm in", [this] { SaveCarIn(); })
            .Hint("Keeps this car exactly as it is now: every part, read from the game. Spawn it again any time.");
        if (carLooks_.empty()) {
            page.Button("No saved vehicles yet", nullptr).Dim().Hint("Get in a car you like and choose Save the car I'm in.");
            return;
        }
        page.Section("Saved");
        for (std::size_t i = 0; i < carLooks_.size(); ++i) {
            const CarLook& l = carLooks_[i];
            char d[48];
            std::snprintf(d, sizeof(d), "%zu parts", l.parts.size());
            page.Button(SavedCarName(l), [this, i] { SpawnSavedCar(i); })
                .Detail(d)
                .Image("vehicles/" + Hex(l.model))
                .OnSide([this, i](int dir) {
                    if (dir > 0) PutSavedOnCar(i);
                    else DeleteSavedCar(i);
                })
                .Hint("Enter: spawns it with its parts.  Right: puts its parts on the car you're in (same model).  Left: deletes it.");
        }
    }
    void RefillSavedVehicles() {
        savedDirty_ = false;
        if (!savedPage_) return;
        savedPage_->Clear();
        FillSavedVehicles(*savedPage_);
        savedPage_->Refilter();
    }
    // ---- Map blips (Kerosene 0.9 visuals.cpp and engine::blips, MIT): the game's own blips on the minimap and pause
    // map, one per nearby person or vehicle, pinned to it so the game moves it (and removes it when it goes).
    // Made a few per pass so switching on never hitches; removed for what leaves the radius.
    static constexpr const char* kBlipStyles[][2] = {
        {"Friendly (light blue)", "blip_style_friendly"}, {"Police (dark blue)", "blip_style_cop_persistent"},
        {"Hostile (dark red)", "blip_style_heat_vehicle"}, {"Companion (teal)", "blip_style_companion"},
        {"Objective (pink)", "blip_style_objective"}, {"Activity (lavender)", "blip_style_activity"},
        {"Store (white)", "blip_style_store"}, {"Dead (black)", "blip_style_dead"}};
    struct MapBlip { Ref e; std::int32_t id; };
    std::vector<MapBlip> mapBlips_[2];  // [0] people, [1] vehicles
    int blipStyle_ = 0;
    static void RemoveMapBlip(std::int32_t& id) {
        if (!id) return;
        alignas(16) std::uint64_t cell[2] = {static_cast<std::uint32_t>(id), 0};  // by pointer, a 16-byte cell
        A::REMOVE_BLIP(shvi_p2u(cell));
        id = 0;
    }
    void ClearMapBlips(int which) {
        for (MapBlip& b : mapBlips_[which]) RemoveMapBlip(b.id);
        mapBlips_[which].clear();
    }
    void SyncMapBlips(const Ctx& c, int which) {
        auto& list = mapBlips_[which];
        const std::vector<Ref> near = Nearby(c, which ? SHVI_ENTITY_VEHICLE : SHVI_ENTITY_PED, 150.0f, true);
        const std::size_t keep = std::min<std::size_t>(near.size(), 40);
        auto wanted = [&](const Ref& e) {
            for (std::size_t i = 0; i < keep; ++i)
                if (Same(near[i], e)) return true;
            return false;
        };
        for (MapBlip& b : list)
            if (!wanted(b.e) || !A::DOES_ENTITY_EXIST(b.e) || !A::DOES_BLIP_EXIST(b.id)) RemoveMapBlip(b.id);
        list.erase(std::remove_if(list.begin(), list.end(), [](const MapBlip& b) { return !b.id; }), list.end());
        const std::uint32_t style = HashName32(kBlipStyles[blipStyle_][1]);
        int made = 0;
        for (std::size_t i = 0; i < keep && made < 6; ++i) {
            const Ref& e = near[i];
            if (std::any_of(list.begin(), list.end(), [&](const MapBlip& b) { return Same(b.e, e); })) continue;
            if (which == 0 && A::IS_PED_A_PLAYER(e)) continue;
            std::int32_t id = A::BLIP_ADD_FOR_COORDS(style, A::GET_ENTITY_COORDS(e, false));
            if (!id) continue;
            const std::int32_t got = shvi::nativedb::_UNNAMED::_0x62918CED7CBC0752(id, e, static_cast<std::int32_t>(0x48C76438u), 0, true);  // follow it
            if (got != 0 && got != -1) id = got;
            if (!A::DOES_BLIP_EXIST(id)) continue;
            list.push_back({e, id});
            ++made;
        }
    }
    // Sky colour (Menyoo DX12 v3.1.6-v3.1.8, MIT; the core's VI_SKY_COLOR): a tint over the sky, haze, night sky and moon.
    static constexpr struct { const char* label; float r, g, b; } kSkyColours[] = {
        {"Game's own", 0, 0, 0},      {"Sunset red", 1.2f, 0.25f, 0.15f}, {"Orange", 1.2f, 0.6f, 0.1f},
        {"Pink", 1.2f, 0.4f, 0.8f},   {"Purple", 0.7f, 0.25f, 1.2f},      {"Deep blue", 0.1f, 0.3f, 1.3f},
        {"Toxic green", 0.3f, 1.2f, 0.2f}, {"Gold", 1.2f, 0.95f, 0.3f},   {"Grey", 0.5f, 0.5f, 0.5f},
        {"Black", 0.0f, 0.0f, 0.0f}};
    void AddSkyRow() {
        std::vector<std::string> names;
        for (const auto& s : kSkyColours) names.emplace_back(s.label);
        ChoiceList(Category::Weather, "weather.skycolour", "Sky colour", {"VI_SKY_COLOR"}, names, [this](Ctx&, Feature& f) {
            if (f.i < 0 || f.i >= static_cast<int>(std::size(kSkyColours))) return;
            const auto& s = kSkyColours[f.i];
            const std::int32_t r = shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_SKY_COLOR"), f.i ? 1 : 0, s.r, s.g, s.b);
            char b[80];
            std::snprintf(b, sizeof(b), "trainer: sky colour %s -> %d", s.label, static_cast<int>(r));
            Log(b);
            if (r < 0) Notify("Sky colour is not available (shvi.log says why).");
        });
    }
    void AddBlipRows() {
        using C = Category;
        AddSkyRow();
        // Map blips were taken out on 2026-12-08: the game crashed with them on.
        // The rainbomizer rows were taken out on 2026-12-08 at the user's request (the core keeps VI_RAINBOMIZER).
    }
    void AddBetaRows09() {
        using C = Category;
        // ---- First person (Kerosene: the game's own first-person view, through its camera component)
        Toggle(C::Player, "player.firstperson", "First person view", {"VI_FIRST_PERSON"}, Hold::Frame, [this](Ctx& c, Feature& f) {
            const bool want = f.on && (!c.inVehicle || Find("player.firstpersonveh")->on);
            const std::int32_t r = shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_FIRST_PERSON"), want ? 1 : 0);
            if (!f.on && r == 3) f.pendingOff = true;  // still switching back: asked again
            if (r != fpLast_) {
                fpLast_ = r;
                char b[80];
                std::snprintf(b, sizeof(b), "trainer: first person -> %d", static_cast<int>(r));
                Log(b);
                if (r < 0 && f.on) { f.on = false; Notify("First person is not available (shvi.log says why)."); }
            }
        });
        Toggle(C::Player, "player.firstpersonveh", "First person in vehicles too", {"VI_FIRST_PERSON"}, Hold::None, [](Ctx&, Feature&) {});
        // ---- Weather (Kerosene 0.9.2)
        {
            std::vector<std::string> names;
            static const char* const kGroups[] = {"", " (classic)", " (winter)", " (spring)", " (summer)", " (autumn)", " (mission)"};
            for (const WeatherType& w : kAllWeathers) names.push_back(std::string(w.label) + kGroups[w.group]);
            ChoiceList(C::Weather, "weather.every", "Weather", {"SET_WEATHER_TYPE"}, names, [this](Ctx&, Feature& f) {
                if (f.i < 0 || f.i >= static_cast<int>(std::size(kAllWeathers))) return;
                weatherWant_ = HashName32(kAllWeathers[f.i].id);
                SetWeatherNow(weatherWant_);
                if (tcHash_) A::SET_TRANSITION_TIMECYCLE_MODIFIER(static_cast<std::int32_t>(tcHash_), 0.5f);  // a change can drop it
            });
        }
        Toggle(C::Weather, "weather.keep", "Keep this weather (stop the cycle)", {"_SET_WEATHER_TYPE_FROZEN", "SET_WEATHER_TYPE",
               "GET_NEXT_WEATHER_TYPE_HASH_NAME"}, Hold::Interval, [this](Ctx&, Feature& f) {
            A::_SET_WEATHER_TYPE_FROZEN(f.on);
            if (f.on && weatherWant_ && A::GET_NEXT_WEATHER_TYPE_HASH_NAME() != weatherWant_) SetWeatherNow(weatherWant_);
        });
        ChoiceList(C::Weather, "weather.rainfx", "Rain", {"SET_TRANSITION_TIMECYCLE_MODIFIER", "GET_TIMECYCLE_MODIFIER_INDEX"},
                   {"Weather decides", "None", "Drizzle", "Light rain", "Rain", "Heavy rain"}, [this](Ctx&, Feature& f) {
            static const char* const kMods[] = {nullptr, "w_mod_precip_0", "w_mod_precip_100_drizzle", "w_mod_precip_40_rain",
                                                "w_mod_precip_100_rain", "w_mod_precip_100_heavyrain"};
            TimecycleClear();
            if (f.i > 0 && f.i < 6) TimecycleSet(kMods[f.i], 1.0f);
        });
        ChoiceList(C::Weather, "weather.windlevel", "Wind", {"SET_WIND_SPEED"}, {"Weather decides", "Calm", "Breeze", "Windy", "Strong", "Gale"},
                   [](Ctx&, Feature& f) {
            static const float kWind[] = {-1.0f, 0.0f, 3.0f, 6.0f, 9.0f, 12.0f};
            if (f.i >= 0 && f.i < 6) A::SET_WIND_SPEED(kWind[f.i]);
        });
        Action(C::Weather, "weather.lightning", "Lightning strike", {"FORCE_LIGHTNING_FLASH"}, [](Ctx&, Feature&) { A::FORCE_LIGHTNING_FLASH(); });
        ChoiceList(C::Weather, "weather.snow", "Snow", {"VI_SNOW_LEVEL", "SET_WEATHER_TYPE", "SET_TRANSITION_TIMECYCLE_MODIFIER"},
                   {"Off", "Flurries", "Light", "Medium", "Heavy", "Blizzard"}, [this](Ctx&, Feature& f) {
            struct Level { const char* weather; float hail, level, wind; };
            static const Level kLevels[] = {{nullptr, 0, -1, -1}, {"am_drizzle", 0.6f, 0.4f, -1}, {"am_drizzle", 1, 0.6f, -1},
                                            {"am_rain", 1, 0.8f, -1}, {"am_heavyrain", 1, 1, -1}, {"am_heavyrain", 1, 1, 12}};
            if (f.i <= 0 || f.i > 5) {
                shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_SNOW_LEVEL"), -1.0f);
                TimecycleClear();
                if (snowOn_) { A::SET_WIND_SPEED(-1.0f); A::CLEAR_WEATHER_TYPE_PERSIST(); }
                snowOn_ = 0;
                return;
            }
            const Level& l = kLevels[f.i];
            SetWeatherNow(HashName32(l.weather));
            TimecycleClear();
            TimecycleSet("w_mod_misc_hail", l.hail);  // the game's hail drops: white falling pellets
            const std::int32_t r = shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_SNOW_LEVEL"), l.level);
            A::SET_WIND_SPEED(l.wind);
            snowOn_ = f.i;
            char b[80];
            std::snprintf(b, sizeof(b), "trainer: snow %d: level %.1f -> %d", f.i, l.level, static_cast<int>(r));
            Log(b);
        });
        Action(C::Weather, "weather.normal", "Back to normal weather", {"CLEAR_WEATHER_TYPE_PERSIST", "CLEAR_OVERRIDE_WEATHER"},
               [this](Ctx&, Feature&) {
            if (Feature* k = Find("weather.keep"); k && k->on) { k->on = false; A::_SET_WEATHER_TYPE_FROZEN(false); }
            TimecycleClear();
            shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_SNOW_LEVEL"), -1.0f);
            A::SET_WIND_SPEED(-1.0f);
            A::CLEAR_OVERRIDE_WEATHER();
            A::CLEAR_WEATHER_TYPE_PERSIST();
            weatherWant_ = 0;
            snowOn_ = 0;
        });
        // ---- Police and service versions (Kerosene 0.9.2: the plain model with one of its police presets)
        {
            std::vector<std::string> names;
            for (const PoliceCar& p : kPoliceCars) names.push_back(p.name);
            // Pick first, then spawn (changing the pick spawned a car each time, 2026-12-08).
            ChoiceList(C::Vehicle, "veh.policever", "Police / service version", {"_APPLY_VEHICLE_PRESET_BY_HASH"}, names, [](Ctx&, Feature&) {});
            Action(C::Vehicle, "veh.policespawn", "Spawn it", {"_APPLY_VEHICLE_PRESET_BY_HASH"},
                   [this](Ctx&, Feature&) { SpawnPoliceVersion(Find("veh.policever")->i); });
        }
        Action(C::Vehicle, "veh.nextpreset", "Next factory version of this car", {"_GET_POSSIBLE_PRESETS_FOR_VEHICLE", "_APPLY_VEHICLE_PRESET_BY_HASH"},
               [this](Ctx& c, Feature&) {
            if (!c.inVehicle) { Notify("Get in a car first."); return; }
            alignas(16) std::uint64_t buf[8] = {};
            A::_GET_POSSIBLE_PRESETS_FOR_VEHICLE(c.veh, shvi_p2u(buf));
            std::uint64_t head[3] = {};
            std::vector<std::uint32_t> presets;
            if (buf[0] && guarded::Copy(head, static_cast<std::uintptr_t>(buf[0]), sizeof(head)) && head[2] > 0 && head[2] <= 64) {
                presets.resize(static_cast<std::size_t>(head[2]));
                if (!guarded::Copy(presets.data(), static_cast<std::uintptr_t>(buf[0] + 0x28), presets.size() * 4)) presets.clear();
            }
            presets.erase(std::remove(presets.begin(), presets.end(), 0u), presets.end());
            if (presets.empty()) { Notify("This car has no other factory version."); return; }
            static int next = 0;
            const std::uint32_t pick = presets[static_cast<std::size_t>(next++) % presets.size()];
            A::_APPLY_VEHICLE_PRESET_BY_HASH(c.veh, static_cast<std::int32_t>(pick));
            {
                char b[160];
                std::snprintf(b, sizeof(b), "trainer: factory version: %zu preset(s) for this kit, 0x%08X applied", presets.size(), pick);
                Log(b);
            }
            Notify("Version " + std::to_string((next - 1) % static_cast<int>(presets.size()) + 1) + " of " + std::to_string(presets.size()) + ".");
        });
        // ---- Clothes in place (Kerosene 0.9.2: the game's own MetaPed removal and dressing, no respawn)
        Action(C::Appearance, "player.undressplace", "Undress where you stand", {"VI_METAPED_LIST", "VI_METAPED_REMOVE"},
               [this](Ctx& c, Feature&) { UndressInPlace(c.ped, false); });
        Toggle(C::Appearance, "player.stayundressed", "Stay undressed", {"VI_METAPED_LIST", "VI_METAPED_REMOVE"}, Hold::Interval,
               [this](Ctx& c, Feature& f) { if (f.on) UndressInPlace(c.ped, true); });
        Action(C::Appearance, "player.clothesback", "Put clothes back", {"VI_METAPED_DRESS"}, [this](Ctx& c, Feature&) {
            if (Feature* s = Find("player.stayundressed"); s && s->on) s->on = false;
            const std::int32_t r = shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_METAPED_DRESS"), c.ped.lo, c.ped.hi, 0ull, 0);
            char b[64];
            std::snprintf(b, sizeof(b), "trainer: clothes back -> %d", static_cast<int>(r));
            Log(b);
            if (r <= 0) Notify("The game didn't dress the character again.");
        });
        // ---- Menyoo DX12's list, our own code
        Toggle(C::Player, "player.superpunch", "Super punch", {"HAS_ENTITY_BEEN_DAMAGED_BY_ENTITY", "APPLY_FORCE_TO_ENTITY",
               "CLEAR_ENTITY_LAST_DAMAGE_ENTITY", "IS_PED_SHOOTING", "GET_ENTITY_COORDS"}, Hold::Frame, [this](Ctx& c, Feature& f) {
            if (!f.on || c.inVehicle || (frame_ % 3) != 0 || A::IS_PED_SHOOTING(c.ped)) return;
            const Vec3 me = A::GET_ENTITY_COORDS(c.ped, true);
            for (const Ref& p : Nearby(c, SHVI_ENTITY_PED, 4.0f, true)) {
                if (!A::HAS_ENTITY_BEEN_DAMAGED_BY_ENTITY(p, c.ped, true, false)) continue;
                const Vec3 at = A::GET_ENTITY_COORDS(p, true);
                float dx = at.x - me.x, dy = at.y - me.y;
                const float len = std::sqrt(dx * dx + dy * dy);
                if (len > 0.01f) { dx /= len; dy /= len; }
                A::APPLY_FORCE_TO_ENTITY(p, 1, V(dx * 45.0f, dy * 45.0f, 14.0f), V(0, 0, 0), 0, false, true, true, false, true);
                A::CLEAR_ENTITY_LAST_DAMAGE_ENTITY(p);
            }
        });
        Action(C::Player, "player.sixstars", "Six-star wanted level", {"SET_MAX_WANTED_LEVEL", "VI_RAISE_PLAYER_WANTED_LEVEL"},
               [](Ctx& c, Feature&) {
            A::SET_MAX_WANTED_LEVEL(6);
            A::VI_RAISE_PLAYER_WANTED_LEVEL(c.ped, 6);
        });
        // ---- Clear the area but spare story missions (Kerosene 0.9.0: population type 7 is a mission's own)
        Action(C::World, "world.clearspare", "Clear area (spares story missions)", {"GET_ENTITY_POPULATION_TYPE", "DELETE_PED",
               "DELETE_VEHICLE", "DELETE_ENTITY", "SET_ENTITY_AS_MISSION_ENTITY", "GET_PED_IN_VEHICLE_SEAT"}, [this](Ctx& c, Feature&) {
            const float r = Find("world.radius") ? Find("world.radius")->f : 50.0f;
            const Ref last = exists_("GET_PLAYERS_LAST_VEHICLE") ? A::GET_PLAYERS_LAST_VEHICLE() : Ref{};
            auto mission = [](const Ref& e) { return A::GET_ENTITY_POPULATION_TYPE(e) == 7u; };
            auto remove = [](Ref e, bool ped) {
                A::SET_ENTITY_AS_MISSION_ENTITY(e, true, true);
                Ref held = e;
                if (ped) A::DELETE_PED(shvi_p2u(&held)); else A::DELETE_VEHICLE(shvi_p2u(&held));
                if (A::DOES_ENTITY_EXIST(e)) { held = e; A::DELETE_ENTITY(shvi_p2u(&held)); }
                return !A::DOES_ENTITY_EXIST(e);
            };
            int peds = 0, vehs = 0, kept = 0;
            std::vector<Ref> keptVehs;
            for (const Ref& v : Nearby(c, SHVI_ENTITY_VEHICLE, r, true)) {
                bool keep = Same(v, last) || mission(v);
                for (int seat = -1; seat < 3 && !keep; ++seat) {
                    const Ref occ = A::GET_PED_IN_VEHICLE_SEAT(v, seat);
                    keep = Valid(occ) && (Same(occ, c.ped) || mission(occ));
                }
                if (keep) { keptVehs.push_back(v); ++kept; continue; }
                for (int seat = -1; seat < 3; ++seat)
                    if (Ref occ = A::GET_PED_IN_VEHICLE_SEAT(v, seat); Valid(occ) && !Same(occ, c.ped)) remove(occ, true);
                vehs += remove(v, false) ? 1 : 0;
            }
            for (const Ref& p : Nearby(c, SHVI_ENTITY_PED, r, true)) {
                if (!A::DOES_ENTITY_EXIST(p)) continue;
                if (mission(p)) { ++kept; continue; }
                peds += remove(p, true) ? 1 : 0;
            }
            char b[128];
            std::snprintf(b, sizeof(b), "trainer: clear %.0f m: %d people and %d vehicles removed, %d kept (yours or a mission's)", r, peds,
                          vehs, kept);
            Log(b);
            Notify(std::to_string(peds) + " people and " + std::to_string(vehs) + " vehicles removed, " + std::to_string(kept) + " kept.");
        });
    }
    void AddFroRows06() {
        using C = Category;
        namespace AV = shvi::nativedb::VEHICLE;
        namespace AG = shvi::nativedb::GRAPHICS;
        const Ref none{};
        // Player > Emotes.
        Action(C::Player, "player.handsup", "Hands up (15 s)", {"TASK_HANDS_UP"},
               [none](Ctx& c, Feature&) { A::TASK_HANDS_UP(c.ped, 15000, none, 0, 0); }).guess = true;
        Action(C::Player, "player.stopemote", "Stop the emote", {"CLEAR_PED_TASKS"},
               [](Ctx& c, Feature&) { A::CLEAR_PED_TASKS(c.ped, true, true); }).guess = true;
        Action(C::Player, "player.cower", "Cower (10 s)", {"TASK_COWER"},
               [none](Ctx& c, Feature&) { A::TASK_COWER(c.ped, 10000, none, 0); }).guess = true;
        Action(C::Player, "player.scenario", "Use the nearest scenario (sit, lean...)", {"TASK_USE_NEAREST_SCENARIO_TO_COORD", "GET_ENTITY_COORDS"},
               [](Ctx& c, Feature&) {
                   A::TASK_USE_NEAREST_SCENARIO_TO_COORD(c.ped, A::GET_ENTITY_COORDS(c.ped, true), 35.0f, -1, true, false, false, false);
               }).guess = true;
        // Player > Fun.
        Action(C::Player, "player.skydive", "Skydive (180 m up)", {"SET_ENTITY_COORDS", "SET_ENTITY_VELOCITY", "GET_ENTITY_COORDS",
                                                                   "GET_ENTITY_FORWARD_VECTOR"},
               [](Ctx& c, Feature&) {
                   const Vec3 p = A::GET_ENTITY_COORDS(c.ped, true);
                   const Vec3 f = FlatForward(c.ped);
                   A::SET_ENTITY_COORDS(c.ped, V(p.x, p.y, p.z + 180.0f), false, false, false, false, -1.0f);
                   A::SET_ENTITY_VELOCITY(c.ped, V(f.x * 14.0f, f.y * 14.0f, -3.5f));
               }).guess = true;
        Action(C::Player, "player.shockwave", "Shockwave (push everything away)", {"SET_ENTITY_VELOCITY", "GET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) { PushAway(c, 44.0f, 26.0f, 26.0f * 0.45f, 16); }).guess = true;
        Toggle(C::Player, "player.forcefield", "Force field", {"SET_ENTITY_VELOCITY", "GET_ENTITY_COORDS"}, Hold::Frame,
               [this](Ctx& c, Feature& f) {
                   if (f.on && frame_ % 3 == 0) PushAway(c, 11.0f, 24.0f, 9.5f, 8);
               }).guess = true;
        Toggle(C::Vehicle, "veh.nokeys", "No key needed (immobilizers off)", {"_0x40522ACF0F6C96B9"}, Hold::Interval,
               [](Ctx&, Feature& f) { AV::_0x40522ACF0F6C96B9(f.on); }).guess = true;
        Toggle(C::Vehicle, "veh.nofuel", "Uses no fuel", {"_0x20040CD6E8318D64", "DOES_ENTITY_EXIST"}, Hold::Interval, [this](Ctx& c, Feature& f) {
            if (!f.on) {  // back to rate 1.0 (assumed normal: the game's own rate is not read) on every car it touched
                for (const Ref& v : noFuelCars_)
                    if (A::DOES_ENTITY_EXIST(v)) AU::_0x20040CD6E8318D64(v, 1.0f);
                noFuelCars_.clear();
                return;
            }
            if (!c.inVehicle) return;
            AU::_0x20040CD6E8318D64(c.veh, 0.0f);
            if (std::none_of(noFuelCars_.begin(), noFuelCars_.end(), [&](const Ref& v) { return Same(v, c.veh); })) noFuelCars_.push_back(c.veh);
        }).guess = true;
        // Vehicle > Stunts (Menyoo's VehicleHopNow and VehicleStunt kinds 0, 2, 3).
        Action(C::Vehicle, "veh.hop", "Hop", {"SET_ENTITY_VELOCITY", "GET_ENTITY_FORWARD_VECTOR"},
               [this](Ctx& c, Feature&) { VehicleKick(c, 6.0f, 0.0f, 10.5f); }).guess = true;
        Action(C::Vehicle, "veh.dash", "Dash forward", {"SET_ENTITY_VELOCITY", "GET_ENTITY_FORWARD_VECTOR"},
               [this](Ctx& c, Feature&) { VehicleKick(c, 36.0f, 0.0f, 1.5f); }).guess = true;
        Action(C::Vehicle, "veh.bigjump", "Big jump", {"SET_ENTITY_VELOCITY", "GET_ENTITY_FORWARD_VECTOR"},
               [this](Ctx& c, Feature&) { VehicleKick(c, 10.0f, 0.0f, 22.0f); }).guess = true;
        Action(C::Vehicle, "veh.sidejump", "Side jump", {"SET_ENTITY_VELOCITY", "GET_ENTITY_FORWARD_VECTOR"},
               [this](Ctx& c, Feature&) { VehicleKick(c, 10.0f, 18.0f, 12.0f); }).guess = true;
        // Vehicle > Autopilot (Menyoo's AutoPilot*). To the waypoint: TASK_VEHICLE_MISSION_COORS_TARGET, mission 4 (go to;
        // TASK_VEHICLE_MISSION, which Menyoo's "drive to coord" is, takes a target entity and skips mission 4, so with a
        // position it gives no task). Around: the wander task behind _TASK_VEHICLE_DRIVE_TO_POINT_2 (driver, vehicle,
        // speed, 0.0, style); the table's types are wrong for it, so the cells are passed as Menyoo passes them. Style
        // 786603 is Menyoo's default.
        // v0.7.2: Kerosene 0.11.0's Auto Drive (MIT; akarakalp's pull request #94) watches the drive: it stops on arrival
        // (the last stretch slowed), follows a moved waypoint, gives the wheel back on a driving key, the left stick or a
        // trigger, and ends when the player leaves the driver's seat. A car goes to the road node nearest the waypoint.
        // Speed in km/h and four driving styles (GTA V's flags, as Kerosene has them).
        Int(C::Vehicle, "veh.apspeed", "Auto drive speed (km/h)", {}, 90, 30, 200, 10, [this](Ctx&, Feature&) { AutoDriveRetask(); });
        ChoiceList(C::Vehicle, "veh.apstyle", "Auto drive style", {},
                   {"Calm (obeys traffic)", "Fast (avoids traffic)", "Aggressive (rushed)", "Off-road (shortest way)"},
                   [this](Ctx&, Feature&) { AutoDriveRetask(); });
        Action(C::Vehicle, "veh.apwaypoint", "Auto drive to the map waypoint",
               {"IS_WAYPOINT_ACTIVE", "_GET_WAYPOINT_COORDS", "GET_ENTITY_COORDS", "GET_PED_IN_VEHICLE_SEAT", "CLEAR_PED_TASKS",
                "GET_ENTITY_SPEED"},
               [this](Ctx& c, Feature&) { AutoDriveStart(c, false); });
        Action(C::Vehicle, "veh.apwander", "Auto drive: cruise around", {"_TASK_VEHICLE_DRIVE_TO_POINT_2", "GET_PED_IN_VEHICLE_SEAT", "CLEAR_PED_TASKS"},
               [this](Ctx& c, Feature&) { AutoDriveStart(c, true); });
        Toggle(C::Vehicle, "veh.speedo", "Speedometer", {"GET_ENTITY_SPEED"}, Hold::None, [](Ctx&, Feature&) {});
        ChoiceList(C::Vehicle, "veh.speedounit", "Speedometer unit", {}, {"km/h", "mph"}, [](Ctx&, Feature&) {});
        Action(C::Vehicle, "veh.apstop", "Auto drive: stop", {"CLEAR_PED_TASKS"},
               [this](Ctx& c, Feature&) {
                   if (autoDrive_.on) AutoDriveEnd("Auto drive stopped");
                   else A::CLEAR_PED_TASKS(c.ped, false, false);
               });
        // World > Nearby.
        Action(C::World, "world.restrain", "Handcuff the nearest pedestrian", {"SET_ENABLE_HANDCUFFS", "SET_ENABLE_BOUND_ANKLES",
                                                                               "FREEZE_ENTITY_POSITION", "TASK_HANDS_UP", "IS_PED_HUMAN",
                                                                               "IS_PED_DEAD_OR_DYING", "CLEAR_PED_TASKS"},
               [this](Ctx& c, Feature&) {
                   ReleaseRestrained();
                   const bool second = exists_("VI_GET_SECONDARY_PLAYER_PED");
                   const Ref other = second ? A::VI_GET_SECONDARY_PLAYER_PED() : Ref{};
                   Ref pick{};
                   for (const Ref& p : Nearby(c, SHVI_ENTITY_PED, 14.0f, true))
                       if (!Same(p, other) && A::IS_PED_HUMAN(p) && !A::IS_PED_DEAD_OR_DYING(p, true)) { pick = p; break; }
                   if (!Valid(pick)) { Notify("No living pedestrian within 14 m."); return; }
                   restrained_ = pick;
                   A::TASK_HANDS_UP(restrained_, 60000, c.ped, -1, 0);
                   A::SET_ENABLE_HANDCUFFS(restrained_, true, true);
                   A::SET_ENABLE_BOUND_ANKLES(restrained_, true);
                   A::FREEZE_ENTITY_POSITION(restrained_, true);
               }).guess = true;
        Action(C::World, "world.release", "Release the handcuffed pedestrian", {"SET_ENABLE_HANDCUFFS", "SET_ENABLE_BOUND_ANKLES",
                                                                                "FREEZE_ENTITY_POSITION", "CLEAR_PED_TASKS"},
               [this](Ctx&, Feature&) {
                   if (!Valid(restrained_)) { Notify("Nobody is handcuffed."); return; }
                   ReleaseRestrained();
               }).guess = true;
        Action(C::World, "world.surrender", "Nearby pedestrians surrender", {"TASK_HANDS_UP"}, [this](Ctx& c, Feature&) {
            int n = 0;
            for (const Ref& p : Nearby(c, SHVI_ENTITY_PED, Find("world.radius")->f, true))
                if (n++ < 16) A::TASK_HANDS_UP(p, 15000, c.ped, -1, 0);
        }).guess = true;
        Action(C::World, "world.launchpeds", "Launch nearby pedestrians", {"SET_ENTITY_VELOCITY"}, [this](Ctx& c, Feature&) {
            int n = 0;
            for (const Ref& p : Nearby(c, SHVI_ENTITY_PED, Find("world.radius")->f, true))
                if (n++ < 12) A::SET_ENTITY_VELOCITY(p, V(0.0f, 0.0f, 14.0f));
        }).guess = true;
        // World > Nearest person: one person at a time (the closest living one within 20 m).
        Action(C::World, "npc.freeze", "Freeze the nearest person", {"FREEZE_ENTITY_POSITION", "IS_PED_HUMAN", "IS_PED_DEAD_OR_DYING"},
               [this](Ctx& c, Feature&) {
                   const Ref p = NearestPerson(c);
                   if (!Valid(p)) return;
                   A::FREEZE_ENTITY_POSITION(p, true);
                   frozenPeople_.push_back(p);
               });
        Action(C::World, "npc.unfreeze", "Unfreeze frozen people", {"FREEZE_ENTITY_POSITION", "DOES_ENTITY_EXIST"}, [this](Ctx&, Feature&) {
            if (frozenPeople_.empty()) { Notify("Nobody is frozen."); return; }
            UnfreezePeople();
        });
        Action(C::World, "npc.attack", "Nearest person attacks you", {"TASK_COMBAT_PED", "SET_PED_KEEP_TASK", "IS_PED_HUMAN", "IS_PED_DEAD_OR_DYING"},
               [this](Ctx& c, Feature&) {
                   const Ref p = NearestPerson(c);
                   if (!Valid(p)) return;
                   A::TASK_COMBAT_PED(p, c.ped, 0, 16, 0, 0);
                   A::SET_PED_KEEP_TASK(p, true);
               }).guess = true;  // the last four arguments are taken from GTA V (0, 16); VI added two, passed 0
        Action(C::World, "npc.handsup", "Nearest person puts their hands up", {"TASK_HANDS_UP", "IS_PED_HUMAN", "IS_PED_DEAD_OR_DYING"},
               [this](Ctx& c, Feature&) {
                   const Ref p = NearestPerson(c);
                   if (Valid(p)) A::TASK_HANDS_UP(p, 20000, c.ped, -1, 0);
               }).guess = true;
        Action(C::World, "npc.kill", "Kill the nearest person", {"SET_ENTITY_HEALTH", "IS_PED_HUMAN", "IS_PED_DEAD_OR_DYING"},
               [this, none](Ctx& c, Feature&) {
                   const Ref p = NearestPerson(c);
                   if (Valid(p)) A::SET_ENTITY_HEALTH(p, 0, none, false, false);
               });
        Action(C::World, "npc.launch", "Launch the nearest person", {"SET_ENTITY_VELOCITY", "IS_PED_HUMAN", "IS_PED_DEAD_OR_DYING"},
               [this](Ctx& c, Feature&) {
                   const Ref p = NearestPerson(c);
                   if (Valid(p)) A::SET_ENTITY_VELOCITY(p, V(0.0f, 0.0f, 18.0f));
               }).guess = true;
        // Riot: each nearby person is told to fight the next one in the list (up to 16 people).
        Action(C::World, "world.riot", "Riot (nearby people fight each other)", {"TASK_COMBAT_PED", "SET_PED_KEEP_TASK", "IS_PED_HUMAN", "IS_PED_DEAD_OR_DYING"},
               [this](Ctx& c, Feature&) {
                   const Ref other = exists_("VI_GET_SECONDARY_PLAYER_PED") ? A::VI_GET_SECONDARY_PLAYER_PED() : Ref{};
                   std::vector<Ref> people;
                   for (const Ref& p : Nearby(c, SHVI_ENTITY_PED, Find("world.radius")->f, true))
                       if (people.size() < 16 && !Same(p, other) && A::IS_PED_HUMAN(p) && !A::IS_PED_DEAD_OR_DYING(p, true)) people.push_back(p);
                   if (people.size() < 2) { Notify("Not enough people nearby for a riot."); return; }
                   for (std::size_t i = 0; i < people.size(); ++i) {
                       A::TASK_COMBAT_PED(people[i], people[(i + 1) % people.size()], 0, 16, 0, 0);
                       A::SET_PED_KEEP_TASK(people[i], true);
                   }
                   Notify("Riot: " + std::to_string(people.size()) + " people fighting.");
               }).guess = true;
        // Freeze traffic: the vehicles around the player (not their own) are held in place while on; new ones
        // coming into the radius are caught each interval. Off lets every held vehicle go.
        Toggle(C::World, "world.freezetraffic", "Freeze traffic", {"FREEZE_ENTITY_POSITION", "DOES_ENTITY_EXIST", "GET_ENTITY_COORDS"},
               Hold::Interval, [this](Ctx& c, Feature& f) {
                   if (!f.on) { UnfreezeTraffic(); return; }
                   for (const Ref& v : Nearby(c, SHVI_ENTITY_VEHICLE, std::min(Find("world.radius")->f, 80.0f), true)) {
                       if (c.inVehicle && Same(v, c.veh)) continue;
                       // 2026-12-10: the vehicles the trainer spawns are left alone (frozen in the air where they appeared,
                       // they came out floating in the vehicle pictures)
                       if (std::any_of(spawned_.begin(), spawned_.end(), [&](const Ref& r) { return Same(r, v); })) continue;
                       bool known = false;
                       for (const Ref& k : frozenTraffic_) known = known || Same(k, v);
                       if (known || frozenTraffic_.size() >= 64) continue;
                       A::FREEZE_ENTITY_POSITION(v, true);
                       frozenTraffic_.push_back(v);
                   }
               });
        // World > Physics: Menyoo's orbital strike, five explosions stacked over a point 34 m ahead.
        Action(C::World, "world.orbital", "Orbital strike ahead (explosion type above)",
               {"ADD_EXPLOSION", "GET_ENTITY_COORDS", "GET_ENTITY_FORWARD_VECTOR"}, [this](Ctx& c, Feature&) {
                   const Vec3 f = FlatForward(c.ped);
                   const Vec3 p = A::GET_ENTITY_COORDS(c.ped, true);
                   for (float dz : {32.0f, 22.0f, 14.0f, 6.0f, 0.5f})
                       A::ADD_EXPLOSION(V(p.x + f.x * 34.0f, p.y + f.y * 34.0f, p.z + dz), Find("world.explosiontype")->i, 1.0f,
                                        true, false, 1.0f);
               }).guess = true;
        // World > Water.
        ChoiceList(C::World, "world.seastate", "Sea state", {"_0x077EC09603F21411"},
                   {"Game's own", "Calm", "Light", "Choppy", "Storm", "Hurricane"}, [](Ctx&, Feature& f) {
                       static const int kState[] = {-1, 0, 2, 5, 8, 12};
                       AU::_0x077EC09603F21411(kState[f.i < 0 || f.i > 5 ? 0 : f.i], false);
                   }).guess = true;
        // Misc > Vision.
        // Night and thermal vision were taken out for good on 2026-12-08 (neither the guessed natives nor the game's setters worked).
        // Spawn > Squad.
        ChoiceList(C::Spawn, "spawn.squadmodel", "Squad model", {}, {"A copy of you", "The last one you picked"}, [](Ctx&, Feature&) {});
        Toggle(C::Spawn, "spawn.squadinvincible", "Bodyguards cannot be killed", {"SET_ENTITY_INVINCIBLE", "DOES_ENTITY_EXIST"}, Hold::None,
               [this](Ctx&, Feature& f) {  // the bodyguards already there too
                   for (const Ref& g : guards_)
                       if (A::DOES_ENTITY_EXIST(g)) A::SET_ENTITY_INVINCIBLE(g, f.on);
               });
        const std::vector<const char*> squadNeeds{"SET_PED_RELATIONSHIP_GROUP_HASH", "SET_PED_AS_GROUP_MEMBER", "GET_PED_GROUP_INDEX",
                                                  "SET_ENTITY_INVINCIBLE", "TASK_COMBAT_PED", "GET_ENTITY_COORDS", "GET_ENTITY_FORWARD_VECTOR",
                                                  "GET_ENTITY_HEADING", "GET_ENTITY_MODEL", "IS_ENTITY_A_PED"};
        { Feature& f = Action(C::Spawn, "spawn.bodyguard", "Spawn a bodyguard", squadNeeds,
                              [this](Ctx& c, Feature&) { QueueSquad(c, Role::Bodyguard, 1); });
          f.scriptCall = true; f.guess = true; }
        // Squad orders, after Kerosene 0.10 (src/bodyguards.cpp, MIT): the person you aimed at in the last 20 s can be
        // recruited or attacked; the guards follow, hold, come to you, ride in your vehicle and keep up after a teleport.
        Action(C::Spawn, "squad.recruit", "Recruit the person you aimed at", {"IS_ENTITY_A_PED", "SET_PED_AS_GROUP_MEMBER"},
               [this](Ctx&, Feature&) {
                   const Ref t = AimedPed();
                   if (!Valid(t)) { Notify("Hold L2 on a person (or aim at them) first, then press this within 20 s"); return; }
                   if (std::any_of(guards_.begin(), guards_.end(), [&](const Ref& g) { return Same(g, t); })) {
                       Notify("That person is already your bodyguard");
                       return;
                   }
                   if (guards_.size() >= 8) { Notify("You already have 8 bodyguards"); return; }
                   A::CLEAR_PED_TASKS_IMMEDIATELY(t, false, false);
                   SetUpGuard(t);
                   guards_.push_back(t);
                   guardHold_ = false;
                   Notify("They work for you now");
               });
        Action(C::Spawn, "squad.attackaimed", "Bodyguards attack the person you aimed at", {"TASK_COMBAT_PED"}, [this](Ctx&, Feature&) {
            const Ref t = AimedPed();
            if (!Valid(t) || std::any_of(guards_.begin(), guards_.end(), [&](const Ref& g) { return Same(g, t); })) {
                Notify("Hold L2 on a person (or aim at them) first, then press this within 20 s");
                return;
            }
            int n = 0;
            for (const Ref& g : guards_)
                if (A::DOES_ENTITY_EXIST(g) && !A::IS_PED_DEAD_OR_DYING(g, true)) { A::TASK_COMBAT_PED(g, t, 0u, 16, 120000, 0); ++n; }
            Notify(n ? "Bodyguards attacking" : "You have no bodyguards");
        });
        // Kerosene 0.9 (MIT, src/bodyguards.cpp scanFoes, Defend You): anyone within 60 m fighting you, or who just hurt
        // you, is a foe; the squad fights them. Twice a second.
        Toggle(C::Spawn, "squad.defend", "Bodyguards defend you", {"IS_PED_IN_COMBAT", "HAS_ENTITY_BEEN_DAMAGED_BY_ENTITY", "TASK_COMBAT_PED"},
               Hold::Frame, [](Ctx&, Feature&) {})
            .tick = [this](Ctx& c, Feature&) {
                if (guards_.empty() || c.nowMs - defendAt_ < 500) return;
                defendAt_ = c.nowMs;
                for (const Ref& p : Nearby(c, SHVI_ENTITY_PED, 60.0f, false)) {
                    if (Same(p, c.ped) || std::any_of(guards_.begin(), guards_.end(), [&](const Ref& g) { return Same(g, p); })) continue;
                    if (A::IS_PED_DEAD_OR_DYING(p, true)) continue;
                    if (!A::IS_PED_IN_COMBAT(p, c.ped) && !A::HAS_ENTITY_BEEN_DAMAGED_BY_ENTITY(c.ped, p, true, false)) continue;
                    if (std::any_of(defendFoes_.begin(), defendFoes_.end(), [&](const Ref& f) { return Same(f, p); })) continue;
                    defendFoes_.push_back(p);
                    for (const Ref& g : guards_)
                        if (A::DOES_ENTITY_EXIST(g) && !A::IS_PED_DEAD_OR_DYING(g, true)) A::TASK_COMBAT_PED(g, p, 0u, 16, 120000, 0);
                    Log("trainer: bodyguards defend you from a ped fighting you");
                }
                defendFoes_.erase(std::remove_if(defendFoes_.begin(), defendFoes_.end(), [](const Ref& f) {
                    return !A::DOES_ENTITY_EXIST(f) || A::IS_PED_DEAD_OR_DYING(f, true);
                }), defendFoes_.end());
                if (exists_("CLEAR_ENTITY_LAST_DAMAGE_ENTITY")) A::CLEAR_ENTITY_LAST_DAMAGE_ENTITY(c.ped);  // the flag stays set otherwise
            };
        Action(C::Spawn, "squad.follow", "Bodyguards: follow me", {"SET_PED_AS_GROUP_MEMBER"}, [this](Ctx&, Feature&) {
            guardHold_ = false;
            for (const Ref& g : guards_) {
                if (!A::DOES_ENTITY_EXIST(g)) continue;
                A::CLEAR_PED_TASKS_IMMEDIATELY(g, false, false);
                SetUpGuard(g);  // back in the group: they follow and defend you
            }
            Notify(guards_.empty() ? "You have no bodyguards" : "Bodyguards follow you");
        });
        Action(C::Spawn, "squad.hold", "Bodyguards: hold this position", {"REMOVE_PED_FROM_GROUP", "TASK_GUARD_CURRENT_POSITION"},
               [this](Ctx&, Feature&) {
                   guardHold_ = true;
                   for (const Ref& g : guards_) {
                       if (!A::DOES_ENTITY_EXIST(g)) continue;
                       A::REMOVE_PED_FROM_GROUP(g);
                       A::TASK_GUARD_CURRENT_POSITION(g, 15.0f, 10.0f, true);
                   }
                   Notify(guards_.empty() ? "You have no bodyguards" : "Bodyguards hold this spot until you say follow me");
               });
        Action(C::Spawn, "squad.bring", "Bring my bodyguards to me", {"SET_ENTITY_COORDS", "GET_ENTITY_COORDS"}, [this](Ctx& c, Feature&) {
            int slot = 0;
            for (const Ref& g : guards_) {
                if (!A::DOES_ENTITY_EXIST(g) || A::IS_PED_IN_ANY_VEHICLE(g, false, false, true)) continue;
                A::SET_ENTITY_COORDS(g, GuardSlot(c, slot++), false, false, false, false, -1.0f);
            }
            Notify(slot ? "Bodyguards brought to you" : "You have no bodyguards on foot");
        });
        Toggle(C::Spawn, "squad.ride", "Bodyguards ride in your vehicle", {"TASK_ENTER_VEHICLE", "IS_VEHICLE_SEAT_FREE", "TASK_LEAVE_VEHICLE"},
               Hold::None, [](Ctx&, Feature&) {}).on = true;
        Toggle(C::Spawn, "squad.keepup", "Bodyguards keep up after a teleport", {"SET_ENTITY_COORDS", "GET_ENTITY_COORDS"}, Hold::None,
               [](Ctx&, Feature&) {}).on = true;
        { Feature& f = Action(C::Spawn, "spawn.attacker", "Spawn an attacker", squadNeeds,
                              [this](Ctx& c, Feature&) { QueueSquad(c, Role::Attacker, 1); });
          f.scriptCall = true; f.guess = true; }
        { Feature& f = Action(C::Spawn, "spawn.gangwar", "Gang war (3 bodyguards against 3 attackers)", squadNeeds,
                              [this](Ctx& c, Feature&) { QueueSquad(c, Role::Bodyguard, 3); QueueSquad(c, Role::Attacker, 3); });
          f.scriptCall = true; f.guess = true; }
        { Feature& f = Action(C::Spawn, "spawn.zombies", "Zombie horde (5)", squadNeeds,
                              [this](Ctx& c, Feature&) { QueueSquad(c, Role::Zombie, 5); });
          f.scriptCall = true; f.guess = true; }
        // Menyoo's wave survival: when every attacker is dead (or gone) and nothing is spawning, the next wave comes, two
        // more each time (Menyoo: 2 + 2 x wave, at most 18; here at most 8 at once, one ped at a time).
        { Feature& f = Toggle(C::Spawn, "spawn.waves", "Survival waves", {"IS_PED_DEAD_OR_DYING", "DOES_ENTITY_EXIST", "SET_PED_RELATIONSHIP_GROUP_HASH",
                                                                         "TASK_COMBAT_PED", "GET_ENTITY_COORDS", "GET_ENTITY_HEADING",
                                                                         "GET_ENTITY_FORWARD_VECTOR", "GET_ENTITY_MODEL", "IS_ENTITY_A_PED",
                                                                         "SET_ENTITY_INVINCIBLE"},
                              Hold::Interval, [this](Ctx& c, Feature& f) {
                                  if (!f.on) {  // only the waves' own peds still queued are dropped
                                      squadQueue_.erase(std::remove_if(squadQueue_.begin(), squadQueue_.end(),
                                                                       [](const SquadSpawn& s) { return s.wave; }),
                                                        squadQueue_.end());
                                      wave_ = 0;
                                      return;
                                  }
                                  if (squadSpawning_ || !squadQueue_.empty()) return;
                                  for (const Ref& a : attackers_)
                                      if (A::DOES_ENTITY_EXIST(a) && !A::IS_PED_DEAD_OR_DYING(a, true)) return;  // still fighting
                                  attackers_.clear();
                                  ++wave_;
                                  const int count = std::min(2 + 2 * wave_, 8);
                                  QueueSquad(c, Role::Attacker, count, true);
                                  char b[64];
                                  std::snprintf(b, sizeof(b), "Wave %d: %d attackers.", wave_, count);
                                  Notify(b);
                              });
          f.scriptCall = true; f.guess = true; }
        Action(C::Spawn, "spawn.guardsattack", "Bodyguards attack the attackers", {"TASK_COMBAT_PED", "DOES_ENTITY_EXIST"},
               [this](Ctx&, Feature&) {
                   int n = 0;
                   for (const Ref& g : guards_)
                       for (const Ref& a : attackers_)
                           if (A::DOES_ENTITY_EXIST(g) && A::DOES_ENTITY_EXIST(a)) { A::TASK_COMBAT_PED(g, a, 0u, 16, 120000, 0); ++n; break; }
                   char b[64];
                   std::snprintf(b, sizeof(b), "%d bodyguard(s) sent.", n);
                   Notify(b);
               }).guess = true;
        Action(C::Spawn, "spawn.cleansquad", "Delete the squad (bodyguards, attackers, zombies)", {"DELETE_PED", "SET_ENTITY_AS_MISSION_ENTITY",
                                                                                                     "DOES_ENTITY_EXIST"},
               [this](Ctx&, Feature&) {
                   squadQueue_.clear();
                   squadSpawning_ = false;  // a ped still being created is left as a plain pedestrian, no role
                   for (auto* list : {&guards_, &attackers_}) {
                       for (Ref p : *list)
                           if (A::DOES_ENTITY_EXIST(p)) {
                               A::SET_ENTITY_AS_MISSION_ENTITY(p, true, true);
                               A::DELETE_PED(shvi_p2u(&p));
                           }
                       list->clear();
                   }
                   Notify("Squad deleted.");
               });  // DELETE_PED as Clear area uses it
        // Let them go: out of your group, back to being people on the street.
        Action(C::Spawn, "squad.dismiss", "Dismiss my bodyguards (they walk away)", {"REMOVE_PED_FROM_GROUP", "SET_PED_AS_NO_LONGER_NEEDED"},
               [this](Ctx&, Feature&) {
                   if (guards_.empty()) { Notify("You have no bodyguards"); return; }
                   for (Ref g : guards_)
                       if (A::DOES_ENTITY_EXIST(g)) {
                           A::REMOVE_PED_FROM_GROUP(g);
                           if (exists_("SET_PED_KEEP_TASK")) A::SET_PED_KEEP_TASK(g, false);
                           A::SET_PED_AS_NO_LONGER_NEEDED(shvi_p2u(&g));
                       }
                   guards_.clear();
                   Notify("Bodyguards dismissed");
               });
        // Weapons for bodyguards: a weapon collection (the loadouts the game's scripts hand out), given to every
        // guard now and to each new one. Which collection holds which guns is not known yet: try them.
        {
            std::vector<std::string> opts{"Off (as they come)"};
            for (const HashName& h : kWeaponCollections)
                if (h.hash != 0x066532DDu) opts.emplace_back(h.name);
            ChoiceList(C::Spawn, "squad.arm", "Bodyguard weapons", {"_GIVE_WEAPON_COLLECTION_TO_PED"}, std::move(opts),
                       [this](Ctx&, Feature&) {
                           int n = 0;
                           for (const Ref& g : guards_)
                               if (A::DOES_ENTITY_EXIST(g) && !A::IS_PED_DEAD_OR_DYING(g, true)) { ArmGuard(g); ++n; }
                           if (n) Notify("Bodyguards get that loadout (it takes a few seconds)");
                       });
        }
        Int(C::Gym, "player.gymfat", "Gym: body weight level (1 to 5)", {"VI_STAT_SET_INT"}, 3, 1, 5, 1,
            [](Ctx&, Feature&) {});
        Int(C::Gym, "player.gymmuscle", "Gym: muscle level (1 to 5)", {"VI_STAT_SET_INT"}, 3, 1, 5, 1,
            [](Ctx&, Feature&) {});
        Int(C::Gym, "player.gymcardio", "Gym: cardio level (1 to 5)", {"VI_STAT_SET_INT"}, 3, 1, 5, 1,
            [](Ctx&, Feature&) {});
        Int(C::Gym, "player.gymfocus", "Gym: focus level (1 to 5)", {"VI_STAT_SET_INT"}, 3, 1, 5, 1,
            [](Ctx&, Feature&) {});
        Action(C::Gym, "player.gymread", "Read the gym levels", {"VI_STAT_GET_INT", "VI_GET_PLAYER_CHARACTER_HASH", "GET_PLAYER_INDEX"},
               [this](Ctx&, Feature&) { ReadGym(); }).guess = true;
        Action(C::Gym, "player.gymapply", "Apply gym levels (changes the save)", {"VI_STAT_SET_INT", "VI_GET_PLAYER_CHARACTER_HASH",
                                                                                     "GET_PLAYER_INDEX"},
               [this](Ctx&, Feature&) { ApplyGym(); }).guess = true;
        // Player > Wardrobe and Tattoos (Menyoo's EquipMetaPedItem and RemoveAllTattoos): its catalogues, by slot or zone,
        // for the character played. Fitted through the core's MetaPed item functions; tattoos stack.
        ChoiceList(C::Appearance, "player.wardslot", "Wardrobe slot", {"VI_PED_EQUIP_METAPED_ITEM"}, Groups(kMenyooWardrobe),
                   [this](Ctx&, Feature&) { ListItems(kMenyooWardrobe, "player.wardslot", "player.warditem", wardIndex_); });
        ChoiceList(C::Appearance, "player.warditem", "Item", {"VI_PED_EQUIP_METAPED_ITEM"}, {"(none)"}, [](Ctx&, Feature&) {});
        Action(C::Appearance, "player.wardlist", "List this slot's items for the character played", {"VI_PED_EQUIP_METAPED_ITEM"},
               [this](Ctx&, Feature&) { ListItems(kMenyooWardrobe, "player.wardslot", "player.warditem", wardIndex_); }).guess = true;
        Action(C::Appearance, "player.wardwear", "Wear this item", {"VI_PED_EQUIP_METAPED_ITEM"}, [this](Ctx&, Feature&) {
            const int i = Find("player.warditem")->i;
            if (i < 0 || i >= static_cast<int>(wardIndex_.size())) { Notify("List the items first."); return; }
            // Fitted alone (not stacked) it replaced the whole look: only the beard was left (seen in game 2026-12-08).
            const MenyooItem& it = kMenyooWardrobe[wardIndex_[static_cast<std::size_t>(i)]];
            if (!WearFromWardrobe(it.item)) WearItem(it, true, "Item on.");
        }).guess = true;
        ChoiceList(C::Appearance, "player.tatzone", "Tattoo zone", {"VI_PED_EQUIP_METAPED_ITEM"}, Groups(kMenyooTattoos),
                   [this](Ctx&, Feature&) { ListItems(kMenyooTattoos, "player.tatzone", "player.tattoo", tatIndex_); });
        ChoiceList(C::Appearance, "player.tattoo", "Tattoo", {"VI_PED_EQUIP_METAPED_ITEM"}, {"(none)"}, [](Ctx&, Feature&) {});
        Action(C::Appearance, "player.tatlist", "List this zone's tattoos", {"VI_PED_EQUIP_METAPED_ITEM"},
               [this](Ctx&, Feature&) { ListItems(kMenyooTattoos, "player.tatzone", "player.tattoo", tatIndex_); }).guess = true;
        Action(C::Appearance, "player.tatadd", "Add this tattoo", {"VI_PED_EQUIP_METAPED_ITEM"}, [this](Ctx&, Feature&) {
            const int i = Find("player.tattoo")->i;
            if (i < 0 || i >= static_cast<int>(tatIndex_.size())) { Notify("List the tattoos first."); return; }
            WearItem(kMenyooTattoos[tatIndex_[static_cast<std::size_t>(i)]], true, "Tattoo on.");
        }).guess = true;
        Action(C::Appearance, "player.tatremove", "Remove all tattoos", {"VI_PED_REMOVE_CATEGORIES"}, [this](Ctx& c, Feature&) {
            std::vector<std::uint32_t> cats;
            for (const MenyooItem& it : kMenyooTattoos)
                if (std::find(cats.begin(), cats.end(), it.category) == cats.end()) cats.push_back(it.category);
            const auto r = shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_PED_REMOVE_CATEGORIES"), c.ped.lo, c.ped.hi, cats.data(),
                                                      static_cast<std::int32_t>(cats.size()), 1);
            Notify(r == 1 ? "Tattoos removed." : "Tattoos: not available here.");
        }).guess = true;
        // Player > Bags: Menyoo's 3D bags (backpacks and duffel bags), fitted like the wardrobe's items. Removed with every
        // bag category in one call (3D bags 0x36F78B53, backpacks 0xA0D27180, duffel bags 0x9EE0C21A: which one a 3D bag
        // sits in is not known; removing a category not worn does nothing), with Menyoo's reason for bags (1). The man's
        // bags fit Jason and the woman's Lucia: the core refuses an item the model does not know.
        {
            std::vector<std::string> bags;
            for (const MenyooItem& it : kMenyooBags) bags.emplace_back(it.name);
            ChoiceList(C::Appearance, "player.bag", "Bag", {"VI_PED_EQUIP_METAPED_ITEM"}, bags, [](Ctx&, Feature&) {});
        }
        Action(C::Appearance, "player.bagwear", "Wear this bag", {"VI_PED_EQUIP_METAPED_ITEM"}, [this](Ctx&, Feature&) {
            const int i = Find("player.bag")->i;
            if (i >= 0 && i < static_cast<int>(std::size(kMenyooBags))) WearItem(kMenyooBags[i], false, "Bag on.");
        }).guess = true;
        Action(C::Appearance, "player.bagremove", "Take the bags off", {"VI_PED_REMOVE_CATEGORIES"}, [this](Ctx& c, Feature&) {
            static const std::uint32_t kBagCategories[3] = {0x36F78B53u, 0xA0D27180u, 0x9EE0C21Au};
            // A bag still loading would be fitted after this: dropped from the queue first. The item polled next starts
            // its own count, and the queue's last message is its new last item's, not "Bag on." (a load error set after
            // the bag was queued is kept, and said now when the queue is left empty; as for any item, a later push
            // replaces an earlier error).
            const auto isBag = [](const QueuedItem& q) {
                return std::any_of(std::begin(kMenyooBags), std::end(kMenyooBags), [&](const MenyooItem& b) { return b.item == q.item; });
            };
            const bool frontDropped = !itemQueue_.empty() && isBag(itemQueue_.front());
            const bool backDropped = !itemQueue_.empty() && isBag(itemQueue_.back());
            const std::string droppedDone = backDropped ? itemQueue_.back().done : "";
            itemQueue_.erase(std::remove_if(itemQueue_.begin(), itemQueue_.end(), isBag), itemQueue_.end());
            if (frontDropped) itemWait_ = 0;
            std::string held;  // an error the emptied queue would never say
            if (backDropped && itemQueueDone_ == droppedDone) {
                if (!itemQueue_.empty()) itemQueueDone_ = itemQueue_.back().done;
            } else if (backDropped && itemQueue_.empty()) {
                held = itemQueueDone_;
            }
            const auto r = shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_PED_REMOVE_CATEGORIES"), c.ped.lo, c.ped.hi, kBagCategories, 3, 1);
            const std::string said = r == 1 ? "Bags taken off (any that were worn)." : "Bags: not available here.";
            Notify(held.empty() ? said : said + " " + held);
        }).guess = true;
        // The old "Lock criminal record" (Menyoo's SetTemperamentLock) wrote state 3 on the record, which in this build is
        // the Irredeemable level (Kerosene's research), not a lock: it did not keep the level (2026-12-10). Replaced by
        // "Lock the criminal profiles" below, which puts the chosen levels back.
        // Player > Criminal profile (experimental, 2026-12-10): the pause menu's Criminal Profile, kept apart for Jason and
        // Lucia. The game calls it "temperament". From Kerosene's research (MIT, github.com/ACDevkit/Kerosene,
        // research/temperament, checked there in game 1.0.2.1): a score in -100 .. +10 per character key
        // (_0xDBC5FD94E329B1B7 reads it, _0x4FA3A918D3A62600 writes it); the level follows from the score
        // (_0x6FD083FFCF8D1155: 7 Professional above -11, 5 Hardened above -41, 4 Violent above -71, 2 Psycho); state 3 on
        // the entry is Irredeemable, the level that never goes back by itself (_0x8E7E5529D775CC9F reads it,
        // _0xB99BA0E3611EFFBB writes it). Each level is set from the middle of its band.
        for (const attributes::Character* who : {&attributes::kJason, &attributes::kLucia}) {
            const bool jason = who == &attributes::kJason;
            Feature& f = ChoiceList(C::Player, jason ? "player.profilejason" : "player.profilelucia",
                                    jason ? "Jason's criminal profile" : "Lucia's criminal profile",
                                    {"_0x4FA3A918D3A62600", "_0xB99BA0E3611EFFBB", "_0x6FD083FFCF8D1155", "_0x8E7E5529D775CC9F"},
                                    {"Professional", "Hardened", "Violent", "Psycho", "Irredeemable"},
                                    [this, who, jason](Ctx&, Feature& f) {
                                        SetProfile(*who, f.i);
                                        (jason ? settings.profileJason : settings.profileLucia) = f.i;
                                        SaveSettings();
                                    });
            f.alwaysShown = true;
        }
        // The game moves the score again as you play (and the save keeps its own): locked, the chosen levels are put
        // back every few seconds, quietly, and the lock is on again at the next start.
        Toggle(C::Player, "player.profilelock", "Lock the criminal profiles", {"_0x4FA3A918D3A62600", "_0xB99BA0E3611EFFBB",
                                                                               "_0x6FD083FFCF8D1155", "_0x8E7E5529D775CC9F"},
               Hold::Interval, [this](Ctx&, Feature& f) {
                   if (settings.profileLock != f.on) {
                       settings.profileLock = f.on;
                       // switched on with no level chosen yet: the levels the game shows now are the ones kept
                       if (f.on && settings.profileJason < 0) settings.profileJason = ProfileLevel(attributes::kJason);
                       if (f.on && settings.profileLucia < 0) settings.profileLucia = ProfileLevel(attributes::kLucia);
                       SaveSettings();
                   }
                   if (!f.on) return;
                   for (const attributes::Character* who : {&attributes::kJason, &attributes::kLucia}) {
                       const int want = who == &attributes::kJason ? settings.profileJason : settings.profileLucia;
                       if (want >= 0 && ProfileLevel(*who) != want) SetProfile(*who, want, true);
                   }
               }).alwaysShown = true;
        Action(C::Player, "player.profileread", "Show the criminal profiles", {"_0x6FD083FFCF8D1155", "_0x8E7E5529D775CC9F", "_0xDBC5FD94E329B1B7"},
               [this](Ctx&, Feature&) { ReadProfiles(true); }).alwaysShown = true;
        ChoiceList(C::Weapons, "weapon.fungun", "Fun gun", {"IS_PED_SHOOTING", "GET_ENTITY_PLAYER_IS_FREE_AIMING_AT", "GET_PLAYER_INDEX",
                                                            "IS_PLAYER_FREE_AIMING", "GET_GAMEPLAY_CAM_ROT", "SET_ENTITY_VELOCITY",
                                                            "SET_ENTITY_COORDS", "FREEZE_ENTITY_POSITION", "DELETE_PED", "DELETE_VEHICLE",
                                                            "DELETE_OBJECT", "SET_ENTITY_AS_MISSION_ENTITY", "IS_ENTITY_A_PED",
                                                            "IS_ENTITY_A_VEHICLE", "DOES_ENTITY_EXIST", "GET_ENTITY_COORDS"},
                   {"Off", "Delete what you shoot", "Freeze what you shoot", "Slingshot what you shoot", "Teleport to what you shoot",
                    "Gravity gun (aim to grab, shoot to throw)"},
                   [this](Ctx&, Feature&) { gravityHeld_ = Ref{}; }).guess = true;
        // World > Water: Menyoo's sea level (every water quad moved; 0 puts them back).
        Float(C::World, "world.sealevel", "Sea level (m, 0 normal)", {"VI_WATER_SET_LEVEL"}, 0.0f, -50.0f, 120.0f, 2.0f, [](Ctx&, Feature&) {});
        Action(C::World, "world.applysealevel", "Apply sea level", {"VI_WATER_SET_LEVEL"}, [this](Ctx&, Feature&) {
            const float v = Find("world.sealevel")->f;
            const auto r = shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_WATER_SET_LEVEL"), v);
            char b[80];
            if (r == 1) std::snprintf(b, sizeof(b), v == 0.0f ? "Sea level back to normal." : "Sea level moved by %.0f m.", static_cast<double>(v));
            else std::snprintf(b, sizeof(b), "Sea level: not available here (%d).", static_cast<int>(r));
            Notify(b);
        }).guess = true;
        // Vehicle > Lights and gravity (core: the vehicle's engine component).
        const auto engineSet = shvi::sdk::EngineHash("VI_VEHICLE_ENGINE_SET");
        Toggle(C::Vehicle, "veh.siren", "Siren (any vehicle)", {"VI_VEHICLE_ENGINE_SET", "DOES_ENTITY_EXIST"}, Hold::None,
               [this, engineSet](Ctx& c, Feature& f) {
                   if (!f.on) {  // off on every car it was switched on in
                       for (const Ref& v : sirenCars_)
                           if (A::DOES_ENTITY_EXIST(v)) shvi::invoke<std::int32_t>(engineSet, v.lo, v.hi, 0, 0.0f);
                       sirenCars_.clear();
                       return;
                   }
                   if (!c.inVehicle) { Notify("Get in a vehicle first."); return; }
                   shvi::invoke<std::int32_t>(engineSet, c.veh.lo, c.veh.hi, 0, 1.0f);
                   Remember(sirenCars_, c.veh);
               }).guess = true;
        Float(C::Tuning, "veh.lightmult", "Lights brightness", {"VI_VEHICLE_ENGINE_SET"}, 1.0f, 0.5f, 10.0f, 0.5f, [](Ctx&, Feature&) {});
        Action(C::Tuning, "veh.applylight", "Apply lights brightness", {"VI_VEHICLE_ENGINE_SET"}, [this, engineSet](Ctx& c, Feature&) {
            if (!c.inVehicle) { Notify("Get in a vehicle first."); return; }
            shvi::invoke<std::int32_t>(engineSet, c.veh.lo, c.veh.hi, 1, Find("veh.lightmult")->f);
        }).guess = true;
        Float(C::Vehicle, "veh.gravityvalue", "Vehicle gravity (m/s2, 9.8 normal)", {"VI_VEHICLE_ENGINE_SET"}, 9.8f, 0.0f, 35.0f, 0.7f,
              [](Ctx&, Feature&) {});
        Toggle(C::Vehicle, "veh.holdgravity", "Apply vehicle gravity", {"VI_VEHICLE_ENGINE_SET", "DOES_ENTITY_EXIST"}, Hold::Interval,
               [this, engineSet](Ctx& c, Feature& f) {
                   if (!f.on) {  // every car it changed gets the game's own gravity back
                       for (const Ref& v : gravityCars_)
                           if (A::DOES_ENTITY_EXIST(v)) ResetVehicleGravity(v);
                       gravityCars_.clear();
                       return;
                   }
                   if (!c.inVehicle) return;
                   shvi::invoke<std::int32_t>(engineSet, c.veh.lo, c.veh.hi, 2, Find("veh.gravityvalue")->f);
                   Remember(gravityCars_, c.veh);
               }).guess = true;
        // Tuning page (its own page since 2026-12-06).
        // One part at a time (2026-12-06: fitting every top part at once wrecked a car). No turbo: the game has no
        // turbo part category (none in Menyoo's list for this game).
        for (const auto& part : kMaxParts) {
            const std::uint32_t cat = part.cat;
            const char* name = part.name;
            Action(C::Tuning, part.id, part.label, {"VI_VEHICLE_MOD_LIST", "_0xF8D9720AB9633C40"},
                   [this, cat, name](Ctx& c, Feature&) { MaxPart(c, cat, name); }).guess = true;
        }
        Action(C::Tuning, "veh.maxupgrade", "Max upgrade (engine, brakes, gearbox, suspension, body)", {"VI_VEHICLE_MOD_LIST", "_0xF8D9720AB9633C40"},
               [this](Ctx& c, Feature&) { MaxUpgrade(c); }).guess = true;
        {
            std::vector<std::string> cats;
            modCats_.clear();
            for (const MenyooModCategory& m : kMenyooModCategories) {
                cats.emplace_back(m.name);
                modCats_.push_back(m.hash);
            }
            ChoiceList(C::Tuning, "veh.modcat", "Part category", {"VI_VEHICLE_MOD_LIST"}, cats, [this](Ctx& c, Feature&) { ListModItems(c); });
        }
        Action(C::Tuning, "veh.modcats", "Read this car's own part categories", {"VI_VEHICLE_MOD_LIST"},
               [this](Ctx& c, Feature&) { ListCarCategories(c); }).guess = true;
        Action(C::Tuning, "veh.modlist", "List this car's parts in that category", {"VI_VEHICLE_MOD_LIST"},
               [this](Ctx& c, Feature&) { ListModItems(c); }).guess = true;
        ChoiceList(C::Tuning, "veh.moditem", "Part", {"VI_VEHICLE_MOD_LIST"}, {"(list the parts first)"}, [](Ctx&, Feature&) {});
        Action(C::Tuning, "veh.modfit", "Fit that part", {"_0xF8D9720AB9633C40"}, [this](Ctx& c, Feature&) { FitModItem(c, true); }).guess = true;
        Action(C::Tuning, "veh.modremove", "Remove that part", {"_0xBAF45734DD937C4E"}, [this](Ctx& c, Feature&) { FitModItem(c, false); }).guess = true;
        Int(C::Tuning, "veh.extra", "Extra (1 to 13)", {}, 1, 1, 13, 1, [](Ctx&, Feature&) {});
        Action(C::Tuning, "veh.extraon", "Extra on", {"_SET_VEHICLE_SCRIPT_FLAG_BY_INDEX", "VI_VEHICLE_APPLY_VARIATION", "VI_VEHICLE_HAS_EXTRAS"},
               [this](Ctx& c, Feature&) {
            if (!HasExtras(c)) return;
            AU::_SET_VEHICLE_SCRIPT_FLAG_BY_INDEX(c.veh, Find("veh.extra")->i);
            ApplyVariation(c);
        }).guess = true;
        Action(C::Tuning, "veh.extraoff", "Extra off", {"_0xC94FBBCAD4B9A1F2", "VI_VEHICLE_APPLY_VARIATION", "VI_VEHICLE_HAS_EXTRAS"},
               [this](Ctx& c, Feature&) {
            if (!HasExtras(c)) return;
            AU::_0xC94FBBCAD4B9A1F2(c.veh, Find("veh.extra")->i);
            ApplyVariation(c);
        }).guess = true;
        // Tyre smoke (Menyoo's SetVehicleTireSmokeRgb): the colour, toggle mod bit 26 (GTA V's "tyre smoke"; its meaning in
        // VI is Menyoo's), then the variation applied.
        ChoiceList(C::Tuning, "veh.tyresmoke", "Tyre smoke colour", {"_0x1B9C1D158B720C17", "_0xAA47986C76046EAA", "VI_VEHICLE_APPLY_VARIATION",
                                                                      "VI_VEHICLE_HAS_EXTRAS"},
                   PaintOptions(), [this](Ctx& c, Feature& f) {
                       if (f.i <= 0 || f.i > static_cast<int>(PaintPresets().size()) || !HasExtras(c)) return;
                       const std::uint32_t rgb = PaintPresets()[static_cast<std::size_t>(f.i - 1)].rgb;
                       AU::_0x1B9C1D158B720C17(c.veh, static_cast<float>(rgb >> 16 & 0xFF) / 255.0f, static_cast<float>(rgb >> 8 & 0xFF) / 255.0f,
                                               static_cast<float>(rgb & 0xFF) / 255.0f);
                       AU::_0xAA47986C76046EAA(c.veh, 26);
                       ApplyVariation(c);
                   }).guess = true;
        Action(C::Appearance, "player.underwear", "Underwear", {"VI_PED_APPLY_OUTFIT"},
               [this](Ctx& c, Feature&) { WearOutfit(c, kUnderwearOutfit); }).guess = true;
        Action(C::Appearance, "player.defaultoutfit", "Default outfit", {"VI_PED_APPLY_OUTFIT"},
               [this](Ctx& c, Feature&) { WearOutfit(c, kDefaultOutfit); }).guess = true;
        Action(C::Appearance, "player.strip", "Undress", {"VI_PED_STRIP_CLOTHES", "VI_PED_BASE_BODY_ITEM", "VI_PED_EQUIP_METAPED_ITEM",
                                                      "VI_PED_APPLY_OUTFIT"},
               [this](Ctx& c, Feature&) { StartStrip(c); }).guess = true;
        Action(C::World, "world.stripnearby", "Undress nearby pedestrians", {"VI_PED_STRIP_CLOTHES", "IS_PED_HUMAN", "IS_PED_DEAD_OR_DYING"},
               [this](Ctx& c, Feature&) {
            int n = 0, done = 0;
            const Ref other = exists_("VI_GET_SECONDARY_PLAYER_PED") ? A::VI_GET_SECONDARY_PLAYER_PED() : Ref{};
            for (const Ref& p : Nearby(c, SHVI_ENTITY_PED, Find("world.radius")->f, true)) {
                if (Same(p, other) || !A::IS_PED_HUMAN(p) || A::IS_PED_DEAD_OR_DYING(p, true)) continue;
                if (n++ >= 16) break;
                if (shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_PED_STRIP_CLOTHES"), p.lo, p.hi) > 0) ++done;
            }
            char b[80];
            std::snprintf(b, sizeof(b), "%d pedestrian(s) undressed.", done);
            Notify(b);
        }).guess = true;
        // Teleport > Places: Menyoo's 152 named places, through the game's own teleport (it loads the area).
        ChoiceList(C::Teleport, "tp.placecat", "Kind of place", {}, PlaceCategories(), [this](Ctx&, Feature&) { RefillPlaces(); });
        ChoiceList(C::Teleport, "tp.place", "Place", {}, {"(none)"}, [](Ctx&, Feature&) {});
        RefillPlaces();
        Action(C::Teleport, "tp.goplace", "Go there", {"START_PLAYER_TELEPORT", "GET_PLAYER_INDEX", "GET_ENTITY_HEADING"},
               [this](Ctx& c, Feature&) {
                   const auto places = PlacesIn(CurrentPlaceCategory());
                   const int i = Find("tp.place")->i;
                   if (i < 0 || i >= static_cast<int>(places.size())) return;
                   const MenyooPlace& p = *places[static_cast<std::size_t>(i)];
                   A::START_PLAYER_TELEPORT(A::GET_PLAYER_INDEX(), V(p.x, p.y, p.z), A::GET_ENTITY_HEADING(c.ped), false, false, false,
                                            false, false, false);
                   char b[160];
                   std::snprintf(b, sizeof(b), "Going to %s.", p.name);
                   Notify(b);
               }).guess = true;
        // Weapons > Wear: the weapon in hand (the handlers reach its wear component through the ped).
        Toggle(C::Weapons, "weapon.neverwear", "Weapon in hand never wears out", {"_0x778A1EDA835E6355"}, Hold::Interval,
               [](Ctx& c, Feature& f) { shvi::nativedb::VEHICLE::_0x778A1EDA835E6355(c.ped, f.on); }).guess = true;
        Action(C::Weapons, "weapon.clean", "Clean the weapon in hand (soot, dirt, rust)",
               {"_0x13271B19192BEE83", "_0x73406ED11F4030B6", "_0xD24BF2C8F2E87588"}, [](Ctx& c, Feature&) {
                   AU::_0x13271B19192BEE83(c.ped, 0.0f);
                   shvi::nativedb::VEHICLE::_0x73406ED11F4030B6(c.ped, 0.0f);
                   AU::_0xD24BF2C8F2E87588(c.ped, 0.0f);
               }).guess = true;
        // Teleport > Places / Waypoint: the map waypoint set by the game's own function (it builds the GPS route).
        const auto setWaypoint = shvi::sdk::EngineHash("VI_SET_WAYPOINT");
        Action(C::Teleport, "tp.markplace", "Set the map waypoint there", {"VI_SET_WAYPOINT"}, [this, setWaypoint](Ctx&, Feature&) {
            const auto places = PlacesIn(CurrentPlaceCategory());
            const int i = Find("tp.place")->i;
            if (i < 0 || i >= static_cast<int>(places.size())) return;
            const MenyooPlace& p = *places[static_cast<std::size_t>(i)];
            const auto r = shvi::invoke<std::int32_t>(setWaypoint, p.x, p.y, p.z);
            Notify(r == 1 ? "Waypoint set." : "Waypoint: not available here.");
        }).guess = true;
        Action(C::Teleport, "tp.waypointahead", "Set the map waypoint 500 m ahead", {"VI_SET_WAYPOINT", "GET_ENTITY_COORDS", "GET_ENTITY_FORWARD_VECTOR"},
               [this, setWaypoint](Ctx& c, Feature&) {
                   const Vec3 p = A::GET_ENTITY_COORDS(c.ped, true), f = FlatForward(c.ped);
                   const auto r = shvi::invoke<std::int32_t>(setWaypoint, p.x + f.x * 500.0f, p.y + f.y * 500.0f, 0.0f);
                   Notify(r == 1 ? "Waypoint set 500 m ahead." : "Waypoint: not available here.");
               }).guess = true;
        Action(C::Teleport, "tp.waypointxyz", "Set the map waypoint at X Y Z above", {"VI_SET_WAYPOINT"}, [this, setWaypoint](Ctx&, Feature&) {
            const auto r = shvi::invoke<std::int32_t>(setWaypoint, Find("tp.x")->f, Find("tp.y")->f, Find("tp.z")->f);
            Notify(r == 1 ? "Waypoint set." : "Waypoint: not available here.");
        }).guess = true;
        Toggle(C::World, "world.freezeworld", "Freeze the world around you", {"FREEZE_ENTITY_POSITION", "DOES_ENTITY_EXIST"},
               Hold::Interval, [this](Ctx& c, Feature& f) { HoldFrozenWorld(c, f); }).guess = true;
    }

    // What a feature can change for good (the save): shown even when the feature is experimental.
    static const char* RiskNote(const Feature& f) {
        if (f.id == "player.attrapply") return "Changes the save: the skill ranks of the character you play. Back up your save first.";
        if (f.id == "veh.removetracker") return "Changes the car for good: a car you keep is saved without its tracker. Back up your save first.";
        if (f.id == "veh.paint") return "Writes the car's colours directly; the next save may keep them. Back up your save first.";
        if (f.id == "misc.skipstage" || f.id == "misc.restartstage" || f.id == "misc.restartmission" || f.id == "misc.quitmission")
            return "Sends the pause menu's own mission command; the mission may checkpoint or autosave.";
        if (f.id == "veh.neoncolour") return "Writes the car's paint (third colour); the next save may keep it.";
        if (f.id == "player.skydive") return "A 180 m fall: no parachute is given. Turn on Invincible first.";
        if (f.id == "player.gymapply") return "Changes the save: the gym levels of the character you play. Back up your save first.";
        if (f.id == "player.height") return "Starts at 180 cm (the character's own is not read); the next save may keep it.";
        if (f.id == "weapon.neverwear") return "Switching it off restores only the weapon then in hand.";
        if (f.id == "veh.nofuel") return "Switched off, the cars it touched go back to rate 1.0 (assumed normal).";
        if (f.id == "player.outfitjasonwear" || f.id == "player.outfitluciawear" || f.id == "player.outfitrandom" ||
            f.id == "player.wardwear" || f.id == "player.tatadd" || f.id == "player.tatremove" || f.id == "player.underwear" ||
            f.id == "player.defaultoutfit" || f.id == "player.strip" || f.id == "player.bagwear")
            return "Changes clothes or tattoos; the next save may keep them.";
        if (f.id == "veh.maxupgrade" || f.id == "veh.modfit" || f.id == "veh.modremove" || f.id == "veh.maxengine" ||
            f.id == "veh.maxbrakes" || f.id == "veh.maxgearbox" || f.id == "veh.maxsuspension")
            return "Changes the car's parts; the next save keeps them. Back up your save first.";
        return nullptr;
    }

    // Per frame, from a script fiber.
    void Tick() {
        std::uint32_t now = clock_();
        ctx_.dt = lastTick_ ? (now - lastTick_) / 1000.0f : 0.0f;
        ctx_.nowMs = now;
        lastTick_ = now;
        if (favDirty_) RefillFavorites();  // here, not in the menu callback that changed them
        if (savedDirty_) RefillSavedVehicles();
        if (favOptDirty_) RefillFavOptions();
        if (!haveCore_) return;
        ctx_.ped = A::PLAYER_PED_ID();
        ctx_.veh = Ref{};
        ctx_.inVehicle = false;
        if (Valid(ctx_.ped) && exists_("GET_VEHICLE_PED_IS_USING")) {
            ctx_.veh = A::GET_VEHICLE_PED_IS_USING(ctx_.ped, false);
            ctx_.inVehicle = Valid(ctx_.veh);
        }
        StepClothes(now);
        if (Valid(registrationVehicle_)) StepRegistration();
        if (!Valid(ctx_.ped)) return;
        ++frame_;
        NoclipEndLanding(ctx_);  // after no-clip: back to normal damage once landed
        StepMoney();             // a money request in flight (Z-ROX via VIctoryTrainer)
        TrackAim(ctx_);          // the person aimed at, for the squad orders
        StepWeaponGrant();       // a weapon request in flight (Z-ROX via VIctoryTrainer)
        StepM0Spawn();           // a person being made (M0's creation)
        BuildOverlay(ctx_);      // Visuals (Kerosene's ESP, radar, info)
        if (weapons_.empty() && menu_ && exists_("VI_WEAPON_CATALOG") && now - weaponListTry_ >= 5000) {
            weaponListTry_ = now;  // the game's list, once the story save is loaded
            LoadWeaponCatalog();
            if (!weapons_.empty()) BuildWeaponSearch(*menu_);
        }
        // Off paths that could not run (no ped then, or the core failed): once an interval, until they clear the flag.
        for (auto& f : features_) {
            if (!f.pendingOff || f.on || now - f.lastApply < static_cast<std::uint32_t>(settings.reapplyMs)) continue;
            f.pendingOff = false;
            f.lastApply = now;
            if (f.run && f.available) f.run(ctx_, f);  // an off path runs even while the row is locked
        }
        for (auto& f : features_) {
            if (f.kind == Kind::Float && f.tick && Usable(f)) { f.tick(ctx_, f); continue; }  // a slider held every frame (Run speed)
            if (f.kind != Kind::Toggle || !f.on || !Usable(f)) continue;
            if (f.hold == Hold::Frame) {
                if (f.tick) f.tick(ctx_, f);
                else if (f.run) f.run(ctx_, f);
            } else if (f.hold == Hold::Interval && now - f.lastApply >= static_cast<std::uint32_t>(settings.reapplyMs)) {
                f.lastApply = now;
                if (f.run) f.run(ctx_, f);
            }
        }
        StepMorphRefresh();
        StepStrip();
        StepSquad();
        StepMorphRewrite();
        StepDaySpeed(now);
        StepFunGun();
        if (!ks_.stage) StepPolicePreset(ctx_);
        StepSavedSpawn(ctx_);
        StepKeroSpawn(now);
        StepLaunch(ctx_);
        if (settings.showStatus) UpdateStatus();
        UpdateSpeedo();
        if (logCount_ != shownLog_ && now < followUntil_) ShowLastLog();  // a late result of the last feature
        CheckSpawnWatch();
        StepRetry();
        StepGive();
        StepPhoto(ctx_);
        StepSwap();
        StepKerosene0101(now);
        StepPorts2(ctx_);
        StepProne(ctx_);  // worldsmith's prone (trainer_prone.inc)
        StepRpCam(ctx_);  // Chiev Core's character camera (rp.cam)
        StepVehMods(now);
        RefreshBecomeMenu();
        StartupNotice();
        StepRestoreMods();
        StepReveal();
        StepCollectionScan();
        StepRadioLog(now);
        StepPendingSpawn(now);
        StepSeat(now);
        StepPlace(now);
        StepReplace(now);
        StepKeepMine(now);
        StepEngineTeleport(now);
        StepAutoDrive(ctx_);
        StepCarEditor(now);
    }

    // SHVI_RADIO_LOG=1: logs the player's radio station and whether they are in a vehicle when either
    // changes (checked every 50 ms), and tells KLBF's radio (KLBF_RADIO_DIR) which follows the station's stream.
    void StepRadioLog(std::uint32_t now) {
        static const bool on = [] {
            const char* v = std::getenv("SHVI_RADIO_LOG");
            return v && v[0] == '1';
        }();
        if (!on || now - radioLogAt_ < 50 || !exists_("GET_PLAYER_RADIO_STATION_INDEX")) return;
        radioLogAt_ = now;
        int station = A::GET_PLAYER_RADIO_STATION_INDEX();
        int inVeh = ctx_.inVehicle ? 1 : 0;
        if (station == radioStation_ && inVeh == radioInVeh_) return;
        radioStation_ = station;
        radioInVeh_ = inVeh;
        char b[96];
        std::snprintf(b, sizeof(b), "radio: station %d, in vehicle %d", station, inVeh);
        Log(b);
#ifdef _WIN32
        // Told to KLBF's radio (same process) through Local\KlbfRadioState: magic, change count,
        // station, in vehicle.
        static volatile std::int32_t* state = []() -> volatile std::int32_t* {
            HANDLE h = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, 64, L"Local\\KlbfRadioState");
            if (!h) return nullptr;
            return static_cast<volatile std::int32_t*>(MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, 64));
        }();
        if (state) {
            state[2] = station;
            state[3] = inVeh;
            state[0] = 0x4F494452;  // "RDIO"
            InterlockedIncrement(reinterpret_cast<volatile LONG*>(&state[1]));
        }
#endif
    }
    std::uint32_t radioLogAt_ = 0;
    int radioStation_ = -1000;
    int radioInVeh_ = -1;

    // Runs an action, or applies a toggle/value that the menu just changed. A remembered toggle's state is saved.
    bool Activate(Feature& f) {
        const bool r = ActivateNow(f);
        if (f.kind == Kind::Toggle && Remembered(f.id)) SaveMods();
        if (f.kind == Kind::Int || f.kind == Kind::Float || f.kind == Kind::Choice) SaveValue(f);
        return r;
    }
    bool ActivateNow(Feature& f) {
        if (!Usable(f)) {
            Log(f.blocked ? "blocked: " + f.label + " (" + f.blocked + ")"
                : f.available ? "locked (experimental natives are off): " + f.label
                              : "not available: " + f.label + " needs " + f.missing);
            ShowLastLog();
            if (f.kind == Kind::Toggle) {
                // A toggle that was on before it was locked still puts the game back: its natives are there.
                if (!f.on && f.available) {
                    if (Valid(ctx_.ped) && f.run) {
                        f.lastApply = ctx_.nowMs;
                        f.pendingOff = false;
                        f.run(ctx_, f);
                    } else {
                        f.pendingOff = true;
                    }
                }
                f.on = false;
            }
            return false;
        }
        if (!Valid(ctx_.ped)) {
            if (f.kind == Kind::Toggle && !f.on) f.pendingOff = true;  // its off path runs once there is a ped again
            Show("No player character right now");
            return false;
        }
        f.lastApply = ctx_.nowMs;
        f.pendingOff = false;
        const unsigned before = logCount_;
        if (f.run) f.run(ctx_, f);
        followUntil_ = ctx_.nowMs + 15000;
        if (logCount_ != before) { ShowLastLog(); return true; }
        // The feature reported nothing: say what was sent, and that an experimental one is unconfirmed.
        shownLog_ = logCount_;
        std::string what = f.kind == Kind::Toggle ? f.label + (f.on ? ": on" : ": off")
                         : f.kind == Kind::Action ? "Done: " + f.label
                                                  : f.label + ": set";
        if (f.experimental) what += " (experimental: check that it changed)";
        Show(what);
        return true;
    }
    // "settings.experimental off": the experimental toggles that are on are switched off first, their off paths run now
    // (or once there is a ped), so what they changed does not stay in the game while they are locked.
    void SetExperimental(bool allow) {
        if (!allow && settings.allowExperimental) {
            for (auto& f : features_) {
                if (f.kind != Kind::Toggle || !f.on || !f.experimental || !f.available) continue;
                f.on = false;
                if (Valid(ctx_.ped) && f.run) {
                    f.lastApply = ctx_.nowMs;
                    f.pendingOff = false;
                    f.run(ctx_, f);
                } else {
                    f.pendingOff = true;
                }
            }
        }
        settings.allowExperimental = allow;
    }
    bool Activate(const std::string& id) {
        Feature* f = Find(id);
        return f && Activate(*f);
    }
    bool Set(const std::string& id, bool on) {
        Feature* f = Find(id);
        if (!f || f->kind != Kind::Toggle) return false;
        f->on = on;
        return Activate(*f);
    }

    // Menu order: each category's features under section headings (kSections), in that order; features the
    // table does not name follow at the end under "More". The pair's section is set on a group's first feature.
    std::vector<std::pair<const char*, Feature*>> Ordered(Category cat) {
        struct Group { Category cat; const char* title; std::vector<const char*> ids; };
        using C = Category;
        static const std::vector<Group> kSections = {
            {C::Player, "Health", {"player.god", "player.heal", "money.armour", "player.autoheal", "player.maxhealth", "player.regen",
                  "player.vitals", "player.keepvitals", "player.vitalindex", "player.vitalvalue", "player.nodamage",
                  "player.proofs", "player.onlyplayerdamage", "player.noragdoll", "player.suicide"}},
            // 2026-12-16 (Malu: organize the menu): super powers and the old Fun rows together, high on the page
            {C::Player, "Super powers", {"player.superjump", "player.jumpheight", "player.jumpforward", "player.strength", "player.fly",
                  "player.superpunch", "player.skydive", "player.shockwave", "player.forcefield"}},
            {C::Police, "Wanted level", {"player.sixstars", "player.clearwanted", "player.neverwanted", "player.setwanted", "player.maxwanted",
                  "player.lockwanted", "player.clearheat", "player.wantedoff", "player.ignored", "player.policeignore", "player.ghost"}},
            {C::Player, "Abilities", {"player.stamina", "player.breath", "player.ability", "player.abilitycharge",
                  "player.abilityfull", "player.abilityreset", "player.abilityoff", "player.accuracy", "player.focusinf", "player.focusrefill", "player.staminalock", "player.hunger", "player.fatigue"}},
            {C::Player, "Movement", {"player.runspeed", "player.moverate", "player.fastrun", "player.autowalk", "player.jump", "player.launch",
                  "player.freeze", "player.nogravity", "player.entitygravity", "player.nocollision"}},
            {C::Player, "Visibility and state", {"player.invisible", "player.alpha", "player.sweat", "player.wet", "player.drunk",
                  "player.clean", "player.extinguish"}},
            {C::Money, "Wallet and bank", {"money.amount", "money.give", "money.fill", "money.keepfull", "money.nolimit", "money.show",
                  "money.bankstep", "money.bankadd", "money.banktake", "money.lockcash", "money.lockbank"}},
            {C::Money, "Stash", {"money.stashamount", "money.stashset", "money.balances"}},
            {C::Player, "Prone", {"player.prone", "player.pronenow"}},
            {C::Player, "Emotes", {"player.handsup", "player.cower", "player.scenario", "player.stopemote"}},
            {C::Npcs, "Become someone", {"player.becomeas", "player.becomenear", "player.playnpc", "player.becomestory"}},
            {C::Npcs, "Play as an animal", {"anim.controls", "anim.attack", "anim.jump", "anim.call", "anim.fly"}},
            {C::Appearance, "Outfits", {"player.outfitlucia", "player.outfitluciawear", "player.outfitjason", "player.outfitjasonwear",
                  "player.outfitrandom"}},
            {C::Appearance, "My saved outfits", {"player.outfitread", "player.outfitsave", "player.outfitscan", "player.outfits",
                  "player.outfitwear", "player.outfitnext", "player.outfitprev"}},
            {C::Appearance, "Wardrobe", {"player.wardslot", "player.wardlist", "player.warditem", "player.wardwear"}},
            {C::Appearance, "Basics and undress", {"player.underwear", "player.defaultoutfit", "player.strip"}},
            {C::Appearance, "Tattoos", {"player.tatzone", "player.tatlist", "player.tattoo", "player.tatadd", "player.tatremove"}},
            {C::Appearance, "Bags", {"player.bag", "player.bagwear", "player.bagremove"}},
            {C::Appearance, "Size", {"player.height", "player.scale", "player.holdscale"}},
            {C::Appearance, "Look like", {"player.looknear", "player.lookother", "player.lookown", "player.lookcollect",
                  "player.looks", "player.lookwear"}},
            {C::Gym, "Skill ranks", {"player.attrhealth", "player.attrstamina", "player.attrmelee", "player.attrfocus",
                  "player.attrapply"}},
            {C::Gym, "Gym levels", {"player.gymbench", "player.gymtread", "player.gymread", "player.gymfat", "player.gymmuscle", "player.gymcardio", "player.gymfocus",
                  "player.gymapply"}},
            {C::Gym, "Chest", {"body.0", "body.1", "body.11", "body.12"}},
            {C::Gym, "Belly", {"body.9", "body.10"}},
            {C::Gym, "Hips and waist", {"body.5", "body.6", "body.7", "body.8"}},
            {C::Gym, "Buttocks", {"body.2", "body.3", "body.4"}},
            {C::Gym, "Back and shoulders", {"body.13", "body.14", "body.15", "body.16"}},
            {C::Gym, "Neck", {"body.17", "body.18"}},
            {C::Gym, "Arms", {"body.19", "body.20", "body.21", "body.22"}},
            {C::Gym, "Legs", {"body.23", "body.24", "body.25", "body.26", "player.morphreset"}},
            {C::Gym, "Body apply method (test)", {"body.method"}},
            {C::Weapons, "Weapons", {"weapon.search", "weapon.showhidden", "weapon.pick", "weapon.give", "weapon.clearslots", "weapon.collection",
                  "weapon.bestcollection", "weapon.equip", "weapon.givecount", "weapon.giveall", "weapon.saveloadout",
                  "weapon.loadloadout", "weapon.drop", "weapon.hide", "weapon.keepdrop"}},
            {C::Weapons, "Ammo", {"weapon.infclip", "weapon.refill", "weapon.autorefill", "weapon.fillclip", "weapon.ammotype",
                  "weapon.setammo", "weapon.removeammo"}},
            {C::Weapons, "Gun modes", {"weapon.indoors", "weapon.explosive", "weapon.oneshot", "weapon.ammolock", "weapon.jamothers",
                  "weapon.fungun", "weapon.tpgun"}},
            {C::Weapons, "Wear", {"weapon.neverwear", "weapon.clean"}},
            {C::Vehicle, "Condition", {"veh.repair", "veh.removetracker", "veh.autorepair", "veh.god", "veh.clean", "veh.dirt",
                  "veh.fixtyres", "veh.bursttyres", "veh.extinguish", "veh.explode", "veh.delete"}},
            {C::Vehicle, "Driving", {"veh.engine", "veh.boostspeed", "veh.boost", "veh.stop", "veh.handbrake", "veh.burnout",
                  "veh.flip", "veh.launch", "veh.nogravity", "veh.gravityvalue", "veh.holdgravity", "veh.seatbelt", "veh.nokeys",
                  "veh.nofuel", "veh.spawnnokey", "veh.unlocknokey", "veh.refuel", "veh.inffuel", "veh.flycar"}},
            {C::Vehicle, "Stunts", {"veh.hop", "veh.dash", "veh.bigjump", "veh.sidejump"}},
            {C::Vehicle, "Lights and doors", {"veh.lightson", "veh.lightsoff", "veh.lightsauto", "veh.fullbeam", "veh.hazards",
                  "veh.interiorlighton", "veh.interiorlightoff", "veh.siren", "veh.alarm", "veh.locks", "veh.opendoors",
                  "veh.closedoors", "veh.breakdoors"}},
            {C::Vehicle, "Lights and siren (lightbar, ViceNativeELS)", {"veh.sirenstages", "veh.elslights", "veh.elssiren", "veh.elspattern", "veh.elsblip"}},
            {C::Vehicle, "Auto drive (Kerosene)", {"veh.apwaypoint", "veh.apwander", "veh.apstop", "veh.apspeed", "veh.apstyle"}},
            {C::Vehicle, "Speedometer", {"veh.speedo", "veh.speedounit"}},
            {C::Vehicle, "Personal vehicle", {"veh.jasonpersonal"}},
            {C::Tuning, "Performance", {"veh.maxengine", "veh.maxbrakes", "veh.maxgearbox", "veh.maxsuspension", "veh.power",
                  "veh.maxspeed", "veh.steerbias", "veh.tyresproof", "veh.grip"}},
            {C::Tuning, "Parts", {"veh.modcats", "veh.modcat", "veh.modlist", "veh.moditem", "veh.modfit", "veh.modremove"}},
            {C::Tuning, "Paint and neon", {"veh.paintprimary", "veh.paintsecondary", "veh.paint", "veh.neon", "veh.neoncolour"}},
            {C::Tuning, "Extras", {"veh.extra", "veh.extraon", "veh.extraoff"}},
            {C::Tuning, "Tyre smoke and lights", {"veh.tyresmoke", "veh.lightmult", "veh.applylight", "veh.maxupgrade"}},
            {C::Spawn, "Models", {"spawn.model", "spawn.distance", "spawn.vehicle", "spawn.vehiclecopy", "spawn.collectvehicles",
                  "spawn.object", "spawn.objectcopy"}},
            {C::Npcs, "Spawn people", {"spawn.ped", "spawn.pedcopy", "spawn.clone", "spawn.deletepeds"}},
            {C::Npcs, "Bodyguards and squad", {"spawn.bodyguard", "squad.arm", "squad.dismiss", "spawn.squadmodel", "spawn.squadinvincible", "spawn.attacker", "spawn.gangwar",
                  "spawn.zombies", "spawn.waves", "spawn.guardsattack", "spawn.cleansquad"}},
            {C::Npcs, "Squad orders", {"squad.recruit", "squad.attackaimed", "squad.defend", "squad.follow", "squad.hold", "squad.bring", "squad.ride", "squad.keepup"}},
            {C::Spawn, "Clean up", {"spawn.deletepeds", "spawn.deletevehicles"}},
            {C::Teleport, "Quick", {"tp.train", "tp.waypoint", "tp.clearwaypoint", "tp.step", "tp.forward", "tp.up",
                  "tp.down", "tp.noclip", "tp.noclipspeed", "tp.heading", "tp.undo"}},
            {C::Teleport, "Freecam", {"cam.freecam", "cam.ghost", "cam.movetocam"}},
            {C::Teleport, "Places", {"tp.placecat", "tp.place", "tp.goplace", "tp.markplace"}},
            {C::Teleport, "Interiors (Open All Interiors)", {"tp.interior", "tp.gointerior"}},
            {C::Teleport, "Saved positions", {"tp.slot", "tp.save", "tp.load"}},
            {C::Teleport, "Waypoint", {"tp.waypointahead", "tp.waypointxyz"}},
            {C::Teleport, "Coordinates", {"tp.x", "tp.y", "tp.z", "tp.fill", "tp.go", "tp.streamed", "tp.streamedstop"}},
            {C::World, "Population", {"world.traffic", "world.holdtraffic", "world.peds", "world.holdpeds", "world.holdambient",
                  "world.flee", "world.nocops", "world.notrains", "world.noboats"}},
            {C::World, "Area", {"world.radius", "world.cleararea", "world.clearspare", "world.stopfires"}},
            {C::Npcs, "People around you", {"world.protectpeds", "world.killpeds", "world.revive", "world.pedcash", "world.givepedcash", "world.freezepeds",
                  "world.deletepeds", "world.restrain", "world.release", "world.surrender", "world.launchpeds", "world.stripnearby",
                  "world.riot", "world.freezetraffic"}},
            {C::World, "Nearby vehicles", {"world.deletevehicles", "world.explodevehicles", "world.repairvehicles",
                  "world.launchvehicles"}},
            {C::Npcs, "Nearest person", {"npc.freeze", "npc.unfreeze", "npc.attack", "npc.handsup", "npc.kill", "npc.launch"}},
            {C::World, "Map", {"world.revealfog", "world.fowid", "world.revealmap"}},
            {C::World, "Open access (Open All Interiors)", {"world.openplaces", "world.opendoors"}},
            {C::World, "Water", {"world.seastate", "world.sealevel", "world.applysealevel"}},
            {C::World, "Physics", {"world.explosiontype", "world.explosion", "world.orbital", "world.gravity", "world.pause"}},
            {C::World, "Scenery", {"world.lod", "world.holdlod", "world.freezeworld"}},
            {C::Misc, "HUD", {"misc.hidehud"}},
            {C::Misc, "Presets (Palmline)", {"preset.drive", "preset.chaos", "preset.calm"}},
            {C::Mission, "Mission", {"misc.skipstage", "misc.restartstage", "misc.restartmission", "misc.quitmission", "misc.forcefail"}},
            {C::Mission, "Cutscenes", {"skip.cutscene", "skip.auto", "skip.opening"}},
            {C::Mission, "Go to a mission start (VISE)", {"mission.start", "mission.gostart"}},
            {C::Mission, "Relationship and criminal profile", {"rel.value", "rel.set", "rel.lock", "rel.show", "player.profilejason",
                  "player.profilelucia", "player.profilelock", "player.profileread"}},
            {C::Mission, "Jason and Lucia", {"player.storytake", "player.storyswitch", "player.bringsecond", "player.stoptasks", "teleport.tosecond", "veh.jasonpersonal", "misc.character"}},
            {C::Mission, "Spawn story characters", {"spawn.other", "spawn.character", "spawn.charspawn", "spawn.charlist", "spawn.charinfo",
                  "spawn.charbring", "spawn.chardespawn"}},
            {C::Weather, "Weather", {"weather.every", "weather.type", "weather.random", "weather.clear", "weather.hold", "weather.keep",
                  "weather.normal"}},
            {C::Weather, "Rain, snow and storms", {"weather.rain", "weather.rainfx", "weather.snow", "weather.lightning"}},
            {C::Weather, "Wind", {"weather.wind", "weather.winddir", "weather.windlevel"}},
            {C::Misc, "First person", {"player.firstperson", "player.firstpersonveh", "misc.firstperson", "misc.fpfov", "misc.fpheight"}},
            {C::Misc, "Visuals (ESP, radar, info)", {"vis.peds", "vis.vehicles", "vis.health", "vis.tracers", "vis.arrows", "vis.distance",
                  "vis.radar", "vis.info", "vis.fps"}},
            {C::Misc, "Screen and sound", {"misc.camshake", "misc.stopshake", "misc.clearfx", "misc.tcstrength", "misc.radionext"}},
            {C::Misc, "Logging", {"misc.logpos", "misc.logmodel", "misc.logcash", "misc.character", "misc.probe", "misc.counts"}},
            {C::Weather, "Sky", {"weather.skycolour"}},
            {C::Vehicle, "Police and service version", {"veh.policever", "veh.policespawn"}},
            {C::Vehicle, "Factory versions", {"veh.nextpreset"}},
            {C::Appearance, "Clothes in place", {"player.undressplace", "player.stayundressed", "player.clothesback"}},
            {C::Animations, "Play", {"anim.stop", "anim.random", "anim.replay"}},
            {C::Animations, "How it plays", {"anim.target", "anim.method", "anim.enter"}},
            {C::Animations, "Categories", {"anim.list"}},
            {C::Spawn, "Spawn people", {"spawn.pedcopy", "spawn.ped", "spawn.clone", "spawn.other"}},
        };
        std::vector<std::pair<const char*, Feature*>> out;
        std::vector<const Feature*> placed;
        bool anyGroup = false;
        for (const Group& g : kSections) {
            if (g.cat != cat) continue;
            const char* head = g.title;
            for (const char* id : g.ids) {
                Feature* f = Find(id);
                if (!f || f->cat != cat) continue;
                out.emplace_back(head, f);
                placed.push_back(f);
                head = nullptr;
                anyGroup = true;
            }
        }
        const char* head = anyGroup ? "More" : nullptr;
        for (auto& f : features_) {
            if (f.cat != cat || std::find(placed.begin(), placed.end(), &f) != placed.end()) continue;
            out.emplace_back(head, &f);
            head = nullptr;
        }
        return out;
    }

    // The badge a menu row shows for a feature that is not plain usable, and its colour.
    // Tag colours; Pride (light panel) has no orange and a visible "owned" tag (2026-12-10).
    shvi::ui::Color TagExp() const {
        return settings.theme == 1 || settings.theme == 4 ? shvi::ui::Color{164, 118, 236, 235} : settings.theme == 2 ? shvi::ui::Color{226, 136, 64, 235} : settings.theme == 3 ? shvi::ui::Color{40, 40, 44, 235} : shvi::ui::Color{217, 119, 6, 235};
    }
    shvi::ui::Color TagLocked() const {
        return settings.theme == 1 || settings.theme == 4 ? shvi::ui::Color{118, 150, 220, 235} : settings.theme == 2 ? shvi::ui::Color{140, 84, 52, 235} : settings.theme == 3 ? shvi::ui::Color{120, 120, 126, 235} : shvi::ui::Color{120, 85, 20, 235};
    }
    shvi::ui::Color TagBlocked() const { return shvi::ui::Color{200, 40, 50, 235}; }
    shvi::ui::Color TagNa() const { return shvi::ui::Color{70, 70, 80, 235}; }
    shvi::ui::Color TagCount() const {
        return settings.theme == 1 ? shvi::ui::Color{150, 110, 200, 70} : settings.theme == 4 ? shvi::ui::Color{242, 150, 200, 60} : settings.theme == 2 ? shvi::ui::Color{150, 92, 58, 70} : settings.theme == 3 ? shvi::ui::Color{0, 0, 0, 50} : shvi::ui::Color{255, 255, 255, 34};
    }
    std::string Tag(const Feature& f) const {
        if (f.blocked && !settings.runBlocked) return "BLOCKED";
        if (!f.available) return "N/A";
        if (f.experimental && !settings.allowExperimental) return "LOCKED";  // on: no badge (Malu, 2026-12-15)
        return {};
    }
    shvi::ui::Color TagColor(const Feature& f) const {
        if (f.blocked && !settings.runBlocked) return TagBlocked();
        if (!f.available) return TagNa();
        return settings.allowExperimental ? TagExp() : TagLocked();
    }
    // The footer line for a feature: why it is unavailable, or what to expect.
    std::string Hint(const Feature& f) const {
        if (f.blocked && !settings.runBlocked) return std::string("Blocked: ") + f.blocked;
        if (!f.available) return f.missing.empty() ? "Not available in this build" : "Needs " + f.missing;
        if (const char* risk = RiskNote(f)) return risk;
        if (f.experimental && !settings.allowExperimental) return "Experimental: switched off for this run";
        if (f.experimental && f.id.rfind("player.profile", 0) == 0)
            return "Experimental: the pause menu's Criminal Profile, changed for good when you save. Research: Kerosene.";
        if (f.experimental) return std::string("Experimental: ") + (f.guess ? "an argument is assumed" : "native names are unconfirmed");
        if (f.id == "veh.jasonpersonal") return "Replacing your personal vehicle can remove the previous one from the garage.";
        if (f.id == "player.lookother" || f.id == "player.looknear" || f.id == "player.lookwear")
            return "Appearance only, not a switch. Go back to your own look before you save.";
        return {};
    }

    // 2026-12-09 menu plan: the main page a category's options are listed on.
    static int MenuHost(int c) {
        using C = Category;
        switch (static_cast<C>(c)) {
            // 2026-12-11 menu: long pages split. Body and gym, Tuning, Time and weather, Camera/HUD/screen are pages
            // of their own, opened from the top of Player, Vehicles and World.
            case C::Weather: return static_cast<int>(C::Time);
            default: return c;
        }
    }
    // Experimental rows are hidden unless Settings > Show experimental options is on (2026-12-09 menu plan).
    bool ShownInMenu(const Feature& f) const { return !f.experimental || f.alwaysShown || settings.showExperimental; }
    // One page per category plus settings. Call after Refresh(); call again to rebuild labels.
    void BuildMenu(shvi::ui::Menu& menu) {
        using shvi::ui::Page;
        becomeWho_ = nullptr;  // the previous menu's pages are gone
        becomeGroups_.clear();
        becomeState_ = 0;
        static const char* const kTitles[] = {"Player", "Police", "Appearance", "Body and gym", "Animations", "Weapons", "Vehicle", "Tuning", "Spawn", "Teleport", "Time and weather", "Weather", "World", "Camera, HUD and screen", "Story and missions", "Money", "People", "Beta test"};
        static const char* const kHints[] = {"Health, abilities, movement, super powers",
                                             "Wanted level: clear it, lock it, never wanted",
                                             "Change your look: people around you, the other character, saved looks",
                                             "Body shape: muscle and weight, part by part",
                                             "Sit, smoke, dance and more: on you or the people near you",
                                             "Give weapons, ammo, gun modes (teleport gun, fun gun)",
                                             "The vehicle you are in: repair, driving, lights, doors",
                                             "Performance parts, paint, extras and tyre smoke for the car you are in",
                                             "Story characters, models, nearby entities",
                                             "Waypoint, places, saved positions, no-clip, freecam",
                                             "Clock, game speed, weather, sky",
                                             "Weather type, rain and wind",
                                             "Traffic, nearby vehicles, map, water, physics",
                                             "First person, HUD, ESP and radar, screen and sound, presets, logging",
                                             "Skip or restart missions, cutscenes, Jason and Lucia, relationship, criminal profile",
                                             "Give cash, fill or lock the wallet, the bank",
                                             "Become someone, people around you, bodyguards and squad",
                                             "Not tested yet: try them, then tell what happened"};
        Page* pages[static_cast<int>(Category::Count)] = {};
        // 2026-12-09 menu plan: 17 main pages down to 8. Police, Body and gym, Animations go on Player's page; Tuning on
        // Vehicles (with Spawn vehicle); Time, Weather and Misc on World. Each keeps its own section headings.
        for (int c = 0; c < static_cast<int>(Category::Count); ++c)
            if (MenuHost(c) == c) pages[c] = &menu.AddPage(CategoryName(static_cast<Category>(c)));
        for (int c = 0; c < static_cast<int>(Category::Count); ++c) pages[c] = pages[MenuHost(c)];
        menu_ = &menu;
        // Favourites first (2026-12-09 menu plan): recently used options, favourites with their hotkeys, add a favourite.
        {
            favAddPage_ = &menu.AddPage("Add a favourite");
            FillFavAdd(*favAddPage_);
            favKeysPage_ = &menu.AddPage("Hotkeys");
            favOptPage_ = &menu.AddPage("Favourites");
            {  // 2026-12-22 (Malu): the search is a box on top, and finds everything the menu has (SearchIndex)
                Page& all = menu.AddPage("Search");
                all.RankedSearch().Index([this] { return SearchIndex(); });
                searchAll_ = &all;
                FillSearchHome(all);
                menu.Root().Submenu("Search the menu", all).Icon("themes/search").SearchBox()
                    .Hint("Type a word on any page: options, cars, weapons, clothes, places. Enter opens the search too.");
            }
            menu.Root().Submenu("Favourites", *favOptPage_).Icon("icons/misc")
                .Hint("Recently used options, and your favourites: each runs from its own key, without opening the menu.");
            FillFavOptions(*favOptPage_);
        }
        // Spawn vehicle first: the game's own catalog, by kind then make, each list searchable by typing.
        {
            Page& cars = menu.AddPage("Spawn vehicle");
            cars.Flat();  // one list under its headings, no tabs (2026-12-08)
            pages[static_cast<int>(Category::Vehicle)]->Submenu("Spawn vehicle", cars).Icon("icons/spawnvehicle")
                .Hint("Every vehicle of the game: cars, bikes, boats, aircraft...");
            BuildVehiclePages(menu, cars);
        }
        // 2026-12-11 menu: the split pages, opened from the top of their main page (only when something on them runs).
        {
            using C = Category;
            auto shownOn = [this](C cat) {
                int n = 0;
                for (auto& f : features_)
                    if (MenuHost(static_cast<int>(f.cat)) == static_cast<int>(cat) && f.available && !f.hidden && ShownInMenu(f)) ++n;
                return n;
            };
            struct Sub { C host, page; const char* title; const char* icon; const char* hint; };
            static const Sub kSubs[] = {
                {C::Player, C::Gym, "Body and gym", "gym", "Muscle and weight part by part, skill ranks, gym levels"},
                {C::Vehicle, C::Tuning, "Tuning", "tuning", "Performance parts, paint and neon, extras, tyre smoke"},
                {C::World, C::Time, "Time and weather", "time", "Clock, game speed, weather, rain and wind, sky"},
                {C::World, C::Misc, "Camera, HUD and screen", "misc", "First person, HUD, ESP and radar, screen and sound, presets"}};
            for (const Sub& sb : kSubs)
                if (shownOn(sb.page))
                    pages[static_cast<int>(sb.host)]->Submenu(sb.title, *pages[static_cast<int>(sb.page)])
                        .Icon(std::string("icons/") + sb.icon).Hint(sb.hint);
        }
        {
            Page& ed = menu.AddPage("Car editor");
            edPage_ = &ed;
            pages[static_cast<int>(Category::Vehicle)]->Submenu("Car editor", ed).Icon("icons/tuning")
                .Hint("Every part the car you are in can take, fitted live with Left/Right: nothing locked, no garage.");
            BuildCarEditor(menu, ed);
        }
        menu_ = &menu;
        weaponSearchPage_ = &menu.AddPage("Give weapons");
        weaponPartsPage_ = &menu.AddPage("Weapon parts");
        BuildWeaponSearch(menu);
        // Features that cannot run in this build are left out; experimental ones (native names or an argument not
        // confirmed in this game) stay on their own page with an EXPERIMENTAL tag (2026-12-06: no separate page).
        Page& set = menu.AddPage("SETTINGS");
        {
            using C = Category;
            // 2026-12-11 menu: by how often they are used; Beta test is in Settings.
            static const C kRoot[] = {C::Player, C::Appearance, C::Animations, C::Vehicle, C::Weapons, C::Teleport, C::Money, C::Police, C::Mission, C::Npcs, C::World};
            static const char* const kIcons[] = {"player", "police", "appearance", "gym", "animations", "weapons", "vehicle", "tuning", "spawn",
                                                 "teleport", "time", "weather", "world", "misc", "mission", "money", "npcs", "beta"};
            static_assert(std::size(kIcons) == static_cast<std::size_t>(Category::Count), "one icon a category");
            for (const C rc : kRoot) {
                const int c = static_cast<int>(rc);
                if (rc == C::Beta && !settings.showExperimental) continue;  // untested: only with experimental options shown
                int shown = 0;
                for (auto& f : features_)
                    if (MenuHost(static_cast<int>(f.cat)) == c && f.available && !f.hidden && ShownInMenu(f)) ++shown;
                if (!shown && rc != C::Vehicle) continue;  // nothing on it can run: not listed (Vehicles has Spawn vehicle)
                // no option counts next to the pages (2026-12-09 menu plan: noise to a player)
                menu.Root().Submenu(rc == C::Vehicle ? "Vehicles" : kTitles[c], *pages[c]).Icon(std::string("icons/") + kIcons[c])
                    .Hint(rc == C::Player ? "Health, abilities, movement; body and gym"
                          : rc == C::Vehicle ? "Spawn a vehicle; the one you are in: repair, driving, tuning"
                          : rc == C::World ? "Traffic, map, physics; time and weather; camera, HUD and screen"
                                           : kHints[c]);
            }
        }
        Page& plugins = menu.AddPage("PLUGINS");
        BuildPluginsPage(plugins);
        menu.Root().Submenu("Settings", set).Icon("icons/settings").Hint("Menu size, language, controller, experimental options");
        for (int c = 0; c < static_cast<int>(Category::Count); ++c) {
        const char* pending = nullptr;  // a section whose first features were left out or moved
        const bool appearance = static_cast<Category>(c) == Category::Appearance;
        if (appearance)  // 2026-12-08: Appearance opens on Become someone, the Character Editor on top of it
            BuildClothes(menu, *pages[c]);
        if (appearance)
            pages[c]->Section("Character editor").Button("Character Editor (By Modmee)", [this] { OpenModmee(); }).Icon("icons/appearance")
                .TagFn([this] { return ModmeeStatus(); })
                .Hint("Modmee's editor (by Modmee, with Z-ROX by KLVS and Z-ROX). Your story character only. Esc closes it.");
        for (const auto& entry : Ordered(static_cast<Category>(c))) {
            Feature* fp = entry.second;
            Feature& f = *fp;
            if (entry.first) pending = appearance && std::string_view(entry.first) == "Become someone" ? nullptr : entry.first;
            if (!f.available || f.hidden || !ShownInMenu(f)) continue;
            // Weapons by category: a list per group, Enter gives that weapon (2026-12-04: easier than one long list)
            if (f.id == "weapon.give") continue;  // each weapon row gives it
            if (f.id == "anim.list") {
                // Every scenario animation, by group, each group searchable; plus one page with all of them to search.
                Page& ap = *pages[c];
                if (pending) { ap.Section(pending); pending = nullptr; }
                Page& all = menu.AddPage("All animations");
                all.Searchable();
                ap.Submenu("Search all animations", all).Tag(std::to_string(anims::kCount), TagCount())  // first: quickest
                    .Hint("Type part of a name: dance, smoke, sit, lean, phone, workout...");
                for (int gi = 0; gi < anims::kGroupCount; ++gi) {
                    int n = 0;
                    for (int i = 0; i < anims::kCount; ++i) n += anims::kAnims[i].group == gi ? 1 : 0;
                    if (!n) continue;
                    Page& gp = menu.AddPage(anims::kGroups[gi]);
                    gp.Searchable();
                    for (int i = 0; i < anims::kCount; ++i) {
                        const anims::AnimEntry& a = anims::kAnims[i];
                        if (a.group != gi) continue;
                        const std::uint32_t h = a.hash;
                        const std::string name = a.name;
                        gp.Button(name, [this, h, name] { PlayAnim(h, name); }).Hint("Enter: play it (on whoever Play on says).");
                        all.Button(name, [this, h, name] { PlayAnim(h, name); }).Detail(shvi::ui::Tr(anims::kGroups[gi]));
                    }
                    ap.Submenu(anims::kGroups[gi], gp).Tag(std::to_string(n), TagCount()).Hint("Type to search.");
                }
                continue;
            }
            if (f.id == "spawn.bodyguard" && Usable(f)) {
                // Pick who: a copy of you, or anyone from the game's people list (grouped, searchable); Enter spawns them.
                Page& sp = *pages[c];
                if (pending) { sp.Section(pending); pending = nullptr; }
                Page& who = menu.AddPage("Spawn a bodyguard");
                who.Button("A copy of you", [this] {
                    squadPick_ = 0;
                    if (Feature* m = Find("spawn.squadmodel")) m->i = 0;
                    if (Valid(ctx_.ped)) QueueSquad(ctx_, Role::Bodyguard, 1);
                }).Hint("Enter: a bodyguard who looks like you.");
                for (std::size_t gi = 0; gi < kFirstAnimalGroup && gi < std::size(kPedGroups); ++gi) {
                    std::size_t n = 0;
                    for (const auto& m : kPedModels) n += m.group == gi ? 1 : 0;
                    if (!n) continue;
                    Page& gp = menu.AddPage(kPedGroups[gi]);
                    gp.Searchable();
                    for (const auto& m : kPedModels) {
                        if (m.group != gi) continue;
                        const ModelKey key = m.key;
                        gp.Button(m.name, [this, key] {
                            squadPick_ = key;
                            if (Feature* sm = Find("spawn.squadmodel")) sm->i = 1;
                            if (Valid(ctx_.ped)) QueueSquad(ctx_, Role::Bodyguard, 1);
                        }).Detail(m.model).Hint("Enter: spawns this person as your bodyguard. Again for one more.");
                    }
                    who.Submenu(kPedGroups[gi], gp).Hint("Type to search.");
                }
                sp.Submenu("Spawn a bodyguard", who).Hint("Pick who: a copy of you, or anyone from the game's people. Enter spawns them.");
                continue;
            }
            if (f.id == "player.becomeas") {
                // Every person and animal model, grouped and searchable: Enter creates it and you become it.
                Page& ap = *pages[c];
                if (pending) { ap.Section(pending); pending = nullptr; }
                Page& who = menu.AddPage("Become someone");
                becomeWho_ = &who;
                std::size_t total = 0;
                for (std::size_t gi = 0; gi < std::size(kPedGroups); ++gi) {
                    std::size_t n = 0;
                    for (const auto& m : kPedModels) n += m.group == gi ? 1 : 0;
                    if (!n) continue;
                    total += n;
                    Page& gp = menu.AddPage(kPedGroups[gi]);
                    gp.Searchable();
                    FillBecomeGroup(gp, gi);
                    becomeGroups_.push_back({&gp, gi});
                }
                FillBecomeTop(who);
                ap.Submenu("Become someone", who).Tag(std::to_string(total), TagCount())
                    .Hint("Any person or animal of the game: you control it. Your story character waits hidden.");
                continue;
            }
            if (f.id == "player.looknear" && ModelWrapperOn()) {
                // Become someone: every person and animal model, grouped, searchable (trainer_ped_models.inc)
                Page& ap = *pages[c];
                if (pending) { ap.Section(pending); pending = nullptr; }
                Page& who = menu.AddPage("Become someone");
                std::size_t total = 0;
                for (std::size_t gi = 0; gi < std::size(kPedGroups); ++gi) {
                    std::size_t n = 0;
                    for (const auto& m : kPedModels) n += m.group == gi ? 1 : 0;
                    if (!n) continue;
                    total += n;
                    Page& gp = menu.AddPage(kPedGroups[gi]);
                    gp.Searchable();
                    for (const auto& m : kPedModels) {
                        if (m.group != gi) continue;
                        const ModelKey key = m.key;
                        gp.Button(m.name, [this, key] {
                            if (!Valid(ctx_.ped)) { Show("No player character right now"); return; }
                            WearModel(ctx_, key);
                        }).Detail(m.model).Hint("Enter: you take this look. Appearance > Back to my own look undoes it.");
                        if (gi >= 4) {  // animals: the picture from the game's own files (tools/game_pictures)
                            char img[40];
                            std::snprintf(img, sizeof(img), "animals/0x%016llX", static_cast<unsigned long long>(key));
                            gp.Image(img);
                        }
                    }
                    who.Submenu(kPedGroups[gi], gp).Tag(std::to_string(n), TagCount()).Hint("Type to search.");
                }
                ap.Submenu("Become someone", who).Tag(std::to_string(total), TagCount())
                    .Hint("Any person or animal of the game. Your look only: you stay yourself for the story.");
            }
            if (f.id == "weapon.search" && weaponSearchPage_ && Usable(f)) {  // Z-ROX weapon giving: its own page
                Page& wp = *pages[c];
                if (pending) { wp.Section(pending); pending = nullptr; }
                wp.Submenu(f.label, *weaponSearchPage_).Hint("Every weapon the game has, given the way a pickup gives it");
                continue;
            }
            if (f.id == "weapon.pick" && !f.experimental) {
                Page& wp = *pages[c];
                if (pending) { wp.Section(pending); pending = nullptr; }
                Feature* give = Find("weapon.give");
                for (std::size_t gi = 0; gi < WeaponGroups().size(); ++gi) {
                    const WeaponGroup& g = WeaponGroups()[gi];
                    if (!settings.showExperimental && std::strcmp(g.title, "Unknown") == 0) continue;  // not weapon specs
                    int n = 0;
                    for (const auto& w : kWeaponPicks) n += InWeaponGroup(gi, w) ? 1 : 0;
                    if (!n) continue;
                    Page& gp = menu.AddPage(g.title);
                    for (const auto& w : kWeaponPicks) {
                        if (!InWeaponGroup(gi, w)) continue;
                        const std::uint32_t h = w.hash;
                        const WeaponRow row = NameWeapon(h, w.name);
                        gp.Button(row.label, [this, h, give] {
                            if (!give || !Usable(*give)) { Activate("weapon.give"); return; }
                            if (!Valid(ctx_.ped)) { Show("No player character right now"); return; }
                            QueueWeapons({h});
                        }).Hint("Enter: gives it to you, in your hands and loaded.").Under(row.under).AlsoFind(row.find).Detail(row.detail).Image(row.photo);
                    }
                    char cnt[16];
                    std::snprintf(cnt, sizeof(cnt), "%d", n);
                    wp.Submenu(g.title, gp).Tag(cnt, TagCount()).Hint(*g.hint ? g.hint : "Enter: open the list.");
                }
                continue;
            }
            Page& p = *pages[c];
            if (pending) {
                p.Section(pending);
                pending = nullptr;
            }
            switch (f.kind) {
                case Kind::Action: p.Button(f.label, [this, fp] { NoteRecent(fp->id); Activate(*fp); }); break;
                case Kind::Toggle: p.Toggle(f.label, &f.on, [this, fp] { NoteRecent(fp->id); Activate(*fp); }); break;
                case Kind::Int: p.Int(f.label, &f.i, f.imin, f.imax, f.istep, [this, fp] { Activate(*fp); }); break;
                case Kind::Float: p.Float(f.label, &f.f, f.fmin, f.fmax, f.fstep, 2, [this, fp] { Activate(*fp); }); break;
                case Kind::Choice: p.Choice(f.label, &f.i, f.options, [this, fp] { Activate(*fp); }).OnPick(PickThen(f)).OptionImages(OptionPictures(f)); break;
            }
            std::string tag = Tag(f);
            if (!tag.empty()) p.Tag(tag, TagColor(f));
            p.Hint(Hint(f)).Dim(!Usable(f));
            if (f.image) p.ImageFn(f.image);
        }
        }
        // 2026-12-14 (players asked): slow motion and the blur first on the page, the blur optional and lighter if wanted.
        set.Section("Look");  // 2026-12-16 (Malu: organize it nicely): the settings under headings
        set.Choice("While the menu is open", &settings.menuSlow, {"Game runs normally", "Slow motion 50%", "Slow motion 25%", "Game paused"},
                   [this] { SaveSettings(); })
            .Hint("Like the radio wheel: the game slows down or stops while you pick in the menu, and runs again when it closes.")
            .Toggle("Blur behind the menu", &settings.menuBlur, [this] { SaveSettings(); })
            .Hint("Like the weapon wheel: the game behind the menu is blurred and darker while it is open.")
            .Int("Blur strength (%)", &settings.menuBlurStrength, 10, 100, 10, [this] { SaveSettings(); })
            .Hint("How strong the blur and the dark layer behind the menu are. 100: the full weapon-wheel look. Lower: lighter.");
        {
            std::vector<std::string> names;
            for (const lang::Language& l : lang::Languages()) names.push_back(arabic::Shape(l.name));
            set.Choice("Language", &langIndex_, names, [this] { SetLanguage(lang::Languages()[static_cast<std::size_t>(langIndex_)].code); })
                .Hint("The menu's language. The game's own vehicle names are in English with it, or as the game writes them.");
        }
        set.Float("Menu size", &settings.menuSize, kMenuSizeMin, kMenuSizeMax, 0.1f, 1, [this] { SaveSettings(); })
            .Hint("0.6 to 1.6 times the normal size. Kept for the next sessions.")
            .Toggle("Window with the mouse", &settings.sidebarUi, [this] { SaveSettings(); })
            .Hint("On: a wider menu used with the mouse, with every page at the side and in the same themes. The game does not feel the mouse meanwhile. Off: the list.")
            .Choice("Theme", &settings.theme, {"Watch Dogs", "Pride", "MiMi", "Yoru", "Pride Night"}, [this] { SaveSettings(); ++carsVersion_; })
            .Hint("Watch Dogs: black and neon, the hooded figure on the right, the animated logo and glitch shapes. Pride: white and purple, with the cat on top. MiMi: cream, chocolate and orange, with MiMi and floating bones. Yoru: black and white like her drawing, with Yoru on top. Pride Night: Pride's colours on a dark panel, with the cat.")
            .Choice("Menu sounds", &settings.menuSounds, {"Off", "Low", "Medium", "High"}, [this] { SaveSettings(); })
            .Hint("Each theme has its own: the kitty's mews and kisses in Pride, a puppy in MiMi, koto and drum in Yoru, a computer in Watch Dogs.")
            ;
        set.Toggle("Real names for vehicles and weapons", &settings.realNames, [this] { SaveSettings(); NameCars(); ++carsVersion_; })
            .Hint("On: each vehicle and weapon has the name of the real one it looks like, with the game's name under it. Off: the game's names.");
        set.Section("Controls");
        set.Choice("Keyboard while the menu is open", &settings.keyboard,
                    {"The game gets every key", "Menu keys stay in the menu", "Whole keyboard stays in the menu"}, [this] { SaveSettings(); })
            .Hint("Menu keys: the numpad, the arrows, Enter and Backspace work the menu, not the game, while it is open.")
            .Choice("Controller while the menu is open", &settings.pad, {"Character stops", "Keep driving"}, [this] { SaveSettings(); })
            .Hint("Keep driving: only D-pad, A, B, X, Y, LB and RB go to the menu; the sticks and triggers still steer, accelerate and brake.")
            .Toggle("Type to search vehicle lists", &settings.typeSearch, [this] { SaveSettings(); })
            .Hint("Letters always search a list. On: WASD and the other letters stop moving you as soon as a search page opens.");
        // The picture studio: only for whoever makes the pictures shipped with the installer (SHVI_PHOTO_TOOLS=1). Players
        // get the pictures with the menu and never see it (2026-12-10).
        if (PhotoTools())
            set.Toggle("Take preview pictures", &settings.photos, [this] { SaveSettings(); })
            .Hint("On: a new outfit gets its picture for the window beside the menu (the screen cuts to it for half a second).")
            .Button("Take pictures of all outfits", [this] { if (menu_) menu_->SetOpen(false); StartPhotoBatch(ctx_, BatchKind::Outfits); })
            .Hint("Wears each outfit of the character you play that has no picture yet and photographs it. Open the menu to stop.");
        set.Section("Saving");
        set.Toggle("Remember my mods", &settings.rememberMods, [this] { SaveSettings(); })
            .Hint("On: god mode, never wanted, infinite ammo and the like switch back on by themselves 5 s after the game loads.")
            .Toggle("Remember menu values", &settings.rememberValues, [this] { SaveSettings(); })
            .Hint("On: the sliders and lists you change (run speed, jump height, grip, auto drive speed...) keep their value next time.")
            ;
        set.Section("Screen");
        set.Toggle("Status line", &settings.showStatus, [this] { SaveSettings(); })
            .Hint("Position, heading and speed at the top left")
            .Toggle("Clean recording mode", &settings.cleanMode)
            .Hint("For videos: while the menu is closed, nothing of the menu is drawn (no notices, no status line). Kerosene.");
        set.Section("Advanced");
        set.Int("Re-apply interval (ms)", &settings.reapplyMs, 100, 5000, 50)
            .Hint("How often held toggles are applied again")
            .Button("Log feature availability", [this] { LogAvailability(); })
            .Hint("Writes every feature's state to shvi.log")
            .Toggle("Show experimental options", &settings.showExperimental, [this] { SaveSettings(); ++carsVersion_; })
            .TagFn([this] {
                if (settings.showExperimental) return std::string();
                char t[64];
                std::snprintf(t, sizeof t, shvi::ui::Tr("%d hidden").c_str(), HiddenExperimental());
                return std::string(t);
            })
            .Hint("Off: options not tested in this game yet are hidden, and the Beta test page with them.")
            .Submenu("Plugins", plugins).Icon("icons/misc").Hint("Other mods Chiev VI installs and opens: Modmee Character Editor");
        // 2026-12-11 menu: Beta test lives here, shown with the experimental options.
        if (settings.showExperimental) {
            int beta = 0;
            for (auto& f : features_)
                if (f.cat == Category::Beta && f.available && !f.hidden && ShownInMenu(f)) ++beta;
            if (beta)
                set.Submenu("Beta test", *pages[static_cast<int>(Category::Beta)]).Icon("icons/beta")
                    .Hint("Not tested yet: try them, then tell what happened");
        }
    }

    void LogAvailability() {
        int n = 0, ok = 0, exp = 0;
        for (auto& f : features_) {
            ++n;
            ok += f.available ? 1 : 0;
            exp += (f.available && f.experimental) ? 1 : 0;
            char line[512];
            std::snprintf(line, sizeof(line), "trainer: %-28s %s%s%s%s", f.id.c_str(), f.available ? "ok" : "n/a",
                          f.experimental ? " experimental" : "", f.available ? " weakest=" : " missing=",
                          f.available ? ConfName(f.weakest) : f.missing.c_str());
            Log(line);
        }
        char sum[128];
        std::snprintf(sum, sizeof(sum), "trainer: %d features, %d available, %d of them experimental", n, ok, exp);
        Log(sum);
    }

    static void Log(const std::string& s) {
        lastLog_ = s;
        ++logCount_;
        if (shvi::api() && shvi::api()->log) shvi::api()->log(s.c_str());
    }
    // The last line the trainer logged and how many it has logged: what a feature reports is also shown on
    // screen (ShowResult), for the feature's own run and for 15 s after it (spawn retries, collection scans).
    static inline std::string lastLog_;
    static inline unsigned logCount_ = 0;
    unsigned shownLog_ = 0;
    std::uint32_t followUntil_ = 0;
    void ShowLastLog() {
        shownLog_ = logCount_;
        std::string t = lastLog_;
        if (t.rfind("trainer: ", 0) == 0) t.erase(0, 9);
        if (!t.empty()) t[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(t[0])));
        if (t.size() > 110) t = t.substr(0, 107) + "...";
        Show(t);
    }

private:
    // ---------------------------------------------------------------- registration
    Feature& Make(Category cat, Kind kind, const char* id, const char* label, std::vector<const char*> needs) {
        Feature f;
        f.cat = cat;
        f.kind = kind;
        f.id = id;
        f.label = label;
        f.needs = std::move(needs);
        features_.push_back(std::move(f));
        return features_.back();
    }
    Feature& Action(Category c, const char* id, const char* label, std::vector<const char*> needs,
                    std::function<void(Ctx&, Feature&)> run) {
        Feature& f = Make(c, Kind::Action, id, label, std::move(needs));
        f.run = std::move(run);
        return f;
    }
    Feature& Toggle(Category c, const char* id, const char* label, std::vector<const char*> needs, Hold hold,
                    std::function<void(Ctx&, Feature&)> run) {
        Feature& f = Make(c, Kind::Toggle, id, label, std::move(needs));
        f.hold = hold;
        f.run = std::move(run);
        return f;
    }
    Feature& Int(Category c, const char* id, const char* label, std::vector<const char*> needs, int v, int mn, int mx,
                 int step, std::function<void(Ctx&, Feature&)> run) {
        Feature& f = Make(c, Kind::Int, id, label, std::move(needs));
        f.i = v; f.imin = mn; f.imax = mx; f.istep = step;
        f.run = std::move(run);
        return f;
    }
    Feature& Float(Category c, const char* id, const char* label, std::vector<const char*> needs, float v, float mn,
                   float mx, float step, std::function<void(Ctx&, Feature&)> run) {
        Feature& f = Make(c, Kind::Float, id, label, std::move(needs));
        f.f = v; f.fmin = mn; f.fmax = mx; f.fstep = step;
        f.run = std::move(run);
        return f;
    }
    template <std::size_t N>
    Feature& Choice(Category c, const char* id, const char* label, std::vector<const char*> needs, const HashName (&tbl)[N],
                    std::function<void(Ctx&, Feature&)> run) {
        Feature& f = Make(c, Kind::Choice, id, label, std::move(needs));
        for (const auto& h : tbl)
            if (h.hash) f.options.emplace_back(h.name);
        if (f.options.empty()) f.options.emplace_back("(none)");
        f.run = std::move(run);
        return f;
    }
    Feature& ChoiceList(Category c, const char* id, const char* label, std::vector<const char*> needs,
                        std::vector<std::string> options, std::function<void(Ctx&, Feature&)> run) {
        Feature& f = Make(c, Kind::Choice, id, label, std::move(needs));
        f.options = std::move(options);
        f.run = std::move(run);
        return f;
    }
    template <std::size_t N>
    static std::uint32_t HashAt(const HashName (&tbl)[N], int index) {
        int k = 0;
        for (const auto& h : tbl)
            if (h.hash && k++ == index) return h.hash;
        return 0;
    }

    // Entities of one kind around the player, nearest first.
    // Removes one vehicle that is not the player's: the engine's delete first (no "mission entity" call
    // before it: SET_ENTITY_AS_MISSION_ENTITY faulted on a nearby vehicle, 2026-12-04), and when the game
    // keeps the vehicle, a move 1 km under the map, where the population code clears it.
    // 0 = deleted, 1 = moved away, 2 = the game kept it where it was.
    static int RemoveVehicle(Ref v) {
        Ref arg = v;  // DELETE_VEHICLE clears the reference it is given
        A::DELETE_VEHICLE(shvi_p2u(&arg));
        if (!A::DOES_ENTITY_EXIST(v)) return 0;
        Vec3 at = A::GET_ENTITY_COORDS(v, true);
        A::SET_ENTITY_COORDS(v, V(at.x, at.y, at.z - 1000.0f), false, false, false, false, -1.0f);
        Vec3 now = A::GET_ENTITY_COORDS(v, true);
        return now.z < at.z - 500.0f ? 1 : 2;
    }
    // "removed 3 of 4 vehicles (1 deleted, 2 moved under the map); the game kept 1"
    void RemoveVehicles(const std::vector<Ref>& list) {
        int n[3] = {};
        for (Ref v : list) ++n[RemoveVehicle(v)];
        if (list.empty()) { Log("trainer: no vehicles nearby"); return; }
        char b[160];
        std::snprintf(b, sizeof(b), "trainer: removed %d of %zu vehicles (%d deleted, %d moved under the map)",
                      n[0] + n[1], list.size(), n[0], n[1]);
        std::string line = b;
        if (n[2]) line += "; the game kept " + std::to_string(n[2]);
        Log(line);
    }

    static std::vector<Ref> Nearby(const Ctx& c, std::uint32_t kind, float radius, bool skipOwn) {
        std::vector<Ref> buf(512);
        int n = shvi::world_get_all(kind, buf.data(), static_cast<int>(buf.size()));
        if (n < 0) n = 0;
        buf.resize(static_cast<std::size_t>(std::min<int>(n, static_cast<int>(buf.size()))));
        Vec3 me = A::GET_ENTITY_COORDS(c.ped, true);
        std::vector<std::pair<float, Ref>> out;
        for (const Ref& r : buf) {
            if (!Valid(r) || (skipOwn && (Same(r, c.ped) || Same(r, c.veh)))) continue;
            float d = Dist2(A::GET_ENTITY_COORDS(r, false), me);
            if (d <= radius * radius) out.emplace_back(d, r);
        }
        std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        std::vector<Ref> refs;
        for (auto& p : out) refs.push_back(p.second);
        return refs;
    }

    // Every teleport of the player (or the vehicle they drive) ends here. A destination that is not a place on
    // the map (NaN, infinite, or beyond the menu's own X/Y/Z limits) is refused: the game crashed at 16:51 on
    // 30/11 in several of its world threads at once (read at 0x156) right after a teleport. Each move is logged.
    static bool OnMap(const Vec3& p) {
        return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z) && std::fabs(p.x) <= 20000.0f &&
               std::fabs(p.y) <= 20000.0f && p.z >= -500.0f && p.z <= 5000.0f;
    }
    // Where the last teleport started, for Teleport > Undo last teleport.
    static inline Vec3 undoPos_{};
    static inline bool haveUndo_ = false;
    static void RememberUndo(const Ctx& c) {
        undoPos_ = A::GET_ENTITY_COORDS(c.Target(), true);
        haveUndo_ = OnMap(undoPos_);
    }
    static bool MoveTo(const Ctx& c, const Vec3& p) {
        char b[160];
        if (!OnMap(p)) {
            std::snprintf(b, sizeof(b), "trainer: teleport refused, not a place on the map (%g, %g, %g)", p.x, p.y, p.z);
            Log(b);
            return false;
        }
        RememberUndo(c);
        // SET_ENTITY_COORDS(entity, pos, 4 flags, float): layout verified; the script-typical call passes
        // the flags false and -1.0f.
        // First flag true keeps the ped's tasks: false tore them down each call, and quick repeats crashed the game
        // inside that teardown (ScriptHook VI, 2026-12-06).
        A::SET_ENTITY_COORDS(c.Target(), p, true, false, false, false, -1.0f);
        std::snprintf(b, sizeof(b), "trainer: teleport to (%.1f, %.1f, %.1f)%s", p.x, p.y, p.z, c.inVehicle ? " with the vehicle" : "");
        Log(b);
        return true;
    }

    static constexpr int kVitals = 6;  // the engine accepts index 0..5
    static void RestoreVitals(const Ref& ped) {
        for (int i = 0; i < kVitals; ++i) {
            float mx = A::VI_GET_PED_VITAL_MAX(ped, i);
            if (mx > 0.0f) A::VI_SET_PED_VITAL(ped, mx, i);
        }
    }
    static void FillAllAmmo(const Ref& ped) {
        for (const auto& t : kAmmoTypes)
            if (t.hash) A::SET_PED_AMMO_BY_TYPE(ped, t.hash, 9999, 0);
    }
    // The 48-byte item block as scripts fill it: item hash +0x10, count +0x18, -1 +0x1C,
    // reason 0xE4DF46D5 +0x24, flag +0x28. Then the cancellation token (none) and the Task type.
    static void GiveItem(const Ref& ped, std::uint32_t item, int count) {
        std::uint64_t b[6] = {};
        b[2] = item;
        b[3] = static_cast<std::uint32_t>(count) | (0xFFFFFFFFull << 32);
        b[4] = 0xE4DF46D5ull << 32;
        b[5] = 1;
        std::uint64_t task = A::VI_GIVE_ITEM_TO_PED_ASYNC(ped, b[0], b[1], b[2], b[3], b[4], b[5], 0, kTaskTypeToken);
        LogTask("item give", item, task);
    }
    // What an async native handed back: a task object, or 0 when the call did nothing (unbound, faulted, refused).
    static void LogTask(const char* what, std::uint32_t key, std::uint64_t task) {
        char m[128];
        std::snprintf(m, sizeof(m), "trainer: %s 0x%08X -> task 0x%llX", what, key, static_cast<unsigned long long>(task));
        Log(m);
    }
    Vec3 Ahead(const Ctx& c) {
        return Add(A::GET_ENTITY_COORDS(c.ped, true), Mul(A::GET_ENTITY_FORWARD_VECTOR(c.ped), Find("spawn.distance")->f));
    }
    // Bank up to the BuckMe limit picked in the menu: above it the account stops paying (see trainer::cash), and
    // the trainer cannot read the level. Only the main part is written.

    // REQUEST_MODEL, wait up to 200 ticks, SET_PLAYER_MODEL (GTA V's sequence). True once the player wears it.
    bool WearModel(Ctx& /*c*/, ModelKey model) {
        using shvi::invoke;
        using shvi::sdk::EngineHash;
        if (!model || !ModelQuery("IS_MODEL_VALID", model)) { Log("trainer: model not valid (models are 64-bit keys)"); return false; }
        if (NotAPerson(model)) { Log("trainer: that model is a vehicle, not a person"); return false; }
        invoke<void>(EngineHash("REQUEST_MODEL"), model, false);
        for (int i = 0; i < 200 && !ModelQuery("HAS_MODEL_LOADED", model); ++i) shvi::wait(0);
        const bool loaded = ModelQuery("HAS_MODEL_LOADED", model);
        if (!loaded) {
            Log("trainer: the model did not load in time");
            invoke<void>(EngineHash("SET_MODEL_AS_NO_LONGER_NEEDED"), model);
            return false;
        }
        // What the call did, read back: the game may refuse it from a plugin's thread without a word, as it
        // refuses ped creation (04/12: five calls logged, the player's look never changed).
        const Ref pedBefore = A::PLAYER_PED_ID();
        const ModelKey modelBefore = ModelOf(pedBefore);
        if (ModelWrapperOn() && canScriptCall_ && canScriptCall_()) {
            // through the game's own script function (the wrapper built in the core, like weapon giving)
            std::uint64_t a[13] = {};
            a[2] = static_cast<std::uint64_t>(static_cast<std::uint32_t>(A::GET_PLAYER_INDEX()));  // player index
            a[3] = model;                                                                           // 64-bit model key
            std::uint64_t r = 0;
            const int rc = callScript_(kNativeModule, kModelWrapper, a, 13, &r, 1);
            Log("trainer: model experiment: SET_PLAYER_MODEL through the script wrapper, rc " + std::to_string(rc));
            if (rc != SHVI_OK) {
                invoke<void>(EngineHash("SET_MODEL_AS_NO_LONGER_NEEDED"), model);
                Notify("The game refused the new look (see shvi.log)");
                return false;
            }
        } else {
            invoke<void>(EngineHash("SET_PLAYER_MODEL"), A::GET_PLAYER_INDEX(), model, false);
        }
        Ref pedAfter{};
        ModelKey modelAfter = 0;
        for (int i = 0; i < 60; ++i) {  // about a second for a new ped to stand in
            shvi::wait(0);
            pedAfter = A::PLAYER_PED_ID();
            modelAfter = ModelOf(pedAfter);
            if (modelAfter == model) break;
        }
        invoke<void>(EngineHash("SET_MODEL_AS_NO_LONGER_NEEDED"), model);
        const bool changed = modelAfter == model;
        char b[256];
        std::snprintf(b, sizeof(b),
                      "trainer: SET_PLAYER_MODEL 0x%016llX: %s (ped %llX:%llX model 0x%016llX -> ped %llX:%llX model 0x%016llX)",
                      static_cast<unsigned long long>(model), changed ? "the player now has it" : "no change, refused or ignored",
                      static_cast<unsigned long long>(pedBefore.hi), static_cast<unsigned long long>(pedBefore.lo),
                      static_cast<unsigned long long>(modelBefore), static_cast<unsigned long long>(pedAfter.hi),
                      static_cast<unsigned long long>(pedAfter.lo), static_cast<unsigned long long>(modelAfter));
        Log(b);
        if (changed && !ownModel_) ownModel_ = modelBefore;  // the first change keeps your own look to go back to
        Notify(changed ? "Your look changed" : "The game did not change your look (see shvi.log)");
        return changed;
    }
    Ref home_{};  // your own character while you are someone else (player.become)
    static constexpr std::uint32_t kBecomeSwitch = 0xFFFFFF04u;
    static bool BecomeOn() {
        const char* e = std::getenv("SHVI_EXPERIMENTAL_BECOME");
        return e && !std::strcmp(e, "1");
    }
    // The core runs the engine's player switch; true once PLAYER_PED_ID is that person.
    bool Become(const Ref& who) {
        if (!BecomeOn() || !canScriptCall_ || !canScriptCall_()) { Notify("Switching is off (SHVI_EXPERIMENTAL_BECOME)"); return false; }
        std::uint64_t a[2] = {who.lo, who.hi};
        std::uint64_t r = 0;
        const int rc = callScript_(kNativeModule, kBecomeSwitch, a, 2, &r, 1);
        const bool now = Same(A::PLAYER_PED_ID(), who);
        char b[160];
        std::snprintf(b, sizeof(b), "trainer: become: rc %d, result %llu, player is that person: %s", rc,
                      static_cast<unsigned long long>(r), now ? "yes" : "no");
        Log(b);
        if (!now && rc == SHVI_OK && r == 3) {
            Notify("This person can't be played: the game only lets you play its own characters");
            return false;
        }
        Notify(now ? "You are someone else now" : rc == SHVI_OK && r == 0 ? "The game refused the switch (see shvi.log)"
                                                                       : "The switch did not happen (see shvi.log)");
        return now;
    }
    ModelKey ownModel_ = 0;  // the player's model before the trainer first changed it, 0 when unchanged
    // Experimental: SET_PLAYER_MODEL through a script wrapper (core sentinel 0xFFFFFF03), opted in with
    // SHVI_EXPERIMENTAL_MODEL=1. Off, the look options stay hidden: the plain call did nothing (2026-12-04).
    static constexpr std::uint32_t kModelWrapper = 0xFFFFFF03u;
    // Off for build 1794606036: SET_PLAYER_MODEL only writes the request into a 16-entry queue (handler 0x44FCDC0
    // -> 0x451BDA0) and no code in the exe ever reads that queue, so no caller can change the model (2026-12-04).
    static constexpr bool kGameAppliesModelChange = false;
    static bool ModelWrapperOn() {
        if (!kGameAppliesModelChange) return false;
        const char* e = std::getenv("SHVI_EXPERIMENTAL_MODEL");
        return e && !std::strcmp(e, "1");
    }

    // Outfits: the game dresses its story characters through their persistent-character record
    // (_GET_PERSCHAR_OUTFIT / _SET_PERSCHAR_OUTFIT, guide names, 2026-12-04: not tried from the menu yet).
    // The model swap above is ignored by the game, so this is the route to a different look. Saved outfits are
    // kept in shvi\trainer_outfits.txt as "0xHASH label".
    struct Outfit {
        std::uint32_t hash = 0;
        std::string label;
        std::uint32_t who = 0;              // the story character whose wardrobe the pieces are from
        std::vector<std::uint32_t> items;   // worn wardrobe pieces ("wear" lines); empty: a story outfit hash
    };
    // ---- the story characters' wardrobe (Kerosene wardrobe.cpp, MIT): Jason's and Lucia's clothes are inventory items
    //   root - character (item 0x4F31C2D3) - wardrobe (0x350BCC77 in slot 0x3DABBFA7) - every piece they own, +0x28 = worn.
    // A saved outfit is the list of worn pieces; wearing it flips the worn flags and dresses the ped in the result.
    struct WardItem {
        std::uint32_t item = 0, slot = 0;
        bool worn = false;
        std::uint64_t guid[2] = {};
    };
    static bool WardBody(std::uint32_t item) { return item == 0x28B9713Fu || item == 0xF31883A7u; }
    struct alignas(16) WardRec {
        std::uint8_t b[128] = {};
        std::uint32_t U32(int o) const { std::uint32_t v; std::memcpy(&v, b + o, 4); return v; }
        std::uint32_t Item() const { return U32(0x10); }
        std::uint32_t Kids() const { return U32(0x38); }
        bool HasParent() const { return (U32(0x14) | U32(0x18) | U32(0x1C) | U32(0x20)) != 0; }
    };
    static bool WardGet(std::int32_t inv, const void* guid, WardRec* r) {
        *r = WardRec{};
        return shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("INVENTORY_GET_INVENTORY_ITEM"), inv, shvi_p2u(guid), shvi_p2u(r->b), 0) != 0;
    }
    static bool WardChild(std::int32_t inv, const void* guid, int i, WardRec* r) {
        *r = WardRec{};
        return shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("_INVENTORY_GET_INVENTORY_ITEM_CHILD"), inv, shvi_p2u(guid), i, shvi_p2u(r->b)) != 0;
    }
    // What the story character `who` owns and wears, read from the ped's inventory.
    bool ReadWardrobe(const Ref& ped, std::uint32_t who, std::int32_t* invOut, std::vector<WardItem>* out, std::string* why) {
        out->clear();
        const std::int32_t inv = shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("_INVENTORY_GET_INVENTORY_ID_FROM_PED"), ped.lo, ped.hi);
        *invOut = inv;
        if (inv == -1) { *why = "only Jason and Lucia have a wardrobe"; return false; }
        alignas(16) std::uint64_t zero[4] = {}, g[4] = {};
        if (!shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("INVENTORY_GET_GUID_FROM_ITEMID"), inv, shvi_p2u(zero), 0x350BCC77u, 0x3DABBFA7u,
                                        shvi_p2u(g))) { *why = "no wardrobe in this character's inventory"; return false; }
        WardRec r;
        for (int up = 0; up < 8 && WardGet(inv, g, &r) && r.HasParent(); ++up) std::memcpy(g, r.b + 0x14, 16);
        WardRec root;
        if (!WardGet(inv, g, &root)) { *why = "the inventory can't be read"; return false; }
        const std::uint32_t body = who == 0xD058819Fu ? 0xF31883A7u : 0x28B9713Fu;  // Lucia's body item, else Jason's
        std::vector<WardItem> first;
        for (std::uint32_t i = 0; i < root.Kids() && i < 64; ++i) {
            WardRec c;
            if (!WardChild(inv, g, static_cast<int>(i), &c) || c.Item() != 0x4F31C2D3u) continue;
            for (std::uint32_t j = 0; j < c.Kids() && j < 256; ++j) {
                WardRec w;
                if (!WardChild(inv, c.b, static_cast<int>(j), &w) || w.Item() != 0x350BCC77u) continue;
                std::vector<WardItem> items;
                bool mine = false;
                for (std::uint32_t n = 0; n < w.Kids() && n < 8192; ++n) {
                    WardRec e;
                    if (!WardChild(inv, w.b, static_cast<int>(n), &e)) continue;
                    WardItem o;
                    o.item = e.Item();
                    o.worn = e.b[0x28] != 0;
                    o.slot = e.U32(0x24);
                    std::memcpy(o.guid, e.b, 16);
                    mine |= o.item == body;
                    items.push_back(o);
                }
                if (mine) { *out = std::move(items); return true; }
                if (first.empty()) first = std::move(items);
            }
        }
        if (first.empty()) { *why = "no character wardrobe found"; return false; }
        *out = std::move(first);
        return true;
    }
    static void WardEquip(std::int32_t inv, const std::uint64_t guid[2], bool on) {
        alignas(16) std::uint64_t g[4] = {guid[0], guid[1], 0, 0};
        shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("_INVENTORY_EQUIP_ITEM_WITH_GUID"), inv, shvi_p2u(g), on ? 1 : 0, 0u);
    }
    // Dresses the ped in every piece the wardrobe says is worn (the game replaces the whole look with what it's given).
    std::int32_t DressFromWardrobe(const std::vector<WardItem>& items) {
        std::vector<std::uint32_t> pieces;
        for (const WardItem& w : items)
            if (w.worn && !WardBody(w.item) && pieces.size() < 64) pieces.push_back(w.item);
        if (pieces.empty() || !exists_("VI_METAPED_DRESS")) return -1;
        return shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_METAPED_DRESS"), ctx_.ped.lo, ctx_.ped.hi, shvi_p2u(pieces.data()),
                                          static_cast<std::int32_t>(pieces.size()));
    }
    // A wardrobe piece put on through Jason's or Lucia's wardrobe: the piece worn in its slot comes off, the new one goes
    // on, and the ped is dressed in the whole result. False: not a story character or the piece isn't owned.
    bool WearFromWardrobe(std::uint32_t item) {
        const std::uint32_t me = MyCharacter();
        if (me != 0x072B3FF4u && me != 0xD058819Fu) return false;
        std::int32_t inv = -1;
        std::vector<WardItem> items;
        std::string why;
        if (!ReadWardrobe(ctx_.ped, me, &inv, &items, &why)) return false;
        WardItem* piece = nullptr;
        for (WardItem& w : items)
            if (w.item == item && (!piece || w.worn)) piece = &w;
        if (!piece) return false;
        for (WardItem& w : items)
            if (w.worn && &w != piece && w.slot == piece->slot && !WardBody(w.item)) { WardEquip(inv, w.guid, false); w.worn = false; }
        if (!piece->worn) WardEquip(inv, piece->guid, true);
        piece->worn = true;
        const std::int32_t r = DressFromWardrobe(items);
        char b[120];
        std::snprintf(b, sizeof(b), "trainer: wardrobe piece 0x%08X on (slot 0x%08X), dress -> %d", item, piece->slot, static_cast<int>(r));
        Log(b);
        Notify(r == 1 ? "Item on." : "Item changed in the wardrobe; it shows the next time your character is dressed.");
        return true;
    }
    // ---- Change clothes: one page per kind of garment, by colour; Enter puts it on over what is worn, and what it takes
    // the place of comes off (a dress: the top and the trousers). A garment the character owns is also worn in the
    // wardrobe, so the game keeps it; the others are a look, until the game dresses the character again.
    struct ClothPage {
        shvi::ui::Page* page = nullptr;
        int kind = 0;
        int colour = 0;       // 0 all, else the colour's place in `colours`
        std::vector<int> colours;
        char filled = 0;      // whose garments it shows ('M', 'F', 'U'; 0: not filled yet)
    };
    std::vector<ClothPage> clothPages_;
    const shvi::ui::Page* clothHome_ = nullptr;
    bool lookOn_ = false, lookOver_ = false;  // read; over a ready-made outfit (its pieces are not known)
    int lookEdits_ = 0;
    Ref lookPed_{};
    std::map<std::uint32_t, std::uint32_t> look_;  // category -> the garment worn
    std::vector<std::uint32_t> lookRest_;          // worn pieces the list does not know
    Outfit lookBefore_;                            // what was worn before the first change
    std::uint32_t tryItem_ = 0, trySince_ = 0, triedItem_ = 0;
    const shvi::ui::Page* tryPage_ = nullptr;

    static const MenyooItem* Garment(std::uint32_t item) {
        static const std::unordered_map<std::uint32_t, const MenyooItem*> all = [] {
            std::unordered_map<std::uint32_t, const MenyooItem*> m;
            for (const MenyooItem& it : kMenyooWardrobe) m.emplace(it.item, &it);
            return m;
        }();
        const auto at = all.find(item);
        return at == all.end() ? nullptr : at->second;
    }
    // The shop's own name of every garment on the list, written once to shvi\garment_names.txt while Change clothes is
    // open (2026-12-22): it is what ties a garment to the pictures of the game's shops. A slice a tick, reads only.
    std::size_t shopAt_ = 0;
    int shopState_ = 0;  // 0 not looked yet, 1 reading, 2 done
    std::string shopText_;
    void StepShopNames() {
        if (shopState_ == 2 || favFile_.empty()) return;
        const std::size_t slash = favFile_.find_last_of("\\/");
        const std::string path = (slash == std::string::npos ? std::string() : favFile_.substr(0, slash + 1)) + "garment_names.txt";
        if (shopState_ == 0) {
            std::error_code ec;
            const bool can = exists_("VI_ITEM_LABEL") && exists_("VI_WEAPON_NAME") && !std::filesystem::exists(path, ec);
            shopState_ = can ? 1 : 2;
            return;
        }
        const std::size_t end = std::min(shopAt_ + 100, std::size(kMenyooWardrobe));
        for (; shopAt_ < end; ++shopAt_) {
            const std::uint32_t item = kMenyooWardrobe[shopAt_].item;
            const auto label = shvi::invoke<std::uint32_t>(shvi::sdk::EngineHash("VI_ITEM_LABEL"), item);
            char name[128] = {}, line[176];
            const int n = shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_WEAPON_NAME"), item, shvi_p2u(name),
                                                     static_cast<std::int32_t>(sizeof(name)));
            if (!label && n <= 0) continue;
            name[n > 0 && n < static_cast<int>(sizeof(name)) ? n : 0] = 0;
            std::snprintf(line, sizeof(line), "0x%08X\t0x%08X\t%s\n", item, label, name);
            shopText_ += line;
        }
        if (shopAt_ < std::size(kMenyooWardrobe)) return;
        shopState_ = 2;
        if (shopText_.empty()) { Log("trainer: the game names none of the garments"); return; }
        if (std::FILE* f = std::fopen(path.c_str(), "wb")) {
            std::fputs("# garment\tlabel\tname\n", f);
            std::fwrite(shopText_.data(), 1, shopText_.size(), f);
            std::fclose(f);
        }
        char b[96];
        std::snprintf(b, sizeof(b), "trainer: shop names of %d garments written", static_cast<int>(std::count(shopText_.begin(), shopText_.end(), '\n')));
        Log(b);
        shopText_.clear();
    }
    std::string GarmentName(const MenyooItem& it) const {
        std::string pt = settings.language == "pt" ? clothes::Pt(it.name) : std::string();
        return pt.empty() ? it.name : pt;
    }
    std::vector<std::uint32_t> LookItems() const {
        std::vector<std::uint32_t> v = lookRest_;
        for (const auto& [cat, item] : look_) v.push_back(item);
        return v;
    }
    // Reads what the character wears, unless garments put on here are still on.
    void StartLook() {
        if (lookOn_ && lookEdits_ && Same(lookPed_, ctx_.ped)) return;
        lookOn_ = true;
        lookEdits_ = 0;
        lookPed_ = ctx_.ped;
        look_.clear();
        lookRest_.clear();
        lookOver_ = wornOutfit_ != 0 && Same(wornOutfitPed_, ctx_.ped);
        lookBefore_ = Outfit{};
        lookBefore_.who = MyCharacter();
        if (lookOver_) { lookBefore_.hash = wornOutfit_; return; }
        std::int32_t inv = -1;
        std::vector<WardItem> items;
        std::string why;
        if (!ReadWardrobe(ctx_.ped, lookBefore_.who, &inv, &items, &why)) { Log("trainer: change clothes: " + why); return; }
        std::map<std::uint32_t, std::uint32_t> slots;  // wardrobe slot -> category, from the garments the list knows
        for (const WardItem& w : items)
            if (const MenyooItem* g = Garment(w.item)) slots.emplace(w.slot, g->category);
        for (const WardItem& w : items) {
            if (!w.worn || WardBody(w.item)) continue;
            lookBefore_.items.push_back(w.item);
            const MenyooItem* g = Garment(w.item);
            const auto s = slots.find(w.slot);
            if (g) look_[g->category] = w.item;
            else if (s != slots.end()) look_[s->second] = w.item;
            else lookRest_.push_back(w.item);
        }
        std::sort(lookBefore_.items.begin(), lookBefore_.items.end());
    }
    bool Wearing(std::uint32_t item) const {
        for (const auto& [cat, worn] : look_)
            if (worn == item) return true;
        return false;
    }
    // Takes the worn ones of these categories off, on the ped and in the look.
    void TakeOff(const std::vector<std::uint32_t>& cats) {
        std::vector<std::uint32_t> off = cats;
        if (exists_("VI_METAPED_LIST")) {
            const std::vector<std::uint32_t> worn = WornCategories(ctx_.ped);
            if (!worn.empty())
                off.erase(std::remove_if(off.begin(), off.end(), [&](std::uint32_t c) { return std::find(worn.begin(), worn.end(), c) == worn.end(); }), off.end());
        }
        if (!off.empty()) {
            const bool inPlace = exists_("VI_METAPED_REMOVE");
            const std::int32_t r = inPlace ? shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_METAPED_REMOVE"), ctx_.ped.lo, ctx_.ped.hi,
                                                                        shvi_p2u(off.data()), static_cast<std::int32_t>(off.size()))
                                           : shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_PED_REMOVE_CATEGORIES"), ctx_.ped.lo, ctx_.ped.hi,
                                                                        off.data(), static_cast<std::int32_t>(off.size()), 0x1D);
            Log("trainer: change clothes: " + std::to_string(off.size()) + " kind(s) off -> " + std::to_string(r));
        }
        for (std::uint32_t c : cats) look_.erase(c);
    }
    // The same in the wardrobe: `on` worn when the character owns it, the garments of `cats` not. Not over a ready-made
    // outfit, whose clothes are not the wardrobe's.
    void WardrobeFollows(const std::vector<std::uint32_t>& cats, std::uint32_t on) {
        const std::uint32_t me = MyCharacter();
        if (lookOver_ || (me != 0x072B3FF4u && me != 0xD058819Fu)) return;
        std::int32_t inv = -1;
        std::vector<WardItem> items;
        std::string why;
        if (!ReadWardrobe(ctx_.ped, me, &inv, &items, &why)) return;
        const WardItem* piece = nullptr;
        for (const WardItem& w : items)
            if (on && w.item == on && (!piece || w.worn)) piece = &w;
        if (on && !piece) return;  // not owned: a look only, the wardrobe stays as it is
        for (const WardItem& w : items) {
            const MenyooItem* g = Garment(w.item);
            if (w.worn && &w != piece && !WardBody(w.item) &&
                ((g && std::find(cats.begin(), cats.end(), g->category) != cats.end()) || (piece && w.slot == piece->slot)))
                WardEquip(inv, w.guid, false);
        }
        if (piece && !piece->worn) WardEquip(inv, piece->guid, true);
    }
    void WearGarment(std::uint32_t item) {
        const MenyooItem* g = Garment(item);
        if (!g || !Valid(ctx_.ped)) return;
        StartLook();
        ++lookEdits_;
        triedItem_ = item;
        const std::vector<std::uint32_t> cats = clothes::Replaces(g->category);
        TakeOff(cats);
        WardrobeFollows(cats, item);
        look_[g->category] = item;
        itemQueue_.push_back({item, true, "Item on."});  // stacked: alone it would replace the whole look (2026-12-08)
        itemQueueDone_ = "Item on.";
        char b[120];
        std::snprintf(b, sizeof(b), "trainer: change clothes: 0x%08X on (category 0x%08X)", item, g->category);
        Log(b);
        Notify(GarmentName(*g));
    }
    void TakeOffKind(int kind) {
        StartLook();
        ++lookEdits_;
        std::vector<std::uint32_t> cats;
        for (std::uint32_t c : clothes::kKinds[kind].cats) if (c) cats.push_back(c);
        TakeOff(cats);
        WardrobeFollows(cats, 0);
        Notify("Taken off.");
    }
    void UndoClothes() {
        if (!lookOn_ || !lookEdits_ || !Same(lookPed_, ctx_.ped)) { Notify("Nothing changed yet."); return; }
        itemQueue_.clear();
        const Outfit before = lookBefore_;
        if (before.hash) { WearOutfit(ctx_, before.hash); return; }
        if (before.items.empty()) { Notify("Can't read your clothes."); return; }
        WearWornOutfit(before);
    }
    void BuildClothes(shvi::ui::Menu& menu, shvi::ui::Page& at) {
        clothPages_.clear();
        clothHome_ = nullptr;
        tryPage_ = nullptr;
        if (!exists_("VI_PED_EQUIP_METAPED_ITEM") || !exists_("VI_PED_REMOVE_CATEGORIES")) return;
        shvi::ui::Page& home = menu.AddPage("Change clothes");
        clothHome_ = &home;
        at.Section("Clothes").Submenu("Change clothes", home).Icon("icons/appearance")
            .Hint("Pick piece by piece: T-shirts, trousers, dresses, shoes, hair, glasses. Enter puts it on.");
        home.Toggle("Try on while browsing", &settings.tryOn, [this] { SaveSettings(); })
            .Hint("On: stop on a piece for a moment and it is put on by itself. Off: Enter puts it on.");
        home.Button("Back to the clothes from before", [this] { UndoClothes(); }).Hint("Undoes every piece changed here.");
        home.Button("Save this outfit", [this] { SaveWornOutfit(); }).Hint("Kept under My saved outfits.");
        for (int k = 0; k < static_cast<int>(std::size(clothes::kKinds)); ++k) {
            const clothes::ClothKind& kind = clothes::kKinds[k];
            shvi::ui::Page& p = menu.AddPage(kind.title);
            p.Searchable();
            ClothPage c;
            c.page = &p;
            c.kind = k;
            clothPages_.push_back(std::move(c));
            if (*kind.section) home.Section(kind.section);
            home.Submenu(kind.title, p).Hint("Type a colour or a word to narrow the list.");
        }
    }
    void FillClothes(ClothPage& c, char who) {
        c.filled = who;
        shvi::ui::Page& p = *c.page;
        const clothes::ClothKind& kind = clothes::kKinds[c.kind];
        std::vector<const MenyooItem*> by[clothes::kColourCount + 1];
        for (const MenyooItem& it : kMenyooWardrobe)
            if (it.category && (it.category == kind.cats[0] || it.category == kind.cats[1]) && (who == 'U' || it.gender == 'U' || it.gender == who))
                by[clothes::ColourOf(it.name)].push_back(&it);
        const int chosen = c.colour > 0 && c.colour <= static_cast<int>(c.colours.size()) ? c.colours[static_cast<std::size_t>(c.colour - 1)] : -1;
        c.colours.clear();
        c.colour = 0;
        std::vector<std::string> names{"All colours"};
        for (int i = 0; i <= clothes::kColourCount; ++i) {
            if (by[i].empty()) continue;
            c.colours.push_back(i);
            if (i == chosen) c.colour = static_cast<int>(c.colours.size());
            names.emplace_back(i < clothes::kColourCount ? clothes::kColours[i].en : "No colour named");
        }
        p.Clear();
        if (c.colours.empty()) {
            p.Button("Nothing here for this character", nullptr).Dim();
            return;
        }
        const std::size_t slot = static_cast<std::size_t>(&c - clothPages_.data());
        const int k = c.kind;
        p.Button("Take this off", [this, k] { TakeOffKind(k); }).Hint("Wear nothing of this kind.");
        if (c.colours.size() > 1)
            p.Choice("Colour", &c.colour, names, [this, slot] { if (slot < clothPages_.size()) clothPages_[slot].filled = 0; })
                .Hint("Show one colour only.");
        for (int i : c.colours) {
            if (c.colour && i != c.colours[static_cast<std::size_t>(c.colour - 1)]) continue;
            p.Section(i < clothes::kColourCount ? clothes::kColours[i].en : "No colour named");
            for (const MenyooItem* it : by[i]) {
                const std::uint32_t id = it->item;
                p.Button(GarmentName(*it), [this, id] { WearGarment(id); }).Id(id).AlsoFind(it->name)
                    .TagFn([this, id] { return Wearing(id) ? std::string("Wearing") : std::string(); })
                    .Hint("Enter: puts it on. Type a colour or a word to narrow the list.");
            }
        }
        p.Refilter();
    }
    // Fills the page that is open (thousands of garments: only then), and puts on what the cursor rests on.
    void StepClothes(std::uint32_t now) {
        if (!menu_ || !clothHome_ || !menu_->IsOpen() || !Valid(ctx_.ped)) { tryPage_ = nullptr; return; }
        const shvi::ui::Page* cur = &menu_->Current();
        if (cur == clothHome_ || shopState_ == 1) StepShopNames();
        const auto c = std::find_if(clothPages_.begin(), clothPages_.end(), [&](const ClothPage& x) { return x.page == cur; });
        if (c == clothPages_.end()) {
            if (cur == clothHome_ && tryPage_ != cur) StartLook();
            tryPage_ = cur == clothHome_ ? cur : nullptr;
            return;
        }
        const char who = PlayedGender();
        if (c->filled != who) {
            FillClothes(*c, who);
            StartLook();
        }
        const auto& rows = cur->Items();
        const int at = menu_->Cursor();
        const std::uint32_t item = at >= 0 && at < static_cast<int>(rows.size()) ? rows[static_cast<std::size_t>(at)].id : 0u;
        if (tryPage_ != cur || item != tryItem_) {
            if (tryPage_ != cur) triedItem_ = item;  // the row the page opens on is not put on by itself
            tryPage_ = cur;
            tryItem_ = item;
            trySince_ = now;
            return;
        }
        if (settings.tryOn && item && item != triedItem_ && itemQueue_.empty() && now - trySince_ >= 400 && !Wearing(item)) WearGarment(item);
    }
    void SaveWornOutfit() {
        LoadOutfits();
        const std::uint32_t me = MyCharacter();
        std::int32_t inv = -1;
        std::vector<WardItem> items;
        std::string why;
        Outfit o;
        o.who = me;
        if (lookOn_ && lookEdits_ && Same(lookPed_, ctx_.ped)) {  // put together on Change clothes
            if (lookOver_) { Notify("Pieces over a ready-made outfit can't be saved: start from your own clothes."); return; }
            o.items = LookItems();
        } else {
            if (!ReadWardrobe(ctx_.ped, me, &inv, &items, &why)) { Notify("Can't read your clothes: " + why); return; }
            for (const WardItem& w : items)
                if (w.worn && !WardBody(w.item)) o.items.push_back(w.item);
        }
        if (o.items.empty()) { Notify("You aren't wearing anything to save"); return; }
        std::sort(o.items.begin(), o.items.end());
        for (const Outfit& x : outfits_)
            if (x.who == o.who && x.items == o.items) { Notify("This outfit is already saved"); return; }
        char label[96];
        std::snprintf(label, sizeof(label), "%s, saved %zu", CharacterName(me), outfits_.size() + 1);
        o.label = label;
        outfits_.push_back(o);
        const std::string path = OutfitsFile();
        if (!path.empty())
            if (std::FILE* f = std::fopen(path.c_str(), "a")) {
                std::fprintf(f, "wear 0x%08X ", o.who);
                for (std::size_t k = 0; k < o.items.size(); ++k) std::fprintf(f, "%s%08X", k ? "," : "", o.items[k]);
                std::fprintf(f, " %s\n", o.label.c_str());
                std::fclose(f);
            }
        RefreshOutfitChoice();
        char b[160];
        std::snprintf(b, sizeof(b), "Outfit saved: %s (%zu pieces)", label, o.items.size());
        Notify(b);
        Log(std::string("trainer: ") + b);
    }
    void WearWornOutfit(const Outfit& o) {
        lookOn_ = false;
        wornOutfit_ = 0;
        const std::uint32_t me = MyCharacter();
        if (me != o.who) {  // someone else's outfit (2026-12-15): the pieces put straight on the body you have now, look only
            std::vector<std::uint32_t> pieces(o.items.begin(), o.items.end());
            if (pieces.size() > 64) pieces.resize(64);
            std::int32_t r = -1;
            if (exists_("VI_METAPED_DRESS"))
                r = shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_METAPED_DRESS"), ctx_.ped.lo, ctx_.ped.hi, shvi_p2u(pieces.data()),
                                               static_cast<std::int32_t>(pieces.size()));
            char b[200];
            std::snprintf(b, sizeof(b), "trainer: outfit %s of %08X on %08X: dress -> %d", o.label.c_str(), o.who, me, static_cast<int>(r));
            Log(b);
            Notify(r >= 0 ? std::string(CharacterName(o.who)) + "'s outfit put on (look only: changing clothes in game undoes it)"
                          : "The game refused this outfit on this character");
            return;
        }
        std::int32_t inv = -1;
        std::vector<WardItem> items;
        std::string why;
        if (!ReadWardrobe(ctx_.ped, me, &inv, &items, &why)) { Notify("Can't read your clothes: " + why); return; }
        // A story outfit (a mission jumpsuit) would win over the wardrobe: cleared first, as Kerosene does.
        if (A::_GET_PERSCHAR_OUTFIT(me)) A::_SET_PERSCHAR_OUTFIT(me, 0);
        auto wanted = [&](std::uint32_t id) { return std::binary_search(o.items.begin(), o.items.end(), id); };
        int off = 0, on = 0, missing = 0;
        for (const WardItem& w : items)
            if (w.worn && !WardBody(w.item) && !wanted(w.item)) { WardEquip(inv, w.guid, false); ++off; }
        for (std::uint32_t id : o.items) {
            const WardItem* found = nullptr;
            for (const WardItem& w : items)
                if (w.item == id && (!found || w.worn)) found = &w;
            if (!found) { ++missing; continue; }
            if (!found->worn) { WardEquip(inv, found->guid, true); ++on; }
        }
        // The worn flags don't change the mesh: the ped is dressed in the pieces it now wears.
        std::vector<std::uint32_t> pieces(o.items.begin(), o.items.end());
        if (pieces.size() > 64) pieces.resize(64);
        std::int32_t r = -1;
        if (exists_("VI_METAPED_DRESS"))
            r = shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_METAPED_DRESS"), ctx_.ped.lo, ctx_.ped.hi, shvi_p2u(pieces.data()),
                                           static_cast<std::int32_t>(pieces.size()));
        char b[200];
        std::snprintf(b, sizeof(b), "trainer: outfit %s: %d off, %d on, %d no longer owned, dress -> %d", o.label.c_str(), off, on, missing,
                      static_cast<int>(r));
        Log(b);
        if (r == 1) Notify("Wearing " + o.label + (missing ? " (some pieces aren't in the wardrobe any more)" : ""));
        else Notify(o.label + ": changed in the wardrobe; it shows the next time your character is dressed");
    }
    std::vector<Outfit> outfits_;
    std::string OutfitsFile() const {
        const std::size_t slash = looksFile_.find_last_of("\\/");
        return slash == std::string::npos ? std::string() : looksFile_.substr(0, slash + 1) + "trainer_outfits.txt";
    }
    void LoadOutfits() {
        if (!outfits_.empty()) return;
        const std::string path = OutfitsFile();
        if (path.empty()) return;
        if (std::FILE* f = std::fopen(path.c_str(), "r")) {
            char line[1600];
            while (std::fgets(line, sizeof(line), f)) {
                unsigned h = 0;
                char label[128] = {};
                if (std::sscanf(line, "0x%x %127[^\r\n]", &h, label) >= 1 && h) { outfits_.push_back({h, label}); continue; }
                // "wear 0xCHARACTER piece,piece,... label": worn wardrobe pieces
                unsigned who = 0;
                char list[1400] = {};
                if (std::sscanf(line, "wear 0x%x %1399[0-9A-Fa-f,] %127[^\r\n]", &who, list, label) >= 2 && who) {
                    Outfit o;
                    o.who = who;
                    o.label = label;
                    for (char* t = std::strtok(list, ","); t; t = std::strtok(nullptr, ","))
                        if (const auto id = static_cast<std::uint32_t>(std::strtoul(t, nullptr, 16))) o.items.push_back(id);
                    std::sort(o.items.begin(), o.items.end());
                    if (!o.items.empty()) outfits_.push_back(std::move(o));
                }
            }
            std::fclose(f);
        }
        RefreshOutfitChoice();
    }
    void RefreshOutfitChoice() {
        Feature* m = Find("player.outfits");
        if (!m) return;
        m->options.clear();
        for (const Outfit& o : outfits_) {
            char b[160];
            if (!o.items.empty()) std::snprintf(b, sizeof(b), "%s (%zu pieces)", o.label.empty() ? "Outfit" : o.label.c_str(), o.items.size());
            else std::snprintf(b, sizeof(b), "%s (0x%08X)", o.label.empty() ? "Outfit" : o.label.c_str(), o.hash);
            m->options.emplace_back(b);
        }
        if (m->options.empty()) m->options.emplace_back("(save or collect outfits first)");
        if (m->i < 0 || m->i >= static_cast<int>(m->options.size())) m->i = 0;
        ++carsVersion_;  // rebuild the menu so the list shows
    }
    bool AddOutfit(std::uint32_t h, const std::string& label) {
        if (!h) return false;
        for (const Outfit& o : outfits_)
            if (o.hash == h) return false;
        outfits_.push_back({h, label});
        const std::string path = OutfitsFile();
        if (!path.empty())
            if (std::FILE* f = std::fopen(path.c_str(), "a")) { std::fprintf(f, "0x%08X %s\n", h, label.c_str()); std::fclose(f); }
        return true;
    }
    static std::uint32_t MyCharacter() { return static_cast<std::uint32_t>(A::VI_GET_PLAYER_CHARACTER_HASH(A::GET_PLAYER_INDEX())); }
    static const char* CharacterName(std::uint32_t h) {
        if (h == 0x072B3FF4u) return "Jason";
        if (h == 0xD058819Fu) return "Lucia";
        for (const auto& c : kCharacters)
            if (c.hash == h) return c.name;
        return "character";
    }

    // Saved looks: ped models taken from people around the player, kept in shvi\trainer_looks.txt.
    std::vector<ModelKey> looks_;
    std::string looksFile_;
    void CollectLooks(const Ctx& c) {
        Feature* m = Find("player.looks");
        if (looks_.empty()) m->options.clear();
        int added = 0;
        const ModelKey mine = ModelOf(c.ped);
        for (Ref p : Nearby(c, SHVI_ENTITY_PED, 60.0f, true)) {
            if (!A::IS_PED_HUMAN(p)) continue;
            ModelKey key = ModelOf(p);
            if (!key || key == mine || std::find(looks_.begin(), looks_.end(), key) != looks_.end()) continue;
            char e[24];
            std::snprintf(e, sizeof(e), "0x%016llX", static_cast<unsigned long long>(key));
            looks_.push_back(key);
            m->options.emplace_back(e);
            if (!looksFile_.empty())
                if (std::FILE* f = std::fopen(looksFile_.c_str(), "a")) { std::fprintf(f, "%s\n", e); std::fclose(f); }
            ++added;
        }
        if (m->options.empty()) m->options.emplace_back("(walk near people, then save)");
        if (m->i < 0 || m->i >= static_cast<int>(m->options.size())) m->i = 0;
        char b[96];
        std::snprintf(b, sizeof(b), "trainer: %d new look(s) saved, %zu in total", added, looks_.size());
        Log(b);
    }

    ModelKey SelectedModel() {
        Feature* m = Find("spawn.model");
        if (models_.empty() || m->i < 0 || m->i >= static_cast<int>(models_.size())) return 0;
        return models_[static_cast<std::size_t>(m->i)];
    }
    // Queues the model for the game's vehicle cheat; the vehicle shows up beside the player shortly after
    // (no handle, not seated; the previous cheat vehicle goes away).
    struct Car {
        ModelKey key = 0;
        std::string name, make;
        std::string brand;         // the heading it is listed under (the make, or the real one)
        std::string gameName, en;  // the game's name (its language) and the English one (empty when not known)
        int type = -1;
        const std::string& ClassName() const { return en.empty() ? gameName : en; }  // what CarClass reads
    };
public:
    // Car classes, from the display name: the catalog gives make and name only. A year up to 1999 in the
    // name ("Enduro (1972)") makes it a classic; otherwise the first class whose word starts the name (or,
    // for services, appears in it) wins. Names not matched are "Other cars" (see shvi\trainer_catalog.txt).
    struct CarClassDef {
        const char* title;
        std::vector<const char*> words;
    };
    static const std::vector<CarClassDef>& CarClasses() {
        static const std::vector<CarClassDef> k = {
            {"Super", {"adder", "autarch", "cheetah", "deveste", "emerus", "entity", "furia", "ignus", "infernus", "krieger", "nero",
                       "osiris", "pfister", "reaper", "t20", "tempesta", "tezeract", "thrax", "torero", "turismo", "tyrant", "vacca",
                       "vagner", "x80", "zentorno", "zeno", "pmp 700", "zorrusso", "visione", "xa-21", "sc1", "fmj", "prototipo", "taipan", "cyclone"}},
            {"Sports", {"banshee", "carbonizzare", "comet", "coquette", "drafter", "elegy", "feltzer", "furore", "futo", "itali",
                        "jester", "jugular", "kuruma", "massacro", "neon", "ninef", "9f", "pariah", "penumbra", "raiden", "rapid gt",
                        "schlagen", "schwartzer", "sentinel xs", "specter", "sultan", "surano", "verlierer", "vectre", "euros",
                        "growler", "calico", "remus", "zr350", "buffalo s", "omnis", "flash gt", "paragon", "locust", "neo",
                        "8f drafter", "sugoi", "fr36", "cypher", "vitello", "akane", "schutzen"}},
            {"Muscle", {"blade", "buccaneer", "chino", "clique", "deviant", "dominator", "dukes", "ellie", "faction", "gauntlet",
                        "hellfire", "hermes", "hotknife", "hustler", "impaler", "moonbeam", "nightshade", "phoenix", "picador",
                        "ruiner", "sabre", "slamvan", "stallion", "tampa", "tulip", "vamos", "vigero", "virgo", "voodoo",
                        "yosemite", "buffalo", "greenwood", "eudora", "weevil custom", "broadway", "manana", "lowline", "shifter"}},
            {"Coupes", {"cognoscenti cabrio", "exemplar", "f620", "felon", "jackal", "oracle", "previon", "sentinel", "windsor",
                        "zion", "kanjo sj", "postlude"}},
            {"Sedans", {"asterope", "cinquemila", "cognoscenti", "deity", "emperor", "fugitive", "glendale", "ingot", "intruder",
                        "premier", "primo", "regina", "romero", "schafter", "stafford", "stanier", "stratum", "stretch", "super diamond",
                        "superd", "surge", "tailgater", "warrener", "washington", "rhinehart", "chavos", "spritz", "dorado", "v-str",
                        "animus"}},
            {"Compacts", {"asbo", "blista", "brioso", "club", "dilettante", "issi", "kanjo", "panto", "prairie", "rhapsody",
                          "weevil", "minimus", "greta", "iota"}},
            {"SUVs", {"astron", "baller", "cavalcade", "contender", "dubsta", "fq 2", "granger", "gresley", "habanero", "huntley",
                      "jubilee", "landstalker", "mesa", "novak", "patriot", "radius", "rebla", "rocoto", "seminole", "serrano",
                      "squaddie", "toros", "xls", "aleutian", "baller st", "vivanite", "sojourn", "allander", "apoc"}},
            {"Off-road", {"bandito", "bf injection", "bifta", "blazer", "bodhi", "brawler", "caracara", "draugur", "dune",
                          "everon", "freecrawler", "hellion", "kalahari", "kamacho", "outlaw", "rancher", "rebel", "riata",
                          "sandking", "trophy", "vagrant", "winky", "yosemite rancher", "bogan", "ratel", "4x4 caracara", "swamp blaster", "montagne",
                          "marshall", "reclaimer", "blast", "voiture en kit"}},
            {"Vans", {"bison", "bobcat", "boxville", "burrito", "camper", "journey", "minivan", "paradise", "pony", "rumpo",
                      "speedo", "surfer", "youga", "gang burrito", "transient"}},
            {"Trucks and work", {"airtug", "benson", "biff", "brickade", "bulldozer", "caddy", "cutter", "docktug", "dump",
                                 "flatbed", "forklift", "handler", "hauler", "mixer", "mower", "mule", "packer", "phantom",
                                 "pounder", "ripley", "rubble", "scrap", "stockade", "tiptruck", "tow", "tractor", "trash",
                                 "utility", "garbage", "cement", "brigade", "ridgway", "guardian", "d7700", "wastelander",
                                 "fieldmaster", "benson", "stockade"}},
            {"Emergency", {"police", "sheriff", "ambulance", "fire", "fbi", "riot", "ranger", "lifeguard", "paramedic", "cop",
                           "patrol", "trooper", "swat", "coroner"}},
            {"Buses and taxis", {"bus", "coach", "taxi", "airbus", "shuttle", "limo"}},
            {"Military", {"apc", "barracks", "crusader", "rhino", "insurgent", "half-track", "halftrack", "tank", "army"}},
        };
        return k;
    }
    static std::string Lower(std::string t) {
        for (char& ch : t) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        return t;
    }
    // `w` as a whole word of `n` ("fire" in "Fire Truck", not in "Hellfire")
    static bool HasWord(const std::string& n, const char* w) {
        const std::size_t len = std::strlen(w);
        for (std::size_t i = n.find(w); i != std::string::npos; i = n.find(w, i + 1)) {
            const bool startOk = i == 0 || !std::isalnum(static_cast<unsigned char>(n[i - 1]));
            const bool endOk = i + len == n.size() || !std::isalnum(static_cast<unsigned char>(n[i + len]));
            if (startOk && endOk) return true;
        }
        return false;
    }
    static const char* CarClass(const std::string& displayName, const std::string& make = std::string()) {
        const std::string n = Lower(displayName), mk = Lower(make);
        if (n.empty()) return "Other cars";
        // by a word anywhere (the game's names follow its language: "Remorque", "Camion de pompiers")
        static const std::vector<std::pair<const char*, std::vector<const char*>>> kWords = {
            {"Trailers", {"remorque", "trailer", "anhanger", "rimorchio", "remolque"}},
            {"Emergency", {"police", "sheriff", "ambulance", "fire", "pompiers", "fbi", "riot", "ranger", "lifeguard", "paramedic",
                           "cop", "patrol", "trooper", "swat", "coroner", "polizei", "policia", "polizia"}},
            {"Buses and taxis", {"bus", "coach", "taxi", "airbus", "shuttle", "limo", "dashound"}},
            {"Military", {"apc", "barracks", "crusader", "rhino", "insurgent", "half-track", "halftrack", "tank", "army"}},
            {"Trucks and work", {"camion", "tracteur", "tractor", "pelleteuse", "tractopelle", "chariot", "forklift", "lifta",
                                 "tombereau", "dumper", "excavator", "bulldozer", "mower", "harvester"}},
        };
        for (const auto& [cls, words] : kWords)
            for (const char* w : words)
                if (HasWord(n, w)) return cls;
        // work brands
        for (const char* w : {"hvy", "mtl", "jack sheepe", "stanley", "jobuilt", "hauners"})
            if (mk == w) return "Trucks and work";
        // the longest known name the display name starts with
        const CarClassDef* best = nullptr;
        std::size_t bestLen = 0;
        for (const CarClassDef& d : CarClasses())
            for (const char* w : d.words) {
                const std::size_t len = std::strlen(w);
                if (n.compare(0, len, w) == 0 && (n.size() == len || !std::isalnum(static_cast<unsigned char>(n[len]))) && len > bestLen) {
                    best = &d;
                    bestLen = len;
                }
            }
        // a truck, van or off-roader stays one whatever its year (Benson (1997), Rancher (1986))
        if (best && (!std::strcmp(best->title, "Trucks and work") || !std::strcmp(best->title, "Vans") ||
                     !std::strcmp(best->title, "Off-road")))
            return best->title;
        // a year from 1900 to 1999 in the name: "Enduro (1972)", "Golfer de 1932"
        for (std::size_t i = 0; i + 4 <= n.size(); ++i) {
            if (i > 0 && std::isdigit(static_cast<unsigned char>(n[i - 1]))) continue;
            if (n[i] != '1' || n[i + 1] != '9' || !std::isdigit(static_cast<unsigned char>(n[i + 2])) ||
                !std::isdigit(static_cast<unsigned char>(n[i + 3])))
                continue;
            if (i + 4 < n.size() && std::isdigit(static_cast<unsigned char>(n[i + 4]))) continue;
            return "Classics";
        }
        return best ? best->title : "Other cars";
    }
    static std::vector<std::string> CarClassOrder() {
        std::vector<std::string> o;
        for (const CarClassDef& d : CarClasses()) {
            o.push_back(d.title);
            if (o.size() == 3) o.push_back("Classics");  // after Super, Sports, Muscle
        }
        o.push_back("Trailers");
        o.push_back("Other cars");
        return o;
    }
private:
    // The game's vehicle types (VI_VEHICLE_CATALOG_TYPE), grouped as the menu shows them.
    struct VehicleKind {
        const char* name;
        std::vector<int> types;
    };
    static const std::vector<VehicleKind>& Kinds() {
        static const std::vector<VehicleKind> k = {{"Cars", {0}},       {"Motorbikes", {7}}, {"Bicycles", {8}},     {"Quad bikes", {2}},
                                            {"Helicopters", {5}}, {"Planes", {1}},     {"Boats", {9, 10, 11}}, {"Trains", {12, 13}}};
        return k;
    }
    static const char* KindName(int type) {
        for (const VehicleKind& k : Kinds())
            if (std::find(k.types.begin(), k.types.end(), type) != k.types.end()) return k.name;
        return "Other";
    }
    // The game's vehicle catalog through ScriptHook (VI_VEHICLE_CATALOG): asked once, read on the game's
    // cheat-input job, kept for the session. carsVersion_ changes when it arrives so the menu is rebuilt.
    void PollCatalog() {
        if (!cars_.empty() || catalogGone_) return;
        static const std::uint64_t kCount = shvi::sdk::EngineHash("VI_VEHICLE_CATALOG");
        if (!shvi::native_exists(kCount)) return;
        const int n = static_cast<int>(static_cast<std::int64_t>(shvi::invoke<std::uint64_t>(kCount)));
        if (n == -2) {
            catalogGone_ = true;
            Log("trainer: this game build has no vehicle catalog; Spawn > Model still works");
            return;
        }
        if (n <= 0) return;  // being read; asked again at the next refresh
        static const std::uint64_t kKey = shvi::sdk::EngineHash("VI_VEHICLE_CATALOG_KEY"),
                                   kName = shvi::sdk::EngineHash("VI_VEHICLE_CATALOG_NAME"),
                                   kMake = shvi::sdk::EngineHash("VI_VEHICLE_CATALOG_MAKE"),
                                   kType = shvi::sdk::EngineHash("VI_VEHICLE_CATALOG_TYPE");
        const bool haveType = shvi::native_exists(kType);
        auto str = [](std::uint64_t p) { return p ? std::string(reinterpret_cast<const char*>(p)) : std::string(); };
        for (int i = 0; i < n; ++i) {
            Car c;
            c.key = shvi::invoke<std::uint64_t>(kKey, i);
            c.gameName = str(shvi::invoke<std::uint64_t>(kName, i));
            c.make = str(shvi::invoke<std::uint64_t>(kMake, i));
            c.en = EnglishCarName(c.key, c.make);
            if (haveType) c.type = static_cast<int>(static_cast<std::int32_t>(shvi::invoke<std::uint64_t>(kType, i)));
            if (c.key) cars_.push_back(std::move(c));
        }
        NameCars();
        ++carsVersion_;
        // the list as the game names it, with the class the menu gave each car: kept next to the favourites,
        // to sort the "Other cars" properly later
        if (!favFile_.empty()) {
            const std::size_t slash = favFile_.find_last_of("\\/");
            const std::string path = (slash == std::string::npos ? std::string() : favFile_.substr(0, slash + 1)) + "trainer_catalog.txt";
            if (std::FILE* f = std::fopen(path.c_str(), "w")) {
                std::fprintf(f, "# type\tclass\tmake\tname\tkey\n");
                for (const Car& c : cars_)
                    std::fprintf(f, "%d\t%s\t%s\t%s\t0x%016llX\n", c.type, c.type == 0 ? CarClass(c.ClassName(), c.make) : KindName(c.type),
                                 c.make.c_str(), c.gameName.c_str(), static_cast<unsigned long long>(c.key));
                std::fclose(f);
            }
        }
        char b[96];
        std::snprintf(b, sizeof(b), "trainer: %zu vehicles in the catalog", cars_.size());
        Log(b);
    }
    // What the menu calls each vehicle (2026-12-22, Malu: "troque o nome dos carros pra carros que eles parecem na vida
    // real"): the real one it looks like, with the game's name under it, or the game's own (Settings > Vehicle names).
    static const RealVehicleName* RealName(ModelKey key) {
        const RealVehicleName* e = std::end(kRealVehicleNames);
        const RealVehicleName* it = std::lower_bound(std::begin(kRealVehicleNames), e, key, [](const RealVehicleName& v, ModelKey k) { return v.key < k; });
        return it != e && it->key == key ? it : nullptr;
    }
    void NameCars() {
        for (Car& c : cars_) {
            const RealVehicleName* r = settings.realNames ? RealName(c.key) : nullptr;
            c.name = r ? std::string(r->make) + " " + r->name : settings.language == "en" && !c.en.empty() ? c.en : c.gameName;
            c.brand = r ? r->make : c.make;
        }
        auto order = [](const Car& c) {  // by heading, the ones without a name or a make last
            return std::make_tuple(c.name.empty(), c.brand.empty(), shvi::ui::Page::Fold(c.brand), shvi::ui::Page::Fold(c.name));
        };
        std::stable_sort(cars_.begin(), cars_.end(), [&](const Car& a, const Car& b) { return order(a) < order(b); });
    }
    // The game's own name of a vehicle listed under a real one ("" when it is listed under its own).
    std::string GameName(const Car& c) const {
        if (!settings.realNames || !RealName(c.key)) return {};
        const std::string& n = settings.language == "en" && !c.en.empty() ? c.en : c.gameName;
        return c.make.empty() ? n : c.make + " " + n;
    }
    // "Police Buffalo" -> "Police: Dodge Charger (2019)".
    std::string PoliceName(int i) const {
        const RealVehicleName* r = settings.realNames ? RealName(kPoliceCars[i].model) : nullptr;
        if (!r) return kPoliceCars[i].name;
        const std::string_view own = kPoliceCars[i].name;
        for (const char* what : {"Police", "Coast Guard", "Military", "Taxi"})
            if (own.substr(0, std::strlen(what)) == what) return shvi::ui::Tr(what) + ": " + r->make + " " + r->name;
        return kPoliceCars[i].name;
    }
    // Vehicles: "All vehicles" then one page per kind that has any, each searchable and split by make.
    void BuildVehiclePages(shvi::ui::Menu& menu, shvi::ui::Page& page) {
        favPage_ = nullptr;  // the previous menu's page is gone
        savedPage_ = nullptr;
        if (cars_.empty()) {
            page.Button(catalogGone_ ? "No vehicle catalog in this game build" : "Reading the game's vehicle list...", nullptr)
                .Dim()
                .Hint(catalogGone_ ? "Spawn > Model still spawns the listed models." : "It appears once the game has loaded.");
            return;
        }
        auto count = [](std::size_t n) { return std::to_string(n); };
        {
            shvi::ui::Page& fav = menu.AddPage("Favorites");
            fav.Searchable();
            favPage_ = &fav;
            FillFavorites(fav);
            page.Submenu("Favorites", fav)
                .TagFn([this] { return std::to_string(favs_.size()); })
                .Hint("Your favourite vehicles. Right on any vehicle adds or removes it.");
        }
        {
            shvi::ui::Page& saved = menu.AddPage("Saved vehicles");
            saved.Searchable();
            savedPage_ = &saved;
            FillSavedVehicles(saved);
            page.Submenu("Saved vehicles", saved)
                .TagFn([this] { return std::to_string(carLooks_.size()); })
                .Hint("Cars you saved, with every part. Spawn them again any time.");
        }
        {
            shvi::ui::Page& all = menu.AddPage("All vehicles");
            all.Searchable();
            FillVehicles(all, [](const Car&) { return true; }, true);
            page.Submenu("All vehicles", all).Tag(count(cars_.size()), TagCount()).Hint("Every vehicle, by make. Type to search.");
        }
        {
            // Cars by class: Super, Sports, Muscle, Classics... each by make, searchable
            shvi::ui::Page& byClass = menu.AddPage("Cars by class");
            std::size_t total = 0;
            for (const std::string& cls : CarClassOrder()) {
                std::size_t n = 0;
                for (const Car& c : cars_) n += (c.type == 0 && cls == CarClass(c.ClassName(), c.make)) ? 1 : 0;
                if (!n) continue;
                total += n;
                shvi::ui::Page& p = menu.AddPage(cls);
                p.Searchable();
                FillVehicles(p, [cls](const Car& c) { return c.type == 0 && cls == CarClass(c.ClassName(), c.make); }, false);
                byClass.Submenu(cls, p).Tag(count(n), TagCount()).Hint(cls == "Other cars" ? "Cars the menu could not sort yet." : "By make.");
            }
            if (total) page.Submenu("Cars by class", byClass).Tag(count(total), TagCount()).Hint("Super, sports, muscle, classics, SUVs, vans...");
        }
        {
            // Police & military: the police / service versions (a plain model on its police preset), then the army's.
            shvi::ui::Page& pm = menu.AddPage("Police & military");
            pm.Section("Police and service");
            for (int i = 0; i < static_cast<int>(std::size(kPoliceCars)); ++i)
                pm.Button(PoliceName(i), [this, i] { SpawnPoliceVersion(i); })
                    .Under(PoliceName(i) == kPoliceCars[i].name ? std::string() : shvi::ui::Tr(kPoliceCars[i].name))
                    .AlsoFind(kPoliceCars[i].name).Image(PolicePhoto(kPoliceCars[i]))
                    .Hint("Each spawn takes the next version (livery, lightbar).");
            for (std::size_t i = 0; i < presetCars_.size(); ++i)
                if (presetCars_[i].kind == "service")
                    pm.Button(presetCars_[i].name, [this, i] { SpawnPresetCar(i); })
                        .Detail(presetCars_[i].base)
                        .Hint(presetCars_[i].presets.size() > 1 ? "Each spawn takes the next version (from shvi\\trainer_presets.txt)."
                                                                : "The game's own version of this car (from shvi\\trainer_presets.txt).");
            std::size_t army = 0;
            for (const Car& c : cars_) army += (c.type == 0 && std::string("Military") == CarClass(c.ClassName(), c.make)) ? 1 : 0;
            if (army) {
                shvi::ui::Page& mil = menu.AddPage("Military");
                mil.Searchable();
                FillVehicles(mil, [](const Car& c) { return c.type == 0 && std::string("Military") == CarClass(c.ClassName(), c.make); }, false);
                pm.Section("Military");
                pm.Submenu("Military vehicles", mil).Tag(count(army), TagCount());
            }
            page.Submenu("Police & military", pm).Tag(count(std::size(kPoliceCars) + PresetCount("service") + army), TagCount()).Hint("Police, service and army vehicles.");
        }
        if (PresetCount("unique") || PresetCount("mission")) {
            // The game's unique vehicles: a base model with its preset (paint, parts), by base car, searchable.
            shvi::ui::Page& uq = menu.AddPage("Unique vehicles");
            uq.Searchable();
            for (const char* kind : {"unique", "mission"}) {
                std::vector<std::size_t> order;
                for (std::size_t i = 0; i < presetCars_.size(); ++i)
                    if (presetCars_[i].kind == kind) order.push_back(i);
                if (order.empty()) continue;
                std::stable_sort(order.begin(), order.end(), [this](std::size_t a, std::size_t b) {
                    return presetCars_[a].name < presetCars_[b].name;
                });
                uq.Section(std::string(kind) == "unique" ? "Unique vehicles" : "Mission versions (no name in the game)");
                for (std::size_t i : order)
                    uq.Button(presetCars_[i].name, [this, i] { SpawnPresetCar(i); })
                        .Detail(presetCars_[i].base)
                        .Hint("Spawns the base car with the game's preset for this vehicle (paint, parts). Type to search.");
            }
            page.Submenu("Unique vehicles", uq).Tag(count(PresetCount("unique") + PresetCount("mission")), TagCount())
                .Hint("The game's named unique vehicles and mission versions, from shvi\\trainer_presets.txt.");
        }
        std::vector<std::string> kinds;
        for (const VehicleKind& k : Kinds()) kinds.push_back(k.name);
        kinds.push_back("Other");
        for (const std::string& kind : kinds) {
            std::size_t n = 0;
            for (const Car& c : cars_) n += kind == KindName(c.type) ? 1 : 0;
            if (!n) continue;
            shvi::ui::Page& p = menu.AddPage(kind);
            p.Searchable();
            FillVehicles(p, [kind](const Car& c) { return kind == KindName(c.type); }, false);
            page.Submenu(kind, p).Tag(count(n), TagCount()).Hint(kind == "Other" ? "Trailers and vehicles of a type the trainer does not know."
                                                                              : "By make.");
        }
        page.Section("Spawning");
        page.Toggle("Get in after spawning", &settings.getIn, [this] { SaveSettings(); })
            .Hint("Puts you in the driver's seat once the vehicle appears. From another vehicle, it is left next to you.");
        page.Toggle("Keep the previous vehicle", &settings.keepPrevious)
            .Hint("Off: a new vehicle replaces the last one the menu spawned (unless you sit in it). On: up to the spawn limit stay.");
        page.Int("Spawn limit", &settings.spawnLimit, 2, 50, 1, [this] { SaveSettings(); })
            .Hint("With Keep the previous vehicle on: the most spawned vehicles kept. One more deletes the oldest (never the one you're in). Kerosene.");
        page.Toggle("Bring it to me, on its wheels", &settings.spawnOnRoad, [this] { SaveSettings(); })
            .Hint("Spawned on foot: the vehicle comes to where you stood (in it) or in front of you (further for big ones: trucks, planes), on the ground.");
        page.Toggle("Mark it as mine (no tracker, not stolen)", &settings.ownSpawned, [this] { SaveSettings(); })
            .Hint("A spawned vehicle is yours: no wanted level for taking it, no tracker, alarm off. Kept that way while you drive it.");
        page.Button("Mark the vehicle I'm in as mine", [this] { Activate("veh.own"); })
            .Hint("For a vehicle you took or spawned before: not stolen, no tracker, no police for it. Kept that way while you drive it.");
        page.Button("Delete my last spawned vehicle", [this] { DeleteLastSpawned(); })
            .Hint("Removes the last vehicle the menu spawned, if you are not in it.");
    }
    template <class Keep>
    void FillVehicles(shvi::ui::Page& page, Keep keep, bool showKind) {
        std::string section = "\x01";
        for (const Car& c : cars_) {
            if (!keep(c)) continue;
            const std::string heading = c.name.empty() ? "Unnamed models" : c.brand.empty() ? "Other" : c.brand;
            if (heading != section) {
                page.Section(heading);
                section = heading;
            }
            char hex[24];
            std::snprintf(hex, sizeof(hex), "0x%016llX", static_cast<unsigned long long>(c.key));
            const ModelKey key = c.key;
            const std::string game = GameName(c);
            std::string detail = game.empty() ? c.make : std::string();
            if (showKind) detail = detail.empty() ? shvi::ui::Tr(KindName(c.type)) : detail + "  -  " + shvi::ui::Tr(KindName(c.type));
            page.Button(c.name.empty() ? hex : c.name, [this, key] { CheatVehicle(key); })
                .Under(game).AlsoFind(c.make + " " + c.gameName + " " + c.en).Image(HavePhoto(VehiclePhoto(key)) ? VehiclePhoto(key) : std::string())
                .Detail(detail)
                .OnSide([this, key](int) { ToggleFavorite(key); })
                .TagFn([this, key] { return IsFavorite(key) ? std::string(kHeart) : std::string(); }, true)
                .Hint("Enter: spawns it.  Right: favourite.  Type to search, Backspace erases.");
        }
    }
    const Car* FindCar(ModelKey key) const {
        for (const Car& c : cars_)
            if (c.key == key) return &c;
        return nullptr;
    }
    static std::string Hex(ModelKey key) {
        char hex[24];
        std::snprintf(hex, sizeof(hex), "0x%016llX", static_cast<unsigned long long>(key));
        return hex;
    }

    // Favourite vehicles: Right on a vehicle row adds or removes it; kept in shvi\trainer_favorites.txt.
    // A pink heart marks a favourite (U+2665: Segoe UI and Arial Narrow, the menu's faces, have it).
    static constexpr const char* kHeart = "\xE2\x99\xA5";
    struct Fav {
        ModelKey key = 0;
        std::string name;
    };
    void FillFavorites(shvi::ui::Page& page) {
        if (favs_.empty()) {
            page.Button("No favourites yet", nullptr).Dim().Hint("On a vehicle, press Right (D-pad right on a controller) to add it here.");
            return;
        }
        for (const Fav& f : favs_) {
            const Car* c = FindCar(f.key);
            std::string name = c ? (c->name.empty() ? Hex(f.key) : c->name) : (f.name.empty() ? Hex(f.key) : f.name);
            const std::string game = c ? GameName(*c) : std::string();
            std::string detail = c ? (c->make.empty() || !game.empty() ? shvi::ui::Tr(KindName(c->type)) : c->make + "  -  " + shvi::ui::Tr(KindName(c->type))) : std::string();
            const ModelKey key = f.key;
            page.Button(name, [this, key] { CheatVehicle(key); })
                .Under(game)
                .Image(HavePhoto(VehiclePhoto(key)) ? VehiclePhoto(key) : std::string())
                .Detail(detail)
                .OnSide([this, key](int) { ToggleFavorite(key); })
                .TagFn([] { return std::string(kHeart); }, true)
                .Hint("Enter: spawns it.  Right: removes it from the favourites.");
        }
    }
    void RefillFavorites() {
        favDirty_ = false;
        if (!favPage_) return;
        favPage_->Clear();
        FillFavorites(*favPage_);
        favPage_->Refilter();
    }
    void LoadFavorites() {
        favs_.clear();
        std::FILE* f = favFile_.empty() ? nullptr : std::fopen(favFile_.c_str(), "r");
        if (!f) return;
        char line[256];
        while (std::fgets(line, sizeof(line), f)) {
            unsigned long long key = 0;
            int used = 0;
            if (line[0] == '#' || std::sscanf(line, "%llx%n", &key, &used) != 1 || !key) continue;
            std::string name = line + used;
            while (!name.empty() && (name.front() == ' ' || name.front() == '\t')) name.erase(name.begin());
            while (!name.empty() && (name.back() == '\n' || name.back() == '\r' || name.back() == ' ')) name.pop_back();
            if (!IsFavorite(key)) favs_.push_back({key, name});
        }
        std::fclose(f);
    }
    void SaveFavorites() const {
        if (favFile_.empty()) return;
        std::FILE* f = std::fopen(favFile_.c_str(), "w");
        if (!f) return;
        std::fprintf(f, "# FRO Trainer favourite vehicles: 64-bit model key, then the name.\n");
        for (const Fav& v : favs_) std::fprintf(f, "%s  %s\n", Hex(v.key).c_str(), v.name.c_str());
        std::fclose(f);
    }

    // A vehicle the game's cheat just made: it can appear in the air or against a roof. Set on its wheels
    // (SET_VEHICLE_ON_GROUND_PROPERLY, the call of Vehicle > Set on wheels, which worked in the 2026-12-04 test)
    // and marked as the player's, kPlaceDelayMs after the player was put in it, never in the same tick.
    // No road lookup: GET_CLOSEST_VEHICLE_NODE_WITH_HEADING faulted inside the game on 2026-12-04 18:28 and
    // the game stopped drawing a second later (a fault there can leave the game's own locks held).
    static constexpr std::uint32_t kPlaceDelayMs = 800;
    // Spawned on foot, the vehicle (with the player now in it) is first brought to where the player stood:
    // open ground the player was standing on. The cheat put it in a wall, 6 m up and further away on
    // 2026-12-04 18:32. Moving the vehicle the player sits in is the teleport that works.
    Ref placeVeh_{};
    std::uint32_t placeAt_ = 0;
    bool placeBring_ = false;
    Vec3 placeTo_{};
    float placeHeading_ = 0.0f;
    void QueuePlace(Ref v, bool bring = false, Vec3 to = {}, float heading = 0.0f, std::uint32_t delayMs = kPlaceDelayMs) {
        placeVeh_ = v;
        placeAt_ = clock_() + delayMs;
        placeBring_ = bring && OnMap(to) && (to.x != 0.0f || to.y != 0.0f);
        placeTo_ = to;
        placeHeading_ = heading;
    }
    void StepPlace(std::uint32_t now) {
        if (!Valid(placeVeh_) || static_cast<std::int32_t>(now - placeAt_) < 0) return;
        const Ref v = placeVeh_;
        placeVeh_ = Ref{};
        if (exists_("DOES_ENTITY_EXIST") && !A::DOES_ENTITY_EXIST(v)) return;
        std::string how;
        const bool inside = ctx_.inVehicle && Same(ctx_.veh, v);
        if (settings.spawnOnRoad && placeBring_) {
            A::SET_ENTITY_COORDS(v, placeTo_, false, false, false, false, -1.0f);
            if (exists_("SET_ENTITY_HEADING") && std::isfinite(placeHeading_)) A::SET_ENTITY_HEADING(v, placeHeading_);
            how = inside ? "brought to where you stood, " : "brought in front of you, ";
        }
        if (settings.spawnOnRoad && exists_("SET_VEHICLE_ON_GROUND_PROPERLY")) {
            A::SET_VEHICLE_ON_GROUND_PROPERLY(v, true, 0, false);
            how += "set on its wheels";
            // nobody in it: a small push down wakes its physics, so a vehicle still hanging falls to the ground
            // (SET_ENTITY_VELOCITY moves vehicles the menu does not own: Launch nearby vehicles worked)
            if (!inside && exists_("SET_ENTITY_VELOCITY")) A::SET_ENTITY_VELOCITY(v, V(0.0f, 0.0f, -2.0f));
        }
        if (settings.ownSpawned && MarkMine(v)) how += how.empty() ? "marked as yours" : ", marked as yours";
        if (!how.empty()) Log("trainer: spawned vehicle " + how);
        // the menu's previous vehicle goes, unless it is kept or the player sits in it (see StepReplace)
        if (!settings.keepPrevious && Valid(lastCheatVeh_) && !Same(lastCheatVeh_, v)) {
            replaceVeh_ = lastCheatVeh_;
            replaceAt_ = now + kReplaceDelayMs;
        }
        lastCheatVeh_ = v;
    }

    // Replacing: the cheat is asked to keep its last vehicle while the player is in one (it crashed the game
    // removing it itself), so the vehicles spawned from a vehicle piled up (2026-12-04). The menu deletes its
    // own previous vehicle instead, kReplaceDelayMs after the new one is placed, and never one the player is in.
    // DELETE_VEHICLE is Vehicle > Delete's call, which worked in the 2026-12-04 test.
    static constexpr std::uint32_t kReplaceDelayMs = 2000;
    Ref lastCheatVeh_{}, replaceVeh_{};
    std::uint32_t replaceAt_ = 0;
    void StepReplace(std::uint32_t now) {
        if (!Valid(replaceVeh_) || static_cast<std::int32_t>(now - replaceAt_) < 0) return;
        Ref v = replaceVeh_;
        replaceVeh_ = Ref{};
        if (!exists_("DELETE_VEHICLE") || !exists_("DOES_ENTITY_EXIST") || !A::DOES_ENTITY_EXIST(v)) return;  // the cheat removed it
        if (ctx_.inVehicle && Same(ctx_.veh, v)) {  // got back in it: keep it, it is the one to replace next time
            lastCheatVeh_ = v;
            return;
        }
        ForgetMine(v);
        Ref ref = v;
        A::DELETE_VEHICLE(shvi_p2u(&ref));
        Log(A::DOES_ENTITY_EXIST(v) ? "trainer: the previous spawned vehicle was kept by the game" : "trainer: previous spawned vehicle removed");
    }
public:
    // Vehicles > Delete my last spawned vehicle: at once, unless the player is in it.
    void DeleteLastSpawned() {
        if (!Valid(lastCheatVeh_) || !exists_("DOES_ENTITY_EXIST") || !A::DOES_ENTITY_EXIST(lastCheatVeh_)) {
            Notify("No spawned vehicle to delete");
            return;
        }
        if (ctx_.inVehicle && Same(ctx_.veh, lastCheatVeh_)) {
            Notify("Get out of it first, or use Vehicle > Delete");
            return;
        }
        replaceVeh_ = lastCheatVeh_;
        replaceAt_ = clock_();
        lastCheatVeh_ = Ref{};
        Show("Deleting your last spawned vehicle");
    }
private:

    // "Mine": owned by the player, not stolen, no influence on the wanted level, alarm off. Some cars (luxury
    // ones, 2026-12-04) still brought the police with only the first two: the game seems to flag them again, so
    // a vehicle marked here is marked again every second while the player drives it (StepKeepMine).
    std::vector<Ref> mine_;
    std::uint32_t lastKeepMine_ = 0;
    bool MarkMine(const Ref& v) {
        if (!exists_("SET_VEHICLE_HAS_BEEN_OWNED_BY_PLAYER")) return false;
        A::SET_VEHICLE_HAS_BEEN_OWNED_BY_PLAYER(v, true);
        if (exists_("SET_VEHICLE_IS_STOLEN")) A::SET_VEHICLE_IS_STOLEN(v, false);
        if (exists_("SET_VEHICLE_INFLUENCES_WANTED_LEVEL")) A::SET_VEHICLE_INFLUENCES_WANTED_LEVEL(v, false);
        if (exists_("SET_VEHICLE_ALARM")) A::SET_VEHICLE_ALARM(v, false);
        if (std::none_of(mine_.begin(), mine_.end(), [&](const Ref& m) { return Same(m, v); })) {
            if (mine_.size() >= 16) mine_.erase(mine_.begin());
            mine_.push_back(v);
        }
        return true;
    }
    void ForgetMine(const Ref& v) {
        mine_.erase(std::remove_if(mine_.begin(), mine_.end(), [&](const Ref& m) { return Same(m, v); }), mine_.end());
    }
    void StepKeepMine(std::uint32_t now) {
        if (!ctx_.inVehicle || now - lastKeepMine_ < 1000) return;
        lastKeepMine_ = now;
        for (const Ref& m : mine_)
            if (Same(m, ctx_.veh)) {
                MarkMine(ctx_.veh);
                return;
            }
    }

    // After a spawn with settings.getIn: the first vehicle of that model near the player that was not
    // there before gets the player in the driver's seat (the cheat gives no handle back).
    struct SeatWatch {
        bool active = false;
        ModelKey key = 0;
        std::uint32_t since = 0, lastLook = 0;
        std::vector<Ref> before;
        bool getIn = true;          // settings.getIn when it was asked for: seat the player, or only place the vehicle
        float ahead = 8.0f;         // metres in front of the player, from the vehicle's type: a big one must not land on them
        bool onFoot = false;        // spawned on foot: the vehicle is brought to where the player stood
        Vec3 stood{};
        float heading = 0.0f;
        Ref found{};                // the new vehicle, once it shows up
        std::uint32_t foundAt = 0;
    };
    // The new vehicle is left this long after it shows up before the player is put in it.
    static constexpr std::uint32_t kSeatSettleMs = 600;
    // How long the new vehicle is looked for before giving up.
    static constexpr std::uint32_t kSeatGiveUpMs = 8000;
    // How far in front of the player a vehicle that nobody gets in is put down, by catalog type. 5 m for
    // everything let trucks and planes land on the player (2026-12-04 19:45); the vehicle's centre is placed,
    // so the distance must exceed half its length plus a margin.
    float AheadFor(ModelKey key) const {
        const Car* c = FindCar(key);
        switch (c ? c->type : -1) {
            case 7: case 8: case 2: return 4.0f;        // motorbike, bicycle, quad
            case 0: return 9.0f;                        // cars, vans, trucks
            case 5: return 16.0f;                       // helicopters (rotor)
            case 9: case 10: case 11: return 14.0f;     // boats
            case 1: return 35.0f;                       // planes (wingspan)
            case 12: case 13: return 30.0f;             // trains
            default: return 12.0f;                      // not in the catalog: assume big
        }
    }
    void StartSeat(ModelKey key) {
        seat_ = {};
        seat_.key = key;
        seat_.since = clock_();
        seat_.getIn = settings.getIn && exists_("SET_PED_INTO_VEHICLE");
        seat_.ahead = AheadFor(key);
        if (!Valid(ctx_.ped)) return;
        for (Ref v : Nearby(ctx_, SHVI_ENTITY_VEHICLE, 80.0f, false))
            if (ModelOf(v) == key) seat_.before.push_back(v);
        seat_.onFoot = !ctx_.inVehicle;
        if (seat_.onFoot) {
            seat_.stood = A::GET_ENTITY_COORDS(ctx_.ped, true);
            seat_.heading = exists_("GET_ENTITY_HEADING") ? A::GET_ENTITY_HEADING(ctx_.ped) : 0.0f;
        }
        seat_.active = true;
    }
    void StepSeat(std::uint32_t now) {
        if (!seat_.active || now - seat_.lastLook < 50) return;
        seat_.lastLook = now;
        if (Valid(seat_.found)) {
            // the settle wait is for seating; a vehicle the player does not get in is placed the moment it shows
            // up, so it is barely seen hanging in the air
            if (seat_.getIn && now - seat_.foundAt < kSeatSettleMs) return;
            seat_.active = false;
            if (exists_("DOES_ENTITY_EXIST") && !A::DOES_ENTITY_EXIST(seat_.found)) {
                Log("trainer: the spawned vehicle is gone; not seated");
                return;
            }
            if (ctx_.inVehicle && Same(ctx_.veh, seat_.found)) return;  // already in it
            // Not getting in (Vehicles > Get in after spawning off): the cheat leaves the vehicle hanging in the
            // air (2026-12-04 18:35), so it is put on the ground in front of where the player stands (AheadFor).
            if (!seat_.getIn) {
                if (!seat_.onFoot || ctx_.inVehicle) { QueuePlace(seat_.found, false, {}, 0.0f, 0); return; }
                const float d = seat_.ahead;
                const Vec3 ahead = V(seat_.stood.x - std::sin(seat_.heading) * d, seat_.stood.y + std::cos(seat_.heading) * d,
                                     seat_.stood.z);
                QueuePlace(seat_.found, true, ahead, seat_.heading, 0);
                return;
            }
            // Never from one vehicle into another: 4 of 19 such moves stopped the game (30/11 to 02/12), against
            // 1 of 16 from on foot. The 02/12 14:48 dump shows the player character's own animation tree with an
            // empty part a second after the move. The game's own button gets the player across instead.
            if (ctx_.inVehicle) {
                QueuePlace(seat_.found);
                Log("trainer: you are in a vehicle, so the new one is left next to you (get in with the game's button)");
                return;
            }
            A::SET_PED_INTO_VEHICLE(ctx_.ped, seat_.found, -1);
            QueuePlace(seat_.found, seat_.onFoot, seat_.stood, seat_.heading);
            Log("trainer: seated in the spawned vehicle");
            return;
        }
        // 8 s: big models (planes, trains) can take more than 5 s to load.
        if (now - seat_.since > kSeatGiveUpMs) {
            seat_.active = false;
            Log(seat_.getIn ? "trainer: the spawned vehicle did not show up near the player; not seated"
                            : "trainer: the spawned vehicle did not show up near the player");
            Notify(CarLabel(seat_.key) + " did not appear (the game did not load it here). Try another spot or vehicle.");
            return;
        }
        for (Ref v : Nearby(ctx_, SHVI_ENTITY_VEHICLE, 80.0f, false)) {
            if (ModelOf(v) != seat_.key) continue;
            bool old = false;
            for (const Ref& b : seat_.before) old = old || Same(b, v);
            if (old) continue;
            seat_.found = v;
            seat_.foundAt = now;
            char b[160];
            std::snprintf(b, sizeof(b), "trainer: spawned vehicle '%s' appeared after %u ms", CarLabel(seat_.key).c_str(), now - seat_.since);
            Log(b);
            return;
        }
    }
    // The game's own player teleport (START_PLAYER_TELEPORT, used by 16 of its scripts; the handler passes the
    // player, position, heading and five flags to 0x141C2D220). Its flags' meaning is not known: all false.
    // Watched for 20 s: how it ended goes to the log, and one still running then is cancelled.
    struct EngineTp {
        bool active = false;
        std::uint32_t since = 0, lastLook = 0;
        Vec3 to{};
    };
    // First-person view. Started only when no script camera is on screen (a mission's or a cutscene's),
    // and stopped, never fought, when the game takes the screen back.
    static constexpr float kFpNearClip = 0.3f;  // the head (within about 0.15 m) is not drawn
    bool StartFirstPerson(Ctx& c) {
        if (fp_.cam >= 0) return true;
        std::string why = cam_.problem ? cam_.problem() : "no camera engine";
        if (why.empty() && cam_.state() != fpcam::kOff) why = "a script camera is already on screen (a mission or a cutscene)";
        if (why.empty() && A::IS_ENTITY_DEAD(c.ped)) why = "the player is dead";
        if (!why.empty()) {
            Log("trainer: first person not started: " + why);
            return false;
        }
        const int cam = cam_.create(fpcam::kDefaultScripted);
        if (cam < 0) {
            Log("trainer: first person not started: the game refused the camera (" + std::to_string(cam) + ")");
            return false;
        }
        fp_ = {};
        fp_.cam = cam;
        fp_.since = c.nowMs;
        A::SET_CAM_NEAR_CLIP(cam, kFpNearClip);
        AimFirstPerson(c);
        A::SET_CAM_ACTIVE(cam, true);
        cam_.render(true);
        Log("trainer: first person on, camera " + std::to_string(cam) + ", director state " + std::to_string(cam_.state()));
        return true;
    }
    // Every frame while on; false once it has stopped.
    bool StepFirstPerson(Ctx& c) {
        if (fp_.cam < 0) return false;
        const char* why = nullptr;
        if (A::IS_ENTITY_DEAD(c.ped)) why = "the player died";
        else if (!A::DOES_CAM_EXIST(fp_.cam)) why = "the camera is gone";
        else if (c.nowMs - fp_.since > 1000 && !A::IS_CAM_RENDERING(fp_.cam)) why = "the game took the screen back (a mission or cutscene camera)";
        if (why) {
            StopFirstPerson(why);
            return false;
        }
        AimFirstPerson(c);
        return true;
    }
    void AimFirstPerson(const Ctx& c) {
        const float height = Find("misc.fpheight")->f, fov = Find("misc.fpfov")->f;
        if (!fp_.attached || !Same(c.ped, fp_.ped) || c.inVehicle != fp_.inVehicle || height != fp_.height) {
            // From the ped's origin (its middle): x right, y forward, z up. Seated, the eyes are a little lower
            // and further forward than standing.
            const Vec3 at = c.inVehicle ? V(0.0f, 0.20f, height - 0.07f) : V(0.0f, 0.15f, height);
            A::ATTACH_CAM_TO_ENTITY(fp_.cam, c.ped, at, true);
            fp_.attached = true;
            fp_.ped = c.ped;  // a switch to the other character moves the camera to them
            fp_.inVehicle = c.inVehicle;
            fp_.height = height;
        }
        if (fov != fp_.fov) {
            A::SET_CAM_FOV(fp_.cam, fov);
            fp_.fov = fov;
        }
        A::SET_CAM_ROT(fp_.cam, A::GET_GAMEPLAY_CAM_ROT(2), 2, false);
    }
    void StopFirstPerson(const char* why) {
        if (fp_.cam < 0) return;
        // Give the screen back only when it is ours: another script's camera may be on screen now.
        if (A::IS_CAM_RENDERING(fp_.cam)) cam_.render(false);
        cam_.destroy(fp_.cam);
        Log(std::string("trainer: first person off: ") + why);
        fp_ = {};
    }

    bool EngineTeleport(Ctx& c, const Vec3& p) {
        if (!OnMap(p) || !exists_("START_PLAYER_TELEPORT") || !exists_("GET_PLAYER_INDEX") || !exists_("GET_ENTITY_HEADING")) return false;
        if (exists_("GET_ENTITY_COORDS")) RememberUndo(c);
        // The first flag is the game's "keep vehicle": with it off, a player in a car is moved and the car stays
        // behind. In a car the heading is the car's.
        A::START_PLAYER_TELEPORT(A::GET_PLAYER_INDEX(), p, A::GET_ENTITY_HEADING(c.Target()), c.inVehicle, false, false, false, false, false);
        etp_ = {};
        etp_.active = true;
        etp_.since = clock_();
        etp_.to = p;
        char b[128];
        std::snprintf(b, sizeof(b), "trainer: engine teleport to (%.1f, %.1f, %.1f) asked of the game", p.x, p.y, p.z);
        Log(b);
        return true;
    }
    void StepEngineTeleport(std::uint32_t now) {
        if (!etp_.active || now - etp_.lastLook < 250) return;
        etp_.lastLook = now;
        const bool running = exists_("IS_PLAYER_TELEPORT_ACTIVE") && A::IS_PLAYER_TELEPORT_ACTIVE();
        if (running && now - etp_.since < 20000) return;
        etp_.active = false;
        char b[192];
        if (running) {
            if (exists_("STOP_PLAYER_TELEPORT")) A::STOP_PLAYER_TELEPORT();
            Log("trainer: engine teleport still running after 20 s: cancelled");
            return;
        }
        const Vec3 at = exists_("GET_ENTITY_COORDS") ? A::GET_ENTITY_COORDS(ctx_.ped, true) : Vec3{};
        std::snprintf(b, sizeof(b), "trainer: engine teleport over after %u ms, player at (%.1f, %.1f, %.1f), %.0f m from the target",
                      now - etp_.since, at.x, at.y, at.z, std::sqrt(Dist2(at, etp_.to)));
        Log(b);
    }
    EngineTp etp_;
    SeatWatch seat_;
    std::vector<Fav> favs_;
    std::string favFile_;
    std::string settingsFile_;
    std::string modsFile_;                 // trainer_mods.txt (Remember my mods)
    std::string optionsFile_;              // trainer_options.txt (Remember menu values)
    std::map<std::string, long long> savedValues_;
    std::vector<std::string> savedMods_;   // its ids, until they are restored
    bool restored_ = false;                // the restore has run (or was skipped) this session
    std::uint32_t pedSince_ = 0;           // when the player first had a character, for the restore's delay
    std::unordered_map<std::uint32_t, std::string> weaponImages_;  // SetImageDir
    // ---------------------------------------------------------------- plugins: other mods Chiev VI opens
    // Modmee Character Editor (by Modmee, GPL-3.0-or-later; built on Z-ROX by KLVS and Z-ROX) runs as its own mod on
    // VISE. Chiev VI's build of it has no F5: it is opened from here, through a small shared block in this process
    // ("Local\ChievVI_Modmee", written by Modmee every tick). Nothing leaves the game.
    struct ModmeeShared {
        std::uint32_t magic, version;
        volatile LONG openRequest, open, inUse, alive;
    };
    ModmeeShared* modmee_ = nullptr;
    std::uint32_t modmeeLooked_ = 0;
    bool menuClose_ = false;
    ModmeeShared* Modmee() {
        if (modmee_) return modmee_;
        const std::uint32_t now = clock_();
        if (modmeeLooked_ && now - modmeeLooked_ < 2000) return nullptr;
        modmeeLooked_ = now | 1u;
        HANDLE h = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, L"Local\\ChievVI_Modmee");
        if (!h) return nullptr;
        auto* m = static_cast<ModmeeShared*>(MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(ModmeeShared)));
        if (!m || m->magic != 0x4D4D4843u) {
            if (m) UnmapViewOfFile(m);
            CloseHandle(h);
            return nullptr;
        }
        modmee_ = m;  // kept for the life of the game
        Log("trainer: plugins: Modmee Character Editor found");
        return m;
    }
    bool ModmeeRunning() {
        ModmeeShared* m = Modmee();
        return m && GetTickCount() - static_cast<DWORD>(m->alive) < 5000;
    }
    bool ModmeeInUse() {
        ModmeeShared* m = Modmee();
        return ModmeeRunning() && (m->inUse || m->open);
    }
    static std::wstring GameDir() {
        wchar_t p[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, p, MAX_PATH);
        std::wstring s(p);
        const auto cut = s.find_last_of(L"\\/");
        return cut == std::wstring::npos ? s : s.substr(0, cut + 1);
    }
    bool ModmeeInstalled() const {  // Modmee 0.20+ is modmee.asi; before, lucia_mandy.asi
        for (const wchar_t* f : {L"plugins\\modmee.asi", L"plugins\\lucia_mandy.asi"})
            if (GetFileAttributesW((GameDir() + f).c_str()) != INVALID_FILE_ATTRIBUTES) return true;
        return false;
    }
    std::string ModmeeStatus() {
        if (ModmeeRunning()) return ModmeeInUse() ? "IN USE" : "READY";
        return ModmeeInstalled() ? "RESTART" : "NOT INSTALLED";
    }
    void OpenModmee() {
        if (!ModmeeRunning()) {
            // 2026-12-08: Modmee comes with MaluX-Menu.exe (a box to tick), not from inside the game
            Notify(ModmeeInstalled() ? "Modmee is installed but not running yet: close the game and start it again."
                                     : "Modmee is not installed. Close the game, run MaluX-Menu.exe again, tick "
                                       "\"Also install Modmee Character Editor\", press Install, then start the game.");
            return;
        }
        if (Valid(swap_.story) || swap_.waitSpawn || Valid(swap_.target) || swap_.backAt) {
            Show("The Character Editor is for your story character (Jason or Lucia): go back to yourself first.");
            return;
        }
        InterlockedExchange(&modmee_->openRequest, 1);
        menuClose_ = true;  // the editor takes the keys: the menu steps aside
        Log("trainer: plugins: Modmee Character Editor opened from the menu");
    }
public:
    bool TakeMenuClose() { const bool c = menuClose_; menuClose_ = false; return c; }
    // trainer_cmd.txt "menu.open on|off" and "menu.theme N" (2026-12-11: pictures of each theme for the README)
    int menuOpenCmd_ = -1;
    int TakeMenuOpenCmd() { const int c = menuOpenCmd_; menuOpenCmd_ = -1; return c; }
    void SetShviDir(std::string d) { shviDir_ = std::move(d); }
private:
    std::string shviDir_;
    void BuildPluginsPage(shvi::ui::Page& p) {
        p.Section("Modmee Character Editor");
        p.Button("Open the Character Editor", [this] { OpenModmee(); }).Icon("icons/appearance")
            .TagFn([this] { return ModmeeStatus(); })
            .Hint("Body size, every body slider, drag on the body, a person's whole look. Your story character only. "
                  "Not installed? Run MaluX-Menu.exe again and tick Modmee.");
        p.Button("Credits: Modmee, with Z-ROX by KLVS and Z-ROX", [] {}).Dim()
            .Hint("Modmee Character Editor by Modmee (GPL-3.0-or-later), built on Z-ROX by KLVS and Z-ROX. Runs on VISE by letilav0 (MIT).");
    }
    Ref take_{};                          // Take control of the second character: the ped
    std::uint32_t takeAt_ = 0, takeCheck_ = 0;
    std::uint32_t rpStoryAt_ = 0;  // when rp.story last asked for a switch
    int takeTries_ = 0;
    Vec3 takeTo_{};
    float takeHeading_ = 0.0f;
    // IS_PROTAGONIST_PED_READY_FOR_SWITCH (0x317FC19343F91A7B, name from VISE 0.3.2), unnamed in the native table.
    static constexpr const char* kReadyForSwitch = "_0x317FC19343F91A7B";
    // Free the second character from what holds them where they were parked (frozen, no collision, a task), then put
    // them at takeTo_ (VISE 0.3.2's pre-swap bring, MIT, letilav0).
    void PlaceTake(const Ref& o) {
        A::FREEZE_ENTITY_POSITION(o, false);
        A::SET_ENTITY_COLLISION(o, true, true, false);
        A::CLEAR_PED_TASKS_IMMEDIATELY(o, false, false);
        A::SET_ENTITY_COORDS_NO_OFFSET(o, takeTo_, false, false, false, -1.0f);
        A::SET_ENTITY_HEADING(o, takeHeading_);
    }
    shvi::ui::Page* favPage_ = nullptr;  // in the current menu (BuildMenu sets it)
    shvi::ui::Page* savedPage_ = nullptr;  // Saved vehicles, in the current menu
    bool savedDirty_ = false;
    int savedDelArm_ = -1;                 // the saved vehicle a first Left asked to delete
    std::uint32_t savedDelAt_ = 0;
    int savedSpawn_ = -1;                  // the saved look (index into carLooks_) to put on the car being spawned
    ModelKey savedSpawnModel_ = 0;
    std::uint32_t savedSpawnUntil_ = 0;
    Ref savedSpawnOld_{};
    shvi::ui::Page* becomeWho_ = nullptr;  // Become someone, in the current menu (BuildMenu sets it)
    std::vector<std::pair<shvi::ui::Page*, std::size_t>> becomeGroups_;  // its group pages
    int becomeState_ = 0;
    bool favDirty_ = false;

public:
    void SetFavoritesFile(std::string path) {
        favFile_ = std::move(path);
        LoadFavorites();
    }
    // Settings kept between sessions (shvi\trainer_settings.txt), one "name value" a line: for now the
    // menu size, in percent so that no locale's decimal comma gets in the way.
    static constexpr float kMenuSizeMin = 0.6f, kMenuSizeMax = 1.6f;
    void SetSettingsFile(std::string path) {
        settingsFile_ = std::move(path);
        std::FILE* f = settingsFile_.empty() ? nullptr : std::fopen(settingsFile_.c_str(), "r");
        if (!f) return;
        char line[128];
        int inputV = 0;  // 2: the keyboard choice was made after "everything stays in the menu" became the default
        bool sawExperimental = false;
        while (std::fgets(line, sizeof(line), f)) {
            int pct = 0;
            int v = 0;
            if (std::sscanf(line, "show_experimental %d", &v) == 1) sawExperimental = true;
            if (std::sscanf(line, "menu_size_percent %d", &pct) == 1 && pct >= 60 && pct <= 160)
                settings.menuSize = static_cast<float>(pct) / 100.0f;
            else if (std::sscanf(line, "keyboard %d", &v) == 1 && v >= 0 && v <= 2) settings.keyboard = v;
            else if (std::sscanf(line, "input_v %d", &v) == 1) inputV = v;
            else if (std::sscanf(line, "menu_style %d", &v) == 1 && v >= 0 && v <= 4) settings.menuStyle = v;
            else if (std::sscanf(line, "type_search %d", &v) == 1) settings.typeSearch = v != 0;
            else if (std::sscanf(line, "controller %d", &v) == 1 && v >= 0 && v <= 1) settings.pad = v;
            else if (std::sscanf(line, "spawn_on_road %d", &v) == 1) settings.spawnOnRoad = v != 0;
            else if (std::sscanf(line, "own_spawned %d", &v) == 1) settings.ownSpawned = v != 0;
            else if (std::sscanf(line, "get_in %d", &v) == 1) settings.getIn = v != 0;
            else if (std::sscanf(line, "remember_mods %d", &v) == 1) settings.rememberMods = v != 0;
            else if (std::sscanf(line, "status_line %d", &v) == 1) settings.showStatus = v != 0;
            else if (std::sscanf(line, "spawn_limit %d", &v) == 1 && v >= 2 && v <= 50) settings.spawnLimit = v;
            else if (std::sscanf(line, "profile_lock %d", &v) == 1) settings.profileLock = v != 0;
            else if (std::sscanf(line, "profile_jason %d", &v) == 1 && v >= -1 && v <= 4) settings.profileJason = v;
            else if (std::sscanf(line, "profile_lucia %d", &v) == 1 && v >= -1 && v <= 4) settings.profileLucia = v;
            else if (std::sscanf(line, "show_experimental %d", &v) == 1) settings.showExperimental = v != 0;
            else if (std::sscanf(line, "sidebar_ui %d", &v) == 1) settings.sidebarUi = v != 0;
            else if (std::sscanf(line, "theme %d", &v) == 1 && v >= 0 && v <= 4) settings.theme = v;
            else if (std::sscanf(line, "real_names %d", &v) == 1) settings.realNames = v != 0;
            else if (std::sscanf(line, "try_on %d", &v) == 1) settings.tryOn = v != 0;
            else if (std::sscanf(line, "menu_sounds %d", &v) == 1) settings.menuSounds = std::clamp(v, 0, 3);
            else if (std::sscanf(line, "photos %d", &v) == 1) settings.photos = v != 0;
            else if (std::sscanf(line, "menu_slow %d", &v) == 1) settings.menuSlow = std::clamp(v, 0, 3);
            else if (std::sscanf(line, "menu_blur %d", &v) == 1) settings.menuBlur = v != 0;
            else if (std::sscanf(line, "menu_blur_strength %d", &v) == 1) settings.menuBlurStrength = std::clamp(v, 10, 100);
            else if (std::sscanf(line, "experimental_notice %d", &v) == 1) settings.experimentalNoticed = v != 0;
            else if (std::sscanf(line, "quick_key %d", &v) == 1) settings.quickKey = std::clamp(v, 0, static_cast<int>(KeyChoices().size()) - 1);
            else if (std::sscanf(line, "quick_mod %d", &v) == 1) settings.quickMod = std::clamp(v, 0, 3);
            else if (std::sscanf(line, "quick_pad %d", &v) == 1) settings.quickPad = std::clamp(v, 0, static_cast<int>(PadChoices().size()) - 1);
            else if (std::sscanf(line, "remember_values %d", &v) == 1) settings.rememberValues = v != 0;
            else if (char key[16] = {}; std::sscanf(line, "menu_key %15s", key) == 1) settings.menuKey = MenuKeyCode(key);
            else {
                char code[16] = {};
                if (std::sscanf(line, "language %15s", code) == 1) settings.language = code;
            }
        }
        std::fclose(f);
        if (inputV < 2) settings.keyboard = 2;  // older files: the game no longer gets keys while the menu is open
        // 2026-12-15 (players: "options disappeared"): a settings file from before 2026-12-09 has no show_experimental
        // line. Those players had every option; the default (off) then hid about 150 of them. They keep seeing them.
        if (!sawExperimental) {
            settings.showExperimental = true;
            settings.experimentalNoticed = true;
        }
    }
    // Pictures shown beside the menu for the selected vehicle or weapon: shvi\images\weapons\index.txt maps a weapon hash to its
    // picture ("0xHASH<tab>file<tab>name" a line). Vehicles need no index: vehicles\<0xKEY>.<ext>.
    // The category icons go to <images>\icons\ (written again only when they changed).
    static void WriteIcons(const std::string& dir) {
        std::error_code ec;
        std::filesystem::create_directories(dir + "icons", ec);
        for (const MenuIcon& ic : kMenuIcons) {
            const std::string path = dir + "icons\\" + ic.name + ".svg";
            const std::string want = ic.svg;
            std::string have;
            if (std::FILE* in = std::fopen(path.c_str(), "rb")) {
                char buf[4096];
                std::size_t n = 0;
                while ((n = std::fread(buf, 1, sizeof(buf), in)) > 0) have.append(buf, n);
                std::fclose(in);
            }
            if (have == want) continue;
            if (std::FILE* out = std::fopen(path.c_str(), "wb")) {
                std::fwrite(want.data(), 1, want.size(), out);
                std::fclose(out);
            }
        }
    }
    void SetImageDir(const std::string& dir) {
        weaponImages_.clear();
        imageDir_ = dir;
        ScanPhotos();
        WriteIcons(dir);
        std::FILE* f = std::fopen((dir + "weapons\\index.txt").c_str(), "r");
        if (!f) return;
        char line[512];
        while (std::fgets(line, sizeof(line), f)) {
            unsigned int h = 0;
            char file[256] = {};
            if (line[0] == '#' || std::sscanf(line, "0x%X\t%255[^\t\r\n]", &h, file) != 2) continue;
            if (std::strstr(file, "..") || std::strchr(file, ':') || std::strchr(file, '/') || std::strchr(file, '\\')) continue;
            weaponImages_[h] = std::string("weapons/") + file;
        }
        std::fclose(f);
    }
    std::string WeaponImage(std::uint32_t hash) const {
        auto it = weaponImages_.find(hash);
        if (it != weaponImages_.end()) return it->second;
        const std::string mine = WeaponPhoto(hash);
        return HavePhoto(mine) ? mine : std::string();
    }

    // ---- Photo studio (2026-12-10): pictures for the window beside the menu, taken in game on the player's own PC
    // (photo.hpp copies the frame). A script camera is put on the subject for half a second with the menu off the
    // screen: a vehicle once it has spawned, the player a moment after an outfit went on, a weapon in the hands.
    // The pictures go to shvi\images\vehicles\0x<key>.png, outfits\0x<hash>.png and weapons\0x<hash>.png, are
    // never shipped, and are taken again only with Settings > Take preview pictures again.
    using PhotoTake = std::function<bool(const std::string& path, float x, float y, float w, float h)>;
    void SetPhotoTaker(PhotoTake take, std::function<int()> poll, std::function<void()> cancel) {
        photoTake_ = std::move(take);
        photoPoll_ = std::move(poll);
        photoCancel_ = std::move(cancel);
    }
    // While true the menu, its notices and the cat stay off the screen (the picture is of the game alone).
    bool PhotoShowing() const { return photoShot_.phase >= 2; }
    // Pictures written since the last call (relative, as items name them): the backend looks for them again.
    std::vector<std::string> TakeNewPictures() { return std::move(newPictures_); }
    static std::string VehiclePhoto(ModelKey key) { return "vehicles/" + Hex(key); }
    // The police version's own picture (kept by its first preset), else the plain model's.
    std::string PolicePhoto(const PoliceCar& c) const {
        for (const ModelKey key : {static_cast<ModelKey>(c.presets[0]), c.model})
            if (HavePhoto(VehiclePhoto(key))) return VehiclePhoto(key);
        return {};
    }
    // A long list's pictures, one a value, for the page it opens on (Lucia's and Jason's outfits).
    std::function<std::string(int)> OptionPictures(const Feature& f) {
        const char who = f.id == "player.outfitjason" ? 'M' : f.id == "player.outfitlucia" ? 'F' : 0;
        if (!who) return {};
        return [this, who](int k) -> std::string {
            const auto& l = OutfitsOf(who);
            if (k < 0 || k >= static_cast<int>(l.size())) return {};
            const std::string rel = OutfitPhoto(l[static_cast<std::size_t>(k)]->hash);
            return HavePhoto(rel) ? rel : std::string();
        };
    }
    static std::string OutfitPhoto(std::uint32_t hash) {
        char b[32];
        std::snprintf(b, sizeof(b), "outfits/0x%08X", hash);
        return b;
    }
    static std::string WeaponPhoto(std::uint32_t hash) {
        char b[32];
        std::snprintf(b, sizeof(b), "weapons/0x%08X", hash);
        return b;
    }
    bool HavePhoto(const std::string& rel) const { return photos_.count(rel) != 0; }
    void ScanPhotos() {
        photos_.clear();
        for (const char* sub : {"vehicles", "outfits", "weapons"}) {
            std::error_code ec;
            for (const auto& e : std::filesystem::directory_iterator(imageDir_ + sub, ec)) {
                if (!e.is_regular_file(ec)) continue;
                const std::string name = e.path().filename().string();
                const std::size_t dot = name.rfind('.');
                if (dot == std::string::npos || name.compare(0, 2, "0x") != 0) continue;
                photos_.insert(std::string(sub) + "/" + name.substr(0, dot));
            }
        }
    }
    enum class ShotKind { Vehicle, Outfit, Weapon };
    struct Shot {
        int phase = 0;  // 0 none, 1 waiting for `at`, 2 camera on, 3 picture asked for
        ShotKind kind = ShotKind::Vehicle;
        Ref subject{};
        std::string rel;
        std::uint32_t at = 0, since = 0;
        int cam = -1;
        int tidy = 0;  // vehicles: times it was repaired and put back on its wheels before the picture
        bool hidPlayer = false;  // the player was made invisible for it (shown again when it ends)
    };
    // A picture of `subject` from `delayMs` on; false when one is already being taken or pictures are off.
    bool QueuePhoto(ShotKind kind, const Ref& subject, const std::string& rel, std::uint32_t delayMs, bool again = false) {
        if (!photoTake_ || photoShot_.phase != 0 || imageDir_.empty() || rel.empty()) return false;
        if (!again && (!settings.photos || !PhotoTools() || HavePhoto(rel))) return false;
        photoShot_ = Shot{};
        photoShot_.phase = 1;
        photoShot_.kind = kind;
        photoShot_.subject = subject;
        photoShot_.rel = rel;
        photoShot_.at = clock_() + delayMs;
        return true;
    }
    void EndShot(const char* why) {
        if (photoShot_.cam >= 0) {
            if (A::DOES_CAM_EXIST(photoShot_.cam) && A::IS_CAM_RENDERING(photoShot_.cam)) cam_.render(false);
            cam_.destroy(photoShot_.cam);
        }
        if (photoShot_.phase == 3 && photoCancel_) photoCancel_();
        if (photoShot_.hidPlayer && !batch_.movedPlayer && Valid(ctx_.ped) && exists_("SET_ENTITY_VISIBLE"))
            A::SET_ENTITY_VISIBLE(ctx_.ped, true);
        if (why) Log(std::string("trainer: photo of ") + photoShot_.rel + ": " + why);
        photoShot_ = Shot{};
    }
    // A vehicle the photo batch is done with
    // 2026-12-11: no longer lifted 600 m away and frozen first (one of the things done right before the 00:45 crash);
    // just deleted
    void Banish(const Ref& v) {
        if (!Valid(v) || !A::DOES_ENTITY_EXIST(v)) return;
        deleteQueue_.push_back(v);
    }
    void StepPhoto(Ctx& c) {
        StepPhotoBatch(c);
        if (photoShot_.phase == 0) return;
        const std::uint32_t now = c.nowMs;
        if (photoShot_.phase == 1) {
            if (static_cast<std::int32_t>(now - photoShot_.at) < 0) return;
            if (!Valid(photoShot_.subject) || !A::DOES_ENTITY_EXIST(photoShot_.subject)) { EndShot("the subject is gone"); return; }
            std::string why = cam_.problem ? cam_.problem() : "no camera engine";
            if (why.empty() && (cam_.state() != fpcam::kOff || fp_.cam >= 0)) why = "another camera is on screen";
            if (why.empty() && A::IS_ENTITY_DEAD(c.ped)) why = "the player is dead";
            if (!why.empty()) { EndShot(why.c_str()); return; }
            // 2026-12-10: vehicles came out crashed, smoking or on their roof. Repair, clean and set it on its
            // wheels, at rest, then look again a little later; up to three tries while it is still tilted.
            if (photoShot_.kind == ShotKind::Vehicle && photoShot_.tidy < 4) {
                const Ref v = photoShot_.subject;
                if (exists_("SET_VEHICLE_FIXED")) A::SET_VEHICLE_FIXED(v);
                if (exists_("SET_VEHICLE_DIRT_LEVEL")) A::SET_VEHICLE_DIRT_LEVEL(v, 0.0f);
                bool tilted = exists_("IS_ENTITY_UPSIDEDOWN") && A::IS_ENTITY_UPSIDEDOWN(v);
                if (!tilted && exists_("GET_ENTITY_ROTATION")) {
                    const Vec3 r = A::GET_ENTITY_ROTATION(v, 2);
                    tilted = std::fabs(r.x) > 20.0f || std::fabs(r.y) > 20.0f;
                }
                if (photoShot_.tidy == 0 && PhotoBatchRunning() && batch_.haveSpot) {
                    // 2026-12-10: the same clear spot for every one, the previous ones gone and the player hidden,
                    // so no other car, bush or Lucia is in the picture
                    A::SET_ENTITY_COORDS(v, batch_.spot, false, false, false, false, -1.0f);
                    if (exists_("SET_ENTITY_HEADING")) A::SET_ENTITY_HEADING(v, batch_.heading);
                    for (const Ref& old : spawned_)
                        if (!Same(old, v)) Banish(old);
                    spawned_.erase(std::remove_if(spawned_.begin(), spawned_.end(), [&](const Ref& r) { return !Same(r, v); }),
                                   spawned_.end());
                    if (exists_("SET_ENTITY_VISIBLE")) { A::SET_ENTITY_VISIBLE(c.ped, false); photoShot_.hidPlayer = true; }
                }
                if (photoShot_.tidy == 0 || (tilted && photoShot_.tidy < 3)) {
                    A::FREEZE_ENTITY_POSITION(v, false);
                    if (exists_("ACTIVATE_PHYSICS")) A::ACTIVATE_PHYSICS(v);
                    if (exists_("SET_VEHICLE_ON_GROUND_PROPERLY")) A::SET_VEHICLE_ON_GROUND_PROPERLY(v, true, 0, false);
                    if (exists_("SET_ENTITY_VELOCITY")) A::SET_ENTITY_VELOCITY(v, V(0.0f, 0.0f, 0.0f));
                    ++photoShot_.tidy;
                    photoShot_.at = now + 700;
                    return;
                }
                if (tilted) { EndShot("the vehicle would not stand on its wheels"); return; }
                photoShot_.tidy = 4;
            }
            Ref aim = photoShot_.subject;
            float dist = 6.5f, side = 0.62f, up = 1.4f, fov = 42.0f;
            Vec3 lookAt{};
            if (photoShot_.kind == ShotKind::Outfit) {
                dist = 3.9f, side = 0.0f, up = 0.25f, fov = 40.0f;
            } else if (photoShot_.kind == ShotKind::Weapon) {
                aim = A::GET_WEAPON_OBJECT_FROM_PED(c.ped);
                if (!Valid(aim) || !A::DOES_ENTITY_EXIST(aim)) { EndShot("no weapon in the hands"); return; }
                // 2026-12-10: the pictures showed Lucia and no weapon (it was often on her back, not in the hand). Now
                // she is hidden and the weapon alone is shown, from its side, as far back as its length asks
                if (exists_("SET_ENTITY_VISIBLE")) {
                    A::SET_ENTITY_VISIBLE(c.ped, false);
                    photoShot_.hidPlayer = true;
                    A::SET_ENTITY_VISIBLE(aim, true);
                }
                alignas(16) float lo[8] = {}, hi[8] = {};
                float len = 0.8f;
                bool barrelX = true;
                if (exists_("GET_MODEL_DIMENSIONS")) {
                    shvi::invoke<void>(shvi::sdk::EngineHash("GET_MODEL_DIMENSIONS"), ModelOf(aim), shvi_p2u(lo), shvi_p2u(hi));
                    const float lx = hi[0] - lo[0], ly = hi[1] - lo[1];
                    if (lx > 0.05f && lx < 4.0f && ly > 0.0f && ly < 4.0f) len = std::max(lx, ly), barrelX = lx >= ly;
                }
                const Vec3 at = A::GET_ENTITY_COORDS(aim, true);
                const Vec3 wf = A::GET_ENTITY_FORWARD_VECTOR(aim);
                // looking across the barrel: along the weapon's forward axis when the barrel lies on its X axis
                Vec3 d = barrelX ? V(wf.x, wf.y, 0.0f) : V(wf.y, -wf.x, 0.0f);
                const float n = std::sqrt(d.x * d.x + d.y * d.y);
                d = n > 0.05f ? V(d.x / n, d.y / n, 0.0f) : V(1.0f, 0.0f, 0.0f);
                const float wd = std::clamp(len * 1.5f + 0.25f, 0.6f, 4.0f);
                const int cam = cam_.create(fpcam::kDefaultScripted);
                if (cam < 0) { EndShot("the game refused the camera"); return; }
                photoShot_.cam = cam;
                A::SET_CAM_COORD(cam, V(at.x + d.x * wd, at.y + d.y * wd, at.z + 0.05f), false);
                A::POINT_CAM_AT_COORD(cam, at);
                A::SET_CAM_FOV(cam, 40.0f);
                A::SET_CAM_ACTIVE(cam, true);
                cam_.render(true);
                photoShot_.phase = 2;
                photoShot_.since = now;
                return;
            } else {
                // a vehicle: back far enough for its size (GET_MODEL_DIMENSIONS when the build has it)
                alignas(16) float lo[8] = {}, hi[8] = {};  // room to spare whatever the vector's size
                if (exists_("GET_MODEL_DIMENSIONS")) {
                    shvi::invoke<void>(shvi::sdk::EngineHash("GET_MODEL_DIMENSIONS"), ModelOf(aim), shvi_p2u(lo), shvi_p2u(hi));
                    const float len = std::max({hi[0] - lo[0], hi[1] - lo[1], (hi[2] - lo[2]) * 1.6f});
                    if (len > 1.0f && len < 120.0f) dist = std::clamp(len * 1.15f + 1.2f, 4.5f, 90.0f), up = std::clamp(len * 0.22f, 1.0f, 12.0f);
                }
            }
            const Vec3 at = A::GET_ENTITY_COORDS(aim, true);
            Vec3 fwd = A::GET_ENTITY_FORWARD_VECTOR(photoShot_.kind == ShotKind::Weapon ? c.ped : aim);
            const Vec3 right = V(fwd.y, -fwd.x, 0.0f);
            // in front of it, turned `side` toward its right: a three-quarter view (straight on for a person)
            const float k = std::sqrt(1.0f + side * side);
            const Vec3 dir = V((fwd.x + right.x * side) / k, (fwd.y + right.y * side) / k, 0.0f);
            const Vec3 pos = V(at.x + dir.x * dist, at.y + dir.y * dist, at.z + up);
            lookAt = photoShot_.kind == ShotKind::Outfit ? V(at.x, at.y, at.z - 0.05f) : at;
            const int cam = cam_.create(fpcam::kDefaultScripted);
            if (cam < 0) { EndShot("the game refused the camera"); return; }
            photoShot_.cam = cam;
            A::SET_CAM_COORD(cam, pos, false);
            A::POINT_CAM_AT_COORD(cam, lookAt);
            A::SET_CAM_FOV(cam, fov);
            A::SET_CAM_ACTIVE(cam, true);
            cam_.render(true);
            photoShot_.phase = 2;
            photoShot_.since = now;
            return;
        }
        if (photoShot_.phase == 2) {
            if (now - photoShot_.since < 450) return;  // the camera cut and the menu gone from the screen
            std::string file = imageDir_ + photoShot_.rel + ".jpg";
            std::replace(file.begin(), file.end(), '/', '\\');
            std::error_code ec;
            std::filesystem::create_directories(std::filesystem::path(file).parent_path(), ec);
            // the middle of the screen, 16:9 like the window it is shown in
            if (!photoTake_(file, 0.2f, 0.2f, 0.6f, 0.6f)) { EndShot("the picture could not be asked for"); return; }
            photoShot_.phase = 3;
            photoShot_.since = now;
            return;
        }
        // phase 3
        const int st = photoPoll_ ? photoPoll_() : 3;
        if (st == 2) {
            photos_.insert(photoShot_.rel);
            newPictures_.push_back(photoShot_.rel);
            const std::string rel = photoShot_.rel;
            EndShot(nullptr);
            Log("trainer: photo: " + rel + " saved");
        } else if (st == 3) {
            EndShot("not saved");
        } else if (now - photoShot_.since > 4000) {
            EndShot("timed out");
        }
    }
    // Settings > Preview pictures > Take pictures of all ...: every vehicle of the catalog, every weapon of the game's list,
    // or every outfit of the character played that has no picture yet, one after the other. Vehicles are spawned in front
    // of the player (the last one goes when the next comes), weapons given and drawn, outfits worn. Opening the menu stops it.
    enum class BatchKind { None, Outfits, Vehicles, Weapons };
    struct PhotoBatch {
        BatchKind kind = BatchKind::None;
        int boats = 0;  // vehicles: 0 every one, 1 all but boats (taken on land), 2 boats only (taken at the water)
        char who = 0;              // outfits: 'M' Jason, 'F' Lucia
        std::size_t next = 0;
        int taken = 0, total = 0, tried = 0;
        std::uint32_t nextAt = 0, deadline = 0;
        std::string waiting;       // the picture the last step should bring
        bool getIn = false, keepPrevious = false, photos = true;  // settings put back at the end
        Vec3 spot{};               // vehicles: where every one is set (where the player stood; boats 16 m ahead)
        Vec3 playerFrom{};         // where the player is put back at the end
        bool movedPlayer = false;
        float heading = 0.0f;      // and turned to face that place
        bool haveSpot = false;
    };
    PhotoBatch batch_;
    bool PhotoTools() const {
        static const bool on = [] {
            const char* v = std::getenv("SHVI_PHOTO_TOOLS");
            return v && *v == '1';
        }();
        return on || photoToolsCmd_;
    }
    bool photoToolsCmd_ = false;  // trainer_cmd.txt "photos.<outfits|vehicles|weapons|stop>" (the pictures shipped in the installer)
    void PhotoCommand(const std::string& what) {
        photoToolsCmd_ = true;
        if (what == "stop") { StopPhotoBatch(true); return; }
        if (what != "outfits") { Log("trainer: photos." + what + ": only outfits have pictures now (2026-12-11)"); return; }
        if (menu_) menu_->SetOpen(false);
        const bool veh = what == "vehicles" || what == "land" || what == "boats" || what == "cars" || what == "air";
        StartPhotoBatch(ctx_, what == "outfits" ? BatchKind::Outfits : veh ? BatchKind::Vehicles : BatchKind::Weapons,
                        what == "land" ? 1 : what == "boats" ? 2 : what == "cars" ? 3 : what == "air" ? 4 : 0);
    }
    bool PhotoBatchRunning() const { return batch_.kind != BatchKind::None; }
    static bool IsBoat(int type) { return type == 9 || type == 10; }
    static bool IsAir(int type) { return type == 1 || type == 5; }
    static bool IsTrain(int type) { return type == 12 || type == 13; }
    bool BatchWants(const Car& car) const {
        // 2026-12-10: each kind where it belongs: cars and bikes on open ground, aircraft at an airport, boats at sea
        if (IsTrain(car.type)) return false;
        if (batch_.boats == 3) return !IsBoat(car.type) && !IsAir(car.type);
        if (batch_.boats == 4) return IsAir(car.type);
        return batch_.boats == 0 || (batch_.boats == 2) == IsBoat(car.type);
    }
    void StartPhotoBatch(Ctx& c, BatchKind kind, int boats = 0) {
        if (!photoTake_) { Notify("Pictures can't be taken here (no access to the screen)."); return; }
        if (PhotoBatchRunning()) return;
        ScanPhotos();  // pictures deleted or moved since the game started are taken again
        PhotoBatch b;
        b.kind = kind;
        b.boats = kind == BatchKind::Vehicles ? boats : 0;
        if (kind == BatchKind::Vehicles && Valid(c.ped)) {
            const Vec3 p = A::GET_ENTITY_COORDS(c.ped, true);
            const Vec3 f = A::GET_ENTITY_FORWARD_VECTOR(c.ped);
            // 2026-12-11: moving the player 30 m away and freezing her there crashed the game the moment a batch
            // started (access violation in the game's frame update, 00:45 UTC). Back to setting each vehicle ahead
            // of the player, who stays where she is.
            const float ahead = boats == 2 ? 16.0f : 10.0f;  // boats are longer, and the jetty's edge is behind
            b.spot = V(p.x + f.x * ahead, p.y + f.y * ahead, p.z + 0.6f);
            b.heading = std::fmod(A::GET_ENTITY_HEADING(c.ped) + 180.0f, 360.0f);
            b.haveSpot = true;
            char m[120];
            std::snprintf(m, sizeof(m), "trainer: photo batch: spot (%.1f, %.1f, %.1f) heading %.0f", b.spot.x, b.spot.y, b.spot.z, b.heading);
            Log(m);
        }
        if (kind == BatchKind::Outfits) {
            const std::uint32_t me = MyCharacter();
            b.who = me == 0xD058819Fu ? 'F' : me == 0x072B3FF4u ? 'M' : 0;
            if (!b.who) { Notify("Play as Jason or Lucia to take pictures of their outfits."); return; }
            for (const MenyooOutfit* o : OutfitsOf(b.who)) b.total += HavePhoto(OutfitPhoto(o->hash)) ? 0 : 1;
        } else if (kind == BatchKind::Vehicles) {
            if (c.inVehicle) { Notify("Get out of the vehicle first, somewhere open."); return; }
            PollCatalog();
            if (cars_.empty()) { Notify("The vehicle list isn't loaded yet: open Vehicles once, then try again."); return; }
            const PhotoBatch keep = batch_;
            batch_.boats = boats;
            for (const Car& car : cars_) b.total += (HavePhoto(VehiclePhoto(car.key)) || !BatchWants(car)) ? 0 : 1;
            batch_ = keep;
        } else {
            if (weapons_.empty()) LoadWeaponCatalog();
            if (!CanGiveWeapons()) { Notify("Giving weapons needs ScriptHook VI 2.1.3 on game build 1.0.2.1"); return; }
            for (const WeaponEntry& w : weapons_) b.total += (w.hidden || !WeaponImage(w.hash).empty()) ? 0 : 1;
        }
        if (!b.total) { Notify("Everything there already has a picture."); return; }
        b.getIn = settings.getIn;
        b.keepPrevious = settings.keepPrevious;
        b.photos = settings.photos;
        settings.getIn = false;          // vehicles: placed in front of the player, not sat in
        settings.keepPrevious = false;   // the last one goes when the next comes
        settings.photos = true;
        b.nextAt = c.nowMs + 500;
        batch_ = std::move(b);
        const int perItem = kind == BatchKind::Vehicles ? 70 : kind == BatchKind::Weapons ? 45 : 26;  // tenths of a second
        char m[128];
        std::snprintf(m, sizeof(m), "Taking %d pictures (about %d min). Open the menu to stop.", batch_.total, (batch_.total * perItem + 599) / 600);
        Notify(m);
        Log(std::string("trainer: photo batch: ") + m);
    }
    void StopPhotoBatch(bool stopped) {
        if (!PhotoBatchRunning()) return;
        if (batch_.movedPlayer && Valid(ctx_.ped)) {
            for (const Ref& v : spawned_) Banish(v);  // the last one goes too, out of the way first
            A::FREEZE_ENTITY_POSITION(ctx_.ped, false);
            A::SET_ENTITY_COORDS(ctx_.ped, batch_.playerFrom, false, false, false, false, -1.0f);
            if (exists_("SET_ENTITY_VISIBLE")) A::SET_ENTITY_VISIBLE(ctx_.ped, true);
        }
        settings.getIn = batch_.getIn;
        settings.keepPrevious = batch_.keepPrevious;
        settings.photos = batch_.photos;
        char b[160];
        std::snprintf(b, sizeof(b), stopped ? "Pictures stopped: %d taken." : "Pictures done: %d taken.", batch_.taken);
        Notify(b);
        Log(std::string("trainer: photo batch: ") + b);
        batch_ = PhotoBatch{};
    }
    void StepPhotoBatch(Ctx& c) {
        if (!PhotoBatchRunning() || photoShot_.phase != 0) return;
        const std::uint32_t now = c.nowMs;
        if (!batch_.waiting.empty()) {  // the last step's picture, or give up on it
            if (HavePhoto(batch_.waiting)) { ++batch_.taken; batch_.waiting.clear(); batch_.nextAt = now + 300; }
            else if (static_cast<std::int32_t>(now - batch_.deadline) >= 0) {
                Log("trainer: photo batch: no picture for " + batch_.waiting);
                batch_.waiting.clear();
            } else return;
        }
        if (static_cast<std::int32_t>(now - batch_.nextAt) < 0) return;
        if (batch_.kind == BatchKind::Outfits) {
            const auto& l = OutfitsOf(batch_.who);
            while (batch_.next < l.size() && HavePhoto(OutfitPhoto(l[batch_.next]->hash))) ++batch_.next;
            if (batch_.next >= l.size()) { StopPhotoBatch(false); return; }
            const MenyooOutfit* o = l[batch_.next++];
            const auto r = shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_PED_APPLY_OUTFIT"), c.ped.lo, c.ped.hi, o->hash, true);
            outfitWorn_ = true;
            lastOutfitMs_ = now;
            batch_.nextAt = now + 1100;
            if (r != 1) return;  // not one of this character's after all
            wornOutfit_ = o->hash, wornOutfitPed_ = c.ped;
            if (QueuePhoto(ShotKind::Outfit, c.ped, OutfitPhoto(o->hash), 1500, true)) {
                batch_.waiting = OutfitPhoto(o->hash);
                batch_.deadline = now + 8000;
            }
            return;
        }
        if (batch_.kind == BatchKind::Vehicles) {
            if (ks_.stage || seat_.active || (spawnedOnce_ && now - lastSpawn_ < kSpawnGapMs + 200)) return;
            if (c.inVehicle) return;  // the player got in one: wait
            while (batch_.next < cars_.size() &&
                   (HavePhoto(VehiclePhoto(cars_[batch_.next].key)) || !BatchWants(cars_[batch_.next])))
                ++batch_.next;
            if (batch_.next >= cars_.size()) {
                for (const Ref& v : spawned_) deleteQueue_.push_back(v);  // the last one goes too
                spawned_.clear();
                StopPhotoBatch(false);
                return;
            }
            const ModelKey key = cars_[batch_.next++].key;
            ++batch_.tried;
            CheatVehicle(key);
            batch_.waiting = VehiclePhoto(key);
            batch_.deadline = now + 20000;
            return;
        }
        // weapons
        if (!grants_.empty()) return;
        while (batch_.next < weapons_.size() && (weapons_[batch_.next].hidden || !WeaponImage(weapons_[batch_.next].hash).empty())) ++batch_.next;
        if (batch_.next >= weapons_.size()) { StopPhotoBatch(false); return; }
        const std::uint32_t hash = weapons_[batch_.next++].hash;
        if (QueueWeaponGive(hash)) {
            batch_.waiting = WeaponPhoto(hash);
            batch_.deadline = now + 15000;
        }
    }
    // 2026-12-16 (Malu: no duplicate options, keep the better one): rows folded into another row.
    static std::string MergedInto(const std::string& id) {
        if (id == "player.nodamage") return "player.god";
        if (id == "player.autoheal") return "player.keepvitals";
        if (id == "player.entitygravity") return "player.nogravity";
        return id;
    }
    // Remember my mods: the toggles below that are on are kept in shvi\trainer_mods.txt (one id a line) and switched
    // back on kRestoreDelayMs after the player is first in the game. Only toggles that are safe to switch on by
    // themselves are kept: nothing that freezes, hides, spawns, pauses, moves the player or changes the time,
    // and nothing from Beta test.
    static constexpr const char* kRememberIds[] = {
        "player.god", "player.autoheal", "player.keepvitals", "player.neverwanted", "player.wantedoff", "player.ignored",
        "player.policeignore", "player.noragdoll", "player.nodamage", "player.proofs", "player.stamina", "player.fastrun",
        "player.breath", "player.abilityfull", "weapon.infclip", "weapon.autorefill", "weapon.neverwear", "weapon.oneshot",
        "weapon.explosive", "weapon.ammolock", "weapon.keepdrop", "veh.god", "veh.autorepair", "veh.nofuel", "veh.nokeys",
        "veh.tyresproof", "veh.seatbelt", "world.nocops", "world.notrains", "world.noboats", "world.revealfog"};
    static constexpr std::uint32_t kRestoreDelayMs = 5000;
    static bool Remembered(const std::string& id) {
        for (const char* r : kRememberIds)
            if (id == r) return true;
        return false;
    }
    void SetModsFile(std::string path) {
        modsFile_ = std::move(path);
        savedMods_.clear();
        std::FILE* f = modsFile_.empty() ? nullptr : std::fopen(modsFile_.c_str(), "r");
        if (!f) return;
        char line[128];
        while (std::fgets(line, sizeof(line), f)) {
            char id[64] = {};
            if (line[0] != '#' && std::sscanf(line, "%63s", id) == 1) {
                const std::string kept = MergedInto(id);  // 2026-12-16: a merged row's remembered state goes to the one kept
                if (Remembered(kept.c_str()) && std::find(savedMods_.begin(), savedMods_.end(), kept) == savedMods_.end()) savedMods_.push_back(kept);
            }
        }
        std::fclose(f);
    }
    // What is on now; before the restore has run, what the file holds (so an early change does not forget the rest).
    void SaveMods() {
        if (modsFile_.empty()) return;
        std::vector<std::string> on = restored_ ? std::vector<std::string>() : savedMods_;
        for (const auto& f : features_) {
            if (f.kind != Kind::Toggle || !Remembered(f.id)) continue;
            auto it = std::find(on.begin(), on.end(), f.id);
            if (f.on && it == on.end()) on.push_back(f.id);
            else if (!f.on && it != on.end() && (restored_ || f.lastApply)) on.erase(it);
        }
        std::FILE* out = std::fopen(modsFile_.c_str(), "w");
        if (!out) return;
        std::fputs("# Chiev VI: mods switched back on when the game starts (Settings > Remember my mods)\n", out);
        for (const auto& id : on) std::fprintf(out, "%s\n", id.c_str());
        std::fclose(out);
        if (!restored_) savedMods_ = on;
    }
    const std::vector<std::string>& SavedMods() const { return savedMods_; }
    // Remember menu values (Kerosene 0.11.0's Remember Options): every slider and list the player changes is kept in
    // shvi\trainer_options.txt ("id value", floats in thousandths so no locale's decimal comma gets in the way) and put
    // back with Remember my mods, kRestoreDelayMs after the player is in the game. Only the value is put back: nothing
    // runs (a switched-on toggle that reads it, or a held slider such as Run speed or Grip, then uses it).
    // Pickers of lists that are read from the game or the player's files are left out: their order can change.
    static bool ValueKept(const Feature& f) {
        if (f.kind == Kind::Choice && !f.options.empty() && f.options.size() > 64) return false;  // a long game list
        static const char* const kNot[] = {"spawn.model", "tp.place", "tp.interior", "tp.slot", "player.outfits", "player.wardlist",
                                           "player.warditem", "player.tatlist", "player.looks", "veh.modlist", "veh.moditem"};
        for (const char* n : kNot)
            if (f.id == n) return false;
        return true;
    }
    void SetOptionsFile(std::string path) {
        optionsFile_ = std::move(path);
        savedValues_.clear();
        std::FILE* f = optionsFile_.empty() ? nullptr : std::fopen(optionsFile_.c_str(), "r");
        if (!f) return;
        char line[160], id[128];
        long long v = 0;
        while (std::fgets(line, sizeof(line), f))
            if (line[0] != '#' && std::sscanf(line, "%127s %lld", id, &v) == 2) savedValues_[id] = v;
        std::fclose(f);
    }
    void SaveValue(const Feature& f) {
        if (optionsFile_.empty() || !settings.rememberValues || !ValueKept(f)) return;
        savedValues_[f.id] = f.kind == Kind::Float ? static_cast<long long>(std::llround(static_cast<double>(f.f) * 1000.0)) : f.i;
        std::FILE* out = std::fopen(optionsFile_.c_str(), "w");
        if (!out) return;
        std::fputs("# Chiev VI: menu values put back when the game starts (Settings > Remember menu values)\n", out);
        for (const auto& [id, v] : savedValues_) std::fprintf(out, "%s %lld\n", id.c_str(), v);
        std::fclose(out);
    }
    int RestoreValues() {
        int n = 0;
        for (const auto& [id, v] : savedValues_) {
            Feature* f = Find(id);
            if (!f || !ValueKept(*f)) continue;
            if (f->kind == Kind::Float) f->f = std::clamp(static_cast<float>(static_cast<double>(v) / 1000.0), f->fmin, f->fmax);
            else if (f->kind == Kind::Int) f->i = std::clamp(static_cast<int>(v), f->imin, f->imax);
            else if (f->kind == Kind::Choice && !f->options.empty()) f->i = std::clamp(static_cast<int>(v), 0, static_cast<int>(f->options.size()) - 1);
            else continue;
            ++n;
        }
        return n;
    }
    void StepRestoreMods() {
        if (restored_) return;
        if (!Valid(ctx_.ped)) { pedSince_ = 0; return; }
        if (!pedSince_) pedSince_ = ctx_.nowMs ? ctx_.nowMs : 1;
        if (ctx_.nowMs - pedSince_ < kRestoreDelayMs) return;
        restored_ = true;
        if (settings.profileLock)
            if (Feature* lock = Find("player.profilelock"); lock && !lock->on && Usable(*lock)) {
                lock->on = true;
                if (!ActivateNow(*lock)) lock->on = false;
            }
        if (settings.rememberValues && RestoreValues()) Log("trainer: Remember menu values: " + std::to_string(savedValues_.size()) + " values put back");
        if (!settings.rememberMods) return;
        int n = 0;
        for (const auto& id : savedMods_) {
            Feature* f = Find(id);
            if (!f || f->kind != Kind::Toggle || f->on || !Usable(*f)) continue;
            f->on = true;
            if (ActivateNow(*f)) ++n;
            else f->on = false;
        }
        if (n) Notify("Remember my mods: " + std::to_string(n) + (n == 1 ? " mod" : " mods") + " switched back on");
    }

    void SaveSettings() const {
        if (settingsFile_.empty()) return;
        std::FILE* f = std::fopen(settingsFile_.c_str(), "w");
        if (!f) return;
        std::fprintf(f, "# Chiev VI settings\nmenu_size_percent %d\nkeyboard %d\ntype_search %d\nspawn_on_road %d\nown_spawned %d\nget_in %d\nlanguage %s\n",
                     static_cast<int>(settings.menuSize * 100.0f + 0.5f), settings.keyboard, settings.typeSearch ? 1 : 0,
                     settings.spawnOnRoad ? 1 : 0, settings.ownSpawned ? 1 : 0, settings.getIn ? 1 : 0, settings.language.c_str());
        std::fprintf(f, "remember_mods %d\ninput_v 2\n", settings.rememberMods ? 1 : 0);
        std::fprintf(f, "menu_style %d\n", settings.menuStyle);
        std::fprintf(f, "status_line %d\n", settings.showStatus ? 1 : 0);
        std::fprintf(f, "spawn_limit %d\n", settings.spawnLimit);
        std::fprintf(f, "profile_lock %d\nprofile_jason %d\nprofile_lucia %d\n", settings.profileLock ? 1 : 0,
                     settings.profileJason, settings.profileLucia);
        std::fprintf(f, "show_experimental %d\n", settings.showExperimental ? 1 : 0);
        std::fprintf(f, "experimental_notice %d\n", settings.experimentalNoticed ? 1 : 0);
        std::fprintf(f, "sidebar_ui %d\n", settings.sidebarUi ? 1 : 0);
        std::fprintf(f, "theme %d\nmenu_sounds %d\n", settings.theme, settings.menuSounds);
        std::fprintf(f, "real_names %d\ntry_on %d\n", settings.realNames ? 1 : 0, settings.tryOn ? 1 : 0);
        std::fprintf(f, "photos %d\n", settings.photos ? 1 : 0);
        std::fprintf(f, "menu_slow %d\n", settings.menuSlow);
        std::fprintf(f, "menu_blur %d\n", settings.menuBlur ? 1 : 0);
        std::fprintf(f, "menu_blur_strength %d\n", settings.menuBlurStrength);
        std::fprintf(f, "controller %d\n", settings.pad);
        std::fprintf(f, "quick_key %d\nquick_mod %d\nquick_pad %d\n", settings.quickKey, settings.quickMod, settings.quickPad);
        std::fprintf(f, "remember_values %d\n", settings.rememberValues ? 1 : 0);
        std::fprintf(f, "# menu_key: a second key that opens the menu besides F4: F1 F2 F3 F6 F7 F11 F12 Insert Home End\n"
                        "# PageUp PageDown Pause (larp uses F5, F8, F9 and F10). none: F4 only.\nmenu_key %s\n",
                     settings.menuKey ? MenuKeyName(settings.menuKey) : "none");
        std::fclose(f);
    }
    // Languages: the folder with the <code>.txt files (shvi\lang\). SetLanguage switches, keeps the choice and
    // rebuilds the menu; English needs no file. A language whose file is missing falls back to English.
    void SetLangDir(std::string dir) { langDir_ = std::move(dir); }
    void SetLanguage(const std::string& code) {
        settings.language = code.empty() ? "en" : code;
        langIndex_ = 0;
        for (std::size_t i = 0; i < lang::Languages().size(); ++i)
            if (settings.language == lang::Languages()[i].code) langIndex_ = static_cast<int>(i);
        shvi::ui::Translator() = nullptr;
        if (settings.language != "en") {
            lang::Table table;
            const std::string path = langDir_ + settings.language + ".txt";
            if (table.Load(path)) {
                const std::size_t texts = table.Size();
                shvi::ui::Translator() = lang::MakeTranslator(std::move(table), settings.language == "ar");
                Log("trainer: language " + settings.language + " (" + std::to_string(texts) + " texts)");
            } else {
                Log("trainer: language file " + path + " not found; the menu stays in English");
            }
        }
        NameCars();
        ++carsVersion_;  // rebuild the menu in the new language
        SaveSettings();
    }
    const std::string& Language() const { return settings.language; }
    // "'65 Albany Buccaneer" (the game's English text) as the menu lists cars: "Buccaneer (1965)", the make
    // being the list's heading. Empty when the model has no English name in the table.
    static std::string EnglishCarName(ModelKey key, const std::string& make) {
        const VehicleNameEn* b = std::begin(kVehicleNamesEn);
        const VehicleNameEn* e = std::end(kVehicleNamesEn);
        const VehicleNameEn* it = std::lower_bound(b, e, key, [](const VehicleNameEn& v, ModelKey k) { return v.key < k; });
        if (it == e || it->key != key) return {};
        std::string s = it->name;
        std::string year;
        if (s.size() > 4 && s[0] == '\'' && std::isdigit(static_cast<unsigned char>(s[1])) && std::isdigit(static_cast<unsigned char>(s[2])) && s[3] == ' ') {
            const int yy = (s[1] - '0') * 10 + (s[2] - '0');
            year = std::to_string(yy <= 40 ? 2000 + yy : 1900 + yy);
            s = s.substr(4);
        }
        if (!make.empty() && s.size() > make.size() + 1 && s.compare(0, make.size(), make) == 0 && s[make.size()] == ' ')
            s = s.substr(make.size() + 1);
        return year.empty() ? s : s + " (" + year + ")";
    }
    std::size_t FavoriteCount() const { return favs_.size(); }
    bool IsFavorite(ModelKey key) const {
        for (const Fav& f : favs_)
            if (f.key == key) return true;
        return false;
    }
    void ToggleFavorite(ModelKey key) {
        auto it = std::find_if(favs_.begin(), favs_.end(), [key](const Fav& f) { return f.key == key; });
        const bool removed = it != favs_.end();
        if (removed) {
            favs_.erase(it);
        } else {
            const Car* c = FindCar(key);
            favs_.push_back({key, c ? c->name : std::string()});
        }
        SaveFavorites();
        favDirty_ = true;
        char b[96];
        std::snprintf(b, sizeof(b), "trainer: %s 0x%016llX %s the favourites", removed ? "removed" : "added",
                      static_cast<unsigned long long>(key), removed ? "from" : "to");
        Log(b);
    }

private:
    std::vector<Car> cars_;
    int carsVersion_ = 0;
    int langIndex_ = 0;
    std::string langDir_;
    bool catalogGone_ = false;

public:
    int CarsVersion() const { return carsVersion_; }
    // A row's options changed while the game runs (the menu copies them when it is built): rebuild it.
    void OptionsChanged() { ++carsVersion_; }

private:
    // Spawns at least kSpawnGapMs apart: on 2026-11-30 (moto) and 2026-12-01 (third boat in 9 s) the game
    // crashed in its own code about a second after spawns in quick succession. A press sooner is ignored.
    static constexpr std::uint32_t kSpawnGapMs = 3000;
    std::uint32_t lastSpawn_ = 0;
    bool spawnedOnce_ = false;
    bool SpawnAllowed() {
        const std::uint32_t now = clock_();
        if (spawnedOnce_ && now - lastSpawn_ < kSpawnGapMs) {
            char b[112];
            std::snprintf(b, sizeof(b), "trainer: spawn ignored, %u ms since the last one (at least %u ms apart)",
                          now - lastSpawn_, kSpawnGapMs);
            Log(b);
            return false;
        }
        spawnedOnce_ = true;
        lastSpawn_ = now;
        return true;
    }
    // A press inside the gap is not lost: the last one waits and is spawned once the gap has passed.
    ModelKey pendingSpawn_ = 0;
    std::string CarLabel(ModelKey model) const {
        const Car* c = FindCar(model);
        if (c && !c->name.empty()) return c->name;
        char hex[24];
        std::snprintf(hex, sizeof(hex), "0x%016llX", static_cast<unsigned long long>(model));
        return hex;
    }
    void StepPendingSpawn(std::uint32_t now) {
        if (!pendingSpawn_ || (spawnedOnce_ && now - lastSpawn_ < kSpawnGapMs)) return;
        const ModelKey model = pendingSpawn_;
        pendingSpawn_ = 0;
        CheatVehicle(model);
    }
    void CheatVehicle(ModelKey model) {
        if (!model) { Log("trainer: no model selected"); return; }
        if (ks_.stage) { pendingSpawn_ = model; Notify("Spawning " + CarLabel(model) + " next."); return; }
        if (!KeroSpawn(model)) CheatVehicleOld(model);  // CheatVehicleOld checks SpawnAllowed (it starts the gap) itself
    }
    // ============================================================ the vehicle spawner, Kerosene's way (v0.6)
    // Kerosene 0.9.1/0.9.2 (MIT, src/vehicles.cpp and src/spawn.cpp): the game's own async CREATE_VEHICLE task, started
    // through ScriptHook VI's script_native_task (the core finds the calling script's Task<Vehicle> type, exactly what
    // Kerosene's spawn.cpp does), pinned until it finishes. Unlike the vehicle cheat it hands the vehicle back, so:
    //  * the model is loaded first, and a spot is picked clear of every vehicle around (the game's model dimensions,
    //    boxes on the ground plane): no more cars spawned inside traffic, exploding, jumping or sinking;
    //  * the car you sit in is held still while the new one is made, you are put in the new one, then the old one goes;
    //  * Despawn previous: one spawned car at a time; it is marked as yours; a police preset fits.
    // Off when the core lacks script_native_task, or the game refuses: the vehicle cheat (CheatVehicleOld) then.
    struct KFoot { float halfLen = 2.6f, halfWid = 1.15f, bottom = 1.0f; };
    struct KBox { float x, y, z, heading, halfLen, halfWid; };
    static constexpr std::uint64_t kVehicleTaskType = 0xB160382E3F59FF92ull;  // Task<Vehicle> (ViceHook / Kerosene)
    static constexpr float kSpawnGap = 1.2f;
    std::vector<std::pair<ModelKey, KFoot>> footCache_;
    KFoot Footprint(ModelKey key) {
        for (const auto& c : footCache_) if (c.first == key) return c.second;
        KFoot f;
        alignas(16) float mn[8] = {}, mx[8] = {};
        if (key && exists_("GET_MODEL_DIMENSIONS")) {
            const shvi_api* a = shvi::api();
            a->native_init(shvi::sdk::EngineHash("GET_MODEL_DIMENSIONS"));
            a->native_push64(key);
            a->native_push64(shvi_p2u(mn));
            a->native_push64(shvi_p2u(mx));
            a->native_call();
        }
        const float w = mx[0] - mn[0], l = mx[1] - mn[1], h = mx[2] - mn[2];
        if (std::isfinite(w) && std::isfinite(l) && std::isfinite(h) && w > 0.3f && w < 15.f && l > 0.5f && l < 40.f && h > 0.3f &&
            h < 25.f && mn[2] < 0.f && mn[2] > -6.f) {
            f.halfWid = std::max(std::fabs(mn[0]), std::fabs(mx[0]));
            f.halfLen = std::max(std::fabs(mn[1]), std::fabs(mx[1]));
            f.bottom = -mn[2];
        }
        if (footCache_.size() < 256) footCache_.emplace_back(key, f);
        return f;
    }
    static bool BoxesOverlap(const KBox& a, const KBox& b, float gap) {
        if (std::fabs(a.z - b.z) > 3.5f) return false;
        const float dx = b.x - a.x, dy = b.y - a.y;
        const float reach = std::hypot(a.halfLen, a.halfWid) + std::hypot(b.halfLen, b.halfWid) + gap;
        if (dx * dx + dy * dy > reach * reach) return false;
        const float axes[4][2] = {{-std::sin(a.heading), std::cos(a.heading)}, {std::cos(a.heading), std::sin(a.heading)},
                                  {-std::sin(b.heading), std::cos(b.heading)}, {std::cos(b.heading), std::sin(b.heading)}};
        auto radius = [](const KBox& o, const float* u) {
            const float fx = -std::sin(o.heading), fy = std::cos(o.heading);
            return o.halfLen * std::fabs(fx * u[0] + fy * u[1]) + o.halfWid * std::fabs(fy * u[0] - fx * u[1]);
        };
        for (const auto& u : axes)
            if (std::fabs(dx * u[0] + dy * u[1]) > radius(a, u) + radius(b, u) + gap) return false;
        return true;
    }
    static float HeadingRad(const Ref& e) { return A::GET_ENTITY_HEADING(e) * 3.14159265f / 180.0f; }
    KBox BoxOf(const Ref& v) {
        const Vec3 p = A::GET_ENTITY_COORDS(v, false);
        const KFoot f = Footprint(ModelOf(v));
        return KBox{p.x, p.y, p.z, HeadingRad(v), f.halfLen, f.halfWid};
    }
    static bool GroundZ(float x, float y, float fromZ, float* out) {
        if (!shvi::api()) return false;
        alignas(16) float z[8] = {}, n[8] = {};
        if (!A::GET_GROUND_Z_AND_NORMAL_FOR_3D_COORD(V(x, y, fromZ + 50.0f), shvi_p2u(z), shvi_p2u(n))) return false;
        if (!std::isfinite(z[0]) || z[0] == 0.0f) return false;
        *out = z[0];
        return true;
    }
    // Kerosene's findSpot: a row just past your front, beside you, then further rows ahead and one behind, all facing
    // your way; never a spot whose ground is well above you; false when nothing nearby is clear.
    bool FindSpawnSpot(const Ctx& c, const KFoot& fp, bool sideFirst, Vec3* pos, float* heading) {
        const Ref ref = c.inVehicle ? c.veh : c.ped;
        const Vec3 rp = A::GET_ENTITY_COORDS(ref, true);
        const float rh = HeadingRad(ref);
        const KFoot rf = c.inVehicle ? Footprint(ModelOf(c.veh)) : KFoot{0.5f, 0.5f, 1.0f};
        std::vector<KBox> obs;
        for (const Ref& v : Nearby(c, SHVI_ENTITY_VEHICLE, 60.0f, false)) obs.push_back(BoxOf(v));
        if (!c.inVehicle) obs.push_back(KBox{rp.x, rp.y, rp.z, 0.f, 0.6f, 0.6f});
        float baseZ = rp.z - rf.bottom;
        if (float gz; GroundZ(rp.x, rp.y, rp.z, &gz) && gz <= rp.z + 0.5f && gz > rp.z - rf.bottom - 3.f) baseZ = gz;
        const float fx = -std::sin(rh), fy = std::cos(rh), rx = std::cos(rh), ry = std::sin(rh);
        const float ahead = rf.halfLen + kSpawnGap + 0.8f + fp.halfLen, rowStep = fp.halfLen * 2.f + kSpawnGap + 0.8f;
        const float side = fp.halfWid * 2.f + kSpawnGap + 0.6f, beside = rf.halfWid + kSpawnGap + 0.6f + fp.halfWid;
        std::vector<std::pair<float, float>> local;  // (right, forward)
        if (sideFirst) { local.push_back({beside, 0.f}); local.push_back({-beside, 0.f}); }
        for (int row = 0; row < 3; ++row) {
            const float f = ahead + rowStep * row;
            local.push_back({0.f, f});
            for (int k = 1; k <= 3; ++k) { local.push_back({side * k, f}); local.push_back({-side * k, f}); }
            if (row == 0 && !sideFirst) { local.push_back({beside, 0.f}); local.push_back({-beside, 0.f}); }
        }
        for (int k = 0; k <= 2; ++k) {
            const float b = -(rf.halfLen + kSpawnGap + 0.8f + fp.halfLen);
            local.push_back({side * k, b});
            if (k) local.push_back({-side * k, b});
        }
        int bestRank = 3;
        for (const auto& l : local) {
            const float x = rp.x + rx * l.first + fx * l.second, y = rp.y + ry * l.first + fy * l.second;
            float gz = 0.f;
            const bool found = GroundZ(x, y, rp.z, &gz);
            if (found && gz > baseZ + 2.5f) continue;  // a hillside or a wall: a car ends up inside it
            const int rank = !found ? 1 : gz > baseZ - 2.5f ? 0 : 2;
            if (rank >= bestRank) continue;
            const float ground = rank == 0 ? gz : baseZ;
            const KBox b{x, y, ground + fp.bottom, rh, fp.halfLen, fp.halfWid};
            if (std::any_of(obs.begin(), obs.end(), [&](const KBox& o) { return BoxesOverlap(b, o, kSpawnGap); })) continue;
            *pos = V(x, y, ground + fp.bottom + 0.35f);
            *heading = rh * 180.0f / 3.14159265f;
            bestRank = rank;
            if (rank == 0) break;
        }
        return bestRank < 3;
    }

    struct KSpawn {
        int stage = 0;  // 0 idle, 1 loading the model, 2 waiting for the task
        ModelKey model = 0;
        std::uint32_t since = 0, stageSince = 0;
        std::uint64_t task = 0, pin = 0;
        Ref held{};     // the car the player sat in, held still meanwhile
        bool seat = false, inOld = false;
        float speed = 0.0f;
        int tries = 0;
        Vec3 pos{};
        float heading = 0.0f;
    };
    KSpawn ks_;
    // The gap as it was before this spawner's own try: a refused try made no car, so the fallback doesn't wait for it.
    bool keroPrevOnce_ = false;
    std::uint32_t keroPrevLast_ = 0;
    int keroRefusals_ = 0;  // refused spawns in a row; after 2 the vehicle cheat is used for the rest of the session
    std::vector<Ref> spawned_;          // vehicles this spawner made that may still exist
    std::vector<Ref> deleteQueue_;      // deleted on a tick where the game lets the menu delete (script_owner_tick)

    bool KeroSpawnAvailable() const {
        const shvi_api* a = shvi::api();
        return a && SHVI_API_HAS(a, script_native_task) && a->script_native_task && SHVI_API_HAS(a, script_object_pin) &&
               a->script_object_pin && SHVI_API_HAS(a, script_task_is_completed) && a->script_task_is_completed &&
               keroRefusals_ < 2 && !std::getenv("SHVI_OLD_SPAWNER");
    }
    void KeroRelease() {
        if (Valid(ks_.held) && A::DOES_ENTITY_EXIST(ks_.held)) A::FREEZE_ENTITY_POSITION(ks_.held, false);
        ks_.held = Ref{};
    }
    void KeroFail(const std::string& why, bool fallBack) {
        Log("trainer: spawner: " + CarLabel(ks_.model) + ": " + why);
        const ModelKey m = ks_.model;
        KeroRelease();
        ks_ = KSpawn{};
        if (fallBack) {
            if (++keroRefusals_ >= 2) Log("trainer: spawner: refused twice in a row: the vehicle cheat is used from now on");
            Log("trainer: spawner: using the game's vehicle cheat instead");
            spawnedOnce_ = keroPrevOnce_;  // the refused try made no car: no gap for it (it queued the same car forever)
            lastSpawn_ = keroPrevLast_;
            CheatVehicleOld(m);
        } else {
            Notify(CarLabel(m) + ": " + why);
        }
    }
    // false: this spawner can't run here (the caller uses the vehicle cheat).
    bool KeroSpawn(ModelKey model) {
        if (!KeroSpawnAvailable()) return false;
        if (ks_.stage) { pendingSpawn_ = model; Notify("Spawning " + CarLabel(model) + " next."); return true; }
        const std::uint32_t now = clock_();
        if (spawnedOnce_ && now - lastSpawn_ < kSpawnGapMs) { CheatVehicleOld(model); return true; }  // queues it, as before
        keroPrevOnce_ = spawnedOnce_;
        keroPrevLast_ = lastSpawn_;
        if (!SpawnAllowed()) return true;
        ks_ = KSpawn{};
        ks_.model = model;
        ks_.since = ks_.stageSince = clock_();
        ks_.stage = 1;
        shvi::invoke<std::uint64_t>(shvi::sdk::EngineHash("REQUEST_MODEL"), model, 0);
        Log("trainer: spawner: " + CarLabel(model) + ": loading the model");
        return true;
    }
    Ref seatCar_{};
    std::uint32_t seatAt_ = 0;
    float seatSpeed_ = 0.f;
    void StepSeatIn(std::uint32_t now) {
        if (!seatAt_ || now < seatAt_) return;
        const Ref v = seatCar_;
        seatCar_ = Ref{};
        seatAt_ = 0;
        if (!Valid(ctx_.ped) || !Valid(v) || !A::DOES_ENTITY_EXIST(v)) { Log("trainer: spawner: the car went before seating you"); return; }
        A::SET_PED_INTO_VEHICLE(ctx_.ped, v, -1);
        if (seatSpeed_ > 2.f && exists_("SET_VEHICLE_FORWARD_SPEED")) A::SET_VEHICLE_FORWARD_SPEED(v, seatSpeed_, false);
        Log("trainer: spawner: you're in it");
    }
    void StepKeroSpawn(std::uint32_t now) {
        StepDeleteQueue();
        StepSeatIn(now);
        if (!ks_.stage || !Valid(ctx_.ped)) return;
        const Ctx& c = ctx_;
        if (ks_.stage == 1) {
            const bool loaded = ModelQuery("HAS_MODEL_LOADED", ks_.model);
            if (!loaded && now - ks_.stageSince < 5000) {
                shvi::invoke<std::uint64_t>(shvi::sdk::EngineHash("REQUEST_MODEL"), ks_.model, 0);
                return;
            }
            // Despawn previous: the spawned cars you aren't in go first; the one you sit in waits until you're out.
            spawned_.erase(std::remove_if(spawned_.begin(), spawned_.end(), [](const Ref& v) { return !A::DOES_ENTITY_EXIST(v); }),
                           spawned_.end());
            ks_.inOld = !settings.keepPrevious && c.inVehicle &&
                        std::any_of(spawned_.begin(), spawned_.end(), [&](const Ref& v) { return Same(v, c.veh); });
            if (!settings.keepPrevious) {
                for (const Ref& v : spawned_)
                    if (!(c.inVehicle && Same(v, c.veh))) deleteQueue_.push_back(v);
            } else if (static_cast<int>(spawned_.size()) >= settings.spawnLimit) {  // Kerosene: the oldest you aren't in
                std::size_t keep = spawned_.size();
                std::vector<Ref> drop;
                for (const Ref& v : spawned_)
                    if (static_cast<int>(keep) >= settings.spawnLimit && !(c.inVehicle && Same(v, c.veh))) { drop.push_back(v); --keep; }
                for (const Ref& v : drop) {
                    deleteQueue_.push_back(v);
                    spawned_.erase(std::remove_if(spawned_.begin(), spawned_.end(), [&](const Ref& w) { return Same(w, v); }), spawned_.end());
                }
            }
            ks_.seat = (settings.getIn && !c.inVehicle) || ks_.inOld || (settings.getIn && c.inVehicle);
            ks_.speed = c.inVehicle ? A::GET_ENTITY_SPEED(c.veh) : 0.0f;
            if (c.inVehicle) { ks_.held = c.veh; A::FREEZE_ENTITY_POSITION(c.veh, true); }
            const KFoot fp = Footprint(ks_.model);
            if (!FindSpawnSpot(c, fp, c.inVehicle && ks_.speed > 3.f && !ks_.seat, &ks_.pos, &ks_.heading)) {
                KeroFail("no clear spot near you: move somewhere more open", false);
                return;
            }
            if (!StartCreateTask()) return;
            ks_.stage = 2;
            ks_.stageSince = now;
            return;
        }
        if (ks_.stage == 3) {  // the answer was unreadable: the car is looked for at the spot, never asked for twice
            const Ref v = FindKeroCar(c);
            if (Valid(v)) {
                Log("trainer: spawner: found the new car at the spot");
                FinishKeroSpawn(c, v, now);
            } else if (now - ks_.stageSince > 2500) {
                KeroFail("it didn't appear at the spot. Try again or another spot.", false);
            }
            return;
        }
        // stage 2: the task
        std::int32_t done = 0;
        if (shvi::api()->script_task_is_completed(ks_.task, &done) != SHVI_OK || !done) {
            if (now - ks_.stageSince > 10000) {
                // A running task must not be released (it corrupted the heap in ViceHook's tests): left pinned.
                KeroFail("the game didn't finish it within 10 s", false);
            }
            return;
        }
        // The runtime moves objects: the task is read where its pin's strong handle says it is now (Kerosene's
        // resolveStrong), not at the address the native returned (that copy finished with no vehicle in it).
        std::uint64_t at = 0;
        if (exists_("VI_PIN_OBJECT")) at = shvi::invoke<std::uint64_t>(shvi::sdk::EngineHash("VI_PIN_OBJECT"), ks_.pin);
        if (!at) at = ks_.task;
        std::uint64_t q[7] = {};
        bool read = guarded::Copy(q, static_cast<std::uintptr_t>(at), sizeof(q));
        if (read && ((q[2] >> 16) & 0xFF) != 5) {  // the object the handle names isn't done yet: next tick
            if (now - ks_.stageSince > 10000) KeroFail("the game didn't finish it within 10 s", false);
            return;
        }
        shvi::api()->script_object_unpin(ks_.pin);
        const Ref v{read ? q[5] : 0, read ? q[6] : 0};
        if (!read || q[4] || !Valid(v) || !A::DOES_ENTITY_EXIST(v)) {
            {
                char b[200];
                std::snprintf(b, sizeof(b), "trainer: spawner: task %s status %llu error 0x%llX entity %llX:%llX (at %s)",
                              read ? "read" : "unreadable", static_cast<unsigned long long>((q[2] >> 16) & 0xFF),
                              static_cast<unsigned long long>(q[4]), static_cast<unsigned long long>(q[5]),
                              static_cast<unsigned long long>(q[6]), at == ks_.task ? "returned address" : "pinned handle");
                Log(b);
            }
            // The task's answer can't always be read, but the car is usually made (asking again made two or three of
            // them, seen in game 2026-12-08): look for it at the spot instead of asking again.
            ks_.stage = 3;
            ks_.stageSince = now;
            return;
        }
        FinishKeroSpawn(c, v, now);
    }
    // The new car of this model at the spawn spot, or an empty Ref.
    Ref FindKeroCar(const Ctx& c) const {
        Ref best{};
        float bestD = 8.f * 8.f;
        for (const Ref& v : Nearby(c, SHVI_ENTITY_VEHICLE, 40.0f, false)) {
            if (ModelOf(v) != ks_.model || std::any_of(spawned_.begin(), spawned_.end(), [&](const Ref& o) { return Same(o, v); })) continue;
            const float d = Dist2(A::GET_ENTITY_COORDS(v, false), ks_.pos);
            if (d < bestD) { bestD = d; best = v; }
        }
        return best;
    }
    bool StartCreateTask() {
        // Kerosene's cells (ViceHook's block): model +0x00, -1 at +0x1C, position +0x20, heading +0x30, flags 0x10100 at
        // +0x38, -1.0f at +0x54, then the cancel token (0); the core adds the task type's token as the last cell.
        std::uint64_t cells[13] = {ks_.model, 0, 0, 0xFFFFFFFF00000000ull};
        cells[4] = PackXY(ks_.pos);
        cells[5] = shvi_f2u(ks_.pos.z);
        cells[6] = shvi_f2u(ks_.heading);
        cells[7] = 0x10100;
        cells[10] = 0xBF80000000000000ull;
        const shvi_api* a = shvi::api();
        std::uint64_t task = 0;
        int rc = a->script_native_task(shvi::sdk::EngineHash("VI_CREATE_VEHICLE_ASYNC"), kVehicleTaskType, cells, 13, &task);
        if (rc == SHVI_OK && task) rc = a->script_object_pin(task, &ks_.pin);
        if (rc != SHVI_OK || !task) {
            char b[96];
            std::snprintf(b, sizeof(b), "the create task didn't start (status %d)", rc);
            KeroFail(b, true);
            return false;
        }
        ks_.task = task;
        return true;
    }
    void FinishKeroSpawn(const Ctx&, const Ref& v, std::uint32_t now) {
        spawned_.push_back(v);
        lastCheatVeh_ = v;
        shvi::invoke<std::uint64_t>(shvi::sdk::EngineHash("SET_MODEL_AS_NO_LONGER_NEEDED"), ks_.model);
        if (exists_("SET_VEHICLE_ON_GROUND_PROPERLY")) A::SET_VEHICLE_ON_GROUND_PROPERLY(v, true, 0, false);
        std::string how;
        if (policePreset_ && policeModel_ == ks_.model) {  // Spawn police / service version, only on the car it was picked for
            A::_APPLY_VEHICLE_PRESET_BY_HASH(v, static_cast<std::int32_t>(policePreset_));
            char ph[24];
            std::snprintf(ph, sizeof(ph), ", preset 0x%08X", policePreset_);
            how += ph;
        }
        policePreset_ = 0;
        // No tracker removal here: twice (2026-12-08 Elegy, 2026-12-09 Paragon) the game closed right after a spawn whose
        // tracker was taken off, the second time in SET_PED_INTO_VEHICLE just below. Vehicle > Remove tracker still does it.
        if (settings.ownSpawned && MarkMine(v)) how += ", yours";
        if (ks_.seat) {
            // 2026-12-09 Paragon and 2026-12-10 APC: SET_PED_INTO_VEHICLE faulted in the same tick the car appeared and
            // the game closed. The seat-in now waits 300 ms and checks the car is still there (StepSeatIn).
            seatCar_ = v;
            seatAt_ = now + 300;
            seatSpeed_ = ks_.speed;
            how += ", seating you";
        }
        // the car you were in stays held until you're out of it, then goes (Despawn previous)
        if (ks_.inOld && Valid(ks_.held)) deleteQueue_.push_back(ks_.held);
        else KeroRelease();
        ks_.held = Ref{};
        char b[200];
        std::snprintf(b, sizeof(b), "trainer: spawner: %s made at (%.1f, %.1f, %.1f) after %u ms%s", CarLabel(ks_.model).c_str(), ks_.pos.x,
                      ks_.pos.y, ks_.pos.z, now - ks_.since, how.c_str());
        Log(b);
        Show("Spawned " + CarLabel(ks_.model));
        if (FeatureOn("veh.spawnnokey")) WatchNoKey(v);
        spawnedOnce_ = true;
        lastSpawn_ = now;
        ks_ = KSpawn{};
    }
    // DELETE_VEHICLE acts for the running script, so it waits for a tick where the game lets the menu own entities.
    void StepDeleteQueue() {
        if (deleteQueue_.empty() || shvi::script_owner_tick() != SHVI_OK) return;
        std::vector<Ref> left;
        for (const Ref& v : deleteQueue_) {
            if (!A::DOES_ENTITY_EXIST(v)) continue;
            if (ctx_.inVehicle && Same(ctx_.veh, v)) { left.push_back(v); continue; }  // still in it: later
            A::FREEZE_ENTITY_POSITION(v, false);
            ForgetMine(v);
            A::SET_ENTITY_AS_MISSION_ENTITY(v, true, true);
            Ref ref = v;
            A::DELETE_VEHICLE(shvi_p2u(&ref));
            if (A::DOES_ENTITY_EXIST(v)) { ref = v; A::DELETE_ENTITY(shvi_p2u(&ref)); }
            Log(A::DOES_ENTITY_EXIST(v) ? "trainer: spawner: the game kept the previous vehicle" : "trainer: spawner: previous vehicle removed");
            spawned_.erase(std::remove_if(spawned_.begin(), spawned_.end(), [&](const Ref& s) { return Same(s, v); }), spawned_.end());
        }
        deleteQueue_ = std::move(left);
    }
    void CheatVehicleOld(ModelKey model) {
        if (!model) { Log("trainer: no model selected"); return; }
        const std::uint32_t now = clock_();
        if (spawnedOnce_ && now - lastSpawn_ < kSpawnGapMs) {
            pendingSpawn_ = model;
            const std::uint32_t left = kSpawnGapMs - (now - lastSpawn_);
            Notify("Spawning " + CarLabel(model) + " in " + std::to_string((left + 999) / 1000) + " s.");
            char b[112];
            std::snprintf(b, sizeof(b), "trainer: spawn queued, %u ms since the last one (at least %u ms apart)", now - lastSpawn_,
                          kSpawnGapMs);
            Log(b);
            return;
        }
        if (!SpawnAllowed()) return;
        // In a vehicle, the cheat is always asked to keep its last vehicle. Without that it removes it at once,
        // with the player in it, and the game crashed 3 times in 10 such spawns (30/11 to 02/12, each time on the
        // second spawn in a row from a vehicle, just after the player was put in the new one). The vehicle left
        // behind is the game's to clear, like any parked one.
        const bool riding = ctx_.inVehicle && !settings.keepPrevious;
        const std::int32_t flags = settings.keepPrevious || riding ? 1 : 0;
        const std::uint64_t queued = shvi::invoke<std::uint64_t>(shvi::sdk::EngineHash("VI_CHEAT_SPAWN_VEHICLE"), model, flags);
        char m[224];
        std::snprintf(m, sizeof(m), "trainer: vehicle 0x%016llX '%s' %s%s", static_cast<unsigned long long>(model), CarLabel(model).c_str(),
                      (queued & 0xFFFFFFFF) ? "asked of the game's vehicle cheat" : "not spawned (cheat spawn unavailable)",
                      riding ? " (the vehicle you are in is kept)" : "");
        Log(m);
        if (!(queued & 0xFFFFFFFF)) { Notify(CarLabel(model) + ": the game refused the spawn (try again in a moment)."); return; }
        StartSeat(model);  // watched either way: seated, or put on the ground
    }
    // The 12-cell block exactly as the game's own initializer (native.func_00D151) and its caller leave it:
    // model +0x00, -1 +0x1C, position +0x20, heading +0x30, byte +0x3A = 1, byte +0x45 = 1, -1.0f +0x54.
    void SpawnVehicle(const Ctx& c, ModelKey model) {
        if (!model) { Log("trainer: no model selected"); return; }
        Vec3 p = Ahead(c);
        std::uint64_t b[12] = {};
        b[0] = model;
        b[3] = 0xFFFFFFFFull << 32;
        b[4] = PackXY(p);
        b[5] = shvi_f2u(p.z);
        b[6] = shvi_f2u(A::GET_ENTITY_HEADING(c.ped));
        b[7] = 1ull << 16;
        b[8] = 1ull << 40;
        b[10] = static_cast<std::uint64_t>(shvi_f2u(-1.0f)) << 32;
        const char* experiment = std::getenv("SHVI_EXPERIMENTAL_VEHICLE");
        if (!experiment || std::strcmp(experiment, "1") || !shvi::api() ||
            !SHVI_API_HAS(shvi::api(), script_object_pin) || !SHVI_API_HAS(shvi::api(), script_object_unpin) ||
            !shvi::api()->script_object_pin || !shvi::api()->script_object_unpin) {
            Log("trainer: vehicle experiment requires opt-in and task pin support");
            return;
        }
        if (!SpawnAllowed()) return;
        std::uint64_t args[13] = {};
        std::copy(std::begin(b), std::end(b), args);
        retry_.active = false;
        StartSpawnWatch(SHVI_ENTITY_VEHICLE, model, p);
        std::uint64_t task = 0;
        const int rc = callScript_(0x48391B87u, 0xFFFFFF01u, args, 13, &task, 1);
        LogScriptCall("experimental vehicle creation", model, rc, task);
        watch_.task = rc == SHVI_OK ? task : 0;
        if (!watch_.task) { EndWatch(); return; }
        PinWatchedTask();
        if (!watch_.pin) {
            Log("trainer: vehicle task could not be pinned; no further attempt will be made");
            EndWatch();
        }
    }
    // Peds and objects are created through the game's own script wrappers in module "native"
    // (program 0x48391B87), which pass a valid Task<T> type themselves:
    //   func_018247(model, pos (2 cells), heading, 3 flags, 2 cells, int, flag, 2 cells) -> task   (ped)
    //   func_01BE38(model, pos (2 cells), 2 flags, 1 cell, 2 flags, int, cancellation token) -> task (object)
    // The offsets are for build 1794606036. The flags' meaning is not known; they are left false.
    static constexpr std::uint32_t kNativeModule = 0x48391B87u, kCreatePedWrapper = 0x18247u, kCreateObjectWrapper = 0x1BE38u;
    void LogScriptCall(const char* what, ModelKey model, int rc, std::uint64_t task) {
        char m[160];
        std::snprintf(m, sizeof(m), "trainer: %s 0x%llX -> status %d, task 0x%llX", what, static_cast<unsigned long long>(model), rc, static_cast<unsigned long long>(task));
        Log(m);
        if (rc == SHVI_OK && task) DumpTask(task, "at return");
        shownLog_ = logCount_;  // diagnostics: in shvi.log only, not on screen
    }
    static void BumpWord(std::uint64_t at) { guarded::Bump16(static_cast<std::uintptr_t>(at)); }
    static bool ReadWordsAt(std::uint64_t at, std::uint64_t* q, int n) {
        return guarded::Copy(q, static_cast<std::uintptr_t>(at), static_cast<std::size_t>(n) * 8);
    }
    void DumpTask(std::uint64_t task, const char* when) {  // the 24-byte object header sits before the reference
        std::uint64_t q[12] = {};
        char d[360];
        if (!ReadWordsAt(task - 0x20, q, 12)) { Log("trainer: task unreadable"); return; }
        std::snprintf(d, sizeof(d), "trainer: task %s -0x20 %llX %llX %llX %llX | +0x00 %llX %llX %llX %llX | +0x20 %llX %llX %llX %llX", when,
                      (unsigned long long)q[0], (unsigned long long)q[1], (unsigned long long)q[2], (unsigned long long)q[3],
                      (unsigned long long)q[4], (unsigned long long)q[5], (unsigned long long)q[6], (unsigned long long)q[7],
                      (unsigned long long)q[8], (unsigned long long)q[9], (unsigned long long)q[10], (unsigned long long)q[11]);
        Log(d);
        shownLog_ = logCount_;
    }
    // After a creation request: look for a new entity of that model near the requested point, for 90 s.
    struct CollectionScan {
        bool active = false;
        int index = -1, best = -1, bestCount = -1;
        std::uint32_t next = 0;
    };
    CollectionScan scan_;
    int CountListedWeapons(const Ref& ped) {
        int n = 0;
        for (const HashName& w : kWeapons) n += A::HAS_PED_GOT_WEAPON(ped, w.hash, 0, false) ? 1 : 0;
        return n;
    }
    void StepCollectionScan() {
        if (!scan_.active || ctx_.nowMs < scan_.next || !Valid(ctx_.ped)) return;
        const int total = static_cast<int>(std::size(kWeaponCollections));
        char b[160];
        if (scan_.index >= 0 && scan_.index < total) {  // result of the collection applied last time
            int n = CountListedWeapons(ctx_.ped);
            std::snprintf(b, sizeof(b), "trainer: collection %d %s (0x%08X): %d listed weapons", scan_.index, kWeaponCollections[scan_.index].name,
                          kWeaponCollections[scan_.index].hash, n);
            Log(b);
            if (n > scan_.bestCount) { scan_.bestCount = n; scan_.best = scan_.index; }
        }
        ++scan_.index;
        while (scan_.index < total && kWeaponCollections[scan_.index].hash == 0x066532DDu) ++scan_.index;  // the type constant, not a collection
        if (scan_.index < total) {
            A::_GIVE_WEAPON_COLLECTION_TO_PED(ctx_.ped, kWeaponCollections[scan_.index].hash, 0x066532DDu);
            scan_.next = ctx_.nowMs + 5000;  // the weapons arrive some seconds after the call (0.5 s read nothing, run 48)
            return;
        }
        scan_.active = false;
        if (scan_.best >= 0) {
            A::_GIVE_WEAPON_COLLECTION_TO_PED(ctx_.ped, kWeaponCollections[scan_.best].hash, 0x066532DDu);
            std::snprintf(b, sizeof(b), "trainer: largest collection is %d %s with %d listed weapons; applied", scan_.best,
                          kWeaponCollections[scan_.best].name, scan_.bestCount);
            Log(b);
        }
    }
    struct SpawnWatch {
        bool active = false;
        std::uint32_t kind = 0;
        ModelKey model = 0;
        std::uint32_t until = 0, next = 0;
        Vec3 pos{};
        int before = 0;
        std::uint64_t task = 0;  // the Task the wrapper returned; scripts read its result at +0x28 (native.func_00F428)
        std::uint64_t pin = 0;   // ABI 1.7 pin that keeps the task alive while it is watched
        std::vector<Ref> known;  // every entity of that kind that existed before the request
        int newLogged = 0;
        int dumps = 0, changes = 0;
        std::uint64_t last[12] = {};
    };
    static bool ReadTaskWords(std::uint64_t task, std::uint64_t* q) {
        return guarded::Copy(q, static_cast<std::uintptr_t>(task), 64);
    }
    // The task is a script object we do not own; it may be gone. Read it under SEH.
    static bool ReadTaskResult(std::uint64_t task, Ref* out) {
        return guarded::Copy(out, static_cast<std::uintptr_t>(task) + 0x28, sizeof(Ref));
    }
    SpawnWatch watch_;
    Ref lastSpawned_{};
    Ref lastCharacter_{};
    int CountModelNear(std::uint32_t kind, ModelKey model, const Vec3& pos, float radius) {
        if (!exists_("GET_ENTITY_MODEL") || !exists_("GET_ENTITY_COORDS")) return -1;
        std::vector<Ref> buf(512);
        int n = shvi::world_get_all(kind, buf.data(), static_cast<int>(buf.size()));
        int hits = 0;
        for (int i = 0; i < n && i < static_cast<int>(buf.size()); ++i) {
            const Ref& r = buf[static_cast<std::size_t>(i)];
            if (!Valid(r) || ModelOf(r) != model) continue;
            if (Dist2(A::GET_ENTITY_COORDS(r, false), pos) <= radius * radius) ++hits;
        }
        return hits;
    }
    void StartSpawnWatch(std::uint32_t kind, ModelKey model, const Vec3& pos) {
        if (watch_.active) EndWatch();
        watch_ = SpawnWatch{true, kind, model, ctx_.nowMs + 90000, ctx_.nowMs + 1000, pos, CountModelNear(kind, model, pos, 30.0f)};
        watch_.known.resize(1024);
        int n = shvi::world_get_all(kind, watch_.known.data(), 1024);
        watch_.known.resize(static_cast<std::size_t>(n < 0 ? 0 : (n > 1024 ? 1024 : n)));
    }
    // Any entity of the watched kind that did not exist before the request, wherever it is.
    void LogNewEntities() {
        if (!watch_.active || watch_.newLogged >= 12) return;
        std::vector<Ref> all(1024);
        int n = shvi::world_get_all(watch_.kind, all.data(), static_cast<int>(all.size()));
        for (int i = 0; i < n && i < static_cast<int>(all.size()); ++i) {
            const Ref& r = all[static_cast<std::size_t>(i)];
            if (!Valid(r)) continue;
            bool old = false;
            for (const Ref& k : watch_.known)
                if (k.lo == r.lo && k.hi == r.hi) { old = true; break; }
            if (old) continue;
            watch_.known.push_back(r);
            ModelKey mdl = ModelOf(r);
            if (mdl != watch_.model) continue;  // ambient entities come and go; only our model matters
            Vec3 at = A::GET_ENTITY_COORDS(r, true);
            char b[220];
            std::snprintf(b, sizeof(b), "trainer: NEW entity with the requested model 0x%llX: %llX:%llX at %.1f %.1f %.1f (%.1f m from the request point)", static_cast<unsigned long long>(mdl),
                          (unsigned long long)r.lo, (unsigned long long)r.hi, at.x, at.y, at.z, std::sqrt(Dist2(at, watch_.pos)));
            Log(b);
            lastSpawned_ = r;
            ++watch_.newLogged;
        }
    }
    void CheckSpawnWatch() {
        LogNewEntities();
        if (watch_.active && watch_.task && watch_.changes < 14) {  // every tick: log the task whenever it changes
            std::uint64_t q[12] = {};
            if (ReadWordsAt(watch_.task - 0x20, q, 12) && std::memcmp(q, watch_.last, sizeof(q)) != 0) {
                std::memcpy(watch_.last, q, sizeof(q));
                ++watch_.changes;
                DumpTask(watch_.task, "changed");
                Ref made{q[9], q[10]};  // +0x28
                if (Valid(made)) {
                    char d[200];
                    Vec3 at = A::GET_ENTITY_COORDS(made, false);
                    std::snprintf(d, sizeof(d), "trainer: task result %llX:%llX, model 0x%llX, at %.1f %.1f %.1f", (unsigned long long)made.lo,
                                  (unsigned long long)made.hi, static_cast<unsigned long long>(ModelOf(made)), at.x, at.y, at.z);
                    Log(d);
                    lastSpawned_ = made;
                }
            }
        }
        if (!watch_.active || ctx_.nowMs < watch_.next) return;
        watch_.next = ctx_.nowMs + 1000;
        int now = CountModelNear(watch_.kind, watch_.model, watch_.pos, 30.0f);
        char m[200];
        Ref made{};
        if (watch_.task && ReadTaskResult(watch_.task, &made) && Valid(made)) {
            ModelKey mdl = ModelOf(made);
            Vec3 at = A::GET_ENTITY_COORDS(made, false);
            std::snprintf(m, sizeof(m), "trainer: spawn confirmed by the task: reference %llX:%llX, model 0x%llX, at %.1f %.1f %.1f",
                          static_cast<unsigned long long>(made.lo), static_cast<unsigned long long>(made.hi), static_cast<unsigned long long>(mdl), at.x, at.y, at.z);
            Log(m);
            lastSpawned_ = made;
            if (watch_.kind == SHVI_ENTITY_PED) {
                if (menuPeds_.size() >= 16) menuPeds_.erase(menuPeds_.begin());
                menuPeds_.push_back(made);
            }
            const bool forSwitch = watch_.kind == SHVI_ENTITY_PED && swap_.waitSpawn && mdl == swap_.model;
            EndWatch();
            if (forSwitch) TakeOver(made);
            return;
        }
        if (watch_.task && (watch_.dumps < 3 || watch_.dumps % 10 == 0)) {
            DumpTask(watch_.task, "later");
            std::vector<Ref> all(512);
            char d[96];
            std::snprintf(d, sizeof(d), "trainer: %d entities of that kind in the world", shvi::world_get_all(watch_.kind, all.data(), 512));
            Log(d);
        }
        ++watch_.dumps;
        if (now > watch_.before) {
            std::snprintf(m, sizeof(m), "trainer: spawn confirmed: %d entit%s of model 0x%llX near the spawn point (was %d)", now, now == 1 ? "y" : "ies",
                          static_cast<unsigned long long>(watch_.model), watch_.before);
            Log(m);
            EndWatch();
        } else if (ctx_.nowMs >= watch_.until) {
            std::snprintf(m, sizeof(m), "trainer: spawn not seen after 90 s: %d of model 0x%llX near the spawn point (was %d)", now, static_cast<unsigned long long>(watch_.model), watch_.before);
            Log(m);
            EndWatch();
        }
    }
    // 2026-12-09, larp 1.3.0: IS_MODEL_A_VEHICLE answered yes for the player's own model, so bodyguards never
    // spawned. A model the game calls a person is a person; it is refused only when the game says vehicle and not person.
    bool NotAPerson(ModelKey model) {
        if (!ModelQuery("IS_MODEL_A_VEHICLE", model)) return false;
        const bool ped = exists_("IS_MODEL_A_PED") && ModelQuery("IS_MODEL_A_PED", model);
        char b[128];
        std::snprintf(b, sizeof(b), "trainer: model 0x%llX: IS_MODEL_A_VEHICLE yes, IS_MODEL_A_PED %s",
                      static_cast<unsigned long long>(model), ped ? "yes (spawned as a person)" : "no");
        Log(b);
        return !ped;
    }
    void SpawnPed(const Ctx& c, ModelKey model, const Vec3* where = nullptr) {
        if (!model) { Log("trainer: no model selected"); return; }
        if (NotAPerson(model)) { Log("trainer: that model is a vehicle, not a person"); return; }
        Vec3 p = where ? *where : Ahead(c);
        StartSpawnWatch(SHVI_ENTITY_PED, model, p);
        if (exists_("VI_SPAWN_PED")) {  // M0's creation (the script wrapper below made nobody on larp 1.3.0)
            m0Spawn_ = M0Spawn{true, model, p, A::GET_ENTITY_HEADING(c.ped) * 0.0174532925f, c.nowMs};
            StepM0Spawn();
            return;
        }
        std::uint64_t a[13] = {};
        a[0] = model;
        a[1] = PackXY(p);
        a[2] = shvi_f2u(p.z);
        a[3] = shvi_f2u(A::GET_ENTITY_HEADING(c.ped));
        a[6] = 1;   // the third flag and the one after the int are 1 where a shipped script calls the native
        a[10] = 1;  // directly (lib_C3607FD5 func_06F906); the two cells and the int between them stay 0
        std::uint64_t task = 0;
        int rc = callScript_(kNativeModule, kCreatePedWrapper, a, 13, &task, 1);
        LogScriptCall("ped creation", model, rc, task);
        watch_.task = rc == SHVI_OK ? task : 0;
        if (FailedAtOnce(watch_.task)) { ScheduleRetry(true, model); return; }
        retry_.active = false;
        PinWatchedTask();
    }
    struct M0Spawn {
        bool active = false;
        ModelKey model = 0;
        Vec3 pos{};
        float heading = 0;
        std::uint32_t since = 0;
    } m0Spawn_;
    // Called every tick while a person is being made: VI_SPAWN_PED answers 2 while the model streams in.
    void StepM0Spawn() {
        if (!m0Spawn_.active) return;
        const int r = shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_SPAWN_PED"), m0Spawn_.model, m0Spawn_.pos.x,
                                                 m0Spawn_.pos.y, m0Spawn_.pos.z, m0Spawn_.heading);
        if (r == 2 && ctx_.nowMs - m0Spawn_.since < 15000) return;
        m0Spawn_.active = false;
        char b[160];
        std::snprintf(b, sizeof(b), "trainer: VI_SPAWN_PED 0x%llX returned %d after %u ms", static_cast<unsigned long long>(m0Spawn_.model), r,
                      ctx_.nowMs - m0Spawn_.since);
        Log(b);
        if (r != 1) {
            Notify(r == 2 ? "That person's model took too long to load" : "The game made nobody (" + std::to_string(r) + ")");
            EndWatch();
        }
    }
    // A creation that fails one of the engine's gates (0x14115B2F0: no script instance that may own entities on
    // this thread, model, pool) hands back a task that is already complete (status 5) with no entity. The owner
    // depends on the script thread the tick borrowed, so the same request on a later tick can pass.
    static bool FailedAtOnce(std::uint64_t task) {
        std::uint64_t q[4] = {};
        if (!task || !ReadWordsAt(task, q, 4)) return false;
        Ref made{};
        ReadTaskResult(task, &made);
        return ((q[2] >> 16) & 0xFF) == 5 && !Valid(made);
    }
    struct Retry {
        bool active = false, ped = true;
        ModelKey model = 0;
        int attempts = 0;
        std::uint32_t next = 0;
    };
    Retry retry_;
    void ScheduleRetry(bool ped, ModelKey model) {
        if (!retry_.active || retry_.model != model || retry_.ped != ped) retry_ = Retry{true, ped, model, 0, 0};
        if (++retry_.attempts > 300) {
            Log("trainer: creation still refused after 300 tries (model, position or no owning script on any thread)");
            retry_.active = false;
            EndWatch();
            return;
        }
        retry_.next = ctx_.nowMs;  // every tick: only a tick inside a script that may create passes
        watch_.task = 0;
        if (retry_.attempts == 1 || retry_.attempts % 50 == 0) {
            char m[128];
            std::snprintf(m, sizeof(m), "trainer: creation refused at once (try %d); trying again on a later tick", retry_.attempts);
            Log(m);
        }
    }
    // Map reveal (Kerosene 0.10.1, Kyuhl's pull request #48, MIT): SET_MINIMAP_FOW_REVEAL_COORDINATE only acts on a fog map
    // the fog manager knows, and on 1.0.2.1 it holds one, 0x36548962. A point every 25 m over the map's extent (the 1,414
    // places span x -9832..3147, y -8000..8929, with a margin), a few milliseconds of calls a tick, then the map is told to
    // update. The cleared fog is saved; the game can only fog the whole map again, so the row asks for a second press.
    static constexpr float kRevealMinX = -10500, kRevealMaxX = 3800, kRevealMinY = -8700, kRevealMaxY = 9600, kRevealStep = 25;
    static constexpr std::uint32_t kFogMap = 0x36548962u;
    struct RevealState {
        bool active = false;
        int next = 0;
        std::uint32_t fog = kFogMap;
        std::uint32_t askedAt = 0, started = 0;
    } reveal_;
    static int RevealCols() { return static_cast<int>((kRevealMaxX - kRevealMinX) / kRevealStep) + 1; }
    static int RevealRows() { return static_cast<int>((kRevealMaxY - kRevealMinY) / kRevealStep) + 1; }
    void StepReveal() {
        if (!reveal_.active) return;
        const int cols = RevealCols(), total = cols * RevealRows();
        const auto until = std::chrono::steady_clock::now() + std::chrono::microseconds(4000);  // 4 ms of calls a tick
        for (int k = 0; reveal_.next < total; ++k, ++reveal_.next) {
            float x = kRevealMinX + (reveal_.next % cols) * kRevealStep, y = kRevealMinY + (reveal_.next / cols) * kRevealStep;
            A::SET_MINIMAP_FOW_REVEAL_COORDINATE(V(x, y, 0.0f), reveal_.fog);
            if ((k & 63) == 63 && std::chrono::steady_clock::now() >= until) { ++reveal_.next; break; }
        }
        if (reveal_.next >= total) {
            reveal_.active = false;
            if (exists_("_SET_MINIMAP_FOW_SHOULD_UPDATE")) A::_SET_MINIMAP_FOW_SHOULD_UPDATE(true, reveal_.fog);
            char b[120];
            std::snprintf(b, sizeof(b), "trainer: map reveal done, %d points, fog map 0x%08X, %.1f s", total, reveal_.fog,
                          (clock_() - reveal_.started) / 1000.0);
            Log(b);
            Notify("Map revealed: open the pause map");
        }
    }

    // ============================================================ Kerosene 0.10.1 (ACDevkit and contributors, MIT; see NOTICE)
    // Ported as Kerosene does it: Focus (player.cpp), Lock Wanted (wanted.cpp), Relationship (relationship.cpp, mzaawy #49),
    // Criminal Profile (criminal.cpp), No Key Needed (nokey.cpp, Gamen0ut #54), Fuel (fuel.cpp), Play as Nearest NPC
    // (game.cpp, woxa99 #20). Relationship writes game memory on Xbox Series 1.0.2.1 only.
    struct K0101 {
        std::uint32_t nextFocus = 0, nextWanted = 0, nextCrim = 0, nextRel = 0, nextFuel = 0, nextCash = 0;
        int wanted = -1;
        float crimScore[2] = {0, 0};
        int crimCond[2] = {0, 0};
        bool crimLocked[2] = {false, false};
        int relLocked = -1;
        bool relPending = false;
        int relPoints = 0;
        std::uint32_t relDue = 0;
        std::uintptr_t relObj = 0;
        Ref fuelHeld{};
        std::uint32_t fuelReassert = 0;
        std::int64_t cashLock = -1, bankLock = -1;
        struct Job { Ref v; std::uint32_t born = 0; int next = 0; };
        std::vector<Job> noKey;
    } k01_;
    static constexpr std::uint32_t kCrimKey[2] = {0x257E5BACu, 0x2FE5AF54u};  // joaat("jason"), joaat("lucia")
    static constexpr float kCrimScore[4] = {0.f, -26.f, -56.f, -85.f};
    static constexpr int kCrimProfile[4] = {7, 5, 4, 2};
    static const char* CrimName(int i) {
        static const char* const n[] = {"Professional", "Hardened", "Violent", "Psycho", "Irredeemable"};
        return i >= 0 && i < 5 ? n[i] : "?";
    }
    static float CrimClamp(float v) { return v < -100.f ? -100.f : v > 10.f ? 10.f : v; }
    float CrimScore(int w) { return shvi::nativedb::PLAYER::_0xDBC5FD94E329B1B7(static_cast<std::int32_t>(kCrimKey[w])); }
    int CrimCond(int w) { return shvi::nativedb::PLAYER::_0x8E7E5529D775CC9F(static_cast<std::int32_t>(kCrimKey[w])); }
    void CrimSetScore(int w, float v) { shvi::nativedb::PLAYER::_0x4FA3A918D3A62600(kCrimKey[w], CrimClamp(v)); }
    void CrimSetCond(int w, int c) { shvi::nativedb::PLAYER::_0xB99BA0E3611EFFBB(static_cast<std::int32_t>(kCrimKey[w]), c); }
    int CrimPick(int w) {
        if (CrimCond(w) == 3) return 4;
        const int v = shvi::nativedb::PLAYER::_0x6FD083FFCF8D1155(kCrimKey[w]);
        for (int i = 0; i < 4; ++i)
            if (kCrimProfile[i] == v) return i;
        const float s = CrimScore(w);
        return s > -11.f ? 0 : s > -41.f ? 1 : s > -71.f ? 2 : 3;
    }
    void CrimApply() {
        const int w = Find("crim.who")->i == 1 ? 1 : 0, idx = Find("crim.profile")->i;
        if (idx == 4) CrimSetCond(w, 3);
        else {
            if (CrimCond(w) != 0) CrimSetCond(w, 0);
            CrimSetScore(w, kCrimScore[idx < 0 || idx > 3 ? 0 : idx]);
        }
        CrimRelock(w);
        const int now = CrimPick(w);
        char b[160];
        std::snprintf(b, sizeof(b), "trainer: criminal: %s -> %s: reads %s, score %.1f, condition %d", w ? "Lucia" : "Jason",
                      CrimName(idx), CrimName(now), CrimScore(w), CrimCond(w));
        Log(b);
        Notify(now == idx ? std::string(w ? "Lucia" : "Jason") + " is now " + CrimName(idx)
                          : std::string("The profile didn't change (the game reports ") + CrimName(now) + ")");
        if (Feature* sc = Find("crim.score")) sc->i = static_cast<int>(std::lround(CrimClamp(CrimScore(w))));
    }
    // Kerosene's buildMenu: the Profile and Score rows start on what the game has for the character now.
    void CrimRows(int w) {
        const float s = CrimScore(w);
        if (Feature* p = Find("crim.profile")) p->i = CrimPick(w);
        if (Feature* sc = Find("crim.score"); sc && std::isfinite(s)) sc->i = static_cast<int>(std::lround(CrimClamp(s)));
    }
    void CrimRelock(int w) {
        if (!k01_.crimLocked[w]) return;
        k01_.crimScore[w] = CrimScore(w);
        k01_.crimCond[w] = CrimCond(w);
    }
    // Relationship: the object at image + 0x0A94B7A8 holds a high bound (+0x188), a low bound (+0x18C) and a blocked byte
    // (+0x191); a value outside them is ignored. The range is widened for the one call, then put back.
    static constexpr std::uintptr_t kRelObjectPtr = 0x0A94B7A8, kRelHigh = 0x188, kRelLow = 0x18C, kRelWord = 0x190;
    std::uintptr_t RelObject(int* hi = nullptr, int* lo = nullptr) {
        const std::uint32_t build = shvi::api() && shvi::api()->game_build ? shvi::api()->game_build() : 0;
        if (build != cash::kBuild) return 0;
        const std::uintptr_t img = cash::GameImage(build);
        std::uintptr_t obj = 0;
        if (!img || !guarded::Copy(&obj, img + kRelObjectPtr, sizeof obj) || obj < 0x10000) return 0;
        int h = 0, l = 0;
        std::uint32_t w = 0;
        if (!guarded::Copy(&h, obj + kRelHigh, 4) || !guarded::Copy(&l, obj + kRelLow, 4) || !guarded::Copy(&w, obj + kRelWord, 4)) return 0;
        const std::uint32_t blocked = (w >> 8) & 0xFF;
        if (l < 0 || h > 100 || l > h || blocked > 1) return 0;
        if (hi) *hi = h;
        if (lo) *lo = l;
        return obj;
    }
    static int RelGrade(int p) { return p < 21 ? 0 : p < 61 ? 1 : p < 86 ? 2 : 3; }
    float RelValue() { return shvi::nativedb::PLAYER::_0x90E741FD01D39097(); }
    bool RelApply(int points, bool quiet) {
        int h = 0, l = 0;
        const std::uintptr_t obj = RelObject(&h, &l);
        if (!obj) {
            if (!quiet) Notify("Relationship can't be changed on this game build");
            return false;
        }
        std::uint32_t w = 0;
        guarded::Copy(&w, obj + kRelWord, 4);
        guarded::Store32(obj + kRelHigh, static_cast<std::uint32_t>(points > h ? points : h));
        guarded::Store32(obj + kRelLow, static_cast<std::uint32_t>(points < l ? points : l));
        guarded::Store32(obj + kRelWord, w & ~0xFF00u);
        shvi::nativedb::PLAYER::_0xE511D254B392363D(points, 0);
        guarded::Store32(obj + kRelHigh, static_cast<std::uint32_t>(h));
        guarded::Store32(obj + kRelLow, static_cast<std::uint32_t>(l));
        guarded::Store32(obj + kRelWord, w);
        k01_.relPending = true;  // the grade follows 0.25 s later
        k01_.relPoints = points;
        k01_.relDue = clock_() + 250;
        k01_.relObj = obj;
        if (!quiet) relQuiet_ = false; else relQuiet_ = true;
        return true;
    }
    bool relQuiet_ = false;
    // No Key Needed (oakboat/gta6master and VISE's way): lock state 1, both immobilizer bits cleared.
    bool UnlockNoKey(const Ref& v) {
        if (!A::DOES_ENTITY_EXIST(v)) return false;
        A::SET_VEHICLE_DOORS_LOCKED(v, 1);
        shvi::nativedb::VEHICLE::_0xE0EF4FFB6A7C23C7(v, false);
        shvi::nativedb::VEHICLE::_0xEF7185CF3B34C7C6(v, false);
        return true;
    }
    void WatchNoKey(const Ref& v) {  // now, 1 s and 4 s after the spawn
        if (k01_.noKey.size() >= 64) k01_.noKey.erase(k01_.noKey.begin());
        k01_.noKey.push_back({v, clock_(), 0});
    }
    // An NPC you played as goes back to the world as it was.
    void ReleaseBorrowed(Ref p) {
        if (!Valid(p) || !A::DOES_ENTITY_EXIST(p) || Same(p, ctx_.ped)) return;
        A::SET_ENTITY_INVINCIBLE(p, false);
        A::SET_ENTITY_VISIBLE(p, true);
        A::FREEZE_ENTITY_POSITION(p, false);
        A::SET_ENTITY_AS_NO_LONGER_NEEDED(shvi_p2u(&p));
        Log("trainer: become: the NPC you played as went back to the world");
    }
    // Why a ped can't be played as (nullptr: it can). Only the street's own population (types 1-5): taking a scene's
    // people (the prison prologue's inmates, type 8) crashed the game in Kerosene's test.
    const char* NpcRefused(const Ref& p) {
        if (!Valid(p) || !A::DOES_ENTITY_EXIST(p)) return "That ped is gone";
        if (Same(p, ctx_.ped) || A::IS_PED_A_PLAYER(p)) return "That's you";
        if (Valid(swap_.story) && Same(p, swap_.story)) return "That's your own character: use Back to my story character";
        if (A::IS_PED_DEAD_OR_DYING(p, true)) return "That ped is dead";
        if (!A::IS_PED_HUMAN(p)) return "Animals can't be taken over";
        if (std::any_of(guards_.begin(), guards_.end(), [&](const Ref& g) { return Same(g, p); })) return "That's one of your bodyguards";
        const Ref pc = A::_GET_PERSCHAR_INDEX_FROM_PED_INDEX(p);
        if (Valid(pc) && A::VI_GET_PERSCHAR_CHARACTER_HASH(pc)) return "Story characters can't be taken over";
        if (A::IS_PED_IN_ANY_VEHICLE(p, false, false, false)) return "That ped is in a vehicle";
        const bool mine = std::any_of(menuPeds_.begin(), menuPeds_.end(), [&](const Ref& m) { return Same(m, p); });
        if (!mine) {
            const std::uint32_t pop = A::GET_ENTITY_POPULATION_TYPE(p);
            if (pop < 1 || pop > 5) {
                Log("trainer: play as npc: refused, population type " + std::to_string(pop));
                return "That person belongs to a scene the game runs";
            }
        }
        return nullptr;
    }
    void PlayAsNearestNpc() {
        if (!SwapReady()) return;
        if (A::IS_PLAYER_SWITCH_IN_PROGRESS()) { Notify("Wait for the character switch to finish"); return; }
        if (A::IS_SCREEN_FADED_OUT()) { Notify("Wait for the loading screen to finish"); return; }
        if (ctx_.inVehicle) { Notify("Get out of the vehicle first"); return; }
        const Vec3 me = A::GET_ENTITY_COORDS(ctx_.ped, true);
        const Ref other = exists_("VI_GET_SECONDARY_PLAYER_PED") ? A::VI_GET_SECONDARY_PLAYER_PED() : Ref{};
        Ref best{};
        const char* why = nullptr;
        for (const Ref& p : Nearby(ctx_, SHVI_ENTITY_PED, 20.0f, true)) {
            if (Same(p, other)) continue;
            const char* r = NpcRefused(p);
            if (!r) { best = p; break; }
            if (!why) why = r;
        }
        if (!Valid(best)) { Notify(why ? std::string(why) : std::string("No one to play as within 20 m")); return; }
        // the NPC comes to where you stand (beside you when you are already an NPC), so the camera stays put
        swap_.pos = me;
        if (swap_.borrowedNpc) swap_.pos.x += 1.5f;
        swap_.heading = A::GET_ENTITY_HEADING(ctx_.ped);
        TakeOver(best, false);
    }
    void AddKerosene0101() {
        using C = Category;
        // Focus
        Toggle(C::Player, "player.focusinf", "Unlimited Focus", {"IS_SPECIAL_ABILITY_ENABLED", "VI_CHARGE_SPECIAL_ABILITY"},
               Hold::None, [this](Ctx&, Feature& f) { if (f.on) k01_.nextFocus = 0; });
        Action(C::Player, "player.focusrefill", "Refill Focus", {"IS_SPECIAL_ABILITY_ENABLED", "VI_CHARGE_SPECIAL_ABILITY",
                                                                   "VI_GET_PLAYER_SPECIAL_ABILITY_AMOUNT"},
               [this](Ctx& c, Feature&) {
                   if (!A::IS_SPECIAL_ABILITY_ENABLED(c.ped, 0)) { Notify("Focus isn't unlocked for this character yet"); return; }
                   float last = A::VI_GET_PLAYER_SPECIAL_ABILITY_AMOUNT(c.ped, 0);
                   for (int i = 0; i < 12; ++i) {  // charge until the amount stops rising
                       A::VI_CHARGE_SPECIAL_ABILITY(c.ped, 0, 100.0f, true, false);
                       const float now = A::VI_GET_PLAYER_SPECIAL_ABILITY_AMOUNT(c.ped, 0);
                       if (now <= last + 0.01f) break;
                       last = now;
                   }
                   Notify("Focus refilled");
               });
        // Lock wanted level
        Toggle(C::Police, "player.lockwanted", "Lock wanted level", {"GET_PLAYER_WANTED_LEVEL", "VI_RAISE_PLAYER_WANTED_LEVEL",
                                                                     "CLEAR_PLAYER_WANTED_LEVEL", "SET_MAX_WANTED_LEVEL"},
               Hold::None, [this](Ctx& c, Feature& f) {
                   k01_.wanted = f.on ? A::GET_PLAYER_WANTED_LEVEL(c.ped) : -1;
                   if (f.on) Notify("Wanted level locked at " + std::to_string(k01_.wanted));
               });
        // Lock cash and bank (Kerosene's Lock Cash / Lock BuckMe, through Chiev's own money calls)
        Toggle(C::Player, "money.lockcash", "Lock cash on hand", {"VI_GIVE_ITEM", "VI_CASH"}, Hold::None, [this](Ctx&, Feature& f) {
            k01_.cashLock = f.on ? CashNow(0) : -1;
            if (f.on) Notify("Cash locked at " + Dollars(k01_.cashLock));
        });
        Toggle(C::Player, "money.lockbank", "Lock bank balance", {"VI_SET_BANK", "VI_CASH"}, Hold::None, [this](Ctx&, Feature& f) {
            k01_.bankLock = f.on ? CashNow(1) : -1;
            if (f.on) Notify("Bank locked at " + Dollars(k01_.bankLock));
        });
        // Relationship
        Int(C::Misc, "rel.value", "Relationship (0-100)", {}, 50, 0, 100, 5, [](Ctx&, Feature&) {});
        Action(C::Misc, "rel.set", "Set relationship", {"_0xE511D254B392363D", "_0x3F29BC097139E9E0", "_0x90E741FD01D39097"},
               [this](Ctx&, Feature&) {
                   const int v = Find("rel.value")->i;
                   if (RelApply(v, false) && FeatureOn("rel.lock")) k01_.relLocked = v;
               }).guess = true;
        Toggle(C::Misc, "rel.lock", "Lock relationship", {"_0xE511D254B392363D", "_0x90E741FD01D39097"}, Hold::None,
               [this](Ctx&, Feature& f) {
                   if (!f.on) { k01_.relLocked = -1; return; }
                   if (!RelObject()) { f.on = false; Notify("Relationship can't be changed on this game build"); return; }
                   k01_.relLocked = k01_.relPending ? k01_.relPoints : static_cast<int>(std::lround(RelValue()));
                   Notify("Relationship locked on " + std::to_string(k01_.relLocked));
               }).guess = true;
        Action(C::Misc, "rel.show", "Show relationship", {"_0x90E741FD01D39097"}, [this](Ctx&, Feature&) {
            int h = 0, l = 0;
            char b[96];
            if (RelObject(&h, &l)) std::snprintf(b, sizeof(b), "Relationship %.0f (the story allows %d to %d)", RelValue(), l, h);
            else std::snprintf(b, sizeof(b), "Relationship %.0f", RelValue());
            Notify(b);
        });
        // (Criminal profile: the menu's own rows, player.profilejason / player.profilelucia / player.profilelock, 2026-12-10)
        // Vehicles: No Key Needed, Refuel, Infinite Fuel
        Toggle(C::Vehicle, "veh.spawnnokey", "Spawned cars need no key", {"SET_VEHICLE_DOORS_LOCKED", "_0xE0EF4FFB6A7C23C7"}, Hold::None,
               [](Ctx&, Feature&) {}).on = true;
        Action(C::Vehicle, "veh.unlocknokey", "Unlock (no key needed)", {"SET_VEHICLE_DOORS_LOCKED", "_0xE0EF4FFB6A7C23C7", "_0xEF7185CF3B34C7C6"},
               [this](Ctx& c, Feature&) {
                   if (!c.inVehicle) { Notify("Get in a vehicle first"); return; }
                   UnlockNoKey(c.veh);
                   Notify("Unlocked: no key needed");
               });
        Action(C::Vehicle, "veh.refuel", "Refuel", {"_0x27AF2B2CB362AC7B"}, [this](Ctx& c, Feature&) {
            if (!c.inVehicle) { Notify("Get in a vehicle first"); return; }
            AU::_0x27AF2B2CB362AC7B(c.veh, 1.0f);
            Notify("Refuelled");
        });
        Toggle(C::Vehicle, "veh.inffuel", "Infinite fuel (Kerosene)", {"_0x6B5AE56CDDA2D72A"}, Hold::None, [this](Ctx&, Feature&) {
            k01_.nextFuel = 0;
        });
        // Play as nearest NPC
        Action(C::Appearance, "player.playnpc", "Play as nearest NPC (keeps their clothes)", {"_CHANGE_PLAYER_TO_PED", "GET_ENTITY_POPULATION_TYPE"},
               [this](Ctx&, Feature&) { PlayAsNearestNpc(); }).guess = true;
    }
    void StepKerosene0101(std::uint32_t now) {
        // no-key jobs on spawned cars
        static constexpr std::uint32_t kAgain[] = {0, 1000, 4000};
        for (std::size_t i = 0; i < k01_.noKey.size();) {
            auto& j = k01_.noKey[i];
            bool done = !A::DOES_ENTITY_EXIST(j.v);
            if (!done && now - j.born >= kAgain[j.next]) {
                const bool ok = UnlockNoKey(j.v);
                if (j.next == 0) Log("trainer: nokey: spawned vehicle unlocked (lock state 1, immobilizer cleared)");
                done = !ok || ++j.next >= 3;
            }
            if (done) k01_.noKey.erase(k01_.noKey.begin() + static_cast<long>(i));
            else ++i;
        }
        if (!Valid(ctx_.ped)) return;
        // focus
        if (FeatureOn("player.focusinf") && now >= k01_.nextFocus) {
            k01_.nextFocus = now + 250;
            if (A::IS_SPECIAL_ABILITY_ENABLED(ctx_.ped, 0)) A::VI_CHARGE_SPECIAL_ABILITY(ctx_.ped, 0, 100.0f, true, false);
        }
        // wanted lock
        if (FeatureOn("player.lockwanted") && k01_.wanted >= 0 && now >= k01_.nextWanted) {
            k01_.nextWanted = now + 1000;
            if (A::GET_PLAYER_WANTED_LEVEL(ctx_.ped) != k01_.wanted) {
                A::SET_MAX_WANTED_LEVEL(k01_.wanted >= 6 ? 6 : 5);
                if (k01_.wanted >= 6 && exists_("_SET_MAX_WANTED_LEVEL_2")) A::_SET_MAX_WANTED_LEVEL_2(20000);
                A::CLEAR_PLAYER_WANTED_LEVEL(ctx_.ped);
                if (k01_.wanted > 0) A::VI_RAISE_PLAYER_WANTED_LEVEL(ctx_.ped, k01_.wanted);
            }
        }
        // cash / bank lock
        if ((k01_.cashLock >= 0 || k01_.bankLock >= 0) && now >= k01_.nextCash && !moneyOp_) {
            k01_.nextCash = now + 2000;
            if (k01_.cashLock >= 0) {
                const std::int64_t w = CashNow(0);
                if (w >= 0 && w < k01_.cashLock) StartGive(kCashItem, k01_.cashLock - w, true);
            }
            if (k01_.bankLock >= 0 && !moneyOp_) {
                const std::int64_t bk = CashNow(1);
                if (bk >= 0 && bk != k01_.bankLock) {
                    MoneyOp op;
                    op.bank = true;
                    op.amount = k01_.bankLock - bk;
                    op.quiet = true;
                    StartMoneyOp(op);
                }
            }
        }
        // relationship grade, then the lock
        if (k01_.relPending && now >= k01_.relDue) {
            k01_.relPending = false;
            const std::uintptr_t obj = RelObject();
            bool ok = false;
            if (obj && obj == k01_.relObj) {
                std::uint32_t w = 0;
                guarded::Copy(&w, obj + kRelWord, 4);
                guarded::Store32(obj + kRelWord, w & ~0xFF00u);
                shvi::nativedb::PLAYER::_0x3F29BC097139E9E0(RelGrade(k01_.relPoints));
                guarded::Store32(obj + kRelWord, w);
                const float actual = RelValue();
                ok = std::isfinite(actual) && std::fabs(actual - k01_.relPoints) < 0.5f;
                char b[96];
                std::snprintf(b, sizeof(b), "trainer: relationship: %d -> reads %.1f, grade %d%s", k01_.relPoints, actual,
                              RelGrade(k01_.relPoints), ok ? "" : " (didn't take)");
                Log(b);
            }
            if (!relQuiet_) Notify(ok ? "Relationship set to " + std::to_string(k01_.relPoints) : std::string("The relationship didn't change"));
        }
        if (k01_.relLocked >= 0 && !k01_.relPending && now >= k01_.nextRel) {
            k01_.nextRel = now + 2000;
            const float v = RelValue();
            if (std::isfinite(v) && std::fabs(v - k01_.relLocked) >= 0.5f) RelApply(k01_.relLocked, true);
        }
        // criminal lock
        if ((k01_.crimLocked[0] || k01_.crimLocked[1]) && now >= k01_.nextCrim) {
            k01_.nextCrim = now + 1000;
            for (int w = 0; w < 2; ++w) {
                if (!k01_.crimLocked[w]) continue;
                if (CrimCond(w) != k01_.crimCond[w]) CrimSetCond(w, k01_.crimCond[w]);
                const float s = CrimScore(w);
                if (std::isfinite(s) && std::fabs(s - k01_.crimScore[w]) >= 0.5f) CrimSetScore(w, k01_.crimScore[w]);
            }
        }
        // infinite fuel: the tank's minimum raised on the car you're in, put back when you leave it
        const bool inf = FeatureOn("veh.inffuel");
        if ((inf || Valid(k01_.fuelHeld)) && now >= k01_.nextFuel) {
            k01_.nextFuel = now + 500;
            const Ref v = ctx_.inVehicle ? ctx_.veh : Ref{};
            if (Valid(k01_.fuelHeld) && (!inf || !Same(k01_.fuelHeld, v))) {
                if (A::DOES_ENTITY_EXIST(k01_.fuelHeld)) shvi::nativedb::VEHICLE::_0x6B5AE56CDDA2D72A(k01_.fuelHeld, 0.0f);
                k01_.fuelHeld = Ref{};
            }
            if (inf && Valid(v) && (!Same(k01_.fuelHeld, v) || now >= k01_.fuelReassert)) {
                shvi::nativedb::VEHICLE::_0x6B5AE56CDDA2D72A(v, 1.0f);
                k01_.fuelHeld = v;
                k01_.fuelReassert = now + 5000;
            }
        }
    }

    // ============================================================ ported from WorldSmith (GPL-3.0-or-later), larp-trainer
    // (Yoshi-233, GPL-3.0) and Palmline (Raxu14, GPL-3.0); see NOTICE.
    struct FlyCarIn { float throttle = 0, brake = 0, pull = 0, bank = 0; } flyIn_;
    struct Flight { Ref veh{}; float speed = 0, yaw = 0, pitch = 0, roll = 0; bool on = false; } flight_;
    bool flyArmed_ = true;
    std::uint32_t tpGunNext_ = 0, staminaNext_ = 0;
    float staminaDrain_ = -1.0f;
    // WorldSmith flycar.rs: drive fast, hold the throttle and pull back to take off; banks turn, the stick climbs or dives.
    void StepFlyCar(const Ctx& c) {
        static constexpr float kTakeoff = 18.0f, kCruise = 65.0f, kThrust = 7.0f, kBank = 65.0f, kClimb = 9.0f;
        const FlyCarIn in = menu_ && menu_->IsOpen() ? FlyCarIn{} : flyIn_;
        if (in.pull <= 0.1f) flyArmed_ = true;
        if (!c.inVehicle || !Same(A::GET_PED_IN_VEHICLE_SEAT(c.veh, -1), c.ped)) { flight_ = Flight{}; return; }
        if (flight_.on && !Same(flight_.veh, c.veh)) flight_ = Flight{};
        const float speedNow = A::GET_ENTITY_SPEED(c.veh);
        if (!flight_.on) {
            if (!(in.throttle > 0.5f && in.pull > 0.5f && speedNow >= kTakeoff && flyArmed_)) return;
            flight_.on = true;
            flight_.veh = c.veh;
            flight_.speed = speedNow;
            flight_.yaw = A::GET_ENTITY_ROTATION(c.veh, 2).z * 3.14159265f / 180.0f;
            flight_.pitch = flight_.roll = 0;
            flyArmed_ = false;
        }
        Flight& s = flight_;
        const float dt = std::clamp(c.dt, 0.001f, 0.1f);
        const float ease = std::min(dt * 3.0f, 1.0f);
        const float maxPitch = std::asin(std::clamp(kClimb / std::max(s.speed, 1.0f), 0.05f, 1.0f));
        s.pitch += (in.pull * maxPitch * (in.pull < 0 ? 7.0f / 6.0f : 1.0f) - s.pitch) * ease;
        s.roll += (in.bank * kBank * 3.14159265f / 180.0f - s.roll) * ease;
        s.yaw -= std::clamp(9.81f * std::tan(s.roll) / std::max(s.speed, 5.0f), -1.5f, 1.5f) * dt;
        s.speed += kThrust * (in.throttle - in.brake) * dt;
        if (s.speed > kCruise) s.speed -= (s.speed - kCruise) * 0.5f * dt;
        s.speed -= 9.81f * std::sin(s.pitch) * dt * 0.5f;
        if (in.throttle < 0.1f && s.speed < kTakeoff) { flight_ = Flight{}; return; }
        s.speed = std::max(s.speed, 0.0f);
        const float cp = std::cos(s.pitch), sp = std::sin(s.pitch);
        const float deg = 180.0f / 3.14159265f;
        A::SET_ENTITY_ROTATION(c.veh, V(s.pitch * deg, -s.roll * deg, s.yaw * deg), 2, true);
        A::SET_ENTITY_VELOCITY(c.veh, V(-std::sin(s.yaw) * cp * s.speed, std::cos(s.yaw) * cp * s.speed, sp * s.speed));
    }
    // WorldSmith weapons.rs: where the shot lands (a line from the camera, 250 m), you go; a car you hit, you sit in.
    void StepTeleportGun(const Ctx& c) {
        if (!A::IS_PED_SHOOTING(c.ped) || c.nowMs < tpGunNext_) return;
        tpGunNext_ = c.nowMs + 500;
        const Vec3 from = A::GET_GAMEPLAY_CAM_COORD(), d = CameraDirection();
        const Vec3 to = V(from.x + d.x * 250.0f, from.y + d.y * 250.0f, from.z + d.z * 250.0f);
        const int test = A::START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE(from, to, -1, c.ped, 0);
        alignas(16) std::uint64_t hit = 0;
        alignas(16) float end[4] = {}, normal[4] = {};
        alignas(16) Ref ent{};
        if (A::GET_SHAPE_TEST_RESULT(test, shvi_p2u(&hit), shvi_p2u(end), shvi_p2u(normal), shvi_p2u(&ent), false) != 2 || !(hit & 0xFF)) return;
        if (Valid(ent) && A::IS_ENTITY_A_VEHICLE(ent) && !Same(ent, c.veh)) {
            if (SeatIn(c.ped, ent)) { Log("trainer: teleport gun: into a vehicle"); return; }
        }
        A::SET_ENTITY_COORDS(c.Target(), V(end[0], end[1], end[2] + 0.5f), false, false, false, false, -1.0f);
    }
    // The driver's seat if nobody drives, else a free passenger seat; nobody is pulled out (WorldSmith).
    bool SeatIn(const Ref& ped, const Ref& veh) {
        const int seats = A::GET_VEHICLE_MODEL_NUMBER_OF_SEATS(A::GET_ENTITY_MODEL(veh));
        for (int s = -1; s < std::max(seats - 1, 0); ++s)
            if (A::IS_VEHICLE_SEAT_FREE(veh, s)) { A::SET_PED_INTO_VEHICLE(ped, veh, s); return true; }
        return false;
    }
    // larp-trainer Lab.cs: PedAttribute SA_Hunger = 9, SA_Fatigued = 10 on the story character's record.
    bool SetNeed(int type, int value) {
        const std::uint32_t who = A::_GET_LOCAL_PLAYER_RECORD_ID();
        const int before = AU::_0x5BEA2E0B99571F5A(who, type);
        if (before < 0 || before > 100) { Notify("This character has no such meter right now"); return false; }
        AU::_0xC9441974E6FA0BD7(static_cast<std::int32_t>(who), type, value);
        const int after = AU::_0x5BEA2E0B99571F5A(who, type);
        Notify(std::string(type == 9 ? "Hunger " : "Fatigue ") + std::to_string(before) + " -> " + std::to_string(after));
        return after == value;
    }
    void LogWorkout(bool cardio) {
        const std::uint32_t exercise = cardio ? 0xC98031BFu : 0xF1E57A28u;
        AU::_0x2D863BDBD9D067A5(0, exercise);
        AU::_0xE5DA754A18F1D809(0, static_cast<std::int32_t>(exercise), cardio ? 60 : 12, true);
        Notify(cardio ? "Treadmill: 60 seconds logged" : "Bench press: 12 reps logged");
    }
    // larp-trainer: clears the law's crime record for the player (the police faction and the local one).
    void ClearPoliceAttention(const Ctx& c) {
        static constexpr std::int32_t kLaw = 0x11CA4541;
        AU::_0xD2E370F78B14A944(c.ped, kLaw, Ref{});
        const std::int32_t local = AU::_0x9AB9EA8A6F0865EC(c.ped);
        if (local != 0 && local != kLaw) AU::_0xD2E370F78B14A944(c.ped, local, Ref{});
        Notify("Police attention cleared (" + std::to_string(A::GET_PLAYER_WANTED_LEVEL(c.ped)) + " stars now)");
    }
    void StepStaminaLock(const Ctx& c, bool on) {
        if (!on) {
            if (staminaDrain_ >= 0 && A::_GET_STAMINA_DEPLETION_MULTIPLIER(c.ped) == 0.0f) A::_SET_STAMINA_DEPLETION_MULTIPLIER(c.ped, staminaDrain_);
            staminaDrain_ = -1.0f;
            return;
        }
        if (c.nowMs < staminaNext_) return;
        staminaNext_ = c.nowMs + 1000;
        const float d = A::_GET_STAMINA_DEPLETION_MULTIPLIER(c.ped);
        if (d != 0.0f) { if (staminaDrain_ < 0) staminaDrain_ = d; A::_SET_STAMINA_DEPLETION_MULTIPLIER(c.ped, 0.0f); }
        A::_RESTORE_PED_STAMINA(c.ped, 100.0f);
    }
    void IntoNearestTrain(const Ctx& c) {
        Ref best{};
        for (const Ref& v : Nearby(c, SHVI_ENTITY_VEHICLE, 400.0f, false))
            if (A::IS_THIS_MODEL_A_TRAIN(A::GET_ENTITY_MODEL(v))) { best = v; break; }
        if (!Valid(best)) { Notify("No train within 400 m"); return; }
        if (!SeatIn(c.ped, best)) Notify("The nearest train has no free seat");
    }
    // Palmline presets: Drive, Chaos, Calm (Calm turns off what the others turn on).
    void ApplyPreset(int k) {
        if (k == 0) { Set("veh.god", true); Set("veh.autorepair", true); Set("player.policeignore", true); Notify("Preset: Drive"); }
        else if (k == 1) { Activate("world.riot"); Set("weapon.explosive", true); Set("weapon.infclip", true); Notify("Preset: Chaos"); }
        else {
            for (const char* id : {"veh.god", "veh.autorepair", "player.policeignore", "weapon.explosive", "weapon.infclip"}) Set(id, false);
            Notify("Preset: Calm");
        }
    }
    void AddPorts() {
        using C = Category;
        Toggle(C::Weapons, "weapon.tpgun", "Teleport gun", {"IS_PED_SHOOTING", "START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE",
                                                           "GET_SHAPE_TEST_RESULT", "GET_GAMEPLAY_CAM_COORD"},
               Hold::Frame, [this](Ctx& c, Feature& f) { if (f.on) StepTeleportGun(c); });
        Toggle(C::Vehicle, "veh.flycar", "Flying car (fast, throttle + pull back)", {"SET_ENTITY_ROTATION", "SET_ENTITY_VELOCITY", "GET_ENTITY_SPEED"},
               Hold::Frame, [this](Ctx& c, Feature& f) { if (f.on) StepFlyCar(c); else flight_ = Flight{}; }).guess = true;
        Action(C::Teleport, "tp.train", "Into the nearest train", {"IS_THIS_MODEL_A_TRAIN", "SET_PED_INTO_VEHICLE", "IS_VEHICLE_SEAT_FREE"},
               [this](Ctx& c, Feature&) { IntoNearestTrain(c); });
        Int(C::Player, "player.hunger", "Set hunger (0-100)", {"_0x5BEA2E0B99571F5A", "_0xC9441974E6FA0BD7", "_GET_LOCAL_PLAYER_RECORD_ID"},
            0, 0, 100, 10, [this](Ctx&, Feature& f) { SetNeed(9, f.i); }).guess = true;
        Int(C::Player, "player.fatigue", "Set fatigue (0-100)", {"_0x5BEA2E0B99571F5A", "_0xC9441974E6FA0BD7", "_GET_LOCAL_PLAYER_RECORD_ID"},
            0, 0, 100, 10, [this](Ctx&, Feature& f) { SetNeed(10, f.i); }).guess = true;
        Action(C::Gym, "player.gymbench", "Log a bench press set (12 reps)", {"_0x2D863BDBD9D067A5", "_0xE5DA754A18F1D809"},
               [this](Ctx&, Feature&) { LogWorkout(false); }).guess = true;
        Action(C::Gym, "player.gymtread", "Log a treadmill set (60 s)", {"_0x2D863BDBD9D067A5", "_0xE5DA754A18F1D809"},
               [this](Ctx&, Feature&) { LogWorkout(true); }).guess = true;
        Action(C::Police, "player.clearheat", "Clear police attention (even at 0 stars)", {"_0xD2E370F78B14A944", "_0x9AB9EA8A6F0865EC"},
               [this](Ctx& c, Feature&) { ClearPoliceAttention(c); }).guess = true;
        Toggle(C::Player, "player.staminalock", "Unlimited stamina (no drain)", {"_SET_STAMINA_DEPLETION_MULTIPLIER",
                                                                               "_GET_STAMINA_DEPLETION_MULTIPLIER", "_RESTORE_PED_STAMINA"},
               Hold::Frame, [this](Ctx& c, Feature& f) { StepStaminaLock(c, f.on); });
        Action(C::Misc, "preset.drive", "Preset: Drive (car god mode, auto repair, police ignore you)", {}, [this](Ctx&, Feature&) { ApplyPreset(0); });
        Action(C::Misc, "preset.chaos", "Preset: Chaos (riot, explosive ammo, no reload)", {}, [this](Ctx&, Feature&) { ApplyPreset(1); });
        Action(C::Misc, "preset.calm", "Preset: Calm (turns those off)", {}, [this](Ctx&, Feature&) { ApplyPreset(2); });
    }
    // ---- Ports 2 (2026-12-11): lightbar (keiranross, GPL-3.0), ViceNativeELS (paulohenriquekavasouza, MIT) and
    // Open All Interiors V1 (AvixWinner, GPL-3.0). Their own native calls and steps, run from Chiev's tick.
    // lightbar.luau with its defaults (lights_only on, police_only off, stick_blip off): siren tap 1 lights only,
    // tap 2 lights and siren, tap 3 off; the stick's up half is held back from the siren.
    static constexpr std::uint32_t kInputVehMoveUd = 0x8A81C00Cu, kInputVehMoveUpOnly = 0xDEBD7EF6u, kInputVehMoveDownOnly = 0x16D73E1Du;
    Ref lbCar_{};
    int lbStage_ = 0, lbRestoring_ = 0;
    std::uint32_t lbFrames_ = 0;
    static bool EmergencyCar(const Ref& v) {
        if (AU::_0x1A222320871FDED3(v)) return true;                  // _IS_LAW_ENFORCEMENT_VEHICLE
        return shvi::nativedb::VEHICLE::_0xB9A1D69F41F0839E(v) == 18;  // GET_VEHICLE_CLASS: emergency
    }
    Ref DrivenEmergencyCar(const Ctx& c) {
        if (!c.inVehicle || !Valid(c.veh)) return Ref{};
        if (!Same(A::GET_PED_IN_VEHICLE_SEAT(c.veh, -1), c.ped)) return Ref{};
        return EmergencyCar(c.veh) ? c.veh : Ref{};
    }
    void LightbarStage(int n, const char* why) {
        static const char* kNames[] = {"off", "lights only", "lights and siren"};
        lbStage_ = n;
        Log(std::string("trainer: lightbar: stage ") + kNames[n] + " (" + why + ")");
    }
    void StepLightbar(const Ctx& c, bool on) {
        if (!on) {
            if (Valid(lbCar_) && A::DOES_ENTITY_EXIST(lbCar_) && lbStage_ == 0) A::SET_VEHICLE_HAS_MUTED_SIRENS(lbCar_, false);
            lbCar_ = Ref{};
            return;
        }
        ++lbFrames_;
        const Ref now = DrivenEmergencyCar(c);
        if (Valid(lbCar_) && !Same(now, lbCar_)) {  // out: lights off gives the car its siren back
            if (A::DOES_ENTITY_EXIST(lbCar_) && lbStage_ == 0) A::SET_VEHICLE_HAS_MUTED_SIRENS(lbCar_, false);
            lbCar_ = Ref{};
            lbRestoring_ = 0;
        }
        if (Valid(now)) {  // hold_stick
            const bool down = A::GET_CONTROL_NORMAL(0, kInputVehMoveDownOnly) > 0.3f;
            if (!down) A::DISABLE_CONTROL_ACTION(0, kInputVehMoveUd, false);
            if (A::GET_CONTROL_NORMAL(0, kInputVehMoveUpOnly) > 0.1f) shvi::nativedb::PED::_0xDD8467BEF78551EA(0, kInputVehMoveUd);
        }
        if (Valid(now) && !Valid(lbCar_)) {  // get_in
            lbCar_ = now;
            lbRestoring_ = 0;
            if (A::IS_VEHICLE_SIREN_ON(now)) lbStage_ = A::IS_VEHICLE_SIREN_AUDIO_ON(now) ? 2 : 1;
            else { lbStage_ = 0; A::SET_VEHICLE_HAS_MUTED_SIRENS(now, true); }
            return;
        }
        if (!Valid(lbCar_)) return;
        const Ref h = lbCar_;
        const bool lit = A::IS_VEHICLE_SIREN_ON(h);
        if (lbRestoring_ > 0) {
            if (lit) lbRestoring_ = 0;
            else if (--lbRestoring_ == 0) { A::SET_VEHICLE_HAS_MUTED_SIRENS(h, true); LightbarStage(0, "the lights didn't come back on"); }
            return;
        }
        if (lbStage_ == 0) {
            if (lit) { A::SET_VEHICLE_HAS_MUTED_SIRENS(h, true); LightbarStage(1, "tap 1"); }
        } else if (lbStage_ == 1) {
            if (!lit) {
                A::SET_VEHICLE_HAS_MUTED_SIRENS(h, false);
                shvi::nativedb::VEHICLE::_0x1B9107B9A2DDFF65(h, true);  // _SET_VEHICLE_SPECIAL_LIGHTS
                lbRestoring_ = 3;
                LightbarStage(2, "tap 2");
            } else if (lbFrames_ % 30 == 0 && A::IS_VEHICLE_SIREN_AUDIO_ON(h)) {
                A::SET_VEHICLE_HAS_MUTED_SIRENS(h, true);
            }
        } else if (!lit) {
            A::SET_VEHICLE_HAS_MUTED_SIRENS(h, true);
            LightbarStage(0, "tap 3");
        }
    }
    // ViceNativeELS run(): lights only, siren sound, next pattern, blip. Its tones, horn and stuck-light clearing
    // patch or call game code at fixed addresses and are not ported.
    static constexpr std::uint32_t kElsPatterns[6] = {0, 0x4033CB99u, 0xD3E033B7u, 0x30A142F2u, 0x4B149EA1u, 0x27C96086u};
    Ref elsCar_{};
    bool elsMuted_ = false;
    int elsPattern_ = 1;
    unsigned elsAvail_ = 0;
    std::uint32_t elsBlipAt_ = 0;
    unsigned ElsPatterns(const Ref& v) {
        unsigned m = 0;
        for (int p = 1; p <= 4; ++p)
            if (AU::_0xFC9D0AD97D30A03C(v, static_cast<std::int32_t>(kElsPatterns[p]))) m |= 1u << p;
        return m;
    }
    void ElsSetOn(const Ref& v, bool on) {
        A::SET_VEHICLE_HAS_MUTED_SIRENS(v, elsMuted_);
        shvi::nativedb::VEHICLE::_0x1B9107B9A2DDFF65(v, on);
        if (on && elsPattern_ != 1) A::_SET_EMERGENCY_VEHICLE_SIREN_STATE(v, elsPattern_, 0, 0);
    }
    bool ElsCar(const Ctx& c, Ref& v) {
        if (!c.inVehicle || !Valid(c.veh)) { Notify("Get in a police or emergency vehicle first."); return false; }
        v = c.veh;
        if (!Same(v, elsCar_)) {
            elsCar_ = v;
            elsMuted_ = false;
            elsPattern_ = 1;
            elsBlipAt_ = 0;
            elsAvail_ = ElsPatterns(v);
            if (elsAvail_) while (elsPattern_ < 4 && !(elsAvail_ & (1u << elsPattern_))) ++elsPattern_;
        }
        if (!elsAvail_) elsAvail_ = ElsPatterns(v);  // a preset can add the lightbar after you got in
        if (!elsAvail_) { Notify("This vehicle has no lightbar."); return false; }
        if (A::IS_VEHICLE_SIREN_ON(v)) elsMuted_ = !A::IS_VEHICLE_SIREN_AUDIO_ON(v);
        return true;
    }
    void ElsRun(Ctx& c, int cmd) {
        Ref v;
        if (!ElsCar(c, v)) return;
        const bool on = A::IS_VEHICLE_SIREN_ON(v);
        if (cmd == 0) {  // lights only, or everything off
            if (on) ElsSetOn(v, false);
            else { elsMuted_ = true; ElsSetOn(v, true); }
        } else if (cmd == 1) {  // the sound: on with the lights, or muted / unmuted
            if (!on) { elsMuted_ = false; ElsSetOn(v, true); }
            else { elsMuted_ = !elsMuted_; A::SET_VEHICLE_HAS_MUTED_SIRENS(v, elsMuted_); }
        } else if (cmd == 2) {  // the next pattern this car has
            for (int i = 0; i < 5; ++i) {
                elsPattern_ = elsPattern_ % 4 + 1;
                if (elsAvail_ & (1u << elsPattern_)) break;
            }
            if (A::IS_VEHICLE_SIREN_ON(v)) A::_SET_EMERGENCY_VEHICLE_SIREN_STATE(v, elsPattern_, 0, 0);
            Notify("Light pattern " + std::to_string(elsPattern_));
        } else if (cmd == 3 && !elsBlipAt_ && on) {  // a blip: off, back on 150 ms later
            ElsSetOn(v, false);
            elsBlipAt_ = c.nowMs + 150;
        }
    }
    void StepEls(const Ctx& c) {
        if (elsBlipAt_ && c.nowMs >= elsBlipAt_) {
            elsBlipAt_ = 0;
            if (Valid(elsCar_) && A::DOES_ENTITY_EXIST(elsCar_)) ElsSetOn(elsCar_, true);
        }
    }
    // Open All Interiors: weapons indoors, the story's "unavailable" flag cleared on 733 places, doors unlocked as you
    // walk up, and teleports into 961 named interiors (pinned in memory until you're in).
    std::size_t oaiNext_ = 0;
    std::uint32_t oaiPassAt_ = 0, oaiDoorsAt_ = 0;
    struct OaiGo { std::uint32_t until = 0, nextAt = 0; float x = 0, y = 0, z = 0; std::int32_t interior = 0; int tries = 0; bool ready = false; };
    OaiGo oaiGo_;
    std::vector<std::int32_t> oaiPinned_;
    void StepOaiWeapons(const Ctx& c) {
        if (shvi::nativedb::WEAPON::_0x1DCC2C16FEAFF6BF(c.ped, 0)) AU::_0xF3EC1BE581569450(c.ped, false);
    }
    void StepOaiPlaces(const Ctx& c, bool on) {
        if (!on) { oaiNext_ = 0; return; }
        if (oaiNext_ == 0 && c.nowMs < oaiPassAt_) return;  // a pass every 20 s, 40 places a tick
        const std::size_t last = std::min(oaiNext_ + 40, std::size(kOaiPlaces));
        for (std::size_t i = oaiNext_; i < last; ++i) AU::_0x4FE6BB85FEA33ED6(static_cast<std::int32_t>(kOaiPlaces[i]), false);
        if (last >= std::size(kOaiPlaces)) { oaiNext_ = 0; oaiPassAt_ = c.nowMs + 20000; }
        else oaiNext_ = last;
    }
    void StepOaiDoors(const Ctx& c) {
        if (c.nowMs < oaiDoorsAt_) return;
        oaiDoorsAt_ = c.nowMs + 1000;
        for (const Ref& e : Nearby(c, SHVI_ENTITY_OBJECT, 12.0f, true)) {
            if (!AU::_0xB462B7D1CCF5FD3E(e)) continue;  // _IS_PROP_A_DOOR
            const std::uint64_t door = AU::_0x00D31BCE46639701(e);  // _GET_DOOR_FROM_ENTITY
            if (!door) continue;
            AU::_0x1DE879FD25AF2169(door, 0);  // _SET_DOOR_LOCK_STATE 0
            AU::_0x0D3F1ADC72DBF7CB(door, static_cast<std::int32_t>(0xB2B8414Bu));  // _SET_DOOR_ACCESS_TYPE unlocked
        }
    }
    void OaiPin(std::int32_t id) {
        if (std::find(oaiPinned_.begin(), oaiPinned_.end(), id) != oaiPinned_.end()) return;
        A::PIN_INTERIOR_IN_MEMORY(id);
        AU::_0x7A3440DE25F038B4(id, 1);  // SET_INTERIOR_ACTIVE
        oaiPinned_.push_back(id);
    }
    void OaiUnpinOthers(std::int32_t keep) {
        for (std::int32_t id : oaiPinned_)
            if (id != keep) A::UNPIN_INTERIOR(id);
        oaiPinned_.erase(std::remove_if(oaiPinned_.begin(), oaiPinned_.end(), [keep](std::int32_t id) { return id != keep; }), oaiPinned_.end());
    }
    void OaiStart(const Ctx& c, float x, float y, float z) {
        oaiGo_ = OaiGo{};
        oaiGo_.x = x; oaiGo_.y = y; oaiGo_.z = z;
        oaiGo_.until = c.nowMs + 12000;
        A::REQUEST_COLLISION_AT_COORD(V(x, y, z));
        A::SET_ENTITY_COORDS(c.ped, V(x, y, z), false, false, false, false, -1.0f);
    }
    void OaiTeleport(Ctx& c, int i) {
        if (i < 0 || i >= static_cast<int>(std::size(kOaiInteriors))) return;
        const OaiInterior& it = kOaiInteriors[i];
        oaiTry_ = i;
        oaiSecond_ = false;
        OaiStart(c, it.x, it.y, it.z + 1.0f);
        Notify(std::string("Going into ") + it.name + ".");
    }
    int oaiTry_ = -1;
    bool oaiSecond_ = false;
    void StepOaiGo(const Ctx& c) {  // go_to(): hold the player there until the interior is ready (up to 12 s)
        if (!oaiGo_.until || c.nowMs < oaiGo_.nextAt) return;
        oaiGo_.nextAt = c.nowMs + 250;
        ++oaiGo_.tries;
        const Vec3 p = V(oaiGo_.x, oaiGo_.y, oaiGo_.z);
        A::REQUEST_COLLISION_AT_COORD(p);
        if (!oaiGo_.interior) {
            oaiGo_.interior = A::GET_INTERIOR_AT_COORDS(p);
            if (oaiGo_.interior) { OaiPin(oaiGo_.interior); OaiUnpinOthers(oaiGo_.interior); }
        }
        if (oaiGo_.interior && !oaiGo_.ready) oaiGo_.ready = A::IS_INTERIOR_READY(oaiGo_.interior);
        A::SET_ENTITY_COORDS(c.ped, p, false, false, false, false, -1.0f);
        const bool done = (oaiGo_.ready && oaiGo_.tries >= 6) || (!oaiGo_.interior && oaiGo_.tries >= 12) || c.nowMs > oaiGo_.until;
        if (!done) return;
        oaiGo_.until = 0;
        const Vec3 me = A::GET_ENTITY_COORDS(c.ped, true);
        const bool inside = A::GET_INTERIOR_AT_COORDS(V(me.x, me.y, me.z + 0.5f)) != 0;
        if (!inside && !oaiSecond_ && oaiTry_ >= 0) {  // enter_interior(): the middle of its rooms next
            const OaiInterior& it = kOaiInteriors[oaiTry_];
            oaiSecond_ = true;
            if (std::fabs(it.bx) + std::fabs(it.by) > 1.5f) { OaiStart(c, it.x + it.bx, it.y + it.by, it.z + 1.0f); return; }
        }
        Log(std::string("trainer: interiors: ") + (inside ? "inside" : "not inside an interior") + " after the teleport");
        if (!inside) Notify("Couldn't get inside: you're at its entrance.");
    }
    static std::vector<std::string> OaiNames() {
        std::vector<std::string> v;
        for (const auto& it : kOaiInteriors) v.emplace_back(it.name);
        return v;
    }
    void AddPorts2() {
        using C = Category;
        Toggle(C::Vehicle, "veh.sirenstages", "Siren in stages (tap: lights, siren, off)",
               {"IS_VEHICLE_SIREN_ON", "IS_VEHICLE_SIREN_AUDIO_ON", "SET_VEHICLE_HAS_MUTED_SIRENS", "_0x1B9107B9A2DDFF65",
                "_0x1A222320871FDED3", "_0xB9A1D69F41F0839E", "GET_CONTROL_NORMAL", "DISABLE_CONTROL_ACTION", "_0xDD8467BEF78551EA"},
               Hold::Frame, [this](Ctx& c, Feature& f) { StepLightbar(c, f.on); }).guess = true;
        const std::vector<const char*> els = {"IS_VEHICLE_SIREN_ON", "IS_VEHICLE_SIREN_AUDIO_ON", "SET_VEHICLE_HAS_MUTED_SIRENS",
                                              "_0x1B9107B9A2DDFF65", "_SET_EMERGENCY_VEHICLE_SIREN_STATE", "_0xFC9D0AD97D30A03C"};
        Action(C::Vehicle, "veh.elslights", "Emergency lights on / off (silent)", els, [this](Ctx& c, Feature&) { ElsRun(c, 0); }).guess = true;
        Action(C::Vehicle, "veh.elssiren", "Siren sound on / off", els, [this](Ctx& c, Feature&) { ElsRun(c, 1); }).guess = true;
        Action(C::Vehicle, "veh.elspattern", "Next light pattern", els, [this](Ctx& c, Feature&) { ElsRun(c, 2); }).guess = true;
        Action(C::Vehicle, "veh.elsblip", "Siren blip", els, [this](Ctx& c, Feature&) { ElsRun(c, 3); }).guess = true;
        Toggle(C::Weapons, "weapon.indoors", "Weapons usable indoors", {"_0x1DCC2C16FEAFF6BF", "_0xF3EC1BE581569450"}, Hold::Frame,
               [this](Ctx& c, Feature& f) { if (f.on) StepOaiWeapons(c); }).guess = true;
        Toggle(C::World, "world.openplaces", "Unlock all story places (733)", {"_0x4FE6BB85FEA33ED6"}, Hold::Frame,
               [this](Ctx& c, Feature& f) { StepOaiPlaces(c, f.on); }).guess = true;
        Toggle(C::World, "world.opendoors", "Unlock doors as you walk up", {"_0xB462B7D1CCF5FD3E", "_0x00D31BCE46639701",
               "_0x1DE879FD25AF2169", "_0x0D3F1ADC72DBF7CB"}, Hold::Frame, [this](Ctx& c, Feature& f) { if (f.on) StepOaiDoors(c); }).guess = true;
        ChoiceList(C::Teleport, "tp.interior", "Interior", {}, OaiNames(), [](Ctx&, Feature&) {});
        Action(C::Teleport, "tp.gointerior", "Go inside", {"REQUEST_COLLISION_AT_COORD", "GET_INTERIOR_AT_COORDS", "PIN_INTERIOR_IN_MEMORY",
               "IS_INTERIOR_READY", "UNPIN_INTERIOR", "_0x7A3440DE25F038B4"},
               [this](Ctx& c, Feature&) { OaiTeleport(c, Find("tp.interior")->i); }).guess = true;
        // Go to a mission start: where each story mission begins, from letilav0/VISE's 1.0.2.1 mission catalog (MIT,
        // plugins/vise-menu/src/mission_replay.hpp: the 28 of its 105 missions with a start point). Only the player is
        // moved: the mission starts the game's own way, when the story has it open. Starting mission scripts from code
        // (VISE's Mission Replay) is left out: in VISE's own tests most need launch data only the game makes, and
        // skipping or quitting one started that way crashed the game.
        ChoiceList(C::Mission, "mission.start", "Mission", {}, MissionStartNames(), [](Ctx&, Feature&) {});
        Action(C::Mission, "mission.gostart", "Go to its start", {"START_PLAYER_TELEPORT", "GET_PLAYER_INDEX", "GET_ENTITY_HEADING"},
               [this](Ctx& c, Feature&) {
                   const int i = Find("mission.start")->i;
                   if (i < 0 || i >= static_cast<int>(std::size(kMissionStarts))) return;
                   const MissionStart& m = kMissionStarts[static_cast<std::size_t>(i)];
                   if (exists_("GET_ENTITY_COORDS")) RememberUndo(c);
                   A::START_PLAYER_TELEPORT(A::GET_PLAYER_INDEX(), V(m.x, m.y, m.z), A::GET_ENTITY_HEADING(c.ped), c.inVehicle, false, false,
                                            false, false, false);
                   Notify(std::string("Going to the start of ") + m.name + ". It starts there when the story has it open.");
               }).guess = true;
    }
    struct MissionStart {
        const char* name;
        float x, y, z;
    };
    static constexpr MissionStart kMissionStarts[] = {
        {"Adventures in Babysitting", 658.5f, 359.7f, 4.7f},
        {"Breakfast Run", -5366.9f, 3480.4f, 66.8f},
        {"Buck Me", -2689.2f, -6149.8f, 4.8f},
        {"Building a Life", -2350.1f, -5535.9f, 6.0f},
        {"Child's Play", -476.2f, -294.4f, 4.0f},
        {"Coming Home", -2692.4f, -2952.0f, 12.4f},
        {"Company Cars", 1953.4f, 1573.6f, 4.5f},
        {"Credit Check", -359.3f, 1693.6f, 3.3f},
        {"Day Release", -2246.8f, -5273.6f, 4.0f},
        {"Down to Earth", -2547.6f, -5863.2f, 5.7f},
        {"Feng Shui", -2351.5f, -5526.7f, 7.6f},
        {"Headliners", 1965.1f, 1165.9f, 6.3f},
        {"Heavy Lifting", -610.6f, 739.5f, 3.8f},
        {"Hey Arnold!", -2741.2f, -6418.5f, 5.3f},
        {"Honest Abe", -549.4f, 188.9f, 2.6f},
        {"Overnight Charges", -5339.9f, 3508.6f, 67.4f},
        {"Party Hard", -2697.9f, -79.0f, 5.2f},
        {"Photo/Shoot", -850.0f, -1538.2f, 8.4f},
        {"Play Nurse", -5362.9f, 3483.1f, 67.2f},
        {"Security Expert", -54.7f, 3620.9f, 3.3f},
        {"Sinfrontera National Bank", -939.2f, -1250.3f, 4.9f},
        {"Starting From Zero", -2173.7f, -1875.1f, 0.8f},
        {"Swamped", -2542.4f, -5829.3f, 5.4f},
        {"The End of the Road (Continue)", -2545.0f, -5814.9f, 3.3f},
        {"The End of the Road (Finale)", -150.2f, -916.4f, 152.9f},
        {"The End of the Road (Penthouse)", -1575.8f, 635.2f, 3.9f},
        {"Tourist Trap", -2352.3f, -5528.4f, 7.4f},
        {"Welcome to Vice City", -1324.7f, -1300.1f, 15.1f},
    };
    static std::vector<std::string> MissionStartNames() {
        std::vector<std::string> v;
        for (const MissionStart& m : kMissionStarts) v.emplace_back(m.name);
        return v;
    }
    void StepPorts2(const Ctx& c) {
        StepEls(c);
        StepOaiGo(c);
    }
    // ============================================================ Vehicle Mods (Kerosene 0.11.0 src/vehcustom.cpp, MIT)
    // Live custom paint and nitrous through the game's own mod items: PR #23 by Marek-Codex, natives and offsets from
    // letilav0/VISE (MIT). Paint: the colour is matched to the nearest of the game's ~4,000 paint items for the slot
    // (vmods::Paints) and fitted like the mod shop does: the item in the slot off, the new one on. Primary in PAINT1
    // (0xFDB508CB), secondary in PAINT2 (0x96853611, else 0x32A87BF6). Nitrous: NITROUS_BOOST_BASIC (0x587B20F4) in the
    // BOOST slot (0xCF237743); Unlimited keeps the bottle full (0xF8608BD96BB7A1E7 level, 0x20040CD6E8318D64 capacity).
    static constexpr std::uint32_t kVmSlotBoost = 0xCF237743u, kVmNitrousBasic = 0x587B20F4u, kVmSlotPrimary = 0xFDB508CBu,
                                   kVmSlotSecondary = 0x96853611u, kVmSlotSecondaryAlt = 0x32A87BF6u, kVmSlotThird = 0x5A3D8325u;
    static constexpr std::uint32_t kVmPaintSlots[4] = {kVmSlotPrimary, kVmSlotSecondary, kVmSlotThird, kVmSlotSecondaryAlt};
    struct VmPreset { const char* name; int r, g, b; };
    static constexpr VmPreset kVmPresets[] = {
        {"Crimson Red", 200, 20, 20},   {"Blaze Orange", 245, 100, 15}, {"Race Yellow", 245, 205, 25},
        {"Lime Green", 110, 225, 40},   {"Racing Green", 15, 95, 40},   {"Electric Cyan", 25, 205, 235},
        {"Ultra Blue", 20, 75, 225},    {"Royal Purple", 125, 35, 200}, {"Hot Pink", 245, 55, 155},
        {"Pure White", 240, 240, 240},  {"Metallic Silver", 165, 170, 178}, {"Graphite", 48, 52, 58},
        {"Midnight Black", 12, 12, 14},
    };
    struct VehMods {
        int rgb[6] = {200, 20, 20, 12, 12, 14};  // primary R G B, secondary R G B
        struct Original { Ref v{}; std::uint32_t items[4] = {}; bool known[4] = {}; } original;
        struct Check { Ref v{}; std::uint32_t slot = 0, item = 0, at = 0; const char* what = ""; } check;
        bool saidNoTake = false;
        Ref nitroCar{};
        bool nitroFitted = false, nitroOverridden = false;
        std::uint32_t nitroFitAt = 0, nextNitro = 0;
    } vm_;
    auto VmLog() { return [this](const char* s) { Log(s); }; }
    // The item in a slot: the game's own reader first (vmods), else the native. Its result cell keeps the argument when
    // it can't answer: that's "unknown", not an item. -1: unknown.
    std::int64_t VmReadSlot(const Ref& v, std::uint32_t slot) {
        std::uint32_t item = 0;
        if (vmods::Slot(v.lo, v.hi, slot, &item)) return item;
        const auto r = static_cast<std::uint32_t>(AU::_GET_VEHICLE_CUSTOMIZATION_VALUE_BY_KEY(v, static_cast<std::int32_t>(slot)));
        return r == slot ? -1 : std::int64_t(r);
    }
    // Fit: (vehicle, item, false), four cells as Kerosene calls it.
    static void VmFit(const Ref& v, std::uint32_t item) {
        const shvi_api* a = shvi::api();
        a->native_init(shvi::sdk::EngineHash("_0xF8D9720AB9633C40"));
        a->native_push64(v.lo);
        a->native_push64(v.hi);
        a->native_push64(item);
        a->native_push64(0);
        a->native_call();
    }
    static void VmRemove(const Ref& v, std::uint32_t item) { AU::_0xBAF45734DD937C4E(v, static_cast<std::int32_t>(item)); }
    void VmPut(const Ref& v, std::uint32_t slot, std::uint32_t item, const char* what) {
        const std::int64_t cur = VmReadSlot(v, slot);
        if (cur == std::int64_t(item)) return;
        if (cur > 0) VmRemove(v, static_cast<std::uint32_t>(cur));
        VmFit(v, item);
        vm_.check = {v, slot, item, ctx_.nowMs + 400, what};
    }
    Ref VmVehicle() {
        if (!ctx_.inVehicle || !A::DOES_ENTITY_EXIST(ctx_.veh)) {
            Notify("Get in a vehicle first");
            return Ref{};
        }
        return ctx_.veh;
    }
    void VmRemember(const Ref& v) {
        if (Same(vm_.original.v, v)) return;
        vm_.original = VehMods::Original{};
        vm_.original.v = v;
        for (int i = 0; i < 4; ++i) {
            const std::int64_t it = VmReadSlot(v, kVmPaintSlots[i]);
            vm_.original.known[i] = it >= 0;
            vm_.original.items[i] = it > 0 ? static_cast<std::uint32_t>(it) : 0;
        }
    }
    const vmods::PaintItem* VmPaintFor(std::uint32_t slot, int r, int g, int b) {
        const vmods::PaintItem* p = vmods::NearestPaint(slot, r, g, b, VmLog());
        if (!p && slot == kVmSlotSecondary) p = vmods::NearestPaint(kVmSlotSecondaryAlt, r, g, b, VmLog());
        return p;
    }
    bool VmPaintSlot(const Ref& v, bool primary, const char* what) {
        const int* c = vm_.rgb + (primary ? 0 : 3);
        const vmods::PaintItem* p = VmPaintFor(primary ? kVmSlotPrimary : kVmSlotSecondary, c[0], c[1], c[2]);
        if (!p) return false;
        VmRemember(v);
        VmPut(v, p->slot, p->item, what);
        char b[200];
        std::snprintf(b, sizeof b, "trainer: vehicle mods: %s %d,%d,%d -> item %08X in %08X (%u,%u,%u)", what, c[0], c[1], c[2], p->item,
                      p->slot, p->r, p->g, p->b);
        Log(b);
        return true;
    }
    void VmPaint(bool primary, bool secondary, bool loud) {
        const Ref v = VmVehicle();
        if (!Valid(v)) return;
        if (vmods::Paints(VmLog()).empty()) { Notify("The game's paint catalog can't be read on this build (see the log)"); return; }
        const bool a = primary && VmPaintSlot(v, true, "primary");
        const bool b = secondary && VmPaintSlot(v, false, "secondary");
        if (!loud) return;
        if (a && b) Notify("Paint on");
        else if (a || b) Notify(primary && secondary ? "Paint on (no matching paint for the other colour)" : "Paint on");
        else Notify("No paint in the game's catalog for that slot");
    }
    void VmLive(bool primary) {
        if (FeatureOn("veh.vmlive") && ctx_.inVehicle && A::DOES_ENTITY_EXIST(ctx_.veh)) VmPaint(primary, !primary, false);
    }
    const char* VmNitrousState() {
        if (!ctx_.inVehicle || !A::DOES_ENTITY_EXIST(ctx_.veh)) return "no vehicle";
        if (AU::_0x6A3A984C13B3B0E7(ctx_.veh)) return "firing";
        return AU::_0xCAC43A3DF62352DD(ctx_.veh) ? "fitted" : "none";
    }
    // Takes back what Unlimited Nitrous gave a car.
    void VmReleaseNitro() {
        if (Valid(vm_.nitroCar) && A::DOES_ENTITY_EXIST(vm_.nitroCar)) {
            if (vm_.nitroOverridden) AU::_0x20040CD6E8318D64(vm_.nitroCar, 0.0f);
            if (vm_.nitroFitted && VmReadSlot(vm_.nitroCar, kVmSlotBoost) == std::int64_t(kVmNitrousBasic)) VmRemove(vm_.nitroCar, kVmNitrousBasic);
        }
        vm_.nitroCar = Ref{};
        vm_.nitroFitted = vm_.nitroOverridden = false;
    }
    void VmTickNitro(std::uint32_t now) {
        if (!FeatureOn("veh.vmunlimited")) {
            if (Valid(vm_.nitroCar)) VmReleaseNitro();
            return;
        }
        if (now < vm_.nextNitro) return;
        vm_.nextNitro = now + 250;
        const Ref v = ctx_.inVehicle ? ctx_.veh : Ref{};
        if (!Same(v, vm_.nitroCar)) {
            VmReleaseNitro();
            if (!Valid(v) || !A::DOES_ENTITY_EXIST(v)) return;
            vm_.nitroCar = v;
            vm_.nitroFitAt = 0;
        }
        if (!AU::_0xCAC43A3DF62352DD(v)) {
            if (!vm_.nitroFitted && !vm_.nitroOverridden && VmReadSlot(v, kVmSlotBoost) <= 0) {
                VmFit(v, kVmNitrousBasic);  // the shop's part: the game's own nitrous, with its sound and its bar
                vm_.nitroFitted = true;
                vm_.nitroFitAt = now;
                Log("trainer: vehicle mods: Unlimited Nitrous: fitted nitrous to a car that had none");
                return;
            }
            if (!vm_.nitroOverridden && (!vm_.nitroFitted || now - vm_.nitroFitAt > 1000)) {
                AU::_0x20040CD6E8318D64(v, 100.0f);  // the part didn't take: a capacity of its own
                vm_.nitroOverridden = true;
                Log("trainer: vehicle mods: Unlimited Nitrous: no nitrous part took: gave the car a capacity of its own");
            }
        }
        A::SET_NEXT_DESIRED_MOVE_STATE(v, 1.0f);  // 0xF8608BD96BB7A1E7: _SET_NITROUS_LEVEL in VISE
    }
    void StepVehMods(std::uint32_t now) {
        if (vm_.check.at && now >= vm_.check.at) {
            const VehMods::Check c = vm_.check;
            vm_.check = VehMods::Check{};
            if (A::DOES_ENTITY_EXIST(c.v)) {
                const std::int64_t got = VmReadSlot(c.v, c.slot);
                if (got >= 0 && got != std::int64_t(c.item)) {
                    char b[220];
                    std::snprintf(b, sizeof b, "trainer: vehicle mods: %s: item %08X didn't show in slot %08X (it holds %08llX): this vehicle "
                                  "may have no mod component", c.what, c.item, c.slot, static_cast<unsigned long long>(got));
                    Log(b);
                    if (!vm_.saidNoTake) {
                        vm_.saidNoTake = true;
                        Notify(std::string("The game didn't take the ") + c.what + " on this vehicle (some vehicles can't be modded)");
                    }
                }
            }
        }
        VmTickNitro(now);
    }
    void AddVehMods() {
        using C = Category;
        const std::vector<const char*> paintNeeds = {"_GET_VEHICLE_CUSTOMIZATION_VALUE_BY_KEY", "_0xF8D9720AB9633C40", "_0xBAF45734DD937C4E",
                                                     "_0xCC9674C536710C5C", "_0xAC7E989CA0303B7A"};
        std::vector<std::string> presets;
        for (const VmPreset& p : kVmPresets) presets.emplace_back(p.name);
        ChoiceList(C::Tuning, "veh.vmpreset", "Paint colour", paintNeeds, presets, [this](Ctx&, Feature& f) {
            const VmPreset& p = kVmPresets[static_cast<std::size_t>(f.i) % std::size(kVmPresets)];
            vm_.rgb[0] = p.r, vm_.rgb[1] = p.g, vm_.rgb[2] = p.b;
            if (Feature* r = Find("veh.vmr1")) r->i = p.r;
            if (Feature* g = Find("veh.vmg1")) g->i = p.g;
            if (Feature* b = Find("veh.vmb1")) b->i = p.b;
            VmPaint(true, false, false);
        });
        Toggle(C::Tuning, "veh.vmlive", "Live paint", {}, Hold::None, [](Ctx&, Feature&) {}).on = true;
        static const char* const ids[6] = {"veh.vmr1", "veh.vmg1", "veh.vmb1", "veh.vmr2", "veh.vmg2", "veh.vmb2"};
        static const char* const labels[6] = {"Primary red", "Primary green", "Primary blue", "Secondary red", "Secondary green", "Secondary blue"};
        for (int k = 0; k < 6; ++k)
            Int(C::Tuning, ids[k], labels[k], paintNeeds, vm_.rgb[k], 0, 255, 5, [this, k](Ctx&, Feature& f) {
                vm_.rgb[k] = f.i;
                VmLive(k < 3);
            });
        Action(C::Tuning, "veh.vmapply", "Apply paint", paintNeeds, [this](Ctx&, Feature&) { VmPaint(true, true, true); });
        Action(C::Tuning, "veh.vmsame", "Secondary same as primary", paintNeeds, [this](Ctx&, Feature&) {
            for (int k = 0; k < 3; ++k) {
                vm_.rgb[k + 3] = vm_.rgb[k];
                if (Feature* f = Find(ids[k + 3])) f->i = vm_.rgb[k];
            }
            VmPaint(false, true, true);
        });
        Action(C::Tuning, "veh.vmrestore", "Restore original paint", paintNeeds, [this](Ctx&, Feature&) {
            const Ref v = VmVehicle();
            if (!Valid(v)) return;
            if (!Same(vm_.original.v, v)) { Notify("Chiev hasn't painted this vehicle"); return; }
            for (int i = 0; i < 4; ++i) {
                if (!vm_.original.known[i]) continue;
                const std::int64_t cur = VmReadSlot(v, kVmPaintSlots[i]);
                if (cur == std::int64_t(vm_.original.items[i])) continue;
                if (cur > 0) VmRemove(v, static_cast<std::uint32_t>(cur));
                if (vm_.original.items[i]) VmFit(v, vm_.original.items[i]);
            }
            Notify("Original paint back on");
        });
        Action(C::Tuning, "veh.vmcatalog", "Paint catalog", {}, [this](Ctx&, Feature&) {
            const std::size_t n = vmods::Paints(VmLog()).size();
            Notify(n ? std::to_string(n) + " paints" : std::string("Paint catalog: not readable"));
        });
        const std::vector<const char*> nitroNeeds = {"_GET_VEHICLE_CUSTOMIZATION_VALUE_BY_KEY", "_0xF8D9720AB9633C40", "_0xBAF45734DD937C4E",
                                                     "_0xCAC43A3DF62352DD", "_0x6A3A984C13B3B0E7"};
        Action(C::Tuning, "veh.vmnitrous", "Nitrous (fit / take off)", nitroNeeds, [this](Ctx&, Feature&) {
            const Ref v = VmVehicle();
            if (!Valid(v)) return;
            const std::int64_t cur = VmReadSlot(v, kVmSlotBoost);
            if (cur > 0) {
                VmRemove(v, static_cast<std::uint32_t>(cur));
                if (Same(vm_.nitroCar, v)) vm_.nitroFitted = false;  // yours now: Unlimited doesn't take it again
                Notify("Nitrous off");
            } else {
                VmPut(v, kVmSlotBoost, kVmNitrousBasic, "nitrous");
                if (Same(vm_.nitroCar, v)) vm_.nitroFitted = false;
                Notify("Nitrous fitted (fire it while you accelerate: L3, or the horn key)");
            }
        });
        Action(C::Tuning, "veh.vmnitrostate", "Nitrous now", {"_0xCAC43A3DF62352DD", "_0x6A3A984C13B3B0E7"},
               [this](Ctx&, Feature&) { Notify(std::string("Nitrous: ") + VmNitrousState()); });
        Toggle(C::Tuning, "veh.vmunlimited", "Unlimited nitrous", {"_0xCAC43A3DF62352DD", "SET_NEXT_DESIRED_MOVE_STATE", "_0x20040CD6E8318D64",
               "_GET_VEHICLE_CUSTOMIZATION_VALUE_BY_KEY", "_0xF8D9720AB9633C40"}, Hold::None, [](Ctx&, Feature&) {}).guess = true;
        Action(C::Tuning, "veh.vmrefill", "Refill nitrous", {"_0xCAC43A3DF62352DD", "SET_NEXT_DESIRED_MOVE_STATE"}, [this](Ctx&, Feature&) {
            if (!ctx_.inVehicle || !A::DOES_ENTITY_EXIST(ctx_.veh)) { Notify("Get in a vehicle first"); return; }
            if (!AU::_0xCAC43A3DF62352DD(ctx_.veh)) { Notify("This vehicle has no nitrous: fit it first"); return; }
            A::SET_NEXT_DESIRED_MOVE_STATE(ctx_.veh, 1.0f);
            Notify("Nitrous refilled");
        }).guess = true;
    }
    void StepRetry() {
        if (!retry_.active || ctx_.nowMs < retry_.next || !Valid(ctx_.ped)) return;
        if (retry_.ped) SpawnPed(ctx_, retry_.model);
        else SpawnObject(ctx_, retry_.model);
    }
    // ---------------------------------------------------------------- weapons by name
    // One give at a time: call the wrapper, pin its task, then look for the weapon on the ped for up to 6 s.
    struct WeaponGive {
        std::vector<std::uint32_t> queue;
        std::size_t next = 0;
        std::uint32_t hash = 0, startAt = 0, checkAt = 0, until = 0;
        std::uint64_t pin = 0;
        int got = 0, failed = 0;
        bool waiting = false;
    };
    WeaponGive give_;
    static const char* WeaponName(std::uint32_t h) {
        for (const auto& w : kWeaponPicks)
            if (w.hash == h) return w.name;
        return "weapon";
    }
    bool ItemGiveReady() {
        const char* e = std::getenv("SHVI_EXPERIMENTAL_ITEM");  // on unless the launcher sets it to 0
        if (e && std::strcmp(e, "0") == 0) {
            Notify("Weapons are off: the launcher sets SHVI_EXPERIMENTAL_ITEM=0");
            return false;
        }
        if (!shvi::api() || !SHVI_API_HAS(shvi::api(), script_object_pin) || !shvi::api()->script_object_pin ||
            !shvi::api()->script_object_unpin) {
            Notify("Weapons need ScriptHook VI 1.7 (task pin)");
            return false;
        }
        return true;
    }
    static constexpr std::uint32_t kMeleeOnlyCollection = 0x39B01720u;  // lo_gang_finalchapter_melee
    static void EmptySlots(const Ref& ped) { A::_GIVE_WEAPON_COLLECTION_TO_PED(ped, kMeleeOnlyCollection, 0x066532DDu); }
    void QueueWeapons(std::vector<std::uint32_t> items) {
        if (give_.waiting || give_.next < give_.queue.size()) { Notify("Still giving the last weapon"); return; }
        if (!ItemGiveReady()) return;
        give_ = WeaponGive{};
        give_.queue = std::move(items);
        give_.startAt = clock_();
        if (give_.queue.size() > 1) {
            // every weapon: make room first, or the full slots drop most of them
            if (exists_("_GIVE_WEAPON_COLLECTION_TO_PED") && Valid(ctx_.ped)) {
                EmptySlots(ctx_.ped);
                give_.startAt += 1500;
            }
            Show("Giving " + std::to_string(give_.queue.size()) + " weapons...");
        }
    }
    void ReleaseGive() {
        if (give_.pin) { unpinScript_(give_.pin); give_.pin = 0; }
        give_.waiting = false;
    }
    // ped (2 cells), the 48-byte block (6), no cancellation token, padded to the wrapper's 13 cells
    bool CallGive(std::uint32_t item) {
        std::uint64_t a[13] = {};
        a[0] = ctx_.ped.lo;
        a[1] = ctx_.ped.hi;
        a[4] = item;                                                 // block +0x10
        a[5] = 1u | (0xFFFFFFFFull << 32);                           // count 1, -1
        a[6] = 0xE4DF46D5ull << 32;                                  // reason +0x24
        a[7] = 1;                                                    // flag +0x28
        std::uint64_t task = 0;
        const int rc = callScript_(kNativeModule, 0xFFFFFF02u, a, 13, &task, 1);
        LogScriptCall("weapon give", item, rc, task);
        if (rc != SHVI_OK || !task) return false;
        std::uint64_t pin = 0;
        give_.pin = pinScript_(task, &pin) == SHVI_OK ? pin : 0;
        return true;
    }
    // ---------------------------------------------------------------- animations
    // GTA VI plays its ambient and player animations through scenarios; single clips can't be played from a
    // script in this build (Kerosene's finding), so the list is the game's scenarios. Played in place
    // (TASK_START_SCENARIO_IN_PLACE_HASH) or anchored where the ped stands (TASK_START_SCENARIO_AT_POSITION).
    std::uint32_t animLast_ = 0;
    std::string animLastName_;
    std::vector<Ref> AnimTargets() {
        std::vector<Ref> out;
        const int who = Find("anim.target")->i;
        if (who == 0) { out.push_back(ctx_.ped); return out; }
        const Ref other = exists_("VI_GET_SECONDARY_PLAYER_PED") ? A::VI_GET_SECONDARY_PLAYER_PED() : Ref{};
        for (const Ref& p : Nearby(ctx_, SHVI_ENTITY_PED, 25.0f, true)) {
            if (Same(p, other) || !A::IS_PED_HUMAN(p) || A::IS_PED_DEAD_OR_DYING(p, true)) continue;
            out.push_back(p);
            if (who == 1 || out.size() >= 32) break;
        }
        if (out.empty()) Notify("Nobody within 25 m.");
        return out;
    }
    void PlayAnim(std::uint32_t hash, const std::string& name) {
        if (!Valid(ctx_.ped)) return;
        animLast_ = hash;
        animLastName_ = name;
        const bool inPlace = Find("anim.method")->i == 0, enter = Find("anim.enter")->on;
        int n = 0;
        for (const Ref& p : AnimTargets()) {
            A::CLEAR_PED_TASKS(p, true, false);
            if (inPlace) A::TASK_START_SCENARIO_IN_PLACE_HASH(p, hash, -1, enter, 0, -1.0f, false);
            else A::TASK_START_SCENARIO_AT_POSITION(p, hash, A::GET_ENTITY_COORDS(p, true), A::GET_ENTITY_HEADING(p), -1, false, true, 0, -1.0f, false);
            ++n;
        }
        char b[160];
        std::snprintf(b, sizeof(b), "trainer: animation 0x%08X '%s' on %d ped(s), %s", hash, name.c_str(), n, inPlace ? "in place" : "at position");
        Log(b);
    }
    void StopAnim() {
        if (Find("anim.target")->i == 0) { A::CLEAR_PED_TASKS(ctx_.ped, true, false); return; }
        for (const Ref& p : Nearby(ctx_, SHVI_ENTITY_PED, 25.0f, true)) A::CLEAR_PED_TASKS(p, true, false);
    }
    // ---------------------------------------------------------------- become another ped
    // Method from Kerosene (ACDevkit, MIT; see NOTICE), worked out there in game on 2026-12-02: the player's ped
    // can't change model in place (SET_PLAYER_MODEL only queues a request nothing applies), but CHANGE_PLAYER_PED
    // (unnamed native 0x0AB768C90340657C: int player, ped, bool, bool, bool) moves control and the camera to
    // another ped. So: create the ped where you stand (they come out invisible: show it), move control into it,
    // and keep your story character hidden (invisible, no collision, frozen, invincible) 25 m under you, so the
    // story never parks it and going back is instant. If the borrowed ped dies, you go back after 2.5 s.
    struct Swap {
        Ref story{};          // your story character while you are someone else
        Ref target{};         // the ped control is moving into
        ModelKey model = 0;   // model being created for a switch
        bool waitSpawn = false, toStory = false;
        Vec3 pos{};
        float heading = 0;
        std::uint32_t deadline = 0, showUntil = 0, deadSince = 0, nextFollow = 0;
        std::uint32_t backAt = 0;  // going back: the story character is placed first, the switch runs at this time
        Ref borrowed{};            // the ped you leave when going back: deleted once control is back
        Ref leftover{};            // that ped after the switch back, until it is gone
        int leftoverTries = 0;
        std::uint32_t leftoverStart = 0;
        bool leftoverCalm = false;
        std::uint32_t leftoverSince = 0;  // first tick the leftover waited for a script that may own people
        std::uint32_t leftoverNext = 0;   // next delete try
        std::uint64_t task = 0, pin = 0;  // Kerosene's ped create task, while it runs
        bool taskDone = false, loading = false;  // loading: the model is streamed in before the task is asked
        std::uint32_t loadUntil = 0, lookLog = 0, taskDoneAt = 0;
        bool borrowedNpc = false;  // you play as an NPC of the world's (Play as nearest NPC): it goes back to the world
        Ref prev{};                // the ped you were before this switch, when it wasn't your story character
        bool prevBorrowed = false;
    } swap_;
    // Kerosene's ped create (spawn.cpp vspawn::ped, MIT): VI_CREATE_PED_ASYNC as a script task, the same way the car
    // spawner makes cars. The old route was refused here ("may not own entities", status -2, 2026-12-08). Cells:
    // model, position, heading, true, false, true, (unread), per-call 0, -15793149, true, {0, 0}; the core adds the token.
    static constexpr std::uint64_t kPedTaskType = 0x50C400F33D4A0D55ull;  // Task<Ped>
    // 1 started, 0 not now (this tick's script can't own people: try again next tick), -1 failed.
    int StartPedTask(ModelKey key, const Vec3& at, float heading) {
        std::uint64_t cells[13] = {key, PackXY(at), shvi_f2u(at.z), shvi_f2u(heading), 1, 0, 1, 0, 0, 0xFF0F0003ull, 1, 0, 0};
        const shvi_api* a = shvi::api();
        std::uint64_t task = 0;
        int rc = a->script_native_task(shvi::sdk::EngineHash("VI_CREATE_PED_ASYNC"), kPedTaskType, cells, 13, &task);
        if (rc == SHVI_E_NOT_READY) return 0;
        if (rc == SHVI_OK && task) rc = a->script_object_pin(task, &swap_.pin);
        char b[120];
        std::snprintf(b, sizeof(b), "trainer: become: ped create task -> status %d, task 0x%llX", rc, static_cast<unsigned long long>(task));
        Log(b);
        if (rc != SHVI_OK || !task) return -1;
        swap_.task = task;
        swap_.taskDone = false;
        return 1;
    }
    // The new ped of this model at the spot (the task's answer can't be read; the car spawner does the same).
    Ref FindNewPed(const Ctx& c) const {
        Ref best{};
        float bestD = 15.f * 15.f;
        for (const Ref& p : Nearby(c, SHVI_ENTITY_PED, 40.0f, true)) {
            if (Same(p, c.ped) || Same(p, swap_.story) || ModelOf(p) != swap_.model) continue;
            const float d = Dist2(A::GET_ENTITY_COORDS(p, false), swap_.pos);
            if (d < bestD) { bestD = d; best = p; }
        }
        return best;
    }
    // The ped you were stayed next to you and fought you, and the next switch faulted and the game closed:
    // delete it (mission entity first, then DELETE_PED, then DELETE_ENTITY), else hide it far below.
    void RemoveLeftover() {
        if (!Valid(swap_.leftover)) return;
        if (!A::DOES_ENTITY_EXIST(swap_.leftover)) {
            Log("trainer: become: the ped you were is gone");
            swap_.leftover = Ref{};
            return;
        }
        if (Same(swap_.leftover, ctx_.ped)) { swap_.leftover = Ref{}; return; }
        // A hard limit: after 60 s it stays hidden and is let go, whatever the tries below did (the old count never
        // ran out and blocked every new switch for 5 minutes, 2026-12-08).
        if (!swap_.leftoverStart) swap_.leftoverStart = clock_();
        if (clock_() - swap_.leftoverStart > 60000) {
            HideStory(swap_.leftover, true);
            Log("trainer: become: the ped you were is still there after 60 s (" + std::to_string(swap_.leftoverTries) + " tries); it stays hidden where it was");
            swap_.leftover = Ref{};
            return;
        }
        // At once, before any delete: it can't move, push or react (it shoved you and attacked for the 5 s the
        // deletes took, 2026-12-08). Freezing and events are safe from any script.
        if (!swap_.leftoverCalm) {
            swap_.leftoverCalm = true;
            A::SET_BLOCKING_OF_NON_TEMPORARY_EVENTS(swap_.leftover, true);
            A::FREEZE_ENTITY_POSITION(swap_.leftover, true);
            A::SET_ENTITY_COLLISION(swap_.leftover, false, false, false);
            // Gone from sight at once: invisible, frozen, no collision, can't be hurt. Never killed: a body on the
            // ground looked like you had killed her, and it could be looted (2026-12-08).
            HideStory(swap_.leftover, true);
        }
        // A ped made by the script that may own people is deleted from that script only (from another it couldn't be,
        // was hidden 60 m under the map, and the game crashed 40 s later, 2026-12-08). Up to 10 s for such a tick.
        if (exists_("VI_SCRIPT_CAN_OWN") && shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_SCRIPT_CAN_OWN")) != 1) {
            if (!swap_.leftoverSince) swap_.leftoverSince = clock_();
            if (clock_() - swap_.leftoverSince < 10000) return;
        }
        // One try every half second: the game removes a ped a frame or two after it's asked, and six tries in a
        // quarter of a second gave up before the first had worked (2026-12-08). The ped is calmed first: hidden, it
        // still punched you.
        const std::uint32_t now = clock_();
        if (now < swap_.leftoverNext) return;
        swap_.leftoverNext = now + 500;
        Ref e = swap_.leftover;
        const int t = ++swap_.leftoverTries;
        if (t == 1) A::CLEAR_PED_TASKS(e, false, false);  // (SET_ENTITY_AS_MISSION_ENTITY faulted on a ped we made)
        if (t > 5) swap_.leftoverNext = now + 3000;  // after the first 2.5 s: one more try every 3 s, for a minute
        if (t <= 3 || (t > 5 && t % 2 == 0)) A::DELETE_PED(shvi_p2u(&e));
        else if (t <= 25) A::DELETE_ENTITY(shvi_p2u(&e));
        else {
            // Still there after a minute: it stays hidden (invisible, frozen, no collision, can't be hurt), never killed.
            HideStory(swap_.leftover, true);
            Log("trainer: become: the ped you were could not be deleted in a minute; it stays hidden where it was");
            swap_.leftover = Ref{};
        }
    }
    static void HideStory(const Ref& p, bool h) {
        A::SET_ENTITY_VISIBLE(p, !h);
        A::SET_ENTITY_COLLISION(p, !h, !h, false);
        A::FREEZE_ENTITY_POSITION(p, h);
        A::SET_ENTITY_INVINCIBLE(p, h);
    }
    bool SwapReady() {
        if (ModmeeInUse()) {  // its look or body changes are on your character: switching with them on closed the game
            Notify("Become someone is off while Modmee is in use. Turn its look off and close its editor first.");
            return false;
        }
        if (!exists_("_CHANGE_PLAYER_TO_PED") || !exists_("GET_PLAYER_INDEX")) { Notify("This build lacks the player switch native."); return false; }
        if (Valid(swap_.leftover)) {  // still being removed: it stays hidden, the new switch goes ahead
            HideStory(swap_.leftover, true);
            Log("trainer: become: a new switch while the ped you were was being removed; it stays hidden");
            swap_.leftover = Ref{};
        }
        if (swap_.waitSpawn || Valid(swap_.target) || swap_.backAt) { Notify("A switch is already under way."); return false; }
        if (ctx_.inVehicle) { Notify("Get out of the vehicle first."); return false; }
        if (Valid(swap_.story) && !Same(ctx_.ped, swap_.story)) {
            // While you are someone else the game refuses every ped creation (90 tries in a row), and the game
            // closed seconds after them: go back first, then pick the next one.
            Notify("Go back to your story character first: Appearance > Become someone > Back to my story character.");
            return false;
        }
        return true;
    }
    // The Become someone pages change with the switch: the people while you are yourself, a loading row
    // while a switch runs, and only "Back to my story character" while you are someone else (the game
    // refuses new peds then, and the game closed after such tries).
    static constexpr std::size_t kFirstAnimalGroup = 4;  // kPedGroups: Mammals and after
    enum BecomeState { kBecomeNormal = 0, kBecomeLoading = 1, kBecomeBorrowed = 2 };
    int BecomeStateNow() const {
        if (swap_.waitSpawn || Valid(swap_.target) || swap_.backAt) return kBecomeLoading;
        if (Valid(swap_.story) && Valid(ctx_.ped) && !Same(ctx_.ped, swap_.story)) return kBecomeBorrowed;
        return kBecomeNormal;
    }
    void FillBecomeGroup(shvi::ui::Page& gp, std::size_t gi) {
        for (const auto& m : kPedModels) {
            if (m.group != gi) continue;
            const ModelKey key = m.key;
            gp.Button(m.name, [this, key] {
                if (!Valid(ctx_.ped)) { Show("No player character right now"); return; }
                BecomeModel(key);
            }).Detail(m.model).Hint("Enter: you become this ped. Back to my story character undoes it.");
        }
    }
    void FillBecomeTop(shvi::ui::Page& who) {
        for (const auto& [gp, gi] : becomeGroups_) {
            std::size_t n = 0;
            for (const auto& m : kPedModels) n += m.group == gi ? 1 : 0;
            const bool risky = gi == 0 || gi >= kFirstAnimalGroup;
            who.Submenu(kPedGroups[gi], *gp).Tag(std::to_string(n), TagCount())
                .Hint(gi == 0 ? "Testing: a story character froze the game in our tests. Save first."
                      : risky ? "Testing: going back from an animal closed the game in our tests. Save first."
                              : "Type to search.");
        }
    }
    std::string BecomeLoadingText() const {
        if (swap_.toStory) return "Loading: going back to your story character";
        if (swap_.waitSpawn)
            for (const auto& m : kPedModels)
                if (m.key == swap_.model) return std::string("Loading: becoming ") + m.name;
        return "Loading: becoming someone else";
    }
    void FillBecomeStatus(shvi::ui::Page& p, int state) {
        if (state == kBecomeLoading) {
            p.Section(BecomeLoadingText());
            p.Button("Loading", [] {})
                .TagFn([this] { return std::string(1 + (clock_() / 400) % 3, '.'); })
                .Dim()
                .Hint("The game is creating the ped and moving you into it. Wait a moment.");
            return;
        }
        p.Section("You are someone else now");
        p.Button("Back to my story character", [this] { BackToStory(); })
            .Hint("Go back first, then you can pick a new person or animal.");
    }
    void RefreshBecomeMenu() {
        if (!becomeWho_) return;
        const int state = BecomeStateNow();
        if (state == becomeState_) return;
        becomeState_ = state;  // here in Tick, never from the callback of a row these pages hold
        becomeWho_->Clear();
        if (state == kBecomeNormal) FillBecomeTop(*becomeWho_);
        else FillBecomeStatus(*becomeWho_, state);
        for (const auto& [gp, gi] : becomeGroups_) {
            gp->Clear();
            if (state == kBecomeNormal) {
                FillBecomeGroup(*gp, gi);
                gp->Refilter();
            } else {
                FillBecomeStatus(*gp, state);
            }
        }
    }
    void BecomeModel(ModelKey key) {
        if (!SwapReady()) return;
        if (Valid(swap_.story) && ModelOf(swap_.story) == key) { BackToStory(); return; }
        // Open for testing (v0.5.1): a copy of a story character froze the game and going back from a mammal closed
        // it (2026-12-07). The pages say so; the log says which model was picked.
        for (const auto& m : kPedModels)
            if (m.key == key && (m.group == 0 || m.group >= kFirstAnimalGroup))
                Log("trainer: become: risky model " + Hex(key) + (m.group == 0 ? " (story character)" : " (animal)"));
        swap_.pos = A::GET_ENTITY_COORDS(ctx_.ped, true);
        swap_.heading = A::GET_ENTITY_HEADING(ctx_.ped);
        swap_.model = key;
        swap_.waitSpawn = true;
        swap_.deadline = clock_() + 15000;
        const Vec3 above = V(swap_.pos.x, swap_.pos.y, swap_.pos.z + 0.5f);
        // The model is loaded first (the car spawner does the same): asked for unloaded, the task made nothing (2026-12-08).
        shvi::invoke<std::uint64_t>(shvi::sdk::EngineHash("REQUEST_MODEL"), key, 0);
        swap_.loading = true;
        swap_.loadUntil = clock_() + 8000;
        Log("trainer: become: creating " + Hex(key) + " where you stand");
    }
    void BecomeNearest() {
        if (!SwapReady()) return;
        const Ref p = NearestPerson(ctx_);
        if (!Valid(p)) return;
        swap_.pos = A::GET_ENTITY_COORDS(p, true);  // you take them where they stand
        swap_.heading = A::GET_ENTITY_HEADING(p);
        TakeOver(p);
    }
    void TakeOver(const Ref& np, bool fresh = true) {
        swap_.waitSpawn = false;
        if (!Valid(np)) return;
        A::SET_ENTITY_VISIBLE(np, true);  // SET_ENTITY_AS_MISSION_ENTITY faulted on a ped we made: not called
        if (!Valid(swap_.story)) swap_.story = ctx_.ped;  // the first switch: this is the story character
        if (!Same(ctx_.ped, swap_.story)) { swap_.prev = ctx_.ped; swap_.prevBorrowed = swap_.borrowedNpc; }
        swap_.borrowedNpc = !fresh;
        swap_.target = np;
        swap_.toStory = false;
        swap_.deadline = clock_() + 1500;
        // fresh: CHANGE_PLAYER_PED's first flag. False for an NPC already in the world, so it keeps its own outfit (Kerosene 0.10.1).
        const bool r = AU::_CHANGE_PLAYER_TO_PED(A::GET_PLAYER_INDEX(), np, fresh, false, false);
        char b[160];
        std::snprintf(b, sizeof(b), "trainer: become: player switch to %llX:%llX (model 0x%llX) asked, returned %d",
                      static_cast<unsigned long long>(np.lo), static_cast<unsigned long long>(np.hi),
                      static_cast<unsigned long long>(ModelOf(np)), r ? 1 : 0);
        Log(b);
    }
    void BackToStory() {
        if (!Valid(swap_.story)) { Notify("You are already your own character."); return; }
        if (Same(ctx_.ped, swap_.story)) { HideStory(swap_.story, false); swap_ = Swap{}; return; }
        if (!A::DOES_ENTITY_EXIST(swap_.story)) { Notify("Your story character is gone (see shvi.log)."); Log("trainer: become: the story character no longer exists"); return; }
        Vec3 at = A::GET_ENTITY_COORDS(ctx_.ped, true);
        if (swap_.borrowedNpc) at.x += 1.5f;  // beside the NPC you played as: it stays in the world
        const float h = A::GET_ENTITY_HEADING(ctx_.ped);
        // Place the story character first and switch a little later (switching in the same tick closed the game).
        HideStory(swap_.story, false);
        // While you were someone else the game gave your story character its own tasks (it kept trying to get into a
        // car after coming back, 2026-12-08): cleared once the switch is done, with the gentle CLEAR_PED_TASKS
        // (the IMMEDIATELY one here, 300 ms before the switch, closed the game at 13:13:29).
        A::SET_ENTITY_COORDS_NO_OFFSET(swap_.story, at, true, true, false, -1.0f);
        A::SET_ENTITY_HEADING(swap_.story, h);
        swap_.borrowed = ctx_.ped;
        swap_.toStory = true;
        swap_.backAt = clock_() + 300;
        Log("trainer: become: story character placed, switching back shortly");
    }
    // Each tick: finish a switch once control has moved, keep the story character hidden under you, go back
    // if the borrowed ped dies.
    void StepSwap() {
        const std::uint32_t now = clock_();
        if (takeAt_ && now >= takeAt_) {  // Take control of the second character: brought here, switched once it stayed
            takeAt_ = 0;
            if (Valid(take_) && A::DOES_ENTITY_EXIST(take_)) {
                // VISE 0.3.2's way: a story script can pull the character back to a safehouse; bring them again (up to
                // 6 times) until they stay within 10 m, then wait for the game to say they are ready for a switch.
                ++takeTries_;
                if (Dist2(A::GET_ENTITY_COORDS(take_, true), takeTo_) > 100.0f && takeTries_ <= 6) {
                    PlaceTake(take_);
                    takeAt_ = now + 100;
                    return;
                }
                if (exists_(kReadyForSwitch) && !shvi::invoke<bool>(shvi::sdk::EngineHash(kReadyForSwitch), take_.lo, take_.hi) &&
                    takeTries_ < 20) {
                    takeAt_ = now + 100;
                    return;
                }
                const bool r = AU::_CHANGE_PLAYER_TO_PED(A::GET_PLAYER_INDEX(), take_, false, false, false);
                char b[160];
                std::snprintf(b, sizeof(b), "trainer: story take-over: control to the second character asked, returned %d", r ? 1 : 0);
                Log(b);
                takeCheck_ = now + 2000;
            }
        }
        if (takeCheck_ && now >= takeCheck_) {
            takeCheck_ = 0;
            const auto me = static_cast<std::uint32_t>(A::VI_GET_PLAYER_CHARACTER_HASH(A::GET_PLAYER_INDEX()));
            char b[120];
            std::snprintf(b, sizeof(b), "trainer: story take-over: playing character %08X now", me);
            Log(b);
            Notify(me == 0x072B3FF4u ? "You are Jason now." : me == 0xD058819Fu ? "You are Lucia now." : "Switched (see shvi.log).");
        }
        if (swap_.backAt && now >= swap_.backAt) {
            swap_.backAt = 0;
            swap_.target = swap_.story;
            swap_.deadline = now + 1500;
            const bool r = AU::_CHANGE_PLAYER_TO_PED(A::GET_PLAYER_INDEX(), swap_.story, !swap_.borrowedNpc, false, false);
            Log(std::string("trainer: become: switch back to the story character asked, returned ") + (r ? "1" : "0"));
            return;
        }
        if (swap_.backAt) return;
        RemoveLeftover();
        if (swap_.waitSpawn && swap_.loading) {
            const bool loaded = ModelQuery("HAS_MODEL_LOADED", swap_.model);
            if (!loaded && now < swap_.loadUntil) {
                shvi::invoke<std::uint64_t>(shvi::sdk::EngineHash("REQUEST_MODEL"), swap_.model, 0);
                return;
            }
            const Vec3 above = V(swap_.pos.x, swap_.pos.y, swap_.pos.z + 0.5f);
            const int started = StartPedTask(swap_.model, above, swap_.heading);
            if (started == 0) {  // asked again on the next tick, until a script that can own people runs us
                if (static_cast<std::int32_t>(now - swap_.loadUntil) < 20000) return;  // up to 20 s after the load window
                Log("trainer: become: no script that can own people ran in 20 s");
                Notify("The game didn't let the menu create a person just now. Try again in a moment.");
                swap_ = Swap{swap_.story};
                return;
            }
            swap_.loading = false;
            Log(std::string("trainer: become: model ") + (loaded ? "loaded" : "still not loaded after 8 s") + ", the ped was asked for");
            swap_.deadline = now + 15000;
            if (started < 0) SpawnPed(ctx_, swap_.model, &above);
            return;
        }
        if (swap_.waitSpawn && swap_.task) {
            std::int32_t done = 0;
            if (!swap_.taskDone && shvi::api()->script_task_is_completed(swap_.task, &done) == SHVI_OK && done) {
                swap_.taskDone = true;
                swap_.taskDoneAt = now;
                Log("trainer: become: the create task finished, looking for the ped");
                shvi::api()->script_object_unpin(swap_.pin);  // only once done (a running task must stay pinned)
            }
            if (swap_.taskDone) {
                const Ref np = FindNewPed(ctx_);
                if (Valid(np)) {
                    // Switched from the script that made it (the one that may own people), never from another.
                    if (exists_("VI_SCRIPT_CAN_OWN") && shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_SCRIPT_CAN_OWN")) != 1) {
                        if (now - swap_.taskDoneAt < 10000) return;  // the next tick from that script does it
                        Log("trainer: become: no tick from a script that may own people in 10 s; not switching");
                        Notify("The person was made but the game didn't give a safe moment to switch. Try again.");
                        swap_.waitSpawn = false;
                        swap_.task = 0;
                        return;
                    }
                    Log("trainer: become: found the new ped at the spot");
                    swap_.task = 0;
                    TakeOver(np);
                    return;
                }
                // The task finished and nobody of that model is anywhere near after 3 s: the game refused it (cutscene
                // characters, cs_*, and some special people, seen 2026-12-08). Said at once, not after 15 s of silence.
                if (now - swap_.taskDoneAt > 3000) {
                    std::string who = "that person";
                    for (const auto& m : kPedModels)
                        if (m.key == swap_.model) who = m.name;
                    Log("trainer: become: the game made no " + who + " (refused)");
                    Notify("The game won't create " + who + " here. Cutscene characters usually can't be made outside their scenes: pick another person.");
                    swap_.waitSpawn = false;
                    swap_.task = 0;
                    return;
                }
                if (now >= swap_.lookLog) {  // why it isn't found: every person of that model nearby, with the distance
                    swap_.lookLog = now + 3000;
                    int n = 0;
                    float nearest = -1.f;
                    for (const Ref& q : Nearby(ctx_, SHVI_ENTITY_PED, 200.0f, true))
                        if (ModelOf(q) == swap_.model) {
                            ++n;
                            const float d = std::sqrt(Dist2(A::GET_ENTITY_COORDS(q, false), swap_.pos));
                            if (nearest < 0 || d < nearest) nearest = d;
                        }
                    char b[120];
                    std::snprintf(b, sizeof(b), "trainer: become: %d ped(s) of that model within 200 m, nearest %.1f m", n, nearest);
                    Log(b);
                }
            }
        }
        if (swap_.waitSpawn && now > swap_.deadline) {
            swap_.waitSpawn = false;
            swap_.task = 0;
            Notify("The game did not create that ped (see shvi.log).");
        }
        if (Valid(swap_.target)) {
            const Ref me = A::PLAYER_PED_ID();
            if (Same(me, swap_.target)) {
                if (swap_.toStory) {
                    A::SET_ENTITY_VISIBLE(swap_.story, true);
                    A::CLEAR_PED_TASKS(swap_.story, false, false);
                    const Ref left = swap_.borrowed;
                    const bool wasNpc = swap_.borrowedNpc;
                    Notify("You're yourself again.");
                    Log("trainer: become: back to the story character");
                    swap_ = Swap{};
                    if (wasNpc) { ReleaseBorrowed(left); return; }  // an NPC of the world's stays in it
                    swap_.leftover = left;  // the ped you were: removed over the next ticks (RemoveLeftover)
                    swap_.leftoverTries = 0;
                    swap_.leftoverStart = 0;
                    swap_.leftoverCalm = false;
                    RemoveLeftover();  // calm it this tick, not the next
                    return;
                }
                if (!Same(swap_.story, swap_.target)) HideStory(swap_.story, true);
                if (Valid(swap_.prev) && !Same(swap_.prev, swap_.target)) {  // the ped you were before: back to the world, or removed
                    if (swap_.prevBorrowed) ReleaseBorrowed(swap_.prev);
                    else if (!Valid(swap_.leftover)) { swap_.leftover = swap_.prev; swap_.leftoverTries = 0; swap_.leftoverStart = 0; swap_.leftoverCalm = false; }
                }
                swap_.prev = Ref{};
                A::SET_ENTITY_COORDS(swap_.target, swap_.pos, false, false, false, false, -1.0f);
                A::SET_ENTITY_HEADING(swap_.target, swap_.heading);
                A::SET_ENTITY_VISIBLE(swap_.target, true);
                swap_.showUntil = now + 2000;
                Notify("You are someone else now. Appearance > Become someone > Back to my story character undoes it.");
                Log("trainer: become: control moved, story character hidden");
                swap_.target = Ref{};
            } else if (now > swap_.deadline) {
                Notify(swap_.toStory ? "The game did not switch back (see shvi.log)." : "The game did not switch you (see shvi.log).");
                Log("trainer: become: control did not move within 1.5 s");
                if (swap_.toStory) HideStory(swap_.story, true);
                else if (Same(me, swap_.story)) swap_.story = Ref{};
                swap_.target = Ref{};
                swap_.toStory = false;
            }
            return;
        }
        if (!Valid(swap_.story) || !Valid(ctx_.ped)) return;
        if (Same(ctx_.ped, swap_.story)) {  // control came back some other way (a cutscene, the game's own switch)
            HideStory(swap_.story, false);
            swap_ = Swap{};
            return;
        }
        if (now < swap_.showUntil && !A::IS_ENTITY_VISIBLE(ctx_.ped) && !Find("player.invisible")->on) A::SET_ENTITY_VISIBLE(ctx_.ped, true);
        // The story character stays where you left it (hidden). Moving it 25 m under you every second crashed the
        // game in SET_ENTITY_COORDS once the world around it was unloaded (2026-12-12); going back places it first.
        if (now >= swap_.nextFollow && A::DOES_ENTITY_EXIST(swap_.story)) {
            swap_.nextFollow = now + 1000;
            if (A::IS_ENTITY_VISIBLE(swap_.story)) HideStory(swap_.story, true);
        }
        if (A::IS_ENTITY_DEAD(ctx_.ped)) {
            if (!swap_.deadSince) swap_.deadSince = now;
            if (now - swap_.deadSince > 2500) {
                swap_.deadSince = 0;
                Notify("Your ped died: back to your story character.");
                BackToStory();
            }
        } else {
            swap_.deadSince = 0;
        }
    }
    void StepGive() {
        const std::uint32_t now = clock_();
        if (give_.waiting) {
            if (now < give_.checkAt) return;
            if (Valid(ctx_.ped) && A::HAS_PED_GOT_WEAPON(ctx_.ped, give_.hash, 0, false)) {
                ++give_.got;
                ReleaseGive();
                // loaded: put it in the hands and refill it (the game gives a new weapon with little ammo)
                if (exists_("SET_CURRENT_PED_WEAPON")) A::SET_CURRENT_PED_WEAPON(ctx_.ped, give_.hash, true, 0, false, false, 4);
                if (exists_("SET_PED_AMMO_BY_TYPE")) FillAllAmmo(ctx_.ped);
                if (give_.queue.size() == 1) Notify(std::string("Got the ") + WeaponName(give_.hash));
            } else if (now >= give_.until) {
                ++give_.failed;
                ReleaseGive();
                if (give_.queue.size() == 1)
                    Notify(std::string("The game did not give the ") + WeaponName(give_.hash) +
                           ": your slots may be full. Use Empty my weapon slots, then try again");
                else Log(std::string("trainer: the game did not give the ") + WeaponName(give_.hash));
            } else {
                give_.checkAt = now + 250;
                return;
            }
            if (give_.queue.size() > 1 && give_.next >= give_.queue.size()) {
                char m[96];
                std::snprintf(m, sizeof(m), "Weapons given: %d of %zu", give_.got, give_.queue.size());
                Notify(m);
            }
            return;
        }
        if (give_.next >= give_.queue.size() || now < give_.startAt || !Valid(ctx_.ped)) return;
        give_.hash = give_.queue[give_.next++];
        if (A::HAS_PED_GOT_WEAPON(ctx_.ped, give_.hash, 0, false)) {  // already carried
            ++give_.got;
            if (give_.queue.size() == 1) Notify(std::string("You already have the ") + WeaponName(give_.hash));
            else if (give_.next >= give_.queue.size()) {
                char m[96];
                std::snprintf(m, sizeof(m), "Weapons given: %d of %zu", give_.got, give_.queue.size());
                Notify(m);
            }
            return;
        }
        if (!CallGive(give_.hash)) {
            Notify(std::string("The game refused the ") + WeaponName(give_.hash) + " (see shvi.log)");
            give_.next = give_.queue.size();  // the call itself failed: the rest would too
            return;
        }
        give_.waiting = true;
        give_.checkAt = now + 300;
        // one weapon: wait up to 6 s; in a list 3 s each, and a weapon the game refuses (for example a second
        // pistol while one is carried: 2026-12-04 19:49) does not stop the rest
        give_.until = now + (give_.queue.size() > 1 ? 3000 : 6000);
    }
    // The async native registers its task under a weak handle, so the runtime reclaims it within frames and the
    // request dies with it (runs 18-22, 58). A strong, script-owned pin (ABI 1.7) keeps it until the watch ends.
    void PinWatchedTask() {
        if (!watch_.task) return;
        std::uint64_t pin = 0;
        int rc = pinScript_(watch_.task, &pin);
        watch_.pin = rc == SHVI_OK ? pin : 0;
        char m[128];
        std::snprintf(m, sizeof(m), "trainer: task 0x%llX pinned: status %d, pin %llu", static_cast<unsigned long long>(watch_.task), rc,
                      static_cast<unsigned long long>(pin));
        Log(m);
    }
    void EndWatch() {
        watch_.active = false;
        if (watch_.pin) {
            int rc = unpinScript_(watch_.pin);
            char m[96];
            std::snprintf(m, sizeof(m), "trainer: task unpinned: status %d", rc);
            Log(m);
            watch_.pin = 0;
        }
    }
    void SpawnObject(const Ctx& c, ModelKey model) {
        if (!model) { Log("trainer: no model selected"); return; }
        Vec3 p = Ahead(c);
        StartSpawnWatch(SHVI_ENTITY_OBJECT, model, p);
        std::uint64_t a[10] = {};
        a[0] = model;
        a[1] = PackXY(p);
        a[2] = shvi_f2u(p.z);
        std::uint64_t task = 0;
        int rc = callScript_(kNativeModule, kCreateObjectWrapper, a, 10, &task, 1);
        LogScriptCall("object creation", model, rc, task);
        watch_.task = rc == SHVI_OK ? task : 0;
        if (FailedAtOnce(watch_.task)) { ScheduleRetry(false, model); return; }
        retry_.active = false;
        PinWatchedTask();
    }

    void FinishRegistration(const char* message) {
        registrationVehicle_ = {};
        Notify(message);
    }

    std::uint32_t GarageItemSerial(std::uint64_t inventory, const std::uint64_t* guid) {
        if (!guid[0] && !guid[1]) return 0;
        std::uint64_t item = 0, valid = 0, detail = 0;
        const std::uint64_t lookup[]{inventory, guid[0], guid[1], reinterpret_cast<std::uint64_t>(&item)};
        if (callScript_(0x08D17348u, 0x6F19F, lookup, 4, &valid, 1) != SHVI_OK ||
            !static_cast<std::uint32_t>(valid) || !item) return 0;
        if (callScript_(0x08D17348u, 0x2756B9, &item, 1, &detail, 1) != SHVI_OK || !detail) return 0;
        return shvi::invoke<std::uint32_t>(shvi::sdk::EngineHash("VI_GET_JASON_VEHICLE_ITEM_SERIAL"), detail);
    }

    bool EquippedVehicleSerial(std::uint64_t manager, std::uint64_t (&guid)[2], std::uint32_t& serial) {
        const std::uint32_t playerJason = registrationHero_;  // Jason or Lucia (2026-12-15)
        alignas(16) std::uint64_t inventory = 0, ready = 0;
        const std::uint64_t lookup[]{manager, playerJason, reinterpret_cast<std::uint64_t>(&inventory), 0};
        if (callScript_(0x0E8E47D1u, 0x4C5B7, lookup, 4, &ready, 1) != SHVI_OK ||
            !static_cast<std::uint32_t>(ready) || !inventory) return false;
        if (callScript_(0x08D17348u, 0x6E0BD, &inventory, 1, guid, 2) != SHVI_OK) return false;
        serial = GarageItemSerial(inventory, guid);
        if (serial) return true;
        // After loading a save the cached GUID can still reference a demoted car.
        // Walk the same owned-item list the game uses when updating vehicle equipment.
        std::uint64_t list = 0, count = 0;
        const std::uint64_t owned[]{inventory, reinterpret_cast<std::uint64_t>(&list)};
        if (callScript_(0x08D17348u, 0x612CD5, owned, 2, &ready, 1) != SHVI_OK || !list ||
            callScript_(0xB6CB0CEBu, 0x81050, &list, 1, &count, 1) != SHVI_OK) return false;
        for (std::uint32_t i = 0; i < static_cast<std::uint32_t>(count); ++i) {
            std::uint64_t row[8]{};
            const std::uint64_t index[]{list, i};
            if (callScript_(0xB6CB0CEBu, 0x810A2, index, 2, row, 8) != SHVI_OK) return false;
            serial = GarageItemSerial(inventory, row);
            if (serial) {
                guid[0] = row[0];
                guid[1] = row[1];
                return true;
            }
        }
        return !(guid[0] || guid[1]);  // An unreadable cached car is not an empty garage.
    }

    std::uint32_t registrationHero_ = 0x072B3FF4u;  // whose personal vehicle is being replaced
    void StepRegistration() {
        const std::uint32_t playerJason = registrationHero_;  // Jason or Lucia (2026-12-15)
        if (!registrationSent_ && (!Same(ctx_.veh, registrationVehicle_) ||
            A::VI_GET_PLAYER_CHARACTER_HASH(A::GET_PLAYER_INDEX()) != playerJason)) {
            FinishRegistration("Stay in the car until it is done.");
            return;
        }
        if (ctx_.nowMs - registrationStart_ >= 10000) {
            FinishRegistration(registrationSent_ ? "Game did not confirm the personal vehicle swap."
                                                 : "Story vehicle service is unavailable.");
            return;
        }
        if (registrationSent_ && ctx_.nowMs - registrationChecked_ < 200) return;
        const auto manager = shvi::invoke<std::uint64_t>(shvi::sdk::EngineHash("VI_GET_JASON_VEHICLE_SERVICE"));
        if (manager == 1) return;  // Wait for the main story VM.
        if (!manager) {
            if (!registrationSent_) FinishRegistration("Story vehicle service is unavailable.");
            return;
        }
        registrationChecked_ = ctx_.nowMs;
        // A car without a serial receives one during the game's registration.
        if (!registrationSerial_ && A::DOES_ENTITY_EXIST(registrationVehicle_))
            registrationSerial_ = static_cast<std::uint32_t>(A::DECOR_GET_INT(registrationVehicle_, 0x45EEBD7D));
        std::uint32_t equipped = 0;
        alignas(16) std::uint64_t guid[2]{};
        if (!EquippedVehicleSerial(manager, guid, equipped)) {
            if (!registrationSent_) FinishRegistration("Could not read your equipped vehicle.");
            return;
        }
        const std::uint64_t lookup[]{manager, playerJason};
        std::uint64_t result = 0;
        if (callScript_(0x0E8E47D1u, 0x2373F9, lookup, 2, &result, 1) != SHVI_OK) {
            if (!registrationSent_) FinishRegistration("Could not read your personal vehicle.");
            return;
        }
        const auto tracked = static_cast<std::uint32_t>(result);
        if (!registrationSent_) registrationPrevious_ = tracked;
        if (registrationSerial_ && registrationSerial_ != UINT32_MAX && registrationSerial_ == equipped) {
            if (tracked == equipped) {
                FinishRegistration(registrationSent_ ? "This car is your personal vehicle now."
                                                     : "This is already your personal vehicle.");
                return;
            }
            if (registrationFinalized_ || (registrationSent_ && ctx_.nowMs - registrationGrant_ < 1000)) return;
            // The garage grant may finish before its story tracking callback.
            // Resume that callback with the actual equipped GUID, once, while
            // the same vehicle and original personal slot can still be verified.
            if (tracked && tracked != UINT32_MAX && tracked != registrationPrevious_) {
                FinishRegistration("Your personal vehicle changed meanwhile: try again.");
                return;
            }
            if (A::VI_GET_PLAYER_CHARACTER_HASH(A::GET_PLAYER_INDEX()) != playerJason ||
                !A::DOES_ENTITY_EXIST(registrationVehicle_) ||
                static_cast<std::uint32_t>(A::DECOR_GET_INT(registrationVehicle_, 0x45EEBD7D)) != equipped) return;
            const auto previous = tracked == UINT32_MAX ? 0u : tracked;
            const std::uint64_t finish[]{manager, registrationVehicle_.lo, registrationVehicle_.hi, 1,
                                         equipped, guid[0], guid[1], previous, previous ? 1u : 0u};
            registrationFinalized_ = registrationSent_ = true;
            if (callScript_(0x0E8E47D1u, 0x3A1A82, finish, 9, nullptr, 0) != SHVI_OK)
                FinishRegistration("Game could not finish tracking the equipped vehicle.");
            return;
        }
        if (registrationSent_) return;
        registrationSent_ = true;
        registrationGrant_ = ctx_.nowMs;
        // Register through the same service as the shop, using the story grant cost.
        const std::uint64_t args[]{manager, registrationVehicle_.lo, registrationVehicle_.hi,
                                  0, 0, 0, 1, 0, 1, 1, 0, 0, 0, 0x8DDD3E99};
        if (callScript_(0x0E8E47D1u, 0x3B079C, args, 14, nullptr, 0) != SHVI_OK)
            FinishRegistration("Game refused the personal vehicle swap.");
    }

    void UpdateSpeedo() {
        const Feature* on = Find("veh.speedo");
        if (!on || !on->on || !ctx_.inVehicle || !exists_("GET_ENTITY_SPEED")) { speedo_.clear(); return; }
        const float ms = A::GET_ENTITY_SPEED(ctx_.veh);
        const bool mph = Find("veh.speedounit") && Find("veh.speedounit")->i == 1;
        char b[32];
        std::snprintf(b, sizeof(b), "%.0f %s", ms * (mph ? 2.23694f : 3.6f), mph ? "mph" : "km/h");
        speedo_ = b;
    }
    void UpdateStatus() {
        if (!exists_("GET_ENTITY_COORDS")) return;
        Vec3 p = A::GET_ENTITY_COORDS(ctx_.Target(), true);
        float h = exists_("GET_ENTITY_HEADING") ? A::GET_ENTITY_HEADING(ctx_.Target()) : 0.0f;
        float s = exists_("GET_ENTITY_SPEED") ? A::GET_ENTITY_SPEED(ctx_.Target()) : 0.0f;
        char b[160];
        std::snprintf(b, sizeof(b), "X %.1f  Y %.1f  Z %.1f  H %.0f  %.0f km/h%s", p.x, p.y, p.z, h * kRadToDeg, s * 3.6f,
                      ctx_.inVehicle ? "  [vehicle]" : "");
        status_ = b;
    }

    void Register() {
        using C = Category;
        const Ref none{};

        // ============================================================ PLAYER
        // SET_ENTITY_INVINCIBLE alone let damage through on larp (2026-12-06). When the core's damage hook is there
        // (vi_combat_hooks.h, from FRO Trainer and KillianG's gta6-mod-sdk, MIT), every damage event aimed at the player
        // is dropped as well.
        Toggle(C::Player, "player.god", "Invincible", {"SET_ENTITY_INVINCIBLE"}, Hold::Interval,
               [this](Ctx& c, Feature& f) {
                   A::SET_ENTITY_INVINCIBLE(c.ped, f.on);
                   if (exists_("SET_ENTITY_CAN_BE_DAMAGED")) A::SET_ENTITY_CAN_BE_DAMAGED(c.ped, !f.on);  // was "Cannot be damaged"
                   if (exists_("VI_SET_PLAYER_DAMAGE_BLOCK")) {
                       const int r = shvi::invoke<int>(shvi::sdk::EngineHash("VI_SET_PLAYER_DAMAGE_BLOCK"), f.on);
                       if (f.on != damageBlockOn_) {
                           damageBlockOn_ = f.on;
                           char b[128];
                           const auto n = exists_("VI_GET_PLAYER_DAMAGE_BLOCK_COUNTS")
                                              ? shvi::invoke<std::uint64_t>(shvi::sdk::EngineHash("VI_GET_PLAYER_DAMAGE_BLOCK_COUNTS")) : 0;
                           std::snprintf(b, sizeof(b), "trainer: damage hook %s (returned %d), %u damage event(s) blocked so far",
                                         f.on ? "on" : "off", r, static_cast<unsigned>(n >> 32));
                           Log(b);
                       }
                   }
               });
        // The second story character's ped exists all the time, parked off-world (seen in game, run 23).
        // 2026-12-08: a save stuck as Lucia on a Jason mission (after a switch was saved): the game's own story switch.
        // VI_SWITCH_PLAYER_CHARACTER_ASYNC's arguments after the character are inferred; 0 / false is tried first.
        Action(C::Player, "player.storyswitch", "Switch to the other story character (Jason / Lucia)",
               {"VI_SWITCH_PLAYER_CHARACTER_ASYNC", "VI_GET_PLAYER_CHARACTER_HASH", "GET_PLAYER_INDEX"},
               [this](Ctx&, Feature&) {
                   const auto me = static_cast<std::uint32_t>(A::VI_GET_PLAYER_CHARACTER_HASH(A::GET_PLAYER_INDEX()));
                   if (me != 0x072B3FF4u && me != 0xD058819Fu) {
                       Notify("Go back to Jason or Lucia first (Appearance > Become someone > Back to my story character).");
                       return;
                   }
                   const std::uint32_t to = me == 0x072B3FF4u ? 0xD058819Fu : 0x072B3FF4u;
                   const auto r = A::VI_SWITCH_PLAYER_CHARACTER_ASYNC(to, false, false, false, 0, 0);
                   char b[160];
                   std::snprintf(b, sizeof(b), "trainer: story switch %08X -> %08X asked of the game (answer 0x%llX)", me, to,
                                 static_cast<unsigned long long>(r));
                   Log(b);
                   Notify(std::string("Switching to ") + (to == 0x072B3FF4u ? "Jason" : "Lucia") +
                          "... If nothing happens in 10 s, the game refused it here.");
               });
        // 2026-12-08: the game refused its own switch (answer 0): control goes into the second character's own ped,
        // Kerosene's way, without Become someone's bookkeeping (the first character stays where she stands).
        Action(C::Player, "player.storytake", "Take control of the second character (Jason / Lucia)",
               {"VI_GET_SECONDARY_PLAYER_PED", "_CHANGE_PLAYER_TO_PED", "GET_PLAYER_INDEX", "SET_ENTITY_COORDS_NO_OFFSET", "FREEZE_ENTITY_POSITION", "SET_ENTITY_COLLISION",
                "CLEAR_PED_TASKS_IMMEDIATELY", "GET_ENTITY_HEADING", "SET_ENTITY_HEADING", "VI_GET_PLAYER_CHARACTER_HASH"},
               [this](Ctx& c, Feature&) {
                   if (Valid(swap_.story)) { Notify("Go back to your own character first (Become someone)."); return; }
                   Ref o = A::VI_GET_SECONDARY_PLAYER_PED();
                   if (!Valid(o) || Same(o, c.ped)) { Notify("The game has no second character right now."); Log("trainer: story take-over: no second character ped"); return; }
                   takeTo_ = Ahead(c);
                   takeHeading_ = A::GET_ENTITY_HEADING(c.ped);
                   PlaceTake(o);
                   A::SET_ENTITY_VISIBLE(o, true);
                   take_ = o;
                   takeTries_ = 0;
                   takeAt_ = clock_() + 150;  // never in the same tick as placing: that closed the game once
                   Log("trainer: story take-over: second character brought here, switching shortly");
               });
        Action(C::Player, "player.bringsecond", "Bring the second character here", {"VI_GET_SECONDARY_PLAYER_PED", "SET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) {
                   Ref o = A::VI_GET_SECONDARY_PLAYER_PED();
                   if (!Valid(o) || (o.lo == c.ped.lo && o.hi == c.ped.hi)) { Log("trainer: no second character ped"); return; }
                   A::SET_ENTITY_COORDS(o, Ahead(c), false, false, false, false, -1.0f);
               });
        Action(C::Teleport, "teleport.tosecond", "Teleport to the second character", {"VI_GET_SECONDARY_PLAYER_PED", "GET_ENTITY_COORDS", "SET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) {
                   Ref o = A::VI_GET_SECONDARY_PLAYER_PED();
                   if (!Valid(o) || (o.lo == c.ped.lo && o.hi == c.ped.hi)) { Log("trainer: no second character ped"); return; }
                   Vec3 q = A::GET_ENTITY_COORDS(o, false);
                   if (q.z > 2000.0f) { Log("trainer: the second character is parked off-world; bring it here instead"); return; }
                   MoveTo(c, V(q.x + 1.0f, q.y, q.z));
               });
        Action(C::Player, "player.heal", "Heal", {"SET_ENTITY_HEALTH", "GET_ENTITY_MAX_HEALTH"}, [none](Ctx& c, Feature&) {
            A::SET_ENTITY_HEALTH(c.ped, A::GET_ENTITY_MAX_HEALTH(c.ped, false), none, false, false);
        });
        Toggle(C::Player, "player.autoheal", "Keep health full", {"SET_ENTITY_HEALTH", "GET_ENTITY_MAX_HEALTH", "GET_ENTITY_HEALTH"},
               Hold::Interval, [none](Ctx& c, Feature& f) {
                   if (!f.on) return;
                   int mx = A::GET_ENTITY_MAX_HEALTH(c.ped, false);
                   if (A::GET_ENTITY_HEALTH(c.ped) < mx) A::SET_ENTITY_HEALTH(c.ped, mx, none, false, false);
               });
        Action(C::Player, "player.vitals", "Heal (health, armour and the rest)", {"VI_SET_PED_VITAL", "VI_GET_PED_VITAL_MAX"},
               [](Ctx& c, Feature&) { RestoreVitals(c.ped); });
        Toggle(C::Player, "player.keepvitals", "Keep health and armour full", {"VI_SET_PED_VITAL", "VI_GET_PED_VITAL_MAX", "VI_GET_PED_VITAL"}, Hold::Interval,
               [](Ctx& c, Feature& f) {
                   if (!f.on) return;
                   for (int i = 0; i < kVitals; ++i) {
                       float mx = A::VI_GET_PED_VITAL_MAX(c.ped, i);
                       if (mx > 0.0f && A::VI_GET_PED_VITAL(c.ped, i) < mx) A::VI_SET_PED_VITAL(c.ped, mx, i);
                   }
               });
        Int(C::Player, "player.vitalindex", "Vital index", {}, 0, 0, kVitals - 1, 1, [](Ctx&, Feature&) {});
        Float(C::Player, "player.vitalvalue", "Set that vital (fraction of max)", {"VI_SET_PED_VITAL", "VI_GET_PED_VITAL_MAX"}, 1.0f, 0.0f, 1.0f, 0.1f,
              [this](Ctx& c, Feature& f) {
                  int i = Find("player.vitalindex")->i;
                  float mx = A::VI_GET_PED_VITAL_MAX(c.ped, i);
                  if (mx > 0.0f) A::VI_SET_PED_VITAL(c.ped, mx * f.f, i);
              });
        Int(C::Player, "player.maxhealth", "Max health", {"SET_PED_MAX_HEALTH", "SET_ENTITY_HEALTH"}, 200, 100, 10000, 100,
            [none](Ctx& c, Feature& f) {
                A::SET_PED_MAX_HEALTH(c.ped, f.i);
                A::SET_ENTITY_HEALTH(c.ped, f.i, none, false, false);
            });
        Float(C::Player, "player.regen", "Health recharge multiplier", {"SET_PLAYER_HEALTH_RECHARGE_MULTIPLIER", "GET_PLAYER_INDEX"},
              1.0f, 0.0f, 20.0f, 0.5f,
              [](Ctx&, Feature& f) { A::SET_PLAYER_HEALTH_RECHARGE_MULTIPLIER(A::GET_PLAYER_INDEX(), f.f); });
        // Money: the old in-place cash and bank writes ($20,000 cap, screen updated only after a purchase) were
        // replaced on 2026-12-09 by the Z-ROX money rows below, which go through the game's own transaction.

        // ============================================================ Z-ROX money, Skip, HUD, strength, fly
        // Ported from VIctoryTrainer 2.1.5 (Keel62155, GPL-3.0-or-later), itself from Z-ROX and its plus5 build by
        // KLVS and the Z-ROX contributors (GPL-3.0-or-later): extras.rs give_cash / fill_wallet, lab_money.rs, bank.rs,
        // skip.rs, more.rs (hide_hud, set_strength), lab_player.rs (fly). The game-side calls are shvi_core natives
        // (src/games/gta6/gta6_profile.cpp, namespace zrox). Cash goes through the game's own inventory transaction,
        // so the money on screen updates at once.
        ChoiceList(C::Player, "money.amount", "Give cash amount", {}, {"$1,000", "$10,000", "$100,000", "$1,000,000", "$10,000,000"},
                   [](Ctx&, Feature&) {})
            .i = 1;
        Action(C::Player, "money.give", "Give cash", {"VI_GIVE_ITEM", "VI_CASH"}, [this](Ctx&, Feature&) {
            const Feature* a = Find("money.amount");
            StartGive(kCashItem, kCashAmounts[a && a->i >= 0 && a->i < 5 ? a->i : 1], false);
        });
        Action(C::Player, "money.fill", "Fill the wallet", {"VI_GIVE_ITEM", "VI_CASH"}, [this](Ctx&, Feature&) {
            const std::int64_t wallet = CashNow(0);
            if (wallet < 0) {
                Notify("Cash on hand could not be read");
                return;
            }
            const std::int64_t add = FeatureOn("money.nolimit") ? kFillNoLimit : kWalletLimit - wallet;
            if (add <= 0) Notify("The wallet is full: " + Dollars(wallet) + " on hand is the game's limit (No wallet limit lifts it)");
            else StartGive(kCashItem, add, false);
        });
        Toggle(C::Player, "money.keepfull", "Keep wallet full", {"VI_GIVE_ITEM", "VI_CASH"}, Hold::Interval, [this](Ctx&, Feature& f) {
            if (!f.on || moneyOp_) return;
            const std::int64_t wallet = CashNow(0);
            if (wallet >= 0 && wallet < kWalletLimit) StartGive(kCashItem, kWalletLimit - wallet, true);
        });
        Toggle(C::Player, "money.nolimit", "No wallet limit (up to $99,999,999)", {"VI_WALLET_LIMIT"}, Hold::Interval, [this](Ctx&, Feature& f) {
            const int now = shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_WALLET_LIMIT"), f.on ? 1 : 0);
            if (f.on && now != 1) {
                f.on = false;
                Notify("The wallet limit wasn't found in the game's data: nothing changed");
            } else if (f.on && !walletLifted_) {
                Notify("No wallet limit: on (cash on hand up to $99,999,999)");
            } else if (!f.on && walletLifted_) {
                Notify("No wallet limit: off ($20,000 again)");
            }
            walletLifted_ = now == 1;
        });
        Action(C::Player, "money.show", "Show wallet and bank", {"VI_CASH"}, [this](Ctx&, Feature&) {
            const std::int64_t wallet = CashNow(0), bank = CashNow(1);
            if (wallet < 0 || bank < 0) {
                Notify("Cash could not be read: the player has no inventory right now");
                return;
            }
            Log("trainer: money: wallet " + std::to_string(wallet) + ", bank " + std::to_string(bank));
            Notify("Wallet " + Dollars(wallet) + ", bank " + Dollars(bank));
        });
        ChoiceList(C::Player, "money.bankstep", "Bank amount", {}, {"$100,000", "$1,000,000", "$100,000,000"}, [](Ctx&, Feature&) {})
            .i = 1;
        Action(C::Player, "money.bankadd", "Add to the bank", {"VI_SET_BANK", "VI_CASH"}, [this](Ctx&, Feature&) { StartBank(+1); });
        Action(C::Player, "money.banktake", "Take from the bank", {"VI_SET_BANK", "VI_CASH"}, [this](Ctx&, Feature&) { StartBank(-1); });
        Action(C::Weapons, "weapon.search", "Give weapons",
               {"VI_WEAPON_CATALOG", "VI_WEAPON_NAME", "VI_GIVE_WEAPON", "VI_DRAW_WEAPON"}, [this](Ctx&, Feature&) {
                   LoadWeaponCatalog();
                   LogWeaponCatalog();
               });
        Toggle(C::Weapons, "weapon.showhidden", "Show hidden weapons in that list", {"VI_WEAPON_CATALOG"}, Hold::None,
               [this](Ctx&, Feature&) { if (menu_) BuildWeaponSearch(*menu_); });
        Action(C::Player, "money.armour", "Give body armour", {"VI_GIVE_ITEM", "VI_ITEM_COUNT"},
               [this](Ctx&, Feature&) { StartGive(kBodyArmour, 1, false); });
        AddKerosene0101();
        AddPorts();
        AddPorts2();
        AddVehMods();

        Action(C::Misc, "skip.cutscene", "Skip cutscene", {"VI_SKIP_CUTSCENES", "VI_CUTSCENES_PLAYING"}, [this](Ctx&, Feature&) {
            const int n = shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_SKIP_CUTSCENES"));
            if (n > 0) {
                Notify(n == 1 ? std::string("Skipped the cutscene") : "Skipped " + std::to_string(n) + " cutscenes");
                return;
            }
            const int playing = shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_CUTSCENES_PLAYING"));
            Notify(playing > 0 ? "This cutscene cannot be skipped yet: the game allows it after a moment" : "No cutscene is playing");
        });
        Toggle(C::Misc, "skip.auto", "Auto-skip cutscenes", {"VI_SKIP_CUTSCENES"}, Hold::Interval, [this](Ctx&, Feature& f) {
            if (f.on && shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_SKIP_CUTSCENES")) > 0) Notify("Auto-skip: skipped a cutscene");
        });
        Toggle(C::Misc, "skip.opening", "Fast-forward the opening scenes (new game)", {"VI_FAST_OPENING"}, Hold::None, [this](Ctx&, Feature& f) {
            const int now = shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_FAST_OPENING"), f.on ? 1 : 0);
            Notify(now < 0 ? "Fast-forward opening: the game's switch could not be written"
                   : now ? "Fast-forward opening: on (the opening scenes play at 100 times speed)" : "Fast-forward opening: off");
        });
        Toggle(C::Misc, "misc.hidehud", "Hide HUD", {"VI_HIDE_HUD"}, Hold::Interval, [](Ctx&, Feature& f) {
            shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_HIDE_HUD"), f.on);
        });
        Toggle(C::Player, "player.strength", "Super strength (fast sprint, high jump)",
               {"VI_RUN_MULTIPLIER", "SET_ENTITY_VELOCITY", "GET_ENTITY_FORWARD_VECTOR", "GET_ENTITY_SPEED", "IS_ENTITY_IN_AIR",
                "GET_ENTITY_COORDS"},
               Hold::Frame, [this](Ctx& c, Feature& f) { ApplyStrength(c, f.on); })
            .tick = [this](Ctx& c, Feature&) { StepStrength(c); };
        Toggle(C::Player, "player.fly", "Fly (jetpack)",
               {"VI_PLAYER_TELEPORT", "SET_ENTITY_VELOCITY", "GET_ENTITY_COORDS", "GET_GAMEPLAY_CAM_ROT", "DOES_ENTITY_EXIST"},
               Hold::Frame, [this](Ctx& c, Feature& f) { ApplyFly(c, f.on); })
            .tick = [this](Ctx& c, Feature&) { StepFly(c); };
        // Super Jump (Kerosene 0.11.0, MIT; Gamen0ut's pull request #67): the game's own jump (Space, or the pad's jump
        // button) goes up to Jump height, keeping the run; no hurt and no ragdoll until a second after landing.
        // Prone, worldsmith by worldsmithh (GPL-3.0-or-later; Zyder99's worldsmith-prone-firing, core/src/prone.rs):
        // the game's own lie-down, crawl and get-up, asked with its stance call. F3 or the row below.
        {
            static const std::vector<const char*> kProneNeeds{"_0xD1E1C64DF6DEA04F", "_GET_PED_COMPONENT_2C_VALUE_14", "IS_PED_ON_FOOT",
                                                              "IS_PED_DEAD_OR_DYING", "IS_PED_RAGDOLL", "IS_PED_SWIMMING", "IS_PED_FALLING"};
            Toggle(C::Player, "player.prone", "Prone key (F3: lie down / get up)", kProneNeeds, Hold::None, [this](Ctx&, Feature& f) {
                if (!f.on && prone_.phase != PronePhase::Up) proneWant_ = false;  // gets up
                Notify(f.on ? "Prone: F3 lies down and gets up" : "Prone key: off");
            });
            Action(C::Player, "player.pronenow", "Lie down / get up", kProneNeeds, [this](Ctx&, Feature&) { ProneFlip(); });
        }
        // Stash: Kerosene's wallet (src/wallet.cpp, MIT), as LARP Trainer (Yoshi-233, GPL-3.0) sets it. vi_wallet.h.
        ChoiceList(C::Player, "money.stashamount", "Stash amount", {},
                   {"$1,000", "$10,000", "$100,000", "$1,000,000", "$10,000,000", "$100,000,000"}, [](Ctx&, Feature&) {})
            .i = 2;
        Action(C::Player, "money.stashset", "Set the stash to that amount", {"VI_MONEY_BUCKET_SET", "VI_MONEY_BALANCE"}, [this](Ctx&, Feature&) {
            static constexpr std::int64_t kAmounts[] = {1000, 10000, 100000, 1000000, 10000000, 100000000};
            const std::int64_t want = kAmounts[std::clamp(Find("money.stashamount")->i, 0, 5)];
            const std::int32_t r = shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_MONEY_BUCKET_SET"), 2, want);
            static const char* const kWhy[] = {"", "not available on this game build", "no player character right now",
                                               "the inventory isn't ready yet", "you have no stash yet: the game makes it in the story",
                                               "that amount can't be applied", "already full", "the game code faulted; off until you restart"};
            if (r == 0) {
                const std::int64_t now = shvi::invoke<std::int64_t>(shvi::sdk::EngineHash("VI_MONEY_BALANCE"), 2);
                Notify("Stash: " + Dollars(now >= 0 ? now : want));
            } else {
                Notify(std::string("Stash not changed: ") + (r > 0 && r < 8 ? kWhy[r] : "the game refused"));
            }
        });
        Action(C::Player, "money.balances", "Show wallet, bank and stash", {"VI_MONEY_BALANCE"}, [this](Ctx&, Feature&) {
            std::int64_t v[4];
            for (int i = 0; i < 4; ++i) v[i] = shvi::invoke<std::int64_t>(shvi::sdk::EngineHash("VI_MONEY_BALANCE"), i);
            if (v[0] < 0) { Notify("Balances can't be read right now"); return; }
            Notify("Wallet " + Dollars(v[0]) + ", bank " + Dollars(v[1]) + ", stash " + Dollars(v[2]) + ", total " + Dollars(v[3]));
        });
        // Animal controls (Kerosene 0.10.1 src/animals.cpp, ACDevkit and contributors, MIT): once you became an animal.
        {
            static const std::vector<const char*> kAnimalNeeds{
                "GET_IS_ANIMAL", "TASK_COMBAT_ANIMAL_CHARGE_PED", "TASK_BARK", "TASK_COMBAT_ANIMAL_WARN", "TASK_FLY_TO_COORD", "TASK_JUMP",
                "PLAY_PAIN", "APPLY_DAMAGE_TO_PED", "APPLY_FORCE_TO_ENTITY", "SET_ENTITY_VELOCITY", "GET_ENTITY_SPEED_VECTOR", "IS_ENTITY_IN_AIR",
                "IS_PED_SWIMMING", "SET_BLOCKING_OF_NON_TEMPORARY_EVENTS", "CLEAR_PED_TASKS", "CLEAR_PED_TASKS_IMMEDIATELY",
                "GET_GAMEPLAY_CAM_ROT", "IS_PED_JUMPING", "IS_PED_RAGDOLL", "IS_ENTITY_IN_WATER", "SET_ENTITY_HEADING", "GET_ENTITY_HEADING",
                "IS_PED_DEAD_OR_DYING", "GET_ENTITY_COORDS", "DOES_ENTITY_EXIST"};
            Toggle(C::Npcs, "anim.controls", "Animal controls", kAnimalNeeds, Hold::Frame, [this](Ctx& c, Feature& f) {
                if (!f.on) { AnimalOff(c); Notify("Animal controls: off"); return; }
                animAttack_ = animJump_ = animCall_ = animLand_ = animPadB_ = false;  // no press from before
                Notify("Animal controls: on. Become an animal: R / pad B attack, Space / pad A jump (birds fly), E / pad X call");
            }).tick = [this](Ctx& c, Feature&) { StepAnimal(c); };
            auto animalAct = [this](const char* id, const char* label, int what) {
                Action(C::Npcs, id, label, kAnimalNeeds, [this, what](Ctx& c, Feature&) {
                    AnimalLook(c.ped);
                    if (!an_.animal) { Notify("Become an animal first"); return; }
                    if (!FeatureOn("anim.controls")) Set("anim.controls", true);
                    if (what == 0) AnAttack(c);
                    else if (what == 1) AnJump(c);
                    else if (what == 2) AnCall(c);
                    else AnTakeOff(c);
                });
            };
            animalAct("anim.attack", "Animal: attack the one in front (R)", 0);
            animalAct("anim.jump", "Animal: jump (Space)", 1);
            animalAct("anim.call", "Animal: bark, growl or cry (E)", 2);
            animalAct("anim.fly", "Bird: take off / land", 3);
        }
        Toggle(C::Player, "player.superjump", "Super jump",
               {"IS_PED_JUMPING", "IS_PED_ON_FOOT", "IS_ENTITY_IN_AIR", "IS_PED_FALLING", "SET_ENTITY_VELOCITY",
                "APPLY_FORCE_TO_ENTITY", "GET_ENTITY_SPEED_VECTOR", "GET_ENTITY_COORDS", "GET_ENTITY_FORWARD_VECTOR",
                "SET_ENTITY_INVINCIBLE", "SET_PED_CAN_RAGDOLL", "CLEAR_PED_TASKS_IMMEDIATELY"},
               Hold::Frame, [this](Ctx&, Feature& f) {
                   if (!f.on) SuperJumpEnd();
                   Notify(f.on ? "Super jump: on (jump as usual: up to " + std::to_string(Find("player.jumpheight")->i) + " m)"
                               : "Super jump: off");
               })
            .tick = [this](Ctx& c, Feature&) { StepSuperJump(c); };
        Int(C::Player, "player.jumpheight", "Super jump height (m)", {}, 10, 2, 50, 1, [](Ctx&, Feature&) {});
        Toggle(C::Player, "player.jumpforward", "Super jump forward (45 degrees)", {}, Hold::None, [](Ctx&, Feature&) {});
        // Grip (Kerosene 0.11.0, MIT; Gamen0ut's pull request #71): a downforce on the car you drive, 1x (stock) to 5x.
        {
            Feature& g = Float(C::Tuning, "veh.grip", "Grip (downforce)", {"APPLY_FORCE_TO_ENTITY_CENTER_OF_MASS", "GET_ENTITY_SPEED",
                               "IS_ENTITY_IN_AIR", "GET_ENTITY_UPRIGHT_VALUE", "IS_ENTITY_IN_WATER", "GET_PED_IN_VEHICLE_SEAT"},
                               1.0f, 1.0f, 5.0f, 0.5f, [this](Ctx&, Feature& f) {
                                   Notify(f.f <= 1.01f ? "Grip: stock" : "Grip: " + std::to_string(static_cast<int>(f.f * 10.0f + 0.5f) / 10) + "." +
                                          std::to_string(static_cast<int>(f.f * 10.0f + 0.5f) % 10) + "x");
                               });
            g.tick = [this](Ctx& c, Feature& f) { StepGrip(c, f.f); };
        }
        // Reveal Map (Kerosene 0.10.1, Kyuhl #48): the game's one fog map. Can't be undone, so it asks for a second press.
        Action(C::World, "world.revealmap", "Reveal the whole map (press twice)", {"SET_MINIMAP_FOW_REVEAL_COORDINATE"},
               [this](Ctx&, Feature&) {
                   if (reveal_.active) { Notify("Already revealing the map: give it a few seconds"); return; }
                   const std::uint32_t now = clock_();
                   if (!reveal_.askedAt || now - reveal_.askedAt > 4000) {
                       reveal_.askedAt = now;
                       Notify("Press Reveal again to clear the fog from the whole map. It can't be undone");
                       return;
                   }
                   reveal_ = RevealState{};
                   reveal_.active = true;
                   reveal_.started = now;
                   Notify("Revealing the map...");
                   Log("trainer: map reveal started, fog map 0x36548962");
               });
        Action(C::Player, "player.clearwanted", "Clear wanted level", {"CLEAR_PLAYER_WANTED_LEVEL"},
               [](Ctx& c, Feature&) { A::CLEAR_PLAYER_WANTED_LEVEL(c.ped); });
        Toggle(C::Player, "player.neverwanted", "Never wanted", {"CLEAR_PLAYER_WANTED_LEVEL", "SET_MAX_WANTED_LEVEL", "GET_PLAYER_WANTED_LEVEL"},
               Hold::Interval, [](Ctx& c, Feature& f) {
                   if (f.on) {
                       A::SET_MAX_WANTED_LEVEL(0);
                       if (A::GET_PLAYER_WANTED_LEVEL(c.ped) > 0) A::CLEAR_PLAYER_WANTED_LEVEL(c.ped);
                   } else {
                       A::SET_MAX_WANTED_LEVEL(5);  // the command clamps at 6; 5 is the stock story maximum
                   }
               });
        Int(C::Player, "player.setwanted", "Set wanted level", {"VI_RAISE_PLAYER_WANTED_LEVEL", "CLEAR_PLAYER_WANTED_LEVEL"}, 0, 0, 5, 1,
            [](Ctx& c, Feature& f) {
                // the raise native never lowers, so clear first
                A::CLEAR_PLAYER_WANTED_LEVEL(c.ped);
                if (f.i > 0) A::VI_RAISE_PLAYER_WANTED_LEVEL(c.ped, f.i);
            });
        Int(C::Player, "player.maxwanted", "Max wanted level", {"SET_MAX_WANTED_LEVEL"}, 5, 0, 6, 1,
            [](Ctx&, Feature& f) { A::SET_MAX_WANTED_LEVEL(f.i); });
        Toggle(C::Player, "player.wantedoff", "Disable wanted system", {"_SET_DISABLE_PLAYER_WANTED_LEVEL"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::_SET_DISABLE_PLAYER_WANTED_LEVEL(c.ped, f.on); });
        Toggle(C::Player, "player.ignored", "Everyone ignores player", {"SET_EVERYONE_IGNORE_PLAYER"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_EVERYONE_IGNORE_PLAYER(c.ped, f.on); });
        Toggle(C::Player, "player.policeignore", "Police ignore player", {"SET_POLICE_IGNORE_PLAYER"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_POLICE_IGNORE_PLAYER(c.ped, f.on); });
        Toggle(C::Player, "player.invisible", "Invisible", {"SET_ENTITY_VISIBLE"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_ENTITY_VISIBLE(c.ped, !f.on); });
        // Ghost mode: invisible, ignored by everyone and by the police, no wanted level, in one switch.
        Toggle(C::Player, "player.ghost", "Ghost mode", {"SET_ENTITY_VISIBLE", "SET_EVERYONE_IGNORE_PLAYER", "SET_POLICE_IGNORE_PLAYER",
                                                          "_SET_DISABLE_PLAYER_WANTED_LEVEL"},
               Hold::Interval, [](Ctx& c, Feature& f) {
                   A::SET_ENTITY_VISIBLE(c.ped, !f.on);
                   A::SET_EVERYONE_IGNORE_PLAYER(c.ped, f.on);
                   A::SET_POLICE_IGNORE_PLAYER(c.ped, f.on);
                   A::_SET_DISABLE_PLAYER_WANTED_LEVEL(c.ped, f.on);
               });
        Int(C::Player, "player.alpha", "Opacity", {"SET_ENTITY_ALPHA"}, 255, 0, 255, 15,
            [](Ctx& c, Feature& f) { A::SET_ENTITY_ALPHA(c.ped, f.i, false); });
        // Kerosene 0.10 (MIT, ACDevkit): SET_PED_CAN_RAGDOLL alone let explosions knock you down; held every frame with
        // the player's bumps and every ragdoll blocking flag but "dead ped" (GTA V's eRagdollBlockingFlags), and a stuck
        // high-fall stood up on landing. The ped left behind by a character switch gets its ragdoll back.
        { Feature& f = Toggle(C::Player, "player.noragdoll", "No ragdoll", {"SET_PED_CAN_RAGDOLL"}, Hold::Frame,
                              [this](Ctx& c, Feature& f) { if (!f.on) LetRagdoll(c.ped); });
          f.tick = [this](Ctx& c, Feature&) { HoldUp(c); }; }
        Toggle(C::Player, "player.nodamage", "Cannot be damaged", {"SET_ENTITY_CAN_BE_DAMAGED"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_ENTITY_CAN_BE_DAMAGED(c.ped, !f.on); });
        Toggle(C::Player, "player.proofs", "All damage proofs", {"SET_ENTITY_PROOFS"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_ENTITY_PROOFS(c.ped, f.on ? 0x7FFFFFFF : 0, f.on); })
            .guess = true;  // VI takes a bit set here (GTA V took eight bools); which bit is which is not known
        Toggle(C::Player, "player.stamina", "Infinite stamina", {"_RESTORE_PED_STAMINA", "_GET_PED_MAX_STAMINA"}, Hold::Interval,
               [](Ctx& c, Feature& f) {
                   if (f.on) A::_RESTORE_PED_STAMINA(c.ped, A::_GET_PED_MAX_STAMINA(c.ped));
               });
        // Kerosene 0.10's Run Speed (MIT, ACDevkit): the move rate only goes so far, so on the ground you are pushed the
        // way you move until you reach walk / run / sprint speed times this; a jump keeps your speed and never adds to it.
        { Feature& f = Float(C::Player, "player.runspeed", "Run speed", {"APPLY_FORCE_TO_ENTITY", "SET_PED_MOVE_RATE_OVERRIDE", "IS_PED_SPRINTING"},
                             1.0f, 1.0f, 5.0f, 0.25f, [this](Ctx& c, Feature& f) {
                                 if (f.f <= 1.001f) { A::SET_PED_MOVE_RATE_OVERRIDE(c.ped, 1.0f); boost_ = Boost{}; }
                             });
          f.tick = [this](Ctx& c, Feature& f) { if (f.f > 1.001f) RunBoost(c, f.f); }; }
        Float(C::Player, "player.moverate", "Move rate", {"SET_PED_MOVE_RATE_OVERRIDE"}, 1.0f, 0.2f, 5.0f, 0.1f,
              [](Ctx& c, Feature& f) { A::SET_PED_MOVE_RATE_OVERRIDE(c.ped, f.f); });
        Toggle(C::Player, "player.fastrun", "Hold move rate", {"SET_PED_MOVE_RATE_OVERRIDE"}, Hold::Frame,
               [this](Ctx& c, Feature& f) {
                   Feature* r = Find("player.moverate");
                   if (f.on && r) A::SET_PED_MOVE_RATE_OVERRIDE(c.ped, r->f);
               });
        Toggle(C::Player, "player.freeze", "Freeze position", {"FREEZE_ENTITY_POSITION"}, Hold::None,
               [](Ctx& c, Feature& f) { A::FREEZE_ENTITY_POSITION(c.ped, f.on); });
        Toggle(C::Player, "player.nogravity", "No gravity", {"SET_PED_GRAVITY"}, Hold::Interval,
               [this](Ctx& c, Feature& f) {
                   A::SET_PED_GRAVITY(c.ped, !f.on);
                   if (exists_("SET_ENTITY_HAS_GRAVITY")) A::SET_ENTITY_HAS_GRAVITY(c.ped, !f.on);  // was "No gravity (entity)"
               });
        Toggle(C::Player, "player.nocollision", "No collision", {"SET_ENTITY_COLLISION"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_ENTITY_COLLISION(c.ped, !f.on, false, false); })
            .checked = "2026-11-26: GET_ENTITY_COLLISION_DISABLED read 1 on, 0 off";  // VI added a second bool; both are set alike here
        Action(C::Player, "player.clean", "Clean blood and water", {"CLEAR_PED_BLOOD_DAMAGE", "CLEAR_PED_WETNESS"},
               [](Ctx& c, Feature&) {
                   A::CLEAR_PED_BLOOD_DAMAGE(c.ped);
                   A::CLEAR_PED_WETNESS(c.ped);
               });
        // Risky on the player while a script is driving it: in the game's first scene this killed the game in
        // 3 of 7 uses (runs 35, 36 and 45; a fatal write on an engine thread at image+0x2215C35), with either
        // value of the last flag. It is also what frees the ped from the scripted action there. Experimental.
        Action(C::Player, "player.stoptasks", "Stop current action (can crash in scripted scenes)", {"CLEAR_PED_TASKS_IMMEDIATELY"},
               [](Ctx& c, Feature&) { A::CLEAR_PED_TASKS_IMMEDIATELY(c.ped, false, false); }).guess = true;
        Action(C::Player, "player.suicide", "Suicide", {"SET_ENTITY_HEALTH"},
               [none](Ctx& c, Feature&) { A::SET_ENTITY_HEALTH(c.ped, 0, none, false, false); });

        // ScriptHook VI (2026-12-06): velocity did nothing; the ped is raised frame by frame (2.95 m to 10.64 m).
        Action(C::Player, "player.launch", "Launch upwards (on foot; the fall can hurt)", {"SET_ENTITY_COORDS", "GET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) {
                   if (c.inVehicle) return;
                   launchSpeed_ = 12.0f;
                   launchLastMs_ = c.nowMs;
                   launchZ_ = A::GET_ENTITY_COORDS(c.ped, true).z - 1.0f;  // the feet
               });
        Toggle(C::Player, "player.entitygravity", "No gravity (entity)", {"SET_ENTITY_HAS_GRAVITY"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_ENTITY_HAS_GRAVITY(c.ped, !f.on); });
        Int(C::Player, "player.accuracy", "Accuracy", {"SET_PED_ACCURACY"}, 100, 0, 100, 10,
            [](Ctx& c, Feature& f) { A::SET_PED_ACCURACY(c.ped, f.i); });
        Float(C::Player, "player.sweat", "Sweat", {"SET_PED_SWEAT"}, 0.0f, 0.0f, 100.0f, 10.0f,
              [](Ctx& c, Feature& f) { A::SET_PED_SWEAT(c.ped, f.f); });
        // Leonida-style extras (2026-12-06): named natives of this build, not yet confirmed in the game.
        // Wetness dries at once unless SET_PED_WETNESS_ENABLED_THIS_FRAME is called every frame (the height alone did
        // nothing visible, run 2026-12-06). Off clears it.
        {
            Feature& wet = Toggle(C::Player, "player.wet", "Wet clothes", {"SET_PED_WETNESS_ENABLED_THIS_FRAME", "SET_PED_WETNESS_HEIGHT", "CLEAR_PED_WETNESS"},
                                  Hold::Frame, [](Ctx& c, Feature& f) { if (!f.on) A::CLEAR_PED_WETNESS(c.ped); });
            wet.tick = [](Ctx& c, Feature&) {
                A::SET_PED_WETNESS_ENABLED_THIS_FRAME(c.ped);
                A::SET_PED_WETNESS_HEIGHT(c.ped, 2.0f);
            };
            wet.guess = true;
        }
        Toggle(C::Player, "player.drunk", "Drunk", {"_SET_PED_DRUNKNESS"}, Hold::None,
               [](Ctx& c, Feature& f) { A::_SET_PED_DRUNKNESS(c.ped, f.on, f.on ? 1.0f : 0.0f); })
            .guess = true;
        Action(C::Player, "player.extinguish", "Put out fire on player", {"STOP_ENTITY_FIRE"},
               [](Ctx& c, Feature&) { A::STOP_ENTITY_FIRE(c.ped, false, true); });
        Toggle(C::Player, "player.onlyplayerdamage", "Only damaged by player", {"SET_ENTITY_ONLY_DAMAGED_BY_PLAYER"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_ENTITY_ONLY_DAMAGED_BY_PLAYER(c.ped, f.on); });

        // Any person's look: the nearest human NPC, or one saved from people met earlier. Same appearance-only
        // swap as below; "Back to my own look" undoes any of them.
        Action(C::Appearance, "player.looknear", "Look like the nearest person",
               {"GET_ENTITY_MODEL", "GET_ENTITY_COORDS", "IS_PED_HUMAN", "SET_PLAYER_MODEL", "GET_PLAYER_INDEX", "REQUEST_MODEL",
                "HAS_MODEL_LOADED", "IS_MODEL_VALID", "SET_MODEL_AS_NO_LONGER_NEEDED"},
               [this](Ctx& c, Feature&) {
                   const ModelKey mine = ModelOf(c.ped);
                   for (Ref p : Nearby(c, SHVI_ENTITY_PED, 30.0f, true)) {
                       if (!A::IS_PED_HUMAN(p)) continue;
                       const ModelKey key = ModelOf(p);
                       if (!key || key == mine) continue;
                       WearModel(c, key);
                       return;
                   }
                   Log("trainer: nobody with another look within 30 m");
               }).guess = true;
        Action(C::Appearance, "player.lookcollect", "Save looks of people around me", {"GET_ENTITY_MODEL", "GET_ENTITY_COORDS", "IS_PED_HUMAN"},
               [this](Ctx& c, Feature&) { CollectLooks(c); });
        ChoiceList(C::Appearance, "player.looks", "Saved look (shvi\\trainer_looks.txt)", {}, {"(walk near people, then save)"}, [](Ctx&, Feature&) {});
        Action(C::Appearance, "player.lookwear", "Wear the saved look",
               {"SET_PLAYER_MODEL", "GET_PLAYER_INDEX", "REQUEST_MODEL", "HAS_MODEL_LOADED", "IS_MODEL_VALID", "SET_MODEL_AS_NO_LONGER_NEEDED"},
               [this](Ctx& c, Feature&) {
                   Feature* m = Find("player.looks");
                   if (looks_.empty() || m->i < 0 || m->i >= static_cast<int>(looks_.size())) { Log("trainer: no saved look"); return; }
                   WearModel(c, looks_[static_cast<std::size_t>(m->i)]);
               }).guess = true;
        // Appearance only: the other story character's model on the player. The game still treats you as the
        // character you are (story, money, phone, weapons); this is not a character switch. The model is read
        // from the second character's own ped (parked off-world, run 23), so nothing assumes which of the two
        // player_story000_0x models is Jason's or Lucia's. Your own model is kept to put back.
        Action(C::Appearance, "player.lookother", "Look like the other character",
               {"VI_GET_SECONDARY_PLAYER_PED", "GET_ENTITY_MODEL", "SET_PLAYER_MODEL", "GET_PLAYER_INDEX", "REQUEST_MODEL",
                "HAS_MODEL_LOADED", "IS_MODEL_VALID", "SET_MODEL_AS_NO_LONGER_NEEDED"},
               [this](Ctx& c, Feature&) {
                   Ref o = A::VI_GET_SECONDARY_PLAYER_PED();
                   if (!Valid(o) || (o.lo == c.ped.lo && o.hi == c.ped.hi)) { Log("trainer: no second character ped"); return; }
                   const ModelKey other = ModelOf(o), mine = ModelOf(c.ped);
                   if (!other) { Log("trainer: the second character has no model"); return; }
                   if (other == mine) { Log("trainer: you already look like the other character"); return; }
                   WearModel(c, other);
               }).guess = true;
        // Become someone else: the engine's own player switch on a person standing near you (core sentinel
        // 0xFFFFFF04, opted in with SHVI_EXPERIMENTAL_BECOME=1). You control that person; your character stays
        // where it was, handed to the game's AI, and "Go back to my character" switches back while it exists.
        Feature& become = Action(C::Appearance, "player.become", "Become the nearest person", {"GET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) {
                   for (Ref p : Nearby(c, SHVI_ENTITY_PED, 30.0f, true)) {
                       if (Same(p, c.ped)) continue;
                       if (!Valid(home_)) home_ = c.ped;
                       Become(p);
                       return;
                   }
                   Notify("Nobody within 30 m");
               });
        become.guess = true;
        become.scriptCall = true;
        // Animations (see PlayAnim): the list itself is built as pages in BuildMenu under "anim.list".
        static const std::vector<const char*> kAnimNeeds{"TASK_START_SCENARIO_IN_PLACE_HASH", "TASK_START_SCENARIO_AT_POSITION", "CLEAR_PED_TASKS",
                                                         "GET_ENTITY_COORDS", "GET_ENTITY_HEADING", "IS_PED_HUMAN", "IS_PED_DEAD_OR_DYING"};
        ChoiceList(C::Animations, "anim.target", "Play on", {}, {"Me", "Nearest person", "Everyone nearby"}, [](Ctx&, Feature&) {});
        ChoiceList(C::Animations, "anim.method", "Method", {}, {"In place", "At their position"}, [](Ctx&, Feature&) {});
        { Feature& e = Toggle(C::Animations, "anim.enter", "Play the intro (sit down, light up...)", {}, Hold::None, [](Ctx&, Feature&) {});
          e.on = true; }
        Action(C::Animations, "anim.list", "Animations", kAnimNeeds, [](Ctx&, Feature&) {});
        Action(C::Animations, "anim.stop", "Stop animation", kAnimNeeds, [this](Ctx&, Feature&) { StopAnim(); });
        Action(C::Animations, "anim.replay", "Replay the last animation", kAnimNeeds, [this](Ctx&, Feature&) {
            if (!animLast_) { Notify("Nothing played yet."); return; }
            PlayAnim(animLast_, animLastName_);
        });
        Action(C::Animations, "anim.random", "Random animation", kAnimNeeds, [this](Ctx&, Feature&) {
            int i = 0;
            for (int tries = 0; tries < 50; ++tries) {
                i = static_cast<int>((ctx_.nowMs * 2654435761u + static_cast<std::uint32_t>(tries) * 40503u) % anims::kCount);
                if (std::string(anims::kGroups[anims::kAnims[i].group]) != "Animals") break;
            }
            PlayAnim(anims::kAnims[i].hash, anims::kAnims[i].name);
            Notify(anims::kAnims[i].name);
        });
        // Kerosene's way (see BecomeModel): any person or animal, or the nearest person; Beta test page.
        static const std::vector<const char*> kSwapNeeds{"GET_PLAYER_INDEX", "SET_ENTITY_VISIBLE", "SET_ENTITY_COLLISION",
                                                         "FREEZE_ENTITY_POSITION", "SET_ENTITY_INVINCIBLE", "SET_ENTITY_AS_MISSION_ENTITY",
                                                         "IS_ENTITY_DEAD", "IS_ENTITY_VISIBLE", "SET_ENTITY_COORDS", "SET_ENTITY_HEADING"};
        { Feature& f1 = Action(C::Appearance, "player.becomeas", "Become someone (any person or animal)", kSwapNeeds, [](Ctx&, Feature&) {});
          f1.scriptCall = true; }
        Action(C::Appearance, "player.becomenear", "Become the nearest person", kSwapNeeds, [this](Ctx&, Feature&) { BecomeNearest(); });
        Action(C::Appearance, "player.becomestory", "Back to my story character", kSwapNeeds, [this](Ctx&, Feature&) { BackToStory(); });
        Feature& back = Action(C::Appearance, "player.becomeback", "Go back to my character", {},
               [this](Ctx& c, Feature&) {
                   if (!Valid(home_) || Same(home_, c.ped)) { Notify("You are already your own character"); return; }
                   if (Become(home_)) home_ = {};
               });
        back.guess = true;
        back.scriptCall = true;
        // ---- outfits (see Outfit above)
        static const std::vector<const char*> kOutfitGet{"_GET_PERSCHAR_OUTFIT", "VI_GET_PLAYER_CHARACTER_HASH", "GET_PLAYER_INDEX"};
        Feature& oRead = Action(C::Appearance, "player.outfitread", "Show my current outfit", kOutfitGet, [this](Ctx&, Feature&) {
            const std::uint32_t me = MyCharacter();
            const std::uint32_t o = static_cast<std::uint32_t>(A::_GET_PERSCHAR_OUTFIT(me));
            // The game names an outfit only when a mission dressed the character (0 otherwise, 2026-12-10 report of
            // "0x00000000"): then the outfit last put on from the menu is named, or the clothes are the character's own.
            const std::uint32_t worn = o ? o : (Same(wornOutfitPed_, ctx_.ped) ? wornOutfit_ : 0u);
            const char* name = nullptr;
            for (const MenyooOutfit& m : kMenyooOutfits)
                if (m.hash == worn) { name = m.name; break; }
            char b[192];
            if (name) std::snprintf(b, sizeof(b), "%s is wearing %s (0x%08X)", CharacterName(me), name, worn);
            else if (worn) std::snprintf(b, sizeof(b), "%s is wearing outfit 0x%08X", CharacterName(me), worn);
            else std::snprintf(b, sizeof(b), "%s is wearing their own clothes, not one of the game's outfits (Save my current outfit keeps them)",
                               CharacterName(me));
            Notify(b);
        });
        // The clothes you have on, read from your wardrobe (the game's outfit hash is 0 unless a mission dressed you).
        Feature& oSave = Action(C::Appearance, "player.outfitsave", "Save my current outfit",
                                {"_INVENTORY_GET_INVENTORY_ID_FROM_PED", "INVENTORY_GET_GUID_FROM_ITEMID", "INVENTORY_GET_INVENTORY_ITEM",
                                 "_INVENTORY_GET_INVENTORY_ITEM_CHILD", "VI_GET_PLAYER_CHARACTER_HASH", "GET_PLAYER_INDEX"},
                                [this](Ctx&, Feature&) { SaveWornOutfit(); });
        Feature& oScan = Action(C::Appearance, "player.outfitscan", "Collect outfits of story characters", kOutfitGet, [this](Ctx&, Feature&) {
            LoadOutfits();
            int added = 0;
            for (const auto& ch : kCharacters) {
                if (!ch.hash) continue;
                const std::uint32_t o = static_cast<std::uint32_t>(A::_GET_PERSCHAR_OUTFIT(ch.hash));
                added += AddOutfit(o, std::string(CharacterName(ch.hash)) + "'s outfit") ? 1 : 0;
            }
            RefreshOutfitChoice();
            char b[96];
            std::snprintf(b, sizeof(b), "%d new outfit(s), %zu saved", added, outfits_.size());
            Notify(b);
        });
        Feature& oList = ChoiceList(C::Appearance, "player.outfits", "Outfit", {}, {"(save or collect outfits first)"}, [this](Ctx&, Feature&) {
            LoadOutfits();
        });
        Feature& oWear = Action(C::Appearance, "player.outfitwear", "Wear that outfit",
                                {"_SET_PERSCHAR_OUTFIT", "_GET_PERSCHAR_OUTFIT", "VI_GET_PLAYER_CHARACTER_HASH", "GET_PLAYER_INDEX"},
                                [this](Ctx&, Feature&) {
            LoadOutfits();
            const int i = Find("player.outfits")->i;
            if (outfits_.empty() || i < 0 || i >= static_cast<int>(outfits_.size())) { Notify("Save or collect an outfit first"); return; }
            if (!outfits_[static_cast<std::size_t>(i)].items.empty()) { WearWornOutfit(outfits_[static_cast<std::size_t>(i)]); return; }
            const std::uint32_t me = MyCharacter(), want = outfits_[static_cast<std::size_t>(i)].hash;
            A::_SET_PERSCHAR_OUTFIT(me, want);
            const std::uint32_t now = static_cast<std::uint32_t>(A::_GET_PERSCHAR_OUTFIT(me));
            char b[160];
            std::snprintf(b, sizeof(b), now == want ? "Outfit 0x%08X set (if your clothes did not change, tell us)"
                                                    : "Asked for outfit 0x%08X; the game still reports 0x%08X", want, now);
            Notify(b);
        });
        // On the Appearance page together (not split onto Experimental): each one reports what the game answered.
        for (Feature* f : {&oRead, &oSave, &oScan, &oList, &oWear}) f->checked = "reports what the game answered (outfits, 2026-12-04)";

        Action(C::Appearance, "player.lookown", "Back to my own look",
               {"SET_PLAYER_MODEL", "GET_PLAYER_INDEX", "REQUEST_MODEL", "HAS_MODEL_LOADED", "IS_MODEL_VALID", "SET_MODEL_AS_NO_LONGER_NEEDED"},
               [this](Ctx& c, Feature&) {
                   if (!ownModel_) { Log("trainer: your look was not changed by the trainer"); return; }
                   if (WearModel(c, ownModel_)) ownModel_ = 0;
               }).guess = true;

        Toggle(C::Player, "player.breath", "Unlimited breath underwater", {"SET_PED_MAX_TIME_UNDERWATER", "SET_PED_MAX_TIME_IN_WATER"}, Hold::Interval,
               [](Ctx& c, Feature& f) {
                   // seconds; scripts pass values of this order to lift the limit. Off restores a short default.
                   A::SET_PED_MAX_TIME_UNDERWATER(c.ped, f.on ? 100000.0f : 30.0f);
                   A::SET_PED_MAX_TIME_IN_WATER(c.ped, f.on ? 100000.0f : 30.0f);
               }).guess = true;  // the stock limits are not known, so "off" is an assumed 30 s
        Action(C::Player, "player.jump", "Jump", {"TASK_JUMP"}, [](Ctx& c, Feature&) { A::TASK_JUMP(c.ped, true); });
        Action(C::Player, "player.ability", "Activate special ability", {"_SPECIAL_ABILITY_SET_ACTIVATE"},
               [](Ctx& c, Feature&) { A::_SPECIAL_ABILITY_SET_ACTIVATE(c.ped, 0); });
        // The ability meter (types 0 and 1 are the only ones scripts use). Names read from the code, not yet
        // confirmed in game: experimental through their confidence.
        Action(C::Player, "player.abilitycharge", "Charge special ability", {"VI_CHARGE_SPECIAL_ABILITY"}, [](Ctx& c, Feature&) {
            A::VI_CHARGE_SPECIAL_ABILITY(c.ped, 0, 1.0f, true, false);  // false changed nothing; true filled it (ScriptHook VI, 2026-12-06)
            A::VI_CHARGE_SPECIAL_ABILITY(c.ped, 1, 1.0f, true, false);
        });
        // The amount getter is not a 0..1 fraction (read 10.0 in game), so this charges on every interval.
        Toggle(C::Player, "player.abilityfull", "Keep special ability charged", {"VI_CHARGE_SPECIAL_ABILITY"}, Hold::Interval,
               [](Ctx& c, Feature& f) {
                   if (!f.on) return;
                   for (int t = 0; t < 2; ++t) A::VI_CHARGE_SPECIAL_ABILITY(c.ped, t, 1.0f, true, false);
               });
        Action(C::Player, "player.abilityreset", "Reset special ability", {"VI_RESET_PLAYER_SPECIAL_ABILITY"},
               [](Ctx& c, Feature&) { A::VI_RESET_PLAYER_SPECIAL_ABILITY(c.ped, 0); });
        Toggle(C::Player, "player.abilityoff", "Disable special ability", {"_SPECIAL_ABILITY_SET_DISABLED"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::_SPECIAL_ABILITY_SET_DISABLED(c.ped, 0, f.on); });
        Toggle(C::Player, "player.autowalk", "Auto-walk forward", {"SIMULATE_PLAYER_INPUT_GAIT", "GET_PLAYER_INDEX"}, Hold::Interval,
               [](Ctx&, Feature& f) {
                   // as most scripts call it: speed 1.0, a duration in ms, heading 0, both flags false
                   if (f.on) A::SIMULATE_PLAYER_INPUT_GAIT(A::GET_PLAYER_INDEX(), 1.0f, 1000, 0.0f, false, false);
               });

        // ============================================================ WEAPONS
        Toggle(C::Weapons, "weapon.infclip", "Infinite ammo (no reload)", {"SET_PED_INFINITE_AMMO_CLIP"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_PED_INFINITE_AMMO_CLIP(c.ped, f.on); });
        // Refill through SET_PED_AMMO_BY_TYPE, the ammo call that works in game: _REFILL_AMMO_IN_CURRENT_PED_WEAPON
        // did nothing on 2026-12-04 19:56 while "Raise ammo of that type" did. Every ammo type goes to its maximum
        // (the game caps each one), so every weapon carried is full.
        Action(C::Weapons, "weapon.refill", "Refill all ammo", {"SET_PED_AMMO_BY_TYPE"},
               [](Ctx& c, Feature&) { FillAllAmmo(c.ped); });
        Toggle(C::Weapons, "weapon.autorefill", "Keep all ammo full", {"SET_PED_AMMO_BY_TYPE"}, Hold::Interval,
               [](Ctx& c, Feature& f) {
                   if (f.on) FillAllAmmo(c.ped);
               });
        // SET_AMMO_IN_CLIP reads its second argument as a pointer to the weapon's 16-byte inventory id, not a weapon
        // hash (a hash faulted and crashed the game, 2026-12-04). ScriptHook VI's fix (2026-12-06): the id of the best
        // handgun comes from the game.
        Action(C::Weapons, "weapon.fillclip", "Fill clip of best handgun", {"GET_BEST_PED_SHORTARM_GUID", "SET_AMMO_IN_CLIP"},
               [](Ctx& c, Feature&) {
                   std::uint64_t id[2] = {0, 0};
                   A::GET_BEST_PED_SHORTARM_GUID(c.ped, shvi_p2u(id), true, true);
                   if (!id[0] && !id[1]) { Log("trainer: no handgun in the inventory"); return; }
                   const shvi_api* a = shvi::api();
                   a->native_init(shvi::sdk::EngineHash("SET_AMMO_IN_CLIP"));
                   a->native_push64(c.ped.lo); a->native_push64(c.ped.hi);
                   a->native_push64(shvi_p2u(id));
                   a->native_push64(999u);  // the engine keeps what the clip holds
                   a->native_call();
               });
        Choice(C::Weapons, "weapon.collection", "Give weapon collection", {"_GIVE_WEAPON_COLLECTION_TO_PED"}, kWeaponCollections,
               [](Ctx& c, Feature& f) {
                   // scripts call it as (ped, collection, 0x066532DD "LoadOut")
                   std::uint32_t h = HashAt(kWeaponCollections, f.i);
                   if (h) A::_GIVE_WEAPON_COLLECTION_TO_PED(c.ped, h, 0x066532DDu);
               }).checked = "runs 47, 50 and 2026-11-26: the listed weapons change with each collection (1 to 4)";
        // A collection replaces the ped's weapons (seen in game, run 47: 1 -> 2 -> 4 -> 2 listed weapons). This
        // applies each collection in turn, counts the listed weapons the ped then has,
        // logs the table and ends on the largest one. Five seconds apart: the weapons arrive late.
        Action(C::Weapons, "weapon.bestcollection", "Give the largest weapon collection",
               {"_GIVE_WEAPON_COLLECTION_TO_PED", "HAS_PED_GOT_WEAPON"}, [this](Ctx&, Feature&) {
                   scan_ = CollectionScan{};
                   scan_.active = true;
                   Log("trainer: trying every weapon collection");
               }).checked = "2026-11-26: scanned all collections, applied the largest (4 listed weapons)";
        Choice(C::Weapons, "weapon.equip", "Equip weapon", {"SET_CURRENT_PED_WEAPON"}, kWeapons, [](Ctx& c, Feature& f) {
            std::uint32_t h = HashAt(kWeapons, f.i);
            if (h) A::SET_CURRENT_PED_WEAPON(c.ped, h, true, 0, false, false, 4);
        });
        Int(C::Weapons, "weapon.givecount", "Give: count", {}, 1, 1, 10, 1, [](Ctx&, Feature&) {});
        // Weapons by name, given through a copy of the game's own ped wrapper pointed at the give-item native
        // (core: SHVI_EXPERIMENTAL_ITEM=1, sentinel 0xFFFFFF02). Each give is checked with HAS_PED_GOT_WEAPON.
        Choice(C::Weapons, "weapon.pick", "Weapon", {"HAS_PED_GOT_WEAPON"}, kWeaponPicks, [](Ctx&, Feature&) {});
        Feature& give = Action(C::Weapons, "weapon.give", "Give that weapon", {"HAS_PED_GOT_WEAPON"}, [this](Ctx&, Feature&) {
            std::uint32_t h = HashAt(kWeaponPicks, Find("weapon.pick")->i);
            if (h) QueueWeapons({h});
        });
        give.scriptCall = true;
        // On the Weapons page, under the weapon list (2026-12-04 19:40: on the Experimental page it was not found,
        // and the list alone did nothing). Every give reports its own result, so it needs no "check it" warning.
        give.checked = "each give is checked with HAS_PED_GOT_WEAPON and the result is shown";
        Feature& giveAll = Action(C::Weapons, "weapon.giveall", "Give every weapon", {"HAS_PED_GOT_WEAPON"}, [this](Ctx&, Feature&) {
            std::vector<std::uint32_t> all;
            for (const auto& w : kWeaponPicks)
                if (w.uses >= 0 && w.uses < static_cast<int>(WeaponGroups().size()) && WeaponGroups()[static_cast<std::size_t>(w.uses)].inGiveAll)
                    all.push_back(w.hash);
            QueueWeapons(std::move(all));
        });
        giveAll.scriptCall = true;
        // Loadout: the weapons carried now are written to shvi\trainer_loadout.txt (one hash a line) and given
        // back later through the same checked give as "Give every weapon".
        Action(C::Weapons, "weapon.saveloadout", "Save my loadout", {"HAS_PED_GOT_WEAPON"}, [this](Ctx& c, Feature&) {
            const std::string path = LoadoutFile();
            std::FILE* f = path.empty() ? nullptr : std::fopen(path.c_str(), "w");
            if (!f) { Notify("Could not write the loadout file."); return; }
            int n = 0;
            std::fprintf(f, "# Chiev VI loadout: weapon hashes\n");
            for (const HashName& w : kWeapons)
                if (w.hash && A::HAS_PED_GOT_WEAPON(c.ped, w.hash, 0, false)) {
                    std::fprintf(f, "%08X\n", w.hash);
                    ++n;
                }
            std::fclose(f);
            Notify("Loadout saved: " + std::to_string(n) + " weapons.");
        });
        Action(C::Weapons, "weapon.loadloadout", "Give my saved loadout", {"HAS_PED_GOT_WEAPON"}, [this](Ctx&, Feature&) {
            const std::string path = LoadoutFile();
            std::FILE* f = path.empty() ? nullptr : std::fopen(path.c_str(), "r");
            if (!f) { Notify("No saved loadout yet."); return; }
            std::vector<std::uint32_t> items;
            char line[64];
            while (std::fgets(line, sizeof(line), f)) {
                unsigned h = 0;
                if (line[0] != '#' && std::sscanf(line, "%x", &h) == 1 && h) items.push_back(h);
            }
            std::fclose(f);
            if (items.empty()) { Notify("The saved loadout is empty."); return; }
            QueueWeapons(std::move(items));
        });
        Find("weapon.loadloadout")->scriptCall = true;
        // A ped holds a limited set of weapons: a give into a full slot is dropped (2026-12-04 20:20). There is no
        // confirmed single-weapon remove, but a collection replaces everything carried (runs 47, 50), and the
        // game's own melee-only one (lo_gang_finalchapter_melee) leaves the gun slots free.
        Action(C::Weapons, "weapon.clearslots", "Empty my weapon slots", {"_GIVE_WEAPON_COLLECTION_TO_PED"}, [this](Ctx& c, Feature&) {
            EmptySlots(c.ped);
            Notify("Weapon slots emptied (melee only): now give the weapons you want");
        }).checked = "a collection replaces the weapons carried (runs 47, 50)";
        Find("weapon.giveall")->checked = Find("weapon.give")->checked;  // not the references: rows made since can move the list
        Choice(C::Weapons, "weapon.ammotype", "Ammo type", {}, kAmmoTypes, [](Ctx&, Feature&) {});
        // In game the native only raises the count and stops at the type's maximum: 0 -> 37 -> 60 took, 60 -> 10
        // did not, 250 gave 100. To lower, remove all ammo first.
        Int(C::Weapons, "weapon.setammo", "Raise ammo of that type to", {"SET_PED_AMMO_BY_TYPE"}, 250, 0, 9999, 50,
            [this](Ctx& c, Feature& f) {
                Feature* t = Find("weapon.ammotype");
                std::uint32_t h = t ? HashAt(kAmmoTypes, t->i) : 0;
                if (h) A::SET_PED_AMMO_BY_TYPE(c.ped, h, f.i, 0);
            })
            .checked = "2026-11-26: pistol ammo 0 -> 37 -> 60 by read-back; never lowers, capped at 100";
        Action(C::Weapons, "weapon.drop", "Drop current weapon", {"MAKE_PED_DROP_WEAPON"},
               [](Ctx& c, Feature&) { A::MAKE_PED_DROP_WEAPON(c.ped, true, 0, false, false); });
        Action(C::Weapons, "weapon.removeammo", "Remove all ammo", {"_REMOVE_ALL_PED_AMMO"},
               [](Ctx& c, Feature&) { A::_REMOVE_ALL_PED_AMMO(c.ped); })
            .checked = "2026-11-26: pistol 100 and a second type 12 -> none left by read-back";
        Toggle(C::Weapons, "weapon.hide", "Hide carried weapons", {"_HIDE_PED_WEAPONS"}, Hold::None,
               [](Ctx& c, Feature& f) {
                   if (f.on) A::_HIDE_PED_WEAPONS(c.ped, 2, true);
               });
        Toggle(C::Weapons, "weapon.keepdrop", "Keep weapons when dead", {"SET_PED_DROPS_WEAPONS_WHEN_DEAD"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_PED_DROPS_WEAPONS_WHEN_DEAD(c.ped, 0, !f.on); });

        // ============================================================ PORTED FROM FRO TRAINER (MIT, see NOTICE)
        {
            namespace AV = shvi::nativedb::VEHICLE;
            Feature& one = Toggle(C::Weapons, "weapon.oneshot", "One-shot kills (what you shoot at)",
                                  {"IS_PED_SHOOTING", "GET_PLAYER_INDEX", "GET_ENTITY_PLAYER_IS_FREE_AIMING_AT", "IS_ENTITY_A_PED", "SET_ENTITY_HEALTH",
                                   "VI_PED_HAS_HEALTH_COMPONENT"},
                                  Hold::Frame, [this](Ctx&, Feature& self) { LogShotToggle("one-shot kills", self, oneShotHits_); });
            one.tick = [this](Ctx& c, Feature&) {
                const Ref t = ShotTarget(c);
                if (!Valid(t) || !A::IS_ENTITY_A_PED(t) || !PedTakes("VI_PED_HAS_HEALTH_COMPONENT", t)) return;
                A::SET_ENTITY_HEALTH(t, 0, c.ped, false, false);  // health 0, the player as the source
                LogShot("one-shot kill", oneShotHits_, t);
            };
            one.guess = true;
            Feature& boom = Toggle(C::Weapons, "weapon.explosive", "Explosive bullets (what you shoot at)",
                                   {"IS_PED_SHOOTING", "GET_PLAYER_INDEX", "GET_ENTITY_PLAYER_IS_FREE_AIMING_AT", "GET_ENTITY_COORDS", "ADD_EXPLOSION"},
                                   Hold::Frame, [this](Ctx&, Feature& self) { LogShotToggle("explosive bullets", self, explosiveHits_); });
            boom.tick = [this](Ctx& c, Feature&) {
                const Ref t = ShotTarget(c);
                if (!Valid(t)) return;
                A::ADD_EXPLOSION(A::GET_ENTITY_COORDS(t, false), 2, 1.0f, true, false, 0.5f);
                LogShot("explosive bullet", explosiveHits_, t);
            };
            boom.guess = true;  // explosion type 2; what each type is in this game is not known
            Action(C::Vehicle, "veh.removetracker", "Remove tracker", {"VI_VEHICLE_TRACKER_COUNT", "VI_VEHICLE_REMOVE_TRACKERS"},
                   [this](Ctx& c, Feature&) { RemoveTracker(c); });
            ChoiceList(C::Tuning, "veh.paintprimary", "Primary colour", {"VI_VEHICLE_SET_PAINT"}, PaintOptions(), [](Ctx&, Feature&) {});
            ChoiceList(C::Tuning, "veh.paintsecondary", "Secondary colour", {"VI_VEHICLE_SET_PAINT"}, PaintOptions(), [](Ctx&, Feature&) {});
            Action(C::Tuning, "veh.paint", "Apply paint", {"VI_VEHICLE_GET_PAINT", "VI_VEHICLE_SET_PAINT"},
                   [this](Ctx& c, Feature&) { ApplyPaint(c); });
            Toggle(C::Tuning, "veh.neon", "Neon lights", {"_0x10BB3CFC3250A9D5", "DOES_ENTITY_EXIST"}, Hold::Interval, [this](Ctx& c, Feature& f) {
                if (!f.on) {  // off on every car it lit
                    for (const Ref& v : neonCars_)
                        if (A::DOES_ENTITY_EXIST(v)) AV::_0x10BB3CFC3250A9D5(v, false, false, false, false);
                    neonCars_.clear();
                    return;
                }
                if (!c.inVehicle) return;
                AV::_0x10BB3CFC3250A9D5(c.veh, true, true, true, true);
                if (std::none_of(neonCars_.begin(), neonCars_.end(), [&](const Ref& v) { return Same(v, c.veh); })) neonCars_.push_back(c.veh);
            }).guess = true;
            ChoiceList(C::Tuning, "veh.neoncolour", "Neon colour", {"_0xF572D40E6E37C972"}, PaintOptions(),
                       [](Ctx& c, Feature& f) {
                           if (!c.inVehicle || f.i <= 0 || f.i > static_cast<int>(PaintPresets().size())) return;
                           const std::uint32_t rgb = PaintPresets()[static_cast<std::size_t>(f.i - 1)].rgb;
                           AV::_0xF572D40E6E37C972(c.veh, static_cast<int>(rgb >> 16 & 0xFF), static_cast<int>(rgb >> 8 & 0xFF),
                                                   static_cast<int>(rgb & 0xFF));
                       }).guess = true;
            Action(C::Misc, "misc.skipstage", "Skip this mission stage", {"VI_MISSION_UI_ACTION"},
                   [this](Ctx&, Feature&) { SendMissionAction(0); }).checked = "2026-12-09: skipped a mission stage in game";
            Action(C::Misc, "misc.restartstage", "Restart this mission stage", {"VI_MISSION_UI_ACTION"},
                   [this](Ctx&, Feature&) { SendMissionAction(1); }).guess = true;
            Action(C::Misc, "misc.restartmission", "Restart the mission", {"VI_MISSION_UI_ACTION"},
                   [this](Ctx&, Feature&) { SendMissionAction(2); }).guess = true;
            Action(C::Misc, "misc.quitmission", "Quit the mission", {"VI_MISSION_UI_ACTION"},
                   [this](Ctx&, Feature&) { SendMissionAction(3); }).guess = true;
            // Kerosene (world.cpp buildMission): GTA VI has no abort native, so the mission is failed the way the game
            // does it: you get wasted (Invincible goes off first) and the game's fail screen offers retry / skip. Twice.
            Action(C::Misc, "misc.forcefail", "Force mission fail (wasted)", {"SET_ENTITY_HEALTH", "SET_ENTITY_INVINCIBLE"},
                   [this](Ctx& c, Feature&) {
                       if (c.nowMs > failArmedUntil_) {
                           failArmedUntil_ = c.nowMs + 3000;
                           Notify("Press Force mission fail again within 3 s to confirm");
                           return;
                       }
                       failArmedUntil_ = 0;
                       if (Feature* god = Find("player.god"); god && god->on) Set("player.god", false);
                       A::SET_ENTITY_INVINCIBLE(c.ped, false);
                       A::SET_ENTITY_HEALTH(c.ped, 0, Ref{}, false, false);
                   });

            // Outfits by name (the game's own outfits for Jason or Lucia) and body shape.
            Action(C::Appearance, "player.outfitrandom", "Random outfit (the character you play)", {"VI_PED_APPLY_OUTFIT"},
                   [this](Ctx& c, Feature&) { WearOutfit(c, 0); }).guess = true;
            // Kerosene 0.9 (MIT, src/wardrobe.cpp Next Look): step through the character's own outfits, wrapping round.
            for (const int step : {1, -1})
                Action(C::Appearance, step > 0 ? "player.outfitnext" : "player.outfitprev", step > 0 ? "Next outfit" : "Previous outfit",
                       {"VI_PED_APPLY_OUTFIT", "VI_GET_PLAYER_CHARACTER_HASH"}, [this, step](Ctx& c, Feature&) {
                           const std::uint32_t me = MyCharacter();
                           const char who = me == 0xD058819Fu ? 'F' : me == 0x072B3FF4u ? 'M' : 0;
                           if (!who) { Notify("Next / previous outfit works for Jason and Lucia"); return; }
                           const char* id = who == 'M' ? "player.outfitjason" : "player.outfitlucia";
                           const int n = static_cast<int>(OutfitsOf(who).size());
                           Feature* f = Find(id);
                           if (!f || n <= 0) { Notify("No outfits found for this character"); return; }
                           if (outfitWorn_ && c.nowMs - lastOutfitMs_ < 1000) { Notify("Wait a second between two outfits."); return; }
                           f->i = ((f->i + step) % n + n) % n;
                           WearOutfitOf(c, who, id);
                       }).guess = true;
            ChoiceList(C::Appearance, "player.outfitjason", "Jason's outfits", {"VI_PED_APPLY_OUTFIT"}, OutfitOptions('M'), [](Ctx&, Feature&) {})
                .image = [this] { return OutfitPicture('M', "player.outfitjason"); };
            Action(C::Appearance, "player.outfitjasonwear", "Wear it (as Jason)", {"VI_PED_APPLY_OUTFIT", "VI_GET_PLAYER_CHARACTER_HASH"},
                   [this](Ctx& c, Feature&) { WearOutfitOf(c, 'M', "player.outfitjason"); }).guess = true;
            ChoiceList(C::Appearance, "player.outfitlucia", "Lucia's outfits", {"VI_PED_APPLY_OUTFIT"}, OutfitOptions('F'), [](Ctx&, Feature&) {})
                .image = [this] { return OutfitPicture('F', "player.outfitlucia"); };
            Action(C::Appearance, "player.outfitluciawear", "Wear it (as Lucia)", {"VI_PED_APPLY_OUTFIT", "VI_GET_PLAYER_CHARACTER_HASH"},
                   [this](Ctx& c, Feature&) { WearOutfitOf(c, 'F', "player.outfitlucia"); }).guess = true;
            // Skill ranks (Gym): values first, then the row that sends them for the character played.
            Int(C::Gym, "player.attrhealth", "Max health rank", {"_0xC9441974E6FA0BD7", "STAT_ID_SET_INT"}, 100, 0, 100, 5, [](Ctx&, Feature&) {});
            Int(C::Gym, "player.attrstamina", "Max stamina rank", {"_0xC9441974E6FA0BD7", "STAT_ID_SET_INT"}, 100, 0, 100, 5, [](Ctx&, Feature&) {});
            Int(C::Gym, "player.attrmelee", "Max melee stamina rank", {"_0xC9441974E6FA0BD7", "STAT_ID_SET_INT"}, 100, 0, 100, 5, [](Ctx&, Feature&) {});
            Int(C::Gym, "player.attrfocus", "Max focus rank", {"_0xC9441974E6FA0BD7", "STAT_ID_SET_INT"}, 100, 0, 100, 5, [](Ctx&, Feature&) {});
            Action(C::Gym, "player.attrapply", "Apply skill ranks (changes the save)",
                   {"_0xC9441974E6FA0BD7", "STAT_ID_SET_INT", "GET_ATTRIBUTE_RANK", "VI_GET_PLAYER_CHARACTER_HASH", "GET_PLAYER_INDEX"},
                   [this](Ctx& c, Feature&) { ApplyAttributes(c); });
            ChoiceList(C::Gym, "body.method", "Body apply method (test)", {"VI_PED_SET_BODY_MORPH"},
                       {"Write, rebind, write (Menyoo)", "Write, then rebind", "Write only", "Write, rebind, write again"},
                       [this](Ctx& c, Feature&) { if (!morphKept_.empty()) { morphApplyAt_ = c.nowMs; morphPhase_ = 0; } });
            for (int i = 0; i < static_cast<int>(std::size(kMenyooMorphs)); ++i) {
                const MenyooMorph& m = kMenyooMorphs[i];
                const std::string id = "body." + std::to_string(i);
                Float(C::Gym, id.c_str(), m.name, {"VI_PED_SET_BODY_MORPH"}, 0.0f, m.min, kMorphMax, 0.1f,
                      [this, i](Ctx& c, Feature& f) { SetMorph(c, i, f.f); }).guess = true;
            }
            Action(C::Gym, "player.morphreset", "Reset the body (the model's own shape)", {"VI_PED_SET_BODY_MORPH"},
                   [this](Ctx& c, Feature&) {
                       const auto r = shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_PED_SET_BODY_MORPH"), c.ped.lo, c.ped.hi, 0u, 0.0f, 2);
                       if (r != 1) {
                           char b[80];
                           std::snprintf(b, sizeof(b), "Body: not available here (%d).", static_cast<int>(r));
                           Notify(b);
                           return;
                       }
                       morphKept_.clear();
                       for (int i = 0; i < static_cast<int>(std::size(kMenyooMorphs)); ++i)
                           if (Feature* b = Find("body." + std::to_string(i))) b->f = 0.0f;
                       Notify("Body reset.");
                   }).guess = true;
            // Size.
            Int(C::Appearance, "player.height", "Height (cm)", {"_0x895DCFB4698674C9"}, 180, 120, 240, 5,
                [](Ctx& c, Feature& f) { shvi::nativedb::_UNNAMED::_0x895DCFB4698674C9(c.ped, f.i); }).guess = true;
            Float(C::Appearance, "player.scale", "Size (scale, visual only)", {"VI_ENTITY_SET_SCALE"}, 1.0f, 0.35f, 3.0f, 0.05f,
                  [](Ctx&, Feature&) {});
            Toggle(C::Appearance, "player.holdscale", "Apply size (on foot)", {"VI_ENTITY_SET_SCALE"}, Hold::Frame, [this](Ctx& c, Feature& f) {
                if (c.inVehicle && f.on) return;  // seated: the vehicle places the ped
                shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_ENTITY_SET_SCALE"), c.ped.lo, c.ped.hi,
                                           f.on ? Find("player.scale")->f : 1.0f);
            }).guess = true;
            // Ammo hooks (core vi_combat_hooks.h).
            Toggle(C::Weapons, "weapon.ammolock", "Unlimited ammo (never goes down)", {"VI_SET_PLAYER_AMMO_LOCK", "VI_GET_PLAYER_AMMO_LOCK_COUNTS"},
                   Hold::Frame, [this](Ctx&, Feature& f) {
                       SendHook(f, "VI_SET_PLAYER_AMMO_LOCK", "VI_GET_PLAYER_AMMO_LOCK_COUNTS", ammoLockSent_,
                                "Unlimited ammo: the clip and reserve of your own weapons no longer go down");
                   });
            Toggle(C::Weapons, "weapon.jamothers", "Jam everyone else's guns", {"VI_SET_JAM_OTHER_GUNS", "VI_GET_JAM_OTHER_GUNS_COUNTS"},
                   Hold::Frame, [this](Ctx&, Feature& f) {
                       SendHook(f, "VI_SET_JAM_OTHER_GUNS", "VI_GET_JAM_OTHER_GUNS_COUNTS", jamSent_,
                                "Jam their guns: every other gun runs dry at its next shot, mission allies' too");
                   });
            // Time and world (core).
            ChoiceList(C::Time, "time.dayspeed", "Day cycle speed", {"VI_CLOCK_MS_PER_MINUTE"},
                       {"Game's own", "Slow (15 s a minute)", "Real time (60 s a minute)", "Fast (1 s a minute)", "Timelapse (0.15 s a minute)"},
                       [this](Ctx&, Feature& f) { SetDaySpeed(f.i); }).guess = true;
            Float(C::World, "world.lod", "Draw distance (detail scale)", {"VI_LOD_SCALE"}, 1.0f, 0.25f, 3.0f, 0.25f, [](Ctx&, Feature&) {});
            Toggle(C::World, "world.holdlod", "Apply draw distance", {"VI_LOD_SCALE"}, Hold::Frame, [this](Ctx&, Feature& f) {
                shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_LOD_SCALE"), f.on ? Find("world.lod")->f : 1.0f);
            }).guess = true;
            Toggle(C::World, "world.revealfog", "Reveal the whole map (no fog)", {"VI_MAP_FOG_REVEAL", "VI_MAP_FOG_STATE"},
                   Hold::Interval, [this](Ctx&, Feature& f) { HoldMapFog(f); }).guess = true;
            AddFroRows06();
        AddBlipRows();
            AddBetaRows09();
        }

        // ============================================================ VEHICLE
        Action(C::Vehicle, "veh.repair", "Repair",
               {"SET_VEHICLE_FIXED", "SET_VEHICLE_ENGINE_HEALTH", "SET_VEHICLE_BODY_HEALTH", "SET_VEHICLE_PETROL_TANK_HEALTH"},
               [](Ctx& c, Feature&) {
                   if (!c.inVehicle) return;
                   A::SET_VEHICLE_FIXED(c.veh);
                   // VI healths are 0..1, not GTA V's 0..1000: an untouched vehicle read 1 / 1 / 1 in game (run 25).
                   A::SET_VEHICLE_ENGINE_HEALTH(c.veh, 1.0f);
                   A::SET_VEHICLE_BODY_HEALTH(c.veh, 1.0f);
                   A::SET_VEHICLE_PETROL_TANK_HEALTH(c.veh, 1.0f);
               });
        Float(C::Vehicle, "veh.dirt", "Dirt level", {"SET_VEHICLE_DIRT_LEVEL"}, 0.0f, 0.0f, 15.0f, 1.0f,
              [](Ctx& c, Feature& f) {
                  if (c.inVehicle) A::SET_VEHICLE_DIRT_LEVEL(c.veh, f.f);
              })
            .guess = true;
        Toggle(C::Tuning, "veh.tyresproof", "Bulletproof tyres", {"SET_VEHICLE_TYRES_CAN_BURST"}, Hold::Interval,
               [](Ctx& c, Feature& f) {
                   if (c.inVehicle) A::SET_VEHICLE_TYRES_CAN_BURST(c.veh, !f.on);
               });
        Action(C::Vehicle, "veh.clean", "Wash", {"SET_VEHICLE_DIRT_LEVEL"}, [](Ctx& c, Feature&) {
            if (c.inVehicle) A::SET_VEHICLE_DIRT_LEVEL(c.veh, 0.0f);
        });
        Toggle(C::Vehicle, "veh.god", "Indestructible",
               {"SET_ENTITY_INVINCIBLE", "SET_VEHICLE_STRONG", "SET_VEHICLE_TYRES_CAN_BURST", "SET_VEHICLE_CAN_BE_VISIBLY_DAMAGED"},
               Hold::Interval, [](Ctx& c, Feature& f) {
                   if (!c.inVehicle) return;
                   A::SET_ENTITY_INVINCIBLE(c.veh, f.on);
                   A::SET_VEHICLE_STRONG(c.veh, f.on);
                   A::SET_VEHICLE_TYRES_CAN_BURST(c.veh, !f.on);
                   A::SET_VEHICLE_CAN_BE_VISIBLY_DAMAGED(c.veh, !f.on);
               });
        Toggle(C::Vehicle, "veh.autorepair", "Auto repair", {"SET_VEHICLE_FIXED", "GET_VEHICLE_ENGINE_HEALTH", "GET_VEHICLE_BODY_HEALTH"},
               Hold::Interval, [](Ctx& c, Feature& f) {
                   if (!f.on || !c.inVehicle) return;
                   if (A::GET_VEHICLE_ENGINE_HEALTH(c.veh) < 900.0f || A::GET_VEHICLE_BODY_HEALTH(c.veh) < 900.0f) A::SET_VEHICLE_FIXED(c.veh);
               });
        Toggle(C::Vehicle, "veh.engine", "Engine running", {"SET_VEHICLE_ENGINE_ON"}, Hold::None, [](Ctx& c, Feature& f) {
            if (c.inVehicle) A::SET_VEHICLE_ENGINE_ON(c.veh, f.on, true, false);
        });
        Float(C::Vehicle, "veh.boostspeed", "Boost speed (m/s)", {}, 40.0f, 5.0f, 150.0f, 5.0f, [](Ctx&, Feature&) {});
        Action(C::Vehicle, "veh.boost", "Boost", {"SET_VEHICLE_FORWARD_SPEED"}, [this](Ctx& c, Feature&) {
            Feature* s = Find("veh.boostspeed");
            if (c.inVehicle) A::SET_VEHICLE_FORWARD_SPEED(c.veh, s ? s->f : 40.0f, false);
        });
        Action(C::Vehicle, "veh.stop", "Stop dead", {"SET_VEHICLE_FORWARD_SPEED"}, [](Ctx& c, Feature&) {
            if (c.inVehicle) A::SET_VEHICLE_FORWARD_SPEED(c.veh, 0.0f, false);
        });
        Action(C::Vehicle, "veh.flip", "Set on wheels", {"SET_VEHICLE_ON_GROUND_PROPERLY"}, [](Ctx& c, Feature&) {
            if (c.inVehicle) A::SET_VEHICLE_ON_GROUND_PROPERLY(c.veh, true, 0, false);
        });
        // On and off as two buttons: the menu cannot read whether the lights are on, so a switch showed the
        // opposite of the car whenever the player had used the game's own light button (2026-12-04 test).
        Action(C::Vehicle, "veh.lightson", "Headlights on", {"SET_VEHICLE_LIGHTS"}, [](Ctx& c, Feature&) {
            if (c.inVehicle) A::SET_VEHICLE_LIGHTS(c.veh, 2);
        });
        Action(C::Vehicle, "veh.lightsoff", "Headlights off", {"SET_VEHICLE_LIGHTS"}, [](Ctx& c, Feature&) {
            if (c.inVehicle) A::SET_VEHICLE_LIGHTS(c.veh, 1);
        });
        Action(C::Vehicle, "veh.lightsauto", "Headlights back to the game's control", {"SET_VEHICLE_LIGHTS"}, [](Ctx& c, Feature&) {
            if (c.inVehicle) A::SET_VEHICLE_LIGHTS(c.veh, 0);
        });
        ChoiceList(C::Vehicle, "veh.locks", "Door locks", {"SET_VEHICLE_DOORS_LOCKED"},
                   {"None", "Unlocked", "Locked", "Locked for player", "Locked (player inside)"}, [](Ctx& c, Feature& f) {
                       if (c.inVehicle) A::SET_VEHICLE_DOORS_LOCKED(c.veh, f.i);
                   });
        Action(C::Vehicle, "veh.opendoors", "Open all doors", {"SET_VEHICLE_DOOR_OPEN"}, [](Ctx& c, Feature&) {
            if (!c.inVehicle) return;
            for (int d = 0; d < 6; ++d) A::SET_VEHICLE_DOOR_OPEN(c.veh, d, false, true);
        });
        Action(C::Vehicle, "veh.closedoors", "Close all doors", {"SET_VEHICLE_DOORS_SHUT"}, [](Ctx& c, Feature&) {
            if (c.inVehicle) A::SET_VEHICLE_DOORS_SHUT(c.veh, true);
        });
        Toggle(C::Vehicle, "veh.seatbelt", "Never fall off or fly out", {"SET_PED_CAN_BE_KNOCKED_OFF_VEHICLE"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_PED_CAN_BE_KNOCKED_OFF_VEHICLE(c.ped, f.on ? 1 : 0); });
        Toggle(C::Vehicle, "veh.nogravity", "No gravity", {"SET_VEHICLE_GRAVITY"}, Hold::Interval, [](Ctx& c, Feature& f) {
            if (c.inVehicle) A::SET_VEHICLE_GRAVITY(c.veh, !f.on);
        });
        Toggle(C::Vehicle, "veh.invisible", "Invisible vehicle", {"SET_ENTITY_VISIBLE"}, Hold::Interval, [](Ctx& c, Feature& f) {
            if (c.inVehicle) A::SET_ENTITY_VISIBLE(c.veh, !f.on);
        });
        Action(C::Vehicle, "veh.bursttyres", "Burst tyres", {"SET_VEHICLE_TYRE_BURST"}, [](Ctx& c, Feature&) {
            if (!c.inVehicle) return;
            for (int t = 0; t < 8; ++t) A::SET_VEHICLE_TYRE_BURST(c.veh, t, true, 1000.0f);
        });
        Action(C::Vehicle, "veh.warpnearest", "Enter nearest vehicle", {"SET_PED_INTO_VEHICLE", "GET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) {
                   if (c.inVehicle) {  // see StepSeat: moving from one vehicle into another stopped the game
                       Log("trainer: get out of this vehicle first");
                       return;
                   }
                   auto v = Nearby(c, SHVI_ENTITY_VEHICLE, 80.0f, true);
                   if (!v.empty()) A::SET_PED_INTO_VEHICLE(c.ped, v.front(), -1);
               });
        Action(C::Vehicle, "veh.explode", "Explode", {"EXPLODE_VEHICLE"}, [none](Ctx& c, Feature&) {
            if (c.inVehicle) A::EXPLODE_VEHICLE(c.veh, true, false, none);
        });
        Action(C::Vehicle, "veh.delete", "Delete", {"DELETE_VEHICLE", "DOES_ENTITY_EXIST"}, [](Ctx& c, Feature&) {
            if (!c.inVehicle) { Log("trainer: get in the vehicle you want to delete"); return; }
            Ref v = c.veh;
            A::DELETE_VEHICLE(shvi_p2u(&v));  // takes the address of the script's reference and clears it
            Log(A::DOES_ENTITY_EXIST(c.veh) ? "trainer: the game kept your vehicle (not deleted)" : "trainer: your vehicle was deleted");
        }).guess = true;  // the by-reference argument is assumed to be a pointer to the 16-byte reference

        Toggle(C::Vehicle, "veh.handbrake", "Handbrake", {"SET_VEHICLE_HANDBRAKE"}, Hold::Interval, [](Ctx& c, Feature& f) {
            if (c.inVehicle) A::SET_VEHICLE_HANDBRAKE(c.veh, f.on);
        });
        Action(C::Vehicle, "veh.interiorlighton", "Interior light on", {"SET_VEHICLE_INTERIORLIGHT"}, [](Ctx& c, Feature&) {
            if (c.inVehicle) A::SET_VEHICLE_INTERIORLIGHT(c.veh, true);
        });
        Action(C::Vehicle, "veh.interiorlightoff", "Interior light off", {"SET_VEHICLE_INTERIORLIGHT"}, [](Ctx& c, Feature&) {
            if (c.inVehicle) A::SET_VEHICLE_INTERIORLIGHT(c.veh, false);
        });
        Toggle(C::Vehicle, "veh.fullbeam", "Full beam", {"SET_VEHICLE_FULLBEAM"}, Hold::None, [](Ctx& c, Feature& f) {
            if (c.inVehicle) A::SET_VEHICLE_FULLBEAM(c.veh, f.on);
        });
        Toggle(C::Vehicle, "veh.hazards", "Hazard lights", {"SET_VEHICLE_INDICATOR_LIGHTS"}, Hold::None, [](Ctx& c, Feature& f) {
            if (!c.inVehicle) return;
            A::SET_VEHICLE_INDICATOR_LIGHTS(c.veh, false, f.on);
            A::SET_VEHICLE_INDICATOR_LIGHTS(c.veh, true, f.on);
        });
        Toggle(C::Vehicle, "veh.alarm", "Alarm", {"SET_VEHICLE_ALARM"}, Hold::None, [](Ctx& c, Feature& f) {
            if (c.inVehicle) A::SET_VEHICLE_ALARM(c.veh, f.on);
        });
        Toggle(C::Vehicle, "veh.burnout", "Burnout", {"SET_VEHICLE_BURNOUT"}, Hold::Interval, [](Ctx& c, Feature& f) {
            if (c.inVehicle) A::SET_VEHICLE_BURNOUT(c.veh, f.on);
        });
        Action(C::Vehicle, "veh.fixtyres", "Fix tyres", {"SET_VEHICLE_TYRE_FIXED"}, [](Ctx& c, Feature&) {
            if (!c.inVehicle) return;
            for (int t = 0; t < 8; ++t) A::SET_VEHICLE_TYRE_FIXED(c.veh, t);
        });
        Action(C::Vehicle, "veh.breakdoors", "Break off doors", {"SET_VEHICLE_DOOR_BROKEN"}, [](Ctx& c, Feature&) {
            if (!c.inVehicle) return;
            for (int d = 0; d < 6; ++d) A::SET_VEHICLE_DOOR_BROKEN(c.veh, d, false);
        });
        Float(C::Tuning, "veh.power", "Engine power boost", {"SET_VEHICLE_CHEAT_POWER_INCREASE"}, 1.0f, 0.5f, 10.0f, 0.5f,
              [](Ctx& c, Feature& f) {
                  if (c.inVehicle) A::SET_VEHICLE_CHEAT_POWER_INCREASE(c.veh, f.f);
              });
        // SET_VEHICLE_MAX_SPEED left a boosted car at 19.9 m/s with a limit of 5; the entity limit holds it (ScriptHook VI).
        Float(C::Tuning, "veh.maxspeed", "Top speed limit (m/s)", {"SET_ENTITY_MAX_SPEED"}, 80.0f, 5.0f, 300.0f, 5.0f,
              [](Ctx& c, Feature& f) {
                  if (c.inVehicle) A::SET_ENTITY_MAX_SPEED(c.veh, f.f);
              });
        Float(C::Tuning, "veh.steerbias", "Steering bias", {"SET_VEHICLE_STEER_BIAS"}, 0.0f, -1.0f, 1.0f, 0.1f,
              [](Ctx& c, Feature& f) {
                  if (c.inVehicle) A::SET_VEHICLE_STEER_BIAS(c.veh, f.f);
              });
        Action(C::Vehicle, "veh.own", "Mark as owned, not stolen", {"SET_VEHICLE_HAS_BEEN_OWNED_BY_PLAYER", "SET_VEHICLE_IS_STOLEN"},
               [this](Ctx& c, Feature&) {
                   if (c.inVehicle) MarkMine(c.veh);  // kept marked while you drive it
               });
        auto& registration = Action(C::Vehicle, "veh.jasonpersonal", "Make this car my personal vehicle (Jason or Lucia)",
               {"GET_VEHICLE_PED_IS_USING", "VI_GET_PLAYER_CHARACTER_HASH", "GET_PLAYER_INDEX",
                "DECOR_GET_INT", "DOES_ENTITY_EXIST",
                "VI_GET_JASON_VEHICLE_ITEM_SERIAL", "VI_GET_JASON_VEHICLE_SERVICE"}, [this](Ctx& c, Feature&) {
                   if (!c.inVehicle) { Notify("Get in the car you want as your personal vehicle first."); return; }
                   const std::uint32_t me = MyCharacter();
                   if (me != 0x072B3FF4u && me != 0xD058819Fu) { Notify("Play as Jason or Lucia first."); return; }
                   registrationHero_ = me;
                   if (Valid(registrationVehicle_)) return;
                   registrationVehicle_ = c.veh;
                   registrationStart_ = c.nowMs;
                   registrationSerial_ = 0;
                   registrationSent_ = false;
                   registrationFinalized_ = false;
                   Notify("Checking your personal vehicle...");
                   StepRegistration();
               });
        registration.scriptCall = true;
        registration.checked = "Uses the main story vehicle service and confirms Jason's registered serial.";
        Action(C::Vehicle, "veh.launch", "Launch upwards", {"SET_ENTITY_VELOCITY"}, [](Ctx& c, Feature&) {
            if (c.inVehicle) A::SET_ENTITY_VELOCITY(c.veh, V(0, 0, 25.0f));
        });
        Action(C::Vehicle, "veh.extinguish", "Put out fire on vehicle", {"STOP_ENTITY_FIRE"}, [](Ctx& c, Feature&) {
            if (c.inVehicle) A::STOP_ENTITY_FIRE(c.veh, false, true);
        });

        // ============================================================ SPAWN
        // Creation is asynchronous in GTA VI (docs/NATIVEDB.md, section 7): the natives return a task, and
        // the entity shows up in its pool some frames later. Nothing here reads the task.
        Feature& model = ChoiceList(C::Spawn, "spawn.model", "Model (shvi\\trainer_models.txt)", {}, {"(list is empty)"}, [](Ctx&, Feature&) {});
        (void)model;
        Float(C::Spawn, "spawn.distance", "Distance ahead (m)", {}, 6.0f, 1.0f, 50.0f, 1.0f, [](Ctx&, Feature&) {});
        // Vehicles come from the game's own vehicle cheat (ScriptHook's VI_CHEAT_SPAWN_VEHICLE): it loads any
        // model and puts the vehicle next to the player a moment later. Script natives cannot create vehicles
        // in this build (kAsyncBlocked); SpawnVehicle keeps that experiment for SHVI_EXPERIMENTAL_VEHICLE=1.
        // VI_CHEAT_SPAWN_VEHICLE is a ScriptHook engine function, not a game native: it is not in the
        // confidence table, and CheatVehicle logs when the host does not provide it.
        const char* vehicleExperiment = std::getenv("SHVI_EXPERIMENTAL_VEHICLE");
        const bool experimentalVehicle = vehicleExperiment && !std::strcmp(vehicleExperiment, "1");
        Action(C::Spawn, "spawn.vehicle", "Spawn vehicle: listed model", {},
               [this, experimentalVehicle](Ctx& c, Feature&) {
                   if (experimentalVehicle) SpawnVehicle(c, SelectedModel());
                   else CheatVehicle(SelectedModel());
               });
        { Feature& vf = Action(C::Spawn, "spawn.vehiclecopy", "Spawn vehicle: same model as mine or nearest",
               {"GET_ENTITY_MODEL", "GET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) {
                   Ref src = c.veh;
                   if (!c.inVehicle) {
                       auto v = Nearby(c, SHVI_ENTITY_VEHICLE, 100.0f, true);
                       if (!v.empty()) src = v.front();
                   }
                   if (Valid(src)) CheatVehicle(ModelOf(src));
                   else Log("trainer: no vehicle to copy");
               });
          (void)vf; }
        Action(C::Spawn, "spawn.collectvehicles", "Add nearby vehicle models to the list", {"GET_ENTITY_MODEL", "GET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) { CollectVehicleModels(c); });
        { Feature& sf = Action(C::Spawn, "spawn.ped", "Spawn person: saved look (Player > Appearance)", {"GET_ENTITY_COORDS", "GET_ENTITY_FORWARD_VECTOR", "GET_ENTITY_HEADING"},
               [this](Ctx& c, Feature&) {
                   Feature* m = Find("player.looks");
                   if (looks_.empty() || m->i < 0 || m->i >= static_cast<int>(looks_.size())) {
                       Log("trainer: no saved look: use Player > Appearance > Save looks of people around me first");
                       return;
                   }
                   SpawnPed(c, looks_[static_cast<std::size_t>(m->i)]);
               }); sf.scriptCall = true; sf.checked = kSpawnChecked; }
        // The other story character as a person next to you: the model of the second character's own ped
        // (VI_GET_SECONDARY_PLAYER_PED, verified), spawned like any ped. Not the character itself (no story, no
        // switch); used because the story-character natives hand back no handle in free roam (04/12).
        { Feature& sf = Action(C::Spawn, "spawn.other", "Spawn the other character here (a look-alike)",
               {"VI_GET_SECONDARY_PLAYER_PED", "GET_ENTITY_MODEL", "GET_ENTITY_COORDS", "GET_ENTITY_FORWARD_VECTOR", "GET_ENTITY_HEADING"},
               [this](Ctx& c, Feature&) {
                   Ref o = A::VI_GET_SECONDARY_PLAYER_PED();
                   if (!Valid(o) || Same(o, c.ped)) { Log("trainer: no second character ped"); return; }
                   const ModelKey other = ModelOf(o);
                   if (other == ModelOf(c.ped) && ownModel_) { SpawnPed(c, ownModel_); return; }  // you wear their look
                   SpawnPed(c, other);
               }); sf.scriptCall = true; sf.checked = kSpawnChecked; }
        { Feature& sf = Action(C::Spawn, "spawn.pedcopy", "Spawn ped: same model as nearest",
               {"GET_ENTITY_MODEL", "GET_ENTITY_COORDS", "GET_ENTITY_FORWARD_VECTOR", "GET_ENTITY_HEADING"},
               [this](Ctx& c, Feature&) {
                   auto v = Nearby(c, SHVI_ENTITY_PED, 100.0f, true);
                   if (!v.empty()) SpawnPed(c, ModelOf(v.front()));
                   else Log("trainer: no ped to copy");
               }); sf.scriptCall = true; sf.checked = kSpawnChecked; }
        // Story characters ("persistent characters") have synchronous natives: no Task, so none of the async
        // spawn problems. Flow as in shipped scripts: handle by character hash, force the spawn, take the ped.
        // The names are the guide's (RDR2-style) and unverified: experimental through their confidence.
        Choice(C::Spawn, "spawn.character", "Story character", {"_CREATE_PERSISTENT_CHARACTER"}, kCharacters, [](Ctx&, Feature&) {});
        Action(C::Spawn, "spawn.charspawn", "Spawn that story character here",
               {"_CREATE_PERSISTENT_CHARACTER", "_FORCE_SPAWN_PERSCHAR", "_GET_PERSCHAR_PED_INDEX", "_IS_PERSISTENT_CHARACTER_VALID",
                "SET_ENTITY_COORDS", "GET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) {
                   std::uint32_t h = HashAt(kCharacters, Find("spawn.character")->i);
                   if (!h) { Log("trainer: no character selected"); return; }
                   char b[220];
                   Ref pc = A::_CREATE_PERSISTENT_CHARACTER(h);
                   bool valid = Valid(pc) && A::_IS_PERSISTENT_CHARACTER_VALID(pc);
                   std::snprintf(b, sizeof(b), "trainer: character 0x%08X -> handle %llX:%llX, valid %d", h, (unsigned long long)pc.lo,
                                 (unsigned long long)pc.hi, valid ? 1 : 0);
                   Log(b);
                   if (!valid) return;
                   Ref before = A::_GET_PERSCHAR_PED_INDEX(pc);
                   A::_FORCE_SPAWN_PERSCHAR(pc);
                   Ref ped = A::_GET_PERSCHAR_PED_INDEX(pc);
                   std::snprintf(b, sizeof(b), "trainer: character ped before the spawn %llX:%llX, after %llX:%llX", (unsigned long long)before.lo,
                                 (unsigned long long)before.hi, (unsigned long long)ped.lo, (unsigned long long)ped.hi);
                   Log(b);
                   lastCharacter_ = pc;
                   if (!Valid(ped)) return;
                   A::SET_ENTITY_COORDS(ped, Ahead(c), false, false, false, false, -1.0f);
                   lastSpawned_ = ped;
               });
        // A handle comes back only for characters whose definition is registered at that point of the game
        // (0x144FCD1C0); the others return zero. This lists which ones are, and whether they have a ped.
        Action(C::Spawn, "spawn.charlist", "Log which story characters are available",
               {"_CREATE_PERSISTENT_CHARACTER", "_GET_PERSCHAR_PED_INDEX", "_IS_PERSISTENT_CHARACTER_VALID"}, [this](Ctx&, Feature&) {
                   int ok = 0, n = 0;
                   for (const HashName& hn : kCharacters) {
                       ++n;
                       Ref pc = A::_CREATE_PERSISTENT_CHARACTER(hn.hash);
                       if (!Valid(pc)) continue;
                       ++ok;
                       Ref ped = A::_GET_PERSCHAR_PED_INDEX(pc);
                       char b[200];
                       std::snprintf(b, sizeof(b), "trainer: character %s (0x%08X): handle %llX:%llX valid %d, ped %s", hn.name, hn.hash,
                                     (unsigned long long)pc.lo, (unsigned long long)pc.hi, A::_IS_PERSISTENT_CHARACTER_VALID(pc) ? 1 : 0,
                                     Valid(ped) ? "exists" : "none");
                       Log(b);
                   }
                   char b[96];
                   std::snprintf(b, sizeof(b), "trainer: %d of %d story characters have a handle here", ok, n);
                   Log(b);
               });
        Action(C::Spawn, "spawn.charinfo", "Log the spawned character", {"_GET_PERSCHAR_PED_INDEX", "GET_ENTITY_COORDS", "GET_ENTITY_MODEL"},
               [this](Ctx& c, Feature&) {
                   char b[220];
                   Ref ped = Valid(lastCharacter_) ? A::_GET_PERSCHAR_PED_INDEX(lastCharacter_) : Ref{};
                   if (!Valid(ped)) { Log("trainer: character ped: none"); return; }
                   Vec3 q = A::GET_ENTITY_COORDS(ped, false), me = A::GET_ENTITY_COORDS(c.ped, false);
                   std::snprintf(b, sizeof(b), "trainer: character ped %llX:%llX model 0x%08X at %.1f %.1f %.1f, %.1f m from the player",
                                 (unsigned long long)ped.lo, (unsigned long long)ped.hi, A::GET_ENTITY_MODEL(ped), q.x, q.y, q.z,
                                 std::sqrt(Dist2(q, me)));
                   Log(b);
               });
        Action(C::Spawn, "spawn.charbring", "Bring the spawned character here", {"_GET_PERSCHAR_PED_INDEX", "SET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) {
                   Ref ped = Valid(lastCharacter_) ? A::_GET_PERSCHAR_PED_INDEX(lastCharacter_) : Ref{};
                   if (Valid(ped)) A::SET_ENTITY_COORDS(ped, Ahead(c), false, false, false, false, -1.0f);
               });
        Action(C::Spawn, "spawn.chardespawn", "Despawn the spawned character", {"_FORCE_DESPAWN_PERSCHAR"}, [this](Ctx&, Feature&) {
            if (Valid(lastCharacter_)) A::_FORCE_DESPAWN_PERSCHAR(lastCharacter_);
        });
        { Feature& sf = Action(C::Spawn, "spawn.clone", "Spawn ped: same model as player", {"GET_ENTITY_MODEL", "GET_ENTITY_COORDS", "GET_ENTITY_FORWARD_VECTOR", "GET_ENTITY_HEADING"},
               [this](Ctx& c, Feature&) { SpawnPed(c, ModelOf(c.ped)); }); sf.scriptCall = true; sf.checked = kSpawnChecked; }
        { Feature& sf = Action(C::Spawn, "spawn.object", "Spawn object: listed model", {"GET_ENTITY_COORDS", "GET_ENTITY_FORWARD_VECTOR"},
               [this](Ctx& c, Feature&) { SpawnObject(c, SelectedModel()); }); sf.scriptCall = true; sf.checked = kSpawnChecked; }
        { Feature& sf = Action(C::Spawn, "spawn.objectcopy", "Spawn object: same model as nearest", {"GET_ENTITY_MODEL", "GET_ENTITY_COORDS", "GET_ENTITY_FORWARD_VECTOR"},
               [this](Ctx& c, Feature&) {
                   auto v = Nearby(c, SHVI_ENTITY_OBJECT, 60.0f, true);
                   if (!v.empty()) SpawnObject(c, ModelOf(v.front()));
                   else Log("trainer: no object to copy");
               }); sf.scriptCall = true; sf.checked = kSpawnChecked; }
        Action(C::Spawn, "spawn.deletepeds", "Delete nearby peds", {"DELETE_PED", "GET_ENTITY_COORDS"}, [this](Ctx& c, Feature&) {
            for (Ref p : Nearby(c, SHVI_ENTITY_PED, Find("world.radius")->f, true)) {
                A::DELETE_PED(shvi_p2u(&p));
            }
        }).guess = true;
        Action(C::Spawn, "spawn.deletevehicles", "Delete nearby vehicles", {"DELETE_VEHICLE", "DOES_ENTITY_EXIST", "GET_ENTITY_COORDS", "SET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) { RemoveVehicles(Nearby(c, SHVI_ENTITY_VEHICLE, Find("world.radius")->f, true)); }).guess = true;

        // ============================================================ TELEPORT
        Action(C::Teleport, "tp.waypoint", "To map waypoint", {"IS_WAYPOINT_ACTIVE", "_GET_WAYPOINT_COORDS", "SET_ENTITY_COORDS", "GET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) {
                   if (!A::IS_WAYPOINT_ACTIVE()) { Log("trainer: no waypoint set"); return; }
                   // The name is a guide's, but the handler (0x1444BE440) reads the waypoint object of the same
                   // manager as IS_WAYPOINT_ACTIVE (0x1474FC268, +0x08) and gives (0, 0, 0) when it holds none.
                   Vec3 w = A::_GET_WAYPOINT_COORDS();
                   Vec3 me = A::GET_ENTITY_COORDS(c.Target(), true);
                   char b[128];
                   std::snprintf(b, sizeof(b), "trainer: waypoint read as (%g, %g, %g)", w.x, w.y, w.z);
                   Log(b);
                   if (w.x == 0.0f && w.y == 0.0f) { Log("trainer: the waypoint has no position yet"); return; }
                   const Vec3 to = V(w.x, w.y, w.z != 0.0f ? w.z : me.z);
                   // Moving the player straight across the map crashed the game (30/11, 16:51): the game's own
                   // teleport, which its scripts use, is asked first; the direct move stays for builds without it.
                   if (!EngineTeleport(c, to)) MoveTo(c, to);
               });
        Action(C::Teleport, "tp.clearwaypoint", "Remove map waypoint", {"SET_WAYPOINT_OFF"}, [](Ctx&, Feature&) { A::SET_WAYPOINT_OFF(); });
        Float(C::Teleport, "tp.step", "Step (m)", {}, 5.0f, 1.0f, 500.0f, 1.0f, [](Ctx&, Feature&) {});
        Action(C::Teleport, "tp.forward", "Step forward", {"GET_ENTITY_FORWARD_VECTOR", "GET_ENTITY_COORDS", "SET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) {
                   float d = Find("tp.step")->f;
                   MoveTo(c, Add(A::GET_ENTITY_COORDS(c.Target(), true), Mul(A::GET_ENTITY_FORWARD_VECTOR(c.Target()), d)));
               });
        Action(C::Teleport, "tp.up", "Step up", {"GET_ENTITY_COORDS", "SET_ENTITY_COORDS"}, [this](Ctx& c, Feature&) {
            MoveTo(c, Add(A::GET_ENTITY_COORDS(c.Target(), true), V(0, 0, Find("tp.step")->f)));
        });
        Action(C::Teleport, "tp.down", "Step down", {"GET_ENTITY_COORDS", "SET_ENTITY_COORDS"}, [this](Ctx& c, Feature&) {
            MoveTo(c, Add(A::GET_ENTITY_COORDS(c.Target(), true), V(0, 0, -Find("tp.step")->f)));
        });
        Int(C::Teleport, "tp.slot", "Slot", {}, 1, 1, kSlots, 1, [](Ctx&, Feature&) {});
        Action(C::Teleport, "tp.save", "Save position to slot", {"GET_ENTITY_COORDS", "GET_ENTITY_HEADING"}, [this](Ctx& c, Feature&) {
            Slot& s = slots_[Find("tp.slot")->i - 1];
            s.pos = A::GET_ENTITY_COORDS(c.Target(), true);
            s.heading = A::GET_ENTITY_HEADING(c.Target());
            s.used = true;
        });
        Action(C::Teleport, "tp.load", "Go to slot", {"SET_ENTITY_COORDS", "SET_ENTITY_HEADING"}, [this](Ctx& c, Feature&) {
            const Slot& s = slots_[Find("tp.slot")->i - 1];
            if (!s.used) { Log("trainer: slot is empty"); return; }
            MoveTo(c, s.pos);
            A::SET_ENTITY_HEADING(c.Target(), s.heading);
        });
        Float(C::Teleport, "tp.x", "X", {}, 0.0f, -20000.0f, 20000.0f, 10.0f, [](Ctx&, Feature&) {});
        Float(C::Teleport, "tp.y", "Y", {}, 0.0f, -20000.0f, 20000.0f, 10.0f, [](Ctx&, Feature&) {});
        Float(C::Teleport, "tp.z", "Z", {}, 50.0f, -500.0f, 5000.0f, 5.0f, [](Ctx&, Feature&) {});
        Action(C::Teleport, "tp.go", "Go to X Y Z", {"SET_ENTITY_COORDS"}, [this](Ctx& c, Feature&) {
            MoveTo(c, V(Find("tp.x")->f, Find("tp.y")->f, Find("tp.z")->f));
        });
        Action(C::Teleport, "tp.undo", "Undo last teleport", {"GET_ENTITY_COORDS", "SET_ENTITY_COORDS"}, [](Ctx& c, Feature&) {
            if (!haveUndo_) { Log("trainer: no teleport to undo yet"); return; }
            MoveTo(c, undoPos_);  // remembers where it left from: a second undo goes back again
        });
        Action(C::Teleport, "tp.fill", "Copy current position to X Y Z", {"GET_ENTITY_COORDS"}, [this](Ctx& c, Feature&) {
            Vec3 p = A::GET_ENTITY_COORDS(c.Target(), true);
            Find("tp.x")->f = p.x; Find("tp.y")->f = p.y; Find("tp.z")->f = p.z;
        });
        Action(C::Teleport, "tp.streamed", "Go to X Y Z (engine teleport, loads the area)", {"START_PLAYER_TELEPORT", "GET_PLAYER_INDEX", "GET_ENTITY_HEADING"},
               [this](Ctx& c, Feature&) {
                   A::START_PLAYER_TELEPORT(A::GET_PLAYER_INDEX(), V(Find("tp.x")->f, Find("tp.y")->f, Find("tp.z")->f),
                                            A::GET_ENTITY_HEADING(c.ped), false, false, false, false, false, false);
               }).guess = true;  // six flags, their meaning is not known; all false
        Action(C::Teleport, "tp.streamedstop", "Cancel engine teleport", {"STOP_PLAYER_TELEPORT"}, [](Ctx&, Feature&) { A::STOP_PLAYER_TELEPORT(); });
        Float(C::Teleport, "tp.heading", "Heading (degrees)", {"SET_ENTITY_HEADING"}, 0.0f, 0.0f, 359.0f, 15.0f,
              [](Ctx& c, Feature& f) { A::SET_ENTITY_HEADING(c.Target(), f.f * kDegToRad); });  // radians on both sides: the getter is atan2 folded into [0, 2pi) (0x142084FA0), the setter wraps with pi and 2pi (0x143C27550)
        // Kerosene's noclip (src/noclip.cpp, 0.10): the flown entity (your vehicle, or you) is frozen, has no collision,
        // faces the camera and is placed every frame at a position kept here, so the game cannot pull it back. WASD move
        // where the camera looks, Space/E up, Ctrl/Q down, Shift fast, Alt slow; pad: left stick, triggers. Invincible
        // and see-through while flying, and until landing after switching off.
        Toggle(C::Teleport, "tp.noclip", "No-clip (fly through things, on foot)",
               {"VI_PLAYER_TELEPORT", "SET_ENTITY_VELOCITY", "GET_ENTITY_COORDS", "GET_GAMEPLAY_CAM_ROT", "DOES_ENTITY_EXIST"},
               Hold::Frame, [this](Ctx& c, Feature& f) {
                   if (!f.on && !FeatureOn("player.fly") && !FeatureOn("cam.freecam")) MoverRelease(c.nowMs);
               })
            .tick = [this](Ctx& c, Feature&) { NoclipFly(c); };
        Float(C::Teleport, "tp.noclipspeed", "No-clip speed (x 10 m/s)", {}, 1.0f, 0.1f, 10.0f, 0.1f, [](Ctx&, Feature&) {});
        // Kerosene 0.9 (MIT, src/freecam.cpp): Detached Freecam, Ghost Observer, Move Player to Camera. Kerosene's
        // script camera is made with CREATE_CAMERA, which ended the game from our thread (02/12, see fpcam), so this is
        // Kerosene's own fallback mode: the camera is an invisible player flown through things, put back where it started
        // on exit. The flight is the No-clip mover (M0's teleport), so it is as safe as No-clip.
        Toggle(C::Teleport, "cam.freecam", "Detached freecam (you go back on exit)",
               {"VI_PLAYER_TELEPORT", "SET_ENTITY_VELOCITY", "GET_ENTITY_COORDS", "GET_GAMEPLAY_CAM_ROT", "DOES_ENTITY_EXIST"},
               Hold::Frame, [this](Ctx& c, Feature& f) { FreecamSwitch(c, f.on); })
            .tick = [this](Ctx& c, Feature&) { if (!FeatureOn("tp.noclip")) NoclipFly(c); };  // one mover a frame
        Toggle(C::Teleport, "cam.ghost", "Ghost observer (frozen look, invisible, ignored, freecam)",
               {"VI_PLAYER_TELEPORT", "SET_ENTITY_VELOCITY", "GET_ENTITY_COORDS", "GET_GAMEPLAY_CAM_ROT", "DOES_ENTITY_EXIST"},
               Hold::Frame, [this](Ctx& c, Feature& f) { GhostSwitch(c, f.on); });
        Action(C::Teleport, "cam.movetocam", "Move player to camera", {"VI_PLAYER_TELEPORT", "GET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) {
                   if (!FeatureOn("cam.freecam")) { Notify("Freecam is off"); return; }
                   freecamStart_ = A::GET_ENTITY_COORDS(c.ped, true);  // Kerosene: in no-clip mode the camera is you: stay here
                   freecamStay_ = true;
                   Set("cam.freecam", false);
                   if (FeatureOn("cam.ghost")) Set("cam.ghost", false);
                   Notify("Moved to the camera");
               });

        // ============================================================ TIME
        Int(C::Time, "time.hour", "Hour", {"SET_CLOCK_TIME", "GET_CLOCK_MINUTES"}, 12, 0, 23, 1,
            [](Ctx&, Feature& f) { A::SET_CLOCK_TIME(f.i, A::GET_CLOCK_MINUTES(), 0, false); });
        Int(C::Time, "time.minute", "Minute", {"SET_CLOCK_TIME", "GET_CLOCK_HOURS"}, 0, 0, 59, 5,
            [](Ctx&, Feature& f) { A::SET_CLOCK_TIME(A::GET_CLOCK_HOURS(), f.i, 0, false); });
        Action(C::Time, "time.plus1", "Forward one hour", {"ADD_TO_CLOCK_TIME"}, [](Ctx&, Feature&) { A::ADD_TO_CLOCK_TIME(1, 0, 0); });
        Action(C::Time, "time.minus1", "Back one hour", {"SET_CLOCK_TIME", "GET_CLOCK_HOURS", "GET_CLOCK_MINUTES"}, [](Ctx&, Feature&) {
            A::SET_CLOCK_TIME((A::GET_CLOCK_HOURS() + 23) % 24, A::GET_CLOCK_MINUTES(), 0, false);
        });
        ChoiceList(C::Time, "time.preset", "Preset", {"SET_CLOCK_TIME"}, {"Dawn 06:00", "Morning 09:00", "Noon 12:00", "Afternoon 16:00", "Dusk 19:30", "Midnight 00:00"},
                   [](Ctx&, Feature& f) {
                       static const int hm[][2] = {{6, 0}, {9, 0}, {12, 0}, {16, 0}, {19, 30}, {0, 0}};
                       A::SET_CLOCK_TIME(hm[f.i][0], hm[f.i][1], 0, false);
                   });
        // 2026-12-10: PAUSE_CLOCK faulted every call in game 1.0.2.1 under VODKA (an access violation in the title, about
        // once a second while on). The clock is held instead: the time it showed when switched on is set back each interval.
        Toggle(C::Time, "time.pause", "Freeze clock", {"SET_CLOCK_TIME", "GET_CLOCK_HOURS", "GET_CLOCK_MINUTES"}, Hold::Interval,
               [this](Ctx&, Feature& f) {
                   if (!f.on) { clockHeld_ = -1; return; }
                   const int now = A::GET_CLOCK_HOURS() * 60 + A::GET_CLOCK_MINUTES();
                   if (clockHeld_ < 0) clockHeld_ = now;
                   else if (const int ahead = (now - clockHeld_ + 1440) % 1440; ahead >= 1 && ahead <= 3)
                       A::SET_CLOCK_TIME(clockHeld_ / 60, clockHeld_ % 60, 0, false);  // the clock ran on: back
                   else if (ahead) clockHeld_ = now;  // the time was set (Hour, Minute, a preset): hold that instead
               });
        // Above 1 the game combines time scales with a maximum only in its "max mode" (Menyoo's SetTimeScale; the core's
        // VI_TIME_SCALE_MAX_MODE): written while a speed above 1 is in use, cleared otherwise. Without the core, 1 at most.
        Float(C::Time, "time.scale", "Game speed", {"SET_TIME_SCALE"}, 1.0f, 0.05f, 2.0f, 0.05f, [this](Ctx&, Feature& f) {
            gameSpeed_ = f.f;
            ApplyGameSpeed(bulletTime_ ? 0.35f : f.f);
        });
        Toggle(C::Time, "time.holdscale", "Hold game speed", {"SET_TIME_SCALE"}, Hold::Frame, [this](Ctx&, Feature& f) {
            if (!f.on) gameSpeed_ = 1.0f;
            ApplyGameSpeed(bulletTime_ ? 0.35f : f.on ? Find("time.scale")->f : 1.0f);
        });
        // Menyoo's bullet time on aim (FRO Trainer v0.6.0): the game slowed while the player aims (0.35), then back to the
        // speed wanted. The held speed keeps the slow motion while bullet time is on (one writer: ApplyGameSpeed).
        { Feature& f = Toggle(C::Time, "time.bullettime", "Bullet time while aiming", {"SET_TIME_SCALE", "IS_PLAYER_FREE_AIMING", "GET_PLAYER_INDEX"},
                              Hold::Frame, [this](Ctx&, Feature& self) {
                                  const bool aiming = self.on && A::IS_PLAYER_FREE_AIMING(A::GET_PLAYER_INDEX());
                                  if (aiming == bulletTime_) return;
                                  bulletTime_ = aiming;
                                  ApplyGameSpeed(aiming ? 0.35f : SpeedWanted());
                              });
          f.guess = true; }
        Toggle(C::Time, "time.sync", "Follow system clock", {"SET_CLOCK_TIME"}, Hold::Interval, [](Ctx&, Feature& f) {
            if (!f.on) return;
            std::time_t t = std::time(nullptr);
            std::tm lt{};
#if defined(_WIN32)
            localtime_s(&lt, &t);
#else
            localtime_r(&t, &lt);
#endif
            A::SET_CLOCK_TIME(lt.tm_hour, lt.tm_min, lt.tm_sec, false);
        });

        // ============================================================ WEATHER
        Choice(C::Weather, "weather.type", "Weather", {"SET_WEATHER_TYPE"}, kWeatherTypes, [](Ctx&, Feature& f) {
            // (hash, bool, bool, bool, transition seconds, bool, bool). (h, 1, 1, 0, 0, 0, 1) is the form scripts use most
            // (34 of 55 literal call sites); the earlier (1, 0, 1, 0, 0, 0) had no readable effect in game (run 33).
            std::uint32_t h = HashAt(kWeatherTypes, f.i);
            if (h) A::SET_WEATHER_TYPE(h, true, true, false, 0.0f, false, true);
        }).checked = "2026-11-26: each type gives its own weather read-back (SUNNY 0x57F53C65, OVERCAST 0x5EBC0DF0, FOG 0x9033FF87)";
        // The getter reports a different hash than the one set (above): it names the weather the game resolves to.
        Toggle(C::Weather, "weather.hold", "Hold selected weather", {"SET_WEATHER_TYPE"}, Hold::Interval, [this](Ctx&, Feature& f) {
            std::uint32_t h = HashAt(kWeatherTypes, Find("weather.type")->i);
            if (f.on && h) A::SET_WEATHER_TYPE(h, true, true, false, 0.0f, false, true);
        }).checked = "2026-11-26: same call as Weather, re-applied";
        Action(C::Weather, "weather.random", "Random weather", {"SET_RANDOM_WEATHER_TYPE"}, [](Ctx&, Feature&) { A::SET_RANDOM_WEATHER_TYPE(false, false); });
        Action(C::Weather, "weather.clear", "Clear weather override", {"CLEAR_OVERRIDE_WEATHER", "CLEAR_WEATHER_TYPE_PERSIST"}, [](Ctx&, Feature&) {
            A::CLEAR_OVERRIDE_WEATHER();
            A::CLEAR_WEATHER_TYPE_PERSIST();
        });
        Float(C::Weather, "weather.rain", "Rain level", {"SET_RAIN"}, 0.0f, 0.0f, 1.0f, 0.1f, [](Ctx&, Feature& f) { A::SET_RAIN(f.f); }).guess = true;  // no readable effect in game: GET_RAIN_LEVEL stayed 0 for 36 s (runs 33, 52)
        Float(C::Weather, "weather.wind", "Wind speed", {"SET_WIND_SPEED"}, 0.0f, 0.0f, 12.0f, 0.5f, [](Ctx&, Feature& f) { A::SET_WIND_SPEED(f.f); }).guess = true;  // no readable effect in game: GET_WIND_SPEED kept its own slow drift (runs 33, 52)
        Float(C::Weather, "weather.winddir", "Wind direction", {"SET_WIND_DIRECTION"}, 0.0f, 0.0f, 6.28f, 0.2f, [](Ctx&, Feature& f) { A::SET_WIND_DIRECTION(f.f); });

        // ============================================================ WORLD
        Float(C::World, "world.traffic", "Traffic density", {}, 1.0f, 0.0f, 3.0f, 0.1f, [](Ctx&, Feature&) {});
        Toggle(C::World, "world.holdtraffic", "Apply traffic density",
               {"SET_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME", "SET_RANDOM_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME", "SET_PARKED_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME"},
               Hold::Frame, [this](Ctx&, Feature& f) {
                   if (!f.on) return;
                   float d = Find("world.traffic")->f;
                   A::SET_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME(d);
                   A::SET_RANDOM_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME(d);
                   A::SET_PARKED_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME(d);
               });
        Float(C::World, "world.peds", "Pedestrian density", {}, 1.0f, 0.0f, 3.0f, 0.1f, [](Ctx&, Feature&) {});
        Toggle(C::World, "world.holdpeds", "Apply pedestrian density",
               {"SET_PED_DENSITY_MULTIPLIER_THIS_FRAME", "SET_SCENARIO_PED_DENSITY_MULTIPLIER_THIS_FRAME"}, Hold::Frame,
               [this](Ctx&, Feature& f) {
                   if (!f.on) return;
                   float d = Find("world.peds")->f;
                   A::SET_PED_DENSITY_MULTIPLIER_THIS_FRAME(d);
                   A::SET_SCENARIO_PED_DENSITY_MULTIPLIER_THIS_FRAME(d);
               });
        Toggle(C::World, "world.flee", "Everyone flees from player", {"SET_ALL_RANDOM_PEDS_FLEE_THIS_FRAME"}, Hold::Frame,
               [](Ctx& c, Feature& f) {
                   if (f.on) A::SET_ALL_RANDOM_PEDS_FLEE_THIS_FRAME(c.ped);
               });
        Toggle(C::World, "world.holdambient", "Apply pedestrian density to ambient peds too", {"_SET_AMBIENT_PED_DENSITY_MULTIPLIER_THIS_FRAME"}, Hold::Frame,
               [this](Ctx&, Feature& f) {
                   if (f.on) A::_SET_AMBIENT_PED_DENSITY_MULTIPLIER_THIS_FRAME(Find("world.peds")->f);
               });
        Float(C::World, "world.radius", "Radius (m)", {}, 30.0f, 5.0f, 300.0f, 5.0f, [](Ctx&, Feature&) {});
        Action(C::World, "world.cleararea", "Clear area", {"CLEAR_AREA", "GET_ENTITY_COORDS"}, [this](Ctx& c, Feature&) {
            // The last argument is a bit mask of what to clear (0x145A9A300 hands it to the query): 0 clears nothing
            // (runs 33, 52). 0x0B5C0583 is the mask shipped scripts pass most often (44 of 150 literal call sites).
            // Capped at 80 m, the radius confirmed in run 54: the game froze (no frame for 20 s) around a clear on
            // 2026-12-06 with the radius allowed up to 300 m.
            const float r = std::min(Find("world.radius")->f, 80.0f);
            A::CLEAR_AREA(A::GET_ENTITY_COORDS(c.ped, true), r, 0x0B5C0583);
            if (Find("world.radius")->f > 80.0f) Notify("Clear area works up to 80 m: cleared 80 m around you.");
        });  // confirmed in game with this mask (run 54: 4 vehicles within 80 m -> 0); what each bit clears is not known
        Action(C::World, "world.killpeds", "Kill nearby pedestrians", {"SET_ENTITY_HEALTH", "GET_ENTITY_COORDS"}, [this, none](Ctx& c, Feature&) {
            for (const Ref& p : Nearby(c, SHVI_ENTITY_PED, Find("world.radius")->f, true)) A::SET_ENTITY_HEALTH(p, 0, none, false, false);
        });
        Action(C::World, "world.revive", "Revive dead pedestrians nearby", {"RESURRECT_PED", "IS_ENTITY_DEAD", "GET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) {
                   int n = 0;
                   for (const Ref& p : Nearby(c, SHVI_ENTITY_PED, Find("world.radius")->f, true))
                       if (A::IS_ENTITY_DEAD(p)) {
                           A::RESURRECT_PED(p);
                           ++n;
                       }
                   Notify(n ? "Revived nearby people" : "Nobody dead nearby");
               })
            .guess = true;
        // There is no native for the player's balance. SET_PED_MONEY sets the cash a ped carries (a u16 on a ped
        // component, so at most 65535): the idea is to rob or kill the ped and collect it. Tried in game: it faults and the game froze.
        Int(C::World, "world.pedcash", "Cash to put on nearby peds", {}, 65000, 1000, 65000, 1000, [](Ctx&, Feature&) {});
        Action(C::World, "world.givepedcash", "Put cash on nearby pedestrians", {"SET_PED_MONEY", "GET_ENTITY_COORDS"}, [this](Ctx& c, Feature&) {
            int n = 0;
            for (const Ref& p : Nearby(c, SHVI_ENTITY_PED, Find("world.radius")->f, true)) {
                A::SET_PED_MONEY(p, Find("world.pedcash")->i);
                ++n;
            }
            Log("trainer: cash set on " + std::to_string(n) + " pedestrians");
        }).blocked = "SET_PED_MONEY faulted on 22 of 34 peds and froze the game (2026-11-29)";
        // Deleting takes the address of a 16-byte reference and clears it (0x144AB70F0). The player's own
        // vehicle was not removed in run 55; these work on the entities around the player instead.
        Action(C::World, "world.deletevehicles", "Delete nearby vehicles", {"DELETE_VEHICLE", "DOES_ENTITY_EXIST", "GET_ENTITY_COORDS", "SET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) { RemoveVehicles(Nearby(c, SHVI_ENTITY_VEHICLE, Find("world.radius")->f, true)); }).guess = true;  // the delete alone had no effect in run 56 (4 asked, 4 still there): RemoveVehicle moves what stays
        { Feature& df = Action(C::World, "world.deletepeds", "Delete nearby pedestrians", {"DELETE_PED", "SET_ENTITY_AS_MISSION_ENTITY", "GET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) {
                   int n = 0;
                   for (Ref p : Nearby(c, SHVI_ENTITY_PED, Find("world.radius")->f, true)) {
                       A::SET_ENTITY_AS_MISSION_ENTITY(p, true, true);
                       A::DELETE_PED(shvi_p2u(&p));
                       ++n;
                   }
                   char b[80];
                   std::snprintf(b, sizeof(b), "trainer: asked to delete %d pedestrians", n);
                   Log(b);
               });
          df.blocked = "faulted 56 times on 92 pedestrians and then crashed the game (run 56)"; }
        Action(C::World, "world.freezepeds", "Stop nearby pedestrians", {"CLEAR_PED_TASKS_IMMEDIATELY", "GET_ENTITY_COORDS"}, [this](Ctx& c, Feature&) {
            for (const Ref& p : Nearby(c, SHVI_ENTITY_PED, Find("world.radius")->f, true)) A::CLEAR_PED_TASKS_IMMEDIATELY(p, false, false);
        });
        Action(C::World, "world.explodevehicles", "Explode nearby vehicles", {"EXPLODE_VEHICLE", "GET_ENTITY_COORDS"}, [this, none](Ctx& c, Feature&) {
            for (const Ref& v : Nearby(c, SHVI_ENTITY_VEHICLE, Find("world.radius")->f, true)) A::EXPLODE_VEHICLE(v, true, false, none);
        });
        Action(C::World, "world.repairvehicles", "Repair nearby vehicles", {"SET_VEHICLE_FIXED", "GET_ENTITY_COORDS"}, [this](Ctx& c, Feature&) {
            for (const Ref& v : Nearby(c, SHVI_ENTITY_VEHICLE, Find("world.radius")->f, false)) A::SET_VEHICLE_FIXED(v);
        });
        Action(C::World, "world.launchvehicles", "Launch nearby vehicles", {"SET_ENTITY_VELOCITY", "GET_ENTITY_COORDS"}, [this](Ctx& c, Feature&) {
            for (const Ref& v : Nearby(c, SHVI_ENTITY_VEHICLE, Find("world.radius")->f, true)) A::SET_ENTITY_VELOCITY(v, V(0, 0, 25.0f));
        });
        Int(C::World, "world.explosiontype", "Explosion type", {}, 0, 0, 80, 1, [](Ctx&, Feature&) {});
        Action(C::World, "world.explosion", "Explosion ahead", {"ADD_EXPLOSION", "GET_ENTITY_COORDS", "GET_ENTITY_FORWARD_VECTOR"},
               [this](Ctx& c, Feature&) {
                   Vec3 p = Add(A::GET_ENTITY_COORDS(c.ped, true), Mul(A::GET_ENTITY_FORWARD_VECTOR(c.ped), 12.0f));
                   A::ADD_EXPLOSION(p, Find("world.explosiontype")->i, 1.0f, true, false, 1.0f);
               });
        ChoiceList(C::World, "world.gravity", "Gravity level", {"SET_GRAVITY_LEVEL"}, {"Normal", "Low", "Very low", "None"},
                   [](Ctx&, Feature& f) { A::SET_GRAVITY_LEVEL(f.i); });
        // SET_GAME_PAUSED stops the scripts this runs on, so nothing could switch it off again (ScriptHook VI, 2026-12-06).
        // Game speed 0 stops the world and leaves the scripts running.
        Toggle(C::World, "world.pause", "Pause game (freeze the world)", {"SET_TIME_SCALE"}, Hold::Frame, [this](Ctx&, Feature& f) {
            Feature* hold = Find("time.holdscale");
            A::SET_TIME_SCALE(f.on ? 0.0f : hold && hold->on ? Find("time.scale")->f : 1.0f);
        });

        Action(C::World, "world.stopfires", "Put out fires nearby", {"STOP_FIRE_IN_RANGE", "GET_ENTITY_COORDS"}, [this](Ctx& c, Feature&) {
            A::STOP_FIRE_IN_RANGE(A::GET_ENTITY_COORDS(c.ped, true), Find("world.radius")->f);
        });
        Toggle(C::World, "world.nocops", "No random police", {"SET_CREATE_RANDOM_COPS"}, Hold::Interval,
               [](Ctx&, Feature& f) { A::SET_CREATE_RANDOM_COPS(!f.on); });
        Toggle(C::World, "world.notrains", "No random trains", {"SET_RANDOM_TRAINS"}, Hold::Interval,
               [](Ctx&, Feature& f) { A::SET_RANDOM_TRAINS(!f.on); });
        Toggle(C::World, "world.noboats", "No random boats", {"SET_RANDOM_BOATS"}, Hold::Interval,
               [](Ctx&, Feature& f) { A::SET_RANDOM_BOATS(!f.on); });

        // Nitrous gta6-larp-trainer (GPL-3.0, vendor/shvi/samples/trainer/trainer.hpp world.protectpeds): some builds
        // crash in the game's ped-death clean-up whenever a pedestrian dies; holding every ped within 80 m invincible
        // keeps them out of that path. It protects mission peds too: switch it off for a mission that needs one to die.
        Toggle(C::World, "world.protectpeds", "Protect nearby peds (anti-crash)", {"SET_ENTITY_INVINCIBLE", "GET_ENTITY_COORDS"},
               Hold::Interval, [this](Ctx& c, Feature& f) {
                   if (!f.on) return;
                   for (const Ref& p : Nearby(c, SHVI_ENTITY_PED, 80.0f, true)) A::SET_ENTITY_INVINCIBLE(p, true);
               })
            .guess = true;

        // ============================================================ MISC
        {
            // First-person view (fpcam above): our script camera rides on the player and turns with the
            // gameplay camera, which still aims and moves as before.
            Feature& fp = Toggle(C::Misc, "misc.firstperson", "First-person view",
                                 {"SET_CAM_ACTIVE", "SET_CAM_ROT", "SET_CAM_FOV", "SET_CAM_NEAR_CLIP", "ATTACH_CAM_TO_ENTITY",
                                  "DOES_CAM_EXIST", "IS_CAM_RENDERING", "GET_GAMEPLAY_CAM_ROT", "IS_ENTITY_DEAD"},
                                 Hold::Frame, [this](Ctx& c, Feature& f) {
                                     if (f.on) f.on = StartFirstPerson(c);
                                     else StopFirstPerson("switched off");
                                 });
            fp.tick = [this](Ctx& c, Feature& f) {
                if (!StepFirstPerson(c)) f.on = false;
            };
            fp.guess = true;  // rotation order 2 is GTA V's, and the eye offset is not measured in this game yet
            // 02/12 11:53:16, eikkapine: the game ended 0.5 s after the switch, before the trainer logged anything
            // more, with no crash report (no handler ran: a fail-fast, most likely). So the camera was being made
            // (CreateCamera entered past its script-window test, under the script lock). Making engine objects from
            // the tick thread outside the scripts' window is what broke ped creation too (runs 10-15).
            fp.blocked = "making the camera from the trainer's thread ended the game (02/12)";
        }
        // Visuals, from Kerosene 0.9 (MIT, src/visuals.cpp): see BuildOverlay.
        Toggle(C::Misc, "vis.peds", "ESP: people (boxes, distance)", {"GET_SCREEN_COORD_FROM_WORLD_COORD", "IS_PED_IN_COMBAT"}, Hold::None, [](Ctx&, Feature&) {});
        Toggle(C::Misc, "vis.vehicles", "ESP: vehicles", {"GET_SCREEN_COORD_FROM_WORLD_COORD", "GET_ENTITY_HEADING"}, Hold::None, [](Ctx&, Feature&) {});
        Toggle(C::Misc, "vis.health", "ESP: health bars", {"GET_ENTITY_HEALTH", "GET_ENTITY_MAX_HEALTH"}, Hold::None, [](Ctx&, Feature&) {}).on = true;
        Toggle(C::Misc, "vis.tracers", "ESP: tracers", {}, Hold::None, [](Ctx&, Feature&) {});
        Toggle(C::Misc, "vis.arrows", "ESP: arrows to hostiles off screen", {}, Hold::None, [](Ctx&, Feature&) {}).on = true;
        Float(C::Misc, "vis.distance", "ESP and radar range (m)", {}, 100.0f, 20.0f, 400.0f, 10.0f, [](Ctx&, Feature&) {});
        Toggle(C::Misc, "vis.radar", "Mini radar", {"GET_GAMEPLAY_CAM_ROT"}, Hold::None, [](Ctx&, Feature&) {});
        Toggle(C::Misc, "vis.info", "Info panel (position, heading, speed, FPS)", {"GET_ENTITY_SPEED", "GET_ENTITY_HEADING"}, Hold::None, [](Ctx&, Feature&) {});
        Toggle(C::Misc, "vis.fps", "FPS counter", {}, Hold::None, [](Ctx&, Feature&) {});
        Float(C::Misc, "misc.fpfov", "First-person field of view", {}, 80.0f, 60.0f, 100.0f, 5.0f, [](Ctx&, Feature&) {});
        Float(C::Misc, "misc.fpheight", "First-person eye height (m)", {}, 0.65f, 0.30f, 0.95f, 0.05f, [](Ctx&, Feature&) {});
        Float(C::Misc, "misc.camshake", "Camera shake", {"SET_GAMEPLAY_CAM_SHAKE_AMPLITUDE"}, 0.0f, 0.0f, 5.0f, 0.25f,
              [](Ctx&, Feature& f) { A::SET_GAMEPLAY_CAM_SHAKE_AMPLITUDE(f.f); });
        Action(C::Misc, "misc.stopshake", "Stop camera shake", {"STOP_GAMEPLAY_CAM_SHAKING"},
               [](Ctx&, Feature&) { A::STOP_GAMEPLAY_CAM_SHAKING(true); });
        Action(C::Misc, "misc.clearfx", "Clear screen effects", {"ANIMPOSTFX_STOP_ALL", "CLEAR_TIMECYCLE_MODIFIER"}, [](Ctx&, Feature&) {
            A::ANIMPOSTFX_STOP_ALL();
            A::CLEAR_TIMECYCLE_MODIFIER();
        });
        Float(C::Misc, "misc.tcstrength", "Colour filter strength", {"SET_TIMECYCLE_MODIFIER_STRENGTH"}, 1.0f, 0.0f, 2.0f, 0.1f,
              [](Ctx&, Feature& f) { A::SET_TIMECYCLE_MODIFIER_STRENGTH(f.f); });
        Action(C::Misc, "misc.radionext", "Next radio station", {"SKIP_RADIO_FORWARD"}, [](Ctx&, Feature&) { A::SKIP_RADIO_FORWARD(); });
        Action(C::Misc, "misc.logpos", "Log position", {"GET_ENTITY_COORDS", "GET_ENTITY_HEADING"}, [](Ctx& c, Feature&) {
            Vec3 p = A::GET_ENTITY_COORDS(c.Target(), true);
            char b[128];
            std::snprintf(b, sizeof(b), "trainer: position %.3f, %.3f, %.3f heading %.1f deg", p.x, p.y, p.z, A::GET_ENTITY_HEADING(c.Target()) * kRadToDeg);
            Log(b);
        });
        Action(C::Misc, "misc.logcash", "Log cash carried (me and nearest ped)", {"GET_PED_MONEY", "GET_ENTITY_COORDS"}, [](Ctx& c, Feature&) {
            auto near = Nearby(c, SHVI_ENTITY_PED, 30.0f, true);
            std::string m = "trainer: cash carried: me " + std::to_string(A::GET_PED_MONEY(c.ped));
            m += near.empty() ? ", no ped within 30 m" : ", nearest ped " + std::to_string(A::GET_PED_MONEY(near[0]));
            Log(m);
        });
        Action(C::Misc, "misc.logmodel", "Log model of player and vehicle", {"GET_ENTITY_MODEL"}, [](Ctx& c, Feature&) {
            char b[128];
            std::snprintf(b, sizeof(b), "trainer: ped model 0x%llX, vehicle model 0x%llX (64-bit keys: use these in trainer_models.txt)",
                          static_cast<unsigned long long>(ModelOf(c.ped)), static_cast<unsigned long long>(c.inVehicle ? ModelOf(c.veh) : 0));
            Log(b);
        });
        Action(C::Misc, "misc.character", "Log current character", {"VI_GET_PLAYER_CHARACTER_HASH", "GET_PLAYER_INDEX"}, [](Ctx&, Feature&) {
            std::uint32_t h = static_cast<std::uint32_t>(A::VI_GET_PLAYER_CHARACTER_HASH(A::GET_PLAYER_INDEX()));
            const char* who = h == HashName32("jason") ? "jason" : h == HashName32("lucia") ? "lucia" : "other";
            char b[96];
            std::snprintf(b, sizeof(b), "trainer: playing as %s (0x%08X)", who, h);
            Log(b);
        });
        // Read-only: logs what the getters return, each only if its native is bound. For checking names in a run.
        Action(C::Misc, "misc.probe", "Log a read-only probe of the player", {"GET_ENTITY_COORDS"}, [this](Ctx& c, Feature&) {
            auto has = [this](const char* n) { return exists_(n); };
            char b[256];
            Vec3 p = A::GET_ENTITY_COORDS(c.ped, true);
            std::snprintf(b, sizeof(b), "trainer: probe pos %.2f %.2f %.2f", p.x, p.y, p.z);
            Log(b);
            if (has("GET_ENTITY_HEALTH") && has("GET_ENTITY_MAX_HEALTH")) {
                std::snprintf(b, sizeof(b), "trainer: probe health %d / %d", A::GET_ENTITY_HEALTH(c.ped), A::GET_ENTITY_MAX_HEALTH(c.ped, false));
                Log(b);
            }
            if (has("VI_GET_SECONDARY_PLAYER_PED")) {
                Ref o = A::VI_GET_SECONDARY_PLAYER_PED();
                if (!Valid(o)) Log("trainer: probe second character: none");
                else {
                    Vec3 q = A::GET_ENTITY_COORDS(o, false);
                    std::snprintf(b, sizeof(b), "trainer: probe second character: %s the player ped, model 0x%08X, at %.1f %.1f %.1f",
                                  (o.lo == c.ped.lo && o.hi == c.ped.hi) ? "IS" : "is NOT", has("GET_ENTITY_MODEL") ? A::GET_ENTITY_MODEL(o) : 0, q.x, q.y, q.z);
                    Log(b);
                }
            }
            if (has("VI_GET_PLAYER_SPECIAL_ABILITY_AMOUNT") && has("IS_SPECIAL_ABILITY_ACTIVE") && has("IS_SPECIAL_ABILITY_ENABLED")) {
                std::snprintf(b, sizeof(b), "trainer: probe ability 0: amount %.3f enabled %d active %d | ability 1: amount %.3f enabled %d active %d",
                              A::VI_GET_PLAYER_SPECIAL_ABILITY_AMOUNT(c.ped, 0), A::IS_SPECIAL_ABILITY_ENABLED(c.ped, 0) ? 1 : 0,
                              A::IS_SPECIAL_ABILITY_ACTIVE(c.ped, 0) ? 1 : 0, A::VI_GET_PLAYER_SPECIAL_ABILITY_AMOUNT(c.ped, 1),
                              A::IS_SPECIAL_ABILITY_ENABLED(c.ped, 1) ? 1 : 0, A::IS_SPECIAL_ABILITY_ACTIVE(c.ped, 1) ? 1 : 0);
                Log(b);
            }
            if (has("VI_GET_PLAYER_CHARACTER_HASH")) {
                std::snprintf(b, sizeof(b), "trainer: probe player character 0x%08X, player model 0x%08X", A::VI_GET_PLAYER_CHARACTER_HASH(0),
                              has("GET_ENTITY_MODEL") ? A::GET_ENTITY_MODEL(c.ped) : 0);
                Log(b);
            }
            if (has("GET_PLAYER_WANTED_LEVEL")) {
                std::snprintf(b, sizeof(b), "trainer: probe wanted level %d", A::GET_PLAYER_WANTED_LEVEL(c.ped));
                Log(b);
            }
            if (has("GET_CLOCK_HOURS") && has("GET_CLOCK_MINUTES")) {
                std::snprintf(b, sizeof(b), "trainer: probe clock %02d:%02d", A::GET_CLOCK_HOURS(), A::GET_CLOCK_MINUTES());
                Log(b);
            }
            if (has("GET_ENTITY_HEADING") && has("GET_ENTITY_SPEED")) {
                float hd = A::GET_ENTITY_HEADING(c.ped);
                std::snprintf(b, sizeof(b), "trainer: probe heading %.3f rad (%.1f deg) speed %.2f", hd, hd * kRadToDeg, A::GET_ENTITY_SPEED(c.ped));
                Log(b);
            }
            if (has("GET_ENTITY_FORWARD_VECTOR")) {
                Vec3 f = A::GET_ENTITY_FORWARD_VECTOR(c.ped);
                std::snprintf(b, sizeof(b), "trainer: probe forward %.3f %.3f %.3f (length %.3f)", f.x, f.y, f.z, std::sqrt(f.x * f.x + f.y * f.y + f.z * f.z));
                Log(b);
            }
            if (has("GET_ENTITY_MODEL")) {
                std::snprintf(b, sizeof(b), "trainer: probe ped model 0x%08X", A::GET_ENTITY_MODEL(c.ped));
                Log(b);
            }
            if (has("GET_PLAYER_INDEX")) {
                int idx = A::GET_PLAYER_INDEX();
                std::snprintf(b, sizeof(b), "trainer: probe player index %d", idx);
                Log(b);
                if (has("VI_GET_PLAYER_CHARACTER_HASH")) {
                    std::uint32_t h = static_cast<std::uint32_t>(A::VI_GET_PLAYER_CHARACTER_HASH(idx));
                    std::snprintf(b, sizeof(b), "trainer: probe character 0x%08X (%s)", h, h == HashName32("jason") ? "jason" : h == HashName32("lucia") ? "lucia" : "other");
                    Log(b);
                }
                if (has("GET_PLAYER_PED")) {
                    Ref pp = A::GET_PLAYER_PED(idx);
                    std::snprintf(b, sizeof(b), "trainer: probe GET_PLAYER_PED(index) %s PLAYER_PED_ID()", Same(pp, c.ped) ? "==" : "!=");
                    Log(b);
                }
            }
            if (has("VI_GET_PED_VITAL") && has("VI_GET_PED_VITAL_MAX"))
                for (int i = 0; i < kVitals; ++i) {
                    std::snprintf(b, sizeof(b), "trainer: probe vital %d = %.1f / %.1f", i, A::VI_GET_PED_VITAL(c.ped, i), A::VI_GET_PED_VITAL_MAX(c.ped, i));
                    Log(b);
                }
            if (has("IS_PED_IN_ANY_VEHICLE") && has("IS_PED_ON_FOOT") && has("IS_ENTITY_DEAD")) {
                std::snprintf(b, sizeof(b), "trainer: probe in vehicle %d, on foot %d, dead %d", A::IS_PED_IN_ANY_VEHICLE(c.ped, false, false, true) ? 1 : 0,
                              A::IS_PED_ON_FOOT(c.ped) ? 1 : 0, A::IS_ENTITY_DEAD(c.ped) ? 1 : 0);
                Log(b);
            }
            if (c.inVehicle && has("GET_ENTITY_SPEED")) {
                Vec3 vp = A::GET_ENTITY_COORDS(c.veh, false);
                std::snprintf(b, sizeof(b), "trainer: probe vehicle model 0x%08X at %.1f %.1f %.1f speed %.2f, engine %.0f body %.0f tank %.0f",
                              has("GET_ENTITY_MODEL") ? A::GET_ENTITY_MODEL(c.veh) : 0, vp.x, vp.y, vp.z, A::GET_ENTITY_SPEED(c.veh),
                              has("GET_VEHICLE_ENGINE_HEALTH") ? A::GET_VEHICLE_ENGINE_HEALTH(c.veh) : -1.0f,
                              has("GET_VEHICLE_BODY_HEALTH") ? A::GET_VEHICLE_BODY_HEALTH(c.veh) : -1.0f,
                              has("GET_VEHICLE_PETROL_TANK_HEALTH") ? A::GET_VEHICLE_PETROL_TANK_HEALTH(c.veh) : -1.0f);
                Log(b);
                if (has("GET_VEHICLE_DOOR_LOCK_STATUS") && has("IS_ENTITY_VISIBLE") && has("IS_ENTITY_DEAD")) {
                    std::snprintf(b, sizeof(b), "trainer: probe vehicle state lock %d visible %d dead %d", A::GET_VEHICLE_DOOR_LOCK_STATUS(c.veh),
                                  A::IS_ENTITY_VISIBLE(c.veh) ? 1 : 0, A::IS_ENTITY_DEAD(c.veh) ? 1 : 0);
                    Log(b);
                }
            } else {
                auto near = Nearby(c, SHVI_ENTITY_VEHICLE, 80.0f, true);
                auto nearPeds = Nearby(c, SHVI_ENTITY_PED, 80.0f, true);
                std::snprintf(b, sizeof(b), "trainer: probe not in a vehicle; %zu vehicles and %zu peds within 80 m", near.size(), nearPeds.size());
                Log(b);
            }
            if (has("IS_ENTITY_VISIBLE") && has("GET_ENTITY_ALPHA") && has("GET_ENTITY_COLLISION_DISABLED") && has("GET_ENTITY_CAN_BE_DAMAGED") &&
                has("GET_PED_ACCURACY")) {
                std::snprintf(b, sizeof(b), "trainer: probe state visible %d alpha %d collision-off %d can-be-damaged %d accuracy %d on-fire %d",
                              A::IS_ENTITY_VISIBLE(c.ped) ? 1 : 0, A::GET_ENTITY_ALPHA(c.ped), A::GET_ENTITY_COLLISION_DISABLED(c.ped) ? 1 : 0,
                              A::GET_ENTITY_CAN_BE_DAMAGED(c.ped) ? 1 : 0, A::GET_PED_ACCURACY(c.ped),
                              has("IS_ENTITY_ON_FIRE") && A::IS_ENTITY_ON_FIRE(c.ped) ? 1 : 0);
                Log(b);
            }
            if (has("GET_RAIN_LEVEL") && has("GET_WIND_SPEED") && has("GET_CLOCK_MINUTES") && has("GET_NEXT_WEATHER_TYPE_HASH_NAME") &&
                has("GET_PREV_WEATHER_TYPE_HASH_NAME")) {
                std::snprintf(b, sizeof(b), "trainer: probe world rain %.2f wind %.2f minutes %d weather prev 0x%08X next 0x%08X snow %.2f",
                              A::GET_RAIN_LEVEL(), A::GET_WIND_SPEED(), A::GET_CLOCK_MINUTES(), A::GET_PREV_WEATHER_TYPE_HASH_NAME(),
                              A::GET_NEXT_WEATHER_TYPE_HASH_NAME(), has("GET_SNOW_LEVEL") ? A::GET_SNOW_LEVEL() : -1.0f);
                Log(b);
            }
            if (has("GET_BEST_PED_WEAPON") && has("HAS_PED_GOT_WEAPON") && has("IS_PED_ARMED")) {
                int have = 0;
                std::uint32_t first = 0;
                for (const HashName& w : kWeapons)
                    if (A::HAS_PED_GOT_WEAPON(c.ped, w.hash, 0, false)) {
                        if (!have) first = w.hash;
                        ++have;
                    }
                std::snprintf(b, sizeof(b), "trainer: probe weapons best 0x%08X, has %d of %zu listed (first 0x%08X), armed %d",
                              A::GET_BEST_PED_WEAPON(c.ped, false, true), have, std::size(kWeapons), first, A::IS_PED_ARMED(c.ped, 7) ? 1 : 0);
                Log(b);
            }
            if (has("GET_GAMEPLAY_CAM_COORD") && has("GET_GAMEPLAY_CAM_FOV")) {
                Vec3 cam = A::GET_GAMEPLAY_CAM_COORD();
                std::snprintf(b, sizeof(b), "trainer: probe camera %.2f %.2f %.2f fov %.1f", cam.x, cam.y, cam.z, A::GET_GAMEPLAY_CAM_FOV());
                Log(b);
            }
            if (has("GET_FRAME_COUNT") && has("GET_GAME_TIMER") && has("GET_FRAME_TIME")) {
                std::snprintf(b, sizeof(b), "trainer: probe frame %d, game timer %d ms, frame time %.4f s", A::GET_FRAME_COUNT(), A::GET_GAME_TIMER(), A::GET_FRAME_TIME());
                Log(b);
            }
            if (has("IS_WAYPOINT_ACTIVE") && has("GET_MAX_WANTED_LEVEL") && has("IS_SCREEN_FADED_IN")) {
                std::snprintf(b, sizeof(b), "trainer: probe waypoint %d, max wanted %d, screen faded in %d", A::IS_WAYPOINT_ACTIVE() ? 1 : 0, A::GET_MAX_WANTED_LEVEL(),
                              A::IS_SCREEN_FADED_IN() ? 1 : 0);
                Log(b);
            }
            if (has("_GET_PED_STAMINA") && has("_GET_PED_MAX_STAMINA")) {
                std::snprintf(b, sizeof(b), "trainer: probe stamina %.1f / %.1f", A::_GET_PED_STAMINA(c.ped), A::_GET_PED_MAX_STAMINA(c.ped));
                Log(b);
            }
            // Read-backs for the experimental features (what each one should change).
            if (has("GET_WANTED_SCORE")) {
                std::snprintf(b, sizeof(b), "trainer: probe wanted score %d", A::GET_WANTED_SCORE(c.ped));
                Log(b);
            }
            if (has("_GET_CURRENT_PED_WEAPON_AMMO_TYPE") && has("GET_PED_AMMO_BY_TYPE")) {
                std::uint32_t at = A::_GET_CURRENT_PED_WEAPON_AMMO_TYPE(c.ped, Ref{});
                std::snprintf(b, sizeof(b), "trainer: probe current ammo type 0x%08X: %d rounds", at, at ? A::GET_PED_AMMO_BY_TYPE(c.ped, at) : -1);
                Log(b);
                int shown = 0;
                for (const HashName& a : kAmmoTypes) {
                    if (!a.hash || shown >= 6) continue;
                    int n = A::GET_PED_AMMO_BY_TYPE(c.ped, a.hash);
                    if (n <= 0) continue;
                    ++shown;
                    std::snprintf(b, sizeof(b), "trainer: probe ammo %s (0x%08X) %d", a.name, a.hash, n);
                    Log(b);
                }
            }
            if (has("IS_PLAYER_TELEPORT_ACTIVE") && has("IS_ENTITY_IN_WATER") && has("GET_ENTITY_HEIGHT_ABOVE_GROUND")) {
                std::snprintf(b, sizeof(b), "trainer: probe teleport active %d, in water %d, height above ground %.2f", A::IS_PLAYER_TELEPORT_ACTIVE() ? 1 : 0,
                              A::IS_ENTITY_IN_WATER(c.ped) ? 1 : 0, A::GET_ENTITY_HEIGHT_ABOVE_GROUND(c.ped, true));
                Log(b);
            }
            if (c.inVehicle && has("IS_VEHICLE_TYRE_BURST") && has("IS_VEHICLE_ALARM_ACTIVATED")) {
                int burst = 0;
                for (int w = 0; w < 8; ++w) burst += A::IS_VEHICLE_TYRE_BURST(c.veh, w, false) ? 1 : 0;
                std::snprintf(b, sizeof(b), "trainer: probe vehicle tyres burst %d, alarm %d, tyres can burst %d", burst, A::IS_VEHICLE_ALARM_ACTIVATED(c.veh) ? 1 : 0,
                              has("GET_VEHICLE_TYRES_CAN_BURST") && A::GET_VEHICLE_TYRES_CAN_BURST(c.veh) ? 1 : 0);
                Log(b);
            }
        });
        Action(C::Misc, "misc.counts", "Log entity counts", {}, [](Ctx&, Feature&) {
            char b[128];
            std::snprintf(b, sizeof(b), "trainer: %d peds, %d vehicles, %d objects", shvi::world_get_all(SHVI_ENTITY_PED, nullptr, 0),
                          shvi::world_get_all(SHVI_ENTITY_VEHICLE, nullptr, 0), shvi::world_get_all(SHVI_ENTITY_OBJECT, nullptr, 0));
            Log(b);
        });
    }

    // Adds the 64-bit model key of every vehicle within 150 m that is not listed yet, to the menu list
    // and to shvi	rainer_models.txt when SetModelFile was called. Names cannot be used: they only give
    // the low half of the key.
    void CollectVehicleModels(const Ctx& c) {
        Feature* m = Find("spawn.model");
        if (models_.empty()) m->options.clear();
        int added = 0;
        for (Ref v : Nearby(c, SHVI_ENTITY_VEHICLE, 150.0f, false)) {
            ModelKey key = ModelOf(v);
            if (!key || std::find(models_.begin(), models_.end(), key) != models_.end()) continue;
            char e[24];
            std::snprintf(e, sizeof(e), "0x%016llX", static_cast<unsigned long long>(key));
            models_.push_back(key);
            m->options.emplace_back(e);
            if (!modelFile_.empty())
                if (std::FILE* f = std::fopen(modelFile_.c_str(), "a")) { std::fprintf(f, "%s\n", e); std::fclose(f); }
            ++added;
        }
        if (m->options.empty()) m->options.emplace_back("(list is empty)");
        if (m->i < 0 || m->i >= static_cast<int>(m->options.size())) m->i = 0;
        char b[96];
        std::snprintf(b, sizeof(b), "trainer: %d new vehicle model(s) listed, %zu in total", added, models_.size());
        Log(b);
    }
    std::string modelFile_;

public:
    void SetModelFile(std::string path) { modelFile_ = std::move(path); }
    // Saved looks ("0xHEX" per line, appended to by "Save looks of people around me"). Call before BuildMenu().
    void SetLooks(const std::vector<std::string>& entries, std::string path) {
        looksFile_ = std::move(path);
        outfits_.clear();
        LoadOutfits();  // trainer_outfits.txt sits next to the looks file
        looks_.clear();
        Feature* m = Find("player.looks");
        m->options.clear();
        for (std::string e : entries) {
            while (!e.empty() && (e.back() == '\r' || e.back() == ' ' || e.back() == '\t')) e.pop_back();
            if (e.empty() || e[0] == '#' || e[0] == ';') continue;
            if (ModelKey k = ParseHashEntry(e); k && std::find(looks_.begin(), looks_.end(), k) == looks_.end()) {
                looks_.push_back(k);
                m->options.push_back(e);
            }
        }
        if (m->options.empty()) m->options.emplace_back("(walk near people, then save)");
        m->i = 0;
    }
    // Model list for the spawner: "name" (hashed) or "0xHEX" per entry. Call before BuildMenu().
    void SetModelList(const std::vector<std::string>& entries) {
        models_.clear();
        Feature* m = Find("spawn.model");
        m->options.clear();
        for (const auto& e : entries) {
            if (e.empty() || e[0] == '#' || e[0] == ';') continue;
            models_.push_back(ParseHashEntry(e));
            m->options.push_back(e);
        }
        if (m->options.empty()) m->options.emplace_back("(list is empty)");
        m->i = 0;
    }


    // ---------------------------------------------------------------- weapon giving (Z-ROX, via VIctoryTrainer 2.1.5)
    // Letters and digits only, lower case: how names are compared in the weapon list (VIctoryTrainer SearchKey).
    static std::string SearchKey(std::string_view value) {
        std::string folded;
        for (char ch : value) {
            if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
            if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9')) folded += ch;
        }
        return folded;
    }
    // From VIctoryTrainer 2.1.5 (Keel62155, GPL-3.0-or-later), samples/trainer/trainer.hpp "2.1.3: weapon search and
    // giving"; Chiev VI lists the catalog on one page by weapon group instead of a typed search.
    // Z-ROX's weapon giving (Z-ROX 0.2.7, GPL-3.0-or-later; crates/zrox/src/game.rs Player::give_weapon and
    // the arming step, crates/zrox/src/catalog.rs weapons()/search_weapons), run through shvi_core's VI natives
    // (src/games/gta6/gta6_profile.cpp, namespace zrox::weapons):
    //   Z-ROX Game::weapons()       -> VI_WEAPON_CATALOG + VI_WEAPON_NAME (the item registry, the game's names)
    //   Z-ROX Player::give_weapon() -> VI_GIVE_WEAPON (into the inventory the way a pickup puts it there)
    //   Z-ROX arming step           -> VI_DRAW_WEAPON (draws the item once the inventory holds it)
    // Unlike Z-ROX, a weapon the player already carries is not given again (that would add a second copy
    // to the inventory): it is drawn and refilled instead. One request runs at a time, after the menu closes.
    static constexpr int kGiveQueued = 1, kGiveOwned = 2, kGiveRetry = 3;
    static constexpr int kGiveNotInInventory = 0, kGiveUnknownWeapon = -1, kGiveNoInventory = -2, kGiveNoRoom = -3,
                         kGiveRefused = -4, kGiveFault = -5;
    static constexpr int kMaxCatalog = 1024;
    static constexpr std::uint32_t kHandsItem = 0x5595784Fu, kUnarmedWeapon2 = 0xA2719263u;  // empty hands
    static constexpr std::int32_t kDefaultAmmo = 250;          // Z-ROX MENU_AMMO
    static constexpr std::size_t kMaxQueuedWeapons = 8;
    static constexpr std::uint32_t kGiveAnyThreadMs = 750;     // then the inventory call runs on the tick thread
    static constexpr std::uint32_t kGiveTimeoutMs = 3000;      // VI_GIVE_WEAPON kept asking for its thread
    static constexpr std::uint32_t kArmTimeoutMs = 6000;       // Z-ROX ARM_TIMEOUT_MS
    static constexpr std::uint32_t kInHandTimeoutMs = 2500;    // waiting to see it in hand before the refill

    struct WeaponEntry {
        std::uint32_t hash = 0, group = 0;
        bool hidden = false, owned = false;
        std::string name, groupName;
        int order = 0;
    };
    const std::vector<WeaponEntry>& WeaponCatalog() const { return weapons_; }
    // How the menu lists a weapon (2026-12-22, Malu: the same as the vehicles): the real one it looks like with the game's
    // name under it, or the game's name with the real one beside it (Settings), and the real one's photo beside the menu.
    struct WeaponRow { std::string label, under, detail, find, photo; };
    WeaponRow NameWeapon(std::uint32_t hash, const std::string& game) const {
        const RealWeaponName* real = nullptr;
        for (const RealWeaponName& w : kRealWeaponNames)
            if (w.hash == hash) real = &w;
        if (!real)  // the game has several items of one weapon: the others are known by the name
            for (const RealWeaponName& w : kRealWeaponNames)
                if (SearchKey(w.game) == SearchKey(game)) { real = &w; break; }
        WeaponRow r;
        r.label = game;
        r.photo = WeaponImage(hash);
        if (!real) return r;
        if (r.photo.empty()) r.photo = WeaponImage(real->hash);
        r.find = game + " " + real->name;
        if (!*real->name) return r;
        if (settings.realNames) r.label = real->name, r.under = game;
        else r.detail = std::string("~ ") + real->name;
        return r;
    }
    bool WeaponCatalogLive() const { return weaponCatalogLive_; }
    std::size_t PendingWeaponGrants() const { return grants_.size(); }
    bool CanGiveWeapons() const { return exists_("VI_GIVE_WEAPON") && exists_("VI_DRAW_WEAPON"); }

    // Weapon groups in the weapon wheel's order (Z-ROX layout WEAPON_GROUPS); unknown groups go last.
    static int GroupOrder(std::uint32_t group, const char** name) {
        static constexpr struct { std::uint32_t hash; const char* name; } kGroups[] = {
            {0x451B04BCu, "Machine gun"}, {0x18D5FA97u, "Pistol"}, {0xDC8FB3E9u, ""},      {0xBE5B8969u, "Revolver"},
            {0x39D5C192u, "Rifle"},       {0x33431399u, "Shotgun"}, {0xC6E9A5C5u, "SMG"},  {0xB7BBD827u, "Sniper"},
            {0xD49321D4u, "Melee"},       {0xDCE4BB7Du, ""},        {0x5C4C5883u, "Thrown"}, {0xA27A4F9Fu, "Heavy"},
            {0x29268262u, "Stun gun"},
        };
        for (int i = 0; i < static_cast<int>(std::size(kGroups)); ++i)
            if (kGroups[i].hash == group) {
                *name = kGroups[i].name;
                return i;
            }
        *name = "";
        return static_cast<int>(std::size(kGroups));
    }

    // Reads the game's weapon catalog (VI_WEAPON_CATALOG); without it, the trainer's own named list, so the
    // page can still be searched. Sorted as the weapon wheel groups them, then by name (Z-ROX Game::weapons).
    void LoadWeaponCatalog() {
        weapons_.clear();
        weaponCatalogLive_ = false;
        if (exists_("VI_WEAPON_CATALOG")) {
            std::vector<std::uint32_t> buf(3 * kMaxCatalog);
            int n = shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_WEAPON_CATALOG"), shvi_p2u(buf.data()), kMaxCatalog);
            if (n > kMaxCatalog) n = kMaxCatalog;
            for (int i = 0; i < n; ++i) {
                WeaponEntry e;
                e.hash = buf[3 * i];
                e.group = buf[3 * i + 1];
                e.hidden = (buf[3 * i + 2] & 1u) != 0;
                e.owned = (buf[3 * i + 2] & 2u) != 0;
                if (!e.hash || e.hash == kHandsItem || e.hash == kUnarmedWeapon2) continue;
                if (std::any_of(weapons_.begin(), weapons_.end(), [&](const WeaponEntry& w) { return w.hash == e.hash; })) continue;
                weapons_.push_back(std::move(e));
            }
            weaponCatalogLive_ = !weapons_.empty();
        }
        if (weapons_.empty())
            for (const HashName& w : kWeapons) {
                if (w.hash == kHandsItem) continue;
                WeaponEntry e;
                e.hash = w.hash;
                weapons_.push_back(std::move(e));
            }
        for (WeaponEntry& e : weapons_) {
            const char* group = "";
            e.order = GroupOrder(e.group, &group);
            e.groupName = group;
            e.name = GameWeaponName(e.hash);
        }
        // owned first, then the ones the game shows, so the copy kept below is the best of a name
        std::stable_sort(weapons_.begin(), weapons_.end(), [](const WeaponEntry& a, const WeaponEntry& b) {
            if (a.order != b.order) return a.order < b.order;
            const auto ka = SearchKey(a.name), kb = SearchKey(b.name);
            if (ka != kb) return ka < kb;
            if (a.owned != b.owned) return a.owned;
            if (a.hidden != b.hidden) return !a.hidden;
            return a.hash < b.hash;
        });
        // 2026-12-10: the catalog has several items of one name (variants of a weapon): one row per name
        weapons_.erase(std::unique(weapons_.begin(), weapons_.end(),
                                   [](const WeaponEntry& a, const WeaponEntry& b) {
                                       return a.order == b.order && SearchKey(a.name) == SearchKey(b.name);
                                   }),
                       weapons_.end());
    }

    void LogWeaponCatalog() {
        int hidden = 0, owned = 0;
        for (const auto& w : weapons_) {
            hidden += w.hidden ? 1 : 0;
            owned += w.owned ? 1 : 0;
        }
        char b[192];
        std::snprintf(b, sizeof(b), "trainer: weapon catalog: %zu weapons (%s), %d hidden by the game, %d carried; giving %s",
                      weapons_.size(), weaponCatalogLive_ ? "from the game" : "the trainer's own list", hidden, owned,
                      CanGiveWeapons() ? "available" : "unavailable (needs VI_GIVE_WEAPON)");
        Log(b);
    }

    // Queues a weapon to give (from the search page or a command). False, with a notice, when it can't be.
    bool QueueWeaponGive(std::uint32_t hash, std::vector<std::uint32_t> parts = {}) {
        if (!CanGiveWeapons()) {
            Notify("Giving weapons needs ScriptHook VI 2.1.3 on game build 1.0.2.1");
            return false;
        }
        if (!hash || hash == kHandsItem || hash == kUnarmedWeapon2) return false;
        const std::string name = GameWeaponName(hash);
        if (std::any_of(grants_.begin(), grants_.end(), [&](const WeaponGrant& g) { return g.hash == hash; })) {
            Notify(name + " is already on its way");
            return false;
        }
        if (grants_.size() >= kMaxQueuedWeapons) {
            Notify("Wait for the weapons already requested");
            return false;
        }
        WeaponGrant g;
        g.hash = hash;
        g.name = name;
        g.parts = std::move(parts);
        grants_.push_back(std::move(g));
        char b[160];
        std::snprintf(b, sizeof(b), "trainer: weapon requested: %s (0x%08X)", name.c_str(), hash);
        Log(b);
        return true;
    }

    // A command file's "weapon.givehash <hex>" or "weapon.givehash <name>": the first search result.
    bool GiveWeaponByQuery(const std::string& text) {
        if (weapons_.empty()) LoadWeaponCatalog();
        const auto found = SearchWeapons(text);
        if (!found.empty()) return QueueWeaponGive(found.front()->hash);
        char* end = nullptr;
        const unsigned long v = std::strtoul(text.c_str(), &end, 16);
        if (end && *end == 0 && v) return QueueWeaponGive(static_cast<std::uint32_t>(v));
        Notify("No weapon matches \"" + text + "\"");
        return false;
    }

    // Game controls typed search text must not reach (movement, camera, actions, vehicle, phone, pause).
    // Held for every frame a search page is open, and by the plugin until the closing key is released.
    void BlockGameplayControls() {
        if (!exists_("DISABLE_CONTROL_ACTION")) return;
        static const std::vector<std::uint32_t> kBlocked = [] {
            static const char* const kNames[] = {
                "INPUT_MOVE_LR", "INPUT_MOVE_UD", "INPUT_MOVE_UP_ONLY", "INPUT_MOVE_DOWN_ONLY", "INPUT_MOVE_LEFT_ONLY",
                "INPUT_MOVE_RIGHT_ONLY", "INPUT_LOOK_LR", "INPUT_LOOK_UD", "INPUT_LOOK_LEFT_ONLY", "INPUT_LOOK_RIGHT_ONLY",
                "INPUT_LOOK_BEHIND", "INPUT_SPRINT", "INPUT_JUMP", "INPUT_DUCK", "INPUT_ENTER", "INPUT_ATTACK", "INPUT_AIM",
                "INPUT_MELEE_ATTACK", "INPUT_MELEE_GRAPPLE", "INPUT_RELOAD", "INPUT_COVER", "INPUT_PICKUP", "INPUT_CONTEXT_A",
                "INPUT_CONTEXT_B", "INPUT_CONTEXT_RT", "INPUT_INTERACT_LOCKON", "INPUT_DETONATE", "INPUT_PHONE",
                "INPUT_OPEN_WHEEL_MENU", "INPUT_QUICK_EQUIP_ITEM", "INPUT_SELECT_WEAPON_UNARMED", "INPUT_CHARACTER_WHEEL",
                "INPUT_VEH_ACCELERATE", "INPUT_VEH_BRAKE", "INPUT_VEH_CAR_ACCELERATE", "INPUT_VEH_CAR_BRAKE",
                "INPUT_VEH_MOVE_LR", "INPUT_VEH_MOVE_LEFT_ONLY", "INPUT_VEH_MOVE_RIGHT_ONLY", "INPUT_VEH_HANDBRAKE",
                "INPUT_VEH_EXIT", "INPUT_VEH_HORN", "INPUT_VEH_PASSENGER_AIM", "INPUT_VEH_FLY_THROTTLE_UP",
                "INPUT_VEH_FLY_THROTTLE_DOWN", "INPUT_VEH_FLY_PITCH_UD", "INPUT_FRONTEND_PAUSE", "INPUT_FRONTEND_PAUSE_ALTERNATE",
                "INPUT_GAME_MENU_ACCEPT", "INPUT_GAME_MENU_CANCEL",
            };
            std::vector<std::uint32_t> v;
            for (const char* n : kNames) v.push_back(HashName32(n));
            return v;
        }();
        for (std::uint32_t h : kBlocked) A::DISABLE_CONTROL_ACTION(0, h, false);
    }

private:
    struct WeaponGrant {
        enum class Phase { Give, Holster, Draw, InHand };
        std::uint32_t hash = 0;
        std::string name;
        Ref player{};
        Phase phase = Phase::Give;
        std::uint32_t since = 0, phaseSince = 0;
        std::int32_t ammo = kDefaultAmmo;
        bool owned = false, started = false;
        int redraws = 0;  // times it went back to empty hands and drew again (the hand stayed empty)
        std::vector<std::uint32_t> parts;  // weapon_mod items to put on once it is in the hand
    };

    // The game's name for a weapon (VI_WEAPON_NAME), else the trainer's own list, else its hash.
    std::string GameWeaponName(std::uint32_t hash) {
        if (auto it = std::find_if(weaponNames_.begin(), weaponNames_.end(), [&](const auto& p) { return p.first == hash; });
            it != weaponNames_.end())
            return it->second;
        if (exists_("VI_WEAPON_NAME")) {
            char buf[96] = {};
            const int n = shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_WEAPON_NAME"), hash, shvi_p2u(buf),
                                                     static_cast<std::int32_t>(sizeof(buf)));
            std::string name(buf, n > 0 && n < static_cast<int>(sizeof(buf)) ? static_cast<std::size_t>(n) : 0);
            while (!name.empty() && name.back() == ' ') name.pop_back();
            if (!SearchKey(name).empty()) {
                weaponNames_.emplace_back(hash, name);  // only real names are kept: text may not be loaded yet
                return name;
            }
        }
        for (const HashName& w : kWeapons)
            if (w.hash == hash) return w.name;
        char b[24];
        std::snprintf(b, sizeof(b), "Weapon 0x%08X", hash);
        return b;
    }

    // Z-ROX search_weapons, case- and punctuation-blind: exact name, then name prefix, then name contains, then
    // group contains, then the hash (4+ hex digits, with or without 0x). Hidden weapons only when asked for.
    std::vector<const WeaponEntry*> SearchWeapons(const std::string& text) const {
        const std::string q = SearchKey(text);
        const Feature* hiddenToggle = const_cast<Trainer*>(this)->Find("weapon.showhidden");
        const bool showHidden = hiddenToggle && hiddenToggle->on;
        std::vector<std::pair<int, const WeaponEntry*>> ranked;
        for (const WeaponEntry& w : weapons_) {
            if (w.hidden && !showHidden) continue;
            int rank = -1;
            if (q.empty()) rank = 0;
            else {
                const std::string name = SearchKey(w.name);
                char hex[16];
                std::snprintf(hex, sizeof(hex), "%08x", w.hash);
                std::string hq = q;
                if (hq.size() > 2 && hq[0] == '0' && hq[1] == 'x') hq.erase(0, 2);
                if (name == q) rank = 0;
                else if (name.rfind(q, 0) == 0) rank = 1;
                else if (name.find(q) != std::string::npos) rank = 2;
                else if (SearchKey(w.groupName).find(q) != std::string::npos) rank = 3;
                else if (hq.size() >= 4 && std::string(hex).find(hq) != std::string::npos) rank = 4;
            }
            if (rank >= 0) ranked.emplace_back(rank, &w);
        }
        std::stable_sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        std::vector<const WeaponEntry*> out;
        for (const auto& r : ranked) out.push_back(r.second);
        return out;
    }

    void BuildWeaponSearch(shvi::ui::Menu& menu) {
        if (!weaponSearchPage_) return;
        auto& page = *weaponSearchPage_;
        page.Clear();
        const bool canGive = CanGiveWeapons();
        if (!canGive) page.Section("Giving needs the matching shvi_core (game 1.0.2.1)");
        page.Button("Read the game's weapon list again", [this, &menu] {
            LoadWeaponCatalog();
            BuildWeaponSearch(menu);
        }).Hint("The list is read from the game once you are in your story save");
        std::string group = "";
        int shown = 0;
        for (const WeaponEntry* w : SearchWeapons(weaponQuery_)) {
            if (w->hidden && !FeatureOn("weapon.showhidden")) continue;
            if (w->groupName != group) {
                group = w->groupName;
                page.Section(group.empty() ? "Other" : group);
            }
            const std::uint32_t hash = w->hash;
            const WeaponRow row = NameWeapon(hash, w->name);
            // 2026-12-11 (Malu): a weapon opens its own page (sight, muzzle, barrel, stock... for that weapon) with
            // "Spawn weapon" at the end; weapons the game gives no parts to are given straight away, as before.
            if (weaponPartsPage_) {
                page.Submenu(row.label, *weaponPartsPage_, [this, hash, &menu] { BuildWeaponParts(menu, hash); });
                page.Hint("Enter: choose its parts, then Spawn weapon");
            } else {
                page.Button(row.label, [this, hash, &menu] {
                    if (QueueWeaponGive(hash)) menu.SetOpen(false);  // Z-ROX: the menu closes before the inventory work
                });
                page.Hint("Enter gives it, with full ammo");
            }
            page.Under(row.under).AlsoFind(row.find).Detail(row.detail).Image(row.photo);
            if (w->owned) page.Tag("owned", TagCount());
            else if (w->hidden) page.Tag("hidden", TagLocked());
            page.Dim(!canGive);
            ++shown;
        }
        if (!shown) page.Section(weapons_.empty() ? "No weapons listed yet: load your story save" : "No weapons");
    }

    // ---- Weapon parts (2026-12-11). Game 1.0.2.1, read in game_scarlett_master.exe:
    // _0xEA6BBD45D8A1E164 (u32 weapon item, Array** out), body 0x4AAF690 = GET_MODIFICATIONS_OF_WEAPON_ITEM: the weapon's
    //   weapon_mod items, written into the array in place when its capacity is enough (else the game allocates one).
    // _0x7EB4D8252084C7E1 (Object weapon, Array* parts), body 0x4ABDAB0 = ADD_WEAPON_OBJECT_COMPONENTS: each hash is
    //   looked up in the item database, then put on the weapon object (0x3B16CB0).
    // A script array: count +8, capacity +0xC, element stride +0x10, elements from +0x28.
    // Names: VI_WEAPON_NAME reads any item's name label (the item database), so it names the parts too.
    // The game's own slots (weaponmodslot_*), in the order the page shows them.
    enum PartKind { kPartSight, kPartOptic, kPartMuzzle, kPartBarrel, kPartForend, kPartUnder, kPartGrip, kPartStock,
                    kPartMag, kPartMagazine, kPartMagwell, kPartFrame, kPartSlide, kPartTrigger, kPartBolt, kPartSwitch,
                    kPartAccessory, kPartFinish, kPartDecoration, kPartOther, kPartMaterial, kPartKinds };  // Material last: the slot table stores indexes
    struct WeaponPart {
        std::uint32_t hash = 0;
        std::string name;
        int kind = kPartOther;
    };
    struct PartArray {
        alignas(16) std::uint8_t b[0x28 + 256 * 4] = {};
        void Set(const std::vector<std::uint32_t>& v) {
            std::memset(b, 0, sizeof(b));
            const std::uint32_t n = static_cast<std::uint32_t>(std::min<std::size_t>(v.size(), 256)), cap = 256, stride = 4;
            std::memcpy(b + 8, &n, 4);
            std::memcpy(b + 0xC, &cap, 4);
            std::memcpy(b + 0x10, &stride, 4);
            for (std::uint32_t i = 0; i < n; ++i) std::memcpy(b + 0x28 + i * 4, &v[i], 4);
        }
        std::vector<std::uint32_t> Get() const {
            std::uint32_t n = 0;
            std::memcpy(&n, b + 8, 4);
            std::vector<std::uint32_t> v;
            for (std::uint32_t i = 0; i < n && i < 256; ++i) {
                std::uint32_t h = 0;
                std::memcpy(&h, b + 0x28 + i * 4, 4);
                if (h) v.push_back(h);
            }
            return v;
        }
    };
    static constexpr const char* kPartKindNames[kPartKinds] = {
        "Sight", "Optic", "Muzzle", "Barrel", "Handguard", "Under the barrel", "Grip", "Stock", "Magazine",
        "Magazine size", "Magazine well", "Frame", "Slide", "Trigger", "Bolt", "Fire mode", "Accessory",
        "Colour and finish", "Decoration", "Other parts", "Material"};
    // The order of the rows on the parts page (Material next to Colour and finish).
    static constexpr int kPartRowOrder[kPartKinds] = {kPartSight, kPartOptic, kPartMuzzle, kPartBarrel, kPartForend, kPartUnder,
        kPartGrip, kPartStock, kPartMag, kPartMagazine, kPartMagwell, kPartFrame, kPartSlide, kPartTrigger, kPartBolt,
        kPartSwitch, kPartAccessory, kPartFinish, kPartMaterial, kPartDecoration, kPartOther};

    // An unnamed native by its "_0x..." name; true when its first return cell is non-zero.
    static bool RawCall2(std::uint64_t engineHash, std::initializer_list<std::uint64_t> cells) {
        const shvi_api* a = shvi::api();
        a->native_init(engineHash);
        for (std::uint64_t c : cells) a->native_push64(c);
        const std::uint64_t* r = a->native_call();
        return r && (r[0] & 0xFF) != 0;
    }

    static int PartKindOf(std::uint32_t part) {
        const auto* end = kWeaponPartSlots + sizeof(kWeaponPartSlots) / sizeof(kWeaponPartSlots[0]);
        const auto* it = std::lower_bound(kWeaponPartSlots, end, part,
                                          [](const WeaponPartSlot& r, std::uint32_t h) { return r.part < h; });
        return it != end && it->part == part ? it->slot : kPartOther;
    }

    static const WeaponFamilyParts* FamilyOf(std::uint32_t weapon) {
        for (const WeaponPartsRow& r : kWeaponPartsRows)
            if (r.weapon == weapon) return &WeaponFamilies()[r.family];
        return nullptr;
    }
    void LogParts(std::uint32_t weapon, const std::vector<WeaponPart>& parts) {
        std::string line = "trainer: weapon parts of " + GameWeaponName(weapon) + ": " + std::to_string(parts.size());
        for (const WeaponPart& p : parts) {
            char b[160];
            std::snprintf(b, sizeof(b), " | %08X %s [%s]", p.hash, p.name.c_str(), kPartKindNames[p.kind]);
            line += b;
            if (line.size() > 900) { Log(line); line = "trainer: weapon parts (more):"; }
        }
        Log(line);
    }

    // The weapon's parts, read once per weapon and kept.
    const std::vector<WeaponPart>& WeaponParts(std::uint32_t weapon) {
        for (const auto& e : weaponPartsCache_)
            if (e.first == weapon) return e.second;
        std::vector<WeaponPart> parts;
        auto add = [&](std::uint32_t h) {
            WeaponPart p;
            p.hash = h;
            p.name = GameWeaponName(h);
            p.kind = PartKindOf(h);
            if (p.name.rfind("Weapon 0x", 0) == 0) p.name.clear();  // no name in the game: numbered on the page
            parts.push_back(std::move(p));
        };
        // Finishes and materials (gold, silver...) are in no version's list: every one the game has, by its slot.
        auto addLooks = [&] {
            if (lookParts_.empty() && !wparts::Looks().empty()) {  // named once for every weapon
                for (const wparts::Look& l : wparts::Looks()) {
                    WeaponPart p;
                    p.hash = l.hash;
                    p.name = GameWeaponName(l.hash);
                    if (p.name.rfind("Weapon 0x", 0) == 0) continue;  // no name in the game: not one the shop sells
                    p.kind = l.material ? kPartMaterial : kPartFinish;
                    lookParts_.push_back(std::move(p));
                }
                Log("trainer: weapon finishes and materials found: " + std::to_string(lookParts_.size()) + " named of " +
                    std::to_string(wparts::Looks().size()));
            }
            for (const WeaponPart& l : lookParts_)
                if (std::none_of(parts.begin(), parts.end(), [&](const WeaponPart& p) { return p.hash == l.hash; })) parts.push_back(l);
            return !wparts::Looks().empty();
        };
        if (const WeaponFamilyParts* fam = FamilyOf(weapon)) {  // a base weapon: every part its family's versions use
            for (std::uint32_t h : fam->parts) add(h);
            const bool looks = addLooks();
            LogParts(weapon, parts);
            if (!looks) {  // the item database is not there yet: read again next time
                static std::vector<WeaponPart> early;
                early = std::move(parts);
                return early;
            }
            weaponPartsCache_.emplace_back(weapon, std::move(parts));
            return weaponPartsCache_.back().second;
        }
        if (exists_("_0xEA6BBD45D8A1E164")) {  // a version (kit): the parts it comes with
            static PartArray arr;
            arr.Set({});
            std::uint64_t ref = shvi_p2u(arr.b);
            const bool ok = RawCall2(shvi::sdk::EngineHash("_0xEA6BBD45D8A1E164"), {static_cast<std::uint64_t>(weapon), shvi_p2u(&ref)});
            if (ok && ref == shvi_p2u(arr.b)) {
                for (std::uint32_t h : arr.Get()) add(h);
                if (!parts.empty()) addLooks();
                LogParts(weapon, parts);
            } else if (ok) Log("trainer: weapon parts: the game made its own list (more than 256 parts?)");
            if (ok) {  // kept only once the game answered (not before the story save is loaded)
                weaponPartsCache_.emplace_back(weapon, std::move(parts));
                return weaponPartsCache_.back().second;
            }
        }
        static std::vector<WeaponPart> none;
        none = std::move(parts);
        return none;
    }

    void BuildWeaponParts(shvi::ui::Menu& menu, std::uint32_t weapon) {
        if (!weaponPartsPage_) return;
        auto& page = *weaponPartsPage_;
        page.Clear();
        if (partsWeapon_ != weapon) {  // another weapon: start from its plain look
            partsWeapon_ = weapon;
            partsKit_ = 0;
            for (int& k : partsPick_) k = 0;
        }
        const std::vector<WeaponPart>& parts = WeaponParts(weapon);
        const WeaponRow named = NameWeapon(weapon, GameWeaponName(weapon));
        const std::string other = named.under.empty() ? named.detail : named.under;
        page.Section(named.label + (other.empty() ? std::string() : "  (" + other + ")"));
        int kinds = 0;
        if (const WeaponFamilyParts* fam = FamilyOf(weapon); fam && !fam->kits.empty()) {
            std::vector<std::string> opts{"None"};
            for (const auto& kit : fam->kits) opts.push_back(GameWeaponName(kit.first));
            if (partsKit_ >= static_cast<int>(opts.size())) partsKit_ = 0;
            page.Choice("Ready-made version", &partsKit_, opts)
                .Hint("A version the game itself has (its parts); the rows below are put on over it");
        }
        for (int k : kPartRowOrder) {
            std::vector<std::string> opts{"None"};
            if (k != kPartOptic && k != kPartMuzzle && k != kPartUnder && k != kPartAccessory && k != kPartDecoration && k != kPartMaterial)
                opts[0] = "Standard";  // the weapon's own part
            int unnamed = 0;
            for (const WeaponPart& p : parts)
                if (p.kind == k) opts.push_back(!p.name.empty() ? p.name : shvi::ui::Tr(kPartKindNames[k]) + " " + std::to_string(++unnamed));
            if (opts.size() < 2) continue;
            ++kinds;
            if (partsPick_[k] >= static_cast<int>(opts.size())) partsPick_[k] = 0;
            page.Choice(kPartKindNames[k], &partsPick_[k], opts).Hint("Left and Right choose; it is put on when the weapon is spawned");
        }
        if (!kinds) page.Section("The game has no parts for this weapon");
        page.Button("Spawn weapon", [this, weapon, &menu] {
            std::vector<std::uint32_t> chosen;
            if (const WeaponFamilyParts* fam = FamilyOf(weapon); fam && partsKit_ > 0 && partsKit_ <= static_cast<int>(fam->kits.size()))
                chosen = fam->kits[static_cast<std::size_t>(partsKit_ - 1)].second;
            const std::vector<WeaponPart>& ps = WeaponParts(weapon);
            for (int k = 0; k < kPartKinds; ++k) {
                int at = 0;
                for (const WeaponPart& p : ps)
                    if (p.kind == k && ++at == partsPick_[k]) chosen.push_back(p.hash);
            }
            if (QueueWeaponGive(weapon, chosen)) menu.SetOpen(false);
        }).Hint("Gives it with full ammo and the parts chosen above");
        page.Button("Back to the plain weapon", [this, weapon, &menu] {
            partsKit_ = 0;
            for (int& k : partsPick_) k = 0;
            BuildWeaponParts(menu, weapon);
        });
    }

    // Puts the chosen parts on the weapon in the hand (its weapon object).
    bool ApplyWeaponParts(const std::vector<std::uint32_t>& parts) {
        // Not GET_WEAPON_OBJECT_FROM_PED: it takes the weapon out of the hand and drops it (seen 2026-12-11).
        if (parts.empty() || !exists_("_0x7EB4D8252084C7E1") || !exists_("GET_CURRENT_PED_WEAPON_ENTITY_INDEX")) return false;
        const Ref obj = A::GET_CURRENT_PED_WEAPON_ENTITY_INDEX(ctx_.ped, 0);
        if (!Valid(obj)) return false;
        static PartArray arr;
        // One part per slot: take off what holds a chosen part's slot, or the game drops the new part.
        std::vector<wparts::Part> now;
        const bool known = wparts::Current(obj.lo, obj.hi, now);
        if (known && exists_("_0x6F96CA1470CDD36D")) {
            std::vector<std::uint32_t> off;
            for (std::uint32_t p : parts) {
                const std::uint32_t slot = wparts::SlotOf(p);
                if (!slot) continue;
                for (const auto& c : now)
                    if (c.slot == slot && c.hash != p && std::find(off.begin(), off.end(), c.hash) == off.end()) off.push_back(c.hash);
            }
            if (!off.empty()) {
                arr.Set(off);
                RawCall2(shvi::sdk::EngineHash("_0x6F96CA1470CDD36D"), {obj.lo, obj.hi, shvi_p2u(arr.b)});
            }
        }
        arr.Set(parts);
        const bool ok = RawCall2(shvi::sdk::EngineHash("_0x7EB4D8252084C7E1"), {obj.lo, obj.hi, shvi_p2u(arr.b)});
        int on = ok ? static_cast<int>(parts.size()) : 0;
        if (ok && known && wparts::Current(obj.lo, obj.hi, now)) {
            on = 0;
            for (std::uint32_t p : parts)
                for (const auto& c : now)
                    if (c.hash == p) { ++on; break; }
        }
        char b[128];
        std::snprintf(b, sizeof(b), "trainer: weapon parts put on: %d of %d%s", on, static_cast<int>(parts.size()),
                      known ? "" : " (parts list not readable: not checked)");
        Log(b);
        partsOn_ = on;
        return ok;
    }

    void EndWeaponGrant(const std::string& notice) {
        if (grants_.empty()) return;
        Notify(notice);
        grants_.erase(grants_.begin());
    }

    std::int32_t AmmoFor(std::uint32_t hash) const {
        if (!exists_("GET_MAX_AMMO")) return kDefaultAmmo;
        std::int32_t most = 0;
        if (!A::GET_MAX_AMMO(ctx_.ped, shvi_p2u(&most), hash) || most <= 0) return kDefaultAmmo;
        return most > 9999 ? 9999 : most;
    }

    bool CanRefill() const {
        const char* n = "_REFILL_AMMO_IN_CURRENT_PED_WEAPON";
        return exists_(n) && (settings.allowExperimental || static_cast<int>(ConfidenceOf(n)) <= static_cast<int>(Conf::Inferred));
    }

    // Every tick, the menu open or not: the front request goes give -> draw -> refill once in hand.
    void StepWeaponGrant() {
        if (!pendingParts_.empty() && Valid(ctx_.ped)) {
            if (ApplyWeaponParts(pendingParts_)) {
                Notify(partsOn_ < static_cast<int>(pendingParts_.size()) ? "The game refused some parts for this weapon" : "Weapon parts put on");
                pendingParts_.clear();
            } else if (static_cast<std::int32_t>(ctx_.nowMs - pendingPartsUntil_) > 0) {
                Notify("The game did not take the weapon parts");
                Log("trainer: weapon parts: no weapon object in the hand after 4 s");
                pendingParts_.clear();
            }
        }
        if (grants_.empty() || !Valid(ctx_.ped)) return;
        WeaponGrant& g = grants_.front();
        const std::uint32_t now = ctx_.nowMs;
        if (!g.started) {
            g.started = true;
            g.player = ctx_.ped;
            g.since = g.phaseSince = now;
            g.ammo = AmmoFor(g.hash);
        }
        if (!Same(g.player, ctx_.ped)) {
            EndWeaponGrant("Weapon request for " + g.name + " dropped: the player changed");
            return;
        }
        const bool anyThread = now - g.phaseSince >= kGiveAnyThreadMs;
        char b[200];
        switch (g.phase) {
            case WeaponGrant::Phase::Give: {
                const int r = shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_GIVE_WEAPON"), g.hash, g.ammo, anyThread);
                if (r == kGiveRetry) {
                    if (now - g.phaseSince > kGiveTimeoutMs) EndWeaponGrant("Could not reach the inventory for " + g.name);
                    return;
                }
                if (r == kGiveQueued || r == kGiveOwned) {
                    g.owned = r == kGiveOwned;
                    g.phase = WeaponGrant::Phase::Holster;
                    g.phaseSince = now;
                    std::snprintf(b, sizeof(b), "trainer: %s (0x%08X) %s", g.name.c_str(), g.hash,
                                  g.owned ? "is already carried: drawing it instead of adding a second copy" : "added to the inventory");
                    Log(b);
                    return;
                }
                if (r == kGiveNoRoom) EndWeaponGrant("No free slot for " + g.name + ": drop a weapon of that kind first");
                else if (r == kGiveUnknownWeapon) EndWeaponGrant(g.name + " is not a weapon this game can give");
                else if (r == kGiveNoInventory) EndWeaponGrant("No inventory yet: try again once you can move");
                else {
                    // Z-ROX's single add was refused on larp 1.3.0: try M0's batch transaction (VI_GIVE_WEAPON_BATCH).
                    const int m = exists_("VI_GIVE_WEAPON_BATCH")
                                      ? shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_GIVE_WEAPON_BATCH"), g.hash) : -99;
                    std::snprintf(b, sizeof(b), "trainer: VI_GIVE_WEAPON %s (0x%08X) returned %d; VI_GIVE_WEAPON_BATCH returned %d",
                                  g.name.c_str(), g.hash, r, m);
                    Log(b);
                    if (m > 0) {
                        g.phase = WeaponGrant::Phase::Draw;
                        g.phaseSince = now;
                        return;
                    }
                    EndWeaponGrant("The inventory refused " + g.name);
                }
                return;
            }
            case WeaponGrant::Phase::Holster: {
                // 2026-12-10: drawn straight from another weapon, the game dropped the one in hand and the new one
                // never reached it (empty hand until the player picked hands, then the weapon). The same here: empty
                // hands first, then the weapon a moment later.
                if (now - g.phaseSince < 150) return;
                const int r = shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_DRAW_WEAPON"), kHandsItem, anyThread);
                if (r == kGiveRetry && now - g.phaseSince < 1500) return;
                g.phase = WeaponGrant::Phase::Draw;
                g.phaseSince = now + 450;  // the holster animation
                return;
            }
            case WeaponGrant::Phase::Draw: {
                if (static_cast<std::int32_t>(now - g.phaseSince) < 0) return;
                const int r = shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_DRAW_WEAPON"), g.hash, anyThread);
                if (r == kGiveRetry) return;
                if (r == kGiveNotInInventory) {  // Z-ROX: the item lands on a later frame
                    if (now - g.phaseSince > kArmTimeoutMs) EndWeaponGrant(g.name + " never appeared in the inventory");
                    return;
                }
                if (r < 0) {
                    EndWeaponGrant("Could not draw " + g.name);
                    return;
                }
                for (WeaponEntry& w : weapons_)
                    if (w.hash == g.hash) w.owned = true;
                g.phase = WeaponGrant::Phase::InHand;
                g.phaseSince = now;
                return;
            }
            case WeaponGrant::Phase::InHand: {
                std::uint32_t held = 0;
                const bool canRead = exists_("GET_CURRENT_PED_WEAPON");
                if (canRead) A::GET_CURRENT_PED_WEAPON(ctx_.ped, shvi_p2u(&held), 0, false);
                if (canRead && held != g.hash && now - g.phaseSince <= kInHandTimeoutMs) return;
                const bool inHand = canRead && held == g.hash;
                if (canRead && !inHand && g.redraws < 1) {  // the hand stayed empty: hands, then the weapon again
                    ++g.redraws;
                    g.phase = WeaponGrant::Phase::Holster;
                    g.phaseSince = now;
                    Log("trainer: " + g.name + " did not reach the hand: drawing it again from empty hands");
                    return;
                }
                // 2026-12-10: at 900 ms the draw animation had not brought it to the hand yet (empty-handed pictures)
                // The game's own refill tops up the weapon in hand with its own ammo type, clip included.
                const bool refill = inHand && CanRefill();
                // The weapon object can come a little after the hand reports the weapon: tried again for 4 s.
                const bool parted = inHand && ApplyWeaponParts(g.parts);
                if (parted && CanRefill()) A::_REFILL_AMMO_IN_CURRENT_PED_WEAPON(ctx_.ped);  // a bigger magazine
                if (!parted && !g.parts.empty()) {
                    pendingParts_ = g.parts;
                    pendingPartsUntil_ = now + 4000;
                }
                if (refill) A::_REFILL_AMMO_IN_CURRENT_PED_WEAPON(ctx_.ped);
                if (!inHand && canRead)
                    EndWeaponGrant(g.name + (g.owned ? " is already yours" : " given") + ": choose it from the weapon wheel");
                else if (g.owned)
                    EndWeaponGrant(g.name + ": already yours, equipped" + (refill ? " and refilled" : ""));
                else {
                    std::snprintf(b, sizeof(b), "%s: given with %d rounds and equipped", g.name.c_str(), static_cast<int>(g.ammo));
                    if (parted) Notify(partsOn_ < static_cast<int>(g.parts.size()) ? "The game refused some parts for this weapon" : "Weapon parts put on");
                    EndWeaponGrant(b);
                }
                return;
            }
        }
    }

    std::vector<WeaponEntry> weapons_;
    std::vector<std::pair<std::uint32_t, std::string>> weaponNames_;
    std::vector<WeaponGrant> grants_;
    shvi::ui::Page* weaponSearchPage_ = nullptr;
    shvi::ui::Page* weaponPartsPage_ = nullptr;
    std::vector<std::pair<std::uint32_t, std::vector<WeaponPart>>> weaponPartsCache_;
    std::uint32_t partsWeapon_ = 0;
    int partsPick_[kPartKinds] = {};
    int partsOn_ = 0;  // parts the last ApplyWeaponParts found on the weapon
    std::vector<WeaponPart> lookParts_;  // finishes and materials with a name, for every weapon
    int partsKit_ = 0;
    std::vector<std::uint32_t> pendingParts_;
    std::uint32_t pendingPartsUntil_ = 0;
    std::string weaponQuery_;
    bool weaponCatalogLive_ = false;


    // ---------------------------------------------------------------- Z-ROX money, strength, fly (via VIctoryTrainer 2.1.5)
    static constexpr const char* kDamageTypeMultiplier = "_0x3E81CFC1C0233E07";  // SET_PED_DAMAGE_TYPE_MULTIPLIER (Z-ROX layout)
    static constexpr std::int32_t kDamageFall = 10;                                // Z-ROX DamageType::FALL
    static constexpr float kStrongRun = 2.0f, kJumpUp = 9.0f, kJumpAhead = 4.0f;  // Z-ROX STRONG_RUN, JUMP_UP, JUMP_AHEAD
    static constexpr float kFlySpeed = 8.0f, kFlyFast = 25.0f, kFlyClimb = 6.0f;  // Z-ROX FLY_SPEED, FLY_FAST, FLY_CLIMB
    static constexpr float kFlyFloor = 0.6f;  // a descent stops this high above the ground
    static constexpr std::uint32_t kCashItem = 0x7C407083u;    // CURRENCY_CASH
    static constexpr std::uint32_t kBodyArmour = 0xA4D3299Cu;  // "Body Armor" (Z-ROX ITEM_BODY_ARMOR)
    static constexpr std::int64_t kWalletLimit = 20000, kFillNoLimit = 1000000, kMostBank = 999999999999ll;
    static constexpr std::int64_t kCashAmounts[5] = {1000, 10000, 100000, 1000000, 10000000};
    static constexpr std::int64_t kBankSteps[3] = {100000, 1000000, 100000000};
    static constexpr std::uint32_t kMoneyAnyThreadMs = 750, kMoneyTimeoutMs = 6000, kMoneyCheckMs = 700;
    bool FeatureOn(const char* id) {
        const Feature* f = Find(id);
        return f && f->on;
    }
    void SetFallProof(const Ref& ped, bool on) {
        if (exists_(kDamageTypeMultiplier))
            shvi::invoke<void>(shvi::sdk::EngineHash(kDamageTypeMultiplier), ped.lo, ped.hi, kDamageFall, on ? 0.0f : 1.0f);
    }
    float RunMultiplier(float set) {
        return exists_("VI_RUN_MULTIPLIER") ? shvi::invoke<float>(shvi::sdk::EngineHash("VI_RUN_MULTIPLIER"), set) : -1.0f;
    }
    void ApplyStrength(Ctx& c, bool on) {
        RunMultiplier(on ? kStrongRun : 1.0f);
        SetFallProof(c.ped, on);
        strengthApplied_ = c.nowMs;
        Notify(on ? "Super strength: on (sprint twice as fast, Space jumps high, no fall damage)" : "Super strength: off");
    }
    void StepStrength(Ctx& c) {
        if (c.nowMs - strengthApplied_ >= 750) {  // kept: a new player ped (death, another character) starts without it
            strengthApplied_ = c.nowMs;
            RunMultiplier(kStrongRun);
            SetFallProof(c.ped, true);
        }
        const bool jump = noclipIn_.up > 0.5f;  // Space (or RT): Z-ROX jump, from the ground, on foot
        const bool fresh = jump && !strengthJumpHeld_;
        strengthJumpHeld_ = jump;
        if (c.inVehicle || NoclipOn()) return;
        // On larp the game's own movement overrides a velocity write on the ground. M0 Mod Menu (GPL-3.0,
        // hook.rs step_super_run, step_jump_around) moves the ped a little with the game's teleport first, then
        // sets the speed: the ped is off the ground, so the speed holds.
        const bool tp = exists_("VI_PLAYER_TELEPORT");
        const Vec3 fwd = A::GET_ENTITY_FORWARD_VECTOR(c.ped);
        const float flat = std::sqrt(fwd.x * fwd.x + fwd.y * fwd.y);
        if (fresh && !A::IS_ENTITY_IN_AIR(c.ped)) {  // jump
            const float ahead = A::GET_ENTITY_SPEED(c.ped) + kJumpAhead;
            if (tp) {
                const Vec3 at = A::GET_ENTITY_COORDS(c.ped, true);
                shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_PLAYER_TELEPORT"), at.x, at.y, at.z + 0.45f, 0.0f, false);
            }
            A::SET_ENTITY_VELOCITY(c.ped, V(fwd.x * ahead, fwd.y * ahead, kJumpUp));
            return;
        }
        // run: W and Shift held, on the ground (M0: 0.34 m a frame, then 14 m/s)
        if (!tp || flat < 0.1f || noclipIn_.fwd < 0.5f || noclipIn_.mult < 1.5f || A::IS_ENTITY_IN_AIR(c.ped)) return;
        const float nx = fwd.x / flat, ny = fwd.y / flat;
        const Vec3 at = A::GET_ENTITY_COORDS(c.ped, true);
        shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_PLAYER_TELEPORT"), at.x + nx * 0.34f, at.y + ny * 0.34f, at.z, 0.0f, false);
        A::SET_ENTITY_VELOCITY(c.ped, V(nx * 14.0f, ny * 14.0f, 0.0f));
    }
    // ---- Super Jump (Kerosene 0.11.0, MIT; Gamen0ut's pull request #67, tuned in game on 1.0.2.1 under larp). No
    // super-jump native in this build, so the jump is the game's own and is shaped: for the first 0.12 s in the air the
    // upward speed is set to what reaches the height (sqrt(2 g h)); after that the game ignores a velocity write and pulls
    // a jumping ped down at about 3 g, so each frame a capped push (APPLY_FORCE_TO_ENTITY) adds what is missing from a
    // normal-gravity flight, and the run along the ground. Against a wall the push along the ground stops; a fast fall is
    // slowed to 12 m/s for the last metres, and a touchdown from 3.5 m or more clears the high-fall tasks at once.
    static constexpr float kJumpG = 9.81f, kJumpLift = 0.12f, kJumpSafeFall = 15.0f, kJumpLand = 12.0f;
    static constexpr float kJumpP = 0.8f, kJumpI = 2.0f, kJumpIGround = 4.0f, kJumpMax = 20.0f;
    struct SuperJumpState {
        Ref ped{};
        bool active = false, lifted = false, carry = false, touched = false, readyAgain = false, havePrev = false;
        float inAir = 0, landed = 0, hx = 0, hy = 0, topZ = 0, up = 0, flight = 0, ix = 0, iy = 0, iz = 0, dx = 0, dy = 0;
        int blocked = 0;
        Vec3 last{}, prevV{};
    } sj_{};
    void SuperJumpProtect(const Ref& p, bool on) {
        if (on) {
            A::SET_ENTITY_INVINCIBLE(p, true);
            if (exists_("SET_ENTITY_CAN_BE_DAMAGED")) A::SET_ENTITY_CAN_BE_DAMAGED(p, false);
            Ctx c = ctx_;
            c.ped = p;
            HoldUp(c);
            return;
        }
        if (!FeatureOn("player.god")) A::SET_ENTITY_INVINCIBLE(p, false);
        if (!FeatureOn("player.nodamage") && exists_("SET_ENTITY_CAN_BE_DAMAGED")) A::SET_ENTITY_CAN_BE_DAMAGED(p, true);
        if (!FeatureOn("player.noragdoll")) LetRagdoll(p);
    }
    void SuperJumpEnd() {
        if (sj_.active && Valid(sj_.ped) && exists_("DOES_ENTITY_EXIST") && A::DOES_ENTITY_EXIST(sj_.ped)) SuperJumpProtect(sj_.ped, false);
        sj_.active = sj_.lifted = false;
    }
    bool SuperJumpTakenOver(const Ctx& c) {
        return c.inVehicle || NoclipOn() || FeatureOn("player.freeze") || !A::IS_PED_ON_FOOT(c.ped) ||
               (exists_("IS_PED_DEAD_OR_DYING") && A::IS_PED_DEAD_OR_DYING(c.ped, true));
    }
    void SuperJumpStart(const Ctx& c) {
        SuperJumpState& j = sj_;
        j.active = true;
        j.lifted = j.carry = j.touched = j.readyAgain = false;
        j.inAir = j.landed = j.hx = j.hy = 0;
        j.blocked = 0;
        const Vec3 v0 = SpeedVector(c.ped);
        const float h0 = std::hypot(v0.x, v0.y);
        const Vec3 fw = A::GET_ENTITY_FORWARD_VECTOR(c.ped);
        const float hf = std::max(0.001f, std::hypot(fw.x, fw.y));
        j.dx = h0 > 1.0f ? v0.x / h0 : fw.x / hf;
        j.dy = h0 > 1.0f ? v0.y / h0 : fw.y / hf;
        j.last = A::GET_ENTITY_COORDS(c.ped, true);
        j.topZ = j.last.z;
        SuperJumpProtect(c.ped, true);
    }
    void StepSuperJump(Ctx& c) {
        SuperJumpState& j = sj_;
        if (!Same(c.ped, j.ped)) { SuperJumpEnd(); j = SuperJumpState{}; j.ped = c.ped; }
        const float dt = std::clamp(c.dt, 0.0f, 0.1f);
        if (!j.active) {  // one native a frame until a jump starts
            if (c.inVehicle || !A::IS_PED_JUMPING(c.ped)) return;
            if (!A::IS_PED_ON_FOOT(c.ped) || (exists_("IS_PED_SWIMMING") && A::IS_PED_SWIMMING(c.ped)) ||
                (exists_("IS_PED_CLIMBING") && A::IS_PED_CLIMBING(c.ped)) || (exists_("IS_PED_RAGDOLL") && A::IS_PED_RAGDOLL(c.ped)) ||
                NoclipOn() || FeatureOn("player.freeze"))
                return;
            SuperJumpStart(c);
        }
        if (SuperJumpTakenOver(c)) { SuperJumpEnd(); return; }
        const bool air = A::IS_ENTITY_IN_AIR(c.ped) || A::IS_PED_FALLING(c.ped);
        HoldUp(c);  // every frame of the jump: the landing must not knock the player down
        const float height = static_cast<float>(std::max(1, Find("player.jumpheight")->i));
        if (!j.lifted) {
            if (!air) {
                if (!A::IS_PED_JUMPING(c.ped)) SuperJumpEnd();  // never left the ground
                return;
            }
            j.inAir += dt;
            const Vec3 v = SpeedVector(c.ped);
            const float up = std::sqrt(2.0f * kJumpG * height);
            if (FeatureOn("player.jumpforward")) {  // 45 degrees: as fast forward as up
                j.hx = j.dx * up;
                j.hy = j.dy * up;
                A::SET_ENTITY_VELOCITY(c.ped, V(j.hx, j.hy, std::max(v.z, up)));
            } else {
                if (v.z < up) A::SET_ENTITY_VELOCITY(c.ped, V(v.x, v.y, up));
                if (std::hypot(v.x, v.y) > std::hypot(j.hx, j.hy)) { j.hx = v.x; j.hy = v.y; }
            }
            if (j.inAir >= kJumpLift) {
                j.lifted = true;
                j.carry = std::hypot(j.hx, j.hy) > 0.5f;
                j.up = up;
                j.flight = j.ix = j.iy = j.iz = 0;
                j.havePrev = false;
            }
            return;
        }
        const Vec3 at = A::GET_ENTITY_COORDS(c.ped, true);
        if (air && !j.touched) {
            j.landed = 0;
            j.topZ = std::max(j.topZ, at.z);
            Vec3 v = SpeedVector(c.ped);
            j.flight += dt;
            if (j.carry) {
                const float want = std::hypot(j.hx, j.hy) * dt, moved = std::hypot(at.x - j.last.x, at.y - j.last.y);
                j.blocked = (want > 0.02f && moved < want / 3.0f) ? j.blocked + 1 : 0;
                if (j.blocked >= 6) j.carry = false;  // against a wall
            }
            Vec3 m = v;  // the game's reading flips every other frame: two are averaged
            if (j.havePrev) { m.x = 0.5f * (v.x + j.prevV.x); m.y = 0.5f * (v.y + j.prevV.y); m.z = 0.5f * (v.z + j.prevV.z); }
            j.prevV = v;
            j.havePrev = true;
            const float ex = j.carry ? j.hx - m.x : 0.0f, ey = j.carry ? j.hy - m.y : 0.0f;
            const float ez = v.z < -kJumpSafeFall ? 0.0f : (j.up - kJumpG * j.flight) - m.z;
            auto cap = [](float x) { return std::clamp(x, -kJumpMax, kJumpMax); };
            j.ix = j.carry ? cap(j.ix + ex * dt) : 0.0f;
            j.iy = j.carry ? cap(j.iy + ey * dt) : 0.0f;
            j.iz = cap(j.iz + ez * dt);
            const float fx = cap(kJumpP * ex + kJumpIGround * j.ix), fy = cap(kJumpP * ey + kJumpIGround * j.iy);
            const float fz = cap(kJumpP * ez + kJumpI * j.iz);
            A::APPLY_FORCE_TO_ENTITY(c.ped, 1, V(fx, fy, fz), V(0, 0, 0), 0, false, true, true, false, true);
            if (v.z < -kJumpSafeFall) {
                float gz = 0;
                if (GroundZ(at.x, at.y, at.z, &gz) && at.z - gz < std::max(4.0f, -v.z * 0.25f) && at.z > gz - 1.0f)
                    A::SET_ENTITY_VELOCITY(c.ped, V(v.x, v.y, -kJumpLand));
            }
            j.last = at;
            return;
        }
        j.last = at;
        if (air) return;  // a bounce after touchdown: still protected, nothing pushed
        j.touched = true;
        if (!A::IS_PED_JUMPING(c.ped)) j.readyAgain = true;
        else if (j.readyAgain) { SuperJumpStart(c); return; }  // jumped again within the landing's second
        if (j.landed == 0.0f && j.topZ - at.z >= 3.5f) {  // touchdown from high up: no high-fall flailing
            A::CLEAR_PED_TASKS_IMMEDIATELY(c.ped, false, false);
            A::SET_ENTITY_VELOCITY(c.ped, V(0, 0, 0));
            j.topZ = at.z;
        }
        j.landed += dt;
        if (j.landed >= 1.0f) SuperJumpEnd();
    }

    // ---- Grip (Kerosene 0.11.0, MIT; Gamen0ut's pull request #71). This build has no per-vehicle grip or downforce, so
    // while the player drives a road vehicle on the ground, it is pushed along its own down axis by (Grip - 1) x g per
    // second, building with speed (full from 20 m/s) as a car's aero does. Nothing in the air, in water, tipped past
    // about 70 degrees, on boats, aircraft or trains, or while the game's clock stands (paused).
    std::int32_t gripMs_ = -1;
    ModelKey gripModel_ = 0;
    bool gripRoad_ = false;
    void StepGrip(const Ctx& c, float grip) {
        grip = std::clamp(grip, 1.0f, 5.0f);
        if (grip <= 1.01f || !c.inVehicle) { gripMs_ = -1; return; }
        const std::int32_t ms = exists_("GET_GAME_TIMER") ? A::GET_GAME_TIMER() : static_cast<std::int32_t>(c.nowMs);
        const std::int32_t step = gripMs_ < 0 ? 0 : ms - gripMs_;
        gripMs_ = ms;
        if (step <= 0 || step > 250) return;
        if (!Same(A::GET_PED_IN_VEHICLE_SEAT(c.veh, -1), c.ped) || NoclipOn()) return;
        const float k = std::min(1.0f, A::GET_ENTITY_SPEED(c.veh) / 20.0f);
        if (k * 20.0f < 1.0f) return;
        if (A::IS_ENTITY_IN_AIR(c.veh) || A::GET_ENTITY_UPRIGHT_VALUE(c.veh) < 0.35f || A::IS_ENTITY_IN_WATER(c.veh)) return;
        const ModelKey m = ModelOf(c.veh);
        if (m != gripModel_) {
            gripModel_ = m;
            gripRoad_ = !(exists_("IS_THIS_MODEL_A_BOAT") && ModelQuery("IS_THIS_MODEL_A_BOAT", m)) &&
                        !(exists_("IS_THIS_MODEL_A_HELI") && ModelQuery("IS_THIS_MODEL_A_HELI", m)) &&
                        !(exists_("IS_THIS_MODEL_A_PLANE") && ModelQuery("IS_THIS_MODEL_A_PLANE", m)) &&
                        !(exists_("IS_THIS_MODEL_A_TRAIN") && ModelQuery("IS_THIS_MODEL_A_TRAIN", m));
        }
        if (!gripRoad_) return;
        const float dt = std::min(0.1f, static_cast<float>(step) / 1000.0f);
        A::APPLY_FORCE_TO_ENTITY_CENTER_OF_MASS(c.veh, 1, V(0, 0, -(grip - 1.0f) * kJumpG * k * k * dt), false, true, true, false);
    }

    // ---- Auto drive (Kerosene 0.11.0, MIT; akarakalp's pull request #94): the game's driver AI drives the player's
    // vehicle; the menu watches it (see veh.apwaypoint).
    struct DriveStyle { int flags; float aggression; bool road; };
    static constexpr DriveStyle kDriveStyles[] = {
        {786603, 0.0f, true},                                   // calm: stops at lights, keeps its lane
        {786468, 0.5f, true},                                   // fast: overtakes, ignores lights
        {1074528293 | 256 | 512 | 2097152, 1.0f, true},         // aggressive: cuts through, dirt tracks too
        {786468 | 256 | 512 | 2097152 | 4194304, 1.0f, false},  // off-road: straight at it
    };
    struct AutoDrive {
        bool on = false, wander = false, slow = false, stopping = false;
        Ref car{};
        Vec3 wp{}, dest{};
        std::uint32_t since = 0, next = 0, stillSince = 0, stopUntil = 0;
        int retries = 0;
    } autoDrive_{};
    const DriveStyle& AutoDriveStyle() {
        const Feature* f = Find("veh.apstyle");
        return kDriveStyles[std::clamp(f ? f->i : 0, 0, 3)];
    }
    float AutoDriveSpeed() {
        const Feature* f = Find("veh.apspeed");
        int kmh = f ? f->i : 90;
        if (autoDrive_.slow) kmh = std::min(kmh, 40);
        return static_cast<float>(kmh) / 3.6f;
    }
    static float FlatDist(const Vec3& a, const Vec3& b) { return std::hypot(a.x - b.x, a.y - b.y); }
    Vec3 RoadNear(const Vec3& wp, float carZ) {
        if (!AutoDriveStyle().road || !exists_("GET_CLOSEST_VEHICLE_NODE_WITH_HEADING")) return wp;
        Vec3 best = wp;
        float bestD = 120.0f;
        for (float z : {wp.z, carZ}) {
            alignas(16) float pos[8] = {}, hdg[4] = {};
            if (!A::GET_CLOSEST_VEHICLE_NODE_WITH_HEADING(V(wp.x, wp.y, z), shvi_p2u(pos), shvi_p2u(hdg), 1, 3.0f, false)) continue;
            if (!std::isfinite(pos[0]) || !std::isfinite(pos[1]) || !std::isfinite(pos[2])) continue;
            const Vec3 node = V(pos[0], pos[1], pos[2]);
            if (const float d = FlatDist(node, wp); d < bestD) { bestD = d; best = node; }
        }
        return best;
    }
    bool WaypointNow(Vec3* out) {
        if (!A::IS_WAYPOINT_ACTIVE()) return false;
        *out = A::_GET_WAYPOINT_COORDS();
        return std::isfinite(out->x) && std::isfinite(out->y) && (out->x != 0.0f || out->y != 0.0f);
    }
    void AutoDriveTask(const Ref& me, const Ref& v) {
        const DriveStyle& s = AutoDriveStyle();
        const float speed = AutoDriveSpeed();
        if (exists_("SET_DRIVER_ABILITY")) A::SET_DRIVER_ABILITY(me, 1.0f);
        if (exists_("SET_DRIVER_AGGRESSIVENESS")) A::SET_DRIVER_AGGRESSIVENESS(me, s.aggression);
        if (autoDrive_.wander) {  // the wander task behind _TASK_VEHICLE_DRIVE_TO_POINT_2 (the cells as Menyoo passes them)
            shvi::invoke<void>(shvi::sdk::EngineHash("_TASK_VEHICLE_DRIVE_TO_POINT_2"), me.lo, me.hi, v.lo, v.hi, speed, 0.0f, s.flags);
        } else if (exists_("TASK_VEHICLE_DRIVE_TO_COORD")) {  // Kerosene's call
            A::TASK_VEHICLE_DRIVE_TO_COORD(me, v, autoDrive_.dest, speed, 1, 0, s.flags, 7.5f, -1.0f);
        } else {  // v0.7.1's call (TASK_VEHICLE_MISSION_COORS_TARGET, mission 4: go to)
            A::TASK_VEHICLE_MISSION_COORS_TARGET(me, v, autoDrive_.dest, 4, speed, static_cast<std::uint32_t>(s.flags), 6.0f, 12.0f, false);
        }
        if (exists_("SET_DRIVE_TASK_DRIVING_STYLE")) A::SET_DRIVE_TASK_DRIVING_STYLE(me, static_cast<std::uint32_t>(s.flags));
        if (exists_("SET_DRIVE_TASK_CRUISE_SPEED")) A::SET_DRIVE_TASK_CRUISE_SPEED(me, speed);
        char b[160];
        std::snprintf(b, sizeof(b), "trainer: auto drive %s (%.0f, %.0f) at %.0f km/h, style %d", autoDrive_.wander ? "cruising" : "to",
                      autoDrive_.dest.x, autoDrive_.dest.y, speed * 3.6f, s.flags);
        Log(b);
    }
    void AutoDriveStart(Ctx& c, bool wander) {
        if (!c.inVehicle || !Same(A::GET_PED_IN_VEHICLE_SEAT(c.veh, -1), c.ped)) { Notify("Get in the driver's seat first"); return; }
        if (!wander && !exists_("TASK_VEHICLE_DRIVE_TO_COORD") && !exists_("TASK_VEHICLE_MISSION_COORS_TARGET")) {
            Notify("Auto drive: not available in this game build");
            return;
        }
        Vec3 wp{};
        const Vec3 at = A::GET_ENTITY_COORDS(c.veh, true);
        if (!wander) {
            if (!WaypointNow(&wp)) { Notify("No waypoint set: put one on the map first"); return; }
            if (wp.z == 0.0f) wp.z = at.z;
            if (FlatDist(at, wp) < 15.0f) { Notify("You're already there"); return; }
        }
        if (autoDrive_.on) A::CLEAR_PED_TASKS(c.ped, false, false);
        autoDrive_ = AutoDrive{};
        autoDrive_.on = true;
        autoDrive_.wander = wander;
        autoDrive_.car = c.veh;
        autoDrive_.wp = wp;
        autoDrive_.dest = wander ? wp : RoadNear(wp, at.z);
        autoDrive_.since = c.nowMs;
        AutoDriveTask(c.ped, c.veh);
        const int kmh = Find("veh.apspeed")->i;
        if (wander) Notify("Cruise around: on (" + std::to_string(kmh) + " km/h). Drive yourself to take over");
        else {
            char b[160];
            std::snprintf(b, sizeof(b), "Auto drive: on the way (%d km/h, %.1f km). Drive yourself to take over", kmh,
                          FlatDist(at, autoDrive_.dest) / 1000.0f);
            Notify(b);
        }
    }
    void AutoDriveEnd(const char* why) {
        if (!autoDrive_.on) return;
        autoDrive_.on = false;
        if (Valid(ctx_.ped)) A::CLEAR_PED_TASKS(ctx_.ped, false, false);  // not _IMMEDIATELY: that pulls you out of the seat
        if (why && *why) Notify(why);
    }
    void AutoDriveRetask() {  // speed or style changed in the menu: at once while driving
        if (!autoDrive_.on || autoDrive_.stopping || !ctx_.inVehicle || !Same(ctx_.veh, autoDrive_.car)) return;
        AutoDriveTask(ctx_.ped, ctx_.veh);
    }
    void StepAutoDrive(const Ctx& c) {
        AutoDrive& d = autoDrive_;
        if (!d.on) return;
        // the player's own keys, stick or triggers take over (not while the menu has them, nor in the first second)
        const bool driving = std::fabs(noclipIn_.fwd) > 0.5f || std::fabs(noclipIn_.side) > 0.5f || std::fabs(noclipIn_.up) > 0.5f;
        if (c.nowMs - d.since > 1000 && !menuOpen_ && driving) { AutoDriveEnd("Auto drive off: you're driving"); return; }
        if (static_cast<std::int32_t>(c.nowMs - d.next) < 0) return;
        d.next = c.nowMs + (d.stopping ? 100 : 250);
        if (exists_("IS_PED_DEAD_OR_DYING") && A::IS_PED_DEAD_OR_DYING(c.ped, true)) { AutoDriveEnd(""); return; }
        if (!c.inVehicle || !Same(c.veh, d.car) || !Same(A::GET_PED_IN_VEHICLE_SEAT(c.veh, -1), c.ped)) {
            AutoDriveEnd("Auto drive off: you left the driver's seat");
            return;
        }
        const float speed = A::GET_ENTITY_SPEED(c.veh);
        if (d.stopping) {  // rolling to a stop at the end
            if (speed < 1.0f || static_cast<std::int32_t>(c.nowMs - d.stopUntil) >= 0) {
                if (exists_("SET_VEHICLE_FORWARD_SPEED")) A::SET_VEHICLE_FORWARD_SPEED(c.veh, 0.0f, false);
                d.on = false;
                Notify("Auto drive: you've arrived");
                return;
            }
            if (exists_("SET_VEHICLE_FORWARD_SPEED")) A::SET_VEHICLE_FORWARD_SPEED(c.veh, speed * 0.75f, false);
            return;
        }
        const Vec3 at = A::GET_ENTITY_COORDS(c.veh, true);
        auto arrive = [&] {
            A::CLEAR_PED_TASKS(c.ped, false, false);
            d.stopping = true;
            d.stopUntil = c.nowMs + 4000;
        };
        if (!d.wander) {
            Vec3 wp{};
            if (!WaypointNow(&wp)) {  // the game clears a waypoint the player reaches: near the end that is an arrival
                if (std::min(FlatDist(at, d.dest), FlatDist(at, d.wp)) < 80.0f) arrive();
                else AutoDriveEnd("Auto drive off: the waypoint was removed");
                return;
            }
            if (FlatDist(wp, d.wp) > 25.0f) {  // a new waypoint: go there instead
                if (wp.z == 0.0f) wp.z = at.z;
                d.wp = wp;
                d.dest = RoadNear(wp, at.z);
                d.slow = false;
                d.retries = 0;
                d.stillSince = 0;
                AutoDriveTask(c.ped, c.veh);
                Notify("Auto drive: new waypoint");
                return;
            }
            const float left = std::min(FlatDist(at, d.dest), FlatDist(at, d.wp));
            if (left < 15.0f) { arrive(); return; }
            if (!d.slow && left < 80.0f && Find("veh.apspeed")->i > 40) {  // the last stretch
                d.slow = true;
                if (exists_("SET_DRIVE_TASK_CRUISE_SPEED")) A::SET_DRIVE_TASK_CRUISE_SPEED(c.ped, AutoDriveSpeed());
            }
        }
        // standing still a long time with somewhere to go: the task again, at most five times
        if (speed < 0.5f) {
            if (!d.stillSince) d.stillSince = c.nowMs;
            const std::uint32_t wait = Find("veh.apstyle")->i == 0 ? 25000 : 8000;  // calm waits at lights
            if (c.nowMs - d.stillSince > wait) {
                if (++d.retries > 5) { AutoDriveEnd("Auto drive off: the car isn't moving (no road route?)"); return; }
                d.stillSince = c.nowMs;
                AutoDriveTask(c.ped, c.veh);
            }
        } else {
            d.stillSince = 0;
            if (speed > 5.0f) d.retries = 0;
        }
    }
    // Fly: on larp the game's walking overrides a ped's speed, so pushing the velocity (Z-ROX) only drifted the
    // player up. Fly moves by position like No-clip (one mover), but the player stays visible.
    void ApplyFly(Ctx& c, bool on) {
        if (!on) {
            if (!FeatureOn("tp.noclip")) MoverRelease(c.nowMs);  // falls back to the ground, safe until landing
            Notify("Fly: off");
            return;
        }
        Notify(FeatureOn("tp.noclip") ? "Fly: on, once No-clip is off"
                                      : "Fly: on (W A S D, look to steer, Space up, Ctrl down, Shift faster)");
    }
    void StepFly(Ctx& c) {
        if (FeatureOn("tp.noclip")) return;  // No-clip is running the same mover
        NoclipFly(c, true);
    }
    static std::string Dollars(std::int64_t n) {
        const std::string digits = std::to_string(n < 0 ? -n : n);
        std::string out = n < 0 ? "-$" : "$";
        for (std::size_t i = 0; i < digits.size(); ++i) {
            if (i > 0 && (digits.size() - i) % 3 == 0) out += ',';
            out += digits[i];
        }
        return out;
    }
    // Z-ROX bank.rs after(): the balance after a step, within 0 and the most (a larger balance is kept when adding).
    static std::int64_t BankAfter(std::int64_t now, std::int64_t step) {
        if (step < 0) return now + step > 0 ? now + step : 0;
        const std::int64_t most = now > kMostBank ? now : kMostBank;
        return now > most - step ? most : now + step;
    }
    struct MoneyOp {
        bool bank = false;
        std::uint32_t item = 0;
        std::int64_t amount = 0;  // give: how many; bank: the signed step
        std::int64_t before = 0;
        std::uint32_t start = 0, checkAt = 0;
        bool sent = false, quiet = false;
    };
    std::int64_t CashNow(int which) {
        return exists_("VI_CASH") ? shvi::invoke<std::int64_t>(shvi::sdk::EngineHash("VI_CASH"), which) : -1;
    }
    std::int64_t ItemCountNow(std::uint32_t item) {
        return exists_("VI_ITEM_COUNT") ? shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_ITEM_COUNT"), item) : -1;
    }
    bool StartMoneyOp(const MoneyOp& op) {
        if (moneyOp_) {
            if (!op.quiet) Notify("Still busy with the last money request");
            return false;
        }
        moneyOp_ = op;
        moneyOp_->start = ctx_.nowMs;
        StepMoney();
        return true;
    }
    bool StartGive(std::uint32_t item, std::int64_t amount, bool quiet) {
        MoneyOp op;
        op.item = item;
        op.amount = amount;
        op.quiet = quiet;
        op.before = item == kCashItem ? CashNow(0) : ItemCountNow(item);
        return StartMoneyOp(op);
    }
    void StartBank(int sign) {
        const Feature* s = Find("money.bankstep");
        MoneyOp op;
        op.bank = true;
        op.amount = sign * kBankSteps[s && s->i >= 0 && s->i < 3 ? s->i : 1];
        StartMoneyOp(op);
    }
    std::string GiveRefused(std::uint32_t item, int code) const {
        const bool cash = item == kCashItem;
        switch (code) {
        case -4: return cash ? "The wallet takes no more cash: it is at the game's limit (No wallet limit lifts it). The bank is separate"
                             : "No room for body armour yet: it needs the bag you get later in the story";
        case -2: return "The player has no inventory right now";
        case -1: return "The game has no such item";
        case -7: return "That amount is out of range";
        default: return std::string(cash ? "Giving cash" : "Giving body armour") + " failed (code " + std::to_string(code) + ")";
        }
    }
    // One money request at a time. The inventory calls want the main story script's tick; after 0.75 s any
    // script tick is used.
    void StepMoney() {
        if (!moneyOp_) return;
        MoneyOp& op = *moneyOp_;
        const std::uint32_t now = ctx_.nowMs;
        const bool anyThread = now - op.start >= kMoneyAnyThreadMs;
        if (!op.sent && now - op.start > kMoneyTimeoutMs) {
            const bool quiet = op.quiet;
            moneyOp_.reset();
            if (!quiet) Notify("Money: the game did not take the request in time");
            return;
        }
        if (op.bank) {
            const std::int64_t cur = CashNow(1);
            if (cur < 0) {
                moneyOp_.reset();
                Notify("The bank balance could not be read");
                return;
            }
            const std::int64_t want = BankAfter(cur, op.amount);
            const std::int64_t got = shvi::invoke<std::int64_t>(shvi::sdk::EngineHash("VI_SET_BANK"), want, anyThread);
            if (got == -3) return;  // waits for the story tick
            moneyOp_.reset();
            if (got >= 0) {
                Log("trainer: bank " + std::to_string(cur) + " -> " + std::to_string(got) + " (asked " + std::to_string(want) + ")");
                Notify("Bank: " + Dollars(got));
            } else if (got == -1) {
                Notify("This character has no bank money to change (the bank belongs to Jason and Lucia)");
            } else {
                Notify("The bank balance could not be changed (code " + std::to_string(got) + ")");
            }
            return;
        }
        if (!op.sent) {
            const int r = shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_GIVE_ITEM"), op.item,
                                                     static_cast<std::int32_t>(op.amount), anyThread);
            if (r == 3) return;  // waits for the story tick
            if (r != 1) {
                const MoneyOp failed = op;
                moneyOp_.reset();
                if (!failed.quiet) Notify(GiveRefused(failed.item, r));
                return;
            }
            op.sent = true;
            op.checkAt = now + kMoneyCheckMs;  // it lands on a later frame: say what really arrived then
            return;
        }
        if (static_cast<std::int32_t>(now - op.checkAt) < 0) return;
        const MoneyOp done = op;
        moneyOp_.reset();
        if (done.quiet) return;
        Log("trainer: money: gave " + std::to_string(done.amount) + " of item " + std::to_string(done.item));
        if (done.item == kCashItem) {
            const std::int64_t after = CashNow(0);
            const std::int64_t got = after - done.before;
            if (after < 0 || done.before < 0) Notify("Gave " + Dollars(done.amount));
            else if (got >= done.amount) Notify("+" + Dollars(done.amount) + ": " + Dollars(after) + " on hand");
            else Notify("+" + Dollars(got > 0 ? got : 0) + ": the wallet is full at " + Dollars(after) +
                        ", the game's limit for cash on hand (No wallet limit lifts it)");
        } else {
            const std::int64_t n = ItemCountNow(done.item);
            Notify(n > done.before ? "Body armour: " + std::to_string(n) + " in the inventory; put one on from there"
                                   : "Body armour did not arrive (the inventory has no place for it yet)");
        }
    }
    std::optional<MoneyOp> moneyOp_;
    shvi::ui::Menu* menu_ = nullptr;
    std::uint32_t weaponListTry_ = 0;
    bool walletLifted_ = false, strengthJumpHeld_ = false;
    std::uint32_t failArmedUntil_ = 0;
    std::uint32_t strengthApplied_ = 0, flyLastMs_ = 0, flyAsserted_ = 0;

    // ---- no-clip (Kerosene 0.10, src/noclip.cpp) ----
    static Vec3 DirFrom(const Vec3& rot, bool degrees) {
        const float k = degrees ? 0.0174532925f : 1.0f;
        const float yaw = rot.z * k, pitch = rot.x * k;
        return V(-std::sin(yaw) * std::cos(pitch), std::cos(yaw) * std::cos(pitch), std::sin(pitch));
    }
    // Camera rotations in degrees (GTA V) or radians: learnt by checking which reading points the camera at the player.
    void LearnCamUnits(const Ref& me) {
        if (camUnits_ != 0 || !exists_("GET_GAMEPLAY_CAM_COORD") || !exists_("IS_GAMEPLAY_CAM_RENDERING")) return;
        if (!A::IS_GAMEPLAY_CAM_RENDERING()) return;
        const Vec3 cam = A::GET_GAMEPLAY_CAM_COORD(), rot = A::GET_GAMEPLAY_CAM_ROT(2);
        Vec3 t = A::GET_ENTITY_COORDS(me, true);
        Vec3 d = V(t.x - cam.x, t.y - cam.y, t.z + 0.4f - cam.z);
        const float n = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
        if (n < 0.5f) return;
        d = Mul(d, 1.0f / n);
        const Vec3 a = DirFrom(rot, true), b = DirFrom(rot, false);
        const float dd = a.x * d.x + a.y * d.y + a.z * d.z, dr = b.x * d.x + b.y * d.y + b.z * d.z;
        if (std::fabs(dd - dr) < 0.4f) return;
        if (dd > 0.8f && dd > dr) ++camDegVotes_;
        if (dr > 0.8f && dr > dd) ++camRadVotes_;
        if (camDegVotes_ >= 12 && camDegVotes_ > camRadVotes_ * 4) { camUnits_ = 1; Log("trainer: camera rotations are degrees"); }
        if (camRadVotes_ >= 12 && camRadVotes_ > camDegVotes_ * 4) { camUnits_ = 2; Log("trainer: camera rotations are radians"); }
    }
    void NoclipLook(const Ref& e) {
        if (!Valid(e) || !exists_("SET_ENTITY_ALPHA")) return;
        A::SET_ENTITY_ALPHA(e, 102, false);  // 60 % see-through
    }
    // Let go; it stays invincible until it lands (or 8 s pass).
    void NoclipEndLanding(Ctx& c) {
        if (!noclipLandUntil_) return;
        const bool air = Valid(noclipLandEnt_) && A::DOES_ENTITY_EXIST(noclipLandEnt_) && exists_("IS_ENTITY_IN_AIR") &&
                         A::IS_ENTITY_IN_AIR(noclipLandEnt_);
        if (air && c.nowMs < noclipLandUntil_) return;
        const Feature* god = Find("player.god");
        const bool keep = god && god->on;
        if (exists_("SET_ENTITY_INVINCIBLE")) {
            if (Valid(noclipLandEnt_) && A::DOES_ENTITY_EXIST(noclipLandEnt_) && !(keep && Same(noclipLandEnt_, c.ped)))
                A::SET_ENTITY_INVINCIBLE(noclipLandEnt_, false);
            if (Valid(noclipLandPed_) && A::DOES_ENTITY_EXIST(noclipLandPed_) && !keep) A::SET_ENTITY_INVINCIBLE(noclipLandPed_, false);
        }
        noclipLandEnt_ = noclipLandPed_ = Ref{};
        noclipLandUntil_ = 0;
    }
    // Let go of the player: seen as normal, and kept safe until landing (NoclipEndLanding).
    // Kerosene freecam (no-clip mode): remember where you stood; on exit, back there (unless Move player to camera).
    void FreecamSwitch(Ctx& c, bool on) {
        if (on) {
            freecamStart_ = A::GET_ENTITY_COORDS(c.ped, true);
            freecamHeading_ = exists_("GET_ENTITY_HEADING") ? A::GET_ENTITY_HEADING(c.ped) : 0.0f;
            freecamStay_ = false;
            Notify("Freecam on: W A S D, look to steer, Space up, Ctrl down, Shift faster. You go back on exit.");
            return;
        }
        if (!FeatureOn("tp.noclip") && !FeatureOn("player.fly")) MoverRelease(c.nowMs);
        if (!freecamStay_ && OnMap(freecamStart_))
            shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_PLAYER_TELEPORT"), freecamStart_.x, freecamStart_.y, freecamStart_.z,
                                       freecamHeading_ * 0.0174532925f, true);
        freecamStay_ = false;
        if (!FeatureOn("cam.ghost")) Notify("Freecam off");
    }
    // Kerosene's Ghost Observer: one switch for invisible + everyone and police ignore you + freecam; off puts back
    // what was on before.
    void GhostSwitch(Ctx&, bool on) {
        static const char* const kIds[] = {"player.invisible", "player.ignored", "player.policeignore"};
        if (on) {
            ghostHad_.clear();
            for (const char* id : kIds)
                if (Feature* f = Find(id)) {
                    if (f->on) ghostHad_.push_back(id);
                    else if (Usable(*f)) Set(id, true);
                }
            if (!FeatureOn("cam.freecam")) Set("cam.freecam", true);
            Notify("Ghost observer on: invisible, ignored, freecam");
            return;
        }
        for (const char* id : kIds)
            if (std::find(ghostHad_.begin(), ghostHad_.end(), std::string(id)) == ghostHad_.end() && FeatureOn(id)) Set(id, false);
        if (FeatureOn("cam.freecam")) Set("cam.freecam", false);
        Notify("Ghost observer off");
    }
    // ================================================================ Visuals (ESP, radar, info), after Kerosene
    // Kerosene 0.9 (MIT, src/visuals.cpp): boxes (corner brackets), health bars, dotted tracers, edge markers for
    // hostiles off screen, a mini radar that turns with the camera and an info panel (position, heading, speed, FPS).
    // Drawn from rectangles and text like Kerosene's overlay; the shapes, sizes and colours are Kerosene's.
public:
    const shvi::ui::DrawList& Overlay() const { return overlay_; }
    void SetAspect(float a) { if (a > 0.1f) aspect_ = a; }
private:
    shvi::ui::DrawList overlay_;
    float aspect_ = 16.0f / 9.0f;
    std::uint32_t visFrames_ = 0, visFpsSince_ = 0, visScanAt_ = 0;
    float visFps_ = 0;
    struct VisPed { Ref h; float d; bool hostile; };
    struct VisVeh { Ref h; float d; };
    std::vector<VisPed> visPeds_;
    std::vector<VisVeh> visVehs_;
    std::vector<std::pair<Ref, std::uint32_t>> visHostile_;  // Kerosene: hostile for 4 s after IS_PED_IN_COMBAT last said so
    static constexpr shvi::ui::Color kVisWhite{255, 255, 255, 255}, kVisRed{255, 72, 72, 255}, kVisCyan{62, 224, 240, 255},
        kVisAccent{166, 107, 255, 255}, kVisGreen{76, 224, 106, 255}, kVisYellow{255, 225, 74, 255};
    float PX(float n) const { return n / 1920.0f; }
    float PY(float n) const { return n / 1080.0f; }
    static shvi::ui::Color Alpha(shvi::ui::Color c, float a) {
        a = std::max(0.0f, std::min(1.0f, a));
        c.a = static_cast<std::uint8_t>(c.a * a + 0.5f);
        return c;
    }
    void VRect(float x, float y, float w, float h, shvi::ui::Color c) {
        shvi::ui::DrawCmd d;
        d.kind = shvi::ui::DrawCmd::Rect;
        d.x = x; d.y = y; d.w = w; d.h = h; d.color = c;
        overlay_.push_back(std::move(d));
    }
    void VText(const std::string& t, float x, float y, shvi::ui::Color c, shvi::ui::Align al = shvi::ui::Align::Center) {
        if (t.empty()) return;
        shvi::ui::DrawCmd d;
        d.kind = shvi::ui::DrawCmd::Text;
        d.text = t; d.x = x; d.y = y; d.scale = 0.24f; d.color = c; d.align = al; d.font = 1;
        shvi::ui::DrawCmd o = d;  // Kerosene: a dark outline one pixel down and right
        o.x += PX(1); o.y += PY(1); o.color = Alpha({0, 0, 0, 255}, 0.75f * c.a / 255.0f);
        overlay_.push_back(std::move(o));
        overlay_.push_back(std::move(d));
    }
    bool Project(const Vec3& p, float* x, float* y) {
        alignas(16) float sx[4] = {}, sy[4] = {};
        if (!A::GET_SCREEN_COORD_FROM_WORLD_COORD(p, shvi_p2u(sx), shvi_p2u(sy))) return false;
        if (!(sx[0] >= 0.0f && sx[0] <= 1.0f && sy[0] >= 0.0f && sy[0] <= 1.0f)) return false;
        *x = sx[0]; *y = sy[0];
        return true;
    }
    float CamYaw() {
        const Vec3 r = A::GET_GAMEPLAY_CAM_ROT(2);
        return camUnits_ == 2 ? r.z : r.z * 0.0174532925f;
    }
    static std::string Metres(float d) {
        char b[32];
        if (d >= 1000.0f) std::snprintf(b, sizeof(b), "%.1f km", d / 1000.0f);
        else std::snprintf(b, sizeof(b), "%.0f m", d);
        return b;
    }
    // Kerosene boxShape: corner brackets, with a dark outline.
    void VBox(float x, float y, float w, float h, shvi::ui::Color c) {
        const float tx = PX(1), ty = PY(1);
        auto shape = [&](float ox, float oy, shvi::ui::Color col) {
            const float X = x - ox, Y = y - oy, W = w + 2 * ox, H = h + 2 * oy, TX = tx + 2 * ox, TY = ty + 2 * oy;
            const float lx = W * 0.28f, ly = H * 0.22f;
            VRect(X, Y, lx, TY, col);             VRect(X, Y, TX, ly, col);
            VRect(X + W - lx, Y, lx, TY, col);    VRect(X + W - TX, Y, TX, ly, col);
            VRect(X, Y + H - TY, lx, TY, col);    VRect(X, Y + H - ly, TX, ly, col);
            VRect(X + W - lx, Y + H - TY, lx, TY, col); VRect(X + W - TX, Y + H - ly, TX, ly, col);
        };
        shape(PX(1), PY(1), Alpha({0, 0, 0, 255}, 0.6f * c.a / 255.0f));
        shape(0, 0, c);
    }
    void VHealth(float x, float y, float h, int hp, int maxHp, float a) {
        if (maxHp <= 0) return;
        const float f = std::max(0.0f, std::min(1.0f, static_cast<float>(hp) / static_cast<float>(maxHp)));
        const float w = PX(3), gap = PX(4);
        const shvi::ui::Color c = f > 0.6f ? kVisGreen : f > 0.3f ? kVisYellow : kVisRed;
        VRect(x - gap - w - PX(1), y - PY(1), w + PX(2), h + PY(2), Alpha({0, 0, 0, 255}, 0.7f * a));
        VRect(x - gap - w, y + h * (1.0f - f), w, h * f, Alpha(c, a));
    }
    void VDotted(float x0, float y0, float x1, float y1, shvi::ui::Color c) {
        const float px = (x1 - x0) / PX(1), py = (y1 - y0) / PY(1);
        const int n = std::max(2, std::min(24, static_cast<int>(std::sqrt(px * px + py * py) / 16.0f)));
        const float sx = PX(2), sy = PY(2);
        for (int i = 0; i <= n; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(n);
            VRect(x0 + (x1 - x0) * t - sx * 0.5f, y0 + (y1 - y0) * t - sy * 0.5f, sx, sy, c);
        }
    }
    void VEdgeArrow(const Vec3& p, const Vec3& cam, float yaw, shvi::ui::Color c, const std::string& text) {
        const float dx = p.x - cam.x, dy = p.y - cam.y;
        const float r = dx * std::cos(yaw) + dy * std::sin(yaw), f = -dx * std::sin(yaw) + dy * std::cos(yaw);
        const float ang = std::atan2(r, f);
        const float x = 0.5f + std::sin(ang) * 0.44f, y = 0.5f - std::cos(ang) * 0.40f;
        const float s = PX(9), sy = PY(9);
        VRect(x - s * 0.5f - PX(1), y - sy * 0.5f - PY(1), s + PX(2), sy + PY(2), Alpha({0, 0, 0, 255}, 0.7f * c.a / 255.0f));
        VRect(x - s * 0.5f, y - sy * 0.5f, s, sy, c);
        VText(text, x, y + sy + 0.008f, c);
    }
    bool VisHostile(const Ref& p, const Ref& me, std::uint32_t now) {
        auto it = std::find_if(visHostile_.begin(), visHostile_.end(), [&](const auto& e) { return Same(e.first, p); });
        if (A::IS_PED_IN_COMBAT(p, me)) {
            if (it == visHostile_.end()) {
                if (visHostile_.size() >= 128) visHostile_.erase(visHostile_.begin());
                visHostile_.emplace_back(p, now);
            } else {
                it->second = now;
            }
            return true;
        }
        return it != visHostile_.end() && now - it->second < 4000;
    }
    void BuildOverlay(Ctx& c) {
        overlay_.clear();
        ++visFrames_;
        if (c.nowMs - visFpsSince_ >= 500) {
            visFps_ = visFpsSince_ ? visFrames_ * 1000.0f / static_cast<float>(c.nowMs - visFpsSince_) : 0.0f;
            visFrames_ = 0;
            visFpsSince_ = c.nowMs;
        }
        const bool peds = FeatureOn("vis.peds"), vehs = FeatureOn("vis.vehicles"), radar = FeatureOn("vis.radar"),
                   info = FeatureOn("vis.info"), fps = FeatureOn("vis.fps");
        if (!peds && !vehs && !radar && !info && !fps) return;
        if (settings.cleanMode && !(menu_ && menu_->IsOpen())) return;  // Kerosene: clean recording draws nothing while the menu is closed
        const Feature* df = Find("vis.distance");
        const float range = df ? df->f : 100.0f;
        const Vec3 me = A::GET_ENTITY_COORDS(c.ped, true);
        LearnCamUnits(c.ped);
        // Kerosene scans the world a few times a second, then draws every frame.
        if ((peds || vehs || radar) && c.nowMs - visScanAt_ >= 250) {
            visScanAt_ = c.nowMs;
            visPeds_.clear();
            visVehs_.clear();
            if (peds || radar)
                for (const Ref& p : Nearby(c, SHVI_ENTITY_PED, range, false)) {
                    if (Same(p, c.ped) || A::IS_PED_DEAD_OR_DYING(p, true)) continue;
                    const Vec3 at = A::GET_ENTITY_COORDS(p, true);
                    visPeds_.push_back({p, std::sqrt(Dist2(at, me)), VisHostile(p, c.ped, c.nowMs)});
                }
            if (vehs || radar)
                for (const Ref& v : Nearby(c, SHVI_ENTITY_VEHICLE, range, false)) {
                    if (c.inVehicle && Same(v, c.veh)) continue;
                    visVehs_.push_back({v, std::sqrt(Dist2(A::GET_ENTITY_COORDS(v, true), me))});
                }
            std::sort(visPeds_.begin(), visPeds_.end(), [](const VisPed& a, const VisPed& b) { return a.d < b.d; });
            std::sort(visVehs_.begin(), visVehs_.end(), [](const VisVeh& a, const VisVeh& b) { return a.d < b.d; });
        }
        const float yaw = CamYaw();
        const Vec3 cam = exists_("GET_FINAL_RENDERED_CAM_COORD") ? A::GET_FINAL_RENDERED_CAM_COORD() : me;
        const bool health = FeatureOn("vis.health"), tracers = FeatureOn("vis.tracers"), arrows = FeatureOn("vis.arrows");
        if (peds) {
            int drawn = 0;
            for (const VisPed& e : visPeds_) {
                if (drawn >= 15) break;  // Kerosene's default most at once
                if (!A::DOES_ENTITY_EXIST(e.h)) continue;
                const Vec3 p = A::GET_ENTITY_COORDS(e.h, true);
                const float d = std::sqrt(Dist2(p, me));
                if (d > range) continue;
                ++drawn;
                const float a = 1.0f - 0.55f * d / range;
                const shvi::ui::Color col = Alpha(e.hostile ? kVisRed : kVisWhite, a);
                float hx, hy, fx, fy;
                if (!Project(V(p.x, p.y, p.z + 0.85f), &hx, &hy) || !Project(V(p.x, p.y, p.z - 1.0f), &fx, &fy)) {
                    if (arrows && e.hostile) VEdgeArrow(p, cam, yaw, col, Metres(d));
                    continue;
                }
                const float h = std::max(PY(6), fy - hy), w = h * 0.42f / aspect_;
                const float x = (hx + fx) * 0.5f - w * 0.5f, y = hy;
                VBox(x, y, w, h, col);
                if (health) VHealth(x, y, h, A::GET_ENTITY_HEALTH(e.h), A::GET_ENTITY_MAX_HEALTH(e.h, false), a);
                if (tracers) VDotted(0.5f, 1.0f, (hx + fx) * 0.5f, fy, Alpha(col, 0.8f));
                VText(std::string(e.hostile ? "Hostile  " : "") + Metres(d), x + w * 0.5f, y - 0.018f, col);
            }
        }
        if (vehs) {
            int drawn = 0;
            for (const VisVeh& e : visVehs_) {
                if (drawn >= 10) break;
                if (!A::DOES_ENTITY_EXIST(e.h)) continue;
                const Vec3 p = A::GET_ENTITY_COORDS(e.h, true);
                const float d = std::sqrt(Dist2(p, me));
                if (d > range) continue;
                ++drawn;
                const float a = 1.0f - 0.55f * d / range;
                const shvi::ui::Color col = Alpha(kVisCyan, a);
                // Kerosene: the 8 corners of a car-sized box turned with it; the 2D box encloses them.
                const float dim[3] = {4.6f, 2.0f, 1.5f};
                const float hd = A::GET_ENTITY_HEADING(e.h) * 0.0174532925f;
                const float fxv = -std::sin(hd), fyv = std::cos(hd), rxv = std::cos(hd), ryv = std::sin(hd);
                float x0 = 2, y0 = 2, x1 = -1, y1 = -1;
                int seen = 0;
                for (int i = 0; i < 8; ++i) {
                    const float l = (i & 1 ? 0.5f : -0.5f) * dim[0], wv = (i & 2 ? 0.5f : -0.5f) * dim[1], z = i & 4 ? dim[2] - 0.6f : -0.6f;
                    float sx, sy;
                    if (!Project(V(p.x + fxv * l + rxv * wv, p.y + fyv * l + ryv * wv, p.z + z), &sx, &sy)) continue;
                    ++seen;
                    x0 = std::min(x0, sx); x1 = std::max(x1, sx);
                    y0 = std::min(y0, sy); y1 = std::max(y1, sy);
                }
                if (seen < 4) continue;
                VBox(x0, y0, x1 - x0, y1 - y0, col);
                if (health) VHealth(x0, y0, y1 - y0, A::GET_ENTITY_HEALTH(e.h), A::GET_ENTITY_MAX_HEALTH(e.h, false), a);
                if (tracers) VDotted(0.5f, 1.0f, (x0 + x1) * 0.5f, y1, Alpha(col, 0.8f));
                VText(CarLabel(ModelOf(e.h)) + "  " + Metres(d), (x0 + x1) * 0.5f, y0 - 0.016f, col);
            }
        }
        if (radar) {  // Kerosene drawRadar: top right, medium, turns with the camera
            const float rh = 0.21f, rw = rh / aspect_, rx = 1.0f - rw - 0.020f / aspect_, ry = 0.050f;
            VRect(rx, ry, rw, rh, Alpha({10, 7, 19, 255}, 0.78f));
            VRect(rx, ry, rw, PY(2), kVisAccent);
            VRect(rx, ry + rh * 0.5f, rw, PY(1), Alpha(kVisWhite, 0.10f));
            VRect(rx + rw * 0.5f, ry, PX(1), rh, Alpha(kVisWhite, 0.10f));
            VText(Metres(range), rx + rw - PX(24), ry + rh - 0.022f, Alpha(kVisWhite, 0.6f));
            const float cs = std::cos(yaw), sn = std::sin(yaw), cx = rx + rw * 0.5f, cy = ry + rh * 0.5f;
            auto place = [&](const Vec3& p, float* px, float* py) {
                const float dx = p.x - me.x, dy = p.y - me.y;
                const float nx = (dx * cs + dy * sn) / range, ny = (-dx * sn + dy * cs) / range;
                if (std::max(std::fabs(nx), std::fabs(ny)) > 0.94f) return false;
                *px = cx + nx * rw * 0.5f;
                *py = cy - ny * rh * 0.5f;
                return true;
            };
            const float dot = 4.0f;
            for (const VisVeh& e : visVehs_) {
                float px, py;
                if (!A::DOES_ENTITY_EXIST(e.h) || !place(A::GET_ENTITY_COORDS(e.h, true), &px, &py)) continue;
                VRect(px - PX(dot), py - PY(dot * 0.6f), PX(dot * 2), PY(dot * 1.2f), Alpha(kVisCyan, 0.8f));
            }
            for (const VisPed& e : visPeds_) {
                float px, py;
                if (!A::DOES_ENTITY_EXIST(e.h) || !place(A::GET_ENTITY_COORDS(e.h, true), &px, &py)) continue;
                VRect(px - PX(dot * 0.5f), py - PY(dot * 0.5f), PX(dot), PY(dot), e.hostile ? kVisRed : kVisWhite);
            }
            for (int r = 0; r < 6; ++r) {  // you: a small chevron
                const float half = PX(r * 0.8f + 1.0f);
                VRect(cx - half, cy - PY(3) + PY(static_cast<float>(r)), half * 2.0f, PY(1), kVisAccent);
            }
        }
        if (info || fps) {  // Kerosene drawInfo: top right lines (under the radar when it is on)
            std::vector<std::string> lines;
            char b[96];
            if (info) {
                std::snprintf(b, sizeof(b), "X %.1f  Y %.1f  Z %.1f", me.x, me.y, me.z);
                lines.emplace_back(b);
                float hdg = A::GET_ENTITY_HEADING(c.ped);
                std::snprintf(b, sizeof(b), "Heading %.0f", hdg);
                lines.emplace_back(b);
                const float sp = A::GET_ENTITY_SPEED(c.inVehicle ? c.veh : c.ped) * 3.6f;
                std::snprintf(b, sizeof(b), "Speed %.0f km/h", sp);
                lines.emplace_back(b);
            }
            if (fps || info) {
                std::snprintf(b, sizeof(b), "FPS %.0f", visFps_);
                lines.emplace_back(b);
            }
            const float x = 1.0f - 0.012f, line = 0.022f;
            float y = radar ? 0.050f + 0.21f + 0.012f : 0.050f;
            const float w = 0.12f;
            VRect(x - w, y - 0.004f, w + 0.006f, line * lines.size() + 0.008f, Alpha({10, 7, 19, 255}, 0.70f));
            for (const std::string& l : lines) {
                VText(l, x, y + line * 0.5f - 0.008f, kVisWhite, shvi::ui::Align::Right);
                y += line;
            }
        }
    }
    // ================================================================ favourite options and their hotkeys
    // Any option can be a favourite (Favourites > Add a favourite). Each one runs from its own key without opening the
    // menu: a keyboard key and a controller combination, both chosen by the player (a new favourite gets the next free
    // F key and LB combination). Kept in trainer_favourite_options.txt. Recently used: the last 8 options run from the menu.
public:
    struct HotKey { const char* name; int code; };
    static const std::vector<HotKey>& KeyChoices() {
        static const std::vector<HotKey> k = {
            {"None", 0}, {"F5", 0x74}, {"F6", 0x75}, {"F7", 0x76}, {"F8", 0x77}, {"F9", 0x78}, {"F10", 0x79}, {"F11", 0x7A},
            {"F12", 0x7B}, {"Insert", 0x2D}, {"Delete", 0x2E}, {"Home", 0x24}, {"End", 0x23}, {"Page Up", 0x21},
            {"Page Down", 0x22}, {"Numpad 1", 0x61}, {"Numpad 2", 0x62}, {"Numpad 3", 0x63}, {"Numpad 4", 0x64},
            {"Numpad 5", 0x65}, {"Numpad 6", 0x66}, {"Numpad 7", 0x67}, {"Numpad 8", 0x68}, {"Numpad 9", 0x69},
            {"Numpad 0", 0x60},
            // v0.7.2 (Kerosene 0.11.0's Key Bindings): letters and digits too, alone or with Ctrl, Shift or Alt
            {"A", 'A'}, {"B", 'B'}, {"C", 'C'}, {"D", 'D'}, {"E", 'E'}, {"F", 'F'}, {"G", 'G'}, {"H", 'H'}, {"I", 'I'},
            {"J", 'J'}, {"K", 'K'}, {"L", 'L'}, {"M", 'M'}, {"N", 'N'}, {"O", 'O'}, {"P", 'P'}, {"Q", 'Q'}, {"R", 'R'},
            {"S", 'S'}, {"T", 'T'}, {"U", 'U'}, {"V", 'V'}, {"W", 'W'}, {"X", 'X'}, {"Y", 'Y'}, {"Z", 'Z'},
            {"1", '1'}, {"2", '2'}, {"3", '3'}, {"4", '4'}, {"5", '5'}, {"6", '6'}, {"7", '7'}, {"8", '8'}, {"9", '9'},
            {"0", '0'}};
        return k;
    }
    // XInput bits: D-pad up 0x1, down 0x2, left 0x4, right 0x8, LB 0x100, RB 0x200, A 0x1000, B 0x2000, X 0x4000, Y 0x8000.
    // RB + D-pad left is left out: it opens the menu.
    static const std::vector<HotKey>& PadChoices() {
        static const std::vector<HotKey> k = {
            {"None", 0}, {"LB + D-pad up", 0x0101}, {"LB + D-pad down", 0x0102}, {"LB + D-pad left", 0x0104},
            {"LB + D-pad right", 0x0108}, {"LB + A", 0x1100}, {"LB + B", 0x2100}, {"LB + X", 0x4100}, {"LB + Y", 0x8100},
            {"RB + D-pad up", 0x0201}, {"RB + D-pad down", 0x0202}, {"RB + D-pad right", 0x0208}, {"RB + A", 0x1200},
            {"RB + B", 0x2200}, {"RB + X", 0x4200}, {"RB + Y", 0x8200}};
        return k;
    }
    // From the plugin every frame: keyDown(vk) reads the keyboard, pad is the controller's buttons. Runs a favourite
    // whose key or combination was just pressed. Not while the menu is open (its keys drive the menu) or typing.
    // A key with Ctrl, Shift or Alt held (Kerosene's Key Bindings: Alt+E). "None": as before for the F keys, Insert,
    // Delete, Home, End, Page keys and the numpad (any modifier); a letter or digit alone needs Ctrl and Alt up, so E
    // and Alt+E can be two bindings.
    static const std::vector<std::string>& ModChoices() {
        static const std::vector<std::string> m = {"None", "Ctrl", "Shift", "Alt"};
        return m;
    }
    static bool KeyPressed(const std::function<bool(int)>& keyDown, int key, int mod) {
        const int vk = KeyChoices()[static_cast<std::size_t>(std::clamp(key, 0, static_cast<int>(KeyChoices().size()) - 1))].code;
        if (!vk || !keyDown || !keyDown(vk)) return false;
        const bool ctrl = keyDown(0x11), shift = keyDown(0x10), alt = keyDown(0x12);
        switch (mod) {
            case 1: return ctrl && !alt;
            case 2: return shift && !ctrl && !alt;
            case 3: return alt && !ctrl;
            default: return !((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) || (!ctrl && !alt);
        }
    }
    static std::string KeyLabel(int key, int mod) {
        const std::string k = KeyChoices()[static_cast<std::size_t>(std::clamp(key, 0, static_cast<int>(KeyChoices().size()) - 1))].name;
        return mod > 0 && mod < static_cast<int>(ModChoices().size()) ? ModChoices()[static_cast<std::size_t>(mod)] + "+" + k : k;
    }
    // Settings > While the menu is open (2026-12-13, 4Sitam4's idea, like the radio wheel): Kerosene's game speed
    // (MIT; SET_TIME_SCALE held every frame while slowed, set back once) held while the menu is open. Runs after
    // Tick, so it wins over the game speed rows; on close the speed they ask for is written again.
    // 2026-12-14 (players on VODKA 0.7.3: the slow motion did nothing): SET_TIME_SCALE combines the time scales with a
    // maximum while the game's max mode is set (vi_menyoo.h), and the game sets that flag itself too, so 0.5 or 0.25
    // against the game's own 1 gave 1. The likely cause, not yet confirmed in game: the flag is now cleared right before
    // each write while the menu slows the game, as ApplyGameSpeed does for speeds of 1 or less.
    void StepMenuSlow() {
        static constexpr float kScale[] = {1.0f, 0.5f, 0.25f, 0.0f};
        if (settings.menuSlow > 0 && menuOpen_ && exists_("SET_TIME_SCALE")) {
            if (exists_("VI_TIME_SCALE_MAX_MODE")) {
                const std::int32_t rc = shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_TIME_SCALE_MAX_MODE"), false);
                timeMaxMode_ = false;
                if (!menuSlowed_ && rc != 1) Log("trainer: menu slow motion: max mode not cleared (" + std::to_string(rc) + ")");
            }
            const float scale = kScale[std::clamp(settings.menuSlow, 0, 3)];
            A::SET_TIME_SCALE(scale);
            if (!menuSlowed_) {
                char line[96];
                std::snprintf(line, sizeof line, "trainer: menu slow motion %.2f on", scale);
                Log(line);
            }
            menuSlowed_ = true;
        } else if (menuSlowed_) {
            menuSlowed_ = false;
            const Feature* pause = Find("world.pause");
            ApplyGameSpeed(pause && pause->on ? 0.0f : SpeedWanted());
        }
    }
    // Settings > Blur behind the menu (2026-12-13, as the weapon wheel does): the game's own pause-menu blur, the
    // AnimPostFX stack HUD_PauseMenu, played while the menu is open and stopped once it closes. Port of VISE's
    // Graphics::animpostfx_play / animpostfx_stop (letilav0, MIT): stack hash and natives from VISE.
    // 2026-12-13 play test: HUD_PauseMenu alone showed nothing. Each stack is now preloaded and played at full strength,
    // and 1 s later the game is asked whether it plays; if not, the next pause-menu stack from VISE's notes
    // (docs/re-deep/interiors-props-timecycles-1.0.2.1.md: UI_PauseTransition, the pause screen's first stack
    // 0xA2CB4BE0, SwitchHUDIn) is tried. The log says which one played.
    static constexpr std::uint32_t kMenuBlurStacks[] = {0xF4089660u /* HUD_PauseMenu */, 0x233BEDAAu /* UI_PauseTransition */,
                                                       0xA2CB4BE0u /* pause screen, first stack */, 0xB2895E1Bu /* SwitchHUDIn */};
    void PostFx(const char* native, std::uint32_t stack) { shvi::invoke<void>(shvi::sdk::EngineHash(native), static_cast<std::int32_t>(stack)); }
    void PlayMenuBlur() {
        const std::uint32_t s = kMenuBlurStacks[menuBlurPick_];
        if (exists_("_ANIMPOSTFX_PRELOAD_POSTFX_BY_STACKHASH")) PostFx("_ANIMPOSTFX_PRELOAD_POSTFX_BY_STACKHASH", s);
        PostFx("_ANIMPOSTFX_PLAY_TAG", s);
        SetMenuBlurStrength();
        menuBlurAt_ = ctx_.nowMs;
        menuBlurChecked_ = false;
    }
    // Settings > Blur strength: the stack's strength (0..1), written again when the setting changes while it plays.
    void SetMenuBlurStrength() {
        menuBlurStrengthSet_ = settings.menuBlurStrength;
        if (!exists_("_ANIMPOSTFX_SET_STRENGTH")) return;
        shvi::invoke<void>(shvi::sdk::EngineHash("_ANIMPOSTFX_SET_STRENGTH"), static_cast<std::int32_t>(kMenuBlurStacks[menuBlurPick_]),
                           std::clamp(settings.menuBlurStrength, 10, 100) / 100.0f);
    }
    void StepMenuBlur() {
        const bool want = settings.menuBlur && menuOpen_ && exists_("_ANIMPOSTFX_PLAY_TAG") && exists_("_ANIMPOSTFX_STOP_STACKHASH_POSTFX");
        if (want != menuBlurred_) {
            menuBlurred_ = want;
            if (want) PlayMenuBlur();
            else PostFx("_ANIMPOSTFX_STOP_STACKHASH_POSTFX", kMenuBlurStacks[menuBlurPick_]);
            return;
        }
        if (want && menuBlurStrengthSet_ != settings.menuBlurStrength) SetMenuBlurStrength();
        if (!want || menuBlurChecked_ || ctx_.nowMs - menuBlurAt_ < 1000 || !exists_("_ANIMPOSTFX_IS_STACKHASH_PLAYING")) return;
        menuBlurChecked_ = true;
        const std::uint32_t s = kMenuBlurStacks[menuBlurPick_];
        const bool playing = shvi::invoke<bool>(shvi::sdk::EngineHash("_ANIMPOSTFX_IS_STACKHASH_PLAYING"), static_cast<std::int32_t>(s));
        char line[160];
        std::snprintf(line, sizeof line, "trainer: menu blur stack 0x%08X %s", s, playing ? "plays" : "does not play");
        Log(line);
        if (playing || menuBlurPick_ + 1 >= static_cast<int>(std::size(kMenuBlurStacks))) return;
        PostFx("_ANIMPOSTFX_STOP_STACKHASH_POSTFX", s);
        ++menuBlurPick_;
        PlayMenuBlur();
    }
    bool MenuDimmed() const { return settings.menuBlur && menuOpen_; }  // trainer_main draws the dark layer
    // The dark layer's alpha: 110 at full strength (the look since 0.7.4), less with a lower Blur strength.
    std::uint8_t MenuDimAlpha() const { return static_cast<std::uint8_t>(110 * std::clamp(settings.menuBlurStrength, 10, 100) / 100); }
    // Options left out of the menu only because Settings > Show experimental options is off.
    int HiddenExperimental() const {
        int n = 0;
        for (const auto& f : features_) n += f.available && !f.hidden && f.experimental ? 1 : 0;
        return n;
    }
    void Hotkeys(const std::function<bool(int)>& keyDown, std::uint16_t pad, bool menuOpen, bool typing) {
        menuOpen_ = menuOpen;
        StepMenuBlur();  // first: the slow motion's write must come after anything that starts with the blur
        StepMenuSlow();
        for (FavOption& o : favOptions_) {
            const int combo = PadChoices()[static_cast<std::size_t>(std::clamp(o.pad, 0, static_cast<int>(PadChoices().size()) - 1))].code;
            const bool k = o.key && KeyPressed(keyDown, o.key, o.mod);
            const bool b = combo && (pad & combo) == combo;
            if (!menuOpen && !typing && ((k && !o.keyHeld) || (b && !o.padHeld))) RunFavOption(o.id);
            o.keyHeld = k;
            o.padHeld = b;
        }
        // Quick menu (WorldSmith's, GPL-3.0): its own key or combination opens the menu on Favourites
        const int qcombo = PadChoices()[static_cast<std::size_t>(std::clamp(settings.quickPad, 0, static_cast<int>(PadChoices().size()) - 1))].code;
        const bool qk = settings.quickKey && KeyPressed(keyDown, settings.quickKey, settings.quickMod);
        const bool qb = qcombo && (pad & qcombo) == qcombo;
        if (!menuOpen && !typing && ((qk && !quickKeyHeld_) || (qb && !quickPadHeld_))) quickOpen_ = true;
        quickKeyHeld_ = qk;
        quickPadHeld_ = qb;
        // Animal controls (Kerosene 0.10, MIT): R / pad B attack, Space / pad A jump, E / pad X call, X lands. On the press.
        {
            const bool free = !menuOpen && !typing;
            const bool r = free && keyDown && keyDown('R'), sp = free && keyDown && keyDown(0x20), e = free && keyDown && keyDown('E'),
                       x = free && keyDown && keyDown('X');
            const std::uint16_t down = static_cast<std::uint16_t>(pad & ~animPadPrev_);
            animPadPrev_ = pad;
            if (r && !animKeys_[0]) animAttack_ = true;
            if (sp && !animKeys_[1]) animJump_ = true;
            if (e && !animKeys_[2]) animCall_ = true;
            if (x && !animKeys_[3]) animLand_ = true;
            animKeys_[0] = r; animKeys_[1] = sp; animKeys_[2] = e; animKeys_[3] = x;
            // Prone (worldsmith by worldsmithh): F3 lies down or gets up, unless F3 is the second menu key.
            const bool f3 = free && keyDown && settings.menuKey != 0x72 && keyDown(0x72);
            if (f3 && !proneKeyHeld_ && FeatureOn("player.prone")) ProneFlip();
            proneKeyHeld_ = f3;
            if (free) {
                if (down & 0x2000) animPadB_ = true;
                if (down & 0x1000) animJump_ = true;
                if (down & 0x4000) animCall_ = true;
            }
        }
    }
    // The quick menu's key was pressed: the plugin opens the menu on this page (once).
    bool TakeQuickOpen() { const bool q = quickOpen_; quickOpen_ = false; return q; }
    const shvi::ui::Page* FavouritesPage() const { return favOptPage_; }
private:
    struct FavOption {
        std::string id;
        int key = 0, pad = 0;  // indexes into KeyChoices / PadChoices
        int mod = 0;           // ModChoices: none, Ctrl, Shift, Alt
        bool keyHeld = false, padHeld = false;
    };
    bool quickOpen_ = false, quickKeyHeld_ = false, quickPadHeld_ = false;
    // ---- Animal controls, ported from Kerosene 0.10.1 src/animals.cpp (ACDevkit and contributors, MIT; see NOTICE).
    // As an animal the game gives you its movement only: attack (a pounce, then the animal's own bite clip and the hit),
    // jump (or a hop), call (bark / warn / cry), held still (its own reactions blocked), and birds fly toward the camera.
    bool animKeys_[4] = {};
    std::uint16_t animPadPrev_ = 0;
    bool animAttack_ = false, animJump_ = false, animCall_ = false, animLand_ = false, animPadB_ = false;
    struct Animal {
        Ref ped{};
        ModelKey model = 0;
        bool animal = false, bird = false, water = false, dog = false;
        int size = 1;
        std::string name, label;
        std::uint32_t nextLook = 0;
        Ref target{};
        std::uint32_t attackUntil = 0, attackFrom = 0, pounceUntil = 0;
        bool hit = false;
        int pounceFrames = 0;
        float pounceSpeed = 0;
        Vec3 biteAt{};
        std::uint32_t callUntil = 0;
        Vec3 callAt{};
        std::uint32_t lastInput = 0, stageAt = 0, nextBlock = 0;
        int stage = 0, driftLogged = 0;
        Ref blocked{};
        std::uint32_t jumpCheck = 0;
        int hopFrames = 0;
        bool hopLogged = false;
        bool flying = false, landing = false;
        std::uint32_t nextFly = 0, flyFrom = 0;
        bool told = false;
    };
    Animal an_{};
    static bool Has(const std::string& s, const char* w) { return s.find(w) != std::string::npos; }
    static std::uint32_t Joaat(const char* t) {  // Jenkins one-at-a-time, lower case (the game's names)
        std::uint32_t h = 0;
        for (; *t; ++t) {
            h += static_cast<std::uint8_t>(*t >= 'A' && *t <= 'Z' ? *t + 32 : *t);
            h += h << 10;
            h ^= h >> 6;
        }
        h += h << 3;
        h ^= h >> 11;
        h += h << 15;
        return h;
    }
    void AnimalLook(const Ref& me) {
        const ModelKey m = ModelOf(me);
        if (Same(me, an_.ped) && m == an_.model) return;
        Animal fresh{};
        fresh.ped = me;
        fresh.model = m;
        fresh.blocked = an_.blocked;
        an_ = fresh;
        for (const auto& pm : kPedModels)
            if (pm.key == m) { an_.name = pm.model; an_.label = pm.name; break; }
        const std::string& n = an_.name;
        an_.animal = (exists_("GET_IS_ANIMAL") && A::GET_IS_ANIMAL(me)) || n.rfind("cr", 0) == 0 || n.rfind("a_c_", 0) == 0;
        an_.bird = an_.animal && ((exists_("_GET_IS_BIRD") && A::_GET_IS_BIRD(me)) || n.rfind("crb_", 0) == 0 || Has(n, "parrot") ||
                                  Has(n, "goose") || Has(n, "_bat_") || Has(n, "fly_blow"));
        if (Has(n, "chicken") || Has(n, "dodo") || Has(n, "peafowl") || Has(n, "turkey")) an_.bird = false;  // they don't fly
        an_.water = an_.animal && (n.rfind("crf_", 0) == 0 || Has(n, "whale") || Has(n, "dolphin") || Has(n, "manatee"));
        an_.dog = Has(n, "_dog_");
        static const char* const kLarge[] = {"bear", "panther", "tiger", "alligator", "crocodile", "caiman", "shark", "boar", "cattle",
                                             "horse", "whale", "manatee", "dolphin", "bobcat"};
        static const char* const kSmall[] = {"rat", "mouse", "squirrel", "frog", "toad", "crab", "crawfish", "lobster", "fly_", "tarantula",
                                             "chihuahua", "maltese", "yorkshire", "rabbit", "finch", "sparrow", "chickadee", "robin"};
        for (const char* w : kLarge) if (Has(n, w)) an_.size = 2;
        for (const char* w : kSmall) if (Has(n, w)) an_.size = 0;
        if (an_.animal) {
            char b[200];
            std::snprintf(b, sizeof(b), "animal: became %s (bird %d, water %d, size %d)", n.c_str(), an_.bird, an_.water, an_.size);
            Log(b);
        }
    }
    float AnReach() const { return an_.size == 2 ? 3.2f : an_.size == 1 ? 2.4f : 1.4f; }
    float AnPounce() const { return AnReach() + (an_.size == 2 ? 4.0f : an_.size == 1 ? 3.5f : 1.6f); }
    int AnDamage() const { return an_.size == 2 ? 90 : an_.size == 1 ? 45 : 10; }
    static float HeadingTo(const Vec3& a, const Vec3& b) { return std::atan2(-(b.x - a.x), b.y - a.y); }  // radians, GTA VI's unit
    static float Flat(const Vec3& a, const Vec3& b) { return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y)); }
    std::uint32_t AnWeapon() const {
        const std::string& n = an_.name;
        if (Has(n, "alligator") || Has(n, "crocodile") || Has(n, "caiman")) return Joaat("weapon_alligator");
        if (Has(n, "bear")) return Joaat("weapon_bear");
        if (Has(n, "panther") || Has(n, "bobcat") || Has(n, "tiger")) return Joaat("weapon_cougar");
        if (Has(n, "horse")) return Joaat("weapon_horse");
        if (Has(n, "shark")) return Joaat("weapon_shark");
        if (Has(n, "snake")) return Joaat("weapon_snake");
        return Joaat("weapon_animal");
    }
    // The ped to attack or call at: in front within `reach`, else the nearest within half of it.
    Ref AnTarget(const Ctx& c, float reach) {
        const Vec3 at = A::GET_ENTITY_COORDS(c.ped, true);
        const float h = A::GET_ENTITY_HEADING(c.ped);  // radians
        const float fx = -std::sin(h), fy = std::cos(h);
        Ref best{};
        float bestScore = 1e9f;
        for (const Ref& p : Nearby(c, SHVI_ENTITY_PED, reach, true)) {
            if (A::IS_PED_DEAD_OR_DYING(p, true)) continue;
            const Vec3 o = A::GET_ENTITY_COORDS(p, true);
            const float dx = o.x - at.x, dy = o.y - at.y, d = std::sqrt(dx * dx + dy * dy + (o.z - at.z) * (o.z - at.z));
            if (d > reach) continue;
            const float facing = d > 0.01f ? (dx * fx + dy * fy) / std::sqrt(dx * dx + dy * dy + 1e-6f) : 1.0f;
            if (facing < 0.2f && d > reach * 0.5f) continue;
            const float score = d * (facing > 0.5f ? 1.0f : 2.0f);
            if (score < bestScore) { bestScore = score; best = p; }
        }
        return best;
    }
    void AnHit(const Ctx& c) {
        if (an_.hit || !Valid(an_.target) || !A::DOES_ENTITY_EXIST(an_.target)) return;
        const Vec3 a = A::GET_ENTITY_COORDS(c.ped, true), b = A::GET_ENTITY_COORDS(an_.target, true);
        if (std::sqrt(Dist2(a, b)) > AnReach()) return;
        an_.hit = true;
        A::APPLY_DAMAGE_TO_PED(an_.target, AnDamage(), 0, c.ped, false, AnWeapon());
        A::PLAY_PAIN(an_.target, 1, 0.0f, false, false);
        const float l = std::max(0.1f, Flat(a, b)), f = an_.size == 2 ? 40.0f : an_.size == 1 ? 18.0f : 4.0f;  // knocked back
        A::APPLY_FORCE_TO_ENTITY(an_.target, 1, V((b.x - a.x) / l * f, (b.y - a.y) / l * f, f * 0.25f), V(0, 0, 0), 0, false, true, true, false, true);
        Log("animal: " + an_.name + " hit for " + std::to_string(AnDamage()));
    }
    void AnBite(const Ctx& c) {
        an_.pounceUntil = 0;
        an_.pounceFrames = 0;
        an_.biteAt = A::GET_ENTITY_COORDS(c.ped, true);
        an_.attackFrom = c.nowMs;
        an_.attackUntil = c.nowMs + 700;
        A::SET_ENTITY_HEADING(c.ped, HeadingTo(an_.biteAt, A::GET_ENTITY_COORDS(an_.target, true)));
        A::TASK_COMBAT_ANIMAL_CHARGE_PED(c.ped, an_.target, 0, true);
        AnHit(c);
    }
    void AnAttack(const Ctx& c) {
        if (an_.flying || an_.attackUntil || an_.pounceUntil) return;
        if (an_.callUntil) { an_.callUntil = 0; A::CLEAR_PED_TASKS(c.ped, false, false); }
        const Ref t = AnTarget(c, AnPounce());
        if (!Valid(t)) { A::PLAY_PAIN(c.ped, 2, 0.0f, false, false); return; }  // a snap at the air
        an_.target = t;
        an_.hit = false;
        const Vec3 at = A::GET_ENTITY_COORDS(c.ped, true), to = A::GET_ENTITY_COORDS(t, true);
        const float d = Flat(at, to);
        if (d <= AnReach()) { AnBite(c); return; }
        // a pounce: up 3 m/s (about 0.6 s in the air) and across fast enough to land just short of the ped
        A::SET_ENTITY_HEADING(c.ped, HeadingTo(at, to));
        an_.pounceSpeed = std::clamp((d - AnReach() * 0.6f) / 0.6f, 3.0f, 13.0f);
        an_.pounceFrames = 3;
        an_.attackFrom = c.nowMs;
        an_.pounceUntil = c.nowMs + 850;
    }
    void AnTakeOff(const Ctx& c) {
        if (!an_.bird) { Notify("Only birds fly"); return; }
        if (an_.flying) { an_.landing = true; an_.nextFly = 0; return; }  // in the air: land
        an_.flying = true;
        an_.landing = false;
        an_.flyFrom = c.nowMs;
        an_.nextFly = 0;
        const Vec3 at = A::GET_ENTITY_COORDS(c.ped, true);
        const float h = A::GET_ENTITY_HEADING(c.ped);
        A::TASK_FLY_TO_COORD(c.ped, 2.0f, V(at.x - std::sin(h) * 8.0f, at.y + std::cos(h) * 8.0f, at.z + 12.0f), false, false);
        Log("animal: " + an_.name + " takes off");
    }
    void AnJump(const Ctx& c) {
        if (an_.flying) return;
        if (an_.bird) { AnTakeOff(c); return; }
        if (A::IS_ENTITY_IN_AIR(c.ped) || A::IS_PED_SWIMMING(c.ped)) return;
        A::TASK_JUMP(c.ped, true);
        an_.jumpCheck = c.nowMs + 200;
    }
    void AnCall(const Ctx& c) {
        if (an_.attackUntil || an_.pounceUntil) return;
        const Ref t = AnTarget(c, 25.0f);
        an_.callAt = A::GET_ENTITY_COORDS(c.ped, true);
        if (an_.dog) { A::TASK_BARK(c.ped, Valid(t) ? t : c.ped, false); an_.callUntil = c.nowMs + 1200; }
        else if (Valid(t)) { A::TASK_COMBAT_ANIMAL_WARN(c.ped, t, 1500); an_.callUntil = c.nowMs + 1600; }
        else A::PLAY_PAIN(c.ped, 1, 0.0f, false, false);
    }
    float GroundBelow(const Vec3& p) {
        float gz = p.z - 30.0f;
        if (float z; GroundZ(p.x, p.y, p.z + 2.0f, &z)) gz = z;
        return gz;
    }
    void AnFlyStep(const Ctx& c) {
        if (c.nowMs < an_.nextFly) return;
        an_.nextFly = c.nowMs + 300;
        const float fwd = std::clamp(noclipIn_.fwd, -1.0f, 1.0f), up = std::clamp(noclipIn_.up, -1.0f, 1.0f);
        const bool fast = noclipIn_.mult > 1.5f;
        const Vec3 at = A::GET_ENTITY_COORDS(c.ped, true);
        const Vec3 cam = A::GET_GAMEPLAY_CAM_ROT(2);
        const float yaw = cam.z * 0.0174532925f, pitch = cam.x * 0.0174532925f;
        if (an_.landing) {
            const float gz = GroundBelow(at);
            if (!A::IS_ENTITY_IN_AIR(c.ped) || at.z - gz < 0.8f || c.nowMs - an_.flyFrom > 8000) {
                an_.flying = an_.landing = false;
                A::CLEAR_PED_TASKS(c.ped, false, false);
                return;
            }
            A::TASK_FLY_TO_COORD(c.ped, 1.0f, V(at.x - std::sin(yaw) * 4.0f, at.y + std::cos(yaw) * 4.0f, gz), true, false);
            return;
        }
        const float ahead = fwd > 0.05f ? 30.0f * fwd : 3.0f;  // no stick: hold position, a little ahead
        Vec3 to = V(at.x - std::sin(yaw) * std::cos(pitch) * ahead, at.y + std::cos(yaw) * std::cos(pitch) * ahead,
                    at.z + (fwd > 0.05f ? std::sin(pitch) * ahead : 0.0f) + up * 10.0f);
        const float gz = GroundBelow(to);
        if (to.z < gz + 2.0f) to.z = gz + 2.0f;  // never into the ground while flying
        A::TASK_FLY_TO_COORD(c.ped, fast ? 3.0f : 2.0f, to, false, false);
        if (c.nowMs - an_.flyFrom > 1200 && c.nowMs - an_.flyFrom < 1600 && !A::IS_ENTITY_IN_AIR(c.ped)) {
            Log("animal: " + an_.name + " didn't take off (TASK_FLY_TO_COORD ignored)");
            Notify("The game won't fly this bird: No-clip moves it through the air instead");
            an_.flying = false;
            A::CLEAR_PED_TASKS(c.ped, false, false);
        }
    }
    // Every frame while Animal controls is on.
    void StepAnimal(Ctx& c) {
        const bool att0 = animAttack_ || (animPadB_ && !an_.flying), land0 = animLand_ || (animPadB_ && an_.flying);
        const bool jmp0 = animJump_, snd0 = animCall_;
        animAttack_ = animJump_ = animCall_ = animLand_ = animPadB_ = false;
        if (!Valid(c.ped) || c.inVehicle) return;
        if (c.nowMs >= an_.nextLook || !Same(c.ped, an_.ped)) {
            an_.nextLook = c.nowMs + 500;
            AnimalLook(c.ped);
        }
        if (!an_.animal) {
            if (Valid(an_.blocked) && Same(an_.blocked, c.ped)) A::SET_BLOCKING_OF_NON_TEMPORARY_EVENTS(c.ped, false);  // a human model now
            an_.blocked = Ref{};
            return;
        }
        if (!an_.told) {
            an_.told = true;
            if (an_.water && !A::IS_ENTITY_IN_WATER(c.ped)) Notify(an_.label + " lives in the water: become it in the water, or teleport it to the sea");
            else Notify(an_.bird ? "Animal controls: R attack, Space take off / land, E call. Pad: B, A, X. In the air: W forward, Space / Ctrl up and down"
                                 : "Animal controls: R attack, Space jump, E call. Pad: B attack, A jump, X call");
        }
        const bool input = std::fabs(noclipIn_.fwd) > 0.1f || std::fabs(noclipIn_.side) > 0.1f;
        const bool busy = an_.attackUntil || an_.pounceUntil || an_.callUntil || an_.hopFrames > 0 || an_.jumpCheck || an_.flying;
        if (input || busy) an_.lastInput = c.nowMs;
        if (c.nowMs >= an_.nextBlock) {  // its own reactions (fleeing a shot, a car) don't move it, as for any player
            an_.nextBlock = c.nowMs + 1000;
            A::SET_BLOCKING_OF_NON_TEMPORARY_EVENTS(c.ped, true);
            an_.blocked = c.ped;
        }
        if (land0 && an_.flying) AnTakeOff(c);
        if (att0) AnAttack(c);
        if (jmp0 && !an_.flying && !an_.pounceUntil && !an_.attackUntil) AnJump(c);
        if (snd0) AnCall(c);
        const Vec3 at = A::GET_ENTITY_COORDS(c.ped, true);
        if (an_.pounceUntil) {  // three frames to leave the ground toward the ped, then the bite when it's in reach
            if (!Valid(an_.target) || !A::DOES_ENTITY_EXIST(an_.target)) {
                an_.pounceUntil = 0;
                an_.pounceFrames = 0;
            } else if (an_.pounceFrames > 0) {
                const bool first = an_.pounceFrames == 3;
                --an_.pounceFrames;
                const float h = HeadingTo(at, A::GET_ENTITY_COORDS(an_.target, true));
                const Vec3 v = SpeedVector(c.ped);
                A::SET_ENTITY_HEADING(c.ped, h);
                A::SET_ENTITY_VELOCITY(c.ped, V(-std::sin(h) * an_.pounceSpeed, std::cos(h) * an_.pounceSpeed, first || v.z < 0.5f ? 3.0f : v.z));
            } else {
                const float d = Flat(at, A::GET_ENTITY_COORDS(an_.target, true));
                if (d <= AnReach() || (c.nowMs >= an_.pounceUntil && d <= AnReach() + 0.8f)) AnBite(c);
                else if (c.nowMs >= an_.pounceUntil) an_.pounceUntil = 0;
            }
        }
        if (an_.attackUntil) {  // the bite: the game's attack task only for its clip; ended when done, you move, or it chases
            AnHit(c);
            const float moved = Flat(at, an_.biteAt);
            if (c.nowMs >= an_.attackUntil || !A::DOES_ENTITY_EXIST(an_.target) || (input && c.nowMs - an_.attackFrom > 150) || moved > 1.2f) {
                an_.attackUntil = 0;
                A::CLEAR_PED_TASKS(c.ped, false, false);
            }
        }
        if (an_.callUntil && (c.nowMs >= an_.callUntil || input || Flat(at, an_.callAt) > 0.8f)) {
            an_.callUntil = 0;
            A::CLEAR_PED_TASKS(c.ped, false, false);
        }
        // held still: moving on the ground with no key or stick held (and nothing of ours running) for 0.6 s
        const Vec3 sv = SpeedVector(c.ped);
        const float sp = std::sqrt(sv.x * sv.x + sv.y * sv.y);
        if (input || sp < 0.6f) {
            an_.stage = 0;
        } else if (!busy && c.nowMs - an_.lastInput > 600 && sp > 1.0f && !A::IS_ENTITY_IN_AIR(c.ped) && !A::IS_PED_RAGDOLL(c.ped) &&
                   !A::IS_PED_JUMPING(c.ped)) {
            if (an_.stage == 0) {
                A::CLEAR_PED_TASKS(c.ped, false, false);
                an_.stage = 1;
                an_.stageAt = c.nowMs;
            } else if (c.nowMs - an_.stageAt > 600 && !(an_.water && A::IS_PED_SWIMMING(c.ped))) {
                A::CLEAR_PED_TASKS_IMMEDIATELY(c.ped, false, false);
                an_.stage = 2;
                an_.stageAt = c.nowMs;
            }
        }
        if (an_.jumpCheck && c.nowMs >= an_.jumpCheck) {  // a jump the game didn't do: a hop
            an_.jumpCheck = 0;
            if (!A::IS_ENTITY_IN_AIR(c.ped) && !A::IS_PED_JUMPING(c.ped)) an_.hopFrames = 3;
        }
        if (an_.hopFrames > 0) {
            --an_.hopFrames;
            const float upV = an_.size == 2 ? 4.5f : an_.size == 1 ? 5.0f : 3.5f;
            A::SET_ENTITY_VELOCITY(c.ped, V(sv.x * 1.1f, sv.y * 1.1f, upV));
        }
        if (an_.flying) AnFlyStep(c);
    }
    void AnimalOff(Ctx& c) {
        if (Valid(an_.blocked) && Valid(c.ped) && Same(an_.blocked, c.ped)) A::SET_BLOCKING_OF_NON_TEMPORARY_EVENTS(c.ped, false);
        an_ = Animal{};
    }
#include "trainer_prone.inc"
    std::list<FavOption> favOptions_;  // a list: the Hotkeys page points at each one's key and pad
    std::list<FavOption> favGrave_;    // removed ones stay alive (the menu may still point at them until it refills)
    shvi::ui::Page* favKeysPage_ = nullptr;
    std::vector<std::string> recent_;
    std::string favOptionsFile_;
    shvi::ui::Page* favOptPage_ = nullptr;
    bool favOptDirty_ = false;
    void RunFavOption(const std::string& id) {
        Feature* f = Find(id);
        if (!f) return;
        if (f->kind == Kind::Toggle) {
            f->on = !f->on;
            Activate(*f);
            Notify(f->label + (f->on ? ": on" : ": off"));
        } else {
            Activate(*f);
        }
    }
    void NoteRecent(const std::string& id) {
        recent_.erase(std::remove(recent_.begin(), recent_.end(), id), recent_.end());
        recent_.insert(recent_.begin(), id);
        if (recent_.size() > 8) recent_.resize(8);
        favOptDirty_ = true;
    }
    bool IsFavOption(const std::string& id) const {
        return std::any_of(favOptions_.begin(), favOptions_.end(), [&](const FavOption& o) { return o.id == id; });
    }
    void AddFavOption(const std::string& id) {
        if (IsFavOption(id)) { Notify("Already a favourite"); return; }
        FavOption o;
        o.id = id;
        for (int i = 1; i <= 8 && !o.key; ++i)  // the next free F5..F12
            if (std::none_of(favOptions_.begin(), favOptions_.end(), [&](const FavOption& x) { return x.key == i; })) o.key = i;
        for (int i = 1; i <= 8 && !o.pad; ++i)  // the next free LB combination
            if (std::none_of(favOptions_.begin(), favOptions_.end(), [&](const FavOption& x) { return x.pad == i; })) o.pad = i;
        favOptions_.push_back(o);
        SaveFavOptions();
        favOptDirty_ = true;
        const Feature* f = Find(id);
        Notify((f ? f->label : id) + ": added to Favourites (" + KeyLabel(o.key, o.mod) + ", " +
               PadChoices()[static_cast<std::size_t>(o.pad)].name + ")");
    }
    void RemoveFavOption(const std::string& id) {
        for (auto it = favOptions_.begin(); it != favOptions_.end(); ++it)
            if (it->id == id) { favGrave_.splice(favGrave_.end(), favOptions_, it); break; }
        SaveFavOptions();
        favOptDirty_ = true;
    }
    void SaveFavOptions() const {
        if (favOptionsFile_.empty()) return;
        std::FILE* f = std::fopen(favOptionsFile_.c_str(), "w");
        if (!f) return;
        std::fprintf(f, "# Chiev VI favourite options: id, keyboard key, controller combination, key modifier (indexes of the menu's lists)\n");
        for (const FavOption& o : favOptions_) std::fprintf(f, "%s %d %d %d\n", o.id.c_str(), o.key, o.pad, o.mod);
        std::fclose(f);
    }
public:
    void SetFavOptionsFile(std::string path) {
        favOptionsFile_ = std::move(path);
        favOptions_.clear();
        std::FILE* f = std::fopen(favOptionsFile_.c_str(), "r");
        if (!f) return;
        char line[256], id[200];
        int k = 0, pd = 0, md = 0;
        while (std::fgets(line, sizeof(line), f))
            if (md = 0; line[0] != '#' && std::sscanf(line, "%199s %d %d %d", id, &k, &pd, &md) >= 3) {
                FavOption o;
                o.id = id;
                o.mod = std::clamp(md, 0, static_cast<int>(ModChoices().size()) - 1);
                o.key = std::clamp(k, 0, static_cast<int>(KeyChoices().size()) - 1);
                o.pad = std::clamp(pd, 0, static_cast<int>(PadChoices().size()) - 1);
                favOptions_.push_back(o);
            }
        std::fclose(f);
    }
private:
    // The Favourites page: Recently used, then each favourite (Enter runs it; its own page sets its keys), then Add.
    void FillFavOptions(shvi::ui::Page& page) {
        using shvi::ui::Page;
        if (!recent_.empty()) {
            page.Section("Recently used");
            for (const std::string& id : recent_) {
                Feature* f = Find(id);
                if (!f || !f->available || f->hidden) continue;
                if (f->kind == Kind::Toggle) page.Toggle(f->label, &f->on, [this, f] { Activate(*f); });
                else page.Button(f->label, [this, f] { Activate(*f); });
                page.Dim(!Usable(*f));
            }
        }
        {
            std::vector<std::string> kn, pn;
            for (const HotKey& h : KeyChoices()) kn.emplace_back(h.name);
            for (const HotKey& h : PadChoices()) pn.emplace_back(h.name);
            page.Section("Quick menu");
            page.Choice("Quick menu key", &settings.quickKey, kn, [this] { SaveSettings(); })
                .Hint("Opens the menu straight on this page (Favourites), with the menu closed. None: off.");
            page.Choice("Quick menu key: hold with it", &settings.quickMod, ModChoices(), [this] { SaveSettings(); });
            page.Choice("Quick menu controller", &settings.quickPad, pn, [this] { SaveSettings(); })
                .Hint("Hold the first button, press the second.");
        }
        page.Section("Favourites");
        if (favOptions_.empty())
            page.Button("No favourites yet", nullptr).Dim().Hint("Add a favourite below: it then runs from its own key, without opening the menu.");
        for (FavOption& o : favOptions_) {
            Feature* f = Find(o.id);
            if (!f) continue;
            const std::string id = o.id;
            if (f->kind == Kind::Toggle) page.Toggle(f->label, &f->on, [this, f] { Activate(*f); });
            else page.Button(f->label, [this, f] { Activate(*f); });
            page.TagFn([this, id] {
                for (const FavOption& x : favOptions_)
                    if (x.id == id) {
                        std::string t;
                        if (x.key) t = KeyLabel(x.key, x.mod);
                        if (x.pad) t += std::string(t.empty() ? "" : " / ") + PadChoices()[static_cast<std::size_t>(x.pad)].name;
                        return t;
                    }
                return std::string();
            });
            page.Hint("Enter: run it now. Its keys are set on the Hotkeys page below.").Dim(!Usable(*f));
        }
        if (!favOptions_.empty() && favKeysPage_) {
            Page& keys = *favKeysPage_;
            keys.Clear();
            for (FavOption& o : favOptions_) {
                Feature* f = Find(o.id);
                if (!f) continue;
                const std::string id = o.id;
                std::vector<std::string> kn, pn;
                for (const HotKey& h : KeyChoices()) kn.emplace_back(h.name);
                for (const HotKey& h : PadChoices()) pn.emplace_back(h.name);
                keys.Section(f->label);
                keys.Choice("Keyboard", &o.key, kn, [this] { SaveFavOptions(); }).Hint("Runs it with the menu closed: an F key, the numpad, a letter or a digit.");
                keys.Choice("Keyboard: hold with it", &o.mod, ModChoices(), [this] { SaveFavOptions(); })
                    .Hint("Ctrl, Shift or Alt held with the key (Alt+E). A letter alone: Ctrl and Alt up.");
                keys.Choice("Controller", &o.pad, pn, [this] { SaveFavOptions(); }).Hint("Hold the first button, press the second. Menu closed.");
                keys.Button("Remove from favourites", [this, id] { RemoveFavOption(id); });
            }
            page.Submenu("Hotkeys (keyboard and controller)", keys).Hint("Pick each favourite's key and controller combination.");
        }
        page.Submenu("Add a favourite", *favAddPage_).Hint("Every option of the menu: Enter adds it. Type to search.");
    }
    shvi::ui::Page* favAddPage_ = nullptr;
    void FillFavAdd(shvi::ui::Page& page) {
        page.Searchable();
        for (int c = 0; c < static_cast<int>(Category::Count); ++c) {
            bool head = false;
            for (auto& f : features_) {
                if (static_cast<int>(f.cat) != c || !f.available || f.hidden) continue;
                if (f.kind != Kind::Toggle && f.kind != Kind::Action) continue;
                if (!ShownInMenu(f)) continue;
                if (!head) { page.Section(CategoryName(static_cast<Category>(c))); head = true; }
                const std::string id = f.id;
                page.Button(f.label, [this, id] { AddFavOption(id); }).Hint("Enter: add to Favourites, with a key.");
            }
        }
    }
    // The search before a letter is typed: what was used last, and words to start from.
    void FillSearchHome(shvi::ui::Page& page) {
        if (!recent_.empty()) {
            page.Section("Recently used");
            int n = 0;
            for (const std::string& id : recent_) {
                Feature* f = Find(id);
                if (!f || !f->available || f->hidden || !Usable(*f) || ++n > 5) continue;
                if (f->kind == Kind::Toggle) page.Toggle(f->label, &f->on, [this, f] { NoteRecent(f->id); Activate(*f); });
                else if (f->kind == Kind::Action) page.Button(f->label, [this, f] { NoteRecent(f->id); Activate(*f); });
                else continue;
                page.Hint(Hint(*f));
            }
        }
        page.Section("Start with a word");
        for (const char* w : {"Car", "Money", "Police", "Weapon", "Clothes", "Health", "Teleport"}) {
            const std::string word = shvi::ui::Page::Fold(shvi::ui::Tr(w));
            page.Button(w, [this, word] { searchIdea_ = word; }).Hint("Enter searches this word. Or just type yours.");
        }
    }
    std::string searchIdea_;

public:
    // A word picked on the search page: the plugin types it (the page is refilled by it, so not from the row's own callback).
    std::string TakeSearchIdea() { return std::exchange(searchIdea_, std::string()); }

private:
    // Everything the menu has, for the search: each row of each page with the pages it is on, and each value of the long
    // lists that are put on when picked (clothes). Made at the first letter typed.
    std::vector<shvi::ui::Item> SearchIndex() {
        using shvi::ui::Item;
        std::vector<Item> out;
        if (!menu_) return out;
        std::map<std::string, std::string> english;  // a translated option also answers to its English name
        for (const Feature& f : features_) english[shvi::ui::Tr(f.label)] = shvi::ui::Page::Fold(f.label + " " + CategoryName(f.cat));
        std::set<const shvi::ui::Page*> seen{searchAll_, favOptPage_, favAddPage_, favKeysPage_};
        std::set<std::string> have;
        std::function<void(const shvi::ui::Page&, const std::string&, const std::string&, int)> walk =
            [&](const shvi::ui::Page& p, const std::string& root, const std::string& path, int depth) {
                std::vector<std::pair<const shvi::ui::Page*, std::string>> next;
                for (const Item& it : p.Items()) {
                    if (it.kind == Item::Section || it.label.empty() || it.searchBox || (it.page && seen.count(it.page))) continue;
                    const std::string at = path.empty() ? it.label : path + " \xE2\x80\xBA " + it.label;
                    if (it.page && depth < 6) {
                        seen.insert(it.page);
                        next.emplace_back(it.page, at);
                    }
                    if (it.dim || !have.insert(root + "|" + it.label).second) continue;
                    Item copy = it;
                    copy.where = path.empty() ? shvi::ui::Tr("Page") : path;
                    std::size_t hex = 0;  // "Carry scenario 020368E3": an animation known by its code only
                    while (hex < it.label.size() && std::isxdigit(static_cast<unsigned char>(it.label[it.label.size() - 1 - hex]))) ++hex;
                    copy.deep = depth * 6 + (hex >= 8 ? 50 : 0);  // the closer to the main menu, the sooner
                    if (auto e = english.find(it.label); e != english.end()) copy.words = it.words + " " + e->second;
                    if (it.words.size() && !it.where.empty()) copy.words = it.words + " " + shvi::ui::Page::Fold(it.where);
                    out.push_back(std::move(copy));
                    if (it.kind != Item::Choice || !it.onPick || !it.ival || it.options.size() <= 6) continue;
                    for (std::size_t k = 0; k < it.options.size(); ++k) {  // each outfit: Enter wears it
                        if (!have.insert(at + "|" + it.options[k]).second) continue;
                        Item o;
                        o.kind = Item::Button;
                        o.label = it.options[k];
                        o.where = at;
                        o.deep = depth * 6 + 6;
                        o.hint = it.hint;
                        o.onSelect = [iv = it.ival, k, cb = it.onSelect, pk = it.onPick] {
                            *iv = static_cast<int>(k);
                            if (cb) cb();
                            if (pk) pk();
                        };
                        if (it.optionImage) o.image = it.optionImage(static_cast<int>(k));
                        out.push_back(std::move(o));
                    }
                }
                for (const auto& [page, at] : next) walk(*page, root.empty() ? at : root, at, depth + 1);
            };
        walk(menu_->Root(), "", "", 0);
        return out;
    }
    void RefillFavOptions() {
        favOptDirty_ = false;
        if (!favOptPage_) return;
        favOptPage_->Clear();
        FillFavOptions(*favOptPage_);
        if (searchAll_) {  // its "Recently used" too
            auto& all = const_cast<shvi::ui::Page&>(*searchAll_);
            all.Clear();
            FillSearchHome(all);
            all.Refilter();
        }
    }
    ModelKey squadPick_ = 0;  // Spawn a bodyguard: the person picked last (0: a copy of you)
    std::uint32_t defendAt_ = 0;
    std::vector<Ref> defendFoes_;
    Vec3 freecamStart_{};
    float freecamHeading_ = 0;
    bool freecamStay_ = false;
    std::vector<std::string> ghostHad_;
    void MoverRelease(std::uint32_t now) {
        if (!Valid(moverPed_)) return;
        if (A::DOES_ENTITY_EXIST(moverPed_)) {
            if (exists_("RESET_ENTITY_ALPHA")) A::RESET_ENTITY_ALPHA(moverPed_);
            noclipLandEnt_ = moverPed_;
            noclipLandPed_ = Ref{};
            noclipLandUntil_ = now + 8000;
        }
        moverPed_ = Ref{};
    }
    // No-clip and Fly, after M0 Mod Menu (GPL-3.0, trainer-engine/src/hook.rs step_noclip_flight): the speed is
    // cleared every frame, and the player is moved with the game's own ped teleport (VI_PLAYER_TELEPORT) only
    // while a key is held. No freeze, no collision change, no SET_ENTITY_COORDS: those crashed larp 1.3.0
    // (2026-12-09). On foot only for now (M0's vehicle path is not ported). visible: Fly (no see-through look).
    void NoclipFly(Ctx& c, bool visible = false) {
        if (!Valid(c.ped)) return;
        if (A::IS_ENTITY_DEAD(c.ped)) {
            MoverRelease(c.nowMs);
            if (Feature* f = Find(visible ? "player.fly" : "tp.noclip")) f->on = false;
            return;
        }
        if (c.inVehicle) {
            if (!moverCarSaid_) {
                moverCarSaid_ = true;
                Notify(visible ? "Fly works on foot only for now" : "No-clip works on foot only for now");
            }
            return;
        }
        moverCarSaid_ = false;
        LearnCamUnits(c.ped);
        if (!Same(moverPed_, c.ped)) {  // first frame, or another character
            MoverRelease(c.nowMs);
            moverPed_ = c.ped;
            moverLookAt_ = 0;
        }
        if (c.nowMs >= moverLookAt_) {  // game scripts can reset these; put back twice a second
            moverLookAt_ = c.nowMs + 500;
            if (!visible) NoclipLook(c.ped);
            else if (exists_("RESET_ENTITY_ALPHA")) A::RESET_ENTITY_ALPHA(c.ped);
            if (exists_("SET_ENTITY_INVINCIBLE")) A::SET_ENTITY_INVINCIBLE(c.ped, true);
        }
        A::SET_ENTITY_VELOCITY(c.ped, V(0, 0, 0));  // M0: no fall while floating
        const NoclipIn& in = noclipIn_;
        if (in.fwd == 0 && in.side == 0 && in.up == 0) return;  // M0: no key, no move
        const Vec3 rot = A::GET_GAMEPLAY_CAM_ROT(2);
        const bool deg = camUnits_ != 2;
        const float yaw = rot.z * (deg ? 0.0174532925f : 1.0f);
        const Vec3 fw = DirFrom(rot, deg), right = V(std::cos(yaw), std::sin(yaw), 0.0f);
        const Feature* sp = Find("tp.noclipspeed");
        const float v = (visible ? kFlySpeed : 10.0f * (sp ? sp->f : 1.0f)) * in.mult * c.dt;
        const Vec3 at = A::GET_ENTITY_COORDS(c.ped, true);
        const Vec3 to = V(at.x + (fw.x * in.fwd + right.x * in.side) * v, at.y + (fw.y * in.fwd + right.y * in.side) * v,
                          at.z + (fw.z * in.fwd + in.up) * v);
        if (!OnMap(to)) return;
        const float heading = std::atan2(-fw.x, fw.y);  // M0: radians, facing where the camera looks
        const int r = shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_PLAYER_TELEPORT"), to.x, to.y, to.z, heading, true);
        if (c.nowMs - noclipLogAt_ >= 1000) {
            noclipLogAt_ = c.nowMs;
            char b[160];
            std::snprintf(b, sizeof(b), "trainer: %s to (%.1f, %.1f, %.1f): VI_PLAYER_TELEPORT %d", visible ? "fly" : "no-clip",
                          to.x, to.y, to.z, r);
            Log(b);
        }
    }

public:
    // No-clip input, each -1..1, from the plugin's input handling; mult: Shift x4, Alt x0.25.
    void SetNoclipInput(float fwd, float side, float up, float mult) { noclipIn_ = {fwd, side, up, mult}; }
    void SetFlyCarInput(float throttle, float brake, float pull, float bank) { flyIn_ = {throttle, brake, pull, bank}; }
    bool NoclipOn() { return FeatureOn("tp.noclip") || FeatureOn("player.fly") || FeatureOn("cam.freecam"); }  // a mover has WASD

private:
    static constexpr int kSlots = 9;
    struct Slot {
        Vec3 pos{};
        float heading = 0;
        bool used = false;
    };
    std::vector<Feature> features_;
    std::vector<ModelKey> models_;
    Slot slots_[kSlots]{};
    Ctx ctx_;
    Exists exists_;
    Clock clock_;
    std::function<bool()> canScriptCall_;
    ScriptCall callScript_;
    PinFn pinScript_;
    UnpinFn unpinScript_;
    std::function<std::uintptr_t()> cashManager_;
    fpcam::Engine cam_ = fpcam::RealEngine();
    std::string imageDir_;                       // shvi\images\ (SetImageDir)
    std::unordered_set<std::string> photos_;     // pictures there, as items name them ("vehicles/0x...")
    std::vector<std::string> newPictures_;
    PhotoTake photoTake_;
    std::function<int()> photoPoll_;
    std::function<void()> photoCancel_;
    Shot photoShot_;
    std::uint32_t wornOutfit_ = 0;  // the outfit last put on from the menu (Show my current outfit), on wornOutfitPed_
    Ref wornOutfitPed_{};
    struct FirstPerson {
        int cam = -1;          // our camera's handle, -1 when off
        Ref ped{};             // who it is attached to
        bool attached = false, inVehicle = false;
        float height = 0, fov = 0;
        std::uint32_t since = 0;
    } fp_;
    bool rpCamWant_ = false;
    struct RpCamState {
        int cam = -1;
        Ref ped{};
        bool attached = false, said = false;
        std::uint32_t tried = 0;
    } rpCam_;
    std::string status_;
    std::string notice_;
    std::uint32_t noticeTime_ = 0;
    std::uint32_t noticeMs_ = 5000;
    bool startupShown_ = false;
    std::string startupText_;
    std::uint32_t startupAt_ = 0;
    Ref registrationVehicle_{};
    std::uint32_t registrationStart_ = 0, registrationChecked_ = 0, registrationSerial_ = 0;
    std::uint32_t registrationGrant_ = 0, registrationPrevious_ = 0;
    bool registrationSent_ = false, registrationFinalized_ = false;
    std::uint32_t lastTick_ = 0;
    // Ported from FRO Trainer (MIT, see NOTICE): shot target cache, tracker confirmation, hit counters.
    Ref shot_{}, trackerConfirm_{};
    std::uint32_t shotAt_ = 0xFFFFFFFFu, trackerConfirmAt_ = 0;
    int oneShotHits_ = 0, explosiveHits_ = 0;
    bool damageBlockOn_ = false;
    std::uint32_t dayMsOriginal_ = 0;  // the game's day cycle speed before the first change (ms per game minute)
    std::int32_t mapFogLast_ = 3;      // what HoldMapFog last told the player (3: put back, as at start)
    bool outfitWorn_ = false;          // an outfit was applied (lastOutfitMs_ is its time)
    std::uint32_t lastOutfitMs_ = 0;
    std::vector<std::pair<std::uint32_t, float>> morphKept_;  // body parts set, written again after each rebind
    // FRO Trainer v0.6.0 ports.
    Ref restrained_{};               // the pedestrian "Handcuff the nearest pedestrian" took
    std::vector<Ref> menuPeds_;      // people the menu spawned (the last 16): Nearest person leaves them out
    std::vector<Ref> frozenPeople_;  // people "Freeze the nearest person" froze
    std::vector<Ref> frozenTraffic_; // vehicles "Freeze traffic" froze
    std::string speedo_;             // Vehicle > Speedometer text, empty when off or on foot
    std::vector<Ref> frozenWorld_;   // what "Freeze the world around you" froze
    std::vector<Ref> neonCars_, noFuelCars_;  // the cars "Neon lights" / "Uses no fuel" touched (put back when off)
    Ref morphPed_{};                 // the ped morphKept_ belongs to
    std::uint32_t morphApplyAt_ = 0, morphLast_ = 0;  // when the body is applied next (0: nothing waits); the part moved last
    int morphPhase_ = 0;             // StepMorphApply: 0 write, 1 rebind, 2 write again
    std::uint32_t morphRewriteAt_ = 0, dayMsWanted_ = 0, dayCheckAt_ = 0;
    std::uint32_t frame_ = 0;        // Tick count with a player ped
    struct QueuedItem {
        std::uint32_t item;
        bool stack;        // stacked on what is worn (bare body, tattoos) or replacing its slot's item (clothes)
        const char* done;  // said when the queue ends with it
    };
    std::vector<QueuedItem> itemQueue_;  // MetaPed items still to fit (undress, wardrobe, tattoos)
    std::string itemQueueDone_;          // what to say when the queue is done
    int itemWait_ = 0;                   // polls spent waiting for the first of them to stream
    std::vector<int> wardIndex_, tatIndex_;  // the catalogue entries behind "Item" and "Tattoo"
    std::vector<SquadSpawn> squadQueue_;     // peds still to spawn for the squad rows
    std::vector<Ref> guards_, attackers_;    // what the squad rows spawned
    Ref squadBefore_{};                      // lastSpawned_ when the squad's current spawn began
    Role squadRole_ = Role::Bodyguard;
    ModelKey squadModel_ = 0;                // the model the squad's current spawn asked for
    float gameSpeed_ = 1.0f;                 // the speed last asked with "Game speed" (bullet time comes back to it)
    std::uint32_t gymReadKey_ = 0;           // the character whose gym levels were read
    int gymRead_[4] = {};                    // the gym rows' values after the last read (or write) for gymReadKey_
    float scaleWritten_ = 1.0f;              // the time scale ApplyGameSpeed last wrote
    bool squadSpawning_ = false;
    int wave_ = 0;                           // the survival wave reached
    bool bulletTime_ = false;                // "Bullet time while aiming" has slowed the game
    bool timeMaxMode_ = false;               // the core's time scale max mode is set (a game speed above 1)
    std::vector<std::uint32_t> modItems_;  // the parts listed for "Part" (Vehicle > Tuning)
    Ref modVeh_{};                         // the car they were listed for
    std::vector<std::uint32_t> modCats_;   // the categories behind "Part category" (Menyoo's, or the car's own once read)
    // Car editor (Vehicles > Car editor): the car's own part categories, read when the player gets in.
    struct EdCat {
        std::uint32_t hash = 0;
        std::string name, group;            // name empty: not known (shown by hash)
        std::vector<std::uint32_t> items;
        std::vector<int> shown;             // the row's parts under the shop filter (indexes into items), set by the menu
        int fitted = -1;                    // the part on the car in this row (index into items), -1 none or not known
        std::uint32_t orig = 0;             // the part the car had here when the editor read it (0: none or not known)
        int origAt = -1;                    // orig's index into items, -1 when the row does not offer it
    };
    static constexpr std::size_t kEdMax = 1024;
    std::vector<EdCat> ed_;
    int edSel_[kEdMax] = {};                // each row's choice (0: stock); a fixed array, so the menu's pointers stay good
    Ref edVeh_{};                           // the car ed_ was read from
    int edGen_ = 0;                         // bumped on each read: callbacks of an older menu do nothing
    std::uint32_t edLook_ = 0;
    shvi::ui::Page* edPage_ = nullptr;      // the Car editor page of the current menu (the car is read while it is open)
    bool edShowSingles_ = false;            // also list categories with a single part (mostly the stock one)
    bool edRefresh_ = true;                 // apply the car's variation after each change (Menyoo does after mods)
    std::string partNamesFile_;             // shvi\trainer_partnames.txt: "0xHASH name" lines, names found in game
    std::unordered_map<std::uint32_t, std::string> userPartNames_;
    std::string partShopsFile_;             // shvi\trainer_partshops.txt: the specialist shop bits of parts and cars
    std::unordered_map<std::uint32_t, std::uint64_t> partShops_;  // part hash -> shop kind bits (kShopKinds)
    std::unordered_map<std::uint64_t, std::uint64_t> carShops_;   // car model key -> shop kind bits
    std::uint64_t edCarShops_ = 0;          // the shop kinds of the car ed_ was read from
    int edShop_ = 0;                        // "Show parts from": index into edShopBits_ / edShopOpts_
    std::vector<int> edShopBits_{-1};       // -1 every part, -2 parts no specialist is tied to, else a kind's bit
    std::vector<std::string> edShopOpts_{"Every shop"};
    ModelKey edModel_ = 0;                  // the model key of the car ed_ was read from
    std::uint32_t edRng_ = 0;               // "Random look"
    std::vector<std::pair<std::size_t, int>> edBuilds_;  // pro builds: row, index into its items (by name)
    std::vector<std::string> edBuildOpts_{"None"};
    int edBuildSel_ = 0;
    std::string carLooksFile_;              // shvi\trainer_carlooks.txt
    std::vector<CarLook> carLooks_;
    std::vector<std::size_t> edLooks_;      // the saved looks of the car read (indexes into carLooks_)
    std::vector<std::string> edLookOpts_;
    int edLookSel_ = 0;
    std::vector<Ref> sirenCars_, gravityCars_;  // the cars "Siren" / "Apply vehicle gravity" changed (put back when off)
    std::vector<Ref> funFrozen_;           // what "Freeze what you shoot" froze (unfrozen when that mode is left)
    std::uint32_t funTeleportAt_ = 0;
    std::uint32_t playedLogged_ = 0;
    Ref gravityHeld_{};                // what the gravity gun holds
    int clockHeld_ = -1;               // Time > Freeze clock: the minute of the day it holds (-1 off)
    int gravityCooldown_ = 0;          // frames before it can grab again after a throw
    bool ammoLockSent_ = false, jamSent_ = false;
    std::uint32_t morphRefreshUntil_ = 0;
    struct NoclipIn { float fwd = 0, side = 0, up = 0, mult = 1; } noclipIn_;
    bool menuOpen_ = false;  // from Hotkeys, every frame
    bool menuSlowed_ = false;  // StepMenuSlow wrote the time scale
    bool menuBlurred_ = false;  // StepMenuBlur started the pause-menu blur
    int menuBlurPick_ = 0;       // kMenuBlurStacks: the stack in use (moves on when one does not play)
    std::uint32_t menuBlurAt_ = 0;
    bool menuBlurChecked_ = false;
    int menuBlurStrengthSet_ = -1;  // the Blur strength last written to the stack
    bool someMissing_ = false;      // Refresh: more than 1 in 10 options need natives this core lacks (not most)
    int menuLacking_ = -1;          // Refresh: what the last "trainer: menu:" log line said
    bool menuLoggedShow_ = false;
    std::uint32_t experimentalNoticeAt_ = 0;  // the "options are hidden" hint went on screen
    Ref moverPed_{};           // the player No-clip or Fly is moving
    Ref noclipLandEnt_{}, noclipLandPed_{};
    std::uint32_t noclipLandUntil_ = 0, moverLookAt_ = 0;
    int camUnits_ = 0, camDegVotes_ = 0, camRadVotes_ = 0;  // 1 degrees, 2 radians (Kerosene learnRotationUnits)
    bool moverCarSaid_ = false;
    std::uint32_t noclipLogAt_ = 0;
    bool haveCore_ = false;
    bool oldCore_ = false;  // most options lack natives: the core is older than the menu
};

}  // namespace trainer
