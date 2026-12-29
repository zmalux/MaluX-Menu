// GAME-SPECIFIC: GTA VI.
//
// Two profiles:
//
//  * Gta6Xbox: the Xbox Series build (game_scarlett_master.exe, PE timestamp
//    1794606036, RSG-LLVM 0.0.55 / clang 19.1.7, GXDK April 2025). Every
//    pattern below was taken from that binary in IDA and is re-checked
//    offline by `shvi_scan devbuild\game_scarlett_master.exe`. The console
//    exe can't run on PC by itself, so this profile is mainly the verified
//    signature set and the engine-call table that a PC build will start from.
//    Tick: a MinHook detour on the script manager's update (Q7 option (b)).
//    Guard: the game-mode object's current/requested mode hashes (Q10);
//    Offline only while both hold the story-boot value. Both are derived
//    statically and have not been observed in a running game.
//
//  * Gta6PcPlaceholder: matches nothing until the PC build exists.
//
// What the Xbox binary showed (docs/RESEARCH_PLAN.md, Q4 findings, third pass):
//   - there IS a script VM, with a new ABI (outcome (b)):
//       script_call 0x143DE1F10 pushes args onto the thread's 8-byte-slot
//         stack (+0x90), saves/sets TLS +0x1478 = current script thread, and
//         runs the VM (thunk 0x143DE2540 -> 0x143DE2550);
//       the VM reads 16-bit opcodes and dispatches on (u16)(op * 0x3315)
//         through a 530-entry jump table (an opcode permutation, likely
//         per build), with operands de-obfuscated (xor/mul/pshufb);
//   - natives: VM case 139 calls handler = [native_base] + u32 operand;
//     there is no name/hash registry for them (Q5);
//   - the runtime is .NET-like: 102 built-in types registered under
//     joaat("System.Object") etc., programs are linked modules with imports
//     and their own types, and the engine has its own script patch system
//     (tail jumps, case 505). See games/gta6/vi_script.h and Q4 fourth pass;
//   - mission structure is also data: PSIN state machines keyed by
//     case-folded joaat (Leonida/docs/mission_logic.md);
//   - ScriptStore is a streaming asset store (type id 89);
//   - the script manager's per-frame update 0x1429DFAF0 is registered with
//     the game-skeleton registrar under hash 0x0B3A5867 (tick candidate, Q7).
// Engine functions are bound by signature through core/engine_call.h; RAGE
// handlers will join them once the VM's native dispatch is found.
#include "core/engine_call.h"
#include "core/game_profile.h"
#include "core/log.h"
#include "core/pattern.h"
#include "core/probes.h"
#include "games/gta6/gta6_mode.h"
#include "games/gta6/vi_ecs.h"
#include "games/gta6/vi_hud.h"
#include "games/gta6/vi_native_lock.h"
#include "games/gta6/vi_script.h"
#include "games/gta6/vi_vehicle_experiment.h"
#include "games/gta6/vi_cheat_vehicle.h"
#include "games/gta6/vi_ped_guard.h"
#include "games/gta6/vi_vehicle_items.h"
#include "games/gta6/vi_map_fog.h"
#include "games/gta6/vi_kerosene.h"
#include "games/gta6/vi_wallet.h"
#include "games/gta6/vi_sky.h"
#include "games/gta6/vi_rainbo.h"
#include "games/gta6/vi_menyoo.h"
#include "games/gta6/vi_combat_hooks.h"
#include "games/gta6/vi_native_task.h"
#include "games/gta6/vi_thread_context.h"
#include "games/gta6/vi_ui_adapters.h"
#include "core/native_table.h"
#include "engine/draw.h"
#include "core/ui_win.h"

#include <unordered_map>
#include "shvi/shvi.h"
#include <mutex>
#include <MinHook.h>
#include <intrin.h>
#include <windows.h>
#include <tlhelp32.h>

#include <array>
#include <atomic>
#include <utility>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <string>

namespace shvi {
std::atomic<void (*)()> g_postPhysicsHook{};
namespace {

bool IEquals(std::wstring_view a, std::wstring_view b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (std::towlower(a[i]) != std::towlower(b[i])) return false;
    return true;
}

namespace target {
constexpr std::string_view kStringHash = "string_hash";          // u32(const char*, u32 seed)
constexpr std::string_view kScriptStore = "script_store";        // streaming module object, type 89
constexpr std::string_view kParamFloat = "param_get_float";      // float(u32 hash)
constexpr std::string_view kParamInt = "param_get_int";          // i32(u32 hash)
constexpr std::string_view kParamVector = "param_get_vector";    // (out*, u32 hash), layout unverified
constexpr std::string_view kParamTable = "param_table";          // global the getters read
constexpr std::string_view kScriptCall = "script_call";          // (thread, fnRef*, argc, args*, ret*, retc)
constexpr std::string_view kScriptVmEntry = "script_vm_entry";   // VM run(thread), via its thunk
constexpr std::string_view kVmOpcodeMul = "vm_opcode_multiplier"; // VALUE: opcode = (u16)(raw * mul)
constexpr std::string_view kTlsScriptThread = "tls_script_thread"; // VALUE: TLS block offset of current thread
constexpr std::string_view kScriptMgrUpdate = "script_mgr_update"; // per-frame update, tick candidate (Q7)
constexpr std::string_view kGameModeObj = "game_mode_obj";        // address of the global holding the mode object*
constexpr std::string_view kModeLayout = "game_mode_layout";      // anchor: mov dword [rcx+48h], joaat("DefaultGameMode")
constexpr std::string_view kProgramLink = "script_program_link";  // void(program*): imports, types, engine patches
constexpr std::string_view kBuiltinTypes = "script_builtin_types"; // 102 x 136-byte type records
constexpr std::string_view kNativeBase = "script_native_base";    // global: handler = [base] + operand
constexpr std::string_view kOperandKeyA = "script_operand_key";   // 8-byte xor key for the first operand block
constexpr std::string_view kOperandMul = "script_operand_mul";    // u16 per-byte multiplier (0x6D)
// Script instances and the engine's run-as-script-thread scope (TASKS T1.3)
constexpr std::string_view kInstanceGet = "script_instance_get";   // instance*(program*, u32 tls slot): get or create
constexpr std::string_view kInstances = "script_instances";        // {u32 cap, u32 count, slot** items}; *item = instance*
constexpr std::string_view kScopeEnter = "script_scope_enter";     // (instance*, thread* or 0, scope*, bool activate, u32 id)
constexpr std::string_view kScopeLeave = "script_scope_leave";     // (scope*)
// Entities (TASKS T1.7/T1.8, vi_ecs.h)
constexpr std::string_view kEntityResolve = "entity_resolve";       // object*(const ref16*): any script object, or 0
constexpr std::string_view kEntityResolvePed = "entity_resolve_ped"; // object*(const ref16*): IsA(CPed) or 0
constexpr std::string_view kEntityMakeRef = "entity_make_ref";      // (object*, ref16* out, 2): object -> reference
constexpr std::string_view kEcsMainWorld = "ecs_main_world";        // world record the fixed-slot lookups read
constexpr std::string_view kPlayerPedObj = "player_ped_object";     // global: the player's CPed object* (0 when none)
constexpr std::string_view kPoolPeds = "pool_peds";                 // global: pool* holding CPed objects (vi_ecs.h pool::)
constexpr std::string_view kPoolVehicles = "pool_vehicles";         // global: pool* of the "Vehicles" pool config
constexpr std::string_view kPoolObjects = "pool_objects";           // global: pool* of the "Object" pool config
// Build id (T1.13): char[64] the platform init copies the title version into (0x143DA1560)
constexpr std::string_view kVersionString = "game_version_string";
// Streaming (T1.10): (strIndex* out, const char* path) -> strIndex of an already registered object, or
// 0x3FFFFF. Extension -> type -> module, slot 2 = find by name hash (ScriptStore's 0x141D3D110 only looks up).
constexpr std::string_view kStreamingFind = "streaming_find_object";
// Streaming registration (T1.10): module* modules[type]; a module (fwAssetStore-like) registers a
// name with vtable slot 28: AddSlot(module, strIndex* out, u32 nameHash), which pops a free slot and
// inserts name -> index into the module's name map (streaming_name_map_insert). Slot 2 finds.
constexpr std::string_view kStreamingModules = "streaming_modules";        // module* [type], index 255 = none
constexpr std::string_view kStreamingMapInsert = "streaming_name_map_insert"; // (map* = module + 0x80, u32 hash, u32 index)
// HUD text (ABI 1.8, vi_hud.h)
constexpr std::string_view kObjectiveSetText = "hud_objective_set_text"; // (objective*, const char*)
constexpr std::string_view kHudMessageCtor = "hud_message_ctor";         // msg*(msg*, fields*, scriptObject*)
constexpr std::string_view kStringAssign = "game_string_assign";         // (char** field, const char*)
constexpr std::size_t kModuleSlotFind = 2;   // (module, strIndex* out, {u32 kind, u32 hash}*) -> 0x3FFFFF if absent
constexpr std::size_t kModuleSlotAdd = 28;   // (module, strIndex* out, u32 hash), ScriptStore 0x142994200
}  // namespace target


std::vector<scan::Target> XboxTargets() {
    using namespace scan;
    std::vector<Target> t;
    // atStringHash-shaped: wrapper calls the partial hash, then the joaat
    // finalisation (key*9; key ^= key>>11; key += key<<15). The binary has
    // THREE wrappers of this exact shape. Called through `shvi_scan --hash`:
    // 0x144FC21D0 and 0x14221F180 both behave as atStringHash (case fold,
    // '\' = '/', quote-aware); 0x144DD1900 is a raw case-sensitive data hash.
    // Candidate 0 pins 0x144FC21D0's inner prologue (null check, '"' test);
    // candidate 1 is the bare shape, which leaves the two equivalent
    // functions and so stays ambiguous (by design: the scanner wants one).
    // Either way the validator calls the function and keeps only what equals Joaat().
    // That needs executable code: true in-game, and shvi_scan maps the image
    // executable before scanning.
    t.push_back({target::kStringHash,
                 {{"48 83 EC 28 E8 17 00 00 00 8D 04 C0 89 C1 C1 E9 0B 31 C1 89 C8 C1 E0 0F 01 C8 48 83 C4 28 C3 "
                   "CC 48 85 C9 74 ? 44 0F B6 01 89 D0 41 83 F8 22",
                   {}, "0x144FC21D0, Xbox ts 1794606036"},
                  {"48 83 EC 28 E8 ? ? ? ? 8D 04 C0 89 C1 C1 E9 0B 31 C1 89 C8 C1 E0 0F 01 C8 48 83 C4 28 C3",
                   {}, "bare wrapper shape; validator picks the case-folding one"}},
                 true,
                 [](std::uintptr_t fn) { return probes::StringHashMatchesJoaat(fn, nullptr); }});
    // ScriptStore static init: lea rcx, store; lea rdx, "ScriptStore"; mov r8d, 89; mov r9d, 1
    t.push_back({target::kScriptStore,
                 {{"48 8D 0D ? ? ? ? 48 8D 15 ? ? ? ? 41 B8 59 00 00 00 41 B9 01 00 00 00",
                   {Add(3), Rip()}, "0x149DD7BC8 via 0x145CD9BA0, Xbox ts 1794606036"},
                  {"48 8D 0D ? ? ? ? 48 8D 15 ? ? ? ? 41 B8 ? 00 00 00 41 B9 01 00 00 00 C7 44 24 28 31 00 00 00",
                   {Add(3), Rip()}, "type id changed"}},
                 true});
    // Hash-keyed parameter getters, called as `mov ecx, hash; call` from hot
    // SIMD code (0x1417CBB00). Value semantics unverified at runtime.
    t.push_back({target::kParamFloat,
                 {{"56 48 8B 15 ? ? ? ? 8B 02 48 85 C0 74 ? 41 89 C8 48 8B 52 08", {}, "0x141B89C10, Xbox ts 1794606036"}},
                 false});
    t.push_back({target::kParamInt,
                 {{"56 48 8B 15 ? ? ? ? 8B 42 20 48 85 C0 74 ? 41 89 C8 48 8B 52 28", {}, "0x141B89E10, Xbox ts 1794606036"}},
                 false});
    t.push_back({target::kParamVector,
                 {{"56 57 4C 8B 05 ? ? ? ? 41 8B 40 10 48 85 C0 74 ? 41 89 D1 4D 8B 40 18", {}, "0x141B89D10, Xbox ts 1794606036"}},
                 false});
    t.push_back({target::kParamTable,
                 {{"56 48 8B 15 ? ? ? ? 8B 02 48 85 C0 74 ? 41 89 C8 48 8B 52 08", {Add(4), Rip()},
                   "rip global read by param_get_float"}},
                 false});

    // --- script VM (outcome (b)); optional until the native path is known ---
    t.push_back({target::kScriptCall,
                 {{"41 57 41 56 41 54 56 57 55 53 48 83 EC 30 48 8B 41 08 48 89 CE 65 48 8B 0C 25 58 00 00 00 "
                   "4C 89 CB 44 89 C5 49 89 D6",
                   {}, "0x143DE1F10, Xbox ts 1794606036"},
                  // VIctory rewrites the 9-byte gs:[58h] read (call rel32 + 4-byte nop); same length.
                  {"41 57 41 56 41 54 56 57 55 53 48 83 EC 30 48 8B 41 08 48 89 CE ? ? ? ? ? ? ? ? ? "
                   "4C 89 CB 44 89 C5 49 89 D6",
                   {}, "same, TLS read rewritten by a host (VIctory)"}},
                 false});
    // mov r12,[r14+tls]; mov [r14+tls],rsi; call vm; mov [r14+tls],r12
    t.push_back({target::kScriptVmEntry,
                 {{"49 89 B6 ? ? ? ? E8 ? ? ? ? 4D 89 A6", {Add(8), Rip()}, "thunk 0x143DE2540 in script_call"}},
                 false});
    t.push_back({target::kTlsScriptThread,
                 {{"4C 8B 30 4D 8B A6 ? ? ? ? 49 89 B6 ? ? ? ? E8", {Add(6), ReadI32()},
                   "0x1478 in script_call, Xbox ts 1794606036"}},
                 false,
                 [](std::uintptr_t off) { return off >= 0x100 && off < 0x10000 && (off & 7) == 0; }});
    // movzx eax, word [rsi]; ...; imul eax, eax, MUL; movzx ebx, ax; jmp [r12+rbx*8]
    t.push_back({target::kVmOpcodeMul,
                 {{"0F B7 06 4C 89 FE 69 C0 ? ? ? ? 0F B7 D8 41 FF 24 DC", {Add(8), ReadI32()},
                   "0x3315 at 0x143DE266B, Xbox ts 1794606036"},
                  {"69 C7 ? ? ? ? 48 89 8C 24 ? ? ? ? 0F B7 D8 41 FF 24 DC", {Add(2), ReadI32()},
                   "first-dispatch copy at 0x143DE2601"}},
                 false,
                 [](std::uintptr_t mul) { return (mul & 1) != 0 && mul < 0x10000; }});  // odd = bijection on u16
    // lea rcx, update; mov edx, 0x0B3A5867; call skeleton_register (two update groups, same function)
    t.push_back({target::kScriptMgrUpdate,
                 {{"48 8D 0D ? ? ? ? BA 67 58 3A 0B E8", {Add(3), Rip()},
                   "0x1429DFAF0 registered in 0x1458A04D0 and 0x1458A1490"}},
                 false});

    // --- game mode (guard, Q10) ---
    // init phase 8: mov rcx, [g_mode]; add rsp, 28h; pop rdi; pop rsi; jmp setup (sub_141DB2820)
    t.push_back({target::kGameModeObj,
                 {{"48 8B 0D ? ? ? ? 48 83 C4 28 5F 5E E9", {Add(3), Rip()}, "qword_14AAE3B70, Xbox ts 1794606036"},
                  {"48 8B 35 ? ? ? ? 48 89 F1 E8 ? ? ? ? 8B 4E 40", {Add(3), Rip()}, "phase 16: mov rsi,[g]; ...; mov ecx,[rsi+40h]"}},
                 false});
    // sub_141B6B6B0: mov rsi, rcx; mov dword [rcx+48h], 31B22B23h. Proves the +0x48 field for this build.
    t.push_back({target::kModeLayout,
                 {{"48 89 CE C7 41 48 23 2B B2 31", {}, "0x141B6B6BE, Xbox ts 1794606036"}},
                 false});

    // --- script runtime (Q4 fourth pass); optional, used by the inventory and tools ---
    // cmp word [rcx+18h], 6Fh (resource version 111); int3; mov rax, [rsi+148h] (imports)
    t.push_back({target::kProgramLink,
                 {{"56 57 53 48 83 EC 30 66 83 79 18 6F 48 89 CE 74 01 CC 48 8B 86 48 01 00 00",
                   {}, "0x143E09470, Xbox ts 1794606036"}},
                 false});
    // &table[17 * i]: shl rcx, 7; lea rcx, [rcx+rax*8]; lea rax, table; add rax, rcx; ret
    t.push_back({target::kBuiltinTypes,
                 {{"89 C8 48 89 C1 48 C1 E1 07 48 8D 0C C1 48 8D 05 ? ? ? ? 48 01 C8 C3", {Add(16), Rip()},
                   "0x14ABC3CB0 via 0x14121E850, Xbox ts 1794606036"}},
                 false});
    // first program load: lea rcx, anchor; sub rcx, rax; mov [base], rcx
    t.push_back({target::kNativeBase,
                 {{"48 8D 0D ? ? ? ? 48 29 C1 48 89 0D", {Add(13), Rip()}, "0x1498C1810 in 0x141C18340, Xbox ts 1794606036"}},
                 false});
    // VM prologue: lea rsi, [rcx+2]; vpxor xmm0, xmm0, [key]; vpmovzxbw; vpmullw
    t.push_back({target::kOperandKeyA,
                 {{"48 8D 71 02 C5 F9 EF 05 ? ? ? ? C4 E2 79 30 C0 C5 F9 D5 C6", {Add(8), Rip()},
                   "0x146178EE0 in 0x143DE2550, Xbox ts 1794606036"}},
                 false});
    // VM prologue: vpbroadcastw xmm6, [mul]; mov rcx, [rax]
    t.push_back({target::kOperandMul,
                 {{"C4 E2 79 79 35 ? ? ? ? 48 8B 08 48 8B 40 08", {Add(5), Rip()}, "word_14615957C, Xbox ts 1794606036"}},
                 false});

    // --- script instances and thread scope (T1.3); optional, nothing uses them yet ---
    // gs:58h TLS block; lea r14, [rax+r8*8+0F80h]; mov rax, [same]; test; jz; cmp [rax+380h], rcx
    t.push_back({target::kInstanceGet,
                 {{"41 57 41 56 56 57 48 83 EC 28 65 48 8B 04 25 58 00 00 00 41 89 D0 48 8B 00 4E 8D B4 C0 ? ? 00 00 "
                   "4A 8B 84 C0 ? ? 00 00 48 85 C0 74 ? 48 39 88",
                   {}, "0x144EAC510, Xbox ts 1794606036"}},
                 false});
    // clear pass over all instances: mov esi, [vec+4]; test rsi,rsi; jz; mov rdi, [vec+8]
    t.push_back({target::kInstances,
                 {{"8B 35 ? ? ? ? 48 85 F6 74 ? 48 8B 3D ? ? ? ? 31 DB 48 8B 04 DF 48 8B 00", {Add(2), Rip(), Add(-4)},
                   "xmmword_1498FADC8 via 0x143EFA130, Xbox ts 1794606036"},
                  {"4D 89 3E E8 ? ? ? ? 8B 05 ? ? ? ? 3B 05", {Add(10), Rip(), Add(-4)}, "push in script_instance_get"}},
                 false});
    t.push_back({target::kScopeEnter,
                 {{"41 57 41 56 41 54 56 57 53 48 83 EC 28 4C 8D 7C 24 ? 49 89 CE 44 89 CB 4C 89 C7 48 89 D6 4C 89 F9 E8",
                   {}, "0x140066080, Xbox ts 1794606036"}},
                 false});
    // mov rsi,[rcx+10h]; ...; mov rax,[r14+tls]; cmp byte [rax+11h], 0
    t.push_back({target::kScopeLeave,
                 {{"41 56 56 57 55 53 48 83 EC 20 65 48 8B 04 25 58 00 00 00 48 8B 71 10 48 89 CF 4C 8B 30 49 8B 86 ? ? 00 00 "
                   "80 78 11 00",
                   {}, "0x140065FD0, Xbox ts 1794606036"},
                  // VIctory rewrites the 9-byte gs:[58h] read here too (seen live 2026-11-25): without this
                  // candidate the leave function is not found and the scope mode silently falls back to none.
                  {"41 56 56 57 55 53 48 83 EC 20 ? ? ? ? ? ? ? ? ? 48 8B 71 10 48 89 CF 4C 8B 30 49 8B 86 ? ? 00 00 "
                   "80 78 11 00",
                   {}, "same, TLS read rewritten by a host (VIctory)"}},
                 false});

    // --- entities (T1.7/T1.8); optional, used by the entity API ---
    // cmp qword [rcx], 0; jz; mov eax, [gen]; mov rsi, rcx; mov r15, FFFFFFFF00000000h; mov r12, 1_00000000h
    t.push_back({target::kEntityResolve,
                 {{"41 57 41 56 41 54 56 57 53 48 83 EC 38 48 83 39 00 0F 84 ? ? ? ? 8B 05 ? ? ? ? 48 89 CE "
                   "49 BF 00 00 00 00 FF FF FF FF 49 BC 00 00 00 00 01 00 00 00 48 8D 3D",
                   {}, "0x1404372D0, Xbox ts 1794606036"}},
                 false});
    // call entity_resolve; test; jz; mov rsi, rax; mov rax, [rax]; mov edx, atStringHash("CPed"); call [rax+8]
    t.push_back({target::kEntityResolvePed,
                 {{"56 48 83 EC 20 E8 ? ? ? ? 48 85 C0 74 ? 48 89 C6 48 8B 00 BA 59 16 82 94 48 89 F1 FF 50 08 "
                   "84 C0 74 ? 48 89 F0",
                   {}, "0x14526E340, Xbox ts 1794606036"}},
                 false});
    // zero a 16-byte temp; cmp r8d, 2; jz; cmp r8d, 1; jnz; mov rcx, rdi; call
    t.push_back({target::kEntityMakeRef,
                 {{"41 56 56 57 53 48 83 EC 38 C5 F8 57 C0 48 89 D6 48 89 CF C5 F8 29 44 24 20 41 83 F8 02 74 ? "
                   "41 83 F8 01 75 ? 48 89 F9 E8",
                   {}, "0x1402A6520, Xbox ts 1794606036"}},
                 false});
    // Every fixed-slot lookup: and eax, 3E0000h; cmp eax, 60000h; jnz; and ecx, 1FFFFh;
    // imul ecx, [record+14h]. All hits must agree on the record (record = disp target - 0x14).
    t.push_back({target::kEcsMainWorld,
                 {{"89 C8 25 00 00 3E 00 3D 00 00 06 00 75 ? 81 E1 FF FF 01 00 0F AF 0D", {Add(23), Rip(), Add(-0x14)},
                   "ymmword_14ABBEEB8 via 0x144D9F7C0, Xbox ts 1794606036"}},
                 false});
    // Handler 0x144504480's command 0x145172940: zero out; mov rcx, [player]; test; jz; mov r8d, 2; jmp entity_make_ref
    t.push_back({target::kPlayerPedObj,
                 {{"C5 F8 57 C0 48 89 CA C5 F8 11 01 48 8B 0D ? ? ? ? 48 85 C9 74 ? 41 B8 02 00 00 00 E9", {Add(14), Rip()},
                   "qword_14AB56E38 via 0x145172940, Xbox ts 1794606036"}},
                 false});
    // 0x140D36890 turns a CPed (from entity_resolve_ped) into a pool handle:
    // mov rcx, [pool]; xor edx, edx; sub rbx, [rcx]; mov r8d, [rcx+8]; mov rax, rbx; div r8; mov rcx, [rcx+28h]
    t.push_back({target::kPoolPeds,
                 {{"48 89 C3 EB ? 48 8B 0D ? ? ? ? 31 D2 48 2B 19 44 8B 41 08 48 89 D8 49 F7 F0 48 8B 49 28", {Add(8), Rip()},
                   "qword_14ABB6918 via 0x140D36890, Xbox ts 1794606036"}},
                 false});
    // Pool creation (T1.8): size = pool_config_size(cfg, n, atStringHash(name), 1); pool = new(56);
    // pool_init(pool, size, item size); mov [global], pool. The name hash pins the pool:
    // "Vehicles" 0x74B31BE3 (0x1424DE2E0), "Object" 0x39958261 (0x145AD8EC0). Same shape
    // and pool_init (0x1416CBE00) as the "Peds" pool 0x8DA12117 (0x141D811A0).
    t.push_back({target::kPoolVehicles,
                 {{"41 B8 E3 1B B3 74 41 B9 01 00 00 00 48 8B 48 08 8B 50 10 E8 ? ? ? ? B9 38 00 00 00 89 C6 E8 ? ? ? ? "
                   "48 89 C7 48 85 C0 74 ? 48 89 F9 89 F2 41 B8 ? ? 00 00 48 C7 47 20 00 00 00 00 E8 ? ? ? ? 48 89 3D",
                   {Add(71), Rip()}, "qword_14ABBE8C8 via 0x1424DE2E0, Xbox ts 1794606036"}},
                 false});
    t.push_back({target::kPoolObjects,
                 {{"41 B8 61 82 95 39 41 B9 01 00 00 00 48 8B 48 08 8B 50 10 E8 ? ? ? ? 31 C9 B2 05 89 C6 E8 ? ? ? ? "
                   "48 8D 4C 24 20 48 89 C2 E8 ? ? ? ? B9 38 00 00 00 E8 ? ? ? ? 48 89 C7 48 85 C0 74 ? 48 89 F9 89 F2 "
                   "41 B8 ? ? 00 00 48 C7 47 20 00 00 00 00 E8 ? ? ? ? 48 8B 4C 24 20 48 89 3D",
                   {Add(98), Rip()}, "qword_14ABBE2E8 via 0x145AD8EC0, Xbox ts 1794606036"}},
                 false});
    // Build id (T1.13). The exe has no version resource; the title version
    // ("major.minor.patch...") is copied from the platform's init parameters at
    // boot: lea rcx, version; lea rdx, src; mov r8d, 64; ...; call strncpy-like.
    // The engine reads it back with sscanf("%d.%d.%d") (0x145C38400). Empty
    // until then, so the profile reads it on the game thread, not at Resolve.
    t.push_back({target::kVersionString,
                 {{"48 8D 0D ? ? ? ? 48 8D 15 ? ? ? ? 41 B8 40 00 00 00 48 89 3D ? ? ? ? E8", {Add(3), Rip()},
                   "0x146C32222 in 0x143DA1560, Xbox ts 1794606036"},
                  {"48 8D 0D ? ? ? ? 48 8D 15 ? ? ? ? 49 89 D8 4D 89 F1 89 03 41 89 06 41 89 07", {Add(3), Rip()},
                   "sscanf(version, \"%d.%d.%d\") in 0x145C38400"}},
                 false});
    // Streaming lookup (T1.10): *out = 0xFFFFFFF; ext = strrchr(path, '.'); type = ext_to_type(ext)
    // (0x14056EE50); module = modules[type] (0x1455AEC90, table qword_14764AA10);
    // module->vtable[2](&index, {3, hash(name)}). Slot 2 is a pure lookup in the module's name map
    // (ScriptStore 0x141D3D110: hash chain at +0x90/+0x98, entries at +0x80, miss = 0x3FFFFF), so this
    // finds objects; it does not register new ones. Nothing calls it yet.
    // Registration half (T1.10, q73/q74): modules[type] is read by 0x1455AEC90
    // (cmp ecx, 255; jz; movsxd rax, ecx; lea rdx, table; mov rax, [rdx+rax*8]; ret).
    t.push_back({target::kStreamingModules,
                 {{"81 F9 FF 00 00 00 74 0F 48 63 C1 48 8D 15 ? ? ? ? 48 8B 04 C2 C3", {Add(14), Rip()},
                   "qword_14764AA10 via 0x1455AEC90, Xbox ts 1794606036"}},
                 false});
    // The name-map insert every AddSlot (vtable slot 28) ends with: map = module + 0x80,
    // buckets at map +0x10, bucket count at map +0x18, free entry at map +0x1C.
    t.push_back({target::kStreamingMapInsert,
                 {{"44 8B 51 1C 41 89 D1 41 83 FA FF 74 ? 44 89 C8 31 D2 45 89 D2 F7 71 18", {},
                   "0x1455AA720, Xbox ts 1794606036"}},
                 false});
    t.push_back({target::kStreamingFind,
                 {{"41 56 56 57 55 53 48 81 EC 50 01 00 00 49 89 D6 48 89 CE C7 01 FF FF FF 0F E8 ? ? ? ? 4C 89 F1 E8",
                   {}, "0x142756B60, Xbox ts 1794606036"}},
                 false});

    // --- HUD text (ABI 1.8, vi_hud.h); optional ---
    // lea rax,[rsp+20h]; lea rdi,[rcx+130h]; mov rsi,rcx; mov r8d,200h: copy into the objective's 512-byte text
    t.push_back({target::kObjectiveSetText,
                 {{"56 57 48 83 EC 28 48 8D 44 24 20 48 8D B9 30 01 00 00 48 89 CE 41 B8 00 02 00 00 48 89 10 "
                   "48 89 F9 48 89 C2 E8",
                   {}, "0x141504870, Xbox ts 1794606036"}},
                 false});
    // mov r9,[r8+20h]; mov rbx,rdx; mov rdi,r8; mov edx,4; ...; call base ctor; lea rax, vtable
    t.push_back({target::kHudMessageCtor,
                 {{"56 57 53 48 83 EC 30 4D 8B 48 20 48 89 D3 4C 89 C7 BA 04 00 00 00 48 89 CE 49 89 D8 E8 ? ? ? ? "
                   "48 8D 05",
                   {}, "0x145CA74D0, Xbox ts 1794606036"}},
                 false});
    // mov rsi,rcx; mov rcx,rdx; mov edx,-1; call strdup; free the old string; store
    t.push_back({target::kStringAssign,
                 {{"56 57 48 83 EC 28 48 89 CE 48 89 D1 BA FF FF FF FF E8 ? ? ? ? 48 8B 0E 48 85 C9 75 0A 48 89 06 "
                   "48 83 C4 28 5F 5E C3",
                   {}, "0x140C1B970, Xbox ts 1794606036"}},
                 false});
    return t;
}

// --- script inventory: a read-only detour on program link ---
// Logs each program as it is linked (name hash, code, types, imports, patches)
// so the first runtime session shows which scripts exist and checks the
// layout in vi_script.h. It never writes to the program.
struct LinkHook {
    void* target = nullptr;
    void (*original)(void*) = nullptr;
    std::atomic<int> logged{0};
};
LinkHook g_link;
constexpr int kMaxInventoryLines = 4000;

struct ProgramInfo {
    std::uint32_t name, types, imports, patches;
    std::uintptr_t code;
    bool obfuscated, valid;
};

// No C++ objects in here: __try can't coexist with unwinding in one frame.
bool ReadProgram(std::uintptr_t p, ProgramInfo* out) {
    __try {
        gta6::script::ProgramView v(p);
        out->valid = v.LooksValid();
        out->name = v.NameHash();
        out->types = v.TypeCount();
        out->imports = v.ImportCount();
        out->patches = v.PatchCount();
        out->code = v.Code();
        out->obfuscated = v.Obfuscated();
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// --- case-139 census (TASKS T2.2): off unless <game>\shvi\native_census.on exists ---
// For each linked program: walk its code, list every native call as
// {program, site, handler rva, argc, retc, handler id} in shvi\native_census.tsv.
// The program's code size is not known statically (RESEARCH_PLAN Q4, T1.11):
// the walk is bounded by the data block that follows the code (+0xF0 - +0xE8),
// and the log line says how many 2-byte resyncs that took, which shows whether
// the bound was right.
struct Census {
    std::FILE* out = nullptr;
    std::uintptr_t nativeBaseGlobal = 0, imageBase = 0;
    std::size_t imageSize = 0;
    std::atomic<int> programs{0};
};
Census g_census;
constexpr int kMaxCensusPrograms = 2000;
constexpr std::size_t kMaxCodeBytes = 64u << 20;
constexpr std::size_t kMaxCallsPerProgram = 1u << 16;
gta6::script::NativeCall g_censusCalls[kMaxCallsPerProgram];

struct CensusResult {
    std::uint32_t name;
    std::size_t calls, instructions, resyncs, codeSize;
    std::uintptr_t nativeBase;
    bool ok;
};

// No C++ objects with destructors in here (__try).
bool SehCensus(std::uintptr_t p, CensusResult* r) {
    __try {
        namespace sc = gta6::script;
        sc::ProgramView v(p);
        r->name = v.NameHash();
        std::uintptr_t code = v.Code(), data = v.Data();
        if (!v.LooksValid() || !code || data <= code || data - code > kMaxCodeBytes) return false;
        r->codeSize = data - code;
        r->nativeBase = *reinterpret_cast<const std::uintptr_t*>(g_census.nativeBaseGlobal);
        std::size_t n = 0;
        auto st = sc::ForEachNativeCall(reinterpret_cast<const std::uint8_t*>(code), r->codeSize, v.Obfuscated(),
                                        sc::kXboxKeys, sc::kXboxOpcodeMul, [&](const sc::NativeCall& c) {
                                            if (n < kMaxCallsPerProgram) g_censusCalls[n++] = c;
                                        });
        r->calls = n;
        r->instructions = st.instructions;
        r->resyncs = st.resyncs;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SehHandlerId(std::uintptr_t fn, std::uint64_t* id) {
    __try {
        // The id sits in the cold block the `js` jumps to, which is past the handler's body: 64 bytes
        // reached none of them on the live image (run of 2026-11-25). A page is enough for a short jump;
        // a read past the mapping is caught below.
        auto v = gta6::script::HandlerId(reinterpret_cast<const std::uint8_t*>(fn), 4096);
        if (!v) return false;
        *id = *v;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void CensusProgram(void* program) {
    if (!g_census.out || g_census.programs.fetch_add(1) >= kMaxCensusPrograms) return;
    CensusResult r{};
    if (!SehCensus(reinterpret_cast<std::uintptr_t>(program), &r)) {
        std::fprintf(g_census.out, "# program %p: unreadable or no code/data bound, skipped\n", program);
        return;
    }
    std::fprintf(g_census.out, "# program 0x%08X: %zu bytes, %zu instructions, %zu resyncs, %zu native calls\n", r.name,
                 r.codeSize, r.instructions, r.resyncs, r.calls);
    for (std::size_t i = 0; i < r.calls; ++i) {
        const auto& c = g_censusCalls[i];
        std::uintptr_t fn = r.nativeBase + c.handlerOffset;
        std::uint64_t id = 0;
        bool haveId = fn > g_census.imageBase && fn < g_census.imageBase + g_census.imageSize && SehHandlerId(fn, &id);
        std::fprintf(g_census.out, "%08X\t%X\t%llX\t%u\t%u\t%s%016llX\n", r.name, c.site,
                     static_cast<unsigned long long>(fn - g_census.imageBase), c.argc, c.retc, haveId ? "" : "?",
                     static_cast<unsigned long long>(id));
    }
    std::fflush(g_census.out);
}

// Only allocated diagnostic bytecode is written. Existing code, sizes and frame PCs stay intact.
bool ExperimentalVehicleEnabled() {
    const char* value = std::getenv("SHVI_EXPERIMENTAL_VEHICLE");
    return value && std::strcmp(value, "1") == 0;
}
// On unless the launcher sets SHVI_EXPERIMENTAL_ITEM=0: weapons are given through it, and players had to add the
// variable to their launcher before any weapon came (2026-12-10).
bool ExperimentalItemEnabled() {
    const char* value = std::getenv("SHVI_EXPERIMENTAL_ITEM");
    return !value || std::strcmp(value, "0") != 0;
}
bool ExperimentalModelEnabled() {
    const char* value = std::getenv("SHVI_EXPERIMENTAL_MODEL");
    return value && std::strcmp(value, "1") == 0;
}
bool ExperimentalBecomeEnabled() {
    const char* value = std::getenv("SHVI_EXPERIMENTAL_BECOME");
    return value && std::strcmp(value, "1") == 0;
}
// The engine's player switch on `npc` (see vi_vehicle_experiment.h). 1 switched, 2 already the player, 0 refused
// (code bytes differ, not a person), -1 fault.
int SehBecome(std::uintptr_t base, void* npc, std::uintptr_t* before, std::uintptr_t* after) {
    namespace ve = gta6::vehicle_experiment;
    __try {
        if (std::memcmp(reinterpret_cast<const void*>(base + ve::kSetPlayerFlag), ve::kSetPlayerFlagHead.data(),
                        ve::kSetPlayerFlagHead.size()) != 0 ||
            std::memcmp(reinterpret_cast<const void*>(base + ve::kSetPlayerPed), ve::kSetPlayerPedHead.data(),
                        ve::kSetPlayerPedHead.size()) != 0)
            return 0;
        auto* const vtable = *reinterpret_cast<std::uintptr_t* const*>(npc);
        if (!reinterpret_cast<bool (*)(void*, std::uint32_t)>(vtable[1])(npc, ve::kPedClassHash)) return 0;
        auto* const slot = reinterpret_cast<std::uintptr_t*>(base + ve::kPlayerPedGlobal);
        *before = *slot;
        if (*before == reinterpret_cast<std::uintptr_t>(npc)) { *after = *slot; return 2; }
        // Only someone the game can play: the code that runs after a switch needs the person's component 0x33.
        if (std::memcmp(reinterpret_cast<const void*>(base + ve::kPlayerComponentLookup), ve::kPlayerComponentLookupHead.data(),
                        ve::kPlayerComponentLookupHead.size()) != 0)
            return 0;
        {
            auto lookup = reinterpret_cast<std::uintptr_t (*)(std::uint32_t)>(base + ve::kPlayerComponentLookup);
            const std::uint32_t id = *reinterpret_cast<const std::uint32_t*>(reinterpret_cast<std::uintptr_t>(npc) + ve::kEntityIdOffset);
            const std::uintptr_t component = lookup(id);
            if (!component || !*reinterpret_cast<const std::uintptr_t*>(component + ve::kPlayerComponentField)) { *after = *slot; return 3; }
        }
        auto setFlag = reinterpret_cast<void (*)(std::uintptr_t, bool)>(base + ve::kSetPlayerFlag);
        if (std::memcmp(reinterpret_cast<const void*>(base + ve::kFullPlayerSwitch), ve::kFullPlayerSwitchHead.data(),
                        ve::kFullPlayerSwitchHead.size()) == 0) {
            // The game's own switch: old flag off, new player set up, global, follow-up (flags 2 = do it).
            auto fullSwitch = reinterpret_cast<void (*)(std::uintptr_t, std::uint32_t)>(base + ve::kFullPlayerSwitch);
            fullSwitch(reinterpret_cast<std::uintptr_t>(npc), 2);
            setFlag(reinterpret_cast<std::uintptr_t>(npc), true);
            *after = *slot;
            return 1;
        }
        auto setPlayer = reinterpret_cast<void (*)(std::uintptr_t)>(base + ve::kSetPlayerPed);
        if (*before) setFlag(*before, false);
        setFlag(reinterpret_cast<std::uintptr_t>(npc), true);
        setPlayer(reinterpret_cast<std::uintptr_t>(npc));
        *after = *slot;
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}
// The vehicle wrapper: only bytecode of our own is written. Existing code, sizes and frame PCs stay intact.
bool SehVehicleDonor(std::uintptr_t program, std::uint8_t* donor, std::uintptr_t* code) {
    __try {
        namespace ve = gta6::vehicle_experiment;
        const auto count = *reinterpret_cast<const std::uint32_t*>(program + 0x2C);
        const auto types = *reinterpret_cast<const std::uintptr_t*>(program + 0x30);
        if (!types || count <= ve::kTaskType ||
            *reinterpret_cast<const std::uint32_t*>(program + 0xF8) != ve::kCodeSize) return false;
        const auto record = types + ve::kTaskType * gta6::script::type::kStride;
        const auto base = *reinterpret_cast<const std::uintptr_t*>(record + 0x20);
        if (!base || !ve::ValidTaskType(*reinterpret_cast<const std::uint32_t*>(record + 0x1C),
                                      *reinterpret_cast<const std::uint32_t*>(record + 0x34),
                                      *reinterpret_cast<const std::uint32_t*>(base + 0x1C))) return false;
        // the item wrapper keeps the donor's own Task<Ped>: check it is a closed Task`1 too
        if (count <= ve::kItemTaskType) return false;
        const auto itemRecord = types + ve::kItemTaskType * gta6::script::type::kStride;
        const auto itemBase = *reinterpret_cast<const std::uintptr_t*>(itemRecord + 0x20);
        if (!itemBase || *reinterpret_cast<const std::uint32_t*>(itemRecord + 0x1C) != ve::kItemTaskType ||
            *reinterpret_cast<const std::uint32_t*>(itemRecord + 0x34) != 0x8000002Fu ||
            *reinterpret_cast<const std::uint32_t*>(itemBase + 0x1C) != 0x8000002Eu) return false;
        *code = *reinterpret_cast<const std::uintptr_t*>(program + 0xE8);
        if (!*code) return false;
        std::memcpy(donor, reinterpret_cast<const void*>(*code + ve::kPedOffset), ve::kPedWrapper.size());
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// Last 256 bytes of the committed read-write view holding the program's end; they and at least 4 KiB
// before them must be zero. The program ends at the larger of its code end and its import table end.
bool SehVehicleTail(std::uintptr_t program, std::uintptr_t code, const std::uint8_t* bytes, std::size_t n,
                    std::uintptr_t* out) {
    __try {
        namespace ve = gta6::vehicle_experiment;
        const auto imports = *reinterpret_cast<const std::uintptr_t*>(program + gta6::script::program::kImports);
        const auto importCount = *reinterpret_cast<const std::uint32_t*>(program + gta6::script::program::kImportCount);
        std::uintptr_t last = code + ve::kCodeSize;
        if (imports > last && importCount < 4096) last = std::max(last, imports + importCount * 24u);
        MEMORY_BASIC_INFORMATION memory{};
        if (!VirtualQuery(reinterpret_cast<void*>(last), &memory, sizeof(memory)) || memory.State != MEM_COMMIT ||
            memory.Protect != PAGE_READWRITE) return false;
        const auto regionEnd = reinterpret_cast<std::uintptr_t>(memory.BaseAddress) + memory.RegionSize;
        const auto stub = regionEnd - 0x100;
        if (stub < last + 0x1000 || stub - code > UINT32_MAX) return false;
        const auto* p = reinterpret_cast<const std::uint8_t*>(stub - 0x1000);
        bool zero = true, ours = std::equal(bytes, bytes + n, reinterpret_cast<const std::uint8_t*>(stub));
        for (std::size_t i = 0; i < 0x1100 && !ours; ++i) zero = zero && p[i] == 0;
        if (!zero && !ours) return false;
        if (!ours) std::memcpy(reinterpret_cast<void*>(stub), bytes, n);
        *out = stub;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool VehicleStubOffset(std::uintptr_t program, std::uint32_t* offset) {
    namespace ve = gta6::vehicle_experiment;
    std::array<std::uint8_t, ve::kPedWrapper.size()> donor{};
    std::uintptr_t code = 0;
    if (!SehVehicleDonor(program, donor.data(), &code)) {
        SHVI_LOG("vehicle wrapper:program or task metadata validation failed");
        return false;
    }
    auto bytes = ve::BuildBlob(donor.data(), donor.size());
    if (!bytes) {
        SHVI_LOG("vehicle wrapper:donor bytecode differs from expected wrapper");
        return false;
    }
    struct Stub { std::uintptr_t code; std::uint32_t offset; };
    static std::mutex mutex;
    static std::unordered_map<std::uintptr_t, Stub> stubs;
    std::lock_guard lock(mutex);
    if (auto i = stubs.find(program); i != stubs.end() && i->second.code == code) {
        *offset = i->second.offset;
        return true;
    }
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    const auto granularity = static_cast<std::uintptr_t>(info.dwAllocationGranularity);
    const auto end = code + UINT32_MAX;
    auto candidate = (code + ve::kCodeSize + granularity - 1) & ~(granularity - 1);
    while (candidate < end && end - candidate >= info.dwPageSize) {
        MEMORY_BASIC_INFORMATION memory{};
        if (!VirtualQuery(reinterpret_cast<void*>(candidate), &memory, sizeof(memory))) break;
        if (memory.State == MEM_FREE) {
            void* stub = VirtualAlloc(reinterpret_cast<void*>(candidate), info.dwPageSize,
                                      MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
            if (stub) {
                const auto address = reinterpret_cast<std::uintptr_t>(stub);
                if (address < code || address - code > UINT32_MAX) {
                    VirtualFree(stub, 0, MEM_RELEASE);
                    return false;
                }
                std::memcpy(stub, bytes->data(), bytes->size());
                DWORD old = 0;
                if (!VirtualProtect(stub, info.dwPageSize, PAGE_READONLY, &old)) {
                    VirtualFree(stub, 0, MEM_RELEASE);
                    return false;
                }
                *offset = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(stub) - code);
                stubs[program] = {code, *offset}; // The VM may retain the bytecode, so keep it for the process.
                SHVI_LOG("vehicle wrapper:standalone wrapper offset 0x%X, original code unchanged", *offset);
                return true;
            }
        }
        const auto next = reinterpret_cast<std::uintptr_t>(memory.BaseAddress) + memory.RegionSize;
        if (next <= candidate || next > end) break;
        candidate = (next + granularity - 1) & ~(granularity - 1);
    }
    // Emulated guest memory reserves the whole window, so nothing is MEM_FREE. Fall back to the zero
    // tail of the committed view that ends the program (after its import table), far from its last byte.
    std::uintptr_t tail = 0;
    if (!SehVehicleTail(program, code, bytes->data(), bytes->size(), &tail)) {
        SHVI_LOG("vehicle wrapper:no free page near the code and no usable zero tail");
        return false;
    }
    *offset = static_cast<std::uint32_t>(tail - code);  // not cached: re-checked on every call
    SHVI_LOG("vehicle wrapper:wrapper in program tail at %p, offset 0x%X, original code unchanged",
             reinterpret_cast<void*>(tail), *offset);
    return true;
}

// --- ABI 1.9 native tasks: wrappers built like native.func_0044C5, kept in an arena near the program code ---
struct TaskProgram {
    std::uintptr_t code;
    std::uint32_t typeCount;
    std::uintptr_t types;
    bool obfuscated;
};
bool SehReadTaskProgram(std::uintptr_t program, TaskProgram* out) {
    __try {
        out->code = *reinterpret_cast<const std::uintptr_t*>(program + gta6::script::program::kCodeBase);
        out->typeCount = *reinterpret_cast<const std::uint32_t*>(program + gta6::script::program::kTypeCount);
        out->types = *reinterpret_cast<const std::uintptr_t*>(program + gta6::script::program::kTypes);
        out->obfuscated = (*reinterpret_cast<const std::uint8_t*>(program + gta6::script::program::kFlags + 1) & 1) != 0;
        return out->code && out->types && out->typeCount <= 0x100000;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// Index of the closed Task<T> record whose 64-bit hash is `hash`; -1 when none.
std::int64_t SehFindTaskType(const TaskProgram& tp, std::uint64_t hash) {
    __try {
        namespace nt = gta6::native_task;
        namespace ty = gta6::script::type;
        for (std::uint32_t i = 0; i < tp.typeCount; ++i) {
            const auto r = tp.types + static_cast<std::uintptr_t>(i) * ty::kStride;
            if (*reinterpret_cast<const std::uint64_t*>(r + ty::kShortHash) != hash) continue;
            const auto base = *reinterpret_cast<const std::uintptr_t*>(r + ty::kBase);
            if (*reinterpret_cast<const std::uint32_t*>(r + ty::kHandle) != i || !base ||
                *reinterpret_cast<const std::uint32_t*>(r + nt::kGenericBase) != nt::kTaskOfT ||
                *reinterpret_cast<const std::uint32_t*>(base + ty::kHandle) != nt::kTask) continue;
            return i;
        }
        return -1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
bool SehBytesEqual(std::uintptr_t at, const std::uint8_t* bytes, std::size_t n) {
    __try {
        return std::memcmp(reinterpret_cast<const void*>(at), bytes, n) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
std::uint64_t SehRead64(std::uintptr_t at) {
    __try {
        return *reinterpret_cast<const std::uint64_t*>(at);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
// A zero 2 KiB arena in the committed read-write view that ends the program, below the vehicle stub's 4 KiB.
bool SehTaskTail(std::uintptr_t program, std::uintptr_t code, std::uintptr_t* arena, std::size_t* size) {
    __try {
        const auto imports = *reinterpret_cast<const std::uintptr_t*>(program + gta6::script::program::kImports);
        const auto importCount = *reinterpret_cast<const std::uint32_t*>(program + gta6::script::program::kImportCount);
        const auto codeSize = *reinterpret_cast<const std::uint32_t*>(program + 0xF8);
        std::uintptr_t last = code + codeSize;
        if (imports > last && importCount < 4096) last = std::max(last, imports + importCount * 24u);
        MEMORY_BASIC_INFORMATION memory{};
        if (!VirtualQuery(reinterpret_cast<void*>(last), &memory, sizeof(memory)) || memory.State != MEM_COMMIT ||
            memory.Protect != PAGE_READWRITE) return false;
        const auto regionEnd = reinterpret_cast<std::uintptr_t>(memory.BaseAddress) + memory.RegionSize;
        const auto end = regionEnd - 0x1100;
        const auto start = end - 0x800;
        if (start < last + 0x1000 || end - code > UINT32_MAX) return false;
        const auto* p = reinterpret_cast<const std::uint8_t*>(start - 0x1000);
        for (std::size_t i = 0; i < 0x1800; ++i)
            if (p[i]) return false;
        *arena = start;
        *size = end - start;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
struct TaskArena {
    std::uintptr_t code = 0, base = 0;
    std::size_t size = 0, used = 0;
    bool page = false;
    std::unordered_map<std::string, std::uint32_t> stubs;  // wrapper bytes -> code offset
};
std::mutex g_taskMu;
std::unordered_map<std::uintptr_t, TaskArena> g_taskArenas;

bool OpenTaskArena(std::uintptr_t program, std::uintptr_t code, TaskArena* a) {
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    const auto granularity = static_cast<std::uintptr_t>(info.dwAllocationGranularity);
    const auto end = code + UINT32_MAX;
    auto candidate = (code + 0x1000000 + granularity - 1) & ~(granularity - 1);
    while (candidate < end && end - candidate >= info.dwPageSize) {
        MEMORY_BASIC_INFORMATION memory{};
        if (!VirtualQuery(reinterpret_cast<void*>(candidate), &memory, sizeof(memory))) break;
        if (memory.State == MEM_FREE) {
            void* stub = VirtualAlloc(reinterpret_cast<void*>(candidate), info.dwPageSize, MEM_COMMIT | MEM_RESERVE,
                                      PAGE_READONLY);
            if (stub) {
                const auto address = reinterpret_cast<std::uintptr_t>(stub);
                if (address < code || address + info.dwPageSize - code > UINT32_MAX) {
                    VirtualFree(stub, 0, MEM_RELEASE);
                    break;
                }
                *a = TaskArena{code, address, info.dwPageSize, 0, true, {}};
                SHVI_LOG("native task: wrapper page %p", stub);
                return true;
            }
        }
        const auto next = reinterpret_cast<std::uintptr_t>(memory.BaseAddress) + memory.RegionSize;
        if (next <= candidate || next > end) break;
        candidate = (next + granularity - 1) & ~(granularity - 1);
    }
    std::uintptr_t base = 0;
    std::size_t size = 0;
    if (!SehTaskTail(program, code, &base, &size)) return false;
    *a = TaskArena{code, base, size, 0, false, {}};
    SHVI_LOG("native task: wrappers in the program tail at %p", reinterpret_cast<void*>(base));
    return true;
}
// Code offset of the wrapper, placed once per program and re-checked on every call.
bool NativeTaskStub(std::uintptr_t program, std::uintptr_t code, const std::vector<std::uint8_t>& bytes,
                    std::uint32_t* offset) {
    std::lock_guard lock(g_taskMu);
    TaskArena& a = g_taskArenas[program];
    if (a.code != code) {
        a = TaskArena{};
        if (!OpenTaskArena(program, code, &a)) {
            a = TaskArena{};
            SHVI_LOG("native task: no free page near the code and no usable zero tail");
            return false;
        }
    }
    const std::string key(bytes.begin(), bytes.end());
    if (auto it = a.stubs.find(key); it != a.stubs.end()) {
        if (SehBytesEqual(code + it->second, bytes.data(), bytes.size())) {
            *offset = it->second;
            return true;
        }
        // After a load screen the program can keep its address while the wrappers in its tail are gone.
        // A tail that is zero again takes new wrappers. Any other content is refused and logged.
        const bool tail = !a.page;
        const std::uintptr_t at = code + it->second;
        a = TaskArena{};
        if (!tail || !OpenTaskArena(program, code, &a)) {
            a = TaskArena{};
            SHVI_LOG("native task: a wrapper was overwritten (%016llX at %p); refusing",
                     static_cast<unsigned long long>(SehRead64(at)), reinterpret_cast<void*>(at));
            return false;
        }
        SHVI_LOG("native task: the program was loaded again; placing the wrappers again");
    }
    const std::size_t step = (bytes.size() + 15) & ~std::size_t{15};
    if (a.used + step > a.size) {
        SHVI_LOG("native task: wrapper arena full");
        return false;
    }
    const auto at = a.base + a.used;
    DWORD old = 0;
    if (a.page && !VirtualProtect(reinterpret_cast<void*>(a.base), a.size, PAGE_READWRITE, &old)) return false;
    std::memcpy(reinterpret_cast<void*>(at), bytes.data(), bytes.size());
    if (a.page) VirtualProtect(reinterpret_cast<void*>(a.base), a.size, PAGE_READONLY, &old);
    a.used += step;
    *offset = static_cast<std::uint32_t>(at - code);
    a.stubs.emplace(key, *offset);
    return true;
}

// Linked programs by name hash, for ABI 1.6 script_function_call. Programs stay loaded for the session
// in this build; a relinked name replaces its entry.
std::mutex g_programsMu;
std::unordered_map<std::uint32_t, std::uintptr_t> g_programs;

void ProgramLinkDetour(void* program) {
    g_link.original(program);
    CensusProgram(program);
    {
        ProgramInfo pi{};
        if (ReadProgram(reinterpret_cast<std::uintptr_t>(program), &pi) && pi.valid) {
            std::lock_guard lock(g_programsMu);
            g_programs[pi.name] = reinterpret_cast<std::uintptr_t>(program);
        }
    }
    if (g_link.logged.fetch_add(1) >= kMaxInventoryLines) return;
    ProgramInfo i{};
    if (!ReadProgram(reinterpret_cast<std::uintptr_t>(program), &i)) {
        SHVI_LOG("gta6: script linked %p (unreadable)", program);
        return;
    }
    SHVI_LOG("gta6: script linked %p name 0x%08X code %p types %u imports %u patches %u%s%s", program, i.name,
             reinterpret_cast<void*>(i.code), i.types, i.imports, i.patches, i.obfuscated ? " obfuscated" : "",
             i.valid ? "" : " LAYOUT-MISMATCH");
}

bool InstallLinkHook(std::uintptr_t fn) {
    if (!fn || g_link.target) return false;
    MH_STATUS st = MH_Initialize();
    if (st != MH_OK && st != MH_ERROR_ALREADY_INITIALIZED) return false;
    void* original = nullptr;
    auto target = reinterpret_cast<void*>(fn);
    if (MH_CreateHook(target, reinterpret_cast<void*>(&ProgramLinkDetour), &original) != MH_OK) return false;
    g_link.original = reinterpret_cast<void (*)(void*)>(original);
    g_link.target = target;
    return MH_EnableHook(target) == MH_OK;
}

// --- native trace: read-only detours on chosen handlers (SHVI_TRACE_NATIVES) ---
// SHVI_TRACE_NATIVES=NAME,NAME,... detours those handlers and logs each call: the argument cells, the 32 bytes
// behind any cell that points into readable memory (script structs such as a stat id), and the return cells.
// The handler always runs unchanged. At most kTraceLines lines per native.
constexpr int kTraceSlots = 160, kTraceLines = 300, kTraceRangeLines = 40;
struct TraceSlot {
    std::string name;
    rage::ViNativeHandler original = nullptr;
    std::atomic<int> lines{0};
    int max = kTraceLines;
};
TraceSlot g_trace[kTraceSlots];

bool SehRead32(std::uint64_t p, std::uint8_t* out) {
    if (p < 0x10000 || p > 0x7FFFFFFFFFFFull) return false;
    __try {
        std::memcpy(out, reinterpret_cast<const void*>(p), 32);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void TraceCall(int slot, rage::ViNativeContext* c, bool after) {
    TraceSlot& t = g_trace[slot];
    if (!c || !c->args) return;
    std::string m = t.name + (after ? " ret" : " (");
    char b[160];
    std::uint32_t n = c->argCount < 8 ? c->argCount : 8;
    if (!after) {
        for (std::uint32_t i = 0; i < n; ++i) {
            std::snprintf(b, sizeof(b), "%s0x%llX", i ? ", " : "", static_cast<unsigned long long>(c->args[i]));
            m += b;
        }
        m += ")";
    } else if (c->ret && c->retCount) {
        std::snprintf(b, sizeof(b), " 0x%llX", static_cast<unsigned long long>(c->ret[0]));
        m += b;
    }
    for (std::uint32_t i = 0; i < n; ++i) {
        std::uint8_t d[32];
        if (!SehRead32(c->args[i], d)) continue;
        std::snprintf(b, sizeof(b), " | [%u]", i);
        m += b;
        for (int k = 0; k < 32; k += 4) {
            std::uint32_t w;
            std::memcpy(&w, d + k, 4);
            std::snprintf(b, sizeof(b), " %08X", w);
            m += b;
        }
    }
    SHVI_LOG("trace: %s", m.c_str());
}

template <int I>
void TraceDetour(rage::ViNativeContext* c) {
    TraceSlot& t = g_trace[I];
    bool log = t.lines.fetch_add(1) < t.max;
    if (log) TraceCall(I, c, false);
    t.original(c);
    if (log) TraceCall(I, c, true);
}

template <int... I>
constexpr std::array<rage::ViNativeHandler, sizeof...(I)> TraceDetours(std::integer_sequence<int, I...>) {
    return {&TraceDetour<I>...};
}

void InstallNativeTrace(const NativeTable& t, std::uintptr_t imageBase, std::size_t imageSize) {
    char buf[1024], rng[64];
    DWORD len = GetEnvironmentVariableA("SHVI_TRACE_NATIVES", buf, sizeof(buf));
    DWORD rlen = GetEnvironmentVariableA("SHVI_TRACE_RVA_RANGE", rng, sizeof(rng));
    if ((!len || len >= sizeof(buf)) && (!rlen || rlen >= sizeof(rng))) return;
    if (len >= sizeof(buf)) len = 0;
    static const auto detours = TraceDetours(std::make_integer_sequence<int, kTraceSlots>{});
    MH_STATUS st = MH_Initialize();
    if (st != MH_OK && st != MH_ERROR_ALREADY_INITIALIZED) return;
    std::string list(buf, len);
    // SHVI_TRACE_RVA_RANGE=0xLO-0xHI: every native of the table whose handler lies there, kTraceRangeLines each.
    if (rlen && rlen < sizeof(rng)) {
        unsigned long long lo = 0, hi = 0;
        if (std::sscanf(rng, "%llx-%llx", &lo, &hi) == 2)
            for (const auto& x : t.natives)
                if (x.rva >= lo && x.rva <= hi) {
                    if (!list.empty()) list += ',';
                    list += x.name;
                }
    }
    int slot = 0;
    std::size_t pos = 0;
    while (pos <= list.size() && slot < kTraceSlots) {
        std::size_t end = list.find(',', pos);
        std::string name = list.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
        pos = end == std::string::npos ? list.size() + 1 : end + 1;
        if (name.empty()) continue;
        const NativeEntry* e = nullptr;
        for (const auto& x : t.natives)
            if (x.name == name) e = &x;
        if (!e || !e->rva || e->rva >= imageSize) {
            SHVI_LOG("trace: %s not in the native table", name.c_str());
            continue;
        }
        auto target = reinterpret_cast<void*>(imageBase + e->rva);
        void* original = nullptr;
        g_trace[slot].name = name;
        if (MH_CreateHook(target, reinterpret_cast<void*>(detours[slot]), &original) != MH_OK ||
            MH_EnableHook(target) != MH_OK) {
            SHVI_LOG("trace: %s could not be detoured", name.c_str());
            continue;
        }
        g_trace[slot].original = reinterpret_cast<rage::ViNativeHandler>(original);
        if (pos > len + 1 || !len) g_trace[slot].max = kTraceRangeLines;
        SHVI_LOG("trace: %s detoured at rva 0x%X", name.c_str(), e->rva);
        ++slot;
    }
}

std::string ReadSmallFile(const std::wstring& path);
// --- write watch: a hardware breakpoint on one address (shvi\watch.txt) ---
// With SHVI_WATCH=1 a thread reads <exeDir>\shvi\watch.txt every second: a hex address arms debug register 0
// (write, 4 bytes) on every thread of the process, 0 disarms. Each write that hits is logged with the
// instruction's RVA, the value now there and up to 12 return addresses found on the stack inside the image
// (RVAs), so the native handler that led to it can be told. At most kWatchHits hits per address.
constexpr int kWatchHits = 40;
struct WatchHit {
    std::uint64_t rip, value, stack[12];
    int n;
};
struct WatchState {
    std::wstring file;
    std::uintptr_t imageBase = 0, imageSize = 0;
    std::atomic<std::uint64_t> addr{0};
    std::atomic<int> hits{0};
    WatchHit ring[kWatchHits];
    std::atomic<int> written{0}, logged{0};
};
WatchState g_watch;

LONG CALLBACK WatchHandler(EXCEPTION_POINTERS* e) {
    if (e->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP || !(e->ContextRecord->Dr6 & 1)) return EXCEPTION_CONTINUE_SEARCH;
    CONTEXT* c = e->ContextRecord;
    c->Dr6 = 0;
    int i = g_watch.hits.fetch_add(1);
    if (i < kWatchHits) {
        WatchHit& h = g_watch.ring[i];
        h.rip = c->Rip;
        h.value = 0;
        h.n = 0;
        __try {
            h.value = *reinterpret_cast<const std::uint32_t*>(g_watch.addr.load());
            auto* sp = reinterpret_cast<const std::uint64_t*>(c->Rsp);
            for (int k = 0; k < 512 && h.n < 12; ++k) {
                std::uint64_t v = sp[k];
                if (v > g_watch.imageBase && v < g_watch.imageBase + g_watch.imageSize) h.stack[h.n++] = v;
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
        g_watch.written.fetch_add(1);
    }
    return EXCEPTION_CONTINUE_EXECUTION;
}

void ArmAllThreads(std::uint64_t addr) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    THREADENTRY32 te{sizeof(te)};
    DWORD me = GetCurrentThreadId(), pid = GetCurrentProcessId();
    int armed = 0;
    for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
        if (te.th32OwnerProcessID != pid || te.th32ThreadID == me) continue;
        HANDLE t = OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT | THREAD_SUSPEND_RESUME, FALSE, te.th32ThreadID);
        if (!t) continue;
        if (SuspendThread(t) != DWORD(-1)) {
            CONTEXT c{};
            c.ContextFlags = CONTEXT_DEBUG_REGISTERS;
            if (GetThreadContext(t, &c)) {
                c.Dr0 = addr;
                c.Dr7 = addr ? (c.Dr7 & ~0xF0003ull) | 1ull | (1ull << 16) | (3ull << 18) : (c.Dr7 & ~0xF0003ull);
                if (SetThreadContext(t, &c)) ++armed;
            }
            ResumeThread(t);
        }
        CloseHandle(t);
    }
    CloseHandle(snap);
    static std::uint64_t lastLogged = ~0ull;
    if (addr != lastLogged) {
        lastLogged = addr;
        SHVI_LOG("watch: 0x%llX armed on %d threads", static_cast<unsigned long long>(addr), armed);
    }
}

DWORD WINAPI WatchThread(void*) {
    for (;;) {
        Sleep(1000);
        std::string txt = ReadSmallFile(g_watch.file);
        std::uint64_t a = txt.empty() ? 0 : std::strtoull(txt.c_str(), nullptr, 16);
        bool changed = a != g_watch.addr.load();
        if (changed) {
            g_watch.addr = a;
            g_watch.hits = 0;
            g_watch.written = 0;
            g_watch.logged = 0;
        }
        if (a || changed) ArmAllThreads(a);  // again each second: threads made since get it too
        int w = std::min(g_watch.written.load(), kWatchHits);
        for (int i = g_watch.logged.load(); i < w; ++i) {
            const WatchHit& h = g_watch.ring[i];
            std::string m;
            char b[64];
            for (int k = 0; k < h.n; ++k) {
                std::snprintf(b, sizeof(b), " 0x%llX", static_cast<unsigned long long>(h.stack[k] - g_watch.imageBase));
                m += b;
            }
            bool inImage = h.rip > g_watch.imageBase && h.rip < g_watch.imageBase + g_watch.imageSize;
            SHVI_LOG("watch: write #%d by %s0x%llX, value now %llu, stack%s", i + 1, inImage ? "rva " : "",
                     static_cast<unsigned long long>(inImage ? h.rip - g_watch.imageBase : h.rip),
                     static_cast<unsigned long long>(h.value), m.c_str());
        }
        g_watch.logged = w;
    }
}

void InstallWriteWatch(const std::wstring& exeDir, std::uintptr_t imageBase, std::size_t imageSize) {
    char v[8];
    DWORD len = GetEnvironmentVariableA("SHVI_WATCH", v, sizeof(v));
    if (!len || v[0] != '1') return;
    g_watch.file = exeDir + L"\\shvi\\watch.txt";
    g_watch.imageBase = imageBase;
    g_watch.imageSize = imageSize;
    AddVectoredExceptionHandler(1, &WatchHandler);
    CloseHandle(CreateThread(nullptr, 0, &WatchThread, nullptr, 0, nullptr));
    SHVI_LOG("watch: on, address read from shvi\\watch.txt");
}

// --- thread layout check: a read-only detour on script_call (TASKS T1.2) ---
// Logs the first threads the VM runs and whether they fit vi_script.h's
// thread layout (ThreadView::LooksValid). It reads, never writes, and only
// for the first kMaxThreadLines distinct threads.
using ScriptCallFn = std::int64_t (*)(void*, void*, std::uint32_t, const void*, void*, std::uint32_t);
struct CallHook {
    void* target = nullptr;
    ScriptCallFn original = nullptr;
    std::atomic<int> logged{0};
    std::atomic<std::uintptr_t> seen[32] = {};
    std::atomic<std::uint64_t> calls{0};  // T1.4: scripts resume through new script_calls, so this grows per frame
};
CallHook g_call;
constexpr int kMaxThreadLines = 32;

struct ThreadInfo {
    std::uintptr_t owner, statics, root, current;
    std::uint32_t depth;
    std::uint8_t state;
    std::size_t frames;
    bool valid;
};

// No C++ objects in here: __try can't coexist with unwinding in one frame.
bool ReadThread(std::uintptr_t t, ThreadInfo* out) {
    __try {
        gta6::script::ThreadView v(t);
        out->valid = v.LooksValid();
        out->owner = v.Owner();
        out->statics = v.Statics();
        out->root = v.RootProgram();
        out->state = v.State();
        out->depth = v.CallDepth();
        out->frames = out->valid ? v.FrameCount() : 0;
        out->current = out->valid ? v.CurrentProgram() : 0;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool FirstSighting(std::uintptr_t t) {
    for (auto& s : g_call.seen) {
        std::uintptr_t cur = s.load(std::memory_order_relaxed);
        if (cur == t) return false;
        if (cur == 0 && s.compare_exchange_strong(cur, t)) return true;
        if (cur == t) return false;
    }
    return false;  // table full: stop logging
}

void TickAfterScriptCall();
thread_local void* t_tickThread = nullptr;

// script_call's function reference: code offset, then the program (0x143DE1F10 reads [fn] and [fn+8]).
struct ScriptFnRef {
    std::uint32_t offset;
    std::uint32_t pad;
    std::uintptr_t program;
};
// No C++ objects in here: __try can't coexist with unwinding in one frame.
bool SehScriptCall(ScriptCallFn call, void* thread, ScriptFnRef* ref, std::uint32_t argc, const std::uint64_t* args,
                   std::uint64_t* ret, std::uint32_t retc) {
    __try {
        // The VM loop runs only while the thread's state byte (+0x10) is 1 (running). After the game's own
        // call it is 2 (returned), and a call made then does nothing and hands the arguments back (run 10).
        *(reinterpret_cast<std::uint8_t*>(thread) + 0x10) = 1;
        call(thread, ref, argc, args, ret, retc);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// --- script heaps (runs 13-17, Xbox ts 1794606036 only; addresses are RVAs of that build) ---
// The engine has three script heaps (pointers at 0x14ABC3C20 + 8*i). A thread's current one is TLS +5208
// (index, 4 = none) and +5232 (pointer). Every pooled script type has a region in a heap's table
// (+6104: count +72, 104-byte entries +80, key = pool id); allocating a type under a heap that has no
// region for it indexes past the table and faults (0x1406728F0). A worker thread at tick time has
// whichever heap its last job left, so a script function we call may allocate under the wrong one.
struct ScriptHeaps {
    std::uintptr_t imageBase = 0;
    int mode = -2;  // -2 off, -1 auto (the heap that holds most pool ids), 0..2 fixed
    static constexpr std::uintptr_t kHeapTable = 0xABC3C20, kPoolCount = 0x98C16EC, kPools = 0x98C16E8;
    static constexpr std::uintptr_t kEnter = 0x644B10, kLeave = 0x644920;  // (saved*, index) / (saved*)
};
ScriptHeaps g_heaps;
std::uintptr_t EngineTlsBlock();  // defined below
struct HeapProbe {
    std::uint32_t index = 4, pools = 0;
    std::uintptr_t current = 0, heap[3] = {};
    std::uint32_t count[3] = {}, keys[3] = {}, poolHits[3] = {};
};
bool SehProbeHeaps(std::uintptr_t base, std::uintptr_t tls, HeapProbe* o) {
    __try {
        o->index = *reinterpret_cast<const std::uint32_t*>(tls + 5208);
        o->current = *reinterpret_cast<const std::uintptr_t*>(tls + 5232);
        std::uint32_t pools = *reinterpret_cast<const std::uint32_t*>(base + ScriptHeaps::kPoolCount);
        if (pools > 4096) pools = 4096;
        o->pools = pools;
        for (int i = 0; i < 3; ++i) {
            std::uintptr_t h = *reinterpret_cast<const std::uintptr_t*>(base + ScriptHeaps::kHeapTable + 8 * i);
            o->heap[i] = h;
            if (!h) continue;
            std::uint32_t n = *reinterpret_cast<const std::uint32_t*>(h + 6104 + 72);
            std::uintptr_t e = *reinterpret_cast<const std::uintptr_t*>(h + 6104 + 80);
            o->count[i] = n;
            if (!e || n > 65536) continue;
            for (std::uint32_t j = 0; j < n; ++j) {
                std::uint32_t key = *reinterpret_cast<const std::uint32_t*>(e + 104ull * j);
                if (!key) continue;
                ++o->keys[i];
                for (std::uint32_t k = 0; k < pools; ++k)
                    if (*reinterpret_cast<const std::uint32_t*>(base + ScriptHeaps::kPools + 48ull * k + 8) == key) {
                        ++o->poolHits[i];
                        break;
                    }
            }
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
// Experiment (run 58): the engine keeps a creation task through a handle in the heap's handle table
// (+5512 free list, +5520 slots, +5532 stride, +5536 and +5552 bitmaps; slot = object | type << 56, type 1
// as written by 0x14192D3C0). Type 1 looks like a weak handle: the task is reclaimed after about 3 s. This
// finds the slot of `object` in `heap` and rewrites it as type 2, setting its bit in the second bitmap.
// mode 1: type byte only; mode 2: type byte and the +5552 bit. Returns the slot index, or -1.
int SehPinHandle(std::uintptr_t heap, std::uintptr_t object, int mode, std::uint64_t* raw, std::uint32_t* info) {
    __try {
        auto slots = *reinterpret_cast<const std::uintptr_t*>(heap + 5520);
        std::uint32_t stride = *reinterpret_cast<const std::uint32_t*>(heap + 5532);
        std::uint32_t cap = *reinterpret_cast<const std::uint32_t*>(heap + 5528);
        info[0] = stride; info[1] = cap; info[2] = *reinterpret_cast<const std::uint32_t*>(heap + 5568);
        if (!slots || !stride || stride > 64 || cap > 1u << 20) return -1;
        for (std::uint32_t i = 0; i < cap; ++i) {
            auto slot = reinterpret_cast<std::uint64_t*>(slots + static_cast<std::uintptr_t>(stride) * i);
            std::uint64_t v = *slot;
            // The script's reference is the object + 0x18 (pool header before it): the handle may hold either.
            std::uint64_t lo = v & 0x000000FFFFFFFFFFull;
            if (lo != (object & 0x000000FFFFFFFFFFull) && lo != ((object - 0x18) & 0x000000FFFFFFFFFFull)) continue;
            *raw = v;
            if ((v >> 56) == 1) {
                *slot = (v & 0x00FFFFFFFFFFFFFFull) | (2ull << 56);
                if (mode >= 2) {
                    auto strong = *reinterpret_cast<std::uintptr_t*>(heap + 5552);
                    if (strong) _InterlockedOr(reinterpret_cast<volatile long*>(strong + 4 * (i >> 5)), 1l << (i & 31));
                }
            }
            return static_cast<int>(i);
        }
        return -1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -2;
    }
}
// Copies up to `max` slots of a heap's handle table; returns how many (0 on any fault).
std::uint32_t SehSnapshotHandles(std::uintptr_t heap, std::uint64_t* out, std::uint32_t max) {
    __try {
        auto slots = *reinterpret_cast<const std::uintptr_t*>(heap + 5520);
        std::uint32_t stride = *reinterpret_cast<const std::uint32_t*>(heap + 5532);
        std::uint32_t cap = *reinterpret_cast<const std::uint32_t*>(heap + 5528);
        if (!slots || stride != 8) return 0;
        if (cap > max) cap = max;
        std::memcpy(out, reinterpret_cast<const void*>(slots), static_cast<std::size_t>(cap) * 8);
        return cap;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}
bool SehWriteSlot(std::uintptr_t heap, std::uint32_t index, std::uint64_t value) {
    __try {
        auto slots = *reinterpret_cast<const std::uintptr_t*>(heap + 5520);
        *reinterpret_cast<std::uint64_t*>(slots + 8ull * index) = value;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
// --- ABI 1.7 pins (2026-11-26, from the code; Xbox ts 1794606036 only) ---
// Each script heap has handle tables 64 bytes apart from +5512; a handle is 0x80000000 | heap << 28 |
// slot << 4 | table. Table 0 is weak: the async natives register their Task there (0x14192D3C0), so the
// runtime reclaims the task once no script refers to it (runs 18-22 and 58). Table 2 is what the engine
// uses to hold script objects from C++: 0x14381A110(holder, object) enters heap 2, allocates a table-2
// handle and registers it with the current script instance; 0x14205D410(holder) releases it (both seen
// on the three callback fields an engine object keeps, 0x141D0A430). A holder is 16 bytes:
// {handle, instance id, registration, second handle}.
struct ScriptPins {
    static constexpr std::uintptr_t kPin = 0x381A110, kUnpin = 0x205D410;
    static constexpr std::uint32_t kSlots = 256;
    struct alignas(16) Holder {
        std::uint32_t w[4];
    };
    Holder holders[kSlots] = {};
    bool used[kSlots] = {};
    std::mutex mu;
};
ScriptPins g_pins;
bool SehCurrentScriptInstance(std::uintptr_t tls, std::uintptr_t* out) {
    __try {
        *out = *reinterpret_cast<const std::uintptr_t*>(tls + 5240);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool SehPinObject(std::uintptr_t base, ScriptPins::Holder* h, std::uint64_t object) {
    __try {
        reinterpret_cast<char (*)(std::uint32_t*, std::uint64_t)>(base + ScriptPins::kPin)(h->w, object);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool SehUnpinObject(std::uintptr_t base, ScriptPins::Holder* h) {
    __try {
        reinterpret_cast<std::int64_t (*)(std::uint32_t*)>(base + ScriptPins::kUnpin)(h->w);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Ped creation gates (0x14115B2F0): a completed task with a null ped comes back when any fails. Diagnostic for
// the ped wrapper calls: the owning script instance (0x144F61E80, 0 = none or not allowed), the model info with
// and without the deny list (0x1400BF810; type at +153 & 7 must be 6), and the ped pool's two counters.
struct SpawnDiag {
    std::uint32_t owner = 0, typeChecked = 0xFF, typeAny = 0xFF, pool24 = 0, pool28 = 0;
    std::uintptr_t info = 0, infoAny = 0;
    // the owner check, step by step: TLS +5240 -> +8 -> id +840; registry lookup; state +836; vtable +88
    std::uint32_t id = 0, state = 0xFF;
    std::uintptr_t tlsObj = 0, inst = 0, mayCreate = 0;
    int mayCreateResult = -1;
};
bool SehSpawnDiag(std::uintptr_t base, std::uint64_t model, SpawnDiag* d) {
    __try {
        reinterpret_cast<char (*)(std::uint32_t*)>(base + 0x4F61E80)(&d->owner);
        reinterpret_cast<std::uint64_t (*)(std::uint32_t*)>(base + 0x4F61F00)(&d->id);
        d->tlsObj = *reinterpret_cast<const std::uintptr_t*>(EngineTlsBlock() + 5240);
        if (d->id) {
            d->inst = reinterpret_cast<std::uintptr_t (*)(std::uint32_t)>(base + 0x4F61F30)(d->id);
            if (d->inst) {
                d->state = *reinterpret_cast<const std::uint8_t*>(d->inst + 836);
                d->mayCreate = *reinterpret_cast<const std::uintptr_t*>(*reinterpret_cast<const std::uintptr_t*>(d->inst) + 88);
                if (d->mayCreate == base + 0x4870) d->mayCreateResult = 2;  // the default: allowed
                else d->mayCreateResult = reinterpret_cast<char (*)(std::uintptr_t)>(d->mayCreate)(d->inst) ? 1 : 0;
            }
        }
        std::uint32_t idx = 0;
        auto lookup = reinterpret_cast<std::uintptr_t (*)(std::uint64_t, std::uint32_t*, char)>(base + 0xBF810);
        d->info = lookup(model, &idx, 0);
        d->infoAny = lookup(model, &idx, 1);
        if (d->info) d->typeChecked = *reinterpret_cast<const std::uint8_t*>(d->info + 153) & 7;
        if (d->infoAny) d->typeAny = *reinterpret_cast<const std::uint8_t*>(d->infoAny + 153) & 7;
        auto pool = *reinterpret_cast<const std::uintptr_t*>(base + 0xAAD3CD0);
        if (pool) {
            d->pool24 = *reinterpret_cast<const std::uint32_t*>(pool + 24);
            d->pool28 = *reinterpret_cast<const std::uint32_t*>(pool + 28);
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Entity creation owner (2026-12-07). The ped creator asks the owning script of the calling thread
// (0x144F61E80: TLS +5240, the current script thread, -> its instance) whether it may create entities. The
// script whose call the menu ticks after answered no on 2026-12-06 (instance 10, may-create rva 0x4810 -> 0)
// and again on 2026-12-07 (instance 19): every ped was refused at once. Lending another thread's script
// object does not work (refused: instances are looked up per OS thread, run 2026-12-07 15:38). Instead, a
// refused creation asks for extra ticks after game calls whose own script may create (game scripts that do
// spawn people pass the check), like the story tick below; the trainer's retry then runs there. The same idea
// as ViceHook's "tick inside a game script". shvi\create_owner.txt "off" stops it.
bool g_createOwnerOn = true;
std::atomic<std::uint64_t> g_wantCreateUntilUs{0};
std::atomic<int> g_createLogged{0};
bool SehOwnerAllowed(std::uintptr_t base, std::uint32_t* id) {
    __try {
        std::uint32_t o = 0;
        reinterpret_cast<char (*)(std::uint32_t*)>(base + 0x4F61E80)(&o);
        *id = o;
        return o != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
std::uint64_t NowUs();

std::uint64_t g_snapBefore[3][8192], g_snapAfter[3][8192];
int g_pinMode = 0;  // shvi\pin_task.txt: 1 or 2

bool SehReadHeapIndex(std::uintptr_t tls, std::uint32_t* out) {
    __try {
        *out = *reinterpret_cast<const std::uint32_t*>(tls + 5208);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
// The call, under heap `index` when it is 0..2 (the engine's own enter/leave pair), else as is.
bool SehScriptCallInHeap(ScriptCallFn call, void* thread, ScriptFnRef* ref, std::uint32_t argc,
                         const std::uint64_t* args, std::uint64_t* ret, std::uint32_t retc, std::uintptr_t base,
                         int index) {
    alignas(16) std::uint32_t saved[16] = {};
    bool entered = false;
    bool ok = true;
    __try {
        if (index >= 0 && index < 3 && base) {
            reinterpret_cast<std::uint32_t* (*)(std::uint32_t*, std::uint32_t)>(base + ScriptHeaps::kEnter)(
                saved, static_cast<std::uint32_t>(index));
            entered = true;
        }
        *(reinterpret_cast<std::uint8_t*>(thread) + 0x10) = 1;
        call(thread, ref, argc, args, ret, retc);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
    }
    if (entered) {
        __try {
            reinterpret_cast<std::int64_t (*)(std::uint32_t*)>(base + ScriptHeaps::kLeave)(saved);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            ok = false;
        }
    }
    return ok;
}

std::int64_t ScriptCallDetour(void* thread, void* fn, std::uint32_t argc, const void* args, void* ret,
                              std::uint32_t retc) {
    auto t = reinterpret_cast<std::uintptr_t>(thread);
    g_call.calls.fetch_add(1, std::memory_order_relaxed);
    if (g_call.logged.load(std::memory_order_relaxed) < kMaxThreadLines && FirstSighting(t)) {
        g_call.logged.fetch_add(1);
        ThreadInfo i{};
        if (!ReadThread(t, &i)) {
            SHVI_LOG("gta6: script thread %p (unreadable)", thread);
        } else {
            SHVI_LOG("gta6: script thread %p state %u depth %u frames %zu owner %p statics %p root %p current %p%s",
                     thread, i.state, i.depth, i.frames, reinterpret_cast<void*>(i.owner),
                     reinterpret_cast<void*>(i.statics), reinterpret_cast<void*>(i.root),
                     reinterpret_cast<void*>(i.current), i.valid ? "" : " LAYOUT-MISMATCH");
        }
    }
    // Tick source: after the outermost script_call on a thread returns (scripts run through
    // script_call every frame; nested calls from inside a script are skipped).
    if (g_heaps.imageBase) {
        static std::atomic<std::uint32_t> seen{0};  // bit i: a game script_call arrived with heap index i
        std::uint32_t idx = 5;
        SehReadHeapIndex(EngineTlsBlock(), &idx);
        if (idx > 5) idx = 5;
        std::uint32_t bit = 1u << idx, old = seen.fetch_or(bit);
        if (!(old & bit)) SHVI_LOG("gta6: a game script_call arrived under script heap index %u (thread %p)", idx, thread);
    }
    thread_local int depth = 0;
    // Tick after the game's outermost call on this thread returns. Ticking just before it instead (inside
    // the engine's script scope) was tried in run 16: ordinary natives behave the same there and ped
    // creation still faults in the pooled allocator, so the proven placement stays.
    ++depth;
    std::int64_t r = g_call.original(thread, fn, argc, args, ret, retc);
    // A plugin's VM call can invoke another script while this thread is servicing
    // the outer tick. Keep its borrowed thread available for subsequent calls.
    if (--depth == 0 && !t_tickThread) {
        t_tickThread = thread;  // idle between the game's own calls: ABI 1.6 may run script functions on it
        TickAfterScriptCall();
        t_tickThread = nullptr;
    }
    return r;
}

bool InstallCallHook(std::uintptr_t fn) {
    if (!fn || g_call.target) return false;
    MH_STATUS st = MH_Initialize();
    if (st != MH_OK && st != MH_ERROR_ALREADY_INITIALIZED) return false;
    void* original = nullptr;
    auto target = reinterpret_cast<void*>(fn);
    if (MH_CreateHook(target, reinterpret_cast<void*>(&ScriptCallDetour), &original) != MH_OK) return false;
    g_call.original = reinterpret_cast<ScriptCallFn>(original);
    g_call.target = target;
    return MH_EnableHook(target) == MH_OK;
}

// --- the ped update job wait (live finding 2026-12-06) ---
// A native that moves an entity (SET_ENTITY_COORDS and the calls under it) first waits for the entity's
// update jobs: 0x14542C600 reads the job's state byte and, when it is not 0, sleeps on an event with no
// time limit. On a plugin tick that wait sometimes never ends: the job is queued behind the script update
// the tick itself runs in, the thread stays in WaitForSingleObject and the game's watchdog stops the game
// 30 s later (no-clip within seconds, about one plain teleport in fifty). Captured stack, innermost first:
// 0x140056A0D, 0x14542C600, 0x14095F276, 0x141A14471, 0x14183C013 ... SET_ENTITY_COORDS.
// On a plugin tick the wait is therefore bounded: poll the state for a short time, and when the job is
// still pending leave the native with an exception the invoker catches (going on without the wait crashed).
std::uint64_t NowUs();  // below, with the tick state
using JobWaitFn = char (*)(std::int64_t, std::int64_t, std::uint8_t);
JobWaitFn g_jobWaitOriginal = nullptr;
std::atomic<std::uint32_t> g_jobWaitPolled{0}, g_jobWaitSkipped{0};
constexpr std::uint64_t kJobWaitLimitUs = 20000;

// 0 the job is idle or finished within the limit, 1 still pending, 2 unreadable.
int SehPollJob(std::int64_t job, std::uint8_t which) {
    __try {
        const auto* state = reinterpret_cast<const volatile std::uint8_t*>(job + (which ^ 1u) + 197);
        if (*state == 0) return 0;
        const std::uint64_t until = NowUs() + kJobWaitLimitUs;
        do {
            SwitchToThread();
            if (*state == 0) return 0;
        } while (NowUs() < until);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 2; }
}

char JobWaitDetour(std::int64_t manager, std::int64_t job, std::uint8_t which) {
    if (!t_tickThread) return g_jobWaitOriginal(manager, job, which);  // the game's own callers
    const int pending = SehPollJob(job, which);
    if (pending != 1) return g_jobWaitOriginal(manager, job, which);
    const std::uint32_t n = g_jobWaitSkipped.fetch_add(1, std::memory_order_relaxed) + 1;
    if (n == 1 || n % 500 == 0)
        SHVI_LOG("gta6: an entity update job was still pending after %llu ms on a plugin tick; gave up the native instead of "
                 "waiting for ever (%u time(s))", static_cast<unsigned long long>(kJobWaitLimitUs / 1000), n);
    // Leave the native here: nothing below has changed the entity yet, the invoker catches this and reports
    // the call as failed, and the plugin tries again on a later frame.
    RaiseException(0xE0534856u, 0, 0, nullptr);
    return 0;
}

// The same question before the native runs, so the call can be left out with nothing started: the entity's
// update jobs for the current phase (0x14095F180 walks the same five slots) and their state bytes.
// 1 a job is pending, 0 none, -1 unreadable.
int SehEntityJobsPending(std::uintptr_t base, const void* entity) {
    __try {
        const auto e = reinterpret_cast<std::uintptr_t>(entity);
        const std::uint32_t id = *reinterpret_cast<const std::uint32_t*>(e + 156);
        const auto set = reinterpret_cast<std::uintptr_t (*)(std::uint32_t)>(base + 0x4D9FA40)(id);
        if (!set) return 0;
        const std::uint8_t phase = *reinterpret_cast<const volatile std::uint8_t*>(base + 0x9E40E88);
        for (int k = 25; k <= 29; ++k) {
            const std::uint8_t slot = *reinterpret_cast<const std::uint8_t*>(set + 6u * phase + k);
            if (slot == 30) continue;
            const auto job = *reinterpret_cast<const std::uintptr_t*>(set + 8u * slot + 160);
            if (job && *reinterpret_cast<const volatile std::uint8_t*>(job + 56 + 198) != 0) return 1;
        }
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

// SET_ENTITY_COORDS behind that question. While a job of the entity is pending the call is left out (the
// position stays as it was); callers that repeat the move every frame simply get it a few frames later.
using EntityResolveFn2 = void* (*)(const std::uint64_t* ref);
struct MoveGuard {
    std::uintptr_t base = 0;
    EntityResolveFn2 resolve = nullptr;
    NativeTarget real;
    std::atomic<std::uint32_t> left{0};
};
MoveGuard g_moveGuard;

bool SehMoveGuardBusy(rage::NativeCallContext* ctx) {
    __try {
        const auto* ref = reinterpret_cast<const std::uint64_t*>(ctx->args);
        if (!ref || ref[0] == 0) return false;
        const void* entity = g_moveGuard.resolve(ref);
        return entity && SehEntityJobsPending(g_moveGuard.base, entity) == 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// A move that was put off is kept and made at the start of a later tick, once the entity's jobs are done, so
// a single teleport is not lost. A newer move of the same entity replaces it; after 3 s it is dropped.
// Used on plugin ticks only, and those run one at a time.
struct PendingMove {
    bool used = false;
    std::uint32_t argc = 0;
    std::uint64_t args[12] = {};
    std::uint64_t deadlineUs = 0;
};
PendingMove g_pendingMoves[4];
std::uint32_t g_movesLater = 0, g_movesDropped = 0;
// Test switch (shvi/move_putoff_test.txt = N): the next N moves on plugin ticks are put off as if a job were
// pending, so the replay below can be checked in a running game.
std::atomic<int> g_forcePutOff{0};

bool SehCopyMove(const rage::NativeCallContext* ctx, PendingMove* out) {
    __try {
        if (ctx->argCount < 2 || ctx->argCount > std::size(out->args)) return false;
        std::memcpy(out->args, ctx->args, ctx->argCount * sizeof(std::uint64_t));
        out->argc = ctx->argCount;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void ForgetPendingMove(std::uint64_t lo, std::uint64_t hi) {
    for (PendingMove& p : g_pendingMoves)
        if (p.used && p.args[0] == lo && p.args[1] == hi) p.used = false;
}
bool SehReadRef(const rage::NativeCallContext* ctx, std::uint64_t* lo, std::uint64_t* hi) {
    __try {
        const auto* a = reinterpret_cast<const std::uint64_t*>(ctx->args);
        if (!a || ctx->argCount < 2) return false;
        *lo = a[0];
        *hi = a[1];
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool MoveGuardLeaveOut(rage::NativeCallContext* ctx) {
    if (!t_tickThread) return false;
    std::uint64_t lo = 0, hi = 0;
    const bool haveRef = SehReadRef(ctx, &lo, &hi);
    bool forced = false;
    if (g_forcePutOff.load(std::memory_order_relaxed) > 0) forced = g_forcePutOff.fetch_sub(1, std::memory_order_relaxed) > 0;
    if (!forced && !SehMoveGuardBusy(ctx)) {
        if (haveRef) ForgetPendingMove(lo, hi);  // this newer move goes through now
        return false;
    }
    const std::uint32_t n = g_moveGuard.left.fetch_add(1, std::memory_order_relaxed) + 1;
    if (n == 1 || n % 200 == 0)
        SHVI_LOG("gta6: SET_ENTITY_COORDS put off while an update job of the entity is pending (%u time(s), %u made "
                 "later, %u dropped)", n, g_movesLater, g_movesDropped);
    if (haveRef) {
        PendingMove* slot = nullptr;
        for (PendingMove& p : g_pendingMoves)
            if (p.used && p.args[0] == lo && p.args[1] == hi) slot = &p;
        for (PendingMove& p : g_pendingMoves)
            if (!slot && !p.used) slot = &p;
        if (!slot) slot = &g_pendingMoves[0];
        PendingMove m;
        if (SehCopyMove(ctx, &m)) {
            m.used = true;
            m.deadlineUs = NowUs() + 3000000;
            *slot = m;
        }
    }
    return true;
}

std::uint32_t MarkNativeLock();
void RestoreNativeLock(std::uint32_t depth);
bool SehCallRealMove(rage::NativeCallContext* ctx) {
    __try {
        if (g_moveGuard.real.handler) g_moveGuard.real.handler(ctx);
        else g_moveGuard.real.thunk(g_moveGuard.real.fn, ctx);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// At the start of a plugin tick: make the moves that were put off, where the entity is free now.
void MakePendingMoves() {
    if (!g_moveGuard.real.Valid()) return;
    for (PendingMove& p : g_pendingMoves) {
        if (!p.used) continue;
        if (NowUs() > p.deadlineUs) {
            p.used = false;
            ++g_movesDropped;
            continue;
        }
        std::uint64_t ret[4] = {};
        rage::NativeCallContext ctx{};
        ctx.ret = ret;
        ctx.args = p.args;
        ctx.argCount = p.argc;
        if (SehMoveGuardBusy(&ctx)) continue;
        p.used = false;
        const std::uint32_t mark = MarkNativeLock();
        if (SehCallRealMove(&ctx)) {
            if (++g_movesLater <= 3 || g_movesLater % 50 == 0)
                SHVI_LOG("gta6: a SET_ENTITY_COORDS that was put off has been made (%u so far)", g_movesLater);
        }
        else RestoreNativeLock(mark);
    }
}
void MoveGuardHandler(rage::NativeCallContext* ctx) {
    if (!MoveGuardLeaveOut(ctx)) g_moveGuard.real.handler(ctx);
}
void MoveGuardThunk(void* fn, rage::NativeCallContext* ctx) {
    if (!MoveGuardLeaveOut(ctx)) g_moveGuard.real.thunk(fn, ctx);
}

// SET_ENTITY_COORDS_NO_OFFSET behind the same question (2026-12-09: no-clip and Fly move with it every frame;
// without this the job wait above was left by exception about 50 times a second and the game crashed within
// seconds). A move asked for while a job is pending is simply left out: the next frame moves again.
NativeTarget g_noOffsetReal;
std::atomic<std::uint32_t> g_noOffsetLeft{0};
bool NoOffsetLeaveOut(rage::NativeCallContext* ctx) {
    if (!t_tickThread || !SehMoveGuardBusy(ctx)) return false;
    const std::uint32_t n = g_noOffsetLeft.fetch_add(1, std::memory_order_relaxed) + 1;
    if (n == 1 || n % 500 == 0)
        SHVI_LOG("gta6: SET_ENTITY_COORDS_NO_OFFSET left out while an update job of the entity is pending (%u time(s))", n);
    return true;
}
void NoOffsetHandler(rage::NativeCallContext* ctx) {
    if (!NoOffsetLeaveOut(ctx)) g_noOffsetReal.handler(ctx);
}
void NoOffsetThunk(void* fn, rage::NativeCallContext* ctx) {
    if (!NoOffsetLeaveOut(ctx)) g_noOffsetReal.thunk(fn, ctx);
}

bool InstallJobWaitHook(std::uintptr_t fn) {
    if (!fn || g_jobWaitOriginal) return false;
    MH_STATUS st = MH_Initialize();
    if (st != MH_OK && st != MH_ERROR_ALREADY_INITIALIZED) return false;
    void* original = nullptr;
    auto target = reinterpret_cast<void*>(fn);
    if (MH_CreateHook(target, reinterpret_cast<void*>(&JobWaitDetour), &original) != MH_OK) return false;
    g_jobWaitOriginal = reinterpret_cast<JobWaitFn>(original);
    return MH_EnableHook(target) == MH_OK;
}

// --- tick: after the outermost script_call (live finding 2026-11-24) ---
// script_mgr_update (0x1429DFAF0) turned out to be a skeleton *init* function (it switches on
// the init mode: 1 core, 8 session), so it never runs per frame. Scripts do run through
// script_call every frame, on the game's script thread.
struct ViHook {
    GameProfile::TickFn tick = nullptr;
    gta6::TickGate gate{15000};  // >= 15 ms apart: scripts call script_call many times a frame
    gta6::ThreadContextMode threadMode = gta6::ThreadContextMode::None;  // T2.7, shvi\thread_context.txt
    gta6::ThreadContextEngine threadEngine;
};
ViHook g_vi;
// The thread the last plugin tick ran on (g_vi.gate's pin), readable from the fence detour.
std::atomic<std::uint32_t> g_tickThreadId{0};

// The fence's signature is not confirmed (its prologue saves 8 registers, so it may take
// arguments). The detour passes the four integer argument registers and rax through, so the
// original sees what its caller passed and the caller gets its return value back.
using PhysicsFence = std::uintptr_t (*)(std::uintptr_t, std::uintptr_t, std::uintptr_t, std::uintptr_t);
PhysicsFence originalPhysicsFence{};
void* physicsFenceTarget{};
void* resolvedPhysicsFence{};

void PostPhysicsTick() {
    // Natives only on the pinned script tick thread: the fence also runs on physics/worker threads,
    // whose engine TLS holds no script thread. Same thread as the tick, so no lock is shared with it.
    if (GetCurrentThreadId() != g_tickThreadId.load(std::memory_order_acquire)) return;
    const auto hook = g_postPhysicsHook.load(std::memory_order_acquire);
    if (!hook) return;
    gta6::ScopedScriptThread ctx(g_vi.threadMode, g_vi.threadEngine);
    hook();
}

std::uintptr_t PhysicsFenceDetour(std::uintptr_t a, std::uintptr_t b, std::uintptr_t c, std::uintptr_t d) {
    const std::uintptr_t r = originalPhysicsFence(a, b, c, d);
    PostPhysicsTick();
    return r;
}

// gs:[58h] is the TLS array; slot 0 is the engine's TLS block (script_instance_get,
// script_call: mov rax, gs:58h; mov rax, [rax]).
// Under a host that emulates the title's TLS (VIctory), every `mov rax, gs:[58h]` in the image is rewritten
// to `call thunk` + a 4-byte nop, and gs:[58h] of the real thread is the HOST's TLS array: reading it gave
// index 0 / pointer 0 in run 17 and crashed the scope mode in run 15. When the rewritten form is seen at a
// known site, the thunk it calls is used instead (it returns the title's TLS array in rax).
using TlsArrayThunk = std::uintptr_t (*)();
TlsArrayThunk g_tlsArrayThunk = nullptr;
void ResolveTlsThunk(std::uintptr_t siteWithGsRead) {  // address of the 9-byte read
    if (!siteWithGsRead) return;
    auto b = reinterpret_cast<const std::uint8_t*>(siteWithGsRead);
    if (b[0] != 0xE8) return;  // 65 48 8B 04 25 58 00 00 00 on real hardware
    std::int32_t rel;
    std::memcpy(&rel, b + 1, 4);
    g_tlsArrayThunk = reinterpret_cast<TlsArrayThunk>(siteWithGsRead + 5 + rel);
}
std::uintptr_t EngineTlsBlock() {
    auto arr = reinterpret_cast<const std::uintptr_t*>(g_tlsArrayThunk ? g_tlsArrayThunk() : __readgsqword(0x58));
    return arr ? arr[0] : 0;
}

// T2.8: UI_DISABLE_MENU_CONTROLS, once DISABLE_CONTROL_ACTION is bound from the native table.
rage::ViNativeHandler g_disableControlAction = nullptr;
class Gta6Controls final : public draw::Platform {
public:
    void DisableMenuControls() override { gta6::DisableControls(g_disableControlAction); }
    // While the menu has the pointer: the weapon wheel's mouse-wheel steps stay away from the game. Mouse
    // look is let go by larp itself (shvi_menu_wants_pointer); a controller keeps its camera.
    std::uint64_t Mouse(bool want) override {
        if (want) gta6::DisableControls(g_disableControlAction, 0, gta6::kMouseControls);
        return uiwin::PollMouse(want);
    }
    std::string ResolveImage(std::string_view relative) override { return uiwin::ResolveImage(relative); }
};
Gta6Controls g_controls;
void UiDisableTypingControls() { gta6::DisableControls(g_disableControlAction, 0, gta6::kTypingControls); }
void UiDisablePadControls() { gta6::DisableControls(g_disableControlAction, 0, gta6::kPadMenuControls); }

// The lock the native handlers take (vi_native_lock.h), read from their code when the table is bound. After
// a handler faults the thread still holds it; RestoreNativeLock releases it back to the depth before the call.
gta6::native_lock::Lock g_nativeLock;
bool SehCopyCode(std::uintptr_t fn, std::uint8_t* out, std::size_t n) {
    __try {
        std::memcpy(out, reinterpret_cast<const void*>(fn), n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool ParseHandlerLock(std::uintptr_t fn, gta6::native_lock::Site* out) {
    std::uint8_t code[160];
    if (!SehCopyCode(fn, code, sizeof code)) return false;
    auto s = gta6::native_lock::ParseHandler(code, sizeof code, fn);
    if (!s) return false;
    *out = std::move(*s);
    return true;
}
std::uint32_t MarkNativeLock() {
    return g_nativeLock.lock ? gta6::native_lock::Depth(reinterpret_cast<const void*>(g_nativeLock.lock), GetCurrentThreadId()) : 0;
}
int SehReleaseNativeLock(std::uint32_t depth) {
    int released = 0;
    __try {
        auto release = reinterpret_cast<void (*)(void*)>(g_nativeLock.release);
        void* lock = reinterpret_cast<void*>(g_nativeLock.lock);
        while (released < 64 && gta6::native_lock::Depth(lock, GetCurrentThreadId()) > depth) {
            release(lock);
            ++released;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
    return released;
}
void RestoreNativeLock(std::uint32_t depth) {
    if (!g_nativeLock.Valid()) return;
    const std::uint32_t owner = gta6::native_lock::Owner(reinterpret_cast<const void*>(g_nativeLock.lock));
    const int released = SehReleaseNativeLock(depth);
    SHVI_LOG("gta6: native lock after the fault: owner %u, this thread %lu, depth before the call %u, released %d", owner,
             GetCurrentThreadId(), depth, released);
}

std::uint64_t NowUs() {
    static LARGE_INTEGER freq = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return f; }();
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return static_cast<std::uint64_t>(c.QuadPart) * 1000000ull / static_cast<std::uint64_t>(freq.QuadPart);
}

// The registration service belongs to the main story VM. Request one tick on its
// thread if the menu was opened on another worker. Keep regular menu ticks alive.
constexpr std::uint32_t kMainStory = 0x5B5EEFFEu;
std::atomic<bool> g_wantStoryTick{false};

// Ped creation needs a script instance that may own entities (0x144F61E80 gives its id, 0 when the instance the
// engine is running on this thread has none or may not). Which instance that is depends on the script_call the
// tick follows. When a creation finds none, it asks for one extra tick after a script_call that has one.
// (Following such calls with every tick was tried on 2026-12-06: they come in bursts with gaps of one to two
// seconds, so ticks became irregular. Regular ticks stay with the pinned-thread gate.)
std::atomic<bool> g_wantOwnerTick{false};
std::uintptr_t g_ownerCheckBase = 0;  // image base on the build whose owner check is known, else 0
bool SehOwnerMayCreate() {
    if (!g_ownerCheckBase) return true;
    __try {
        std::uint32_t owner = 0;
        reinterpret_cast<char (*)(std::uint32_t*)>(g_ownerCheckBase + 0x4F61E80)(&owner);
        return owner != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool IsMainStoryTick() {
    __try {
        const auto t = reinterpret_cast<std::uintptr_t>(t_tickThread);
        const auto root = t ? gta6::script::ThreadView(t).RootProgram() : 0;
        return root && gta6::script::ProgramView(root).NameHash() == kMainStory;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool IsStoryObject(std::uintptr_t object, std::uint32_t program, std::uint32_t typeIndex) {
    if (!object) return false;
    const auto type = *reinterpret_cast<const std::uintptr_t*>(object);
    if (!type) return false;
    const auto owner = *reinterpret_cast<const std::uintptr_t*>(type + 0x50);
    if (!owner || gta6::script::ProgramView(owner).NameHash() != program ||
        gta6::script::ProgramView(owner).TypeCount() <= typeIndex) return false;
    const auto types = *reinterpret_cast<const std::uintptr_t*>(owner + 0x30);
    return type == types + typeIndex * 136ull;
}

std::uint32_t JasonVehicleItemSerial(std::uintptr_t item) {
    __try {
        // The vehicle inventory detail returned by the engine has type 0x7bee
        // in 08D17348 (48391B87 local type 0x972). Payload follows its type pointer.
        if (!IsStoryObject(item, 0x48391B87u, 0x972)) return 0;
        const auto* data = reinterpret_cast<const std::uint32_t*>(item + sizeof(std::uintptr_t));
        // Jason's or Lucia's (MaluX 2026-12-15: Lucia's personal vehicle through the same service)
        return (data[2] == 0x072B3FF4u || data[2] == 0xD058819Fu) && (data[7] & (1u << 11)) ? data[3] : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

std::uint64_t JasonVehicleService() {
    if (!IsMainStoryTick()) {
        g_wantStoryTick.store(true, std::memory_order_relaxed);
        return 1;  // Wait for the owning thread. Nothing retained across callbacks.
    }
    __try {
        const auto cell = gta6::script::StaticAddress(reinterpret_cast<std::uintptr_t>(t_tickThread),
                                                       0x08D17348u, 0x4868);
        const auto services = cell ? *reinterpret_cast<const std::uintptr_t*>(cell) : 0;
        if (!IsStoryObject(services, 0xC3607FD5u, 0x41A)) return 0;
        const auto manager = *reinterpret_cast<const std::uintptr_t*>(services + 0x58);
        if (!IsStoryObject(manager, 0x0E8E47D1u, 0x4D1)) return 0;
        const std::uint32_t hero = *reinterpret_cast<const std::uint32_t*>(manager + 0x124);
        return hero == 0x072B3FF4u || hero == 0xD058819Fu ? manager : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}


// From VIctoryTrainer 2.1.5 (Keel62155, GPL-3.0-or-later), Z-ROX by KLVS and contributors (GPL-3.0-or-later).
// VIctoryTrainer 2.1.2: what Z-ROX's waypoint teleport reads, exposed as two VI natives. The sites
// come from Z-ROX's layout for Xbox 1.0.2.1 (crates/zrox-layout/src/game.rs: WAYPOINT_MGR_READ,
// HEIGHTMAP_HEIGHT). Each is bound only when its first bytes match Z-ROX's signature, so another
// build leaves the natives unbound. The ground probe Z-ROX uses (GROUND_Z, 0x019AFE80) is what
// GET_GROUND_Z_AND_NORMAL_FOR_3D_COORD's handler calls, so the trainer uses that native for it.
namespace zrox {
constexpr std::uint32_t kWaypointMgrRead = 0x00D8A760;  // mov rax, [rip+X]; ret
constexpr std::uint8_t kWaypointMgrReadSig[] = {0x48, 0x8B, 0x05, 0x01, 0x1B, 0x77, 0x06, 0xC3};
constexpr std::uint32_t kHeightMapHeight = 0x04E78810;  // float HeightMap_GetHeight(float x, float y)
constexpr std::uint8_t kHeightMapHeightSig[] = {0x56, 0x57, 0x53, 0x48, 0x81, 0xEC, 0x80, 0x00, 0x00, 0x00, 0xC5, 0x78,
                                                0x29, 0x54, 0x24, 0x70, 0xC5, 0x78, 0x29, 0x4C, 0x24, 0x60, 0xC5, 0x78};
// WaypointMgr slot 0 (the player's map waypoint): blip pointer (0 = none), "set" flag, world x and y.
constexpr std::size_t kWaypointBlip = 0x08, kWaypointSetFlag = 0x2E, kWaypointX = 0x14, kWaypointY = 0x18;

std::uintptr_t g_waypointMgr = 0;  // address of the global that holds WaypointMgr*
float (*g_heightMap)(float, float) = nullptr;

bool SehBytesMatch(std::uintptr_t at, const std::uint8_t* sig, std::size_t n) {
    __try {
        return std::memcmp(reinterpret_cast<const void*>(at), sig, n) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool SehCopyBytes(std::uintptr_t at, std::uint8_t* out, std::size_t n) {
    __try {
        std::memcpy(out, reinterpret_cast<const void*>(at), n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// 2.1.5: a site that differs is logged with the bytes found there, so a runtime that rewrites game code in
// memory (the file on disk matches) shows which site and how.
std::uintptr_t Site(const pe::Region& image, std::uint32_t rva, const std::uint8_t* sig, std::size_t n) {
    const std::uintptr_t at = image.begin + rva;
    if (image.Contains(at, n) && SehBytesMatch(at, sig, n)) return at;
    std::uint8_t got[32] = {};
    char hex[3 * 32 + 1] = {};
    const std::size_t m = n < 32 ? n : 32;
    if (image.Contains(at, m) && SehCopyBytes(at, got, m)) {
        for (std::size_t i = 0; i < m; ++i) std::snprintf(hex + 3 * i, 4, "%02X ", got[i]);
        SHVI_LOG("gta6: site 0x%08X differs (%zu bytes checked): found %s", rva, n, hex);
    } else {
        SHVI_LOG("gta6: site 0x%08X differs: outside the image or unreadable", rva);
    }
    return 0;
}

// bool VI_GET_WAYPOINT(float* x, float* y): Z-ROX's engine::waypoint().
bool SehReadWaypoint(float* x, float* y) {
    __try {
        const std::uintptr_t m = *reinterpret_cast<const std::uintptr_t*>(g_waypointMgr);
        if (!m) return false;
        if (*reinterpret_cast<const std::uintptr_t*>(m + kWaypointBlip) == 0 &&
            *reinterpret_cast<const std::uint8_t*>(m + kWaypointSetFlag) == 0)
            return false;
        *x = *reinterpret_cast<const float*>(m + kWaypointX);
        *y = *reinterpret_cast<const float*>(m + kWaypointY);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool Waypoint(float* x, float* y) {
    if (!g_waypointMgr || !x || !y) return false;
    float wx = 0.0f, wy = 0.0f;
    if (!SehReadWaypoint(&wx, &wy) || !std::isfinite(wx) || !std::isfinite(wy)) return false;
    *x = wx;
    *y = wy;
    return true;
}

// float VI_GET_TERRAIN_HEIGHT(float x, float y): Z-ROX's engine::terrain_height(), the height map,
// which is there even where collision is not loaded. 0 when unknown.
float SehHeightMap(float x, float y) {
    __try {
        return g_heightMap(x, y);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0.0f; }
}
float TerrainHeight(float x, float y) {
    if (!g_heightMap || !std::isfinite(x) || !std::isfinite(y)) return 0.0f;
    const float h = SehHeightMap(x, y);
    return std::isfinite(h) ? h : 0.0f;
}

// ---------------------------------------------------------------------------------------------
// VIctoryTrainer 2.1.3: Z-ROX's weapon giving (crates/zrox/src/game.rs Player::give_weapon and the
// arming step, crates/zrox-rt/src/engine.rs weapon_items / add_weapon_item / find_item / draw_item,
// crates/zrox-layout/src/game.rs for the sites and offsets), for Xbox 1.0.2.1 (PE 1794606036).
// The weapon goes into the player's inventory the way a pickup puts it there; once the item shows
// up it is drawn into the right hand. Every site below is bound only when all of their first bytes
// match Z-ROX's signatures (checked read-only against game_scarlett_master.exe on 2026-12-06), and
// every game read and call runs inside an SEH guard.
namespace weapons {
struct SiteSig {
    std::uint32_t rva;
    std::uint8_t sig[24];
    std::size_t n;
};
// Z-ROX layout names in the comments.
constexpr SiteSig kFindPlayerPed{0x004B0330, {0x84, 0xC9, 0x75, 0x08, 0x48, 0x8B, 0x05, 0xFD, 0x6A, 0x6A, 0x0A, 0xC3}, 12};  // FIND_PLAYER_PED
constexpr SiteSig kItemDefRegistryRead{0x03339ED9, {0x48, 0x8B, 0x05, 0xC0, 0xD6, 0x87, 0x07}, 7};  // ITEMDEF_REGISTRY_READ
constexpr SiteSig kItemDefFind{0x00B1ED80, {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x89, 0xD6, 0x48, 0x89, 0xCF, 0xE8, 0x80, 0xFB, 0xE1, 0xFF}, 16};
constexpr SiteSig kItemDefNameLabel{0x03061EF0, {0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x44, 0x89, 0xC3, 0x48, 0x89,
                                                 0xD7, 0x89, 0xCE, 0x89, 0x0A, 0xE8, 0x0A, 0xCA, 0x8D, 0xFD, 0x84, 0xC0}, 24};
constexpr SiteSig kTextGetString{0x010FBF80, {0x48, 0x83, 0xEC, 0x28, 0x41, 0x89, 0xD0, 0x89, 0xCA, 0x48, 0x8D, 0x4C,
                                              0x24, 0x20, 0x48, 0xB8, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF}, 24};
constexpr SiteSig kWeaponInfoFind{0x00081790, {0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x28, 0x85, 0xC9, 0x0F}, 16};
constexpr SiteSig kInventoryGet{0x050AB0D0, {0x48, 0x83, 0xEC, 0x28, 0xE8, 0x17, 0x00, 0x00, 0x00, 0x48, 0x85, 0xC0, 0x74, 0x09, 0x48, 0x8B}, 16};
constexpr SiteSig kInvCanAddWeapon{0x02EC72C0, {0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x48,
                                                0x8B, 0x6A, 0x20, 0x48, 0x89, 0xCE, 0x48, 0x8B, 0x0D, 0xC7, 0x02, 0xCF}, 24};
constexpr SiteSig kInvAddWeapon{0x02EE4C60, {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53, 0x48, 0x81, 0xEC, 0xD8}, 16};
constexpr SiteSig kInvFindItemByDef{0x01AEEB20, {0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x81, 0xEC, 0xD0, 0x00, 0x00, 0x00, 0x48, 0x89, 0xD6}, 16};
constexpr SiteSig kEntityToScriptHandle{0x002A6520, {0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x38, 0xC5, 0xF8, 0x57, 0xC0, 0x48, 0x89, 0xD6}, 16};
constexpr SiteSig kPedSetWeaponsEnabled{0x04AA44C0, {0x53, 0x48, 0x83, 0xEC, 0x30, 0x48, 0x8B, 0x01, 0x48, 0x8B, 0x49, 0x08, 0x48, 0x89, 0x44, 0x24}, 16};
constexpr SiteSig kPedWeaponMgrComponent{0x04F3A1D0, {0x89, 0xC8, 0x25, 0x00, 0x00, 0x3E, 0x00, 0x3D, 0x00, 0x00, 0x06, 0x00, 0x75, 0x3A, 0x81, 0xE1}, 16};
constexpr SiteSig kEquipComponent{0x050E1520, {0x89, 0xC8, 0x25, 0x00, 0x00, 0x3E, 0x00, 0x3D, 0x00, 0x00, 0x06, 0x00, 0x75, 0x3A, 0x81, 0xE1}, 16};
constexpr SiteSig kEquipRequest{0x00532B80, {0x48, 0x83, 0xEC, 0x68, 0xC4, 0xC1, 0x7C, 0x10, 0x01, 0x48, 0x8D, 0x44, 0x24, 0x30, 0xC5, 0xFC}, 16};
constexpr SiteSig kEquipInventoryWeapon{0x04AA3160, {0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x48, 0x48, 0x85, 0xC9}, 16};

// Z-ROX layout constants.
constexpr std::size_t kEntityId = 0x9C;                       // entity::ID
constexpr std::size_t kItemDefEntries = 0x58, kItemDefCount = 0x60, kItemDefEntrySize = 104, kItemDefEntryRec = 8;
constexpr std::size_t kItemDefRecHash = 0x08, kItemDefRecType = 0x10;
constexpr std::uint32_t kItemTypeWeapon = 0xE68A4A98u;        // joaat("weapon")
constexpr std::uint32_t kHiddenWeapons[] = {0x86C4F67Du, 0x06210773u, 0x38586BE1u};  // HIDDEN_WEAPONS
constexpr std::size_t kWeaponInfoData = 0x10, kWeaponDataGroup = 0x2C;
constexpr std::size_t kInvQuery = 0x190, kInvContainer = 0x10, kMapGroupCount = 0x60, kMapGroups = 0x68, kMapGroupSize = 400;
constexpr std::size_t kItemKey = 0x20, kItemDef = 0x38, kDefHash = 0x08;
constexpr std::size_t kGiveReqSize = 0x88, kGiveWeaponHash = 0x64, kGiveReason = 0x70, kGiveAmmo = 0x74, kGiveSlotHint = 0x78;
constexpr std::uint32_t kSlotNone = 0xA1212100u, kReasonPickup = 0xBC93F7C8u;
constexpr std::size_t kCallbackSize = 0x70, kEquipReqSize = 0x30, kEquipTarget = 0x10;
constexpr std::size_t kWeaponMgrEnabled = 0x1454, kWeaponMgrEquipMode = 0x49;
constexpr std::uint8_t kWeaponMgrEnabledBit = 0x20;

// What VI_GIVE_WEAPON / VI_DRAW_WEAPON return (samples/trainer/trainer.hpp has the same values).
constexpr int kQueued = 1, kOwned = 2, kRetry = 3;
constexpr int kNotInInventory = 0, kUnknownWeapon = -1, kNoInventory = -2, kNoRoom = -3, kRefused = -4, kFault = -5;

struct Fns {
    std::uintptr_t playerPed = 0;     // global holding the local player's CPed*
    std::uintptr_t itemRegistry = 0;  // global holding the item definition registry
    std::uintptr_t (*itemDefFind)(std::uintptr_t, std::uint32_t) = nullptr;
    bool (*itemDefNameLabel)(std::uint32_t, std::uint32_t*, std::uint8_t) = nullptr;
    const char* (*textGetString)(std::uint32_t, std::uint8_t) = nullptr;
    std::uintptr_t (*weaponInfoFind)(std::uint32_t) = nullptr;
    std::uintptr_t (*inventoryGet)(std::uint32_t) = nullptr;
    bool (*invCanAddWeapon)(std::uintptr_t, std::uintptr_t, std::uint8_t) = nullptr;
    void (*invAddWeapon)(std::uintptr_t, std::uint32_t*, const std::uint8_t*, const std::uint8_t*) = nullptr;
    std::uintptr_t (*invFindItemByDef)(std::uintptr_t, const std::uint32_t*, std::int32_t*, std::int32_t*) = nullptr;
    void (*entityToScriptHandle)(std::uintptr_t, std::uint64_t*, std::int32_t) = nullptr;
    void (*pedSetWeaponsEnabled)(const std::uint64_t*, std::uint64_t) = nullptr;
    std::uintptr_t (*pedWeaponMgr)(std::uint32_t) = nullptr;
    std::uintptr_t (*equipComponent)(std::uint32_t) = nullptr;
    std::uint8_t (*equipRequest)(std::uintptr_t, const std::uint8_t*, std::uint32_t, std::uint8_t*) = nullptr;
    void (*equipInventoryWeapon)(std::uintptr_t, const std::uint32_t*, std::int32_t, std::int32_t, std::uint8_t, std::uint8_t, std::int32_t) = nullptr;
};
Fns g_fn;

// Z-ROX engine::plausible.
bool Plausible(std::uintptr_t p) { return p >= 0x10000 && p < 0x7FFFFFFF0000ull && (p & 7) == 0; }
template <class T>
T Rd(std::uintptr_t at) {
    T v;
    std::memcpy(&v, reinterpret_cast<const void*>(at), sizeof(T));
    return v;
}

std::uintptr_t PlayerPed() {
    const auto p = Rd<std::uintptr_t>(g_fn.playerPed);
    return Plausible(p) ? p : 0;
}
std::uint32_t EntityId(std::uintptr_t ent) { return Rd<std::uint32_t>(ent + kEntityId); }
std::uintptr_t Inventory(std::uintptr_t ped) { return g_fn.inventoryGet(EntityId(ped)); }

// Z-ROX engine::weapon_exists: the item registry defines `hash` and its type is "weapon".
bool WeaponExists(std::uint32_t hash) {
    const auto registry = Rd<std::uintptr_t>(g_fn.itemRegistry);
    if (!registry) return false;
    const auto rec = g_fn.itemDefFind(registry, hash);
    return rec && Rd<std::uint32_t>(rec + kItemDefRecType) == kItemTypeWeapon;
}

// Z-ROX engine::for_each_item: walks the inventory's item map. Calls `f(item, defHash)` until it returns
// false. Returns whether the map was readable.
template <class F>
bool ForEachItem(std::uintptr_t inventory, F&& f) {
    const auto c = Rd<std::uintptr_t>(inventory + kInvContainer);
    if (!Plausible(c)) return false;
    const auto n = Rd<std::uint32_t>(c + kMapGroupCount);
    const auto groups = Rd<std::uintptr_t>(c + kMapGroups);
    if (n < 1 || n > 4096 || !Plausible(groups)) return false;
    for (std::uint32_t gi = 0; gi < n; ++gi) {
        const std::uintptr_t grp = groups + gi * kMapGroupSize;
        for (std::uintptr_t j = 0; j < 16; ++j) {
            if (Rd<std::uint8_t>(grp + j) >= 0x80) continue;
            const auto item = Rd<std::uintptr_t>(grp + 16 + j * 24 + 16);
            if (!Plausible(item)) continue;
            const auto def = Rd<std::uintptr_t>(item + kItemDef);
            if (Plausible(def) && !f(item, Rd<std::uint32_t>(def + kDefHash))) return true;
        }
    }
    return true;
}

// Z-ROX engine::find_item: the player's inventory item for `hash`, or 0.
std::uintptr_t FindItem(std::uintptr_t inventory, std::uint32_t hash) {
    std::uintptr_t found = 0;
    if (ForEachItem(inventory, [&](std::uintptr_t item, std::uint32_t h) {
            if (h != hash) return true;
            found = item;
            return false;
        }))
        return found;
    std::int32_t slot = -1, mode = -1;  // no readable map: ask the game
    return g_fn.invFindItemByDef(inventory + kInvQuery, &hash, &slot, &mode);
}

// --- each call below runs whole inside one SEH frame (no C++ objects with destructors) ---------

int SehCatalog(std::uint32_t* out, int max) {
    __try {
        const auto registry = Rd<std::uintptr_t>(g_fn.itemRegistry);
        if (!registry) return 0;
        const auto entries = Rd<std::uintptr_t>(registry + kItemDefEntries);
        const std::size_t count = Rd<std::uint16_t>(registry + kItemDefCount);
        if (!entries) return 0;
        // The player's own weapons, so the list can mark them.
        const std::uintptr_t ped = PlayerPed();
        const std::uintptr_t inventory = ped ? Inventory(ped) : 0;
        int n = 0;
        for (std::size_t i = 0; i < count; ++i) {
            const std::uintptr_t rec = entries + kItemDefEntrySize * i + kItemDefEntryRec;
            if (Rd<std::uint32_t>(rec + kItemDefRecType) != kItemTypeWeapon) continue;
            const std::uint32_t hash = Rd<std::uint32_t>(rec + kItemDefRecHash);
            const std::uintptr_t info = g_fn.weaponInfoFind(hash);
            if (!info) continue;  // Z-ROX: only weapons the game has weapon info for
            const auto data = Rd<std::uintptr_t>(info + kWeaponInfoData);
            const std::uint32_t group = data ? Rd<std::uint32_t>(data + kWeaponDataGroup) : 0;
            std::uint32_t flags = 0;
            for (std::uint32_t h : kHiddenWeapons) flags |= h == hash ? 1u : 0u;
            if (inventory && FindItem(inventory, hash)) flags |= 2u;
            if (out && n < max) {
                out[n * 3] = hash;
                out[n * 3 + 1] = group;
                out[n * 3 + 2] = flags;
            }
            ++n;
        }
        return n;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

std::uint32_t SehLabel(std::uint32_t hash) {
    __try {
        std::uint32_t label = 0;
        return g_fn.itemDefNameLabel(hash, &label, 0) ? label : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
int SehName(std::uint32_t hash, char* out, int size) {
    __try {
        std::uint32_t label = hash;
        g_fn.itemDefNameLabel(hash, &label, 0);
        const char* p = g_fn.textGetString(label, 1);
        if (!p) return 0;
        // The game's UTF-8 text (2026-12-11: accents were dropped, "Padrão" read "Padro"); control bytes are dropped,
        // and a character cut by the end of `out` is left out whole.
        int n = 0;
        for (int i = 0; i < 512 && p[i] && n + 1 < size; ++i) {
            const auto ch = static_cast<unsigned char>(p[i]);
            if (ch >= 0x20 && ch != 0x7F) out[n++] = static_cast<char>(ch);
        }
        if (n + 1 >= size)
            while (n > 0 && (static_cast<unsigned char>(out[n - 1]) & 0xC0) == 0x80) --n;
        if (n > 0 && static_cast<unsigned char>(out[n - 1]) >= 0xC0) --n;
        out[n] = 0;
        return n;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

int SehHasWeapon(std::uint32_t hash) {
    __try {
        const std::uintptr_t ped = PlayerPed();
        const std::uintptr_t inventory = ped ? Inventory(ped) : 0;
        if (!inventory) return kNoInventory;
        return FindItem(inventory, hash) ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return kFault; }
}

// Z-ROX Player::give_weapon, refusing a weapon the player already carries (giving it again would add a
// second copy to the inventory) and a weapon no slot has room for (Inventory_CanAddWeapon).
int SehGive(std::uint32_t hash, std::int32_t ammo) {
    __try {
        if (!WeaponExists(hash)) return kUnknownWeapon;
        const std::uintptr_t ped = PlayerPed();
        const std::uintptr_t inventory = ped ? Inventory(ped) : 0;
        if (!inventory) return kNoInventory;
        if (FindItem(inventory, hash)) return kOwned;
        const std::uintptr_t info = g_fn.weaponInfoFind(hash);
        if (info && !g_fn.invCanAddWeapon(inventory + kInvQuery, info, 0)) return kNoRoom;
        alignas(16) std::uint8_t req[kGiveReqSize] = {};
        alignas(16) std::uint8_t cb[kCallbackSize] = {};
        std::memcpy(req + kGiveWeaponHash, &hash, 4);
        std::memcpy(req + kGiveReason, &kReasonPickup, 4);
        std::memcpy(req + kGiveAmmo, &ammo, 4);
        std::memcpy(req + kGiveSlotHint, &kSlotNone, 4);
        std::uint32_t txn = 0;
        g_fn.invAddWeapon(inventory + kInvQuery, &txn, req, cb);
        return txn != 0 ? kQueued : kRefused;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return kFault; }
}

// Z-ROX's arming step: once the item is in the inventory, let the ped hold weapons and draw it
// (engine::weapons_enabled / enable_weapons / draw_item). 1 = the equip request took it, 2 = the
// script equip function was used, 0 = not in the inventory yet.
int SehDraw(std::uint32_t hash) {
    __try {
        const std::uintptr_t ped = PlayerPed();
        const std::uintptr_t inventory = ped ? Inventory(ped) : 0;
        if (!inventory) return kNoInventory;
        const std::uintptr_t item = FindItem(inventory, hash);
        if (!item) return kNotInInventory;
        const std::uint32_t id = EntityId(ped);
        const std::uintptr_t wm = g_fn.pedWeaponMgr(id);
        if (wm && !(Rd<std::uint8_t>(wm + kWeaponMgrEnabled) & kWeaponMgrEnabledBit)) {
            std::uint64_t h[2] = {};
            g_fn.entityToScriptHandle(ped, h, 2);
            if (h[0]) g_fn.pedSetWeaponsEnabled(h, 1);
        }
        const std::uintptr_t equip = g_fn.equipComponent(id);
        const auto* key = reinterpret_cast<const std::uint8_t*>(item + kItemKey);
        if (equip && wm) {
            alignas(16) std::uint8_t req[kEquipReqSize] = {};
            const std::uint32_t mode = (Rd<std::uint8_t>(wm + kWeaponMgrEquipMode) & 0x10) ? 1u : 2u, three = 3;
            std::memcpy(req, &mode, 4);
            std::memcpy(req + 4, &three, 4);
            req[0x0D] = 1;
            req[0x0E] = 1;
            if (g_fn.equipRequest(equip + kEquipTarget, key, 0, req) != 0) return 1;
        }
        const auto k0 = Rd<std::uint64_t>(item + kItemKey), k1 = Rd<std::uint64_t>(item + kItemKey + 8);
        const std::uint32_t key4[4] = {static_cast<std::uint32_t>(k0 >> 32), static_cast<std::uint32_t>(k0),
                                       static_cast<std::uint32_t>(k1 >> 32), static_cast<std::uint32_t>(k1)};
        g_fn.equipInventoryWeapon(ped, key4, 0, 0, 0, 1, 0);
        return 2;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return kFault; }
}

// Inventory changes run on the main story VM's thread, one fixed game thread, as Z-ROX runs them on
// its one home thread. Until that thread ticks the natives ask for it and return kRetry; the trainer
// passes anyThread after a short wait so a missing story script cannot stall a request.
bool OnInventoryThread(bool anyThread) {
    if (anyThread || IsMainStoryTick()) return true;
    g_wantStoryTick.store(true, std::memory_order_relaxed);
    return false;
}

// int VI_WEAPON_CATALOG(u32* out, int max): every weapon item the game defines and has weapon info for,
// as {hash, group hash, flags (1 hidden by the game, 2 the player carries it)} triples. Returns how many
// there are (may exceed max; out may be null to count), -1 if the registry could not be read.
std::int32_t Catalog(std::uint32_t* out, std::int32_t max) { return SehCatalog(out, out && max > 0 ? max : 0); }
// int VI_WEAPON_NAME(u32 hash, char* out, int size): the name the game shows for the weapon; 0 if none.
std::int32_t Name(std::uint32_t hash, char* out, std::int32_t size) {
    if (!out || size < 2) return 0;
    out[0] = 0;
    return SehName(hash, out, size);
}
// u32 VI_ITEM_LABEL(u32 hash): the text label an item (weapon, part, garment) is named by; 0 if none.
std::uint32_t Label(std::uint32_t hash) { return SehLabel(hash); }
// bool VI_HAS_WEAPON_ITEM(u32 hash): whether the player's inventory holds the weapon.
bool HasWeapon(std::uint32_t hash) { return SehHasWeapon(hash) == 1; }
// int VI_GIVE_WEAPON(u32 hash, int ammo, bool anyThread): kQueued, kOwned (nothing added), kRetry or < 0.
std::int32_t Give(std::uint32_t hash, std::int32_t ammo, bool anyThread) {
    if (!OnInventoryThread(anyThread)) return kRetry;
    return SehGive(hash, ammo < 0 ? 0 : ammo > 9999 ? 9999 : ammo);
}
// int VI_DRAW_WEAPON(u32 hash, bool anyThread): 1/2 drawn, 0 not in the inventory yet, kRetry or < 0.
std::int32_t Draw(std::uint32_t hash, bool anyThread) {
    if (!OnInventoryThread(anyThread)) return kRetry;
    return SehDraw(hash);
}

template <class Fn>
bool At(const pe::Region& image, const SiteSig& s, Fn*& fn) {
    const std::uintptr_t at = Site(image, s.rva, s.sig, s.n);
    fn = at ? reinterpret_cast<Fn*>(at) : nullptr;
    return at != 0;
}
bool Global(const pe::Region& image, const SiteSig& s, std::size_t movAt, std::uintptr_t* global) {
    const std::uintptr_t at = Site(image, s.rva, s.sig, s.n);
    if (!at) return false;
    std::int32_t disp = 0;
    std::memcpy(&disp, reinterpret_cast<const void*>(at + movAt + 3), sizeof(disp));
    const std::uintptr_t g = at + movAt + 7 + static_cast<std::intptr_t>(disp);
    if (!image.Contains(g, sizeof(std::uintptr_t))) return false;
    *global = g;
    return true;
}

void Bind(const pe::Region& image, EngineTable& engine) {
    Fns f;
    int missing = 0;
    missing += !Global(image, kFindPlayerPed, 4, &f.playerPed);
    missing += !Global(image, kItemDefRegistryRead, 0, &f.itemRegistry);
    missing += !At(image, kItemDefFind, f.itemDefFind);
    missing += !At(image, kItemDefNameLabel, f.itemDefNameLabel);
    missing += !At(image, kTextGetString, f.textGetString);
    missing += !At(image, kWeaponInfoFind, f.weaponInfoFind);
    missing += !At(image, kInventoryGet, f.inventoryGet);
    missing += !At(image, kInvCanAddWeapon, f.invCanAddWeapon);
    missing += !At(image, kInvAddWeapon, f.invAddWeapon);
    missing += !At(image, kInvFindItemByDef, f.invFindItemByDef);
    missing += !At(image, kEntityToScriptHandle, f.entityToScriptHandle);
    missing += !At(image, kPedSetWeaponsEnabled, f.pedSetWeaponsEnabled);
    missing += !At(image, kPedWeaponMgrComponent, f.pedWeaponMgr);
    missing += !At(image, kEquipComponent, f.equipComponent);
    missing += !At(image, kEquipRequest, f.equipRequest);
    missing += !At(image, kEquipInventoryWeapon, f.equipInventoryWeapon);
    if (missing) {
        SHVI_LOG("gta6: Z-ROX weapon sites: %d of 16 differ; weapon giving stays unbound", missing);
        return;
    }
    g_fn = f;
    engine.Bind<std::int32_t(std::uint32_t*, std::int32_t)>(EngineHash("VI_WEAPON_CATALOG"), &Catalog);
    engine.Bind<std::int32_t(std::uint32_t, char*, std::int32_t)>(EngineHash("VI_WEAPON_NAME"), &Name);
    engine.Bind<std::uint32_t(std::uint32_t)>(EngineHash("VI_ITEM_LABEL"), &Label);
    engine.Bind<bool(std::uint32_t)>(EngineHash("VI_HAS_WEAPON_ITEM"), &HasWeapon);
    engine.Bind<std::int32_t(std::uint32_t, std::int32_t, bool)>(EngineHash("VI_GIVE_WEAPON"), &Give);
    engine.Bind<std::int32_t(std::uint32_t, bool)>(EngineHash("VI_DRAW_WEAPON"), &Draw);
    SHVI_LOG("gta6: Z-ROX weapon sites: all 16 bound (VI_WEAPON_CATALOG, VI_WEAPON_NAME, VI_HAS_WEAPON_ITEM, VI_GIVE_WEAPON, VI_DRAW_WEAPON)");
}
}  // namespace weapons

// ---------------------------------------------------------------------------------------------
// VIctoryTrainer 2.1.4: three more Z-ROX features for Xbox 1.0.2.1 (Z-ROX plus5, by KLVS and the Z-ROX
// contributors, GPL-3.0-or-later): cutscene skipping and the opening fast-forward (crates/zrox-rt/src/
// engine.rs read_scenes / skip_cutscenes / set_skip_to_opening), Hide HUD (crates/zrox-rt/src/ui.rs
// game_movies / hide_game_movie / show_game_movie, mods/examples/trainer/src/more.rs hide_hud) and the
// sprint multiplier of Super strength (engine.rs set_run_multiplier). Sites and offsets are Z-ROX's
// (crates/zrox-layout/src/game.rs), checked read-only against game_scarlett_master.exe on 2026-12-06.
// Each group binds only when all of its sites match; every game read and call runs in an SEH guard.
namespace scenes {
using weapons::SiteSig;
constexpr SiteSig kManagerRead{0x03156012, {0x48, 0x8B, 0x0D, 0xAF, 0x6A, 0x89, 0x07}, 7};      // ANIM_SCENE_MANAGER_READ
constexpr SiteSig kManagerLockRead{0x03156001, {0x48, 0x8D, 0x15, 0x10, 0xD0, 0xEA, 0x04}, 7};  // ANIM_SCENE_MANAGER_LOCK_READ
constexpr SiteSig kReadLockEnter{0x00347FD0, {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x53, 0x48,
                                              0x83, 0xEC, 0x30, 0x48, 0x89, 0x11, 0x48, 0x89, 0xD7, 0x48, 0x89, 0xCE}, 24};
constexpr SiteSig kReadLockLeave{0x002C59F0, {0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x28,
                                              0x48, 0x8B, 0x79, 0x18, 0x65, 0x48, 0x8B, 0x04, 0x25, 0x58, 0x00, 0x00}, 24};
constexpr SiteSig kCanSkip{0x03160340, {0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x83, 0x79, 0x08, 0x00, 0x74,
                                        0x5E, 0x8B, 0x51, 0x08, 0x48, 0x8D, 0x74, 0x24, 0x28, 0x41, 0xB0, 0x01}, 24};
constexpr SiteSig kSkip{0x031602A0, {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x83, 0x79, 0x08, 0x00, 0x0F, 0x84,
                                     0x86, 0x00, 0x00, 0x00, 0x8B, 0x51, 0x08, 0x48, 0x8D, 0x74, 0x24, 0x20}, 24};
constexpr SiteSig kOpeningRead1{0x02348F72, {0x80, 0x3D, 0xBF, 0x32, 0x1B, 0x05, 0x01, 0x75, 0x16, 0xF6, 0x46, 0x7C, 0x01, 0x74, 0x10}, 15};
constexpr SiteSig kOpeningRead2{0x02348FD2, {0x80, 0x3D, 0x5F, 0x32, 0x1B, 0x05, 0x01, 0x75, 0x16, 0xF6, 0x46, 0x7C, 0x01, 0x74, 0x10}, 15};
// anim_scene offsets.
constexpr std::size_t kMgrGroupCount = 0x08, kMgrGroups = 0x10, kMgrGroupSize = 272;
constexpr std::size_t kDefinition = 0x08, kState = 0x43C, kFlags496 = 0x496, kDefFlags = 0x158;
constexpr std::uint8_t kWasSkipped = 0x40, kDefSkippable = 4, kDefCutscene = 0x40;
constexpr std::uint32_t kStateStarting = 6, kStatePlaying = 8;

struct Fns {
    std::uintptr_t manager = 0;  // global holding the anim scene manager
    std::uintptr_t lock = 0;     // its reader lock
    std::uintptr_t opening = 0;  // the skip-to-opening byte
    void (*readLockEnter)(std::uintptr_t*, std::uintptr_t) = nullptr;
    void (*readLockLeave)(std::uintptr_t) = nullptr;
    std::uint8_t (*canSkip)(const std::uint32_t*) = nullptr;
    void (*skip)(const std::uint32_t*) = nullptr;
};
Fns g_fn;

constexpr int kMaxScenes = 64;
struct Scene {
    std::uint32_t id, state;
    std::uint8_t defFlags, flags;
};
bool IsCutscene(const Scene& s) {  // engine::is_cutscene
    return (s.defFlags & (kDefCutscene | kDefSkippable)) != 0 && s.state >= kStateStarting && s.state <= kStatePlaying;
}

int SehWalk(std::uintptr_t mgr, Scene* out) {
    __try {
        const std::uint32_t groups = weapons::Rd<std::uint32_t>(mgr + kMgrGroupCount);
        const auto base = weapons::Rd<std::uintptr_t>(mgr + kMgrGroups);
        if (!weapons::Plausible(base) || groups > 64) return 0;
        int n = 0;
        for (std::uint32_t gi = 0; gi < groups; ++gi) {
            const std::uintptr_t grp = base + kMgrGroupSize * gi;
            for (std::uintptr_t j = 0; j < 16 && n < kMaxScenes; ++j) {
                if (weapons::Rd<std::uint8_t>(grp + j) >= 0x80) continue;
                const std::uintptr_t e = grp + 16 + 16 * j;
                const auto scene = weapons::Rd<std::uintptr_t>(e + 8);
                if (!weapons::Plausible(scene)) continue;
                const auto def = weapons::Rd<std::uintptr_t>(scene + kDefinition);
                out[n].id = weapons::Rd<std::uint32_t>(e);
                out[n].state = weapons::Rd<std::uint32_t>(scene + kState);
                out[n].flags = weapons::Rd<std::uint8_t>(scene + kFlags496);
                out[n].defFlags = weapons::Plausible(def) ? weapons::Rd<std::uint8_t>(def + kDefFlags) : 0;
                ++n;
            }
        }
        return n;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
bool SehEnter(std::uintptr_t* guard) {
    __try {
        g_fn.readLockEnter(guard, g_fn.lock);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void SehLeave() {
    __try {
        g_fn.readLockLeave(g_fn.lock);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
// engine::read_scenes: the scene map is read under the manager's reader lock, which is always left again.
int ReadScenes(Scene* out) {
    std::uintptr_t mgr = 0;
    __try {
        mgr = weapons::Rd<std::uintptr_t>(g_fn.manager);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
    if (!weapons::Plausible(mgr)) return 0;
    std::uintptr_t guard = 0;
    if (!SehEnter(&guard)) return -1;
    const int n = SehWalk(mgr, out);
    SehLeave();
    return n;
}
int SehSkipOne(std::uint32_t id) {  // the game's can-skip and skip script commands (they lock by themselves)
    __try {
        const std::uint32_t ref[4] = {0, 0, id, 0};  // a script scene reference: the id at +8
        if (!g_fn.canSkip(ref)) return 0;
        g_fn.skip(ref);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

// int VI_CUTSCENES_PLAYING(): how many cutscenes are starting or playing (-1 when unreadable).
std::int32_t Playing() {
    Scene s[kMaxScenes];
    const int n = ReadScenes(s);
    if (n < 0) return -1;
    int k = 0;
    for (int i = 0; i < n; ++i) k += IsCutscene(s[i]) ? 1 : 0;
    return k;
}
// int VI_SKIP_CUTSCENES(): engine::skip_cutscenes(false): every cutscene the game lets the player skip now
// is skipped the way holding the skip button does. Returns how many were skipped.
std::int32_t SkipAll() {
    Scene s[kMaxScenes];
    const int n = ReadScenes(s);
    int k = 0;
    for (int i = 0; i < n; ++i)
        if (IsCutscene(s[i]) && !(s[i].flags & kWasSkipped)) k += SehSkipOne(s[i].id);
    if (k) SHVI_LOG("gta6: skipped %d cutscene(s) (Z-ROX)", k);
    return k;
}
// int VI_FAST_OPENING(int set): the game's own skip-to-opening switch (its -skipToIIS start argument):
// while 1, the opening scenes play at 100 times speed. set < 0 reads it; 0 or 1 writes it. Returns the
// value now, or -1 when unreadable.
std::int32_t SehOpening(std::int32_t set) {
    __try {
        auto* b = reinterpret_cast<volatile std::uint8_t*>(g_fn.opening);
        if (set >= 0) *b = set ? 1 : 0;
        return *b ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
std::int32_t Opening(std::int32_t set) { return SehOpening(set); }

// `cmp byte [rip+X], 1` at the site: X.
bool CmpByteGlobal(const pe::Region& image, const SiteSig& s, std::uintptr_t* global) {
    const std::uintptr_t at = Site(image, s.rva, s.sig, s.n);
    if (!at) return false;
    std::int32_t disp = 0;
    std::memcpy(&disp, reinterpret_cast<const void*>(at + 2), sizeof(disp));
    const std::uintptr_t g = at + 7 + static_cast<std::intptr_t>(disp);
    if (!image.Contains(g, 1)) return false;
    *global = g;
    return true;
}

void Bind(const pe::Region& image, EngineTable& engine) {
    Fns f;
    std::uintptr_t opening2 = 0;
    int missing = 0;
    missing += !weapons::Global(image, kManagerRead, 0, &f.manager);
    missing += !weapons::Global(image, kManagerLockRead, 0, &f.lock);
    missing += !weapons::At(image, kReadLockEnter, f.readLockEnter);
    missing += !weapons::At(image, kReadLockLeave, f.readLockLeave);
    missing += !weapons::At(image, kCanSkip, f.canSkip);
    missing += !weapons::At(image, kSkip, f.skip);
    missing += !CmpByteGlobal(image, kOpeningRead1, &f.opening);
    missing += !CmpByteGlobal(image, kOpeningRead2, &opening2);
    if (missing || f.opening != opening2) {
        SHVI_LOG("gta6: Z-ROX cutscene sites: %d of 8 differ; cutscene skipping stays unbound", missing ? missing : 1);
        return;
    }
    g_fn = f;
    engine.Bind<std::int32_t()>(EngineHash("VI_CUTSCENES_PLAYING"), &Playing);
    engine.Bind<std::int32_t()>(EngineHash("VI_SKIP_CUTSCENES"), &SkipAll);
    engine.Bind<std::int32_t(std::int32_t)>(EngineHash("VI_FAST_OPENING"), &Opening);
    SHVI_LOG("gta6: Z-ROX cutscene sites: all 8 bound (VI_CUTSCENES_PLAYING, VI_SKIP_CUTSCENES, VI_FAST_OPENING)");
}
}  // namespace scenes

namespace hud {
using weapons::SiteSig;
constexpr SiteSig kComponentCtor{0x019C36E0, {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x48, 0x89, 0xCE, 0xE8, 0xE2, 0x00,
                                              0x00, 0x00, 0x48, 0x8D, 0x05, 0xAB, 0x18, 0x7F, 0x04, 0x48, 0x8D, 0x0D}, 24};  // MOVIE_COMPONENT_CTOR
constexpr SiteSig kDrawRegister{0x0102D7C0, {0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x38, 0x48, 0x89, 0xCE,
                                             0x48, 0x8D, 0x0D, 0xB5, 0x9E, 0x4C, 0x06, 0x89, 0xD3, 0xE8, 0x66, 0x73}, 24};  // MOVIE_DRAW_REGISTER
constexpr SiteSig kDrawUnregister{0x0102D8E0, {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x48, 0x89, 0xCE, 0x48, 0x8D, 0x0D,
                                               0x98, 0x9D, 0x4C, 0x06, 0xE8, 0x4B, 0x72, 0xFD, 0xFE, 0x8B, 0x3D, 0xB1}, 24};  // MOVIE_DRAW_UNREGISTER
constexpr SiteSig kLockEnter{0x00004B40, {0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x28,
                                          0x8B, 0x69, 0x1C, 0x48, 0x8B, 0x19, 0x65, 0x48, 0x8B, 0x04, 0x25, 0x58}, 24};  // LOCK_ENTER
constexpr SiteSig kLockLeave{0x04D9DAB0, {0x48, 0x8B, 0x01, 0xFF, 0x49, 0x10, 0x75, 0x2A, 0x49, 0xB8, 0x00, 0x00,
                                          0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0x44, 0x8D, 0x48, 0xFF, 0x48, 0x89}, 24};  // LOCK_LEAVE
constexpr std::size_t kName = 184, kRegisterFlag = 205;  // movie_component

struct Fns {
    std::uintptr_t lock = 0, list = 0, vtable = 0;  // DRAW_LIST_LOCK, DRAW_LIST, MOVIE_COMPONENT_VTABLE
    void (*drawRegister)(std::uintptr_t, std::uint8_t) = nullptr;
    void (*drawUnregister)(std::uintptr_t) = nullptr;
    void (*lockEnter)(std::uintptr_t) = nullptr;
    void (*lockLeave)(std::uintptr_t) = nullptr;
};
Fns g_fn;
constexpr int kMaxHidden = 16;
std::uintptr_t g_hidden[kMaxHidden] = {};  // the game's HUD components taken off the screen
int g_hiddenCount = 0;

bool IsHudName(const char* p) {  // more.rs hide_hud: names containing hud, minimap or radar
    char low[64] = {};
    for (int i = 0; i < 63 && p[i]; ++i) low[i] = static_cast<char>(p[i] >= 'A' && p[i] <= 'Z' ? p[i] + 32 : p[i]);
    return std::strstr(low, "hud") || std::strstr(low, "minimap") || std::strstr(low, "radar");
}
// The HUD components in the draw list now (ui.rs game_movies, under the list's lock).
int SehHudMovies(std::uintptr_t* out, int max) {
    __try {
        const auto count = weapons::Rd<std::uint32_t>(g_fn.list + 4);
        const auto items = weapons::Rd<std::uintptr_t>(g_fn.list + 8);
        int n = 0;
        if (!items) return 0;
        for (std::uint32_t i = 0; i < count && i < 256 && n < max; ++i) {
            const auto c = weapons::Rd<std::uintptr_t>(items + 8 * i);
            if (!c || weapons::Rd<std::uintptr_t>(c) != g_fn.vtable) continue;
            const auto name = weapons::Rd<std::uintptr_t>(c + kName);
            if (name && IsHudName(reinterpret_cast<const char*>(name))) out[n++] = c;
        }
        return n;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
bool SehLock(bool enter) {
    __try {
        if (enter) g_fn.lockEnter(g_fn.lock);
        else g_fn.lockLeave(g_fn.lock);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool SehInList(std::uintptr_t comp) {
    __try {
        const auto count = weapons::Rd<std::uint32_t>(g_fn.list + 4);
        const auto items = weapons::Rd<std::uintptr_t>(g_fn.list + 8);
        for (std::uint32_t i = 0; items && i < count && i < 256; ++i)
            if (weapons::Rd<std::uintptr_t>(items + 8 * i) == comp) return true;
        return false;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return true; }  // unreadable: never register twice
}
void SehUnregister(std::uintptr_t comp) {
    __try {
        g_fn.drawUnregister(comp);  // the game's own; it ignores a component not in the list
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
void SehRegister(std::uintptr_t comp) {
    __try {
        if (weapons::Rd<std::uintptr_t>(comp) == g_fn.vtable) g_fn.drawRegister(comp, weapons::Rd<std::uint8_t>(comp + kRegisterFlag));
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

// int VI_HIDE_HUD(bool hide): hide takes the game's HUD movies (HUD, minimap) off the screen and remembers
// them (the game puts them back now and then, so the trainer calls it again while the switch is on); false
// puts the remembered ones back. Returns how many were hidden now (hide) or put back.
std::int32_t Hide(bool hide) {
    if (hide) {
        std::uintptr_t found[kMaxHidden] = {};
        if (!SehLock(true)) return 0;
        const int n = SehHudMovies(found, kMaxHidden);
        SehLock(false);
        for (int i = 0; i < n; ++i) {
            SehUnregister(found[i]);
            bool known = false;
            for (int k = 0; k < g_hiddenCount; ++k) known = known || g_hidden[k] == found[i];
            if (!known && g_hiddenCount < kMaxHidden) {
                g_hidden[g_hiddenCount++] = found[i];
                SHVI_LOG("gta6: Hide HUD took a game movie off the screen (%d hidden)", g_hiddenCount);
            }
        }
        return n;
    }
    int back = 0;
    for (int k = 0; k < g_hiddenCount; ++k) {
        if (!SehLock(true)) break;
        if (!SehInList(g_hidden[k])) {
            SehRegister(g_hidden[k]);  // takes the (recursive) lock itself
            ++back;
        }
        SehLock(false);
    }
    g_hiddenCount = 0;
    return back;
}

void Bind(const pe::Region& image, EngineTable& engine) {
    Fns f;
    int missing = 0;
    std::uintptr_t ctor = Site(image, kComponentCtor.rva, kComponentCtor.sig, kComponentCtor.n);
    std::uintptr_t unreg = Site(image, kDrawUnregister.rva, kDrawUnregister.sig, kDrawUnregister.n);
    missing += !ctor;
    missing += !unreg;
    missing += !weapons::At(image, kDrawRegister, f.drawRegister);
    missing += !weapons::At(image, kLockEnter, f.lockEnter);
    missing += !weapons::At(image, kLockLeave, f.lockLeave);
    if (!missing) {
        auto rip = [](std::uintptr_t at, std::size_t dispAt, std::size_t len) {
            std::int32_t d = 0;
            std::memcpy(&d, reinterpret_cast<const void*>(at + dispAt), 4);
            return at + len + static_cast<std::intptr_t>(d);
        };
        f.vtable = rip(ctor + 14, 3, 7);                // lea rax, [rip+vtable]
        f.lock = rip(unreg + 9, 3, 7);                  // lea rcx, [rip+lock]
        f.list = rip(unreg + 0x15, 2, 6) - 4;           // mov edi, [rip+list.count]
        f.drawUnregister = reinterpret_cast<void (*)(std::uintptr_t)>(unreg);
        if (!image.Contains(f.vtable, 8) || !image.Contains(f.lock, 8) || !image.Contains(f.list, 16)) missing = 1;
    }
    if (missing) {
        SHVI_LOG("gta6: Z-ROX HUD sites: %d of 5 differ; Hide HUD stays unbound", missing);
        return;
    }
    g_fn = f;
    engine.Bind<std::int32_t(bool)>(EngineHash("VI_HIDE_HUD"), &Hide);
    SHVI_LOG("gta6: Z-ROX HUD sites: all 5 bound (VI_HIDE_HUD)");
}
}  // namespace hud

namespace run {
using weapons::SiteSig;
constexpr SiteSig kPedComponent51{0x04DA6540, {0x89, 0xC8, 0x25, 0x00, 0x00, 0x3E, 0x00, 0x3D, 0x00, 0x00, 0x06, 0x00, 0x75, 0x3A}, 14};
constexpr std::size_t kRunMultiplier = 0x1C0;  // PLAYER_RUN_MULTIPLIER, in the player component
std::uintptr_t g_playerPed = 0;
std::uintptr_t (*g_component51)(std::uint32_t) = nullptr;

// float VI_RUN_MULTIPLIER(float set): Z-ROX's set_run_multiplier, the player's sprint multiplier (1 normal,
// 2 Super strength). set < 0 only reads. Returns the value now, or -1 without a player component.
float SehRun(float set) {
    __try {
        const auto ped = weapons::Rd<std::uintptr_t>(g_playerPed);
        if (!weapons::Plausible(ped)) return -1.0f;
        const std::uintptr_t comp = g_component51(weapons::Rd<std::uint32_t>(ped + weapons::kEntityId));
        if (!comp) return -1.0f;
        auto* v = reinterpret_cast<float*>(comp + kRunMultiplier);
        if (set >= 0.0f) *v = set > 4.0f ? 4.0f : set;
        return *v;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1.0f; }
}
float Run(float set) { return std::isfinite(set) ? SehRun(set) : -1.0f; }

void Bind(const pe::Region& image, EngineTable& engine) {
    int missing = !weapons::Global(image, weapons::kFindPlayerPed, 4, &g_playerPed);
    missing += !weapons::At(image, kPedComponent51, g_component51);
    if (missing) {
        SHVI_LOG("gta6: Z-ROX run-speed sites: %d of 2 differ; VI_RUN_MULTIPLIER stays unbound", missing);
        return;
    }
    engine.Bind<float(float)>(EngineHash("VI_RUN_MULTIPLIER"), &Run);
    SHVI_LOG("gta6: Z-ROX run-speed sites: both bound (VI_RUN_MULTIPLIER)");
}
}  // namespace run

// ---------------------------------------------------------------------------------------------
// VIctoryTrainer 2.1.5: money and inventory items for Xbox 1.0.2.1, ported from Z-ROX plus5 by KLVS and Z-ROX
// (KLVS and the Z-ROX contributors, GPL-3.0-or-later): crates/zrox/src/items.rs (give_item, give_cash,
// wallet_cash, bank_balance, set_bank_balance, item_limits, replace_item_limit), crates/zrox-rt/src/engine.rs
// (item_count, give_items, item_count_in_group, set_count_in_groups, item_limits, set_item_limit) and
// crates/zrox-layout/src/game.rs (the sites, the cash groups, the item limit layout). Cash is the item
// CURRENCY_CASH in the player's inventory: the wallet is one container group, the bank two others. Bound only
// with the weapon sites (the inventory and item registry) and only if all 8 sites below match.
namespace money {
using weapons::Plausible;
using weapons::Rd;
using weapons::SiteSig;
constexpr SiteSig kInvItemCount{0x00D15860, {0x56, 0x57, 0x48, 0x81, 0xEC, 0xF8, 0x00, 0x00, 0x00, 0x89, 0xD6, 0x8B,
                                             0x51, 0x30, 0x48, 0x89, 0xCF, 0x85, 0xD2, 0x0F, 0x84, 0x95, 0x00, 0x00}, 24};
constexpr SiteSig kInvAddItemsChecked{0x011FC930, {0x4D, 0x85, 0xC9, 0x0F, 0x8F, 0xA7, 0x7E, 0xCC, 0x01, 0x8B, 0x05, 0x41,
                                                   0x04, 0x94, 0x09, 0x89, 0x02, 0xC3}, 18};
constexpr SiteSig kInvRemoveItems{0x011FC840, {0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x50, 0x4D, 0x85,
                                               0xC9, 0x0F, 0x84, 0xAC, 0x00, 0x00, 0x00, 0x8B, 0xAC, 0x24, 0xA0, 0x00}, 24};
constexpr SiteSig kInvCountInGroup{0x00B1EF00, {0x56, 0x57, 0x53, 0x48, 0x81, 0xEC, 0xA0, 0x00, 0x00, 0x00, 0x48, 0x89,
                                                0xCE, 0x89, 0x54, 0x24, 0x2C, 0x48, 0xC7, 0x44, 0x24, 0x30, 0x00, 0x00}, 24};
// Pins the item record's limit list (movzx ecx, word [rax+0x48]; ...; mov rax, [rax+0x40]; ... entry+8 key).
constexpr SiteSig kItemLimitRead{0x02EB6C56, {0x0F, 0xB7, 0x48, 0x48, 0x48, 0x85, 0xC9, 0x74, 0x23, 0x48, 0x8B, 0x40,
                                              0x40, 0x31, 0xFF, 0x8B, 0x50, 0x08, 0x81, 0xFA, 0x4A, 0xD4, 0xE2, 0xD7}, 24};
// The HUD's money snapshot counts CURRENCY_CASH in these groups: pins the cash item and group hashes.
constexpr SiteSig kHudWalletRead{0x02ECAE5F, {0xBA, 0x83, 0x70, 0x40, 0x7C, 0x41, 0xB8, 0x61, 0xDE, 0xF2, 0x96, 0xE8,
                                              0x91, 0x40, 0xC5, 0xFD}, 16};
constexpr SiteSig kHudBankRead{0x02ECAE77, {0xBA, 0x83, 0x70, 0x40, 0x7C, 0x41, 0xB8, 0x3A, 0xA7, 0x5A, 0x54, 0x48,
                                            0x8B, 0x4E, 0x08, 0xE8, 0x75, 0x40, 0xC5, 0xFD}, 20};
constexpr SiteSig kHudBankExtraRead{0x02ECAE8F, {0xBA, 0x83, 0x70, 0x40, 0x7C, 0x41, 0xB8, 0xCB, 0x76, 0x06, 0x06, 0x48,
                                                 0x89, 0xC3, 0xE8, 0x5E, 0x40, 0xC5, 0xFD}, 19};

constexpr std::uint32_t kCash = 0x7C407083u;  // joaat("CURRENCY_CASH")
constexpr std::uint32_t kGroupWallet = 0x96F2DE61u, kGroupBank = 0x545AA73Au, kGroupBankExtra = 0x060676CBu;
constexpr std::uint32_t kItemAddReason = 0xBC9403C8u;  // ITEM_ADD_REASON: the reason a pickup's item is added with
constexpr std::size_t kItemCount = 0x18;               // inventory::ITEM_COUNT: i64, for cash stacks the dollars
constexpr std::size_t kRecLimits = 0x40, kRecLimitCount = 0x48, kLimitEntrySize = 0x10;
constexpr std::int64_t kWalletLimit = 20000, kNoLimit = 99999999;  // Z-ROX lab_money WALLET_LIMIT, NO_LIMIT
constexpr std::int64_t kMaxBank = 999999999999ll;                  // Z-ROX bank MOST
constexpr std::int32_t kMaxCount = 10000, kMaxCashPart = 10000000; // Z-ROX items MAX_COUNT, MAX_CASH_AMOUNT
constexpr int kMaxStacks = 4096;

// Return codes (int natives): 1 queued; 3 retry (wants the main story tick); < 0 failure.
constexpr int kQueued = 1, kRetry = 3;
constexpr int kUnknownItem = -1, kNoInventory = -2, kRefused = -4, kFault = -5, kIsWeapon = -6, kBadCount = -7;
// VI_SET_BANK (int64): >= 0 the balance; these when not.
constexpr std::int64_t kNoBankStack = -1, kBankRetry = -3;

struct Fns {
    std::int32_t (*itemCount)(std::uintptr_t, std::uint32_t) = nullptr;
    void (*addItemsChecked)(std::uintptr_t, std::uint32_t*, std::uint32_t, std::int64_t, std::uint32_t, const std::uint8_t*) = nullptr;
    std::int64_t (*countInGroup)(std::uintptr_t, std::uint32_t, std::uint32_t) = nullptr;
    std::uintptr_t txnNone = 0;  // INV_TXN_NONE: the "no transaction" value a refused request leaves
};
Fns g_fn;
std::uintptr_t g_stacks[kMaxStacks];  // only used inside the SEH functions, on one thread at a time

std::uintptr_t PlayerInventory() {
    const std::uintptr_t ped = weapons::PlayerPed();
    return ped ? weapons::Inventory(ped) : 0;
}
std::uintptr_t ItemRecord(std::uint32_t hash) {
    const auto registry = Rd<std::uintptr_t>(weapons::g_fn.itemRegistry);
    return registry ? weapons::g_fn.itemDefFind(registry, hash) : 0;
}
std::int64_t BankTotal(std::uintptr_t inventory) {
    const std::int64_t a = g_fn.countInGroup(inventory, kCash, kGroupBank), b = g_fn.countInGroup(inventory, kCash, kGroupBankExtra);
    return (a > 0 ? a : 0) + (b > 0 ? b : 0);
}

// --- each call below runs whole inside one SEH frame (no C++ objects with destructors) ---------

std::int32_t SehItemCount(std::uint32_t hash) {
    __try {
        const std::uintptr_t inventory = PlayerInventory();
        if (!inventory) return kNoInventory;
        const std::int32_t n = g_fn.itemCount(inventory + weapons::kInvQuery, hash);
        return n > 0 ? n : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return kFault; }
}

std::int64_t SehCash(std::int32_t which) {
    __try {
        const std::uintptr_t inventory = PlayerInventory();
        if (!inventory) return kNoInventory;
        if (which == 1) return BankTotal(inventory);
        const std::int64_t n = g_fn.countInGroup(inventory, kCash, kGroupWallet);
        return n > 0 ? n : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return kFault; }
}

// Z-ROX Ped::give_item / give_cash: queued the way a pickup adds an item (it lands a moment later).
std::int32_t SehGiveItem(std::uint32_t hash, std::int32_t count) {
    __try {
        const std::uintptr_t rec = ItemRecord(hash);
        if (!rec) return kUnknownItem;
        if (Rd<std::uint32_t>(rec + weapons::kItemDefRecType) == weapons::kItemTypeWeapon) return kIsWeapon;
        const std::uintptr_t inventory = PlayerInventory();
        if (!inventory) return kNoInventory;
        const auto query2 = Rd<std::uintptr_t>(inventory + weapons::kInvQuery + 8);
        if (!Plausible(query2)) return kNoInventory;
        const std::uint32_t none = Rd<std::uint32_t>(g_fn.txnNone);
        std::uint32_t txn = none;
        const std::uint8_t flag = 0;
        g_fn.addItemsChecked(query2, &txn, hash, count, kItemAddReason, &flag);
        return txn != none ? kQueued : kRefused;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return kFault; }
}

// Z-ROX engine::set_count_in_groups for the bank: the game's add call only reaches the wallet, so the count
// of the cash stack that belongs to the bank is written. A stack belongs to the bank when the game's own bank
// count follows a one-dollar change of it; any other stack is put back as it was.
std::int64_t SehSetBank(std::int64_t want) {
    __try {
        const std::uintptr_t inventory = PlayerInventory();
        if (!inventory) return kNoInventory;
        int n = 0;
        weapons::ForEachItem(inventory, [&](std::uintptr_t item, std::uint32_t h) {
            if (h == kCash && n < kMaxStacks) g_stacks[n++] = item;
            return true;
        });
        const std::int64_t before = BankTotal(inventory);
        for (int i = 0; i < n; ++i) {
            auto* count = reinterpret_cast<std::int64_t*>(g_stacks[i] + kItemCount);
            const std::int64_t old = *count;
            if (old < 0 || old > before) continue;
            const std::int64_t probe = old > 0 ? old - 1 : old + 1;
            *count = probe;
            if (BankTotal(inventory) - before == probe - old) {
                const std::int64_t rest = before - old;
                *count = want > rest ? want - rest : 0;
                return BankTotal(inventory);
            }
            *count = old;
        }
        return kNoBankStack;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return kFault; }
}

// Z-ROX replace_item_limit on CURRENCY_CASH: the wallet's one limit of 20000 <-> 99,999,999. Item definition
// data, not the save: it lasts until the game restarts. Returns 1 lifted, 0 the game's limit, -1 not found.
std::int32_t SehWalletLimit(std::int32_t set) {
    __try {
        const std::uintptr_t rec = ItemRecord(kCash);
        if (!rec) return -1;
        const auto list = Rd<std::uintptr_t>(rec + kRecLimits);
        const auto n = Rd<std::uint16_t>(rec + kRecLimitCount);
        if (!Plausible(list) || n > 1024) return -1;
        bool lifted = false, normal = false;
        for (std::uint16_t i = 0; i < n; ++i) {
            auto* limit = reinterpret_cast<std::int64_t*>(list + i * kLimitEntrySize);
            if (set == 1 && *limit == kWalletLimit) *limit = kNoLimit;
            else if (set == 0 && *limit == kNoLimit) *limit = kWalletLimit;
            lifted = lifted || *limit == kNoLimit;
            normal = normal || *limit == kWalletLimit;
        }
        return lifted ? 1 : normal ? 0 : -1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return kFault; }
}

// int VI_ITEM_COUNT(u32 hash): how many of an item the player carries; < 0 without an inventory.
std::int32_t ItemCount(std::uint32_t hash) { return SehItemCount(hash); }
// i64 VI_CASH(int which): 0 cash on hand (the wallet group), 1 the bank balance (both bank groups), as the
// HUD counts them; < 0 without an inventory.
std::int64_t Cash(std::int32_t which) { return SehCash(which); }
// int VI_GIVE_ITEM(u32 hash, int count, bool anyThread): adds count of a non-weapon item (CURRENCY_CASH: dollars,
// at most 10,000,000; others at most 10,000). kQueued, kRetry, or < 0.
std::int32_t GiveItem(std::uint32_t hash, std::int32_t count, bool anyThread) {
    if (count < 1 || count > (hash == kCash ? kMaxCashPart : kMaxCount)) return kBadCount;
    if (!weapons::OnInventoryThread(anyThread)) return kRetry;
    return SehGiveItem(hash, count);
}
// i64 VI_SET_BANK(i64 dollars, bool anyThread): sets the bank balance (0 .. 999,999,999,999); returns the
// balance the game then counts, kNoBankStack (this character has no bank money), kBankRetry, or < 0.
std::int64_t SetBank(std::int64_t dollars, bool anyThread) {
    if (!weapons::OnInventoryThread(anyThread)) return kBankRetry;
    return SehSetBank(dollars < 0 ? 0 : dollars > kMaxBank ? kMaxBank : dollars);
}
// int VI_WALLET_LIMIT(int set): 1 lifts the $20,000 limit for cash on hand, 0 puts it back, -1 only reads.
std::int32_t WalletLimit(std::int32_t set) { return SehWalletLimit(set); }

void Bind(const pe::Region& image, EngineTable& engine) {
    if (!weapons::g_fn.inventoryGet || !weapons::g_fn.itemDefFind) {
        SHVI_LOG("gta6: Z-ROX money sites: need the weapon sites; money stays unbound");
        return;
    }
    Fns f;
    int missing = 0;
    missing += !weapons::At(image, kInvItemCount, f.itemCount);
    missing += !weapons::At(image, kInvAddItemsChecked, f.addItemsChecked);
    missing += !weapons::At(image, kInvCountInGroup, f.countInGroup);
    void (*removeItems)() = nullptr;
    missing += !weapons::At(image, kInvRemoveItems, removeItems);  // checked with the rest; not called
    const std::uint8_t* limitRead = nullptr;
    missing += !weapons::At(image, kItemLimitRead, limitRead);
    for (const SiteSig* s : {&kHudWalletRead, &kHudBankRead, &kHudBankExtraRead}) missing += !Site(image, s->rva, s->sig, s->n);
    if (!missing) {  // mov eax, [rip+X] at +9 of INV_ADD_ITEMS_CHECKED reads INV_TXN_NONE
        const std::uintptr_t at = reinterpret_cast<std::uintptr_t>(f.addItemsChecked) + 9;
        std::int32_t disp = 0;
        std::memcpy(&disp, reinterpret_cast<const void*>(at + 2), sizeof(disp));
        f.txnNone = at + 6 + static_cast<std::intptr_t>(disp);
        missing += !image.Contains(f.txnNone, sizeof(std::uint32_t));
    }
    if (missing) {
        SHVI_LOG("gta6: Z-ROX money sites: %d of 8 differ; money stays unbound", missing);
        return;
    }
    g_fn = f;
    engine.Bind<std::int32_t(std::uint32_t)>(EngineHash("VI_ITEM_COUNT"), &ItemCount);
    engine.Bind<std::int64_t(std::int32_t)>(EngineHash("VI_CASH"), &Cash);
    engine.Bind<std::int32_t(std::uint32_t, std::int32_t, bool)>(EngineHash("VI_GIVE_ITEM"), &GiveItem);
    engine.Bind<std::int64_t(std::int64_t, bool)>(EngineHash("VI_SET_BANK"), &SetBank);
    engine.Bind<std::int32_t(std::int32_t)>(EngineHash("VI_WALLET_LIMIT"), &WalletLimit);
    SHVI_LOG("gta6: Z-ROX money sites: all 8 bound (VI_ITEM_COUNT, VI_CASH, VI_GIVE_ITEM, VI_SET_BANK, VI_WALLET_LIMIT)");
}
}  // namespace money

// ---------------------------------------------------------------------------------------------
// M0 Mod Menu (GPL-3.0): its no-clip moves the player with the game's own CPed::TeleportInner (rvas.json
// "ped_teleport" 0x1caad90, trainer-engine/src/hook.rs teleport_entity_native), not SET_ENTITY_COORDS. The
// native waits for the ped's update jobs and on larp 1.3.0 faulted and crashed the game when called every
// frame (2026-12-09); TeleportInner moves the ped at once (motion, IK, ragdoll and task anchors cleared).
namespace pedtp {
using weapons::SiteSig;
constexpr SiteSig kTeleportInner{0x01CAAD90, {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53,
                                              0x48, 0x81, 0xEC, 0xB8, 0x09, 0x00, 0x00}, 19};
struct alignas(16) Vec4A { float v[4]; };
using TeleportFn = void (*)(std::uintptr_t ped, const Vec4A* pos, float headingRad, std::uint8_t setHeading,
                            std::uint8_t warp, std::uint8_t flag6, std::uint8_t resetCamPortal);
TeleportFn g_teleport = nullptr;
std::uintptr_t g_playerPed = 0;

int SehTeleport(float x, float y, float z, float headingRad, bool setHeading) {
    __try {
        const auto ped = weapons::Rd<std::uintptr_t>(g_playerPed);
        if (!weapons::Plausible(ped)) return 0;
        const Vec4A at{{x, y, z, 0.0f}};
        g_teleport(ped, &at, headingRad, setHeading ? 1 : 0, 1, 1, 1);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
// int VI_PLAYER_TELEPORT(float x, float y, float z, float headingRad, bool setHeading): moves the player's ped
// (on foot) at once. 1 moved, 0 no player ped, -1 a fault, -2 not on a plugin tick (the game thread only).
std::int32_t Teleport(float x, float y, float z, float headingRad, bool setHeading) {
    if (!t_tickThread) return -2;
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z) || std::fabs(x) > 80000.0f || std::fabs(y) > 80000.0f ||
        std::fabs(z) > 80000.0f)
        return 0;
    return SehTeleport(x, y, z, std::isfinite(headingRad) ? headingRad : 0.0f, setHeading);
}
// M0's give_weapons_batch_native: CInventory::CreateBatchTx(inv, reason, 0, 0), CLoadOutWeapon::AddToTx(&weapon,
// ped, 0, &entry, batch, equip 1, reason), CInventory::SubmitBatchTx(inv, &txId, &batch). The inventory comes from
// M0's get_ped_inv_alt; the reason is its give_loadout_reason. (Z-ROX's single add was refused on larp 1.3.0.)
constexpr SiteSig kInvAlt{0x004DD470, {0x48, 0x83, 0xEC, 0x28, 0xE8, 0x17, 0x00, 0x00, 0x00, 0x48, 0x85, 0xC0, 0x74, 0x09, 0x48, 0x8B}, 16};
constexpr SiteSig kCreateBatch{0x02EC2410, {0x48, 0x83, 0xEC, 0x28, 0x89, 0xD0, 0x48, 0x8D, 0x54, 0x24, 0x27, 0x44, 0x88, 0x02, 0x41, 0x89, 0xC0}, 17};
constexpr SiteSig kAddToTx{0x01011FB0, {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53, 0x48, 0x81, 0xEC, 0xC8, 0x01, 0x00, 0x00}, 19};
constexpr SiteSig kSubmitBatch{0x00DAABA0, {0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x89, 0xD6, 0x49, 0x8B, 0x10}, 13};
constexpr std::uint32_t kLoadoutReason = 0x066532DD;
struct LoadOutWeapon {  // M0 trainer.rs LoadOutWeapon, 0x30 bytes
    std::uint64_t vtable = 0, pad08 = 0, condition = 0;
    std::uint32_t pad18 = 0, weaponHash = 0, altHash = 0, ammo = 0, flags = 0, pad2c = 0;
};
static_assert(sizeof(LoadOutWeapon) == 0x30);
std::uintptr_t (*g_invAlt)(std::uint32_t) = nullptr;
std::uintptr_t (*g_createBatch)(std::uintptr_t, std::uint32_t, std::uint8_t, std::uint8_t) = nullptr;
void (*g_addToTx)(const LoadOutWeapon*, std::uintptr_t, std::uintptr_t, std::uint8_t*, std::uintptr_t, std::uint8_t, std::uint32_t) = nullptr;
void (*g_submitBatch)(std::uintptr_t, std::uint32_t*, std::uintptr_t*) = nullptr;

std::int32_t SehGiveBatch(std::uint32_t hash) {
    __try {
        const auto ped = weapons::Rd<std::uintptr_t>(g_playerPed);
        if (!weapons::Plausible(ped)) return 0;
        const std::uintptr_t inv = g_invAlt(weapons::Rd<std::uint32_t>(ped + weapons::kEntityId));
        if (inv < 0x10000) return -2;
        std::uintptr_t batch = g_createBatch(inv, kLoadoutReason, 0, 0);
        if (batch < 0x10000) return -3;
        LoadOutWeapon w;
        w.weaponHash = hash;
        alignas(16) std::uint8_t entry[0x20] = {};
        g_addToTx(&w, ped, 0, entry, batch, 1, kLoadoutReason);
        std::uint32_t tx = 0;
        g_submitBatch(inv, &tx, &batch);
        return tx ? static_cast<std::int32_t>(tx & 0x7FFFFFFF) | 1 : -4;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -5; }
}
// int VI_GIVE_WEAPON_BATCH(u32 hash): M0's way of giving a weapon. > 0 the game took the transaction, 0 no
// player ped, -2 no inventory, -3 no batch, -4 no transaction, -5 a fault, -6 not on a plugin tick.
std::int32_t GiveBatch(std::uint32_t hash) {
    if (!t_tickThread) return -6;
    return hash ? SehGiveBatch(hash) : -4;
}

// M0's ped creation (hook.rs start_ped_spawn_full, finish_ped_spawn_now, apply_metaped_outfit_for_ped): the
// model id from the 64-bit key, an async model request, then PedCreationParams ctor, CreatePedDirect, random
// variation, AddPedToWorld, a random MetaPed outfit (so the person is dressed and seen) and the alpha reset. Our
// script-wrapper creation made nobody on larp 1.3.0 (2026-12-09).
constexpr SiteSig kModelIdFrom64{0x000BF810, {0x56, 0x57, 0x55, 0x53, 0x48, 0x85, 0xC9, 0x74, 0x4B, 0x44, 0x8B, 0x15}, 12};
constexpr SiteSig kRequestModelAsync{0x007A0F90, {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x38}, 16};
constexpr SiteSig kHasModelLoaded{0x03B254C0, {0xE9, 0x2B, 0x2B, 0x6C, 0x01, 0xCC, 0xCC, 0xCC}, 8};
constexpr SiteSig kReleaseModel{0x052D56F0, {0x56, 0x48, 0x83, 0xEC, 0x20, 0x0F, 0xB7, 0x01, 0xA9, 0xFF, 0x3F, 0x00, 0x00}, 13};
constexpr SiteSig kPedParamsCtor{0x009AC2E0, {0x56, 0x57, 0x48, 0x83, 0xEC, 0x38, 0xC5, 0xF8, 0x29, 0x74, 0x24, 0x20}, 12};
constexpr SiteSig kCreatePedDirect{0x03B6A750, {0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x80, 0x79, 0x08, 0x22}, 11};
constexpr SiteSig kPedRandomVariation{0x0128AC60, {0x56, 0x53, 0x48, 0x83, 0xEC, 0x58, 0x44, 0x89, 0xC3, 0x41, 0x89, 0xD0}, 12};
constexpr SiteSig kAddPedToWorld{0x00CB5900, {0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x38, 0x48, 0x85, 0xC9}, 15};
constexpr SiteSig kResetEntityAlpha{0x03C28C50, {0x56, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x85, 0xC9, 0x74, 0x4F}, 10};
constexpr SiteSig kPickRandomOutfit{0x0075F0E0, {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x48, 0x89, 0xCE, 0x89, 0xD1, 0x4C, 0x89, 0xC7}, 14};
constexpr SiteSig kStreamApplyOutfit{0x02797AE0, {0x56, 0x57, 0x48, 0x81, 0xEC, 0x98, 0x00, 0x00, 0x00, 0x4D, 0x89, 0xCA}, 12};
struct alignas(16) Mat44 { float m[16]; };
struct alignas(16) PedParams { std::uint8_t raw[0x180]; };
struct OutfitHandle { std::uint32_t outfitHash = 0, metapedKey = 0, flags = 0; };
struct alignas(16) Zero32 { std::uint64_t q[4] = {}; };
struct PedFns {
    void (*modelId)(std::uint64_t, std::uint32_t*, std::uint32_t) = nullptr;
    void (*request)(std::uint32_t*, const std::uint32_t*, const std::uint8_t*, const std::uint32_t*, std::uint8_t, std::uint8_t,
                    std::uint8_t, std::uint8_t*) = nullptr;
    std::uint8_t (*loaded)(const std::uint32_t*) = nullptr;
    void (*release)(std::uint32_t*) = nullptr;
    void* (*ctor)(PedParams*, const std::uint32_t*, const Mat44*) = nullptr;
    std::uintptr_t (*create)(PedParams*) = nullptr;
    void (*variation)(std::uintptr_t, std::uint32_t, std::uint32_t) = nullptr;
    void (*addWorld)(std::uintptr_t, std::uint32_t, std::uint32_t, std::uint32_t, std::uint64_t, std::uint8_t) = nullptr;
    void (*resetAlpha)(std::uintptr_t) = nullptr;
    OutfitHandle* (*pickOutfit)(OutfitHandle*, std::uint32_t, const std::uint8_t*) = nullptr;
    void (*applyOutfit)(std::uint32_t*, std::uintptr_t, std::uint8_t, const OutfitHandle*, std::uint8_t, const Zero32*) = nullptr;
} g_ped;
struct PendingModel { std::uint64_t key = 0; std::uint32_t token = 0; int tries = 0; } g_pendingModel;

void SehRelease(std::uint32_t* token) {
    __try {
        if (*token & 0x3FFF) g_ped.release(token);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    *token = 0;
}
std::int32_t SehSpawnPed(std::uint64_t key, float x, float y, float z, float heading) {
    __try {
        std::uint32_t id = 0x3FFFFF;
        g_ped.modelId(key, &id, 0);
        if ((id & 0x3FFFFF) == 0x3FFFFF) g_ped.modelId(key, &id, 1);
        if ((id & 0x3FFFFF) == 0x3FFFFF) return -2;
        if (g_pendingModel.key != key) {
            SehRelease(&g_pendingModel.token);
            g_pendingModel = PendingModel{key, 0, 0};
            const std::uint32_t zero = 0;
            const std::uint8_t look[16] = {};
            alignas(16) std::uint8_t zero16[16] = {};
            g_ped.request(&g_pendingModel.token, &id, look, &zero, 9, 1, 0, zero16);
        }
        if (!g_ped.loaded(&g_pendingModel.token)) {
            if (++g_pendingModel.tries > 300) {
                SehRelease(&g_pendingModel.token);
                g_pendingModel = PendingModel{};
                return -3;
            }
            return 2;  // still streaming: ask again next frame
        }
        const float fx = -std::sin(heading), fy = std::cos(heading);
        const Mat44 mat{{fy, -fx, 0, 0, fx, fy, 0, 0, 0, 0, 1, 0, x, y, z, 0}};
        PedParams params{};
        g_ped.ctor(&params, &id, &mat);
        const std::uint16_t one = 1, six = 6;
        const std::uint32_t seven = 7;
        std::memcpy(params.raw + 0x00, &one, 2);
        std::memcpy(params.raw + 0x04, &seven, 4);
        std::memcpy(params.raw + 0x08, &six, 2);
        params.raw[0x60] = 0;
        params.raw[0x64] = 1;
        params.raw[0x69] = 1;
        const std::uintptr_t ped = g_ped.create(&params);
        SehRelease(&g_pendingModel.token);
        g_pendingModel = PendingModel{};
        if (ped < 0x10000) return -4;
        g_ped.variation(ped, 0, 0);
        g_ped.addWorld(ped, 0, 0, 0, 0, 0);
        OutfitHandle oh;
        g_ped.pickOutfit(&oh, id, nullptr);
        if (oh.outfitHash) {
            std::uint32_t outToken[4] = {};
            const Zero32 zero;
            g_ped.applyOutfit(outToken, ped, 2, &oh, 0, &zero);
        }
        g_ped.resetAlpha(ped);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -5; }
}
// int VI_SPAWN_PED(u64 model, float x, float y, float z, float headingRad): M0's way of creating a person.
// 1 made (the plugin finds it near the point), 2 the model is still streaming (call again next frame), -2 no such
// model, -3 the model never loaded, -4 the game made no ped, -5 a fault, -6 not on a plugin tick.
std::int32_t SpawnPed(std::uint64_t key, float x, float y, float z, float heading) {
    if (!t_tickThread) return -6;
    if (!key || !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z) || std::fabs(x) > 80000.0f || std::fabs(y) > 80000.0f)
        return -2;
    return SehSpawnPed(key, x, y, z, std::isfinite(heading) ? heading : 0.0f);
}

void Bind(const pe::Region& image, EngineTable& engine) {
    int missing = !weapons::Global(image, weapons::kFindPlayerPed, 4, &g_playerPed);
    {
        int p = !weapons::At(image, kModelIdFrom64, g_ped.modelId);
        p += !weapons::At(image, kRequestModelAsync, g_ped.request);
        p += !weapons::At(image, kHasModelLoaded, g_ped.loaded);
        p += !weapons::At(image, kReleaseModel, g_ped.release);
        p += !weapons::At(image, kPedParamsCtor, g_ped.ctor);
        p += !weapons::At(image, kCreatePedDirect, g_ped.create);
        p += !weapons::At(image, kPedRandomVariation, g_ped.variation);
        p += !weapons::At(image, kAddPedToWorld, g_ped.addWorld);
        p += !weapons::At(image, kResetEntityAlpha, g_ped.resetAlpha);
        p += !weapons::At(image, kPickRandomOutfit, g_ped.pickOutfit);
        p += !weapons::At(image, kStreamApplyOutfit, g_ped.applyOutfit);
        if (p) SHVI_LOG("gta6: M0 ped creation sites: %d of 11 differ; VI_SPAWN_PED stays unbound", p);
        else {
            engine.Bind<std::int32_t(std::uint64_t, float, float, float, float)>(EngineHash("VI_SPAWN_PED"), &SpawnPed);
            SHVI_LOG("gta6: M0 ped creation sites: all 11 bound (VI_SPAWN_PED)");
        }
    }
    if (!missing) {
        int w = !weapons::At(image, kInvAlt, g_invAlt);
        w += !weapons::At(image, kCreateBatch, g_createBatch);
        w += !weapons::At(image, kAddToTx, g_addToTx);
        w += !weapons::At(image, kSubmitBatch, g_submitBatch);
        if (w) SHVI_LOG("gta6: M0 weapon sites: %d of 4 differ; VI_GIVE_WEAPON_BATCH stays unbound", w);
        else {
            engine.Bind<std::int32_t(std::uint32_t)>(EngineHash("VI_GIVE_WEAPON_BATCH"), &GiveBatch);
            SHVI_LOG("gta6: M0 weapon sites: all 4 bound (VI_GIVE_WEAPON_BATCH)");
        }
    }
    missing += !weapons::At(image, kTeleportInner, g_teleport);
    if (missing) {
        SHVI_LOG("gta6: M0 ped teleport sites: %d of 2 differ; VI_PLAYER_TELEPORT stays unbound", missing);
        return;
    }
    engine.Bind<std::int32_t(float, float, float, float, bool)>(EngineHash("VI_PLAYER_TELEPORT"), &Teleport);
    SHVI_LOG("gta6: M0 ped teleport sites: both bound (VI_PLAYER_TELEPORT)");
}
}  // namespace pedtp

void Bind(const pe::Region& image, EngineTable& engine) {
    pedtp::Bind(image, engine);
    weapons::Bind(image, engine);
    scenes::Bind(image, engine);
    hud::Bind(image, engine);
    run::Bind(image, engine);
    money::Bind(image, engine);
    if (std::uintptr_t read = Site(image, kWaypointMgrRead, kWaypointMgrReadSig, sizeof(kWaypointMgrReadSig))) {
        std::int32_t disp = 0;
        std::memcpy(&disp, reinterpret_cast<const void*>(read + 3), sizeof(disp));
        const std::uintptr_t global = read + 7 + static_cast<std::intptr_t>(disp);
        if (image.Contains(global, sizeof(std::uintptr_t))) {
            g_waypointMgr = global;
            engine.Bind<bool(float*, float*)>(EngineHash("VI_GET_WAYPOINT"), &Waypoint);
        }
    }
    if (std::uintptr_t fn = Site(image, kHeightMapHeight, kHeightMapHeightSig, sizeof(kHeightMapHeightSig))) {
        g_heightMap = reinterpret_cast<float (*)(float, float)>(fn);
        engine.Bind<float(float, float)>(EngineHash("VI_GET_TERRAIN_HEIGHT"), &TerrainHeight);
    }
    SHVI_LOG("gta6: Z-ROX waypoint sites: VI_GET_WAYPOINT %s, VI_GET_TERRAIN_HEIGHT %s",
             g_waypointMgr ? "bound" : "unbound (signature differs)", g_heightMap ? "bound" : "unbound (signature differs)");
}
}  // namespace zrox

// ABI 1.9 script contexts. Build 1794606036 only. A script instance (the instance list) has module +0x270, name
// hash +0x2B8, state +0x344, id +0x348 and its VM thread at +0x388; the VM thread points back at it from +0x08.
// TLS +0x1478 holds the VM thread of the calling script. The game finds the calling script from the VM thread's
// owner id and searches that script's module (+0x270) for script types. Instances all run the worker program
// B407AF85. Named scripts such as story000 are entries of the thread array (GTA6ScriptFinder), with the same layout
// but no VM thread. For both, the current VM thread's owner is pointed at the script and a frame running its
// module is pushed on that VM thread until the context ends. An instance's own VM thread is never touched: it may
// be running on another thread.
namespace script_context {
inline constexpr std::uintptr_t kThreadArrayRva = 0x9DF7858;
inline constexpr std::uintptr_t kThreadCountRva = 0x9DF7860;
inline constexpr std::size_t kModule = 0x270;
inline constexpr std::size_t kNameHash = 0x2B8;
inline constexpr std::size_t kState = 0x344;
inline constexpr std::size_t kId = 0x348;
inline constexpr std::size_t kVmThread = 0x388;
inline constexpr std::size_t kVmOwner = 0x08;
inline constexpr std::size_t kModuleNameHash = 0x10;
inline constexpr std::uint32_t kMaxThreads = 4096;
inline constexpr std::size_t kMaxDepth = 8;

struct Saved {
    std::uintptr_t slot, previous;
};
// One open context: the current VM thread's owner and frame pointer (+0x48) before it.
// Only the calling thread's own VM thread is changed: another script's VM thread may be running elsewhere.
struct Entry {
    Saved owner;
    Saved frame;
};
thread_local Entry t_stack[kMaxDepth];
thread_local std::size_t t_depth = 0;

bool Plausible(std::uintptr_t p) { return p > 0x10000 && p < 0x7FFFFFFFFFFFull && (p & 7) == 0; }

// True when script `g` is called `program`, by its own name or by its module's.
bool NamedAs(std::uintptr_t g, std::uint32_t program) {
    if (*reinterpret_cast<const std::uint32_t*>(g + kNameHash) == program) return true;
    const auto module = *reinterpret_cast<const std::uintptr_t*>(g + kModule);
    return Plausible(module) && *reinterpret_cast<const std::uint32_t*>(module + kModuleNameHash) == program;
}

// Script instance `g` when it is live and called `program`, else 0.
std::uintptr_t LiveInstanceOf(std::uintptr_t g, std::uint32_t program) {
    if (!Plausible(g) || !NamedAs(g, program)) return 0;
    const std::uint32_t id = *reinterpret_cast<const std::uint32_t*>(g + kId);
    const auto vm = *reinterpret_cast<const std::uintptr_t*>(g + kVmThread);
    if (!id || !Plausible(vm) || *reinterpret_cast<const std::uintptr_t*>(vm + kVmOwner) != g) return 0;
    return g;
}

// A live script instance called `program`, or 0. Reads only, under SEH.
std::uintptr_t SehFindInstance(std::uintptr_t instances, std::uint32_t program) {
    std::uintptr_t found = 0;
    __try {
        if (!instances) return 0;
        gta6::script::ForEachInstance(instances, [&](std::uintptr_t inst, std::uintptr_t) {
            if (!found) found = LiveInstanceOf(inst, program);
        });
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        found = 0;
    }
    return found;
}

// A running thread array entry named `program`, or 0. Reads only, under SEH.
std::uintptr_t SehFindArrayEntry(std::uintptr_t image, std::uint32_t program) {
    __try {
        const auto arr = *reinterpret_cast<const std::uintptr_t*>(image + kThreadArrayRva);
        const auto count = *reinterpret_cast<const std::uint16_t*>(image + kThreadCountRva);
        if (!Plausible(arr) || count > kMaxThreads) return 0;
        for (std::uint32_t i = 0; i < count; ++i) {
            const auto g = reinterpret_cast<const std::uintptr_t*>(arr)[i];
            if (!Plausible(g)) continue;
            if (!Plausible(*reinterpret_cast<const std::uintptr_t*>(g + kModule)) || !NamedAs(g, program)) continue;
            const std::uint8_t state = *reinterpret_cast<const std::uint8_t*>(g + kState);
            const std::uint32_t id = *reinterpret_cast<const std::uint32_t*>(g + kId);
            if (id && state >= 1 && state <= 3) return g;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return 0;
}

// Pushes a frame running the module of script `g` on VM thread `vm` (gta6::script::PushProgramFrame).
// `g` was matched by its own name or its module's (NamedAs), so an instance runs its own module, such as
// the worker program B407AF85. Fills `out` and returns true, or returns false and changes nothing.
bool SehPushFrame(std::uintptr_t vm, std::uintptr_t g, Saved* out) {
    __try {
        const auto prog = *reinterpret_cast<const std::uintptr_t*>(g + kModule);
        if (!Plausible(prog)) return false;
        const std::uintptr_t prev = gta6::script::PushProgramFrame(vm, prog);
        if (!prev) return false;
        *out = {vm + gta6::script::thread::kFrame, prev};
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Puts back one entry: the frame first, then the owner.
void Restore(const Entry& e) {
    *reinterpret_cast<std::uintptr_t*>(e.frame.slot) = e.frame.previous;
    *reinterpret_cast<std::uintptr_t*>(e.owner.slot) = e.owner.previous;
}

// Sets the open contexts aside while it lives, so the calling script is the plugin's own again,
// then puts them back as they were. The pushed frames stay in place in between.
class Suspended {
public:
    Suspended() : depth_(t_depth) {
        for (std::size_t i = depth_; i-- > 0;) {
            now_[i] = {Read(t_stack[i].owner.slot), Read(t_stack[i].frame.slot)};
            Restore(t_stack[i]);
        }
    }
    ~Suspended() {
        for (std::size_t i = 0; i < depth_; ++i) {
            *reinterpret_cast<std::uintptr_t*>(t_stack[i].frame.slot) = now_[i].frame;
            *reinterpret_cast<std::uintptr_t*>(t_stack[i].owner.slot) = now_[i].owner;
        }
    }
    Suspended(const Suspended&) = delete;
    Suspended& operator=(const Suspended&) = delete;

private:
    static std::uintptr_t Read(std::uintptr_t slot) { return *reinterpret_cast<const std::uintptr_t*>(slot); }
    struct Values {
        std::uintptr_t owner, frame;
    };
    std::size_t depth_;
    Values now_[kMaxDepth]{};
};

// The VM thread in TLS when it has a readable owner, or 0.
std::uintptr_t SehCurrentVmThread(std::uintptr_t slot) {
    __try {
        const auto vm = *reinterpret_cast<const std::uintptr_t*>(slot);
        if (!Plausible(vm) || !Plausible(*reinterpret_cast<const std::uintptr_t*>(vm + kVmOwner))) return 0;
        return vm;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

// Logs the instance list, for a lookup that found nothing.
void SehLogInstances(std::uintptr_t instances) {
    __try {
        if (!instances) {
            SHVI_LOG("gta6:   no instance list");
            return;
        }
        std::size_t n = gta6::script::ForEachInstance(instances, [&](std::uintptr_t g, std::uintptr_t) {
            const auto m = *reinterpret_cast<const std::uintptr_t*>(g + kModule);
            const auto vm = *reinterpret_cast<const std::uintptr_t*>(g + kVmThread);
            SHVI_LOG("gta6:   instance %p name %08X module %08X state %u id %u vm %p back %p", reinterpret_cast<void*>(g),
                     *reinterpret_cast<const std::uint32_t*>(g + kNameHash),
                     Plausible(m) ? *reinterpret_cast<const std::uint32_t*>(m + kModuleNameHash) : 0,
                     *reinterpret_cast<const std::uint8_t*>(g + kState), *reinterpret_cast<const std::uint32_t*>(g + kId),
                     reinterpret_cast<void*>(vm),
                     reinterpret_cast<void*>(Plausible(vm) ? *reinterpret_cast<const std::uintptr_t*>(vm + kVmOwner) : 0));
        });
        SHVI_LOG("gta6:   %zu instances", n);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        SHVI_LOG("gta6: script context: instance list read faulted");
    }
}

// Logs the thread array and the calling thread's owner, for a lookup that found nothing.
void SehLogThreads(std::uintptr_t image, std::uintptr_t tls, std::size_t tlsOffset, std::uint32_t program) {
    __try {
        const auto arr = *reinterpret_cast<const std::uintptr_t*>(image + kThreadArrayRva);
        const auto count = *reinterpret_cast<const std::uint16_t*>(image + kThreadCountRva);
        const auto cur = tls ? *reinterpret_cast<const std::uintptr_t*>(tls + tlsOffset) : 0;
        const auto owner = Plausible(cur) ? *reinterpret_cast<const std::uintptr_t*>(cur + kVmOwner) : 0;
        SHVI_LOG("gta6: script context 0x%08X not found: thread array %p, %u threads; current VM thread %p, owner %p",
                 program, reinterpret_cast<void*>(arr), count, reinterpret_cast<void*>(cur), reinterpret_cast<void*>(owner));
        if (Plausible(owner)) {
            const auto m = *reinterpret_cast<const std::uintptr_t*>(owner + kModule);
            SHVI_LOG("gta6:   owner: name %08X module %p (%08X) state %u id %u vm %p",
                     *reinterpret_cast<const std::uint32_t*>(owner + kNameHash), reinterpret_cast<void*>(m),
                     Plausible(m) ? *reinterpret_cast<const std::uint32_t*>(m + kModuleNameHash) : 0,
                     *reinterpret_cast<const std::uint8_t*>(owner + kState), *reinterpret_cast<const std::uint32_t*>(owner + kId),
                     reinterpret_cast<void*>(*reinterpret_cast<const std::uintptr_t*>(owner + kVmThread)));
        }
        if (!Plausible(arr) || count > kMaxThreads) return;
        for (std::uint32_t i = 0; i < count; ++i) {
            const auto g = reinterpret_cast<const std::uintptr_t*>(arr)[i];
            if (!Plausible(g)) continue;
            const auto m = *reinterpret_cast<const std::uintptr_t*>(g + kModule);
            const auto vm = *reinterpret_cast<const std::uintptr_t*>(g + kVmThread);
            SHVI_LOG("gta6:   [%u] %p name %08X module %08X state %u id %u vm %p back %p%s", i, reinterpret_cast<void*>(g),
                     *reinterpret_cast<const std::uint32_t*>(g + kNameHash),
                     Plausible(m) ? *reinterpret_cast<const std::uint32_t*>(m + kModuleNameHash) : 0,
                     *reinterpret_cast<const std::uint8_t*>(g + kState), *reinterpret_cast<const std::uint32_t*>(g + kId),
                     reinterpret_cast<void*>(vm),
                     reinterpret_cast<void*>(Plausible(vm) ? *reinterpret_cast<const std::uintptr_t*>(vm + kVmOwner) : 0),
                     g == owner ? " <- current" : "");
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        SHVI_LOG("gta6: script context: thread list read faulted");
    }
}

// Puts back every context the tick left open, newest first.
std::size_t Unwind() {
    const std::size_t open = t_depth;
    while (t_depth) Restore(t_stack[--t_depth]);
    return open;
}
}  // namespace script_context

// Runs after each outermost script_call. The gate pins the first thread and spaces ticks
// (scripts call many times a frame), so plugins tick about once a frame on the script thread.
void TickAfterScriptCall() {
    if (!g_vi.tick) return;
    static std::atomic<std::uint64_t> ticks{0};
    // One tick at a time: script calls arrive on several worker threads.
    static std::atomic_flag busy = ATOMIC_FLAG_INIT;
    if (busy.test_and_set(std::memory_order_acquire)) return;
    struct Release { ~Release() { busy.clear(std::memory_order_release); } } release;
    const bool storyTick = g_wantStoryTick.load(std::memory_order_relaxed) && IsMainStoryTick() &&
                           g_wantStoryTick.exchange(false, std::memory_order_relaxed);
    // A refused ped creation waits for a tick after a game call whose own script may create (at most every 15 ms).
    bool createTick = false;
    if (g_createOwnerOn && g_heaps.imageBase) {
        const std::uint64_t now = NowUs();
        static std::uint64_t lastCreateTick = 0;
        std::uint32_t ownerId = 0;
        if (now < g_wantCreateUntilUs.load(std::memory_order_relaxed) && now - lastCreateTick >= 15000 &&
            SehOwnerAllowed(g_heaps.imageBase, &ownerId)) {
            createTick = true;
            lastCreateTick = now;
            if (g_createLogged.fetch_add(1) < 12)
                SHVI_LOG("gta6: extra tick for creation on OS thread %lu (script instance %u may create)", GetCurrentThreadId(), ownerId);
        }
    }
    // A ped creation that found no owning script on its tick asked for one tick after a call that has one.
    const bool ownerTick = g_wantOwnerTick.load(std::memory_order_relaxed) && SehOwnerMayCreate() &&
                           g_wantOwnerTick.exchange(false, std::memory_order_relaxed);
    if (!g_vi.gate.Allow(GetCurrentThreadId(), NowUs()) && !storyTick && !createTick && !ownerTick) return;
    g_tickThreadId.store(GetCurrentThreadId(), std::memory_order_release);
    std::uint64_t n = ticks.fetch_add(1, std::memory_order_relaxed);
    if (n == 0) SHVI_LOG("gta6: first tick (after script_call, thread %lu)", GetCurrentThreadId());
    // T1.4 runtime check: script_call rate per tick (async continuations resume through it).
    static std::uint64_t lastCalls = 0;
    if (n % 600 == 599) {
        std::uint64_t c = g_call.calls.load(std::memory_order_relaxed);
        SHVI_LOG("gta6: script_call %.1f per tick over the last 600 ticks; tick thread %lu, moved %llu time(s)",
                 double(c - lastCalls) / 600.0, g_vi.gate.Thread(), static_cast<unsigned long long>(g_vi.gate.Repins()));
        lastCalls = c;
    }
    gta6::ScopedScriptThread ctx(g_vi.threadMode, g_vi.threadEngine);
    MakePendingMoves();
    g_vi.tick();
    if (std::size_t open = script_context::Unwind()) {
        static std::atomic<int> logged{0};
        if (logged.fetch_add(1) < 8) SHVI_LOG("gta6: %zu script context(s) left open over a wait, put back", open);
    }
}

// No C++ objects in here: __try can't coexist with unwinding in one frame.
bool ReadModeFields(std::uintptr_t global, std::uint32_t* cur, std::uint32_t* req) {
    __try {
        auto obj = *reinterpret_cast<const std::uintptr_t*>(global);
        if (!obj) return false;
        *cur = *reinterpret_cast<const std::uint32_t*>(obj + gta6::kModeCurrentOffset);
        *req = *reinterpret_cast<const std::uint32_t*>(obj + gta6::kModeRequestedOffset);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Entity API helpers (ABI 1.2). No C++ objects in these frames (__try).
using EntityResolveFn = void* (*)(const std::uint64_t* ref);
using EntityMakeRefFn = void (*)(void* obj, std::uint64_t* out, int mode);
std::size_t SehLiveItems(std::uintptr_t poolGlobal, std::uintptr_t* out, std::size_t max, bool* ok) {
    __try {
        auto p = *reinterpret_cast<const std::uintptr_t*>(poolGlobal);
        *ok = true;
        return p ? gta6::ecs::LiveItems(p, out, max) : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *ok = false;
        return 0;
    }
}
// mode 2 is what every script command passes: it gives the entity's script reference and makes one when the
// entity has none. Mode 0 only looks: an entity nobody referenced yet gives a null reference.
bool SehMakeRef(EntityMakeRefFn fn, std::uintptr_t obj, std::uint64_t* out, int mode = 2) {
    __try {
        out[0] = out[1] = 0;
        fn(reinterpret_cast<void*>(obj), out, mode);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out[0] = out[1] = 0;
        return false;
    }
}
// A new script reference takes an entry of a fixed pool (0x1498F84A0 on build 1794606036: base, entry size,
// capacity at +12, entries in use at +16) that the entity keeps until it dies. The engine traps when the pool
// is empty, in our call and then in its own (seen 2026-12-06: 961 trapped calls of ours, then the game's own
// one ended the process). So enumeration makes new references only while the pool keeps a reserve.
struct RefPoolState { std::uint32_t capacity = 0, used = 0; bool ok = false; };
RefPoolState SehRefPool(std::uintptr_t global) {
    RefPoolState r;
    __try {
        auto pool = *reinterpret_cast<const std::uintptr_t*>(global);
        if (!pool) return r;
        r.capacity = *reinterpret_cast<const std::uint32_t*>(pool + 12);
        r.used = *reinterpret_cast<const std::uint32_t*>(pool + 16);
        r.ok = r.capacity != 0 && r.used <= r.capacity;
    } __except (EXCEPTION_EXECUTE_HANDLER) { r.ok = false; }
    return r;
}
// T1.13: copies the version string once it is non-empty. False while empty or unreadable.
bool SehReadVersion(std::uintptr_t at, char* out, std::size_t n) {
    __try {
        const char* p = reinterpret_cast<const char*>(at);
        std::size_t i = 0;
        for (; i + 1 < n && p[i]; ++i) out[i] = (p[i] >= 0x20 && p[i] < 0x7F) ? p[i] : '?';
        out[i] = 0;
        return i > 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
// T1.9 (static): the player's CPed object global is set once a player ped exists
// and cleared by 0x1427FA0E0 on teardown. 1 = set, 0 = null, -1 = unreadable.
int SehReadPlayerPed(std::uintptr_t global) {
    __try {
        return *reinterpret_cast<const std::uintptr_t*>(global) != 0 ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}
void* SehResolve(EntityResolveFn fn, const std::uint64_t* ref) {
    __try {
        return fn(ref);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

// A vehicle's items and paint (vi_vehicle_items.h). The removal reads the title's TLS, so these run only from a
// plugin tick, on the game's script thread.
namespace vitems = gta6::vehicle_items;
std::int32_t VehicleItemsLog(std::uint64_t lo, std::uint64_t hi) {
    return t_tickThread ? vitems::LogItems(lo, hi) : vitems::kNotGameThread;
}
std::int32_t VehicleItemsRead(std::uint64_t lo, std::uint64_t hi, std::uint64_t out, std::int32_t max) {
    return t_tickThread ? vitems::ReadItemPairs(lo, hi, reinterpret_cast<std::uint32_t*>(out), max) : vitems::kNotGameThread;
}
std::int32_t VehicleTrackerCount(std::uint64_t lo, std::uint64_t hi) {
    return t_tickThread ? vitems::TrackerCount(lo, hi) : vitems::kNotGameThread;
}
std::int32_t VehicleRemoveTrackers(std::uint64_t lo, std::uint64_t hi) {
    return t_tickThread ? vitems::RemoveTrackers(lo, hi) : vitems::kNotGameThread;
}
std::int64_t VehicleGetPaint(std::uint64_t lo, std::uint64_t hi, std::int32_t which) {
    return t_tickThread ? vitems::GetPaint(lo, hi, which) : vitems::kNotGameThread;
}
std::int32_t VehicleSetPaint(std::uint64_t lo, std::uint64_t hi, std::int32_t which, std::uint32_t rgb) {
    return t_tickThread ? vitems::SetPaint(lo, hi, which, rgb) : vitems::kNotGameThread;
}

// The map's fog of war (vi_map_fog.h): byte writes the game's render reads, made from a plugin tick.
namespace mapfog = gta6::map_fog;
std::int32_t MapFogReveal(bool on) { return t_tickThread ? mapfog::Reveal(on) : mapfog::kNotGameThread; }
// Kerosene's engine features (vi_kerosene.h): first person, snow level, clothes on the live ped. Plugin tick only.
namespace kero = gta6::kerosene;
std::int32_t FirstPersonSet(std::int32_t want) { return t_tickThread ? kero::fp::Set(want) : kero::kNotGameThread; }
std::int32_t SnowLevelSet(float level) { return t_tickThread ? kero::snow::Set(level) : kero::kNotGameThread; }
std::int32_t MetapedList(std::uint64_t lo, std::uint64_t hi, std::uint64_t out, std::int32_t max) {
    return t_tickThread ? kero::metaped::List(lo, hi, reinterpret_cast<std::uint32_t*>(out), max) : kero::kNotGameThread;
}
std::int32_t MetapedRemove(std::uint64_t lo, std::uint64_t hi, std::uint64_t cats, std::int32_t n) {
    return t_tickThread ? kero::metaped::Remove(lo, hi, reinterpret_cast<const std::uint32_t*>(cats), n) : kero::kNotGameThread;
}
std::int32_t MetapedDress(std::uint64_t lo, std::uint64_t hi, std::uint64_t items, std::int32_t n) {
    return t_tickThread ? kero::metaped::Dress(lo, hi, reinterpret_cast<const std::uint32_t*>(items), n) : kero::kNotGameThread;
}
std::int32_t MapFogState() { return t_tickThread ? mapfog::StateBits() : mapfog::kNotGameThread; }
// Kerosene's wallet (vi_wallet.h): wallet, bank and stash through the game's own inventory code. Plugin tick only.
std::int32_t MoneyBucketSet(std::int32_t bucket, std::int64_t value) {
    return t_tickThread ? gta6::kwallet::SetBucket(bucket, value) : gta6::kwallet::kNotGameThread;
}
std::int64_t MoneyBalance(std::int32_t which) { return t_tickThread ? gta6::kwallet::Balance(which) : gta6::kwallet::kNotGameThread; }

// VI_PIN_OBJECT(pin) -> where the pinned object is now (0: none). The script runtime moves objects, so the address a
// native returned goes stale; the strong handle the pin holds follows the object (Kerosene 0.9 spawn.cpp,
// resolveStrong): current heap at TLS +0x1470, its handle slots at +0x1610 and their stride at +0x161C.
std::uint64_t SehPinObjectAt(std::uintptr_t tls, std::uint32_t handle) {
    __try {
        const std::uintptr_t heap = *reinterpret_cast<const std::uintptr_t*>(tls + 0x1470);
        if (!heap) return 0;
        const std::uintptr_t slots = *reinterpret_cast<const std::uintptr_t*>(heap + 0x1610);
        const std::uint32_t stride = *reinterpret_cast<const std::uint32_t*>(heap + 0x161C);
        if (!slots || !stride) return 0;
        return *reinterpret_cast<const std::uint64_t*>(slots + std::uint64_t((handle >> 4) & 0xFFFFFF) * stride) & 0x00FFFFFFFFFFFFFFull;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}
// 1 when this tick's script instance may own entities; else 0, and an extra tick is asked from one that may. A player
// switch into a ped made under another script's ownership closed the game (2026-12-08): the switch waits for this.
std::int32_t ScriptCanOwn() {
    if (!t_tickThread) return -3;
    if (SehOwnerMayCreate()) return 1;
    g_wantOwnerTick.store(true, std::memory_order_relaxed);
    return 0;
}
std::int32_t RainbomizerSet(std::int32_t traffic, std::int32_t people) {
    return t_tickThread ? gta6::rainbo::Set(traffic != 0, people != 0) : gta6::rainbo::kNotGameThread;
}
std::int32_t SkyColorSet(std::int32_t on, float r, float g, float b) {
    return t_tickThread ? gta6::sky::Set(on != 0, r, g, b) : gta6::sky::kNotGameThread;
}
std::uint64_t PinObjectAt(std::uint64_t pin) {
    if (!t_tickThread || pin == 0 || pin > ScriptPins::kSlots) return 0;
    const std::uintptr_t tls = EngineTlsBlock();
    if (!tls) return 0;
    std::uint32_t handle = 0;
    {
        std::lock_guard lock(g_pins.mu);
        const std::uint32_t i = static_cast<std::uint32_t>(pin - 1);
        if (!g_pins.used[i]) return 0;
        handle = g_pins.holders[i].w[0];
    }
    return handle ? SehPinObjectAt(tls, handle) : 0;
}

// Menyoo DX12 ports (vi_menyoo.h): mission controls read the title's TLS, so all of them run from a plugin tick.
namespace mport = gta6::menyoo;
std::int32_t MissionUiAction(std::int32_t action) {
    return t_tickThread ? mport::MissionUiAction(action) : mport::kNotGameThread;
}
std::int64_t ClockMsPerMinute(std::uint32_t ms) { return t_tickThread ? mport::ClockMsPerMinute(ms) : mport::kNotGameThread; }
std::int32_t EntitySetScale(std::uint64_t lo, std::uint64_t hi, float scale) {
    return t_tickThread ? mport::EntitySetScale(lo, hi, scale) : mport::kNotGameThread;
}
std::int32_t LodScale(float scale) { return t_tickThread ? mport::LodScale(scale) : mport::kNotGameThread; }
std::int32_t VehicleModList(std::uint64_t lo, std::uint64_t hi, std::uint32_t category, std::uint32_t* out, std::int32_t max) {
    return t_tickThread ? mport::VehicleModList(lo, hi, category, out, max) : mport::kNotGameThread;
}
std::int32_t VehicleApplyVariation(std::uint64_t lo, std::uint64_t hi) {
    return t_tickThread ? mport::VehicleApplyVariation(lo, hi) : mport::kNotGameThread;
}
std::int32_t VehicleEngineSet(std::uint64_t lo, std::uint64_t hi, std::int32_t what, float value) {
    return t_tickThread ? mport::VehicleEngineSet(lo, hi, what, value) : mport::kNotGameThread;
}
std::int32_t VehicleHasExtras(std::uint64_t lo, std::uint64_t hi) {
    return t_tickThread ? mport::VehicleHasExtras(lo, hi) : mport::kNotGameThread;
}
std::int32_t TimeScaleMaxMode(bool on) { return t_tickThread ? mport::TimeScaleMaxMode(on) : mport::kNotGameThread; }
std::int64_t StatGetInt(std::uint32_t base, std::uint32_t perm, std::uint32_t prefix) {
    return t_tickThread ? mport::StatGetInt(base, perm, prefix) : mport::kStatError + mport::kNotGameThread;
}
std::int32_t StatSetInt(std::uint32_t base, std::uint32_t perm, std::uint32_t prefix, std::int32_t value) {
    return t_tickThread ? mport::StatSetInt(base, perm, prefix, value) : mport::kNotGameThread;
}
std::int32_t SetWaypoint(float x, float y, float z) { return t_tickThread ? mport::SetWaypoint(x, y, z) : mport::kNotGameThread; }
float GroundHeight(float x, float y) { return t_tickThread ? mport::GroundHeight(x, y) : std::nanf(""); }
std::int32_t WaterSetLevel(float offset) { return t_tickThread ? mport::WaterSetLevel(offset) : mport::kNotGameThread; }
std::int32_t PedRemoveCategories(std::uint64_t lo, std::uint64_t hi, const std::uint32_t* cats, std::int32_t count, std::int32_t reason) {
    return t_tickThread ? mport::PedRemoveCategories(lo, hi, cats, count, reason) : mport::kNotGameThread;
}
std::int32_t PedStripClothes(std::uint64_t lo, std::uint64_t hi) {
    return t_tickThread ? mport::PedStripClothes(lo, hi) : mport::kNotGameThread;
}
std::int64_t PedBaseBodyItem(std::uint64_t lo, std::uint64_t hi, std::int32_t part) {
    return t_tickThread ? mport::PedBaseBodyItem(lo, hi, part) : mport::kNotGameThread;
}
std::int32_t PedEquipMetapedItem(std::uint64_t lo, std::uint64_t hi, std::uint32_t item, std::uint32_t variation, bool player, bool stack) {
    return t_tickThread ? mport::PedEquipMetapedItem(lo, hi, item, variation, player, stack) : mport::kNotGameThread;
}
std::int32_t PedApplyOutfit(std::uint64_t lo, std::uint64_t hi, std::uint32_t outfit, bool player) {
    return t_tickThread ? mport::PedApplyOutfit(lo, hi, outfit, player) : mport::kNotGameThread;
}
std::int32_t PedSetBodyMorph(std::uint64_t lo, std::uint64_t hi, std::uint32_t expression, float value, std::int32_t mode) {
    return t_tickThread ? mport::PedSetBodyMorph(lo, hi, expression, value, mode) : mport::kNotGameThread;
}

// Whether SET_ENTITY_HEALTH / SET_PED_MONEY / GET_PED_MONEY would fault on a ped (vi_ped_guard.h): the game's own
// component lookups, read on the game's script thread.
namespace pguard = gta6::ped_guard;
std::int32_t PedHasHealthComponent(std::uint64_t lo, std::uint64_t hi) {
    return t_tickThread ? pguard::Has(pguard::kHealth, lo, hi) : pguard::kNotGameThread;
}
std::int32_t PedHasMoneyComponent(std::uint64_t lo, std::uint64_t hi) {
    return t_tickThread ? pguard::Has(pguard::kMoney, lo, hi) : pguard::kNotGameThread;
}

// T2.4: the first live script instance running program `prog`, then the VM's
// static formula on its thread. Read-only; no C++ objects with destructors here.
std::uintptr_t SehStaticPtr(std::uintptr_t instances, std::uint32_t prog, std::uint32_t module, std::uint32_t field) {
    __try {
        namespace sc = gta6::script;
        std::uintptr_t found = 0;
        sc::ForEachInstance(instances, [&](std::uintptr_t inst, std::uintptr_t thr) {
            if (found || !thr) return;
            std::uintptr_t p = *reinterpret_cast<const std::uintptr_t*>(inst + sc::instance::kProgram);
            if (!p || sc::ProgramView(p).NameHash() != prog) return;
            found = sc::StaticAddress(thr, module ? module : prog, field);
        });
        return found;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

std::string ReadSmallFile(const std::wstring& path) {
    std::string s;
    if (std::FILE* f = _wfopen(path.c_str(), L"rb")) {
        char buf[256];
        std::size_t n = std::fread(buf, 1, sizeof buf, f);
        s.assign(buf, n);
        std::fclose(f);
    }
    return s;
}

class Gta6Xbox final : public GameProfile {
public:
    const char* Name() const override { return "GTA VI (Xbox Series build, analysis profile)"; }
    bool Matches(const HostInfo& host) const override {
        return IEquals(host.exeName, L"game_scarlett_master.exe");
    }
    std::uint32_t Build() const override { return build_; }
    std::vector<std::wstring_view> AntiCheatModules() const override { return {}; }
    std::vector<std::wstring_view> OnlineCommandLineFlags() const override { return {}; }
    std::vector<scan::Target> ScanTargets() const override { return XboxTargets(); }

    ResolveResult Resolve(const HostInfo& host, const pe::Module& exe, std::string* log) override {
        auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(exe.image.begin);
        auto nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(exe.image.begin + dos->e_lfanew);
        build_ = nt->FileHeader.TimeDateStamp;
        constexpr std::size_t fenceRva = 0x2bb54f0;
        constexpr unsigned char fencePrologue[] = {
            0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
            0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xec, 0x28,
        };
        resolvedPhysicsFence = nullptr;
        if (build_ == 1794606036u && nt->OptionalHeader.SizeOfImage >= fenceRva + sizeof(fencePrologue)) {
            auto* candidate = reinterpret_cast<void*>(exe.image.begin + fenceRva);
            if (std::memcmp(candidate, fencePrologue, sizeof(fencePrologue)) == 0) resolvedPhysicsFence = candidate;
        }

        auto targets = XboxTargets();
        scan::Report r = scan::ResolveAll(scan::Scanner(exe), targets);
        if (log) *log = r.log;
        if (!r.Ok()) return ResolveResult::Retry;

        std::uintptr_t hashFn = r.Get(target::kStringHash);  // already probe-validated
        engine_.BindAddress<std::uint32_t(const char*, std::uint32_t)>(EngineHash("STRING_HASH"), hashFn);
        engine_.BindAddress<float(std::uint32_t)>(EngineHash("PARAM_GET_FLOAT"), r.Get(target::kParamFloat));
        engine_.BindAddress<std::int32_t(std::uint32_t)>(EngineHash("PARAM_GET_INT"), r.Get(target::kParamInt));
        scriptStore_ = r.Get(target::kScriptStore);
        scriptMgrUpdate_ = r.Get(target::kScriptMgrUpdate);
        // The guard signal needs both the global and proof of the field layout.
        if (r.Get(target::kModeLayout)) modeGlobal_ = r.Get(target::kGameModeObj);
        ResolveScriptRuntime(r, host, exe);
        entityResolve_ = reinterpret_cast<EntityResolveFn>(r.Get(target::kEntityResolve));
        entityMakeRef_ = reinterpret_cast<EntityMakeRefFn>(r.Get(target::kEntityMakeRef));
        poolPeds_ = r.Get(target::kPoolPeds);
        poolVehicles_ = r.Get(target::kPoolVehicles);
        poolObjects_ = r.Get(target::kPoolObjects);
        playerPed_ = r.Get(target::kPlayerPedObj);
        versionString_ = r.Get(target::kVersionString);
        instances_ = r.Get(target::kInstances);
        LoadNativeTable(host, exe);
        InstallHudText(r);
        ConfigureThreadContext(host, r);
        SHVI_LOG("gta6: game-ready signal: player ped global %p%s", reinterpret_cast<void*>(playerPed_),
                 playerPed_ ? "" : " NOT FOUND (plugins stay off)");
        SHVI_LOG("gta6: entity api: resolve %p, make_ref %p, pool globals peds %p vehicles %p objects %p "
                 "(no pickup pool in this build: pickups are objects)",
                 reinterpret_cast<void*>(entityResolve_), reinterpret_cast<void*>(entityMakeRef_),
                 reinterpret_cast<void*>(poolPeds_), reinterpret_cast<void*>(poolVehicles_),
                 reinterpret_cast<void*>(poolObjects_));
        SHVI_LOG("gta6: %s resolved, %zu engine functions bound, ScriptStore at %p (host %ls)",
                 Name(), engine_.Size(), reinterpret_cast<void*>(scriptStore_), host.exeName.c_str());
        return ResolveResult::Ok;
    }

    NativeTarget FindTarget(std::uint64_t hash) override {
        NativeTarget t = engine_.Find(hash);
        if (t.Valid() && g_jobWaitOriginal && entityResolve_ && hash == EngineHash("SET_ENTITY_COORDS")) {
            g_moveGuard.base = g_ownerCheckBase;
            g_moveGuard.resolve = entityResolve_;
            g_moveGuard.real = t;
            return t.handler ? NativeTarget(&MoveGuardHandler) : NativeTarget(&MoveGuardThunk, t.fn);
        }
        if (t.Valid() && g_jobWaitOriginal && entityResolve_ && hash == EngineHash("SET_ENTITY_COORDS_NO_OFFSET")) {
            g_moveGuard.base = g_ownerCheckBase;
            g_moveGuard.resolve = entityResolve_;
            g_noOffsetReal = t;
            return t.handler ? NativeTarget(&NoOffsetHandler) : NativeTarget(&NoOffsetThunk, t.fn);
        }
        return t;
    }
    Invoker::FaultRecovery NativeFaultRecovery() const override {
        return g_nativeLock.Valid() ? Invoker::FaultRecovery{&MarkNativeLock, &RestoreNativeLock} : Invoker::FaultRecovery{};
    }

    // Tick source: detour the script manager's per-frame update (registered with
    // the game skeleton under 0x0B3A5867). Statically derived; per-frame and
    // single-thread behaviour are enforced by TickGate rather than assumed.
    bool InstallTick(TickFn tick) override {
        // The script_call detour is installed at Resolve time (ResolveScriptRuntime).
        if (!g_call.target || !modeGlobal_) {
            SHVI_LOG("gta6: tick needs the script_call detour and the game-mode signal; plugins stay off");
            return false;
        }
        g_vi.tick = tick;
        // Optional and experimental: a failure here skips only the post-physics callback.
        if (GetEnvironmentVariableW(L"BENCHMARK_POST_PHYSICS_TICK", nullptr, 0) != 0 && !physicsFenceTarget) {
            auto* target = resolvedPhysicsFence;
            if (!target) {
                SHVI_LOG("gta6: requested post-physics callback is unavailable on this build; skipped");
            } else if (MH_CreateHook(target, reinterpret_cast<void*>(&PhysicsFenceDetour),
                                     reinterpret_cast<void**>(&originalPhysicsFence)) != MH_OK) {
                SHVI_LOG("gta6: post-physics hook could not be created at %p; skipped", target);
            } else if (MH_EnableHook(target) != MH_OK) {
                MH_RemoveHook(target);
                SHVI_LOG("gta6: post-physics hook could not be enabled at %p; skipped", target);
            } else {
                physicsFenceTarget = target;
                SHVI_LOG("gta6: experimental movement callback after physics fence %p", target);
            }
        }
        SHVI_LOG("gta6: tick after script_call %p (script_mgr_update %p is an init function, not hooked)",
                 g_call.target, reinterpret_cast<void*>(scriptMgrUpdate_));
        return true;
    }
    void RemoveTick() override {
        if (physicsFenceTarget) {
            g_tickThreadId.store(0, std::memory_order_release);  // no new callbacks from the fence
            MH_DisableHook(physicsFenceTarget);
            MH_RemoveHook(physicsFenceTarget);  // so a later InstallTick can create it again
            physicsFenceTarget = nullptr;
        }
        if (g_link.target) MH_DisableHook(g_link.target);
        if (g_call.target) MH_DisableHook(g_call.target);
        gta6::combat::DisableCombatHooks();
        g_vi.tick = nullptr;
    }
    // Peds, vehicles and objects: the three pools named by the pool config (T1.8).
    // The build has no pickup pool (no pool config is named for pickups; the
    // pickup natives return objects), so SHVI_ENTITY_PICKUP stays unsupported.
    int WorldGetAll(std::uint32_t kind, std::uint64_t* refs, int max) override {
        std::uintptr_t pool = kind == 0 ? poolPeds_ : kind == 1 ? poolVehicles_ : kind == 2 ? poolObjects_ : 0;
        if (!pool || !entityMakeRef_) return -4;  // unsupported
        std::vector<std::uintptr_t> objs(static_cast<std::size_t>(max));
        bool ok = false;
        std::size_t live = SehLiveItems(pool, objs.data(), objs.size(), &ok);
        if (!ok) return -2;  // not ready
        std::size_t n = live < objs.size() ? live : objs.size();
        // Entities that already have a script reference cost nothing. New references only within the pool's
        // reserve (above); where the pool is not known, as before.
        const std::uintptr_t refPool = build_ == 1794606036u && g_heaps.imageBase ? g_heaps.imageBase + 0x98F84A0 : 0;
        std::size_t made = 0, left = 0;
        for (std::size_t i = 0; i < n; ++i) {
            std::uint64_t* out = refs + 2 * i;
            if (!refPool) { SehMakeRef(entityMakeRef_, objs[i], out); continue; }
            SehMakeRef(entityMakeRef_, objs[i], out, 0);
            if (out[0]) continue;
            const RefPoolState st = SehRefPool(refPool);
            // Objects are many (thousands): they stop at half the pool, so peds and vehicles still get theirs.
            const std::uint32_t share = kind == 2 ? st.capacity / 2 : st.capacity / 4;
            const std::uint32_t reserve = share > 256 ? share : 256;
            if (st.ok && st.capacity - st.used > reserve) { SehMakeRef(entityMakeRef_, objs[i], out); ++made; }
            else ++left;
        }
        if (refPool) {
            static std::atomic<int> said{0};
            static std::atomic<bool> saidFull{false};
            const RefPoolState st = SehRefPool(refPool);
            if (made && said.fetch_add(1) < 6)
                SHVI_LOG("gta6: world_get_all kind %u: %zu live, %zu new script references; reference pool %u of %u in use",
                         kind, live, made, st.used, st.capacity);
            if (left && !saidFull.exchange(true))
                SHVI_LOG("gta6: world_get_all kind %u: %zu entities left without a reference (null in the list): the "
                         "reference pool is at %u of %u and the rest is the game's", kind, left, st.used, st.capacity);
        }
        return static_cast<int>(live > 0x7FFFFFFF ? 0x7FFFFFFF : live);
    }
    Readiness GameReady() override {
        // Once per session: log the title version next to the PE timestamp
        // that game_build() reports and the native table is keyed by (T1.13).
        if (versionString_ && !versionLogged_) {
            char v[65];
            if (SehReadVersion(versionString_, v, sizeof v)) {
                versionLogged_ = true;
                SHVI_LOG("gta6: title version \"%s\", build key (PE timestamp) %u", v, build_);
            }
        }
        if (!playerPed_) return Readiness::Unknown;
        int v = SehReadPlayerPed(playerPed_);
        return v < 0 ? Readiness::Unknown : v ? Readiness::Ready : Readiness::NotReady;
    }
    void* EntityPtr(const std::uint64_t* ref) override {
        if (!entityResolve_ || !ref || ref[0] == 0) return nullptr;  // the engine skips null refs too
        return SehResolve(entityResolve_, ref);
    }

    GameMode QueryMode(Invoker&) override {
        if (!modeGlobal_) return GameMode::Unknown;  // fail closed
        std::uint32_t cur = 0, req = 0;
        bool have = ReadModeFields(modeGlobal_, &cur, &req);
        return gta6::ClassifyMode(have, cur, req);
    }

    // ABI 1.9: build 1794606036 only. The wrapper lives outside the program and calls the VI handler by RVA.
    int CallNativeTask(std::uint64_t native, std::uint64_t taskType, const std::uint64_t* args, std::uint32_t argc,
                       std::uint64_t* task) override {
        namespace nt = gta6::native_task;
        if (build_ != 1794606036u || !g_heaps.imageBase) return SHVI_E_UNSUPPORTED;
        NativeTarget t = engine_.Find(native);
        const auto fn = reinterpret_cast<std::uintptr_t>(t.fn);
        if (t.thunk != &detail::ViNativeThunk || fn <= g_heaps.imageBase || fn - g_heaps.imageBase > UINT32_MAX) {
            SHVI_LOG("native task: 0x%016llX is not a script native of this build", static_cast<unsigned long long>(native));
            return SHVI_E_UNSUPPORTED;
        }
        const auto rva = static_cast<std::uint32_t>(fn - g_heaps.imageBase);
        std::uintptr_t prog = 0;
        TaskProgram tp{};
        if (int rc = OpenNativeProgram(&prog, &tp); rc != SHVI_OK) return rc;
        const std::int64_t type = SehFindTaskType(tp, taskType);
        if (type < 0) {
            SHVI_LOG("native task: no closed Task type 0x%016llX in program native", static_cast<unsigned long long>(taskType));
            return SHVI_E_UNSUPPORTED;
        }
        // A ped create (Task<Ped>) on a thread whose script instance may not own entities finishes at once with no ped
        // (every try of a session failed that way, 2026-12-08, while the same call worked from another script): put off
        // like the old ped wrapper, with an extra tick asked from a script that can own them; the caller repeats.
        if (taskType == 0x50C400F33D4A0D55ull && !SehOwnerMayCreate()) {
            static std::atomic<int> said{0};
            if (said.fetch_add(1) < 4)
                SHVI_LOG("native task: ped create put off: the script instance on this thread may not own entities; "
                         "an extra tick follows the next script_call that has one");
            g_wantOwnerTick.store(true, std::memory_order_relaxed);
            return SHVI_E_NOT_READY;
        }
        auto bytes = nt::Build(argc, static_cast<std::uint32_t>(type), rva, tp.obfuscated);
        std::uint32_t offset = 0;
        if (!bytes || !NativeTaskStub(prog, tp.code, *bytes, &offset)) return SHVI_E_UNSUPPORTED;
        static std::atomic<int> logged{0};
        if (logged.fetch_add(1) < 16)
            SHVI_LOG("native task: 0x%016llX rva 0x%X, %u cells, task type 0x%X, wrapper offset 0x%X",
                     static_cast<unsigned long long>(native), rva, argc, static_cast<unsigned>(type), offset);
        return CallScriptFunction(nt::kProgram, offset, args, argc, task, 1);
    }

    // ABI 1.9: the game's own Task.IsCompleted, run from a wrapper in program native.
    int TaskIsCompleted(std::uint64_t task, std::int32_t* done) override {
        namespace nt = gta6::native_task;
        if (build_ != 1794606036u) return SHVI_E_UNSUPPORTED;
        std::uintptr_t prog = 0;
        TaskProgram tp{};
        if (int rc = OpenNativeProgram(&prog, &tp); rc != SHVI_OK) return rc;
        std::uint32_t offset = 0;
        if (!NativeTaskStub(prog, tp.code, nt::BuildIsCompleted(tp.obfuscated), &offset)) return SHVI_E_UNSUPPORTED;
        std::uint64_t ret = 0;
        const int rc = CallScriptFunction(nt::kProgram, offset, &task, 1, &ret, 1);
        if (rc == SHVI_OK) *done = (ret & 0xFF) != 0;
        return rc;
    }

    // Program native, checked against the game's own wrapper that every wrapper here copies.
    int OpenNativeProgram(std::uintptr_t* prog, TaskProgram* tp) {
        namespace nt = gta6::native_task;
        {
            std::lock_guard lock(g_programsMu);
            if (auto it = g_programs.find(nt::kProgram); it != g_programs.end()) *prog = it->second;
        }
        if (!*prog || !SehReadTaskProgram(*prog, tp)) return SHVI_E_NOT_READY;
        auto donor = nt::Build(2, nt::kDonorType, nt::kDonorNative, tp->obfuscated);
        if (!donor || !SehBytesEqual(tp->code + nt::kDonorOffset, donor->data(), donor->size())) {
            SHVI_LOG("native task: program native differs from the expected wrapper; refusing");
            return SHVI_E_UNSUPPORTED;
        }
        return SHVI_OK;
    }

    // ABI 1.6: a script function, run on the thread whose outermost script_call just returned.
    int CallScriptFunction(std::uint32_t program, std::uint32_t offset, const std::uint64_t* args, std::uint32_t argc,
                           std::uint64_t* ret, std::uint32_t retc) override {
        if (!g_call.original || !t_tickThread) return SHVI_E_NOT_READY;
        if (offset == gta6::vehicle_experiment::kBecomeSentinel) {
            // not a script function: the engine's own player switch, on this (the game's script) thread
            SHVI_LOG("become experiment: gate enabled=%d build=%u argc=%u retc=%u", ExperimentalBecomeEnabled(), build_,
                     argc, retc);
            if (!ExperimentalBecomeEnabled() || build_ != 1794606036u || !args || argc < 2 || !ret || retc < 1 ||
                !g_heaps.imageBase) {
                SHVI_LOG("become experiment: refused before any call");
                return SHVI_E_UNSUPPORTED;
            }
            void* npc = EntityPtr(args);
            if (!npc) {
                SHVI_LOG("become experiment: the reference resolves to nothing");
                ret[0] = 0;
                return SHVI_OK;
            }
            std::uintptr_t before = 0, after = 0;
            const int r = SehBecome(g_heaps.imageBase, npc, &before, &after);
            if (r == 3) SHVI_LOG("become experiment: refused, the person has no player component (0x33); nothing switched");
            SHVI_LOG("become experiment: result %d, player %p -> %p (person %p)", r, reinterpret_cast<void*>(before),
                     reinterpret_cast<void*>(after), npc);
            ret[0] = r < 0 ? 0 : static_cast<std::uint64_t>(r);
            return r < 0 ? SHVI_E_UNSUPPORTED : SHVI_OK;
        }
        std::uintptr_t prog = 0;
        {
            std::lock_guard lock(g_programsMu);
            if (auto it = g_programs.find(program); it != g_programs.end()) prog = it->second;
        }
        if (!prog) return SHVI_E_NOT_READY;
        ProgramInfo pi{};
        if (!ReadProgram(prog, &pi) || !pi.valid || pi.name != program) return SHVI_E_NOT_READY;
        if (offset == gta6::vehicle_experiment::kItemSentinel) {
            SHVI_LOG("item experiment: gate enabled=%d build=%u program=%08X argc=%u retc=%u",
                     ExperimentalItemEnabled(), build_, program, argc, retc);
            if (!ExperimentalItemEnabled() || build_ != 1794606036u ||
                program != gta6::vehicle_experiment::kProgram || argc != 13 || retc != 1 ||
                !VehicleStubOffset(prog, &offset)) {
                SHVI_LOG("item experiment: validation or allocation refused; no native was called");
                return SHVI_E_UNSUPPORTED;
            }
            offset += static_cast<std::uint32_t>(gta6::vehicle_experiment::kItemAt);
            SHVI_LOG("item experiment: calling the give-item wrapper at offset 0x%X; engine acceptance unverified", offset);
        } else if (offset == gta6::vehicle_experiment::kModelSentinel) {
            SHVI_LOG("model experiment: gate enabled=%d build=%u program=%08X argc=%u retc=%u",
                     ExperimentalModelEnabled(), build_, program, argc, retc);
            if (!ExperimentalModelEnabled() || build_ != 1794606036u ||
                program != gta6::vehicle_experiment::kProgram || argc != 13 || retc != 1 ||
                !VehicleStubOffset(prog, &offset)) {
                SHVI_LOG("model experiment: validation or allocation refused; no native was called");
                return SHVI_E_UNSUPPORTED;
            }
            offset += static_cast<std::uint32_t>(gta6::vehicle_experiment::kModelAt);
            SHVI_LOG("model experiment: calling the player-model wrapper at offset 0x%X; engine acceptance unverified", offset);
        } else if (offset == gta6::vehicle_experiment::kSentinel) {
            SHVI_LOG("vehicle experiment: gate enabled=%d build=%u program=%08X argc=%u retc=%u",
                     ExperimentalVehicleEnabled(), build_, program, argc, retc);
            if (!ExperimentalVehicleEnabled() || build_ != 1794606036u ||
                program != gta6::vehicle_experiment::kProgram || argc != 13 || retc != 1 ||
                !VehicleStubOffset(prog, &offset)) {
                SHVI_LOG("vehicle wrapper: refused (build %u, program %08X, argc %u, retc %u, or no place for the wrapper); no native was called",
                         build_, program, argc, retc);
                return SHVI_E_UNSUPPORTED;
            }
        }
        // The ped wrapper on a thread whose script instance may not own entities: the engine would hand back a
        // finished task with no ped. Do not call; ask for a tick where it can work, and let the caller repeat.
        if (g_heaps.imageBase && build_ == 1794606036u && program == 0x48391B87u && offset == 0x18247u) {
            if (!SehOwnerMayCreate()) {
                static std::atomic<int> said{0};
                if (said.fetch_add(1) < 4)
                    SHVI_LOG("gta6: ped creation put off: the script instance on this thread may not own entities; "
                             "an extra tick follows the next script_call that has one");
                g_wantOwnerTick.store(true, std::memory_order_relaxed);
                return SHVI_E_NOT_READY;
            }
        }
        ScriptFnRef ref{offset, 0, prog};
        static std::atomic<int> logged{0};
        if (logged.fetch_add(1) < 16)
            SHVI_LOG("gta6: script_function_call program 0x%08X (%p) offset 0x%X argc %u retc %u on thread %p", program,
                     reinterpret_cast<void*>(prog), offset, argc, retc, t_tickThread);
        int heap = -2;
        if (g_heaps.imageBase) {
            HeapProbe hp{};
            bool probed = SehProbeHeaps(g_heaps.imageBase, EngineTlsBlock(), &hp);
            if (probed && g_heaps.mode == -1) {
                int best = 0;
                for (int i = 1; i < 3; ++i)
                    if (hp.poolHits[i] > hp.poolHits[best]) best = i;
                if (hp.poolHits[best] && static_cast<std::uint32_t>(best) != hp.index) heap = best;
            } else if (g_heaps.mode >= 0) {
                heap = g_heaps.mode;
            }
            static std::atomic<int> heapLogged{0};
            if (heapLogged.fetch_add(1) < 16) {
                if (!probed) SHVI_LOG("gta6: script heaps unreadable");
                else
                    SHVI_LOG("gta6: script heap of this thread: index %u (%p); %u pools; heaps [0] %p %u/%u slots, %u pool ids "
                             "[1] %p %u/%u, %u [2] %p %u/%u, %u; call runs under %s%d",
                             hp.index, reinterpret_cast<void*>(hp.current), hp.pools, reinterpret_cast<void*>(hp.heap[0]),
                             hp.keys[0], hp.count[0], hp.poolHits[0], reinterpret_cast<void*>(hp.heap[1]), hp.keys[1],
                             hp.count[1], hp.poolHits[1], reinterpret_cast<void*>(hp.heap[2]), hp.keys[2], hp.count[2],
                             hp.poolHits[2], heap >= 0 ? "heap " : "the current heap ", heap >= 0 ? heap : -1);
            }
        }
        if (g_createOwnerOn && program == 0x48391B87u && offset == 0x18247u) {
            std::uint32_t ownerId = 0;
            if (SehOwnerAllowed(g_heaps.imageBase, &ownerId)) {
                if (g_createLogged.fetch_add(1) < 12) SHVI_LOG("gta6: ped creation runs under a script that may create (instance %u)", ownerId);
            } else {
                g_wantCreateUntilUs.store(NowUs() + 5000000, std::memory_order_relaxed);  // tick where creating is allowed
            }
        }
        static std::atomic<int> gatesLogged{0};
        if (g_heaps.imageBase && program == 0x48391B87u && offset == 0x18247u && argc >= 3 &&
            gatesLogged.fetch_add(1) < 8) {  // the ped wrapper: why a creation would be refused
            SpawnDiag d{};
            bool okd = SehSpawnDiag(g_heaps.imageBase, args[0], &d);
            float x = 0, y = 0, z = 0;
            std::uint32_t xb = static_cast<std::uint32_t>(args[1]), yb = static_cast<std::uint32_t>(args[1] >> 32),
                          zb = static_cast<std::uint32_t>(args[2]);
            std::memcpy(&x, &xb, 4); std::memcpy(&y, &yb, 4); std::memcpy(&z, &zb, 4);
            SHVI_LOG("gta6: ped creation gates%s: owner instance %u, model info %p type %u (without deny list %p type %u), "
                     "ped pool %u / %u, at %.1f %.1f %.1f", okd ? "" : " (FAULT)", d.owner, reinterpret_cast<void*>(d.info),
                     d.typeChecked, reinterpret_cast<void*>(d.infoAny), d.typeAny, d.pool24, d.pool28, x, y, z);
            SHVI_LOG("gta6: ped creation owner check: TLS object %p, instance id %u -> %p, state %u, may-create rva 0x%llX -> %d",
                     reinterpret_cast<void*>(d.tlsObj), d.id, reinterpret_cast<void*>(d.inst), d.state,
                     static_cast<unsigned long long>(d.mayCreate ? d.mayCreate - g_heaps.imageBase : 0), d.mayCreateResult);
        }
        std::uint32_t snapN[3] = {};
        HeapProbe hpPin{};
        if (g_pinMode && g_heaps.imageBase && SehProbeHeaps(g_heaps.imageBase, EngineTlsBlock(), &hpPin))
            for (int hi = 0; hi < 3; ++hi)
                if (hpPin.heap[hi]) snapN[hi] = SehSnapshotHandles(hpPin.heap[hi], g_snapBefore[hi], 8192);
        bool ok = heap >= 0 ? SehScriptCallInHeap(g_call.original, t_tickThread, &ref, argc, args, ret, retc,
                                                  g_heaps.imageBase, heap)
                            : SehScriptCall(g_call.original, t_tickThread, &ref, argc, args, ret, retc);
        if (ok && g_pinMode && heap >= 0 && retc == 1 && ret && ret[0] > 0x10000) {
            int changedSlots = 0;
            for (int hi = 0; hi < 3; ++hi) {
                if (!snapN[hi]) continue;
                std::uint32_t n = SehSnapshotHandles(hpPin.heap[hi], g_snapAfter[hi], snapN[hi]);
                for (std::uint32_t k = 0; k < n && changedSlots < 24; ++k) {
                    std::uint64_t b = g_snapBefore[hi][k], a2 = g_snapAfter[hi][k];
                    if (a2 == b) continue;
                    ++changedSlots;
                    bool pinned = false;
                    // A slot that was a small free-list link and now holds a big value is a new handle.
                    if (g_pinMode >= 2 && (a2 >> 56) == 1 && (b >> 32) == 0)
                        pinned = SehWriteSlot(hpPin.heap[hi], k, (a2 & 0x00FFFFFFFFFFFFFFull) | (2ull << 56));
                    SHVI_LOG("gta6: handle slot changed by the call: heap %d slot %u: %llX -> %llX%s (result %p)", hi, k,
                             static_cast<unsigned long long>(b), static_cast<unsigned long long>(a2), pinned ? " [type 1 -> 2]" : "",
                             reinterpret_cast<void*>(ret[0]));
                }
            }
            if (!changedSlots) SHVI_LOG("gta6: no handle slot changed during the call (result %p)", reinterpret_cast<void*>(ret[0]));
        }
        if (!ok) {
            SHVI_LOG("gta6: script_function_call 0x%08X+0x%X faulted", program, offset);
            return SHVI_E_INVALID_ARG;
        }
        return SHVI_OK;
    }

    // ABI 1.7: a table-2 (strong) handle through the engine's own helper, owned by the current script instance.
    int PinScriptObject(std::uint64_t object, std::uint64_t* pin) override {
        if (!g_heaps.imageBase) return SHVI_E_UNSUPPORTED;
        if (!t_tickThread) return SHVI_E_NOT_READY;
        // The pin belongs to the plugin's own script, not to a script whose context is open: that one may end first.
        script_context::Suspended asOwnScript;
        std::uintptr_t instance = 0;
        if (!SehCurrentScriptInstance(EngineTlsBlock(), &instance) || !instance) return SHVI_E_NOT_READY;
        std::lock_guard lock(g_pins.mu);
        std::uint32_t i = 0;
        while (i < ScriptPins::kSlots && g_pins.used[i]) ++i;
        if (i == ScriptPins::kSlots) return SHVI_E_INVALID_ARG;
        ScriptPins::Holder& h = g_pins.holders[i];
        h = {};
        bool ok = SehPinObject(g_heaps.imageBase, &h, object);
        static std::atomic<int> logged{0};
        if (logged.fetch_add(1) < 32)
            SHVI_LOG("gta6: pin %p -> %s handle %08X instance %u reg %08X (slot %u)", reinterpret_cast<void*>(object),
                     ok ? "ok" : "FAULT", h.w[0], h.w[1], h.w[2], i);
        if (!ok || !h.w[0] || (h.w[0] & 0xF) != 2) {
            if (ok && h.w[0]) SehUnpinObject(g_heaps.imageBase, &h);
            return SHVI_E_INVALID_ARG;
        }
        g_pins.used[i] = true;
        *pin = i + 1;
        return SHVI_OK;
    }
    int UnpinScriptObject(std::uint64_t pin) override {
        if (!g_heaps.imageBase) return SHVI_E_UNSUPPORTED;
        if (!t_tickThread) return SHVI_E_NOT_READY;
        if (pin == 0 || pin > ScriptPins::kSlots) return SHVI_E_INVALID_ARG;
        std::lock_guard lock(g_pins.mu);
        std::uint32_t i = static_cast<std::uint32_t>(pin - 1);
        if (!g_pins.used[i]) return SHVI_E_INVALID_ARG;
        bool ok = SehUnpinObject(g_heaps.imageBase, &g_pins.holders[i]);
        g_pins.used[i] = false;
        g_pins.holders[i] = {};
        if (!ok) SHVI_LOG("gta6: unpin slot %u faulted", i);
        return ok ? SHVI_OK : SHVI_E_INVALID_ARG;
    }

    // ABI 1.8 HUD text (vi_hud.h).
    int ShowSubtitle(const char* text, std::int32_t durationMs) override {
        namespace hud = gta6::hud;
        if (!hud::g_hooks.installed || !hudObjectiveSet_ || !hudObjectivePrint_) return SHVI_E_UNSUPPORTED;
        if (!t_tickThread) return SHVI_E_NOT_READY;
        if (std::strlen(text) > hud::kMaxText) return SHVI_E_INVALID_ARG;
        hud::t_swapped = 0;
        hud::t_subtitleText = text;
        std::uint64_t setArgs[1] = {0};
        CallViNative(hudObjectiveSet_, setArgs, 1);
        hud::t_subtitleText = nullptr;
        if (hud::t_swapped != 1) return SHVI_E_UNSUPPORTED;
        std::uint64_t printArgs[1] = {static_cast<std::uint64_t>(static_cast<std::int64_t>(durationMs))};
        CallViNative(hudObjectivePrint_, printArgs, 1);
        return SHVI_OK;
    }
    int ClearSubtitle() override {
        if (!hudObjectiveClear_) return SHVI_E_UNSUPPORTED;
        if (!t_tickThread) return SHVI_E_NOT_READY;
        CallViNative(hudObjectiveClear_, nullptr, 0);
        return SHVI_OK;
    }
    int ShowHelp(const char* text, std::int32_t durationMs, std::uint64_t* id) override {
        namespace hud = gta6::hud;
        if (!hud::g_hooks.installed || !hud::g_hooks.messageCtor || build_ != hud::kBuild) return SHVI_E_UNSUPPORTED;
        if (!t_tickThread) return SHVI_E_NOT_READY;
        if (std::strlen(text) > hud::kMaxText) return SHVI_E_INVALID_ARG;
        // Stands in for the help-request object; the script only stores the message reference in it.
        alignas(16) static std::uint8_t owner[0x200]{};
        const std::uint64_t args[4] = {reinterpret_cast<std::uint64_t>(owner), hud::kHelpCarrierLabel,
                                       static_cast<std::uint64_t>(static_cast<std::int64_t>(durationMs)), 0};
        std::uint64_t ret[1] = {};
        hud::t_swapped = 0;
        hud::t_helpText = text;
        int rc = CallScriptFunction(hud::kSharedLibrary, hud::kPostHelpMessage, args, 4, ret, 1);
        hud::t_helpText = nullptr;
        if (rc != SHVI_OK) return rc;
        if (hud::t_swapped != 1) {
            SHVI_LOG("gta6: hud_help_show posted request %llu but the text was not replaced; clearing it",
                     static_cast<unsigned long long>(ret[0]));
            // The posted box shows the carrier label's own text and the plugin never gets its id: take it down.
            if (ret[0] && hudMessageClear_) {
                std::uint64_t clearArgs[2] = {static_cast<std::uint64_t>(hud::kHelpMessageType), ret[0]};
                CallViNative(hudMessageClear_, clearArgs, 2);
            }
            return SHVI_E_UNSUPPORTED;
        }
        *id = ret[0];
        return SHVI_OK;
    }
    int OwnerTick() override {
        if (!g_ownerCheckBase || !t_tickThread) return SHVI_OK;  // a build whose owner check we do not know: as before
        if (SehOwnerMayCreate()) return SHVI_OK;
        g_wantOwnerTick.store(true, std::memory_order_relaxed);
        return SHVI_E_NOT_READY;
    }
    int EnterScriptContext(std::uint32_t program) override {
        namespace sc = script_context;
        if (build_ != 1794606036u || !g_heaps.imageBase) return SHVI_E_UNSUPPORTED;
        if (sc::t_depth >= sc::kMaxDepth) return SHVI_E_INVALID_ARG;
        const std::uintptr_t tls = EngineTlsBlock();
        if (!tls) return SHVI_E_NOT_READY;
        const std::uintptr_t slot = tls + g_vi.threadEngine.tlsThreadOffset;
        std::uintptr_t script = sc::SehFindInstance(instances_, program);
        if (!script) script = sc::SehFindArrayEntry(g_heaps.imageBase, program);
        const std::uintptr_t cur = script ? sc::SehCurrentVmThread(slot) : 0;
        static std::atomic<int> logged{0};
        if (logged.fetch_add(1) < 16)
            SHVI_LOG("gta6: script context 0x%08X: script %p, current VM thread %p", program,
                     reinterpret_cast<void*>(script), reinterpret_cast<void*>(cur));
        if (!script) {
            static std::atomic<int> dumped{0};
            if (dumped.fetch_add(1) < 2) {
                sc::SehLogThreads(g_heaps.imageBase, tls, g_vi.threadEngine.tlsThreadOffset, program);
                sc::SehLogInstances(instances_);
            }
            return SHVI_E_NOT_READY;
        }
        sc::Saved frame{};
        if (!cur || !sc::SehPushFrame(cur, script, &frame)) {
            SHVI_LOG("gta6: script context 0x%08X: no room for a frame on VM thread %p", program, reinterpret_cast<void*>(cur));
            return SHVI_E_NOT_READY;
        }
        const std::uintptr_t ownerSlot = cur + sc::kVmOwner;
        sc::t_stack[sc::t_depth++] = {{ownerSlot, *reinterpret_cast<const std::uintptr_t*>(ownerSlot)}, frame};
        *reinterpret_cast<std::uintptr_t*>(ownerSlot) = script;
        return SHVI_OK;
    }
    std::size_t EndScriptContexts() override { return script_context::Unwind(); }
    int LeaveScriptContext() override {
        namespace sc = script_context;
        if (!sc::t_depth) return SHVI_E_INVALID_ARG;
        sc::Restore(sc::t_stack[--sc::t_depth]);
        return SHVI_OK;
    }

    int ClearHelp(std::uint64_t id) override {
        if (!hudMessageClear_) return SHVI_E_UNSUPPORTED;
        if (!t_tickThread) return SHVI_E_NOT_READY;
        std::uint64_t args[2] = {static_cast<std::uint64_t>(gta6::hud::kHelpMessageType), id};
        CallViNative(hudMessageClear_, args, 2);
        return SHVI_OK;
    }

    // ABI 1.3 static_ptr (T2.4).
    void* StaticPtr(std::uint32_t program, std::uint32_t module, std::uint32_t field) override {
        if (!instances_ || !program) return nullptr;
        return reinterpret_cast<void*>(SehStaticPtr(instances_, program, module, field));
    }

private:
    static void CallViNative(rage::ViNativeHandler fn, std::uint64_t* args, std::uint32_t argc) {
        std::uint64_t ret[4] = {};
        rage::ViNativeContext ctx{args, ret, argc, 0};
        fn(&ctx);
    }

    // The first of `names` the native table binds to a VI handler.
    rage::ViNativeHandler FindViNative(std::initializer_list<const char*> names) {
        for (const char* n : names) {
            NativeTarget t = engine_.Find(EngineHash(n));
            if (t.thunk == &detail::ViNativeThunk && t.fn) return reinterpret_cast<rage::ViNativeHandler>(t.fn);
        }
        return nullptr;
    }

    void InstallHudText(const scan::Report& r) {
        namespace hud = gta6::hud;
        hudObjectiveSet_ = FindViNative({"UILOG_SET_CACHED_OBJECTIVE", "_0xBB8C275AF34A2E1E"});
        hudObjectivePrint_ = FindViNative({"_UILOG_PRINT_CACHED_OBJECTIVE", "_0x2138E9FF1666FAAD"});
        hudObjectiveClear_ = FindViNative({"_UILOG_CLEAR_CACHED_OBJECTIVE", "_CLEAR_CACHED_OBJECTIVE",
                                           "_0xD884BE07200F2BE8"});
        hudMessageClear_ = FindViNative({"_CLEAR_MESSAGE_REQUEST", "_0x028F05B3DB4CB0FA"});
        void* setText = reinterpret_cast<void*>(r.Get(target::kObjectiveSetText));
        void* ctor = reinterpret_cast<void*>(r.Get(target::kHudMessageCtor));
        hud::g_hooks.stringAssign = reinterpret_cast<hud::StringAssignFn>(r.Get(target::kStringAssign));
        bool ok = false;
        MH_STATUS st = MH_Initialize();
        if (setText && (st == MH_OK || st == MH_ERROR_ALREADY_INITIALIZED) &&
            MH_CreateHook(setText, reinterpret_cast<void*>(&hud::ObjectiveSetTextDetour),
                          reinterpret_cast<void**>(&hud::g_hooks.objectiveSetText)) == MH_OK &&
            MH_EnableHook(setText) == MH_OK) {
            ok = true;
            if (ctor && hud::g_hooks.stringAssign &&
                (MH_CreateHook(ctor, reinterpret_cast<void*>(&hud::MessageCtorDetour),
                               reinterpret_cast<void**>(&hud::g_hooks.messageCtor)) != MH_OK ||
                 MH_EnableHook(ctor) != MH_OK))
                hud::g_hooks.messageCtor = nullptr;
        }
        hud::g_hooks.installed = ok;
        SHVI_LOG("gta6: hud text: subtitle %s, help box %s",
                 ok && hudObjectiveSet_ && hudObjectivePrint_ ? "on" : "off",
                 ok && hud::g_hooks.messageCtor && hudMessageClear_ && build_ == hud::kBuild ? "on" : "off");
    }

    // T2.3: <game>\shvi\natives\<PE timestamp>.json, e.g. the repo's
    // crossmap/gta6_xbox_1.0.2.1.json installed as natives\1794606036.json.
    void LoadNativeTable(const HostInfo& host, const pe::Module& exe) {
        // T7.1: the draw names go to the shared draw list (engine/draw.h) whether or not a native table loads.
        engine_.Bind<void(float, float, float, float, std::uint32_t)>(EngineHash("UI_DRAW_RECT"), &draw::Rect);
        engine_.Bind<void(float, float, float, float, std::uint32_t, std::uint32_t, float, float, float, std::int32_t)>(
            EngineHash("UI_DRAW_RECT_EX"), &draw::RectEx);
        engine_.Bind<void(const char*, float, float, float, std::int32_t, std::uint32_t, std::int32_t)>(
            EngineHash("UI_DRAW_TEXT"), &draw::Text);
        // Pictures from <game>\shvi\images\ and the pointer (core/ui_win.h), for menus that draw cards.
        uiwin::SetImageRoot(host.exeDir + L"\\shvi\\images");
        draw::SetPlatform(&g_controls);
        engine_.Bind<std::int32_t(const char*, float, float, float, float, std::uint32_t, float, std::int32_t)>(
            EngineHash("UI_DRAW_IMAGE"), &draw::Image);
        engine_.Bind<std::uint64_t(std::int32_t)>(EngineHash("UI_MOUSE"), &draw::Mouse);
        auto logUi = [] {
            SHVI_LOG("gta6: UI_DISABLE_MENU_CONTROLS %s; UI_DRAW_RECT/UI_DRAW_RECT_EX/UI_DRAW_TEXT bound to the shared draw list",
                     g_disableControlAction ? "bound to DISABLE_CONTROL_ACTION" : "unbound");
        };
        std::wstring path = host.shviDir + L"\\natives\\" + std::to_wstring(build_) + L".json";
        NativeTable t;
        std::string err;
        if (!LoadNativeTableFile(path, &t, &err)) {
            SHVI_LOG("gta6: no native table for build %u (%s)", build_, err.c_str());
            logUi();
            return;
        }
        auto readId = [](std::uintptr_t fn) -> std::optional<std::uint64_t> {
            std::uint64_t id = 0;
            if (!SehHandlerId(fn, &id)) return std::nullopt;
            return id;
        };
        NativeBindReport rep = BindNativeTable(t, build_, exe.image.begin, exe.image.size, readId, engine_);
        if (build_ == 1794606036u) zrox::Bind(exe.image, engine_);  // Z-ROX money, weapons, scenes, HUD, run (via VIctoryTrainer)
        if (build_ == 1794606036u && g_call.original) {
            engine_.Bind<std::uint64_t()>(EngineHash("VI_GET_JASON_VEHICLE_SERVICE"), &JasonVehicleService);
            engine_.Bind<std::uint32_t(std::uintptr_t)>(EngineHash("VI_GET_JASON_VEHICLE_ITEM_SERIAL"), &JasonVehicleItemSerial);
        }
        // Each part is bound only when the game code it calls has this build's bytes (vi_vehicle_items.h).
        if (build_ == 1794606036u && g_call.original && entityResolve_) {
            const int can = vitems::Install(exe.image.begin, exe.image.size, entityResolve_);
            if (can & vitems::kCanRead) {
                engine_.Bind<std::int32_t(std::uint64_t, std::uint64_t)>(EngineHash("VI_VEHICLE_ITEMS_LOG"), &VehicleItemsLog);
                engine_.Bind<std::int32_t(std::uint64_t, std::uint64_t)>(EngineHash("VI_VEHICLE_TRACKER_COUNT"), &VehicleTrackerCount);
                engine_.Bind<std::int32_t(std::uint64_t, std::uint64_t, std::uint64_t, std::int32_t)>(EngineHash("VI_VEHICLE_ITEMS_READ"),
                                                                                                 &VehicleItemsRead);
            }
            if (can & vitems::kCanRemove)
                engine_.Bind<std::int32_t(std::uint64_t, std::uint64_t)>(EngineHash("VI_VEHICLE_REMOVE_TRACKERS"), &VehicleRemoveTrackers);
            if (can & vitems::kCanPaint) {
                engine_.Bind<std::int64_t(std::uint64_t, std::uint64_t, std::int32_t)>(EngineHash("VI_VEHICLE_GET_PAINT"), &VehicleGetPaint);
                engine_.Bind<std::int32_t(std::uint64_t, std::uint64_t, std::int32_t, std::uint32_t)>(EngineHash("VI_VEHICLE_SET_PAINT"),
                                                                                                    &VehicleSetPaint);
            }
        }
        if (build_ == 1794606036u) {
            const int can = mport::Install(exe.image.begin, exe.image.size, entityResolve_);
            if (can & mport::kCanMission)
                engine_.Bind<std::int32_t(std::int32_t)>(EngineHash("VI_MISSION_UI_ACTION"), &MissionUiAction);
            if (can & mport::kCanClock)
                engine_.Bind<std::int64_t(std::uint32_t)>(EngineHash("VI_CLOCK_MS_PER_MINUTE"), &ClockMsPerMinute);
            if (can & mport::kCanScale)
                engine_.Bind<std::int32_t(std::uint64_t, std::uint64_t, float)>(EngineHash("VI_ENTITY_SET_SCALE"), &EntitySetScale);
            if (can & mport::kCanLod) engine_.Bind<std::int32_t(float)>(EngineHash("VI_LOD_SCALE"), &LodScale);
            if (can & mport::kCanTuning) {
                engine_.Bind<std::int32_t(std::uint64_t, std::uint64_t, std::uint32_t, std::uint32_t*, std::int32_t)>(
                    EngineHash("VI_VEHICLE_MOD_LIST"), &VehicleModList);
                engine_.Bind<std::int32_t(std::uint64_t, std::uint64_t)>(EngineHash("VI_VEHICLE_APPLY_VARIATION"), &VehicleApplyVariation);
                engine_.Bind<std::int32_t(std::uint64_t, std::uint64_t)>(EngineHash("VI_VEHICLE_HAS_EXTRAS"), &VehicleHasExtras);
            }
            if (can & mport::kCanTime) {
                engine_.Bind<std::int32_t(bool)>(EngineHash("VI_TIME_SCALE_MAX_MODE"), &TimeScaleMaxMode);
            }
            if (can & mport::kCanStats) {
                engine_.Bind<std::int64_t(std::uint32_t, std::uint32_t, std::uint32_t)>(EngineHash("VI_STAT_GET_INT"), &StatGetInt);
                engine_.Bind<std::int32_t(std::uint32_t, std::uint32_t, std::uint32_t, std::int32_t)>(EngineHash("VI_STAT_SET_INT"), &StatSetInt);
            }
            if (can & mport::kCanWaypoint) {
                engine_.Bind<std::int32_t(float, float, float)>(EngineHash("VI_SET_WAYPOINT"), &SetWaypoint);
                engine_.Bind<float(float, float)>(EngineHash("VI_GROUND_HEIGHT"), &GroundHeight);
            }
            if (can & mport::kCanWater) engine_.Bind<std::int32_t(float)>(EngineHash("VI_WATER_SET_LEVEL"), &WaterSetLevel);
            if (can & mport::kCanEngine)
                engine_.Bind<std::int32_t(std::uint64_t, std::uint64_t, std::int32_t, float)>(EngineHash("VI_VEHICLE_ENGINE_SET"), &VehicleEngineSet);
            if (can & mport::kCanStrip) {
                engine_.Bind<std::int32_t(std::uint64_t, std::uint64_t)>(EngineHash("VI_PED_STRIP_CLOTHES"), &PedStripClothes);
                engine_.Bind<std::int32_t(std::uint64_t, std::uint64_t, const std::uint32_t*, std::int32_t, std::int32_t)>(
                    EngineHash("VI_PED_REMOVE_CATEGORIES"), &PedRemoveCategories);
                engine_.Bind<std::int64_t(std::uint64_t, std::uint64_t, std::int32_t)>(EngineHash("VI_PED_BASE_BODY_ITEM"), &PedBaseBodyItem);
                engine_.Bind<std::int32_t(std::uint64_t, std::uint64_t, std::uint32_t, std::uint32_t, bool, bool)>(
                    EngineHash("VI_PED_EQUIP_METAPED_ITEM"), &PedEquipMetapedItem);
            }
            if (can & mport::kCanOutfit)
                engine_.Bind<std::int32_t(std::uint64_t, std::uint64_t, std::uint32_t, bool)>(EngineHash("VI_PED_APPLY_OUTFIT"),
                                                                                             &PedApplyOutfit);
            if (can & mport::kCanBody)
                engine_.Bind<std::int32_t(std::uint64_t, std::uint64_t, std::uint32_t, float, std::int32_t)>(EngineHash("VI_PED_SET_BODY_MORPH"),
                                                                                              &PedSetBodyMorph);
        }
        if (build_ == 1794606036u && mapfog::Install(exe.image.begin, exe.image.size)) {
            engine_.Bind<std::int32_t(bool)>(EngineHash("VI_MAP_FOG_REVEAL"), &MapFogReveal);
            engine_.Bind<std::int32_t()>(EngineHash("VI_MAP_FOG_STATE"), &MapFogState);
        }
        if (build_ == 1794606036u) {
            const int can = kero::Install(exe.image.begin, exe.image.size, entityResolve_);
            if (can & 1) engine_.Bind<std::int32_t(std::int32_t)>(EngineHash("VI_FIRST_PERSON"), &FirstPersonSet);
            if (can & 2) engine_.Bind<std::int32_t(float)>(EngineHash("VI_SNOW_LEVEL"), &SnowLevelSet);
            if (gta6::kwallet::Install(exe.image.begin, exe.image.size)) {
                engine_.Bind<std::int32_t(std::int32_t, std::int64_t)>(EngineHash("VI_MONEY_BUCKET_SET"), &MoneyBucketSet);
                engine_.Bind<std::int64_t(std::int32_t)>(EngineHash("VI_MONEY_BALANCE"), &MoneyBalance);
            }
            if (gta6::sky::Install(exe.image.begin, exe.image.size))
                engine_.Bind<std::int32_t(std::int32_t, float, float, float)>(EngineHash("VI_SKY_COLOR"), &SkyColorSet);
            if (gta6::rainbo::Install(exe.image.begin, exe.image.size))
                engine_.Bind<std::int32_t(std::int32_t, std::int32_t)>(EngineHash("VI_RAINBOMIZER"), &RainbomizerSet);
            if (can & 4) {
                engine_.Bind<std::int32_t(std::uint64_t, std::uint64_t, std::uint64_t, std::int32_t)>(EngineHash("VI_METAPED_LIST"), &MetapedList);
                engine_.Bind<std::uint64_t(std::uint64_t)>(EngineHash("VI_PIN_OBJECT"), &PinObjectAt);
                engine_.Bind<std::int32_t()>(EngineHash("VI_SCRIPT_CAN_OWN"), &ScriptCanOwn);
                engine_.Bind<std::int32_t(std::uint64_t, std::uint64_t, std::uint64_t, std::int32_t)>(EngineHash("VI_METAPED_REMOVE"), &MetapedRemove);
            }
            if (can & 8)
                engine_.Bind<std::int32_t(std::uint64_t, std::uint64_t, std::uint64_t, std::int32_t)>(EngineHash("VI_METAPED_DRESS"), &MetapedDress);
        }
        if (build_ == 1794606036u && entityResolve_) {
            const int can = pguard::Install(exe.image.begin, exe.image.size, entityResolve_);
            if (can & pguard::kCanHealth)
                engine_.Bind<std::int32_t(std::uint64_t, std::uint64_t)>(EngineHash("VI_PED_HAS_HEALTH_COMPONENT"), &PedHasHealthComponent);
            if (can & pguard::kCanMoney)
                engine_.Bind<std::int32_t(std::uint64_t, std::uint64_t)>(EngineHash("VI_PED_HAS_MONEY_COMPONENT"), &PedHasMoneyComponent);
        }
        SHVI_LOG("gta6: %s", rep.log.c_str());
        InstallNativeTrace(t, exe.image.begin, exe.image.size);
        InstallWriteWatch(host.exeDir, exe.image.begin, exe.image.size);
        if (gta6::InstallCheatVehicle(exe.image.begin, exe.image.size))
        {
            engine_.Bind<int(std::uint64_t, std::int32_t)>(EngineHash("VI_CHEAT_SPAWN_VEHICLE"), &gta6::CheatSpawnVehicleQueue);
            engine_.Bind<int()>(EngineHash("VI_VEHICLE_CATALOG"), &gta6::VehicleCatalog);
            engine_.Bind<std::uint64_t(std::int32_t)>(EngineHash("VI_VEHICLE_CATALOG_KEY"), &gta6::VehicleCatalogKey);
            engine_.Bind<const char*(std::int32_t)>(EngineHash("VI_VEHICLE_CATALOG_NAME"), &gta6::VehicleCatalogName);
            engine_.Bind<const char*(std::int32_t)>(EngineHash("VI_VEHICLE_CATALOG_MAKE"), &gta6::VehicleCatalogMake);
            engine_.Bind<std::int32_t(std::int32_t)>(EngineHash("VI_VEHICLE_CATALOG_TYPE"), &gta6::VehicleCatalogType);
        }
        // Ammo and damage hooks (KillianG's gta6-mod-sdk, see NOTICE): bound only when the code matches this build.
        gta6::combat::InstallCombatHooks(exe.image.begin, exe.image.size, playerPed_);
        if (gta6::combat::g_combat.ammoReady) {
            engine_.Bind<int(bool)>(EngineHash("VI_SET_JAM_OTHER_GUNS"), &gta6::combat::SetJamOtherGuns);
            engine_.Bind<std::uint64_t()>(EngineHash("VI_GET_JAM_OTHER_GUNS_COUNTS"), &gta6::combat::JamOtherGunsCounts);
            engine_.Bind<int(bool)>(EngineHash("VI_SET_PLAYER_AMMO_LOCK"), &gta6::combat::SetPlayerAmmoLock);
            engine_.Bind<std::uint64_t()>(EngineHash("VI_GET_PLAYER_AMMO_LOCK_COUNTS"), &gta6::combat::PlayerAmmoLockCounts);
        }
        if (gta6::combat::g_combat.damageReady) {
            engine_.Bind<int(bool)>(EngineHash("VI_SET_PLAYER_DAMAGE_BLOCK"), &gta6::combat::SetPlayerDamageBlock);
            engine_.Bind<std::uint64_t()>(EngineHash("VI_GET_PLAYER_DAMAGE_BLOCK_COUNTS"), &gta6::combat::PlayerDamageBlockCounts);
        }
        {   // the native lock, from the code of a few small handlers (vi_native_lock.h)
            std::vector<gta6::native_lock::Site> sites;
            for (const char* n : {"GET_CLOCK_HOURS", "GET_CLOCK_MINUTES", "GET_GAME_TIMER", "GET_FRAME_COUNT", "PLAYER_PED_ID",
                                  "GET_PLAYER_INDEX", "IS_SCREEN_FADED_IN", "GET_FRAME_TIME", "PAUSE_CLOCK", "GET_MAX_WANTED_LEVEL"}) {
                NativeTarget nt = engine_.Find(EngineHash(n));
                gta6::native_lock::Site s;
                if (nt.thunk == &detail::ViNativeThunk && nt.fn && ParseHandlerLock(reinterpret_cast<std::uintptr_t>(nt.fn), &s))
                    sites.push_back(std::move(s));
            }
            g_nativeLock = gta6::native_lock::Agree(sites);
            const std::uintptr_t lo = exe.image.begin, hi = exe.image.begin + exe.image.size;
            auto inside = [&](std::uintptr_t a) { return a >= lo && a < hi; };
            if (g_nativeLock.Valid() && !(inside(g_nativeLock.lock) && inside(g_nativeLock.acquire) && inside(g_nativeLock.release)))
                g_nativeLock = {};
            if (g_nativeLock.Valid())
                SHVI_LOG("gta6: native lock %p (acquire %p, release %p), from %zu handlers: released after a native faults",
                         reinterpret_cast<void*>(g_nativeLock.lock), reinterpret_cast<void*>(g_nativeLock.acquire),
                         reinterpret_cast<void*>(g_nativeLock.release), sites.size());
            else
                SHVI_LOG("gta6: native lock not identified (%zu handlers parsed): a native that faults can hang the game", sites.size());
        }
        NativeTarget dca = engine_.Find(EngineHash("DISABLE_CONTROL_ACTION"));
        if (dca.thunk == &detail::ViNativeThunk && dca.fn) {
            g_disableControlAction = reinterpret_cast<rage::ViNativeHandler>(dca.fn);
            engine_.Bind<void()>(EngineHash("UI_DISABLE_MENU_CONTROLS"), &draw::DisableMenuControls);
            engine_.Bind<void()>(EngineHash("UI_DISABLE_TYPING_CONTROLS"), &UiDisableTypingControls);
            engine_.Bind<void()>(EngineHash("UI_DISABLE_PAD_CONTROLS"), &UiDisablePadControls);
        }
        logUi();
    }

    // T2.7: one switch, read once. Unknown or missing file = none.
    void ConfigureThreadContext(const HostInfo& host, const scan::Report& r) {
        auto mode = gta6::ParseThreadContextMode(ReadSmallFile(host.shviDir + L"\\thread_context.txt"));
        g_vi.threadEngine.enter = reinterpret_cast<gta6::ThreadContextEngine::ScopeEnterFn>(r.Get(target::kScopeEnter));
        g_vi.threadEngine.leave = reinterpret_cast<gta6::ThreadContextEngine::ScopeLeaveFn>(r.Get(target::kScopeLeave));
        if (g_vi.threadEngine.leave) ResolveTlsThunk(r.Get(target::kScopeLeave) + 10);  // push x5, sub rsp: 10 bytes
        SHVI_LOG("gta6: title TLS array: %s", g_tlsArrayThunk ? "through the host's thunk" : "gs:[58h]");
        g_vi.threadEngine.tlsBlock = &EngineTlsBlock;
        if (std::uintptr_t off = r.Get(target::kTlsScriptThread)) g_vi.threadEngine.tlsThreadOffset = off;
        else if (mode == gta6::ThreadContextMode::TlsSwap) mode = gta6::ThreadContextMode::None;
        if (mode == gta6::ThreadContextMode::EngineScope && (!g_vi.threadEngine.enter || !g_vi.threadEngine.leave))
            mode = gta6::ThreadContextMode::None;
        g_vi.threadMode = mode;
        SHVI_LOG("gta6: plugin thread context: %s",
                 mode == gta6::ThreadContextMode::EngineScope ? "engine scope"
                 : mode == gta6::ThreadContextMode::TlsSwap   ? "TLS swap"
                                                              : "none (default; T3.5 decides)");
    }

    // Reads the operand keys back from the image and compares them with the
    // ones vi_script.h was written against; installs the script inventory.
    void ResolveScriptRuntime(const scan::Report& r, const HostInfo& host, const pe::Module& exe) {
        namespace sc = gta6::script;
        std::uintptr_t keyA = r.Get(target::kOperandKeyA), mul = r.Get(target::kOperandMul);
        if (keyA && mul) {
            sc::OperandKeys k{};
            std::memcpy(k.a.data(), reinterpret_cast<const void*>(keyA), 8);
            std::memcpy(k.b.data(), reinterpret_cast<const void*>(keyA + 16), 8);  // adjacent in this build
            k.mul = *reinterpret_cast<const std::uint8_t*>(mul);
            keysMatch_ = k.a == sc::kXboxKeys.a && k.b == sc::kXboxKeys.b && k.mul == sc::kXboxKeys.mul;
        }
        std::uintptr_t link = r.Get(target::kProgramLink);
        // T2.2: the census rides on the link detour; it needs the native base global.
        std::wstring flag = host.shviDir + L"\\native_census.on";
        if (r.Get(target::kNativeBase) && keysMatch_ && GetFileAttributesW(flag.c_str()) != INVALID_FILE_ATTRIBUTES) {
            g_census.nativeBaseGlobal = r.Get(target::kNativeBase);
            g_census.imageBase = exe.image.begin;
            g_census.imageSize = exe.image.size;
            g_census.out = _wfopen((host.shviDir + L"\\native_census.tsv").c_str(), L"w");
            if (g_census.out)
                std::fprintf(g_census.out, "program\tsite\thandler_rva\targc\tretc\thandler_id\n");
        }
        SHVI_LOG("gta6: native census %s", g_census.out ? "on (shvi\\native_census.tsv)" : "off");
        // Script heaps: this build only (fixed RVAs). shvi\\script_heap.txt = auto | 0 | 1 | 2 switches the heap
        // around script_function_call; without the file the heaps are only logged.
        if (build_ == 1794606036u) {
            g_heaps.imageBase = exe.image.begin;
            g_ownerCheckBase = exe.image.begin;
            SHVI_LOG("gta6: entity update job wait bounded on plugin ticks: %s",
                     InstallJobWaitHook(exe.image.begin + 0x542C600) ? "yes" : "NO (hook failed)");
            // Default heap 2: the pooled types the async creators allocate have regions in heaps 1 and 2, and
            // heap 1 crashed the game in run 17; ped and object creation completed under heap 2 (2026-11-26).
            if (int n = std::atoi(ReadSmallFile(host.shviDir + L"\\move_putoff_test.txt").c_str()); n > 0) {
                g_forcePutOff.store(n, std::memory_order_relaxed);
                SHVI_LOG("gta6: test switch: the next %d moves on plugin ticks are put off first", n);
            }
            std::string m = ReadSmallFile(host.shviDir + L"\\script_heap.txt");
            g_heaps.mode = 2;
            if (m.rfind("auto", 0) == 0) g_heaps.mode = -1;
            else if (m.rfind("off", 0) == 0) g_heaps.mode = -2;
            else if (!m.empty() && m[0] >= '0' && m[0] <= '2') g_heaps.mode = m[0] - '0';
            g_createOwnerOn = ReadSmallFile(host.exeDir + L"\\shvi\\create_owner.txt").rfind("off", 0) != 0;
            SHVI_LOG("gta6: extra creation ticks %s (shvi\\create_owner.txt)", g_createOwnerOn ? "on" : "off");
            std::string pm = ReadSmallFile(host.exeDir + L"\\shvi\\pin_task.txt");
            if (!pm.empty() && (pm[0] == '1' || pm[0] == '2')) g_pinMode = pm[0] - '0';
            SHVI_LOG("gta6: script heap for script_function_call: %s", g_heaps.mode == -2 ? "unchanged (log only)"
                                                                       : g_heaps.mode == -1 ? "auto" : "fixed index");
        }
        bool inventory = InstallLinkHook(link);
        bool threadCheck = InstallCallHook(r.Get(target::kScriptCall));
        SHVI_LOG("gta6: thread layout check on script_call %s", threadCheck ? "on" : "off");
        SHVI_LOG("gta6: script runtime: link %p (inventory %s), builtin types %p, native base global %p, "
                 "operand keys %s",
                 reinterpret_cast<void*>(link), inventory ? "on" : "off",
                 reinterpret_cast<void*>(r.Get(target::kBuiltinTypes)),
                 reinterpret_cast<void*>(r.Get(target::kNativeBase)),
                 keyA ? (keysMatch_ ? "match vi_script.h" : "DIFFER from vi_script.h (new build?)") : "not found");
    }

    std::uint32_t build_ = 0;
    bool keysMatch_ = false;
    std::uintptr_t scriptStore_ = 0;
    std::uintptr_t scriptMgrUpdate_ = 0;
    std::uintptr_t modeGlobal_ = 0;
    EntityResolveFn entityResolve_ = nullptr;
    EntityMakeRefFn entityMakeRef_ = nullptr;
    std::uintptr_t poolPeds_ = 0;
    std::uintptr_t poolVehicles_ = 0;
    std::uintptr_t poolObjects_ = 0;
    std::uintptr_t playerPed_ = 0;
    std::uintptr_t versionString_ = 0;
    std::uintptr_t instances_ = 0;
    bool versionLogged_ = false;
    EngineTable engine_;
    rage::ViNativeHandler hudObjectiveSet_ = nullptr;
    rage::ViNativeHandler hudObjectivePrint_ = nullptr;
    rage::ViNativeHandler hudObjectiveClear_ = nullptr;
    rage::ViNativeHandler hudMessageClear_ = nullptr;
};

class Gta6PcPlaceholder final : public GameProfile {
public:
    const char* Name() const override { return "GTA VI PC (placeholder)"; }
    bool Matches(const HostInfo&) const override { return false; }  // exe name unknown until release
    std::uint32_t Build() const override { return 0; }
    std::vector<std::wstring_view> AntiCheatModules() const override { return {}; }  // fill from Q0
    std::vector<std::wstring_view> OnlineCommandLineFlags() const override { return {}; }
    // Start from the Xbox set: same engine, same compiler family.
    std::vector<scan::Target> ScanTargets() const override { return XboxTargets(); }
    ResolveResult Resolve(const HostInfo&, const pe::Module&, std::string* log) override {
        if (log) *log = "GTA VI PC profile is a placeholder";
        return ResolveResult::Unsupported;
    }
    NativeTarget FindTarget(std::uint64_t) override { return {}; }
    bool InstallTick(TickFn) override { return false; }
    void RemoveTick() override {}
    GameMode QueryMode(Invoker&) override { return GameMode::Unknown; }  // fail closed
};

}  // namespace

std::vector<std::unique_ptr<GameProfile>> CreateGta6Profiles() {
    std::vector<std::unique_ptr<GameProfile>> v;
    v.push_back(std::make_unique<Gta6Xbox>());
    v.push_back(std::make_unique<Gta6PcPlaceholder>());
    return v;
}

}  // namespace shvi
