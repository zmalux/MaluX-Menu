// ScriptHook VI - GTA VI drawing backend for shvi/ui.hpp.
//
// GTA VI has no public native names, so the backend calls three engine
// functions by name (sdk::EngineHash). The profile binds them to whatever
// draws in that build: the game's own HUD functions once they are found
// (native discovery, docs/SCRIPT_MODDING.md), or the overlay (ARCHITECTURE §F). On PS5 the
// runtime answers them itself and draws on the CPU (platforms/ps5/runtime/draw.h).
// Until a profile binds them the calls do nothing: the invoker logs an
// unknown hash once and returns zeros, so a menu plugin loads and runs blind.
//
// Contract (all coordinates normalised 0..1, origin top-left; colour 0xRRGGBBAA):
//   UI_DRAW_RECT(float x, float y, float w, float h, u32 rgba)
//   UI_DRAW_TEXT(const char* utf8, float x, float y, float scale, i32 font, u32 rgba, i32 align)
//                align 0 left (x = left edge), 1 centre, 2 right (x = right edge)
//   UI_DISABLE_MENU_CONTROLS()   keep menu keys away from the game this frame
//   i32 UI_DRAW_IMAGE(const char* relative, float x, float y, float w, float h, u32 rgba, float radius, i32 fit)
//                a picture from the host's picture folder (Windows: <game>\shvi\images\; extension optional);
//                fit 0 stretch, 1 inside, 2 fill, 3 the mouse pointer (x, y: its corner from the mouse;
//                drawn instead of the host's arrow while UI_MOUSE has the pointer). Returns 1 when the picture exists, 0 when not (draws nothing).
//   u64 UI_MOUSE(i32 want)       want 1 every frame the menu needs the pointer: the host frees and draws it
//                and keeps the mouse away from the game. Bits 0..15 x, 16..31 y (of 65535), 32 left button,
//                33 right button, 40 valid. 0 where there is no pointer.
// Call these from a script fiber or tick callback (they run on the game thread).
#pragma once
#include "shvi.hpp"
#include "ui.hpp"

#include <cstdint>
#include <string>
#include <unordered_map>

namespace shvi::vi {

namespace engine {
inline constexpr std::uint64_t UI_DRAW_RECT = sdk::EngineHash("UI_DRAW_RECT");
inline constexpr std::uint64_t UI_DRAW_TEXT = sdk::EngineHash("UI_DRAW_TEXT");
// UI_DRAW_RECT_EX(x, y, w, h, u32 rgba, u32 rgba2, float radius, float thickness, float skew, i32 flags):
// flags 1 gradient, 2 vertical, then ui::rect::TopLeft... for the corners radius rounds (none: all four).
inline constexpr std::uint64_t UI_DRAW_RECT_EX = sdk::EngineHash("UI_DRAW_RECT_EX");
inline constexpr std::uint64_t UI_DISABLE_MENU_CONTROLS = sdk::EngineHash("UI_DISABLE_MENU_CONTROLS");
inline constexpr std::uint64_t UI_DISABLE_TYPING_CONTROLS = sdk::EngineHash("UI_DISABLE_TYPING_CONTROLS");
inline constexpr std::uint64_t UI_DISABLE_PAD_CONTROLS = sdk::EngineHash("UI_DISABLE_PAD_CONTROLS");
inline constexpr std::uint64_t UI_DRAW_IMAGE = sdk::EngineHash("UI_DRAW_IMAGE");
inline constexpr std::uint64_t UI_MOUSE = sdk::EngineHash("UI_MOUSE");
}  // namespace engine

constexpr std::uint32_t PackRgba(const ui::Color& c) {
    return (std::uint32_t(c.r) << 24) | (std::uint32_t(c.g) << 16) | (std::uint32_t(c.b) << 8) | std::uint32_t(c.a);
}

class EngineBackend final : public ui::Backend {
public:
    void Draw(const ui::DrawCmd& c) override {
        if (muted_) return;
        if (c.kind == ui::DrawCmd::Image) {
            if (HasImages()) invoke<std::int32_t>(engine::UI_DRAW_IMAGE, c.text.c_str(), c.x, c.y, c.w, c.h, PackRgba(c.color), c.radius, c.fit);
            return;
        }
        if (c.kind == ui::DrawCmd::Rect) {
            if (!c.Plain() && HasRectEx()) {
                int flags = (c.gradient ? 1 : 0) | (c.vertical ? 2 : 0) | static_cast<int>(c.corners & 0xF0u);
                invoke<void>(engine::UI_DRAW_RECT_EX, c.x, c.y, c.w, c.h, PackRgba(c.color), PackRgba(c.gradient ? c.color2 : c.color),
                             c.radius, c.thickness, c.skew, flags);
            } else if (c.thickness <= 0) {  // an outline has no plain equivalent
                invoke<void>(engine::UI_DRAW_RECT, c.x, c.y, c.w, c.h, PackRgba(c.color));
            }
            return;
        }
        int align = c.align == ui::Align::Left ? 0 : c.align == ui::Align::Center ? 1 : 2;
        invoke<void>(engine::UI_DRAW_TEXT, c.text.c_str(), c.x, c.y, c.scale, c.font, PackRgba(c.color), align);
    }

    // Whether the host has this picture (asked once per picture: a zero-size UI_DRAW_IMAGE draws nothing).
    bool HasImage(const std::string& relative) {
        if (relative.empty() || !HasImages()) return false;
        auto it = known_.find(relative);
        if (it != known_.end()) return it->second;
        if (known_.size() > 4096) known_.clear();
        const bool yes = invoke<std::int32_t>(engine::UI_DRAW_IMAGE, relative.c_str(), 0.0f, 0.0f, 0.0f, 0.0f, 0u, 0.0f, 0) != 0;
        known_.emplace(relative, yes);
        return yes;
    }
    // While muted nothing is drawn (a photo of the game alone is being taken).
    void Mute(bool on) { muted_ = on; }
    // After a picture file was written: the next HasImage looks for it again.
    void Forget(const std::string& relative) { known_.erase(relative); }
    bool HasImages() {
        if (images_ < 0) images_ = native_exists(engine::UI_DRAW_IMAGE) ? 1 : 0;
        return images_ == 1;
    }

private:
    bool muted_ = false;
    int images_ = -1;
    std::unordered_map<std::string, bool> known_;
    // UI_DRAW_RECT_EX came with ScriptHook VI's rounded / gradient rects; older hosts lack it.
    bool HasRectEx() {
        if (rectEx_ < 0) rectEx_ = native_exists(engine::UI_DRAW_RECT_EX) ? 1 : 0;
        return rectEx_ == 1;
    }
    int rectEx_ = -1;
};

inline void DisableMenuControls() { invoke<void>(engine::UI_DISABLE_MENU_CONTROLS); }

// UI_MOUSE: the pointer for a menu that wants it this frame. valid false on hosts without one.
struct Pointer {
    float x = 0, y = 0;
    bool left = false, right = false, valid = false;
    int wheel = 0;  // notches since last frame, + away from the user
};
inline Pointer Mouse(bool want) {
    static const bool has = native_exists(engine::UI_MOUSE);
    Pointer p;
    if (!has) return p;
    const auto m = invoke<std::uint64_t>(engine::UI_MOUSE, static_cast<std::int32_t>(want ? 1 : 0));
    p.valid = (m >> 40) & 1;
    if (!p.valid) return p;
    p.x = static_cast<float>(m & 0xFFFF) / 65535.0f;
    p.y = static_cast<float>((m >> 16) & 0xFFFF) / 65535.0f;
    p.left = (m >> 32) & 1;
    p.right = (m >> 33) & 1;
    p.wheel = static_cast<std::int8_t>((m >> 48) & 0xFF);
    return p;
}
// While the user types into a menu search: letter keys stop moving the player. No-op on older hosts.
inline void DisableTypingControls() {
    static const bool has = native_exists(engine::UI_DISABLE_TYPING_CONTROLS);
    if (has) invoke<void>(engine::UI_DISABLE_TYPING_CONTROLS);
}
// While a controller drives the menu and the player keeps driving: only the menu's buttons are held back.
// Older hosts: the typing set (the character stops).
inline void DisablePadControls() {
    static const bool has = native_exists(engine::UI_DISABLE_PAD_CONTROLS);
    if (has) invoke<void>(engine::UI_DISABLE_PAD_CONTROLS);
    else DisableTypingControls();
}

}  // namespace shvi::vi
