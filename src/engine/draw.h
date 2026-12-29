// GENERIC. The shared draw layer behind the SDK's UI_* contract (sdk/include/shvi/vi_ui.hpp), built on
// every platform (win64, sim, ps5).
//
//   script thread                                   present / flip thread (platform)
//   UI_DRAW_RECT -> draw::Rect ─┐
//   UI_DRAW_TEXT -> draw::Text ─┤
//   UI_DRAW_IMAGE -> draw::Image┴> List() back ── FinishTick ──> Front() -> the platform's renderer
//   UI_DISABLE_MENU_CONTROLS -> draw::DisableMenuControls -> Platform::DisableMenuControls
//
// The producer (fibers and tick callbacks) appends to the back frame; FinishTick publishes it at the end
// of each tick, or clears it when no script ran (gate closed, online guard latched) so a menu vanishes
// instead of staying frozen. The consumer reads the newest published frame and redraws it if presents
// outpace ticks. A published frame is immutable and shared: the consumer keeps it alive while drawing.
//
// Each platform binds the three UI_* names to the functions below in its own way (Windows: the profile's
// engine table; PS5: the runtime's native backend), draws Front() with its own renderer, and sets a
// Platform for what only it can do.
#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace shvi::draw {

// UI_DRAW_TEXT's font argument. Anything else draws with the regular face.
inline constexpr int kFontRegular = 0, kFontBold = 1, kFontDisplay = 2, kFontCondensed = 3, kFontCount = 4;

struct Item {
    enum class Kind : std::uint8_t { Rect, Text, Image } kind = Kind::Rect;
    float x = 0, y = 0, w = 0, h = 0;  // normalised 0..1, top-left (text: anchor per align, top of line)
    std::uint32_t rgba = 0;            // 0xRRGGBBAA
    // UI_DRAW_RECT_EX only (a plain Rect leaves them 0; a renderer that ignores them draws a solid rect):
    // a second colour for a gradient (right or bottom edge), corner radius and outline thickness in screen
    // heights (thickness > 0 draws only the outline), the top edge shifted right by `skew` screen widths (a
    // parallelogram; corners stay square), and kRect* / kCorner* flags (no corner bit: all four corners).
    std::uint32_t rgba2 = 0;
    float radius = 0, thickness = 0, skew = 0;
    int flags = 0;
    float scale = 0.35f;
    int align = 0;                     // 0 left, 1 centre, 2 right
    int font = kFontRegular;
    std::string text;                  // Image: the resolved file path (UTF-8); rgba tints it, radius rounds it,
                                       // flags is the fit (kImage*)
};
using Frame = std::vector<Item>;

// UI_DRAW_RECT_EX's flags: a gradient, and which way it runs; then the corners `radius` rounds.
inline constexpr int kRectGradient = 1, kRectVertical = 2;
// UI_DRAW_IMAGE's fit: stretch to the rect, whole picture inside it (letterboxed), or fill it (cropped).
// kImagePointer: the menu's own mouse pointer, stretched; x and y are its corner from where the mouse is as the frame is shown.
inline constexpr int kImageStretch = 0, kImageContain = 1, kImageCover = 2, kImagePointer = 3;
inline constexpr int kCornerTopLeft = 1 << 4, kCornerTopRight = 1 << 5, kCornerBottomLeft = 1 << 6, kCornerBottomRight = 1 << 7;

class DrawList {
public:
    DrawList();
    // Producer side (one thread).
    void AddRect(float x, float y, float w, float h, std::uint32_t rgba);
    // See Item's rect extras. radius and thickness are clamped to 0..0.5 (NaN: 0).
    void AddRectEx(float x, float y, float w, float h, std::uint32_t rgba, std::uint32_t rgba2, float radius, float thickness,
                   float skew, int flags);
    // align is clamped to 0..2; a font outside 0..kFontCount-1 becomes kFontRegular; the text is copied.
    void AddText(std::string_view text, float x, float y, float scale, std::uint32_t rgba, int align,
                 int font = kFontRegular);
    // path is a full file path the platform's renderer can open; fit is kImage*, radius as AddRectEx.
    void AddImage(std::string_view path, float x, float y, float w, float h, std::uint32_t rgba, float radius, int fit);
    void Publish();  // back -> front, back cleared
    void Clear();    // publish an empty frame and drop pending back items
    std::size_t Pending() const { return back_.size(); }
    // Consumer side (any thread).
    std::shared_ptr<const Frame> Front() const;  // never null
    std::uint64_t Generation() const;            // increments on each Publish/Clear

private:
    void Swap(Frame next);
    Frame back_;
    mutable std::mutex mu_;
    std::shared_ptr<const Frame> front_;
    std::uint64_t gen_ = 0;
};

DrawList& List();
void FinishTick(bool pluginsRan);  // true: Publish, false: Clear

// What a platform does itself.
class Platform {
public:
    virtual ~Platform() = default;
    // Keep the menu's buttons away from the game this frame (UI_DISABLE_MENU_CONTROLS).
    virtual void DisableMenuControls() = 0;
    // UI_MOUSE: want = the menu needs the pointer this frame (the platform frees and draws it, and keeps
    // the buttons and camera away from the game). Returns kMouse* bits; 0 where there is no mouse.
    virtual std::uint64_t Mouse(bool want) { (void)want; return 0; }
    // UI_DRAW_IMAGE's path (relative to the platform's picture folder, extension optional) to a file the
    // renderer can open, or "" when there is no such picture.
    virtual std::string ResolveImage(std::string_view relative) { (void)relative; return {}; }
};
void SetPlatform(Platform* p);  // nullptr: DisableMenuControls does nothing

// UI_MOUSE's result: bits 0..15 x and 16..31 y in 1/65535 of the screen, then the buttons and a valid bit.
inline constexpr std::uint64_t kMouseLeft = 1ull << 32, kMouseRight = 1ull << 33, kMouseValid = 1ull << 40;

// The UI_* contract, in vi_ui.hpp's argument order. Call from the script thread.
void Rect(float x, float y, float w, float h, std::uint32_t rgba);
void RectEx(float x, float y, float w, float h, std::uint32_t rgba, std::uint32_t rgba2, float radius, float thickness, float skew,
            std::int32_t flags);
void Text(const char* utf8, float x, float y, float scale, std::int32_t font, std::uint32_t rgba, std::int32_t align);
void DisableMenuControls();
// True while a plugin's menu has held the game's controls in the last 250 ms (an open menu does every tick).
bool MenuHoldingControls();
// UI_DRAW_IMAGE(path, x, y, w, h, rgba, radius, fit): 1 when the picture exists (drawn, or loading), 0 when not.
std::int32_t Image(const char* relative, float x, float y, float w, float h, std::uint32_t rgba, float radius, std::int32_t fit);
// UI_MOUSE(want): see Platform::Mouse.
std::uint64_t Mouse(std::int32_t want);

}  // namespace shvi::draw
