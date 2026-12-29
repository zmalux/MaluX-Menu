#pragma once
// GAME-SPECIFIC: GTA VI, Xbox build 1794606036 only. A vehicle's items (the tracker) and its paint, as engine
// functions for plugins.
//
// Items. Every vehicle keeps the list of the parts and mods the game fits to it (158 on a story car read in the
// running game on 2026-12-04). The list is an ECS component of the vehicle's entity, in world 2 (the vehicle family:
// 0x144E68150 refuses any other world), found by `container = 0x144E68150(u32 ecsId)`. In it: +0x08 the vehicle
// object, u32 count at +0x304, item pointers at +0x308, and a byte at +0x4E9 whose bit 0x20 makes the game refresh the
// car (0x140300240, called for every container with that bit set).
// An item: u32 key at +0x20 (joaat of the item's name), its type object at +0x10. A type object: vtable
// image+0x63E2240 (or image+0x63E21F0, the other subclass), u32 key at +0x08 (the item's key again), u32 slot at
// +0x0C (joaat of the slot the item fills; the 158 items of that car had 158 different slots). The car's advanced
// tracker: key 0xBCD8A25F joaat("advanced_tracker"), slot 0x8C570222 joaat("tracker") (item 17 of 158, read in game).
// So a tracker is recognised from its own item: no search of the game's memory for type objects is needed.
// 0x1404691A0(container, u32 slot) removes the first item filling that slot (the game removes the old part with it
// before it fits a new one, 0x1456C2070), and uses the title's TLS. 0x14082C970(container + 0x10, vehicle, 0xB,
// container + 0x60) tells the game the items changed: the game's own refresh (0x140300240) starts with that call, with
// the same arguments, through the thunk 0x14082C960 (`lea r9, [rcx + 0x50]`).
//
// Paint. Vehicle object +0x28 is its body; 0x144F56F90(body) returns the body's extension 0x15 (paint), or 0 (it
// tail-jumps to the extension lookup 0x1450705D0, whose entries keep their id at +0x10). Primary colour: three
// floats R, G, B at +0x124; secondary at +0x134. Each channel is a byte / 255 (31/255, 30/255, 29/255 on that car).
// 0x1450B6BD0(extension) marks an extension changed: the game's own colour writers call it after writing one
// (0x144AA1A00, and 0x14082D160 from the refresh). Whether the renderer picks the new colour up without the car being
// streamed again is not known.
//
// The addresses and the order of the calls were first published by ViceX (Draco7z), from what worldsmith's trainer
// does; this file restates them. Every function's bytes are checked against build 1794606036 before anything is
// bound, and the item and paint layouts were read in the running game (2026-12-04, read only). Nothing here was tried
// in game yet. Callers run it on the game's script thread (the plugin tick), and every game call is under SEH.
//
// Engine functions (bound in gta6_profile.cpp), a vehicle given as its 16-byte script reference (two slots):
//   VI_VEHICLE_ITEMS_LOG(ref) -> i32            logs every item (read only); the item count, or < 0
//   VI_VEHICLE_ITEMS_READ(ref, u32* out, max) -> i32  the items whose slot is known, as pairs: out[2i] the slot (the
//                                               part category's hash), out[2i+1] the item's key (the part's hash);
//                                               at most `max` pairs written (out holds 2 * max); the pair count, or < 0
//                                               (read in game 2026-12-13: a sports car's 183 items, every slot one of
//                                               the car's part categories from VI_VEHICLE_MOD_LIST)
//   VI_VEHICLE_TRACKER_COUNT(ref) -> i32        tracker items on the vehicle, or < 0
//   VI_VEHICLE_REMOVE_TRACKERS(ref) -> i32      removes them, tells the game once; how many went, or < 0
//   VI_VEHICLE_GET_PAINT(ref, which) -> i64     colour `which` (0 primary, 1 secondary) as 0xRRGGBB, or < 0
//   VI_VEHICLE_SET_PAINT(ref, which, rgb) -> i32  writes it and marks the paint changed; 1, or < 0

#include "core/log.h"

#include <windows.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace shvi::gta6::vehicle_items {

// Results below zero (what the engine functions return instead of a count).
inline constexpr std::int32_t kUnavailable = -1;   // not bound in this build
inline constexpr std::int32_t kNoVehicle = -2;     // the reference is not a vehicle the game knows
inline constexpr std::int32_t kNoItems = -3;       // no item list (or no paint extension) for that vehicle
inline constexpr std::int32_t kUnreadable = -4;    // a read faulted
inline constexpr std::int32_t kGameFault = -5;     // a game function faulted (caught)
inline constexpr std::int32_t kNotRemoved = -6;    // the game kept the tracker
inline constexpr std::int32_t kNotGameThread = -7; // called outside a plugin tick
inline constexpr std::int32_t kBadArgument = -8;
inline constexpr std::int32_t kUnrecognised = -9;  // the item the game would remove is not a recognised tracker

inline constexpr std::uint32_t kTrackerSlot = 0x8C570222u;    // joaat("tracker")
inline constexpr std::uint32_t kAdvancedTracker = 0xBCD8A25Fu; // joaat("advanced_tracker"): the key seen in game
inline constexpr std::uint32_t kMaxItems = 0x200;             // more is taken as a broken list
inline constexpr int kMaxRemovals = 8;

// Layout (see above).
inline constexpr std::size_t kObjFamily = 0x30, kObjBody = 0x28, kObjEntityId = 0x9C;
inline constexpr std::uint8_t kVehicleFamily = 2;
inline constexpr std::uint32_t kWorldBits = 0x3E0000, kVehicleWorld = 0x40000, kNoIndex = 0x1FFFF;
inline constexpr std::size_t kListVehicle = 0x08, kListCount = 0x304, kListItems = 0x308;
inline constexpr std::size_t kChangedArg = 0x10, kChangedExtra = 0x60;
inline constexpr std::uint32_t kChangedFlags = 0xB;
inline constexpr std::size_t kItemType = 0x10, kItemKey = 0x20, kItemChildren = 0x2C;
inline constexpr std::size_t kTypeKey = 0x08, kTypeSlot = 0x0C;
inline constexpr std::size_t kExtId = 0x10, kExtFlags = 0x18, kPaintPrimary = 0x124, kPaintSecondary = 0x134;
inline constexpr std::uint32_t kPaintExtension = 0x15;

// Build 1794606036: RVAs and the bytes each must start with.
inline constexpr std::uint32_t kContainerRva = 0x04E68150;  // the whole function: world 2, slot 0x1E
inline constexpr std::uint8_t kContainerBytes[] = {
    0x89, 0xC8, 0x25, 0x00, 0x00, 0x3E, 0x00, 0x3D, 0x00, 0x00, 0x04, 0x00, 0x75, 0x3A, 0x81, 0xE1, 0xFF, 0xFF, 0x01,
    0x00, 0x0F, 0xAF, 0x0D, 0x79, 0x5E, 0xD5, 0x05, 0x48, 0x8B, 0x05, 0x7E, 0x5E, 0xD5, 0x05, 0x83, 0xC1, 0x1E, 0x0F,
    0xB7, 0x04, 0x48, 0x48, 0x3D, 0xFF, 0xFF, 0x00, 0x00, 0x74, 0x17, 0x48, 0x8B, 0x0D, 0x78, 0x5E, 0xD5, 0x05, 0x48,
    0x0F, 0xAF, 0x81, 0xE8, 0x01, 0x00, 0x00, 0x48, 0x03, 0x81, 0xE0, 0x01, 0x00, 0x00, 0xC3, 0x31, 0xC0, 0xC3};
inline constexpr std::uint32_t kRemoveRva = 0x004691A0;  // up to the item walk: count +0x304, items +0x308, [[item+0x10]+0xC]
inline constexpr std::uint8_t kRemoveBytes[] = {
    0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x68, 0x44, 0x8B, 0xA1,
    0x04, 0x03, 0x00, 0x00, 0x4D, 0x85, 0xE4, 0x0F, 0x84, 0x67, 0x02, 0x00, 0x00, 0x4C, 0x8B, 0xB1, 0x08, 0x03, 0x00,
    0x00, 0x89, 0xD7, 0x48, 0x89, 0xCE, 0x45, 0x31, 0xFF, 0x48, 0x8D, 0x5C, 0x24, 0x40, 0x4B, 0x8B, 0x04, 0xFE, 0x48,
    0x89, 0xDA, 0x48, 0x8B, 0x40, 0x10, 0x8B, 0x48, 0x0C};
inline constexpr std::uint32_t kChangedThunkRva = 0x0082C960;  // lea r9, [rcx+50h]; jmp 0x14082C970
inline constexpr std::uint8_t kChangedThunkBytes[] = {0x4C, 0x8D, 0x49, 0x50, 0xE9, 0x07, 0x00, 0x00, 0x00};
inline constexpr std::uint32_t kChangedRva = 0x0082C970;  // up to its reads of the vehicle's family byte and id
inline constexpr std::uint8_t kChangedBytes[] = {
    0x55, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x53, 0xB8, 0x38, 0x10, 0x00, 0x00, 0xE8, 0xBA,
    0xA7, 0xE1, 0x04, 0x48, 0x29, 0xC4, 0x48, 0x8D, 0xAC, 0x24, 0x80, 0x00, 0x00, 0x00, 0x48, 0x83, 0x79, 0x10, 0x00,
    0x0F, 0x84, 0x28, 0x02, 0x00, 0x00, 0x4C, 0x89, 0xCE, 0x45, 0x89, 0xC6, 0x48, 0x89, 0xD7, 0x48, 0x89, 0xCB, 0x48,
    0x85, 0xD2, 0x74, 0x11, 0x8B, 0x47, 0x30, 0xB9, 0x1C, 0x00, 0x00, 0x00, 0x0F, 0xA3, 0xC1, 0x0F, 0x83, 0x06, 0x02,
    0x00, 0x00, 0x8B, 0x8F, 0x9C, 0x00, 0x00, 0x00};
// The two type-object vtables: both start with 0x142E57460 (relocated with the image).
inline constexpr std::uint32_t kTypeVtableRva[2] = {0x063E2240, 0x063E21F0};
inline constexpr std::uint32_t kTypeVtableFirstRva = 0x02E57460;
inline constexpr std::uint32_t kPaintRva = 0x04F56F90;  // add rcx, 18h; mov edx, 15h; jmp 0x1450705D0
inline constexpr std::uint8_t kPaintBytes[] = {0x48, 0x83, 0xC1, 0x18, 0xBA, 0x15, 0x00, 0x00, 0x00, 0xE9, 0x32, 0x96, 0x11, 0x00};
inline constexpr std::uint32_t kExtensionRva = 0x050705D0;  // the whole lookup: entry id at +0x10
inline constexpr std::uint8_t kExtensionBytes[] = {
    0x48, 0x8B, 0x41, 0x10, 0x41, 0xB8, 0x01, 0x00, 0x00, 0x00, 0xC4, 0x42, 0xE9, 0xF7, 0xC0, 0x48, 0xC1, 0xE8, 0x1F, 0x41,
    0x85, 0xC0, 0x74, 0x21, 0x44, 0x8B, 0x41, 0x04, 0x4D, 0x85, 0xC0, 0x74, 0x18, 0x48, 0x8B, 0x49, 0x08, 0x45, 0x31, 0xC9,
    0x4A, 0x8B, 0x04, 0xC9, 0x39, 0x50, 0x10, 0x74, 0x0A, 0x49, 0xFF, 0xC1, 0x4D, 0x39, 0xC8, 0x75, 0xEF, 0x31, 0xC0, 0xC3};
inline constexpr std::uint32_t kMarkChangedRva = 0x050B6BD0;  // the whole function: flag +0x18 bit 2, owner +0x17 bit 7
inline constexpr std::uint8_t kMarkChangedBytes[] = {
    0x0F, 0xB6, 0x41, 0x18, 0xA8, 0x02, 0x74, 0x01, 0xC3, 0x48, 0x8B, 0x51, 0x08, 0x48, 0x85, 0xD2,
    0x74, 0x08, 0x80, 0x4A, 0x17, 0x80, 0x0F, 0xB6, 0x41, 0x18, 0x0C, 0x02, 0x88, 0x41, 0x18, 0xC3};

using ResolveFn = void* (*)(const std::uint64_t* ref);  // entity_resolve: script reference -> object
using ContainerFn = std::uintptr_t (*)(std::uint32_t ecsId);
using RemoveFn = void (*)(std::uintptr_t container, std::uint32_t slot);
using ChangedFn = void (*)(std::uintptr_t list, std::uintptr_t vehicle, std::uint32_t flags, std::uintptr_t extra);
using PaintFn = std::uintptr_t (*)(std::uintptr_t body);
using MarkChangedFn = void (*)(std::uintptr_t extension);

struct State {
    ResolveFn resolve = nullptr;
    ContainerFn container = nullptr;  // with the type vtables: reading the items
    RemoveFn remove = nullptr;        // with `changed`: removing them
    ChangedFn changed = nullptr;
    PaintFn paint = nullptr;          // with `markChanged`: the paint
    MarkChangedFn markChanged = nullptr;
    std::uintptr_t typeVtables[2] = {};
};
inline State g_state;

// What Install found: which engine functions can be bound.
inline constexpr int kCanRead = 1, kCanRemove = 2, kCanPaint = 4;

inline bool PlausiblePtr(std::uintptr_t p) { return p >= 0x10000 && p < 0x7FFFFFFF0000ull && (p & 7) == 0; }

inline std::uint32_t PackRgb(const float* rgb) {
    std::uint32_t v = 0;
    for (int i = 0; i < 3; ++i) {
        float c = std::isfinite(rgb[i]) ? rgb[i] : 0.0f;
        c = c < 0.0f ? 0.0f : c > 1.0f ? 1.0f : c;
        v = (v << 8) | static_cast<std::uint32_t>(std::lround(c * 255.0f));
    }
    return v;
}
inline void UnpackRgb(std::uint32_t v, float* rgb) {
    for (int i = 0; i < 3; ++i) rgb[i] = static_cast<float>((v >> (16 - 8 * i)) & 0xFF) / 255.0f;
}

// ------------------------------------------------------------ guarded reads and calls (no C++ objects in these frames)
inline bool SehMatch(std::uintptr_t at, const std::uint8_t* want, std::size_t n) {
    __try {
        return std::memcmp(reinterpret_cast<const void*>(at), want, n) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
inline bool SehRead64(std::uintptr_t at, std::uint64_t* out) {
    __try {
        *out = *reinterpret_cast<const std::uint64_t*>(at);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The vehicle object behind a script reference and its ECS id, or 0 when the reference is not a vehicle.
inline std::uintptr_t SehVehicle(ResolveFn resolve, const std::uint64_t* ref, std::uint32_t* id) {
    __try {
        const auto v = reinterpret_cast<std::uintptr_t>(resolve(ref));
        if (!PlausiblePtr(v) || *reinterpret_cast<const std::uint8_t*>(v + kObjFamily) != kVehicleFamily) return 0;
        const std::uint32_t e = *reinterpret_cast<const std::uint32_t*>(v + kObjEntityId);
        if ((e & kWorldBits) != kVehicleWorld || (e & kNoIndex) == kNoIndex) return 0;
        *id = e;
        return v;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

// The vehicle's item list, or 0. The list names its vehicle at +0x08 (low 4 bits are tags, as 0x140300240 reads it).
inline std::uintptr_t SehItemList(ContainerFn fn, std::uint32_t id, std::uintptr_t vehicle) {
    __try {
        const std::uintptr_t c = fn(id);
        if (!PlausiblePtr(c)) return 0;
        const std::uintptr_t owner = *reinterpret_cast<const std::uintptr_t*>(c + kListVehicle) & ~std::uintptr_t{0xF};
        return owner == vehicle ? c : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

struct Item {
    std::uint32_t key = 0, slot = 0, children = 0;
    std::uint32_t rawSlot = 0;  // [[item + 0x10] + 0xC], what the game's removal compares, recognised or not
    bool hasSlot = false;
    bool typed = false;  // its type object was recognised (vtable, same key), so `slot` is known
};

// Copies up to `max` items (key, slot). The item count, or -1 when the list is unreadable or broken.
inline int SehReadItems(std::uintptr_t list, const std::uintptr_t* vtables, Item* out, int max) {
    __try {
        const std::uint32_t n = *reinterpret_cast<const std::uint32_t*>(list + kListCount);
        const std::uintptr_t items = *reinterpret_cast<const std::uintptr_t*>(list + kListItems);
        if (n > kMaxItems || (n && !PlausiblePtr(items))) return -1;
        for (std::uint32_t i = 0; i < n; ++i) {
            Item r;
            const std::uintptr_t item = reinterpret_cast<const std::uintptr_t*>(items)[i];
            if (PlausiblePtr(item)) {
                r.key = *reinterpret_cast<const std::uint32_t*>(item + kItemKey);
                r.children = *reinterpret_cast<const std::uint32_t*>(item + kItemChildren);
                const std::uintptr_t type = *reinterpret_cast<const std::uintptr_t*>(item + kItemType);
                if (PlausiblePtr(type)) {
                    r.rawSlot = *reinterpret_cast<const std::uint32_t*>(type + kTypeSlot);
                    r.hasSlot = true;
                    const std::uintptr_t vt = *reinterpret_cast<const std::uintptr_t*>(type);
                    if ((vt == vtables[0] || vt == vtables[1]) && *reinterpret_cast<const std::uint32_t*>(type + kTypeKey) == r.key) {
                        r.typed = true;
                        r.slot = *reinterpret_cast<const std::uint32_t*>(type + kTypeSlot);
                    }
                }
            }
            if (static_cast<int>(i) < max) out[i] = r;
        }
        return static_cast<int>(n);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

inline bool SehRemove(RemoveFn fn, std::uintptr_t list, std::uint32_t slot) {
    __try {
        fn(list, slot);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
inline bool SehItemsChanged(ChangedFn fn, std::uintptr_t list, std::uintptr_t vehicle) {
    __try {
        fn(list + kChangedArg, vehicle, kChangedFlags, list + kChangedExtra);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The paint extension of a vehicle object, or 0.
inline std::uintptr_t SehPaintExtension(PaintFn fn, std::uintptr_t vehicle) {
    __try {
        const std::uintptr_t body = *reinterpret_cast<const std::uintptr_t*>(vehicle + kObjBody);
        if (!PlausiblePtr(body)) return 0;
        const std::uintptr_t ext = fn(body);
        if (!PlausiblePtr(ext) || *reinterpret_cast<const std::uint32_t*>(ext + kExtId) != kPaintExtension) return 0;
        return ext;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}
inline bool SehReadColour(std::uintptr_t at, float* rgb) {
    __try {
        std::memcpy(rgb, reinterpret_cast<const void*>(at), 12);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
// Writes the three floats, then marks the extension changed. *wasMarked: the flag was already set.
inline bool SehWriteColour(MarkChangedFn mark, std::uintptr_t ext, std::uintptr_t at, const float* rgb, bool* wasMarked) {
    __try {
        std::memcpy(reinterpret_cast<void*>(at), rgb, 12);
        *wasMarked = (*reinterpret_cast<const std::uint8_t*>(ext + kExtFlags) & 2) != 0;
        mark(ext);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// ------------------------------------------------------------ the engine functions
inline std::int32_t FindList(std::uint64_t lo, std::uint64_t hi, std::uintptr_t* vehicle, std::uintptr_t* list, std::uint32_t* id) {
    const State& s = g_state;
    if (!s.resolve || !s.container) return kUnavailable;
    if (!lo) return kNoVehicle;  // the engine skips null references too
    const std::uint64_t ref[2] = {lo, hi};
    *vehicle = SehVehicle(s.resolve, ref, id);
    if (!*vehicle) return kNoVehicle;
    *list = SehItemList(s.container, *id, *vehicle);
    return *list ? 0 : kNoItems;
}

inline int CountTrackers(std::uintptr_t list, Item* buf, int max, int* total) {
    *total = SehReadItems(list, g_state.typeVtables, buf, max);
    if (*total < 0) return -1;
    int n = 0;
    for (int i = 0; i < *total && i < max; ++i) n += (buf[i].typed && buf[i].slot == kTrackerSlot) ? 1 : 0;
    return n;
}

inline std::int32_t TrackerCount(std::uint64_t lo, std::uint64_t hi) {
    std::uintptr_t v = 0, list = 0;
    std::uint32_t id = 0;
    if (std::int32_t rc = FindList(lo, hi, &v, &list, &id)) return rc;
    Item buf[kMaxItems];
    int total = 0;
    const int n = CountTrackers(list, buf, static_cast<int>(kMaxItems), &total);
    return n < 0 ? kUnreadable : n;
}

inline std::int32_t LogItems(std::uint64_t lo, std::uint64_t hi) {
    std::uintptr_t v = 0, list = 0;
    std::uint32_t id = 0;
    if (std::int32_t rc = FindList(lo, hi, &v, &list, &id)) {
        SHVI_LOG("gta6: vehicle items: none (%d)", rc);
        return rc;
    }
    Item buf[kMaxItems];
    int total = 0;
    const int trackers = CountTrackers(list, buf, static_cast<int>(kMaxItems), &total);
    if (trackers < 0) {
        SHVI_LOG("gta6: vehicle items: vehicle %p (id 0x%08X), list %p unreadable", reinterpret_cast<void*>(v), id,
                 reinterpret_cast<void*>(list));
        return kUnreadable;
    }
    SHVI_LOG("gta6: vehicle items: vehicle %p (id 0x%08X), list %p, %d items, %d tracker(s)", reinterpret_cast<void*>(v), id,
             reinterpret_cast<void*>(list), total, trackers);
    for (int i = 0; i < total; ++i) {
        const Item& it = buf[i];
        const char* note = !it.typed ? "  (type not recognised)"
                           : it.slot == kTrackerSlot ? (it.key == kAdvancedTracker ? "  <- tracker (advanced_tracker)" : "  <- tracker")
                                                     : "";
        if (it.typed)
            SHVI_LOG("gta6: vehicle item %3d/%d: key 0x%08X slot 0x%08X, %u under it%s", i, total, it.key, it.slot, it.children, note);
        else
            SHVI_LOG("gta6: vehicle item %3d/%d: key 0x%08X%s", i, total, it.key, note);
    }
    return total;
}

// The car's items as (slot, key) pairs, read only: what a saved look keeps, and what the car editor shows as fitted.
inline std::int32_t ReadItemPairs(std::uint64_t lo, std::uint64_t hi, std::uint32_t* out, std::int32_t max) {
    if (max < 0 || (max > 0 && !out)) return kBadArgument;
    std::uintptr_t v = 0, list = 0;
    std::uint32_t id = 0;
    if (std::int32_t rc = FindList(lo, hi, &v, &list, &id)) return rc;
    Item buf[kMaxItems];
    const int total = SehReadItems(list, g_state.typeVtables, buf, static_cast<int>(kMaxItems));
    if (total < 0) return kUnreadable;
    std::int32_t n = 0;
    for (int i = 0; i < total && i < static_cast<int>(kMaxItems); ++i) {
        if (!buf[i].typed) continue;
        if (n < max) {
            out[2 * n] = buf[i].slot;
            out[2 * n + 1] = buf[i].key;
        }
        ++n;
    }
    return n;
}

inline std::int32_t RemoveTrackers(std::uint64_t lo, std::uint64_t hi) {
    const State& s = g_state;
    if (!s.remove || !s.changed) return kUnavailable;
    std::uintptr_t v = 0, list = 0;
    std::uint32_t id = 0;
    if (std::int32_t rc = FindList(lo, hi, &v, &list, &id)) return rc;
    Item buf[kMaxItems];
    int total = 0;
    int left = CountTrackers(list, buf, static_cast<int>(kMaxItems), &total);
    if (left < 0) return kUnreadable;
    const int before = left;
    int removed = 0;
    std::int32_t stop = 0;  // why the loop ended early, when nothing was removed
    // One slot holds one item, so each call removes one tracker; the count read again after each call is the proof.
    // The game removes the first item whose type object names that slot: it must be a recognised tracker.
    for (int tries = 0; left > 0 && tries < kMaxRemovals; ++tries) {
        int first = -1;
        for (int i = 0; i < total && i < static_cast<int>(kMaxItems) && first < 0; ++i)
            if (buf[i].hasSlot && buf[i].rawSlot == kTrackerSlot) first = i;
        if (first < 0 || !buf[first].typed || buf[first].slot != kTrackerSlot) {
            SHVI_LOG("gta6: tracker removal: item %d fills the tracker slot first but is not a recognised tracker (key 0x%08X); "
                     "nothing more removed", first, first < 0 ? 0u : buf[first].key);
            stop = kUnrecognised;
            break;
        }
        if (!SehRemove(s.remove, list, kTrackerSlot)) {
            SHVI_LOG("gta6: tracker removal: the game's removal faulted (vehicle %p, list %p)", reinterpret_cast<void*>(v),
                     reinterpret_cast<void*>(list));
            stop = kGameFault;
            break;
        }
        const int now = CountTrackers(list, buf, static_cast<int>(kMaxItems), &total);
        if (now < 0) {  // the call went through but its result cannot be read: the game is told anyway
            stop = kUnreadable;
            break;
        }
        if (now >= left) {  // the game kept it
            stop = kNotRemoved;
            break;
        }
        removed += left - now;
        left = now;
    }
    bool told = false;
    const bool tell = removed > 0 || stop == kUnreadable;
    if (tell) told = SehItemsChanged(s.changed, list, v);
    SHVI_LOG("gta6: tracker removal: vehicle %p (id 0x%08X), list %p: %d tracker(s) before, %d removed, %d left, %d items now; "
             "items-changed call %s",
             reinterpret_cast<void*>(v), id, reinterpret_cast<void*>(list), before, removed, left, total,
             !tell ? "not needed" : told ? "made" : "FAULTED");
    return removed ? removed : stop;
}

inline std::int64_t GetPaint(std::uint64_t lo, std::uint64_t hi, std::int32_t which) {
    const State& s = g_state;
    if (!s.resolve || !s.paint) return kUnavailable;
    if (which != 0 && which != 1) return kBadArgument;
    if (!lo) return kNoVehicle;
    const std::uint64_t ref[2] = {lo, hi};
    std::uint32_t id = 0;
    const std::uintptr_t v = SehVehicle(s.resolve, ref, &id);
    if (!v) return kNoVehicle;
    const std::uintptr_t ext = SehPaintExtension(s.paint, v);
    if (!ext) return kNoItems;
    float rgb[3];
    if (!SehReadColour(ext + (which ? kPaintSecondary : kPaintPrimary), rgb)) return kUnreadable;
    return PackRgb(rgb);
}

inline std::int32_t SetPaint(std::uint64_t lo, std::uint64_t hi, std::int32_t which, std::uint32_t rgbPacked) {
    const State& s = g_state;
    if (!s.resolve || !s.paint || !s.markChanged) return kUnavailable;
    if ((which != 0 && which != 1) || rgbPacked > 0xFFFFFF) return kBadArgument;
    if (!lo) return kNoVehicle;
    const std::uint64_t ref[2] = {lo, hi};
    std::uint32_t id = 0;
    const std::uintptr_t v = SehVehicle(s.resolve, ref, &id);
    if (!v) return kNoVehicle;
    const std::uintptr_t ext = SehPaintExtension(s.paint, v);
    if (!ext) return kNoItems;
    const std::uintptr_t at = ext + (which ? kPaintSecondary : kPaintPrimary);
    float old[3], rgb[3], back[3];
    if (!SehReadColour(at, old)) return kUnreadable;
    UnpackRgb(rgbPacked, rgb);
    bool wasMarked = false;
    if (!SehWriteColour(s.markChanged, ext, at, rgb, &wasMarked)) return kGameFault;
    const bool readBack = SehReadColour(at, back);
    SHVI_LOG("gta6: paint: vehicle %p (id 0x%08X), %s colour 0x%06X -> 0x%06X, read back %s0x%06X; extension %p marked changed "
             "(its flag was %s)",
             reinterpret_cast<void*>(v), id, which ? "secondary" : "primary", PackRgb(old), rgbPacked, readBack ? "" : "FAILED ",
             readBack ? PackRgb(back) : 0u, reinterpret_cast<void*>(ext), wasMarked ? "already set" : "clear");
    return 1;
}

// Checks every function this file calls against build 1794606036 and keeps those that match. Returns kCan* bits.
inline int Install(std::uintptr_t image, std::size_t size, ResolveFn resolve) {
    State& s = g_state;
    s = State{};
    if (!resolve || size < kTypeVtableRva[0] + 8) return 0;
    s.resolve = resolve;
    auto at = [image](std::uint32_t rva) { return image + rva; };
    int can = 0;
    std::uint64_t vt0 = 0, vt1 = 0;
    const bool vtables = SehRead64(at(kTypeVtableRva[0]), &vt0) && SehRead64(at(kTypeVtableRva[1]), &vt1) &&
                         vt0 == at(kTypeVtableFirstRva) && vt1 == at(kTypeVtableFirstRva);
    if (vtables && SehMatch(at(kContainerRva), kContainerBytes, sizeof(kContainerBytes))) {
        s.container = reinterpret_cast<ContainerFn>(at(kContainerRva));
        s.typeVtables[0] = at(kTypeVtableRva[0]);
        s.typeVtables[1] = at(kTypeVtableRva[1]);
        can |= kCanRead;
        if (SehMatch(at(kRemoveRva), kRemoveBytes, sizeof(kRemoveBytes)) &&
            SehMatch(at(kChangedThunkRva), kChangedThunkBytes, sizeof(kChangedThunkBytes)) &&
            SehMatch(at(kChangedRva), kChangedBytes, sizeof(kChangedBytes))) {
            s.remove = reinterpret_cast<RemoveFn>(at(kRemoveRva));
            s.changed = reinterpret_cast<ChangedFn>(at(kChangedRva));
            can |= kCanRemove;
        }
    }
    if (SehMatch(at(kPaintRva), kPaintBytes, sizeof(kPaintBytes)) &&
        SehMatch(at(kExtensionRva), kExtensionBytes, sizeof(kExtensionBytes)) &&
        SehMatch(at(kMarkChangedRva), kMarkChangedBytes, sizeof(kMarkChangedBytes))) {
        s.paint = reinterpret_cast<PaintFn>(at(kPaintRva));
        s.markChanged = reinterpret_cast<MarkChangedFn>(at(kMarkChangedRva));
        can |= kCanPaint;
    }
    SHVI_LOG("gta6: vehicle items: reading %s, tracker removal %s, paint %s (game code %s build 1794606036)",
             can & kCanRead ? "on" : "off", can & kCanRemove ? "on" : "off", can & kCanPaint ? "on" : "off",
             can == (kCanRead | kCanRemove | kCanPaint) ? "matches" : "differs from");
    return can;
}

}  // namespace shvi::gta6::vehicle_items
