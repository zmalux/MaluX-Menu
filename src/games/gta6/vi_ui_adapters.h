// GAME-SPECIFIC: GTA VI. Engine adapters behind the SDK's UI_* contract
// (sdk/include/shvi/vi_ui.hpp, TASKS T2.8).
//
//   UI_DISABLE_MENU_CONTROLS  -> PAD.DISABLE_CONTROL_ACTION(0, control, false)
//                               for each control the menu keys overlap.
//                               Handler 0x144BC94F0, behaviour-checked (crossmap).
//   UI_DRAW_RECT, UI_DRAW_TEXT -> draw::Rect / draw::Text, the shared draw list
//                               (engine/draw.h), drawn on the present thread by
//                               core/overlay_d3d12. This build has no
//                               script draw natives: none of the 6,798 natives
//                               the shipped scripts call draws a rect or text,
//                               and none of the 31 uncalled handlers has that
//                               shape (T1.6). The scripts' UI goes through
//                               DATABINDING/UIAPPS. Text is copied; `font` picks
//                               the overlay face (0 regular, 1 bold, 2 display;
//                               others regular); align is clamped to 0..2.
//
// Control actions are atStringHash("INPUT_...") of the rage::InputType names
// (par dump enum rage__InputType; the scripts pass e.g. INPUT_MOVE_LR =
// 0x4D8FB4C1 to IS_CONTROL_JUST_PRESSED).
#pragma once
#include "core/joaat.h"
#include "core/native_context.h"

#include <array>
#include <cstdint>

namespace shvi::gta6 {

inline constexpr std::array<std::uint32_t, 14> kMenuControls{{
    Joaat("INPUT_FRONTEND_UP"),     Joaat("INPUT_FRONTEND_DOWN"),   Joaat("INPUT_FRONTEND_LEFT"),
    Joaat("INPUT_FRONTEND_RIGHT"),  Joaat("INPUT_FRONTEND_ACCEPT"), Joaat("INPUT_FRONTEND_CANCEL"),
    Joaat("INPUT_FRONTEND_RDOWN"),  Joaat("INPUT_FRONTEND_RRIGHT"), Joaat("INPUT_PHONE"),
    Joaat("INPUT_CHARACTER_WHEEL"), Joaat("INPUT_SELECT_WEAPON_UNARMED"), Joaat("INPUT_ATTACK"),
    Joaat("INPUT_AIM"),             Joaat("INPUT_MELEE_ATTACK"),
}};
static_assert(Joaat("INPUT_MOVE_LR") == 0x4D8FB4C1u, "the hash scripts pass for INPUT_MOVE_LR");
// What letter keys do on foot and in a vehicle, held back while the user types into a menu search.
// Names from GTA V; a name this build lacks disables nothing.
// Also held back while the controller drives the menu: LB / RB / Y / X change tab and go to the rail there.
inline constexpr std::array<std::uint32_t, 29> kTypingControls{{
    Joaat("INPUT_MOVE_LR"),      Joaat("INPUT_MOVE_UD"),         Joaat("INPUT_SPRINT"),       Joaat("INPUT_JUMP"),
    Joaat("INPUT_ENTER"),        Joaat("INPUT_DUCK"),            Joaat("INPUT_COVER"),        Joaat("INPUT_RELOAD"),
    Joaat("INPUT_TALK"),         Joaat("INPUT_CONTEXT"),         Joaat("INPUT_PICKUP"),       Joaat("INPUT_DETONATE"),
    Joaat("INPUT_SPECIAL_ABILITY"), Joaat("INPUT_MAP"),          Joaat("INPUT_VEH_ACCELERATE"), Joaat("INPUT_VEH_BRAKE"),
    Joaat("INPUT_VEH_MOVE_LR"),  Joaat("INPUT_VEH_EXIT"),        Joaat("INPUT_VEH_HORN"),     Joaat("INPUT_VEH_HANDBRAKE"),
    Joaat("INPUT_VEH_HEADLIGHT"), Joaat("INPUT_LOOK_BEHIND"),
    Joaat("INPUT_SELECT_WEAPON"), Joaat("INPUT_VEH_RADIO_WHEEL"), Joaat("INPUT_VEH_SELECT_NEXT_WEAPON"),
    Joaat("INPUT_FRONTEND_LB"),   Joaat("INPUT_FRONTEND_RB"),     Joaat("INPUT_FRONTEND_Y"),   Joaat("INPUT_FRONTEND_X"),
}};

// Settings > Controller "Keep driving": only the buttons the menu uses (D-pad, A, B, X, Y, LB, RB) are held back;
// the sticks and triggers still walk, steer, accelerate and brake. Names from GTA V; a name this build lacks
// disables nothing.
inline constexpr std::array<std::uint32_t, 22> kPadMenuControls{{
    Joaat("INPUT_SPRINT"),        Joaat("INPUT_JUMP"),            Joaat("INPUT_RELOAD"),       Joaat("INPUT_MELEE_ATTACK_LIGHT"),
    Joaat("INPUT_ENTER"),         Joaat("INPUT_COVER"),           Joaat("INPUT_CONTEXT"),      Joaat("INPUT_SELECT_WEAPON"),
    Joaat("INPUT_VEH_EXIT"),      Joaat("INPUT_VEH_HANDBRAKE"),   Joaat("INPUT_VEH_HEADLIGHT"), Joaat("INPUT_VEH_CIN_CAM"),
    Joaat("INPUT_VEH_DUCK"),      Joaat("INPUT_VEH_RADIO_WHEEL"), Joaat("INPUT_VEH_SELECT_NEXT_WEAPON"),
    Joaat("INPUT_VEH_NEXT_RADIO"), Joaat("INPUT_VEH_PREV_RADIO"),
    Joaat("INPUT_FRONTEND_LB"),   Joaat("INPUT_FRONTEND_RB"),     Joaat("INPUT_FRONTEND_Y"),   Joaat("INPUT_FRONTEND_X"),
    Joaat("INPUT_VEH_HORN"),
}};

// Held back while a menu has the pointer: the weapon wheel's next / previous (the mouse wheel turns the menu's pages), the
// camera look (2026-12-13: on VODKA the camera turned with the cursor; larp lets go of mouse look itself), and everything a
// click does: shooting, aiming and hitting, on foot and from any seat (2026-12-22). VODKA and RecodeX feed the vehicle ones
// from the mouse's buttons themselves, past the pad. A name this build lacks disables nothing.
inline constexpr std::array<std::uint32_t, 31> kMouseControls{{
    Joaat("INPUT_WEAPON_WHEEL_NEXT"), Joaat("INPUT_WEAPON_WHEEL_PREV"),
    Joaat("INPUT_LOOK_LR"),           Joaat("INPUT_LOOK_UD"),
    Joaat("INPUT_LOOK_LEFT_ONLY"),    Joaat("INPUT_LOOK_RIGHT_ONLY"),
    Joaat("INPUT_LOOK_UP_ONLY"),      Joaat("INPUT_LOOK_DOWN_ONLY"),
    Joaat("INPUT_ATTACK"),            Joaat("INPUT_ATTACK2"),
    Joaat("INPUT_AIM"),               Joaat("INPUT_MELEE_ATTACK"),
    Joaat("INPUT_MELEE_ATTACK1"),     Joaat("INPUT_MELEE_ATTACK2"),
    Joaat("INPUT_MELEE_ATTACK_LIGHT"), Joaat("INPUT_MELEE_ATTACK_HEAVY"),
    Joaat("INPUT_MELEE_ATTACK_ALTERNATE"), Joaat("INPUT_MELEE_BLOCK"),
    Joaat("INPUT_VEH_ATTACK"),        Joaat("INPUT_VEH_ATTACK2"),
    Joaat("INPUT_VEH_AIM"),           Joaat("INPUT_VEH_CAR_AIM"),
    Joaat("INPUT_VEH_CAR_ATTACK"),    Joaat("INPUT_VEH_BOAT_AIM"),
    Joaat("INPUT_VEH_BOAT_ATTACK"),   Joaat("INPUT_VEH_FLY_ATTACK"),
    Joaat("INPUT_VEH_PLANE_ATTACK"),  Joaat("INPUT_VEH_PASSENGER_AIM"),
    Joaat("INPUT_VEH_PASSENGER_ATTACK"), Joaat("INPUT_VEH_SELECT_NEXT_WEAPON"),
    Joaat("INPUT_VEH_SELECT_PREV_WEAPON"),
}};

// Calls DISABLE_CONTROL_ACTION(group, control, disableRelated) the way the VM does:
// three 8-byte cells, no results.
template <std::size_t N = kMenuControls.size()>
inline void DisableControls(rage::ViNativeHandler disableControlAction, std::uint32_t group = 0,
                            const std::array<std::uint32_t, N>& controls = kMenuControls) {
    if (!disableControlAction) return;
    for (std::uint32_t c : controls) {
        std::uint64_t args[3] = {group, c, 0};
        std::uint64_t ret[4] = {};
        rage::ViNativeContext ctx{args, ret, 3, 0};
        disableControlAction(&ctx);
    }
}

}  // namespace shvi::gta6
