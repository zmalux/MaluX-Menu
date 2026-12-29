// Vehicle Mods: the paint catalog, read through the game's own data. Ported from Kerosene 0.11.0 src/vehmods.cpp
// (ACDevkit and contributors, MIT; the paint catalog from PR #23 by Marek-Codex, offsets from letilav0/VISE, MIT).
// Same build only (PE timestamp 1794606036, image size 0x0B06D000), every read under SEH, nothing written.
namespace vmods {
struct PaintItem { std::uint32_t item, slot; std::uint8_t r, g, b; };

#if defined(_WIN32) && defined(_MSC_VER)
inline constexpr std::uint32_t kImageSize = 0x0B06D000u;
inline constexpr std::uint64_t kItemDatabaseBaseRva = 0x0AB83EC0;
inline constexpr std::uint64_t kModItemCatalogRva = 0x0AB83EB8;
inline constexpr std::uint32_t kTraitPaint = 0x03u;
inline constexpr std::size_t kMaxPaintCandidates = 65536;

inline bool PointerLike(std::uint64_t p) { return p >= 0x10000ull && (p >> 47) == 0; }
inline bool PaintSlot(std::uint32_t s) { return s == 0xFDB508CBu || s == 0x96853611u || s == 0x5A3D8325u || s == 0x32A87BF6u; }
inline std::uint8_t ToByte(std::int32_t v) { return static_cast<std::uint8_t>(v < 0 ? 0 : v > 255 ? 255 : v); }

// The game image when it is 1.0.2.1 (timestamp and size), else 0.
inline std::uint64_t Base() {
    static int state = 0;
    static std::uint64_t base = 0;
    if (state) return state > 0 ? base : 0;
    state = -1;
    const std::uint64_t b = cash::GameImage(cash::kBuild);
    std::uint32_t pe = 0, size = 0;
    if (!b || !guarded::Copy(&pe, b + 0x3C, 4) || pe < 0x40 || pe > 0x1000 || !guarded::Copy(&size, b + pe + 0x18 + 0x38, 4) ||
        size != kImageSize)
        return 0;
    base = b;
    state = 1;
    return base;
}

// The game's own functions that resolve the car, find its mod component and read a slot (read only; Kerosene's
// vmods::inspect / vmods::slot, from VISE's scarlett_runtime.cpp).
inline constexpr std::uint64_t kEntityResolveRva = 0x007BA630;   // entity* (const guid16*)
inline constexpr std::uint64_t kVehicleResolveRva = 0x00D35050;  // CVehicle* (const guid16*)
inline constexpr std::uint64_t kModCompRva = 0x04E681D0;         // CVehicleModComponent* (uint32 ecs handle)
inline constexpr std::uint64_t kPartGetRva = 0x01244DC0;         // void (uint32* out, uint32 ecs handle, uint32 slot hash)
using ResolveFn = std::uint64_t(__fastcall*)(const void*);
using CompFn = std::uint64_t(__fastcall*)(std::uint32_t);
using PartGetFn = void(__fastcall*)(std::uint32_t*, std::uint32_t, std::uint32_t);

inline bool Executable(std::uint64_t at) {
    MEMORY_BASIC_INFORMATION mi;
    return VirtualQuery(reinterpret_cast<void*>(at), &mi, sizeof(mi)) && mi.State == MEM_COMMIT &&
           (mi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY));
}
inline bool FunctionsOk(std::uint64_t base) {
    static int s = 0;
    if (!s) {
        s = 1;
        for (std::uint64_t rva : {kEntityResolveRva, kVehicleResolveRva, kModCompRva, kPartGetRva})
            if (!Executable(base + rva)) s = -1;
    }
    return s > 0;
}
inline std::uint64_t GuardedResolve(std::uint64_t fn, std::uint64_t a, std::uint64_t b) {
    alignas(16) std::uint64_t guid[2] = {a, b};
    __try {
        return reinterpret_cast<ResolveFn>(fn)(guid);
    } __except (1) {
        return 0;
    }
}
inline std::uint64_t GuardedComp(std::uint64_t fn, std::uint32_t ecs) {
    __try {
        return reinterpret_cast<CompFn>(fn)(ecs);
    } __except (1) {
        return 0;
    }
}
inline bool GuardedPartGet(std::uint64_t fn, std::uint32_t ecs, std::uint32_t slot, std::uint32_t* out) {
    *out = 0;
    __try {
        reinterpret_cast<PartGetFn>(fn)(out, ecs, slot);
        return true;
    } __except (1) {
        *out = 0;
        return false;
    }
}
// The item in a slot through the game's own reader. False: it couldn't answer (no build match, no mod component).
inline bool Slot(std::uint64_t refLo, std::uint64_t refHi, std::uint32_t slotHash, std::uint32_t* out) {
    *out = 0;
    const std::uint64_t base = Base();
    if (!base || !FunctionsOk(base)) return false;
    const std::uint64_t ent = GuardedResolve(base + kEntityResolveRva, refLo, refHi);
    const std::uint64_t veh = GuardedResolve(base + kVehicleResolveRva, refLo, refHi);
    const std::uint64_t at = veh ? veh : ent;
    std::uint32_t ecs = 0;
    if (!at || !guarded::Copy(&ecs, at + 0x9C, 4) || !ecs) return false;
    if (!GuardedComp(base + kModCompRva, ecs)) return false;
    return GuardedPartGet(base + kPartGetRva, ecs, slotHash, out);
}

// Walks the catalog under SEH (no C++ objects here: __try can't unwind them). The item hashes that are paints go to
// out (at most cap); *total is the catalog's size. False: the catalog couldn't be read.
inline bool GuardedPaintHashes(std::uint64_t base, std::uint32_t* out, std::size_t cap, std::size_t* found, std::uint32_t* total) {
    *found = 0;
    *total = 0;
    __try {
        const std::uint64_t cat = *reinterpret_cast<const std::uint64_t*>(base + kModItemCatalogRva);
        const std::uint64_t db = *reinterpret_cast<const std::uint64_t*>(base + kItemDatabaseBaseRva);
        if (!PointerLike(cat) || !PointerLike(db)) return false;
        const std::uint32_t count = *reinterpret_cast<const std::uint32_t*>(cat + 0x14);
        const std::uint64_t offsetsAt = *reinterpret_cast<const std::uint64_t*>(cat + 0x18);
        *total = count;
        if (count == 0 || count > 262144 || !PointerLike(offsetsAt)) return false;
        const auto* offsets = reinterpret_cast<const std::uint32_t*>(offsetsAt);
        for (std::uint32_t i = 0; i < count && *found < cap; ++i) {
            const std::uint32_t off = offsets[i];
            if (!off) continue;
            const auto* e = reinterpret_cast<const std::uint8_t*>(db + off);
            if (e[0x19] != 1) continue;  // not a mod item
            const std::uint32_t hash = *reinterpret_cast<const std::uint32_t*>(e + 0x20);
            if (!hash) continue;
            bool paint = false;
            const std::uint64_t meta = *reinterpret_cast<const std::uint64_t*>(e + 0x10);
            if (PointerLike(meta)) paint = PaintSlot(*reinterpret_cast<const std::uint32_t*>(meta + 0x0C));
            if (!paint) {
                const std::uint32_t all = *reinterpret_cast<const std::uint32_t*>(e + 0x2C);
                const std::uint32_t first = e[0x70];
                const std::uint64_t traits = *reinterpret_cast<const std::uint64_t*>(e + 0x50);
                if (PointerLike(traits) && all > first && all - first <= 64) {
                    const auto* ids = reinterpret_cast<const std::uint32_t*>(traits + std::uint32_t(e[0x71]) * 4u);
                    for (std::uint32_t j = 0; j < all - first && !paint; ++j) paint = ids[j] == kTraitPaint;
                }
            }
            if (paint) out[(*found)++] = hash;
        }
        return true;
    } __except (1) {
        return false;
    }
}

// Read once (~4,000 paints in 1.0.2.1). A catalog that can't be read is tried again at most twice, then left empty.
template <class LogFn>
const std::vector<PaintItem>& Paints(LogFn log) {
    static std::vector<PaintItem> list;
    static int tries = 0;
    static bool done = false;
    const std::uint64_t base = Base();
    if (done || tries >= 3 || !base) return list;
    ++tries;
    std::vector<std::uint32_t> hashes(kMaxPaintCandidates);
    std::size_t found = 0;
    std::uint32_t total = 0;
    char b[200];
    if (!GuardedPaintHashes(base, hashes.data(), hashes.size(), &found, &total) || total == 0) {
        std::snprintf(b, sizeof b, "trainer: vehicle mods: the paint catalog couldn't be read (try %d of 3: %u entries, %zu paints)", tries,
                      total, found);
        log(b);
        return list;
    }
    done = true;
    std::size_t perSlot[4] = {};
    list.reserve(found);
    namespace AU = shvi::nativedb::_UNNAMED;
    for (std::size_t i = 0; i < found; ++i) {
        const std::uint32_t h = hashes[i];
        alignas(16) std::int32_t r = 0, g = 0, bl = 0;
        if (!AU::_0xCC9674C536710C5C(static_cast<std::int32_t>(h), reinterpret_cast<std::uint64_t>(&r), reinterpret_cast<std::uint64_t>(&g),
                                     reinterpret_cast<std::uint64_t>(&bl)))
            continue;  // no colour: not a purchasable paint
        const std::uint32_t slot = static_cast<std::uint32_t>(shvi::nativedb::VEHICLE::_0xAC7E989CA0303B7A(static_cast<std::int32_t>(h)));
        if (!PaintSlot(slot)) continue;
        list.push_back({h, slot, ToByte(r), ToByte(g), ToByte(bl)});
        ++perSlot[slot == 0xFDB508CBu ? 0 : slot == 0x96853611u ? 1 : slot == 0x5A3D8325u ? 2 : 3];
    }
    std::snprintf(b, sizeof b, "trainer: vehicle mods: paint catalog: %u entries, %zu paint items, %zu with a colour (primary %zu, "
                  "secondary %zu, third %zu, 0x32A87BF6 %zu)", total, found, list.size(), perSlot[0], perSlot[1], perSlot[2], perSlot[3]);
    log(b);
    return list;
}
#else
inline bool Slot(std::uint64_t, std::uint64_t, std::uint32_t, std::uint32_t* out) {
    *out = 0;
    return false;
}
template <class LogFn>
const std::vector<PaintItem>& Paints(LogFn) {
    static const std::vector<PaintItem> none;
    return none;
}
#endif

template <class LogFn>
const PaintItem* NearestPaint(std::uint32_t slotHash, int r, int g, int b, LogFn log) {
    const PaintItem* best = nullptr;
    std::int64_t bestDist = INT64_MAX;
    for (const PaintItem& p : Paints(log)) {
        if (p.slot != slotHash) continue;
        const std::int64_t dr = std::int64_t(p.r) - r, dg = std::int64_t(p.g) - g, db = std::int64_t(p.b) - b;
        const std::int64_t d = dr * dr + dg * dg + db * db;
        if (d < bestDist) {
            bestDist = d;
            best = &p;
            if (!d) break;
        }
    }
    return best;
}
}  // namespace vmods
