// ScriptHook VI - header-only mod-menu toolkit (C++17). Game-independent.
//
//   Menu      pages of items (button, toggle, int/float slider, choice, submenu),
//             cursor with wrap-around, a scrolling window, open/close/back.
//   Layout    Menu::Layout(style) -> DrawList: rectangles and text in normalised
//             screen space (0..1, origin top-left). Pure, so it is unit-tested.
//   Backend   draws a DrawList. GTA VI: shvi::vi::EngineBackend (vi_ui.hpp)
//             calls three engine functions by name; menus don't change when
//             the drawing route behind those names does.
//   Input     InputQueue: pass InputQueue::OnKey to api->keyboard_register. Keys
//             arrive on the window thread; drain them with Pop() in your script.
//
// Typical script loop:
//   for (;;) {
//       for (ui::Action a; (a = input.Pop()) != ui::Action::None;) menu.Handle(a);
//       ui::Submit(backend, menu.Layout(style));
//       shvi::wait(0);
//   }
#pragma once
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cmath>
#include <cstdio>
#include <deque>
#include <functional>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace shvi::ui {

struct Color {
    std::uint8_t r = 0, g = 0, b = 0, a = 255;
    friend bool operator==(const Color& x, const Color& y) {
        return x.r == y.r && x.g == y.g && x.b == y.b && x.a == y.a;
    }
    friend bool operator!=(const Color& x, const Color& y) { return !(x == y); }
};

enum class Align { Left, Center, Right };

// x/y: top-left for rectangles; for text, the anchor (left edge, centre or
// right edge, per align) and the top of the line.
// Shorthands for the glass look's rects (Menu::LayoutGlass): the fill, and which corners `radius` rounds
// (DrawCmd::corners; none set: all four). They map to DrawCmd's gradient / vertical / thickness fields.
namespace rect {
inline constexpr std::uint32_t Solid = 0, Vertical = 1, Horizontal = 2, Outline = 3;
inline constexpr std::uint32_t TopLeft = 1u << 4, TopRight = 1u << 5, BottomLeft = 1u << 6, BottomRight = 1u << 7;
inline constexpr std::uint32_t Top = TopLeft | TopRight, Bottom = BottomLeft | BottomRight;
}  // namespace rect

// Translation: every text a page is built with (labels, hints, sections, page titles, choice values) and the
// menu's own footer words go through Tr(). A plugin sets Translator() to its language's lookup and rebuilds its
// pages; unset, or a text it does not know, stays as written.
inline std::function<std::string(const std::string&)>& Translator() {
    static std::function<std::string(const std::string&)> f;
    return f;
}
inline std::string Tr(const std::string& s) {
    const auto& f = Translator();
    return f && !s.empty() ? f(s) : s;
}

struct DrawCmd {
    enum Kind { Rect, Text, Image } kind = Rect;
    float x = 0, y = 0, w = 0, h = 0;
    Color color{};
    std::string text;  // Image: the picture, relative to the host's picture folder (vi_ui.hpp UI_DRAW_IMAGE)
    int fit = 1;       // Image: 0 stretch, 1 whole picture inside the rect, 2 fill the rect (cropped), 3 the mouse pointer (x, y from the mouse)
    float scale = 0.35f;
    int font = 0;
    Align align = Align::Left;
    // Rect extras, drawn by backends that can (the GTA VI overlay); others draw a plain rect in `color`.
    // `gradient` fades from `color` (left, or top when `vertical`) to `color2`; `radius` rounds the
    // corners and `thickness` > 0 draws only the outline (both in screen heights); `skew` shifts the top
    // edge right by that many screen widths (a slanted tab).
    Color color2{};
    bool gradient = false, vertical = false;
    float radius = 0, thickness = 0, skew = 0;
    std::uint32_t corners = 0;  // rect::TopLeft... : the corners `radius` rounds (none set: all four)
    bool Plain() const { return !gradient && radius <= 0 && thickness <= 0 && skew == 0; }
};
using DrawList = std::vector<DrawCmd>;

class Backend {
public:
    virtual ~Backend() = default;
    virtual void Draw(const DrawCmd& cmd) = 0;
};

inline void Submit(Backend& b, const DrawList& list) {
    for (const auto& c : list) b.Draw(c);
}

// Faces the GTA VI overlay draws with (UI_DRAW_TEXT's font argument): Segoe UI, Segoe UI Bold,
// Bahnschrift, Arial Narrow Bold. Any other value draws with the regular face.
namespace font {
inline constexpr int Regular = 0, Bold = 1, Display = 2, Condensed = 3;
}

// Text width without a renderer: advance widths of printable ASCII for the three faces, in thousandths of
// the face's line height (the unit the overlay sizes text by). Other bytes count as an average glyph.
namespace detail {
inline constexpr std::uint16_t kAdvance[4][95] = {
    {206,214,295,444,405,615,602,173,227,227,314,514,163,301,163,293,405,405,405,405,405,405,405,405,405,405,163,163,514,514,514,337,718,485,431,465,527,380,367,516,534,200,268,436,354,675,562,567,421,567,450,399,394,517,467,702,443,416,429,227,285,227,514,312,202,383,442,347,443,393,235,443,425,182,182,374,182,648,425,441,442,443,261,319,255,425,360,543,345,364,340,227,180,227,514},
    {207,246,371,445,432,652,639,220,278,278,342,532,204,304,204,333,432,432,432,432,432,432,432,432,432,432,204,204,532,532,532,329,717,529,482,469,554,400,391,535,576,238,335,488,384,720,594,570,462,570,491,421,441,544,501,756,493,456,456,278,328,278,532,312,236,405,466,361,465,407,288,465,453,214,214,420,214,689,455,460,466,465,299,331,293,455,407,599,415,405,360,278,245,278,532},
    {269,271,378,624,577,687,652,178,339,339,430,528,227,479,227,378,552,333,517,529,569,544,513,503,562,513,227,227,424,459,429,432,890,647,646,619,656,598,559,646,679,275,505,642,573,779,700,646,623,657,652,616,481,655,587,847,567,503,544,294,378,294,503,436,294,532,544,498,539,536,317,539,559,251,268,529,290,856,559,545,544,539,427,519,326,556,500,773,517,483,495,360,275,360,514},
    {199,238,339,397,397,635,516,170,238,238,278,417,199,238,199,199,397,397,397,397,397,397,397,397,397,397,238,238,417,417,417,437,697,516,516,516,516,477,437,556,516,199,397,516,437,595,516,556,477,556,516,477,437,516,477,674,477,477,437,238,199,238,417,397,238,397,437,397,437,397,238,437,437,199,199,397,199,635,437,437,437,437,278,397,238,437,397,556,397,397,357,278,200,278,417},
};
}  // namespace detail

struct Style {
    float x = 0.715f, y = 0.085f, width = 0.255f;
    float headerHeight = 0.068f, subHeight = 0.030f, itemHeight = 0.033f, footerHeight = 0.032f;
    float accentHeight = 0.004f;  // the stripe under the header
    float padX = 0.009f;
    int maxVisible = 12;
    int font = font::Regular, boldFont = font::Bold, titleFont = font::Display;
    float titleScale = 0.62f, subScale = 0.25f, itemScale = 0.31f, tagScale = 0.20f, hintScale = 0.24f;
    // How the backend sizes text and the screen's shape, for fitting labels: a line of `scale` is
    // scale * textHeight of the screen height tall (the overlay's kTextScale), and `aspect` is width / height.
    float textHeight = 0.06f, aspect = 16.0f / 9.0f;
    std::string rootCaption = "MAIN MENU";  // the sub-header on the root page (deeper pages show the path)
    Color accent{236, 72, 153, 255};
    Color header{14, 14, 20, 240}, sub{0, 0, 0, 225}, background{8, 8, 12, 200}, highlight{236, 72, 153, 235};
    Color section{0, 0, 0, 215}, footer{0, 0, 0, 230}, scrollTrack{255, 255, 255, 28};
    Color text{240, 240, 245, 255}, textDim{125, 125, 135, 255}, textSelected{255, 255, 255, 255}, title{255, 255, 255, 255};
    Color subText{190, 190, 200, 255}, sectionText{236, 72, 153, 255}, hint{165, 165, 175, 255};
    Color switchOn{52, 211, 153, 255}, switchOff{70, 70, 82, 255}, knob{245, 245, 245, 255};

    // Banner look (BannerStyle below). With bannerName set the header shows that name centred on a
    // vertical gradient from `header` to `bannerBottom`, with `bannerTag` under it and an accent edge on
    // the left; the sub-header then names the page in capitals and the footer carries
    // "name  -  k / n", the selected item's hint going to a box under the menu.
    std::string bannerName, bannerTag;
    Color bannerBottom{14, 14, 20, 240};
    float bannerEdge = 0.0f;                    // width of the accent edge on the banner's left
    float selectedEdge = 0.0022f;               // width of the edge on the selected row's left
    Color selectedEdgeColor{255, 255, 255, 255};
    Color counterText{190, 190, 200, 255};      // "k / n" in the sub-header
    float separatorHeight = 0.0f;               // a thin line above and below the rows
    Color separator{42, 42, 42, 255};
    bool toggleText = false;                    // ON / OFF in words instead of a switch
    Color toggleOnSelected{19, 128, 58, 255}, toggleOffSelected{102, 102, 102, 255};
    bool dimValues = false;                     // values of unselected rows in textDim

    // Vi look (ViStyle below): GTA VI's settings screen. x / width are the rows' left edge and width,
    // y the top of the page title, headerHeight from there to the first row.
    enum class Look { Classic, Vi } look = Look::Classic;
    float panelWidth = 0.53f, panelFade = 0.06f;           // the full-height panel behind the menu
    Color panel{112, 66, 118, 238}, panel2{70, 40, 80, 238};  // its top and bottom colours
    float tabY = 0.07f, tabHeight = 0.0315f, tabPad = 0.0083f, tabGap = 0.002f, tabSkew = 0.0026f, tabScale = 0.52f;
    Color tabFill{255, 255, 255, 22}, tabEdge{255, 255, 255, 60}, tabSelected{255, 255, 255, 255};
    float sectionScale = 0.62f;
    Color highlight2{255, 255, 255, 50}, highlightEdge{255, 255, 255, 110};
    float valueInset = 0.0167f;                             // from the rows' right edge to the values'
    float switchW = 0.0318f, switchH = 0.0278f, switchGap = 0.015f;
    float sliderW = 0.094f, sliderH = 0.0139f, numberW = 0.043f;
    float arrowGap = 0.019f, countGap = 0.045f;
    float scrollGap = 0.0046f, scrollWidth = 0.0031f;
    float counterGap = 0.045f, counterScale = 0.55f;

    // Glass look (ViceGlassStyle below): one rounded, see-through panel with a soft shadow, a light sheen
    // and a thin bright edge; a banner on a three-stop gradient with `bannerName` centred on it (the page
    // title when empty) and `bannerTag` under it; the selected row as a gradient pill.
    bool glass = false;
    bool sidebar = false;       // Settings > Window with the mouse: the main pages in a sidebar, options in cards
    float sideHeight = 0.0f;    // that window's height
    bool buttonBar = false;     // glass: a bar under the footer with the keys, like the game's own menus
    float barHeight = 0.030f;
    float rounding = 0.012f, tagLineScale = 0.22f;
    Color sunset1{255, 45, 149, 255}, sunset2{255, 94, 110, 255}, sunset3{255, 159, 67, 255};  // banner, left to right
    Color glassTop{30, 20, 46, 150}, glassBottom{12, 10, 24, 196};
    Color sheen{255, 255, 255, 34}, edgeTop{255, 255, 255, 96}, edgeBottom{255, 255, 255, 22};
    Color shadow{0, 0, 0, 70}, pillLeft{255, 45, 149, 220}, pillRight{255, 140, 66, 220}, glow{255, 45, 149, 60};
    Color ocean{45, 226, 214, 255}, ocean2{30, 150, 255, 255};
    // 2026-12-21: the band under the banner (where you are, n / total) and its counter; a zero alpha counter uses ocean
    Color subBar{0, 0, 0, 70}, countText{0, 0, 0, 0};
    // 2026-12-21, glass: a theme's own dressing. panelImage is stretched over the panel; bannerArt and panelArt are drawn as
    // given (screen coordinates), over the banner under its name and in the panel under its rows; pillImage (tinted
    // pillLeft) takes the place of the selected row's pill; markImage sits on the panel's edge beside that row; shine 0..1
    // is where a light crossing that row is (below 0: none). headText: section headings (zero alpha: sunset3).
    // bannerImage: a scene over the whole banner, as three tiles <bannerImage>_0.._2 side by side.
    std::string panelImage, pillImage, markImage, bannerImage;
    int bannerTiles = 3;
    DrawList panelArt, bannerArt;
    Color markColor{255, 255, 255, 255}, headText{0, 0, 0, 0};
    float markSize = 0.62f, shine = -1.0f;
    std::string searchIcon;  // the magnifier of the search box
    bool caret = true;       // the search box's text cursor, blinking
    // glass: the footer's shade and hairline, the key bar and its text, the banner name's drop shadow (dark on the
    // default glass; the light Pride theme turns them around)
    Color footerShade{0, 0, 0, 70}, footerLine{255, 255, 255, 50}, barTop{0, 0, 0, 60}, barBottom{0, 0, 0, 90};
    Color barText{255, 255, 255, 200}, titleShadow{60, 0, 40, 120};
    // Dock (glass only): a rail of category icons on the panel's left, the page's sections as tabs over one list.
    bool dock = false;   // pages' sections as tabs
    bool rail = false;   // with dock: the root's icons in a rail on the left, in place of the root list (2026-12-08: off)
    float railWidth = 0.030f;  // screen widths
};

// GTA VI's own settings screen (Pause > Settings), measured on a 3840x2160 capture: a full-height purple
// panel, the page name in narrow capitals, the sibling pages as slanted tabs, rows split by thin lines,
// the selected row white fading to the right, pink switches and sliders, "k / n" under the list.
inline Style ViStyle() {
    Style s;
    s.look = Style::Look::Vi;
    s.x = 64.0f / 3840.0f;
    s.y = 46.0f / 2160.0f;
    s.width = 1848.0f / 3840.0f;
    s.headerHeight = 385.0f / 2160.0f - s.y;
    s.itemHeight = 135.0f / 2160.0f;
    s.padX = 33.0f / 3840.0f;
    s.maxVisible = 9;
    s.titleFont = font::Condensed;
    s.titleScale = 0.75f;
    s.itemScale = 0.52f;
    s.tagScale = 0.36f;
    s.hintScale = 0.40f;
    s.separatorHeight = 2.0f / 2160.0f;
    s.separator = {255, 255, 255, 26};
    s.accent = {242, 122, 168, 255};
    s.toggleOnSelected = {196, 80, 128, 255};  // slider handle
    s.highlight = {248, 248, 248, 255};
    s.text = {240, 232, 242, 255};
    s.textDim = {170, 155, 175, 255};
    s.textSelected = {30, 24, 34, 255};
    s.title = {245, 245, 245, 255};
    s.sectionText = {190, 178, 196, 255};
    s.hint = {220, 205, 225, 255};
    s.knob = {250, 250, 250, 255};
    return s;
}

// The Z-ROX mod menu's look (GPL-3.0-or-later, crates/zrox/menu/Menu.hx): its 1920x1080 sizes at its
// 1.5 scale, as screen fractions, and its colours. `name` goes on the banner; `accent` replaces Z-ROX's
// green and `accentDark` is the ON of a selected (light) row.
inline Style BannerStyle(std::string name, Color accent = {47, 212, 107, 255}, Color accentDark = {19, 128, 58, 255}) {
    Style s;
    s.x = 72.0f / 1920.0f;
    s.y = 72.0f / 1080.0f;
    s.width = 690.0f / 1920.0f;
    s.headerHeight = 144.0f / 1080.0f;
    s.accentHeight = 6.0f / 1080.0f;
    s.subHeight = 54.0f / 1080.0f;
    s.itemHeight = 54.0f / 1080.0f;
    s.footerHeight = 39.0f / 1080.0f;
    s.padX = 21.0f / 1920.0f;
    s.maxVisible = 10;
    s.titleFont = font::Bold;
    s.titleScale = 0.95f;
    s.subScale = 0.34f;
    s.itemScale = 0.40f;
    s.tagScale = 0.25f;
    s.hintScale = 0.34f;
    s.rootCaption = "MAIN MENU";
    s.bannerName = std::move(name);
    s.bannerTag = "MOD MENU";
    s.bannerEdge = 6.0f / 1920.0f;
    s.selectedEdge = 6.0f / 1920.0f;
    s.accent = accent;
    s.toggleOnSelected = accentDark;
    s.header = {22, 22, 22, 255};
    s.bannerBottom = {5, 5, 5, 255};
    s.sub = {0, 0, 0, 242};
    s.background = {0, 0, 0, 209};
    s.highlight = {242, 242, 242, 255};
    s.section = {0, 0, 0, 242};
    s.footer = {0, 0, 0, 242};
    s.text = {242, 242, 242, 255};
    s.textDim = {154, 154, 154, 255};
    s.textSelected = {12, 12, 12, 255};
    s.title = {242, 242, 242, 255};
    s.subText = accent;
    s.counterText = {154, 154, 154, 255};
    s.sectionText = accent;
    s.hint = {242, 242, 242, 255};
    s.selectedEdgeColor = accent;
    s.separatorHeight = 1.5f / 1080.0f;
    s.toggleText = true;
    s.switchOn = accent;
    s.switchOff = {154, 154, 154, 255};
    s.dimValues = true;
    return s;
}

// `s` drawn `k` times as large (0.5 to 2; FRO Trainer's Settings > Menu size). Every size, gap and text
// scale grows by `k` from the menu's top corner: the left one, or the right one for a menu on the right
// half (the classic look), so the menu stays where it was. Larger, it shows fewer rows to stay on screen.
inline Style Scaled(Style s, float k) {
    if (!(k > 0.0f)) k = 1.0f;  // NaN, zero or negative
    k = std::clamp(k, 0.5f, 2.0f);
    if (s.sidebar && s.sideHeight > 0.0f) k = std::min({k, (0.985f - s.y) / s.sideHeight, 0.97f / s.width});  // the whole window stays on screen
    if (k > 1.0f) {
        // The rows that still fit above 98% of the screen's height. Besides the rows the menu has its
        // header, then the Vi look one line of "k / n" and hint, the others a stripe, a sub-header, a
        // footer and about two rows' height for the hint box under the list.
        const float fixed = s.look == Style::Look::Vi
                                ? s.headerHeight + s.itemHeight
                                : s.headerHeight + s.accentHeight + s.subHeight + s.footerHeight + 2.0f * s.itemHeight;
        const float room = (0.98f - s.y) / k - fixed;
        const int fit = s.itemHeight > 0.0f ? static_cast<int>(room / s.itemHeight) : s.maxVisible;
        s.maxVisible = std::clamp(fit, 3, std::max(3, s.maxVisible));
    }
    const float x0 = s.x, right = s.x + s.width;
    const bool rightSide = s.x + s.width * 0.5f > 0.5f;
    for (float* v : {&s.width, &s.headerHeight, &s.subHeight, &s.itemHeight, &s.footerHeight, &s.accentHeight, &s.padX,
                     &s.titleScale, &s.subScale, &s.itemScale, &s.tagScale, &s.hintScale, &s.bannerEdge, &s.selectedEdge,
                     &s.separatorHeight, &s.panelFade, &s.tabHeight, &s.tabPad, &s.tabGap, &s.tabSkew, &s.tabScale,
                     &s.sectionScale, &s.valueInset, &s.switchW, &s.switchH, &s.switchGap, &s.sliderW, &s.sliderH, &s.numberW,
                     &s.arrowGap, &s.countGap, &s.scrollGap, &s.scrollWidth, &s.counterGap, &s.counterScale, &s.rounding,
                     &s.tagLineScale, &s.sideHeight})
        *v *= k;
    if (rightSide) s.x = right - s.width;
    s.tabY = s.y + (s.tabY - s.y) * k;                   // the tabs keep their place under the title
    s.panelWidth = x0 + (s.panelWidth - x0) * k;         // the Vi panel still covers the rows
    return s;
}

// Width of `s` at `scale` in face `font`, in screen widths (0..1).
inline float TextWidth(const std::string& s, float scale, int face, const Style& st) {
    const auto& adv = detail::kAdvance[face >= 0 && face <= 3 ? face : 0];
    std::uint32_t sum = 0;
    for (unsigned char ch : s) {
        if (ch >= 32 && ch <= 126) sum += adv[ch - 32];
        else if (ch >= 0xC0 || ch < 0x80) sum += 450;  // a UTF-8 lead byte or control: about one glyph
    }
    return static_cast<float>(sum) / 1000.0f * scale * st.textHeight / st.aspect;
}
// `s` cut to fit `maxW` (screen widths), ending in "..." when cut. Cuts on UTF-8 boundaries.
inline std::string FitText(const std::string& s, float maxW, float scale, int face, const Style& st) {
    if (maxW <= 0.0f) return {};
    if (TextWidth(s, scale, face, st) <= maxW) return s;
    const float dots = TextWidth("...", scale, face, st);
    std::string out;
    for (std::size_t i = 0; i < s.size();) {
        std::size_t len = 1;
        unsigned char ch = static_cast<unsigned char>(s[i]);
        if (ch >= 0xF0) len = 4;
        else if (ch >= 0xE0) len = 3;
        else if (ch >= 0xC0) len = 2;
        std::string next = out + s.substr(i, len);
        if (TextWidth(next, scale, face, st) + dots > maxW) break;
        out = std::move(next);
        i += len;
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out + "...";
}

// The glass look in Vice City colours: a sunset banner (pink, coral, amber) over a smoked-glass panel,
// ocean-teal switches and counter. `name` goes on the banner, `tag` under it.
inline Style ViceGlassStyle(std::string name, std::string tag = "MOD MENU") {
    Style s;
    s.glass = true;
    s.bannerName = std::move(name);
    s.bannerTag = std::move(tag);
    s.x = 0.705f; s.y = 0.075f; s.width = 0.265f;
    s.headerHeight = 0.092f; s.accentHeight = 0.0035f; s.subHeight = 0.032f; s.itemHeight = 0.035f; s.footerHeight = 0.034f;
    s.padX = 0.010f;
    s.titleScale = 0.66f;
    s.text = {238, 236, 248, 255}; s.textDim = {150, 146, 172, 255}; s.subText = {205, 200, 225, 255};
    s.hint = {180, 176, 200, 255}; s.accent = s.sunset1; s.highlight = s.pillLeft;
    s.switchOn = s.ocean; s.switchOff = {255, 255, 255, 38};
    s.dock = false;  // 2026-12-08: tabs and the icon rail tried, then taken off at the user's request
    // 2026-12-09 menu plan: rows a bit taller and text one step bigger (TV, ultrawide); the key bar under the menu
    s.itemHeight = 0.039f; s.itemScale = 0.34f; s.hintScale = 0.25f;
    s.buttonBar = true;
    // 2026-12-10: a lower banner (the player marked it too tall), the name and one heart under it
    s.headerHeight = 0.070f; s.tagScale = 0.34f;
    return s;
}
// Settings > Theme > Pride (2026-12-10): after the fatality.win look the player sent: the glass menu on a white, frosted
// panel; purple at heart with pink and blue around it (the banner pink to purple to blue, the selected row purple to
// pink, switches pink to blue like that menu's sliders); dark text. trainer_main draws the player's cat over it.
inline Style PrideStyle(std::string name, std::string tag = "MOD MENU") {
    Style s = ViceGlassStyle(std::move(name), std::move(tag));
    s.glassTop = {248, 247, 252, 240};
    s.glassBottom = {233, 231, 242, 246};
    s.sheen = {255, 255, 255, 80};
    s.edgeTop = {255, 255, 255, 235};
    s.edgeBottom = {190, 175, 225, 130};
    s.shadow = {40, 20, 70, 75};
    s.sunset1 = {242, 150, 200, 255};  // pink
    s.sunset2 = {164, 118, 236, 255};  // purple
    s.sunset3 = {118, 182, 246, 255};  // blue
    s.pillLeft = {156, 108, 234, 240};
    s.pillRight = {232, 142, 204, 240};
    s.glow = {160, 110, 240, 55};
    s.ocean = {240, 146, 196, 255};
    s.ocean2 = {118, 182, 246, 255};
    s.accent = s.sunset2;
    s.highlight = s.pillLeft;
    s.text = {46, 42, 60, 255};
    s.textDim = {126, 120, 146, 255};
    s.textSelected = {255, 255, 255, 255};
    s.subText = {84, 76, 108, 255};
    s.hint = {96, 88, 120, 255};
    s.title = {255, 255, 255, 255};
    s.titleShadow = {90, 50, 150, 90};
    s.switchOn = s.sunset2;
    s.switchOff = {70, 50, 110, 40};
    s.knob = {255, 255, 255, 255};
    s.footerShade = {150, 130, 190, 40};
    s.footerLine = {120, 100, 160, 70};
    s.barTop = {240, 236, 250, 210};
    s.barBottom = {226, 220, 242, 235};
    s.barText = {96, 84, 130, 255};
    s.subBar = {164, 118, 236, 34};
    s.countText = {140, 96, 220, 255};
    s.headText = {188, 74, 146, 255};
    return s;
}
// Settings > Theme > Bone (2026-12-10): the puppy girl's colours: a warm cream panel, chocolate-brown hair to orange
// in the banner, dark brown text; the trainer adds her card and floating bones.
inline Style BoneStyle(std::string name, std::string tag = "MOD MENU") {
    Style s = PrideStyle(std::move(name), std::move(tag));
    s.glassTop = {255, 248, 238, 242};
    s.glassBottom = {246, 232, 214, 246};
    s.edgeTop = {255, 255, 255, 235};
    s.edgeBottom = {196, 150, 110, 130};
    s.shadow = {60, 30, 10, 80};
    s.sunset1 = {92, 56, 38, 255};    // chocolate (her hoodie)
    s.sunset2 = {150, 92, 58, 255};   // her hair
    s.sunset3 = {232, 140, 62, 255};  // orange
    s.pillLeft = {140, 84, 52, 240};
    s.pillRight = {226, 136, 64, 240};
    s.glow = {200, 120, 60, 55};
    s.ocean = {150, 92, 58, 255};
    s.ocean2 = {232, 140, 62, 255};
    s.accent = s.sunset3;
    s.highlight = s.pillLeft;
    s.text = {58, 36, 24, 255};
    s.textDim = {146, 118, 98, 255};
    s.subText = {104, 74, 56, 255};
    s.hint = {118, 88, 66, 255};
    s.titleShadow = {80, 40, 15, 90};
    s.switchOn = s.sunset3;
    s.switchOff = {110, 70, 40, 40};
    s.footerShade = {190, 150, 120, 40};
    s.footerLine = {160, 120, 90, 70};
    s.barTop = {250, 238, 222, 210};
    s.barBottom = {240, 224, 204, 235};
    s.barText = {120, 84, 60, 255};
    s.subBar = {150, 92, 58, 30};
    s.countText = {150, 92, 58, 255};
    s.headText = {190, 92, 34, 255};
    return s;
}
// Settings > Theme > Watch Dogs (2026-12-10, the default): a hacker look: black smoked glass, white text, a white
// selected row with black text, neon cyan and magenta for switches and edges; trainer_main adds the animated logo in
// the banner, the player's Yoru on top and glitch shapes drifting around.
inline Style WatchDogsStyle(std::string name, std::string tag = "MOD MENU") {
    Style s = PrideStyle(std::move(name), std::move(tag));
    s.glassTop = {14, 14, 18, 236};
    s.glassBottom = {4, 4, 6, 244};
    s.sheen = {255, 255, 255, 18};
    s.edgeTop = {0, 220, 255, 200};
    s.edgeBottom = {255, 0, 160, 150};
    s.shadow = {0, 0, 0, 120};
    s.sunset1 = {6, 6, 8, 255};
    s.sunset2 = {26, 26, 32, 255};
    s.sunset3 = {6, 6, 8, 255};
    s.pillLeft = {240, 240, 244, 245};
    s.pillRight = {168, 168, 178, 245};
    s.glow = {0, 220, 255, 50};
    s.ocean = {0, 220, 255, 255};
    s.ocean2 = {255, 0, 160, 255};
    s.accent = {0, 220, 255, 255};
    s.highlight = s.pillLeft;
    s.text = {236, 236, 240, 255};
    s.textDim = {120, 120, 132, 255};
    s.textSelected = {8, 8, 10, 255};
    s.subText = {0, 220, 255, 255};
    s.hint = {150, 150, 162, 255};
    s.title = {255, 255, 255, 255};
    s.titleShadow = {0, 220, 255, 90};
    s.switchOn = {0, 220, 255, 255};
    s.switchOff = {255, 255, 255, 40};
    s.knob = {255, 255, 255, 255};
    s.footerShade = {0, 0, 0, 60};
    s.footerLine = {0, 220, 255, 70};
    s.barTop = {12, 12, 16, 220};
    s.barBottom = {4, 4, 6, 235};
    s.barText = {170, 170, 182, 255};
    s.subBar = {0, 0, 0, 70};
    s.countText = {0, 0, 0, 0};       // the neon ocean
    s.headText = {0, 220, 255, 255};  // sunset3 is near black here: the headings could not be read (2026-12-22)
    return s;
}
// Settings > Theme > Yoru (2026-12-10): the player's Yoru drawing: a white paper panel, black ink banner and selected
// row, grey lines, a touch of red; trainer_main puts her on top.
inline Style YoruStyle(std::string name, std::string tag = "MOD MENU") {
    Style s = PrideStyle(std::move(name), std::move(tag));
    s.glassTop = {252, 252, 252, 242};
    s.glassBottom = {236, 236, 238, 246};
    s.sheen = {255, 255, 255, 70};
    s.edgeTop = {30, 30, 32, 230};
    s.edgeBottom = {30, 30, 32, 160};
    s.shadow = {0, 0, 0, 80};
    s.sunset1 = {14, 14, 16, 255};
    s.sunset2 = {52, 52, 56, 255};
    s.sunset3 = {14, 14, 16, 255};
    s.pillLeft = {18, 18, 20, 245};
    s.pillRight = {70, 70, 76, 245};
    s.glow = {0, 0, 0, 40};
    s.ocean = {18, 18, 20, 255};
    s.ocean2 = {205, 30, 45, 255};
    s.accent = {205, 30, 45, 255};
    s.highlight = s.pillLeft;
    s.text = {20, 20, 22, 255};
    s.textDim = {130, 130, 136, 255};
    s.textSelected = {255, 255, 255, 255};
    s.subText = {60, 60, 64, 255};
    s.hint = {96, 96, 102, 255};
    s.title = {255, 255, 255, 255};
    s.titleShadow = {0, 0, 0, 120};
    s.switchOn = {18, 18, 20, 255};
    s.switchOff = {0, 0, 0, 40};
    s.knob = {255, 255, 255, 255};
    s.footerShade = {0, 0, 0, 30};
    s.footerLine = {0, 0, 0, 60};
    s.barTop = {246, 246, 248, 215};
    s.barBottom = {232, 232, 236, 235};
    s.barText = {70, 70, 76, 255};
    s.subBar = {0, 0, 0, 20};
    s.countText = {205, 30, 45, 255};
    s.headText = {190, 24, 38, 255};
    return s;
}
// Settings > Theme > Pride Night (2026-12-21): Pride's pink, purple and blue on a dark plum glass panel, light text.
inline Style PrideNightStyle(std::string name, std::string tag = "MOD MENU") {
    Style s = PrideStyle(std::move(name), std::move(tag));
    s.glassTop = {30, 22, 44, 238};
    s.glassBottom = {16, 12, 26, 246};
    s.sheen = {255, 255, 255, 22};
    s.edgeTop = {242, 150, 200, 190};
    s.edgeBottom = {118, 182, 246, 140};
    s.shadow = {0, 0, 0, 120};
    s.text = {240, 234, 250, 255};
    s.textDim = {160, 148, 186, 255};
    s.subText = {226, 190, 240, 255};
    s.hint = {186, 174, 210, 255};
    s.switchOff = {255, 255, 255, 40};
    s.footerShade = {0, 0, 0, 60};
    s.footerLine = {242, 150, 200, 80};
    s.barTop = {28, 20, 40, 220};
    s.barBottom = {14, 10, 22, 235};
    s.barText = {220, 200, 240, 255};
    s.subBar = {164, 118, 236, 46};
    s.countText = {242, 150, 200, 255};
    s.headText = {126, 196, 255, 255};
    return s;
}
// Settings > Window with the mouse (2026-12-09 as "Experimental UI"; 2026-12-22 in every theme): a theme's Style with the
// measures of the window: the main pages in a sidebar, the open page's options beside it, a banner over both.
inline Style SidebarFrom(Style s) {
    s.sidebar = true;
    s.buttonBar = false;
    s.width = 0.56f;
    s.x = 1.0f - 0.012f - s.width;
    s.y = 0.020f;
    s.sideHeight = 0.66f;
    s.headerHeight = 0.0748f;
    s.accentHeight = 0.003f;
    s.itemHeight = 0.031f;
    s.footerHeight = 0.036f;
    s.padX = 0.0075f;
    s.titleScale = 0.62f;
    s.itemScale = 0.262f;
    s.subScale = 0.235f;
    s.tagScale = 0.185f;
    s.hintScale = 0.215f;
    s.tagLineScale = 0.20f;
    return s;
}
inline Style SidebarStyle(std::string name) { return SidebarFrom(ViceGlassStyle(std::move(name))); }

enum class Action { None, Open, Up, Down, Left, Right, Select, Back, TabPrev, TabNext, Rail };

class Page;

struct Item {
    enum Kind { Button, Toggle, Int, Float, Choice, Submenu, Section } kind = Button;
    std::string label;
    std::function<void()> onSelect;  // Button; called after a value change for the others
    bool* flag = nullptr;
    int* ival = nullptr;
    int imin = 0, imax = 0, istep = 1;
    float* fval = nullptr;
    float fmin = 0, fmax = 0, fstep = 0.1f;
    int precision = 2;
    std::vector<std::string> options;
    Page* page = nullptr;
    // Presentation, set with Page::Tag / Hint / Dim right after adding the item.
    std::string tag;          // a short badge drawn before the value ("EXP", "12/40")
    Color tagColor{90, 90, 100, 230};
    std::string hint;         // shown in the footer while the item is selected
    std::string detail;       // a button's text on the right (a vehicle's make)
    bool dim = false;         // drawn greyed out (still selectable)
    std::function<void(int)> onSide;       // a button's Left (-1) / Right (+1), e.g. mark as favourite
    std::function<std::string()> tagFn;    // a badge worked out when drawn (overrides `tag`); empty = none
    bool tagIcon = false;                  // the badge is a symbol (a heart) in the accent colour, without a pill
    std::string image;                     // a picture shown beside the menu while selected (vi_ui.hpp UI_DRAW_IMAGE path)
    std::function<void()> onPick;          // a long list picked from its own page: run after the value is set (wear it)
    std::function<std::string()> imageFn;  // the same, worked out when drawn (a choice's picture follows its value)
    std::function<std::string(int)> optionImage;  // a long list: each value's picture, on the page it opens on
    std::string icon;                      // a small picture before the label (an SVG or PNG, tinted like the text)
    std::string words;                     // a ranked search: more words for the label (its English), folded (Page::Fold)
    std::string where;                     // a search result: the pages it is on, in small letters under its name
    int deep = 0;                          // a search result: this much further down (rows with a code for a name)
    std::uint32_t id = 0;                  // Page::Id()
    bool searchBox = false;                // drawn as an empty text field: the way into the search
    std::string Badge() const { return tagFn ? tagFn() : tag; }
    bool Selectable() const { return kind != Section; }
};

// Draws an item's icon at x, centred on cy in a row rowH tall; returns how far the label moves right.
inline float PushIcon(DrawList& out, const Item& it, float x, float cy, float rowH, const Style& st, Color c) {
    if (it.icon.empty()) return 0.0f;
    const float h = rowH * 0.58f, w = h / st.aspect;
    DrawCmd d;
    d.kind = DrawCmd::Image;
    d.text = it.icon;
    d.x = x, d.y = cy - h * 0.5f, d.w = w, d.h = h;
    d.color = c;
    d.fit = 1;
    out.push_back(std::move(d));
    return w + st.padX * 0.55f;
}

class Page {
public:
    explicit Page(std::string title) : title_(std::move(title)) {}
    const std::string& Title() const { return title_; }
    const std::vector<Item>& Items() const { return items_; }

    // A heading row between items: drawn, never selected.
    Page& Section(std::string title) {
        Item i;
        i.kind = Item::Section;
        i.label = Tr(title);
        items_.push_back(std::move(i));
        return *this;
    }
    // Presentation of the item added last.
    Page& Tag(std::string text, Color c) {
        if (!items_.empty()) { items_.back().tag = std::move(text); items_.back().tagColor = c; }
        return *this;
    }
    Page& Hint(std::string text) {
        if (!items_.empty()) items_.back().hint = Tr(text);
        return *this;
    }
    Page& Dim(bool d = true) {
        if (!items_.empty()) items_.back().dim = d;
        return *this;
    }
    // Small letters under the row's name (a vehicle's name in the game under its real one).
    Page& Under(std::string text) {
        if (!items_.empty()) items_.back().where = std::move(text);
        return *this;
    }
    // Other words the search finds the row by, and a number the page's owner knows the row by.
    Page& AlsoFind(const std::string& text) {
        if (!items_.empty()) items_.back().words = Fold(text);
        return *this;
    }
    Page& Id(std::uint32_t id) {
        if (!items_.empty()) items_.back().id = id;
        return *this;
    }
    Page& Detail(std::string text) {
        if (!items_.empty()) items_.back().detail = std::move(text);
        return *this;
    }
    Page& Image(std::string relative) {
        if (!items_.empty()) items_.back().image = std::move(relative);
        return *this;
    }
    Page& ImageFn(std::function<std::string()> fn) {
        if (!items_.empty()) items_.back().imageFn = std::move(fn);
        return *this;
    }
    Page& Icon(std::string relative) {
        if (!items_.empty()) items_.back().icon = std::move(relative);
        return *this;
    }
    Page& OnSide(std::function<void(int)> fn) {
        if (!items_.empty()) items_.back().onSide = std::move(fn);
        return *this;
    }
    Page& TagFn(std::function<std::string()> fn, bool icon = false) {
        if (!items_.empty()) {
            items_.back().tagFn = std::move(fn);
            items_.back().tagIcon = icon;
        }
        return *this;
    }
    // Empties the page so its owner can fill it again (the search text is kept: call Refilter after).
    // Never from a callback of one of its own items: that item is destroyed here.
    void Clear() {
        items_.clear();
        all_.clear();
        filtered_ = false;
    }
    void Refilter() {
        if (searchable_ && !filter_.empty()) SetFilter(filter_);
    }

    // A page the user narrows by typing (Menu::Type): it then shows the rows whose label or detail
    // holds every typed word (case ignored), each under its section heading.
    // The last row's action once a value is picked from the list's own page (a long list opens one on Select).
    Page& SearchBox() {
        if (!items_.empty()) items_.back().searchBox = true;
        return *this;
    }
    Page& OptionImages(std::function<std::string(int)> f) {
        if (!items_.empty()) items_.back().optionImage = std::move(f);
        return *this;
    }
    Page& OnPick(std::function<void()> f) {
        if (!items_.empty()) items_.back().onPick = std::move(f);
        return *this;
    }
    Page& Searchable(bool on = true) {
        searchable_ = on;
        return *this;
    }
    bool IsSearchable() const { return searchable_; }
    bool IsRanked() const { return ranked_; }
    // Flat: the dock lists the whole page under its headings, no tabs (a catalog). Searchable pages are flat too.
    Page& Flat(bool on = true) {
        flat_ = on;
        return *this;
    }
    bool IsFlat() const { return flat_ || searchable_; }
    const std::string& Filter() const { return filter_; }
    void SetFilter(std::string f) {
        if (!searchable_) return;
        if (!filtered_) {
            all_ = items_;
            filtered_ = true;
        }
        filter_ = std::move(f);
        items_.clear();
        if (ranked_ && filter_.find_first_not_of(' ') != std::string::npos) { RankedFilter(); return; }
        const Item* section = nullptr;
        for (const Item& it : all_) {
            if (it.kind == Item::Section) {
                section = &it;
                continue;
            }
            if (!Matches(it, filter_)) continue;
            if (section) {
                items_.push_back(*section);
                section = nullptr;
            }
            items_.push_back(it);
        }
    }

    Page& Button(std::string label, std::function<void()> fn) {
        Item i;
        i.kind = Item::Button;
        i.label = Tr(label);
        i.onSelect = std::move(fn);
        items_.push_back(std::move(i));
        return *this;
    }
    Page& Toggle(std::string label, bool* v, std::function<void()> changed = nullptr) {
        Item i;
        i.kind = Item::Toggle;
        i.label = Tr(label);
        i.flag = v;
        i.onSelect = std::move(changed);
        items_.push_back(std::move(i));
        return *this;
    }
    Page& Int(std::string label, int* v, int mn, int mx, int step = 1, std::function<void()> changed = nullptr) {
        Item i;
        i.kind = Item::Int;
        i.label = Tr(label);
        i.ival = v;
        i.imin = mn;
        i.imax = mx;
        i.istep = step;
        i.onSelect = std::move(changed);
        items_.push_back(std::move(i));
        return *this;
    }
    Page& Float(std::string label, float* v, float mn, float mx, float step = 0.1f, int precision = 2,
                std::function<void()> changed = nullptr) {
        Item i;
        i.kind = Item::Float;
        i.label = Tr(label);
        i.fval = v;
        i.fmin = mn;
        i.fmax = mx;
        i.fstep = step;
        i.precision = precision;
        i.onSelect = std::move(changed);
        items_.push_back(std::move(i));
        return *this;
    }
    Page& Choice(std::string label, int* index, std::vector<std::string> options,
                 std::function<void()> changed = nullptr) {
        Item i;
        i.kind = Item::Choice;
        i.label = Tr(label);
        i.ival = index;
        for (std::string& o : options) o = Tr(o);
        i.options = std::move(options);
        i.onSelect = std::move(changed);
        items_.push_back(std::move(i));
        return *this;
    }
    Page& Submenu(std::string label, Page& target, std::function<void()> opening = nullptr) {
        Item i;
        i.kind = Item::Submenu;
        i.label = Tr(label);
        i.page = &target;
        i.onSelect = std::move(opening);
        items_.push_back(std::move(i));
        return *this;
    }

private:
    static std::string Lower(std::string s) {
        for (char& c : s)
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        return s;
    }
    // Ranked search, first ported from Palmline (Raxu14 and contributors, GPL-3.0-or-later; core/src/menu.rs), reworked
    // 2026-12-22 (Malu: "car" found "carregar" first): the hits come best first. A whole word beats the start of a word,
    // the name beats its other words (English, the page it is on), a word also finds its synonyms, accents do not matter,
    // and one wrong letter is forgiven when nothing else is found.
public:
    Page& RankedSearch(bool on = true) {
        ranked_ = on;
        return Searchable(on);
    }
    // What the ranked search looks through in place of the page's own rows (which then are what it shows before a letter
    // is typed). Asked for at the first letter: `f` may walk the whole menu.
    Page& Index(std::function<std::vector<Item>()> f) {
        indexFn_ = std::move(f);
        index_.clear();
        return *this;
    }
    std::size_t IndexSize() const { return index_.size(); }
    Page& Words(std::string w) {
        if (!items_.empty()) items_.back().words = Fold(w);
        return *this;
    }
    // Lower case without accents (Latin letters in UTF-8): "Pol\xC3\xADcia" and "policia" are the same word.
    static std::string Fold(const std::string& s) {
        static const char kPlain[] = "aaaaaaaceeeeiiiidnooooo ouuuuytsaaaaaaaceeeeiiiidnooooo ouuuuyty";  // U+00C0..U+00FF
        static_assert(sizeof(kPlain) == 65);
        std::string out;
        out.reserve(s.size());
        for (std::size_t i = 0; i < s.size(); ++i) {
            const unsigned char c = static_cast<unsigned char>(s[i]);
            if (c == 0xC3 && i + 1 < s.size() && (static_cast<unsigned char>(s[i + 1]) & 0xC0) == 0x80)
                out += kPlain[static_cast<unsigned char>(s[++i]) & 0x3F];
            else out += c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : static_cast<char>(c);
        }
        return out;
    }
private:
    static bool WordChar(char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || (static_cast<unsigned char>(c) & 0x80); }
    // How `w` is in `hay` (both folded): 3 a whole word, 2 the start of a word, 1 inside a word, 0 not there.
    static int WordHit(const std::string& hay, const std::string& w) {
        int best = 0;
        for (std::size_t at = hay.find(w); at != std::string::npos && best < 3; at = hay.find(w, at + 1)) {
            const bool starts = at == 0 || !WordChar(hay[at - 1]);
            const bool ends = at + w.size() >= hay.size() || !WordChar(hay[at + w.size()]);
            best = std::max(best, starts ? (ends ? 3 : 2) : 1);
        }
        return best;
    }
    static bool OneWrong(const std::string& hay, const std::string& w) {  // a word of hay starts like w but for one letter
        for (std::size_t at = 0; at < hay.size(); ++at) {
            if (!WordChar(hay[at]) || (at && WordChar(hay[at - 1]))) continue;
            std::size_t i = 0;
            while (i < w.size() && at + i < hay.size() && hay[at + i] == w[i]) ++i;
            auto rest = [&](std::size_t h, std::size_t q) { return hay.compare(h, w.size() - q, w, q, std::string::npos) == 0; };
            if (i == w.size() || at + i > hay.size()) return true;
            if (at + i + 1 <= hay.size() && (rest(at + i + 1, i + 1) || rest(at + i + 1, i))) return true;  // another letter, one missing
            if (rest(at + i, i + 1)) return true;                                                          // one too many
            if (i + 1 < w.size() && at + i + 1 < hay.size() && hay[at + i] == w[i + 1] && hay[at + i + 1] == w[i] && rest(at + i + 2, i + 2))
                return true;  // two swapped
        }
        return false;
    }
    static const std::vector<const char*>* Synonyms(const std::string& w) {
        static const std::vector<std::vector<const char*>> kGroups = {
            {"carro", "car", "cars", "carros", "veiculo", "veiculos", "vehicle", "vehicles"}, {"dinheiro", "money", "grana", "cash"},
            {"policia", "police", "procurado", "wanted", "cop", "cops", "estrelas", "stars"}, {"arma", "armas", "weapon", "weapons", "gun"},
            {"roupa", "roupas", "outfit", "outfits", "skin", "visual"}, {"vida", "saude", "health", "heal", "curar"},
            {"imortal", "imortalidade", "invencivel", "god", "invincible", "deus"}, {"teleporte", "teletransporte", "teleportar", "teleport", "tp", "waypoint"},
            {"voar", "fly", "noclip", "no-clip"}, {"clima", "weather", "chuva"}, {"hora", "horario", "time", "clock"}, {"municao", "ammo", "bala", "balas"},
            {"moto", "motos", "motorcycle", "bike"}, {"tunar", "tunagem", "tuning", "tune", "upgrade", "upgrades", "pecas"},
            {"cor", "cores", "color", "colour", "pintura", "paint"}, {"animacao", "animacoes", "animation", "emote", "emotes"},
            {"criar", "spawn", "gerar"}, {"rastreador", "tracker"}, {"velocidade", "speed", "rapido"}, {"pular", "pulo", "jump"},
            {"missao", "missoes", "mission"}, {"seguranca", "segurancas", "bodyguard", "guarda"}, {"tema", "theme"}, {"som", "sons", "sound", "sounds"},
            {"helicoptero", "helicopter", "heli"}, {"aviao", "avioes", "plane", "planes"}, {"barco", "barcos", "boat", "boats"}};
        for (const auto& g : kGroups)
            for (const char* m : g)
                if (w == m) return &g;
        return nullptr;
    }
    // The row's distance from the query, 0 the closest; -1: not a hit. loose: one wrong letter is forgiven.
    static int Rank(const std::string& label, const std::string& more, const std::string& where, const std::vector<std::string>& words, bool loose) {
        int total = 0;
        for (const std::string& w : words) {
            int best = 1000;
            const int in = WordHit(label, w);
            if (in == 3) best = 10;
            else if (in == 2) best = 25;
            if (in >= 2 && label.compare(0, w.size(), w) == 0) best -= 5;  // the name starts with it
            if (const auto* g = Synonyms(w); g && best > 20)
                for (const char* m : *g) {
                    if (WordHit(label, m) == 3) best = std::min(best, 20);
                    else if (WordHit(more, m) == 3) best = std::min(best, 45);
                    else if (WordHit(where, m) == 3) best = std::min(best, 60);
                }
            if (WordHit(more, w) >= 2) best = std::min(best, 40);
            if (WordHit(where, w) >= 2) best = std::min(best, 55);
            if (w.size() >= 4 && in == 1) best = std::min(best, 70);
            if (loose && w.size() >= 4 && best == 1000 && OneWrong(label + " " + more, w)) best = 90;
            if (best == 1000) return -1;
            total += best;
        }
        return total;
    }
    void RankedFilter() {
        std::vector<std::string> words;
        {
            const std::string q = Fold(filter_);
            for (std::size_t i = 0; i < q.size();) {
                while (i < q.size() && q[i] == ' ') ++i;
                std::size_t j = q.find(' ', i);
                if (j == std::string::npos) j = q.size();
                if (j > i) words.push_back(q.substr(i, j - i));
                i = j;
            }
        }
        if (indexFn_ && index_.empty()) index_ = indexFn_();
        const std::vector<Item>& from = indexFn_ ? index_ : all_;
        std::vector<std::pair<int, const Item*>> hits;
        for (int loose = 0; loose < 2 && hits.empty(); ++loose) {
            std::string section;
            for (const Item& it : from) {
                if (it.kind == Item::Section) { section = Fold(it.label); continue; }
                const std::string label = Fold(it.label);
                const int r = Rank(label, it.words, it.where.empty() ? section : Fold(it.where), words, loose != 0);
                if (r >= 0) hits.emplace_back((r + it.deep) * 100 + static_cast<int>(std::min<std::size_t>(label.size(), 99)), &it);  // ties: the shorter name
            }
        }
        std::stable_sort(hits.begin(), hits.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        // at most five from one page first, so a page with hundreds of like names does not hide the others; then the rest
        constexpr std::size_t kMost = 40;
        std::vector<const Item*> later;
        std::vector<std::pair<const std::string*, int>> from5;
        for (const auto& h : hits) {
            if (items_.size() >= kMost) break;
            auto at = std::find_if(from5.begin(), from5.end(), [&](const auto& w) { return *w.first == h.second->where; });
            if (at == from5.end()) at = from5.insert(from5.end(), {&h.second->where, 0});
            if (!h.second->where.empty() && ++at->second > 5) later.push_back(h.second);
            else items_.push_back(*h.second);
        }
        for (std::size_t i = 0; i < later.size() && items_.size() < kMost; ++i) items_.push_back(*later[i]);
        if (hits.empty()) {
            Button("Nothing found", nullptr);
            Hint("Try another word, or fewer letters.").Dim();
        }
    }
    static bool Matches(const Item& it, const std::string& filter) {
        const std::string hay = Fold(it.label + " " + it.detail) + " " + it.words;
        std::size_t i = 0;
        const std::string f = Fold(filter);
        while (i < f.size()) {
            while (i < f.size() && f[i] == ' ') ++i;
            std::size_t j = f.find(' ', i);
            if (j == std::string::npos) j = f.size();
            if (j > i && hay.find(f.substr(i, j - i)) == std::string::npos) return false;
            i = j;
        }
        return true;
    }
    std::string title_;
    std::vector<Item> items_;
    bool searchable_ = false, filtered_ = false, flat_ = false, ranked_ = false;
    std::string filter_;
    std::function<std::vector<Item>()> indexFn_;  // Index()
    std::vector<Item> index_;
    std::vector<Item> all_;  // every row of a searchable page, once a filter was set
};

// The value an item shows on the right. Toggles show ON/OFF (drawn as a switch by Layout); sliders and
// choices get arrows when `selected`, since only then do Left/Right change them.
inline std::string ValueText(const Item& i, bool selected = false) {
    char buf[64];
    std::string v;
    switch (i.kind) {
    case Item::Toggle: return i.flag && *i.flag ? "ON" : "OFF";
    case Item::Int:
        std::snprintf(buf, sizeof(buf), "%d", i.ival ? *i.ival : 0);
        v = buf;
        break;
    case Item::Float:
        std::snprintf(buf, sizeof(buf), "%.*f", i.precision, i.fval ? static_cast<double>(*i.fval) : 0.0);
        v = buf;
        break;
    case Item::Choice:
        if (!i.ival || i.options.empty()) return "";
        v = i.options[static_cast<std::size_t>(std::clamp(*i.ival, 0, int(i.options.size()) - 1))];
        break;
    case Item::Submenu: return ">";
    case Item::Button: return i.detail;
    default: return "";
    }
    if (i.kind == Item::Choice && i.options.size() > 6) return selected ? v + "   [Enter]" : v;  // a long list: Enter shows all of it
    return selected ? "<  " + v + "  >" : v;
}

// The key names the menu shows in its hints and in the glass style's key bar: English, translated when drawn (Tr).
// The defaults name Enter, Backspace and the arrows; a plugin whose menu runs on other keys sets its own.
struct KeyNames {
    std::string toggle = "Enter  switch on / off";
    std::string change = "Left / Right  change";
    std::string open = "Enter  open      Backspace  back";
    std::string run = "Enter  run";
    std::string rail = "Up / Down  choose      Enter  open";
    std::string barSelect = "A / Enter  Select";
    std::string barBack = "B / Backspace  Back";
    std::string barChange = "\xE2\x97\x80 \xE2\x96\xB6  Change";
};

class Menu {
public:
    explicit Menu(std::string title) {
        pages_.push_back(std::make_unique<Page>(Tr(title)));
        stack_.push_back({pages_.front().get(), 0});
    }
    Page& Root() { return *pages_.front(); }
    Page& AddPage(std::string title) {
        pages_.push_back(std::make_unique<Page>(Tr(title)));
        return *pages_.back();
    }

    bool IsOpen() const { return open_; }
    void SetOpen(bool open) { open_ = open; }
    const Page& Current() const { return *stack_.back().page; }
    int Cursor() const { return stack_.back().cursor; }
    // The picture of the row under the cursor (a car, an outfit...), or "" (2026-12-16: drawn beside the menu).
    std::string SelectedImage() const {
        if (!open_ || stack_.empty()) return {};
        const auto& items = Current().Items();
        const int c = Cursor();
        if (c < 0 || c >= static_cast<int>(items.size())) return {};
        const Item& it = items[static_cast<std::size_t>(c)];
        return it.imageFn ? it.imageFn() : it.image;
    }
    // First row shown. The window moves only as far as needed to keep the cursor in view (and the
    // section heading right above it, when there is one).
    int ScrollTop(const Style& st) const {
        const Frame& f = stack_.back();
        int n = static_cast<int>(f.page->Items().size());
        int vis = std::max(1, st.maxVisible);
        int top = std::clamp(f.top, 0, std::max(0, n - vis));
        int want = f.cursor;
        if (want > 0 && !f.page->Items()[static_cast<std::size_t>(want - 1)].Selectable()) --want;
        if (want < top) top = want;
        if (f.cursor >= top + vis) top = f.cursor - vis + 1;
        f.top = top;
        return top;
    }
    // "k / n" over selectable items: position of the cursor and how many there are.
    std::pair<int, int> Position() const {
        const auto& items = Current().Items();
        int k = 0, n = 0;
        for (int i = 0; i < static_cast<int>(items.size()); ++i) {
            if (!items[static_cast<std::size_t>(i)].Selectable()) continue;
            ++n;
            if (i <= Cursor()) k = n;
        }
        return {n ? k : 0, n};
    }
    // Where the user is: the cursor on each page from the root down. RestorePath re-enters the same submenus
    // in a menu built the same way, so a plugin can rebuild its menu without losing the user's place.
    std::vector<int> Path() const {
        std::vector<int> p;
        for (const Frame& f : stack_) p.push_back(f.cursor);
        return p;
    }
    void RestorePath(const std::vector<int>& p) {
        stack_.resize(1);
        for (std::size_t i = 0; i < p.size(); ++i) {
            Frame& f = stack_.back();
            const auto& items = f.page->Items();
            if (items.empty()) break;
            f.cursor = Settle(*f.page, std::clamp(p[i], 0, static_cast<int>(items.size()) - 1), +1);
            const Item& it = items[static_cast<std::size_t>(f.cursor)];
            if (i + 1 < p.size() && it.kind == Item::Submenu && it.page) stack_.push_back({it.page, 0});
            else break;
        }
    }
    // Page titles from the root to the current page.
    std::string Breadcrumb(const char* sep = "  /  ") const {
        std::string s;
        for (const Frame& f : stack_) s += (s.empty() ? "" : sep) + f.page->Title();
        return s;
    }

    // Opens `p` on top of the current page with an empty search (typing anywhere opens the search of every option).
    void OpenPage(const Page& p) {
        if (!open_ || stack_.back().page == &p) return;
        const_cast<Page&>(p).SetFilter(std::string());
        stack_.push_back({&p, p.Items().empty() ? 0 : Settle(p, 0, +1)});
    }
    // A typed character (letter, digit, space) for a searchable page; ignored elsewhere.
    void Type(char c) {
        if (!open_) return;
        Frame& f = stack_.back();
        auto* p = const_cast<Page*>(f.page);  // pages are owned (non-const) by this menu
        if (!p->IsSearchable()) return;
        if (c == '\b') {  // Backspace while typing: erases the last letter (nothing when there is none)
            if (p->Filter().empty()) return;
            std::string s = p->Filter();
            s.pop_back();
            p->SetFilter(std::move(s));
            f.cursor = Settle(*p, 0, +1);
            f.top = 0;
            return;
        }
        if (p->Filter().size() >= 30) return;
        if (c == ' ' && (p->Filter().empty() || p->Filter().back() == ' ')) return;
        p->SetFilter(p->Filter() + c);
        f.cursor = Settle(*p, 0, +1);
        f.top = 0;
    }
    // True while a searchable page is open: typed keys belong to the menu, not the game.
    bool Searching() const { return open_ && Current().IsSearchable(); }
    // What a page's sub-header shows while letters are typed into its search: "Search: ban_" (empty when nothing is).
    static std::string SearchLine(const Page& p) {
        if (!p.IsSearchable() || p.Filter().empty()) return {};
        return Tr("Search") + ": " + p.Filter() + "_";
    }

    // Dock (the icon rail): the root list is not shown. Opening shows the rail's page; Back from it (or Rail) puts the
    // cursor on the rail, where Up / Down pick a page (its contents shown) and Enter / Right open it.
    void SetDock(bool on) { dock_ = on; }
    // Tabs: TabPrev / TabNext jump between the sections of the page (the dock's tabs).
    void SetTabs(bool on) { tabs_ = on; }
    // The keys named in the hints and the key bar (KeyNames).
    void SetKeyNames(KeyNames k) { keys_ = std::move(k); }
    const KeyNames& Keys() const { return keys_; }
    bool Dock() const { return dock_; }
    bool OnRail() const { return dock_ && open_ && stack_.size() == 1; }
    void Handle(Action a) {
        hovering_ = false;  // the keys lead now: the mouse lights nothing up until it moves
        if (a == Action::Open) {
            open_ = !open_;
            if (open_ && dock_ && stack_.size() == 1) EnterRoot();
            return;
        }
        if (!open_ || a == Action::None) return;
        if (a == Action::Rail) {  // back to the start: the rail, or the main menu
            stack_.resize(1);
            return;
        }
        if (OnRail()) {
            if (a == Action::TabPrev) a = Action::Up;
            if (a == Action::TabNext) a = Action::Down;
            if (a == Action::Right) a = Action::Select;
            if (a == Action::Left) return;
        } else if (a == Action::TabPrev || a == Action::TabNext) {
            if ((dock_ || tabs_) && !Current().IsFlat()) JumpSection(a == Action::TabPrev ? -1 : +1);
            return;
        }
        Frame& f = stack_.back();
        // Back (Numpad 0, B) on a page with a typed search empties the whole search first; the next Back leaves the
        // page. Backspace erases letter by letter (Type '\b').
        if (a == Action::Back && f.page->IsSearchable() && !f.page->Filter().empty()) {
            auto* p = const_cast<Page*>(f.page);
            p->SetFilter(std::string());
            f.cursor = Settle(*p, 0, +1);
            f.top = 0;
            return;
        }
        const auto& items = f.page->Items();
        int n = static_cast<int>(items.size());
        if (a == Action::Back) {
            if (stack_.size() > 1) stack_.pop_back();
            else open_ = false;
            return;
        }
        if (n == 0) return;
        f.cursor = Settle(*f.page, std::clamp(f.cursor, 0, n - 1), +1);
        const Item& it = items[static_cast<std::size_t>(f.cursor)];
        switch (a) {
        case Action::Up: f.cursor = Settle(*f.page, (f.cursor + n - 1) % n, -1); break;
        case Action::Down: f.cursor = Settle(*f.page, (f.cursor + 1) % n, +1); break;
        case Action::Left: Adjust(it, -1); break;
        case Action::Right: Adjust(it, +1); break;
        case Action::Select: Activate(it); break;
        default: break;
        }
    }

    // Style::Look::Vi (ViStyle). Tabs are the root's submenus, shown once inside one of them.
    DrawList LayoutVi(const Style& st) const {
        DrawList out;
        if (!open_) return out;
        const Page& p = Current();
        const auto& items = p.Items();
        const int n = static_cast<int>(items.size());
        const int vis = std::max(1, st.maxVisible);
        const int top = ScrollTop(st);
        const int shown = std::max(0, std::min(vis, n - top));

        auto rect = [&](float x, float y, float w, float h, Color c) -> DrawCmd& {
            DrawCmd d;
            d.kind = DrawCmd::Rect;
            d.x = x; d.y = y; d.w = w; d.h = h; d.color = c;
            out.push_back(std::move(d));
            return out.back();
        };
        auto text = [&](std::string s, float x, float y, float scale, int face, Color c, Align al) {
            DrawCmd d;
            d.kind = DrawCmd::Text;
            d.text = std::move(s);
            d.x = x; d.y = y; d.scale = scale; d.font = face; d.color = c; d.align = al;
            out.push_back(std::move(d));
        };
        auto mid = [&](float y, float h, float scale) { return y + (h - scale * st.textHeight) * 0.5f; };
        auto fade = [](Color c, float k) {
            c.a = static_cast<std::uint8_t>(static_cast<float>(c.a) * k + 0.5f);
            return c;
        };
        auto upper = [](std::string s) {
            for (char& c : s)
                if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
            return s;
        };
        auto width = [&](const std::string& s, float scale, int face) { return TextWidth(s, scale, face, st); };

        // the panel: a vertical gradient, then a soft right edge
        {
            DrawCmd& d = rect(0.0f, 0.0f, st.panelWidth, 1.0f, st.panel);
            d.gradient = true;
            d.vertical = true;
            d.color2 = st.panel2;
        }
        {
            Color m{static_cast<std::uint8_t>((st.panel.r + st.panel2.r) / 2), static_cast<std::uint8_t>((st.panel.g + st.panel2.g) / 2),
                    static_cast<std::uint8_t>((st.panel.b + st.panel2.b) / 2), static_cast<std::uint8_t>((st.panel.a + st.panel2.a) / 2)};
            DrawCmd& d = rect(st.panelWidth, 0.0f, st.panelFade, 1.0f, m);
            d.gradient = true;
            d.color2 = fade(m, 0.0f);
        }

        const float x0 = st.x, w = st.width, rowR = x0 + w, vr = rowR - st.valueInset;
        text(upper(p.Title()), x0, st.y, st.titleScale, st.titleFont, st.title, Align::Left);

        // tabs: the root's submenus, the current one white
        if (stack_.size() > 1) {
            const Page* cur = stack_[1].page;
            std::vector<std::pair<std::string, bool>> tabs;
            for (const Item& it : pages_.front()->Items())
                if (it.kind == Item::Submenu && it.page) tabs.push_back({upper(it.label), it.page == cur});
            std::vector<float> tw;
            int selTab = 0;
            for (std::size_t i = 0; i < tabs.size(); ++i) {
                tw.push_back(width(tabs[i].first, st.tabScale, font::Condensed) + 2 * st.tabPad);
                if (tabs[i].second) selTab = static_cast<int>(i);
            }
            const float right = rowR + st.scrollGap + st.scrollWidth;
            std::size_t first = 0;  // scroll the strip until the current tab fits
            auto endOf = [&](std::size_t from, std::size_t to) {
                float e = x0;
                for (std::size_t i = from; i <= to && i < tw.size(); ++i) e += tw[i] + st.tabGap;
                return e;
            };
            while (first < static_cast<std::size_t>(selTab) && endOf(first, static_cast<std::size_t>(selTab)) > right) ++first;
            float tx = x0;
            for (std::size_t i = first; i < tabs.size() && tx < right; ++i) {
                const bool sel = tabs[i].second, cut = tx + tw[i] > right;
                const float dw = cut ? right - tx : tw[i];
                {
                    DrawCmd& b = rect(tx, st.tabY, dw, st.tabHeight, sel ? st.tabSelected : st.tabFill);
                    b.skew = st.tabSkew;
                }
                if (!sel) {
                    DrawCmd& o = rect(tx, st.tabY, dw, st.tabHeight, st.tabEdge);
                    o.skew = st.tabSkew;
                    o.thickness = 0.0012f;
                }
                std::string label = cut ? FitText(tabs[i].first, dw - 2 * st.tabPad, st.tabScale, font::Condensed, st) : tabs[i].first;
                text(label, tx + st.tabPad + st.tabSkew * 0.5f, mid(st.tabY, st.tabHeight, st.tabScale), st.tabScale, font::Condensed,
                     sel ? st.textSelected : st.text, Align::Left);
                tx += tw[i] + st.tabGap;
            }
        }

        // the search field of a searchable page, between the tabs and the rows
        if (p.IsSearchable()) {
            const float bh = 0.040f, by = st.y + st.headerHeight - bh - 0.022f, bw = w * 0.55f;
            rect(x0, by, bw, bh, Color{0, 0, 0, 45}).radius = bh * 0.25f;
            {
                DrawCmd& o = rect(x0, by, bw, bh, Color{255, 255, 255, 90});
                o.radius = bh * 0.25f;
                o.thickness = 0.0011f;
            }
            const float ss = st.itemScale * 0.85f;
            text(Tr("SEARCH"), x0 + st.padX, mid(by, bh, ss), ss, font::Condensed, st.textDim, Align::Left);
            const float tx = x0 + st.padX * 2.0f + width(Tr("SEARCH"), ss, font::Condensed);
            if (p.Filter().empty())
                text(Tr("Type a name or a make"), tx, mid(by, bh, ss), ss, st.font, st.textDim, Align::Left);
            else
                text(FitText(p.Filter() + "_", x0 + bw - st.padX - tx, ss, st.font, st), tx, mid(by, bh, ss), ss, st.font, st.text,
                     Align::Left);
        }

        // rows
        const float listTop = st.y + st.headerHeight, pitch = st.itemHeight;
        if (n == 0 && p.IsSearchable())
            text(Tr("No match"), x0 + st.padX, mid(listTop, pitch, st.itemScale), st.itemScale, st.font, st.textDim, Align::Left);
        const float lineW = w * 0.94f;
        if (shown > 0) rect(x0, listTop - st.separatorHeight, lineW, st.separatorHeight, st.separator);
        for (int row = 0; row < shown; ++row) {
            const int idx = top + row;
            const Item& it = items[static_cast<std::size_t>(idx)];
            const float ry = listTop + static_cast<float>(row) * pitch;
            // rows at a scrolled edge fade, as the game's list does
            float k = 1.0f;
            if ((row == 0 && top > 0) || (row == shown - 1 && top + shown < n)) k = 0.55f;
            if (it.kind == Item::Section) {
                text(upper(it.label), x0, mid(ry, pitch, st.sectionScale) + pitch * 0.12f, st.sectionScale, font::Condensed,
                     fade(st.sectionText, k), Align::Left);
                continue;
            }
            const bool sel = idx == Cursor();
            if (sel) k = 1.0f;  // the selected row never fades
            if (sel) {
                rect(x0, ry, w * 0.5f, pitch, st.highlight);
                {
                    DrawCmd& g = rect(x0 + w * 0.5f, ry, w * 0.5f, pitch, st.highlight);
                    g.gradient = true;
                    g.color2 = st.highlight2;
                }
                {
                    DrawCmd& e = rect(x0, ry, w, pitch, st.highlightEdge);
                    e.thickness = 0.0009f;
                }
            } else {
                rect(x0, ry + pitch - st.separatorHeight, lineW, st.separatorHeight, fade(st.separator, k));
            }
            const Color tc = fade(sel ? st.textSelected : (it.dim ? st.textDim : st.text), k);
            const Color dimc = fade(sel ? Color{110, 100, 115, 255} : st.textDim, k);
            const float ty = mid(ry, pitch, st.itemScale), cy = ry + pitch * 0.5f;

            float right = vr;
            switch (it.kind) {
            case Item::Toggle: {
                const bool on = it.flag && *it.flag;
                const float sw = st.switchW, sh = st.switchH, sx = vr - sw, sy = cy - sh * 0.5f;
                const float kh = sh * 0.74f, kw = kh / st.aspect, kpad = (sh - kh) * 0.5f;
                if (on) {
                    rect(sx, sy, sw, sh, fade(st.accent, k)).radius = sh * 0.5f;
                } else {
                    rect(sx, sy, sw, sh, fade(sel ? Color{0, 0, 0, 18} : Color{255, 255, 255, 38}, k)).radius = sh * 0.5f;
                    DrawCmd& o = rect(sx, sy, sw, sh, fade(sel ? Color{60, 50, 66, 255} : Color{242, 242, 242, 220}, k));
                    o.radius = sh * 0.5f;
                    o.thickness = 0.0016f;
                }
                const float kx = on ? sx + sw - kw - kpad / st.aspect : sx + kpad / st.aspect;
                rect(kx, sy + kpad, kw, kh, fade(st.knob, k)).radius = kh * 0.5f;
                if (!on && sel) {
                    DrawCmd& ko = rect(kx, sy + kpad, kw, kh, Color{60, 50, 66, 255});
                    ko.radius = kh * 0.5f;
                    ko.thickness = 0.0012f;
                }
                const std::string word = on ? "On" : "Off";
                text(word, sx - st.switchGap, ty, st.itemScale, st.font, tc, Align::Right);
                right = sx - st.switchGap - width(word, st.itemScale, st.font);
                break;
            }
            case Item::Int:
            case Item::Float: {
                const bool isInt = it.kind == Item::Int;
                const float v = isInt ? (it.ival ? static_cast<float>(*it.ival) : 0.0f) : (it.fval ? *it.fval : 0.0f);
                const float lo = isInt ? static_cast<float>(it.imin) : it.fmin, hi = isInt ? static_cast<float>(it.imax) : it.fmax;
                const float f = hi > lo ? std::clamp((v - lo) / (hi - lo), 0.0f, 1.0f) : 0.0f;
                const float bx = vr - st.numberW - st.sliderW, by = cy - st.sliderH * 0.5f;
                rect(bx, by, st.sliderW, st.sliderH, fade(sel ? Color{0, 0, 0, 30} : Color{255, 255, 255, 60}, k));
                if (f > 0.0f) rect(bx, by, st.sliderW * f, st.sliderH, fade(st.accent, k));
                {
                    DrawCmd& o = rect(bx, by, st.sliderW, st.sliderH, fade(Color{60, 35, 66, 200}, k));
                    o.thickness = 0.0009f;
                }
                const float hw = 0.0018f, hh = st.sliderH * 1.45f;
                rect(bx + st.sliderW * f - hw * 0.5f, cy - hh * 0.5f, hw, hh, fade(st.toggleOnSelected, k));
                std::string num = ValueText(it, false);
                text(num, vr - st.numberW * 0.25f, ty, st.itemScale, st.font, tc, Align::Right);
                right = bx - st.padX;
                break;
            }
            case Item::Choice: {
                text(">", vr, ty, st.itemScale, st.font, tc, Align::Right);
                text("<", vr - st.arrowGap, ty, st.itemScale, st.font, tc, Align::Right);
                const int cnt = static_cast<int>(it.options.size());
                const int at = it.ival && cnt ? std::clamp(*it.ival, 0, cnt - 1) : 0;
                float cx = vr - st.countGap;
                const std::string total = std::to_string(cnt), here = std::to_string(cnt ? at + 1 : 0);
                text(total, cx, ty, st.itemScale, st.font, tc, Align::Right);
                cx -= width(total, st.itemScale, st.font) + st.padX * 0.6f;
                text("/", cx, ty, st.itemScale, st.font, dimc, Align::Right);
                cx -= width("/", st.itemScale, st.font) + st.padX * 0.6f;
                text(here, cx, ty, st.itemScale, st.font, tc, Align::Right);
                cx -= width(here, st.itemScale, st.font) + st.padX * 1.4f;
                std::string v = cnt ? it.options[static_cast<std::size_t>(at)] : std::string();
                v = FitText(v, w * 0.32f, st.itemScale, st.font, st);
                text(v, cx, ty, st.itemScale, st.font, tc, Align::Right);
                right = cx - width(v, st.itemScale, st.font) - st.padX;
                break;
            }
            case Item::Submenu:
                text(">", vr, ty, st.itemScale, st.font, tc, Align::Right);
                right = vr - width(">", st.itemScale, st.font) - st.padX;
                break;
            case Item::Button:
                if (!it.detail.empty()) {
                    const std::string d = FitText(it.detail, w * 0.3f, st.itemScale, st.font, st);
                    text(d, vr, ty, st.itemScale, st.font, dimc, Align::Right);
                    right = vr - width(d, st.itemScale, st.font) - st.padX;
                }
                break;
            default: break;
            }
            if (const std::string badge = it.Badge(); !badge.empty() && it.tagIcon) {  // a symbol, no pill
                const float tws = width(badge, st.itemScale, font::Condensed);
                text(badge, right - tws, ty, st.itemScale, font::Condensed, fade(st.accent, k), Align::Left);
                right -= tws + st.padX * 0.6f;
            } else if (!badge.empty()) {  // a small rounded badge before the value
                const float tws = width(badge, st.tagScale, font::Condensed), padx = 0.004f, th = pitch * 0.42f;
                const float bx = right - tws - 2 * padx;
                rect(bx, cy - th * 0.5f, tws + 2 * padx, th, fade(sel ? Color{30, 24, 34, 40} : Color{255, 255, 255, 40}, k)).radius = th * 0.3f;
                text(badge, bx + padx, mid(cy - th * 0.5f, th, st.tagScale), st.tagScale, font::Condensed, tc, Align::Left);
                right = bx - st.padX * 0.6f;
            }
            const float labelX = x0 + st.padX + PushIcon(out, it, x0 + st.padX, cy, pitch, st, tc);
            text(FitText(it.label, right - labelX, st.itemScale, st.font, st), labelX, ty, st.itemScale, st.font, tc, Align::Left);
        }

        // scroll bar right of the rows
        if (n > vis && shown > 0) {
            const float trackH = static_cast<float>(shown) * pitch, sx = rowR + st.scrollGap;
            rect(sx, listTop, st.scrollWidth, trackH, Color{255, 255, 255, 30}).radius = st.scrollWidth;
            const float thumbH = std::max(trackH * static_cast<float>(vis) / static_cast<float>(n), pitch * 0.6f);
            const float thumbY = listTop + (trackH - thumbH) * static_cast<float>(top) / static_cast<float>(std::max(1, n - vis));
            rect(sx, thumbY, st.scrollWidth, thumbH, Color{255, 255, 255, 110}).radius = st.scrollWidth;
        }

        // "k / n" under the list, then what the selected row does
        auto [k, total] = Position();
        const float cyTop = listTop + static_cast<float>(vis) * pitch + st.counterGap;
        const float cs = st.counterScale;
        float cx = x0;
        const std::string ks = std::to_string(k), ns = std::to_string(total);
        text(ks, cx, cyTop, cs, font::Condensed, st.title, Align::Left);
        cx += width(ks, cs, font::Condensed) + st.padX;
        text("/", cx, cyTop, cs, font::Condensed, st.textDim, Align::Left);
        cx += width("/", cs, font::Condensed) + st.padX;
        text(ns, cx, cyTop, cs, font::Condensed, st.textDim, Align::Left);
        cx += width(ns, cs, font::Condensed) + st.padX * 3.0f;
        if (Cursor() >= 0 && Cursor() < n && !items[static_cast<std::size_t>(Cursor())].hint.empty())
            text(FitText(items[static_cast<std::size_t>(Cursor())].hint, rowR - cx, st.hintScale, st.font, st), cx,
                 cyTop + (cs - st.hintScale) * st.textHeight * 0.5f, st.hintScale, st.font, st.hint, Align::Left);
        return out;
    }

    // Settings > Window with the mouse: the main pages in a sidebar, the open page's options in cards or, where the rows
    // carry pictures (cars, weapons, clothes), in a gallery of tiles. 2026-12-22 (Malu): it wears the list menu's themes
    // (banner scene, panel, icons, pill, mark), and every control has its own place to click: < and > beside a value, a
    // track to drag, the search box, back and close. SidebarFrom gives a theme's Style the window's measures.
    // Hit kinds: 0 a main page, 1 a row or tile, 2 a page number, 3 / 4 one step down / up, 5 a value's track, 6 the
    // search box, 7 back, 8 close.
    struct Hit { float x, y, w, h; int kind, index; };

public:
    // The mouse is over something of the window that a click works on (the pointer shows it).
    bool Clickable(float x, float y) const {
        for (const Hit& h : hits_)
            if (x >= h.x && x < h.x + h.w && y >= h.y && y < h.y + h.h) return true;
        return false;
    }

private:
    mutable std::vector<Hit> hits_;
    mutable std::vector<int> pageFirst_;  // the first row of each page of cards or tiles
    mutable int pageNow_ = 0;
    mutable float selX_ = 0, selY_ = 0;  // where the selected row is, for what bursts out of it
    float lastPx_ = -1, lastPy_ = -1, dragX_ = 0, dragW_ = 1, dragValue_ = 0;
    bool lastLeft_ = false, lastRight_ = false, hovering_ = false;
    int hoverKind_ = -1, hoverIndex_ = -1, dragIndex_ = -1, holdKind_ = -1, holdIndex_ = -1;
    const Page* dragPage_ = nullptr;
    std::uint32_t holdSince_ = 0, holdLast_ = 0;

    static bool Slides(const Item& it) {
        return (it.kind == Item::Int && it.ival && it.imax > it.imin) || (it.kind == Item::Float && it.fval && it.fmax > it.fmin);
    }
    static float SlideAt(const Item& it) {  // where the value is on its track, 0..1
        const float v = it.kind == Item::Int ? static_cast<float>(*it.ival - it.imin) / static_cast<float>(it.imax - it.imin)
                                             : (*it.fval - it.fmin) / (it.fmax - it.fmin);
        return std::clamp(v, 0.0f, 1.0f);
    }
    // The value at `f` (0..1) of the track, on one of its steps.
    static float SlideValue(const Item& it, float f) {
        const float lo = it.kind == Item::Int ? static_cast<float>(it.imin) : it.fmin, hi = it.kind == Item::Int ? static_cast<float>(it.imax) : it.fmax;
        const float step = it.kind == Item::Int ? static_cast<float>(std::max(1, it.istep)) : it.fstep > 0 ? it.fstep : (hi - lo) / 100.0f;
        return std::clamp(lo + std::round((std::clamp(f, 0.0f, 1.0f) * (hi - lo)) / step) * step, lo, hi);
    }
    // The page beside the sidebar: the open one, or on the main menu the one under the sidebar's cursor.
    const Page& Shown() const {
        if (stack_.size() == 1) {
            const auto& roots = stack_.front().page->Items();
            const int rc = stack_.front().cursor;
            if (rc >= 0 && rc < static_cast<int>(roots.size()) && roots[static_cast<std::size_t>(rc)].page) return *roots[static_cast<std::size_t>(rc)].page;
        }
        return *stack_.back().page;
    }
    static bool Gallery(const Page& p) {
        int pictured = 0, rows = 0;
        for (const Item& it : p.Items())
            if (it.Selectable()) { ++rows; pictured += it.image.empty() ? 0 : 1; }
        return rows > 0 && pictured * 2 >= rows;
    }

    DrawList LayoutSidebar(const Style& st) const {
        DrawList out;
        hits_.clear();
        pageFirst_.clear();
        pageNow_ = 0;
        if (!open_ || stack_.empty()) return out;
        const float z = st.itemHeight > 0 ? st.itemHeight / 0.031f : 1.0f, ax = 1.0f / st.aspect, r = st.rounding, pad = st.padX;
        const bool light = st.text.r < 128;  // dark text: a light panel
        auto alpha = [](Color c, int a) { c.a = static_cast<std::uint8_t>(std::clamp(a, 0, 255)); return c; };
        const Color card = light ? Color{255, 255, 255, 120} : Color{255, 255, 255, 13}, line = alpha(st.text, light ? 30 : 20),
                    faint = alpha(st.text, light ? 22 : 26), head = st.headText.a ? st.headText : st.sunset3,
                    key = st.countText.a ? st.countText : st.ocean;
        auto box = [&](float x, float y, float w, float h, Color a, Color b = {}, std::uint32_t mode = rect::Solid, float rounding = 0) {
            DrawCmd d;
            d.kind = DrawCmd::Rect;
            d.x = x; d.y = y; d.w = w; d.h = h; d.color = a; d.color2 = b;
            const std::uint32_t fill = mode & 0xFu;
            d.gradient = fill == rect::Vertical || fill == rect::Horizontal || (fill == rect::Outline && b != Color{});
            d.vertical = fill != rect::Horizontal;
            d.thickness = fill == rect::Outline ? 0.0011f : 0.0f;
            d.radius = rounding;
            d.corners = mode & 0xF0u;
            out.push_back(std::move(d));
        };
        auto text = [&](std::string s, float x, float y, float scale, int face, Color c, Align al) {
            DrawCmd d;
            d.kind = DrawCmd::Text;
            d.text = std::move(s);
            d.x = x; d.y = y; d.scale = scale; d.font = face; d.color = c; d.align = al;
            out.push_back(std::move(d));
        };
        auto picture = [&](const std::string& rel, float x, float y, float w, float h, Color c, int fit = 0, float rounding = 0) {
            DrawCmd d;
            d.kind = DrawCmd::Image;
            d.text = rel;
            d.x = x; d.y = y; d.w = w; d.h = h; d.color = c; d.fit = fit; d.radius = rounding;
            out.push_back(std::move(d));
        };
        auto mid = [&](float y, float h, float scale) { return y + (h - scale * st.textHeight) * 0.5f; };
        auto hovered = [&](int kind, int index) { return hovering_ && hoverKind_ == kind && hoverIndex_ == index; };
        // the theme's selected pill: its glow, its own picture (Yoru's brush stroke) or gradient, the light crossing it
        auto pill = [&](float x, float y, float w, float h, bool shine, float round = -1.0f) {
            const float pr = round >= 0 ? round : h * 0.5f;
            box(x - 0.002f * ax * 2, y - 0.002f, w + 0.004f * ax * 2, h + 0.004f, st.glow, {}, rect::Solid, pr + 0.002f);
            if (!st.pillImage.empty() && round < 0) {
                picture(st.pillImage, x - w * 0.012f, y - h * 0.08f, w * 1.024f, h * 1.16f, st.pillLeft);
            } else {
                box(x, y, w, h, st.pillLeft, st.pillRight, rect::Horizontal, pr);
                box(x, y, w, h * 0.5f, Color{255, 255, 255, 50}, Color{255, 255, 255, 0}, rect::Vertical | rect::Top, pr);
            }
            if (shine && st.shine >= 0.0f && st.shine <= 1.0f) {
                const float lw = w * 0.16f, in = pr * ax, lx = x + in + (w - 2 * in - 2 * lw) * st.shine;
                const auto a = static_cast<std::uint8_t>(95.0f * std::min(1.0f, std::min(st.shine, 1.0f - st.shine) * 5.0f));
                box(lx, y, lw, h, Color{255, 255, 255, 0}, Color{255, 255, 255, a}, rect::Horizontal);
                box(lx + lw, y, lw, h, Color{255, 255, 255, a}, Color{255, 255, 255, 0}, rect::Horizontal);
            }
        };
        auto mark = [&](float x, float cy, float h) {  // the theme's mark on the selected row's edge
            selX_ = x, selY_ = cy;
            if (st.markImage.empty()) return;
            const float mh = h * st.markSize, mw = mh * ax;
            picture(st.markImage, x - mw * 0.62f, cy - mh * 0.5f, mw, mh, st.markColor);
        };

        // ---- the window
        const float wx = st.x, wy = st.y, ww = st.width, wh = st.sideHeight, bh = st.headerHeight, sw = 0.122f * z, fh = st.footerHeight;
        const float bodyTop = wy + bh + st.accentHeight, bottom = wy + wh, fy = bottom - fh;
        for (int i = 3; i >= 1; --i) {
            const float e = 0.0045f * static_cast<float>(i);
            box(wx - e * ax, wy - e + 0.006f, ww + 2 * e * ax, wh + 2 * e, alpha(st.shadow, st.shadow.a / (i + 1)), {}, rect::Solid, r + e);
        }
        box(wx, wy, ww, wh, st.glassTop, st.glassBottom, rect::Vertical, r);
        if (!st.panelImage.empty()) picture(st.panelImage, wx, wy, ww, wh, Color{255, 255, 255, 255}, 0, r);
        for (const DrawCmd& d : st.panelArt)
            if (d.y >= bodyTop && d.y + d.h <= bottom && d.x >= wx && d.x + d.w <= wx + ww) out.push_back(d);
        box(wx, bodyTop, sw, bottom - bodyTop, light ? Color{255, 255, 255, 80} : Color{0, 0, 0, 56}, light ? Color{255, 255, 255, 40} : Color{0, 0, 0, 84},
            rect::Vertical | rect::BottomLeft, r);
        box(wx + sw, bodyTop, 0.0008f, bottom - bodyTop, line);

        // ---- the banner: the theme's scene behind the name, and the close button
        box(wx, wy, ww * 0.5f + 0.0008f, bh, st.sunset1, st.sunset2, rect::Horizontal | rect::TopLeft, r);
        box(wx + ww * 0.5f, wy, ww * 0.5f, bh, st.sunset2, st.sunset3, rect::Horizontal | rect::TopRight, r);
        box(wx, wy, ww, bh * 0.55f, Color{255, 255, 255, 70}, Color{255, 255, 255, 0}, rect::Vertical | rect::Top, r);
        box(wx, wy + bh * 0.55f, ww, bh * 0.45f, Color{0, 0, 0, 0}, Color{0, 0, 0, 55}, rect::Vertical);
        const int nt = std::max(1, st.bannerTiles);
        for (int i = 0; i < nt && !st.bannerImage.empty(); ++i)
            picture(st.bannerImage + "_" + std::to_string(i), wx + ww * static_cast<float>(i) / static_cast<float>(nt), wy, ww / static_cast<float>(nt) + (i + 1 < nt ? 0.0004f : 0.0f), bh,  // no seam
                    Color{255, 255, 255, 255});
        for (const DrawCmd& d : st.bannerArt)
            if (d.y >= wy && d.y + d.h <= wy + bh && d.x >= wx && d.x + d.w <= wx + ww) out.push_back(d);
        {
            const float nameH = st.titleScale * st.textHeight, tagH = st.bannerTag.empty() ? 0.0f : st.tagLineScale * st.textHeight;
            const float ny = wy + (bh - nameH - tagH * 1.1f) * 0.5f, cx = wx + ww * 0.5f;
            text(st.bannerName, cx + 0.0012f, ny + 0.0016f, st.titleScale, st.titleFont, st.titleShadow, Align::Center);
            text(st.bannerName, cx, ny, st.titleScale, st.titleFont, st.title, Align::Center);
            if (tagH > 0) text(st.bannerTag, cx, ny + nameH + tagH * 0.1f, st.tagLineScale, st.boldFont, Color{255, 255, 255, 215}, Align::Center);
            const float ch = 0.028f * z, cw = ch * ax, x = wx + ww - pad - cw, y = wy + (bh - ch) * 0.5f, cs = 0.30f * z;
            box(x, y, cw, ch, hovered(8, 0) ? Color{214, 40, 62, 235} : Color{0, 0, 0, 90}, {}, rect::Solid, ch * 0.5f);
            box(x, y, cw, ch, Color{255, 255, 255, 130}, Color{255, 255, 255, 50}, rect::Outline, ch * 0.5f);
            text("\xC3\x97", x + cw * 0.5f, mid(y, ch, cs) - ch * 0.03f, cs, st.boldFont, Color{255, 255, 255, 255}, Align::Center);
            hits_.push_back({x - 0.003f, y - 0.005f, cw + 0.006f, ch + 0.010f, 8, 0});
        }
        box(wx, wy + bh, ww, st.accentHeight, st.ocean, st.ocean2, rect::Horizontal);

        // ---- the sidebar: every main page, a thin line between the kinds of pages
        const bool onRoot = stack_.size() == 1;
        const Page& root = *stack_.front().page;
        const int rootCur = stack_.front().cursor;
        const auto& roots = root.Items();
        auto splits = [](const std::string& label) {
            for (const char* s : {"Player", "Vehicles", "World", "Settings"})
                if (label == Tr(s)) return true;
            return false;
        };
        {
            int count = 0, gaps = 0;
            for (const Item& it : roots)
                if (it.Selectable()) { ++count; gaps += splits(it.label) ? 1 : 0; }
            const float gap = 0.007f * z, y0 = bodyTop + 0.007f * z, room = fy - y0 - 0.004f * z;
            const float rh = std::min(0.036f * z, (room - gap * static_cast<float>(gaps)) / static_cast<float>(std::max(1, count)));
            float y = y0;
            for (int i = 0; i < static_cast<int>(roots.size()); ++i) {
                const Item& it = roots[static_cast<std::size_t>(i)];
                if (!it.Selectable()) continue;
                if (splits(it.label)) {
                    box(wx + pad, y + gap * 0.5f, sw - 2 * pad, 0.0009f, line);
                    y += gap;
                }
                const bool lit = i == rootCur;
                const float px = wx + pad * 0.5f, pw = sw - pad, ph = rh * 0.86f, py = y + (rh - ph) * 0.5f, s = st.itemScale;
                if (lit && onRoot) {
                    pill(px, py, pw, ph, true);
                } else if (lit) {  // inside a page: which one it is, quieter than the selected row
                    box(px, py, pw, ph, alpha(key, 40), {}, rect::Solid, ph * 0.5f);
                    box(px, py, pw, ph, alpha(key, 150), alpha(key, 60), rect::Outline, ph * 0.5f);
                } else if (hovered(0, i)) {
                    box(px, py, pw, ph, faint, {}, rect::Solid, ph * 0.5f);
                }
                if (lit && onRoot) mark(px, y + rh * 0.5f, rh);
                const Color c = lit && onRoot ? st.textSelected : st.text;
                float lx = px + pad;
                lx += PushIcon(out, it, lx, y + rh * 0.5f, rh, st, c);
                text(FitText(it.label, px + pw - pad * 0.6f - lx, s, lit ? st.boldFont : st.font, st), lx, mid(y, rh, s), s, lit ? st.boldFont : st.font, c, Align::Left);
                hits_.push_back({px, y, pw, rh, 0, i});
                y += rh;
            }
        }

        // ---- over the content: back, the page's name, and the search box
        const Page& p = Shown();
        const auto& items = p.Items();
        const int n = static_cast<int>(items.size()), cur = onRoot ? -1 : stack_.back().cursor;
        const float cx0 = wx + sw + pad * 1.2f, cx1 = wx + ww - pad * 1.2f, hy = bodyTop + 0.009f * z, hh = 0.030f * z;
        const float sbW = (cx1 - cx0) * 0.40f, sbX = cx1 - sbW;
        {
            float tx = cx0;
            if (!onRoot) {
                const float bw = hh * ax * 1.25f;
                if (hovered(7, 0)) pill(tx, hy, bw, hh, false, hh * 0.5f);
                else box(tx, hy, bw, hh, faint, {}, rect::Solid, hh * 0.5f);
                const float s = st.itemScale * 1.25f;
                text("\xE2\x80\xB9", tx + bw * 0.5f, mid(hy, hh, s) - hh * 0.05f, s, st.boldFont, hovered(7, 0) ? st.textSelected : st.text, Align::Center);
                hits_.push_back({tx - 0.002f, hy - 0.004f, bw + 0.004f, hh + 0.008f, 7, 0});
                tx += bw + pad * 0.8f;
            }
            int total = 0;
            for (const Item& it : items) total += it.Selectable() ? 1 : 0;
            const std::string count = std::to_string(onRoot ? total : Position().first) + (onRoot ? "" : " / " + std::to_string(total));
            const float s = st.itemScale * 1.18f, cs = st.subScale, cw = TextWidth(count, cs, st.boldFont, st);
            std::string where = p.Title();
            if (stack_.size() > 2) where = stack_[stack_.size() - 2].page->Title() + "  \xE2\x80\xBA  " + where;
            const float room = sbX - pad * 1.5f - cw - tx;
            if (TextWidth(where, s, st.boldFont, st) > room) where = p.Title();
            where = FitText(where, room, s, st.boldFont, st);
            text(where, tx, mid(hy, hh, s), s, st.boldFont, st.text, Align::Left);
            text(count, tx + TextWidth(where, s, st.boldFont, st) + pad * 0.7f, mid(hy, hh, cs) + hh * 0.04f, cs, st.boldFont, key, Align::Left);

            const bool on = p.IsSearchable() && !onRoot;
            box(sbX, hy, sbW, hh, light ? Color{255, 255, 255, 150} : alpha(st.text, hovered(6, 0) ? 30 : 16), {}, rect::Solid, hh * 0.5f);
            box(sbX, hy, sbW, hh, alpha(key, on || hovered(6, 0) ? 230 : 120), alpha(key, on || hovered(6, 0) ? 140 : 60), rect::Outline, hh * 0.5f);
            float ix = sbX + hh * 0.42f * ax;
            if (!st.searchIcon.empty()) {
                const float ih = hh * 0.58f;
                picture(st.searchIcon, ix, hy + (hh - ih) * 0.5f, ih * ax, ih, key);
                ix += ih * ax + pad * 0.4f;
            }
            const float ss = st.subScale, sroom = sbX + sbW - ix - pad * 0.6f;
            const bool typed = !p.Filter().empty() && !onRoot;
            text(FitText(typed ? p.Filter() : Tr("Type what you are looking for"), sroom, ss, st.boldFont, st), ix, mid(hy, hh, ss), ss, st.boldFont,
                 typed ? st.text : alpha(st.text, 130), Align::Left);
            const float car = typed ? ix + TextWidth(p.Filter(), ss, st.boldFont, st) + 0.001f : ix - 0.0012f;
            if (on && st.caret && car < sbX + sbW - 0.004f) box(car, hy + hh * 0.22f, 0.0009f, hh * 0.56f, key);
            hits_.push_back({sbX, hy, sbW, hh, 6, 0});
        }

        // ---- the options, on pages: what does not fit goes on page 2, 3...
        const float areaTop = hy + hh + 0.010f * z, fullBottom = fy - 0.006f * z, tabH = 0.030f * z, itemScale = st.itemScale;
        float areaBottom = fullBottom;
        int pageCount = 1, pageNow = 0;
        if (n == 0)
            text(Tr("Nothing here yet"), cx0, mid(areaTop, 0.03f, itemScale), itemScale, st.font, st.textDim, Align::Left);
        if (Gallery(p)) {
            bool people = false;
            for (const Item& it : items)
                if (it.image.rfind("outfits/", 0) == 0) { people = true; break; }
            const int cols = 5;
            const float gap = 0.0065f * z, tw = (cx1 - cx0 - gap * static_cast<float>(cols - 1)) / static_cast<float>(cols), in = 0.0028f * z;
            const float picH = (tw - 2 * in) * st.aspect * (people ? 1.05f : 0.56f), nameH = 0.023f * z, th = picH + nameH + in * st.aspect, vgap = gap * st.aspect * 0.75f;
            struct Row { std::string head; std::vector<int> tiles; };
            std::vector<Row> lines;
            {
                std::string title;
                bool open = false;
                for (int i = 0; i < n; ++i) {
                    const Item& it = items[static_cast<std::size_t>(i)];
                    if (it.kind == Item::Section) { title = it.label; open = false; continue; }
                    if (!title.empty() && !open) { lines.push_back({title, {}}); title.clear(); }
                    if (!open || lines.back().tiles.size() >= static_cast<std::size_t>(cols)) lines.push_back({"", {}});
                    open = true;
                    lines.back().tiles.push_back(i);
                }
            }
            const float headH = 0.026f * z;
            auto lineH = [&](const Row& l) { return l.tiles.empty() ? headH : th + vgap; };
            const int nl = static_cast<int>(lines.size());
            int curLine = 0;
            for (int l = 0; l < nl; ++l)
                for (int t : lines[static_cast<std::size_t>(l)].tiles)
                    if (t == cur) curLine = l;
            auto split = [&](float area) {  // the first line of each page; a heading never ends a page
                std::vector<int> starts{0};
                float h = 0;
                for (int l = 0; l < nl; ++l) {
                    const float lh = lineH(lines[static_cast<std::size_t>(l)]);
                    if (h > 0 && h + lh > area + vgap + 0.001f) {
                        int first = l;
                        if (first - 1 > starts.back() && lines[static_cast<std::size_t>(first - 1)].tiles.empty()) --first;
                        starts.push_back(first);
                        h = 0;
                        for (int j = first; j < l; ++j) h += lineH(lines[static_cast<std::size_t>(j)]);
                    }
                    h += lh;
                }
                return starts;
            };
            std::vector<int> starts = split(areaBottom - areaTop);
            if (starts.size() > 1) { areaBottom = fullBottom - tabH; starts = split(areaBottom - areaTop); }
            pageCount = static_cast<int>(starts.size());
            for (int i = 0; i < pageCount; ++i) {
                if (starts[static_cast<std::size_t>(i)] <= curLine) pageNow = i;
                int first = -1;
                for (int l = starts[static_cast<std::size_t>(i)]; l < nl && first < 0; ++l)
                    if (!lines[static_cast<std::size_t>(l)].tiles.empty()) first = lines[static_cast<std::size_t>(l)].tiles.front();
                pageFirst_.push_back(first);
            }
            const int from = starts[static_cast<std::size_t>(pageNow)], to = pageNow + 1 < pageCount ? starts[static_cast<std::size_t>(pageNow + 1)] : nl;
            float y = areaTop;
            for (int l = from; l < to; ++l) {
                const Row& row = lines[static_cast<std::size_t>(l)];
                if (row.tiles.empty()) {
                    text(FitText(row.head, cx1 - cx0, st.subScale, st.boldFont, st), cx0, mid(y, headH, st.subScale), st.subScale, st.boldFont, head, Align::Left);
                    y += headH;
                    continue;
                }
                for (std::size_t c = 0; c < row.tiles.size(); ++c) {
                    const int idx = row.tiles[c];
                    const Item& it = items[static_cast<std::size_t>(idx)];
                    const float x = cx0 + static_cast<float>(c) * (tw + gap), tr = 0.009f * z;
                    const bool sel = idx == cur, hov = hovered(1, idx);
                    if (sel) pill(x, y, tw, th, true, tr);
                    else {
                        box(x, y, tw, th, card, {}, rect::Solid, tr);
                        if (hov) box(x, y, tw, th, key, alpha(key, 120), rect::Outline, tr);
                    }
                    const float py = y + in * st.aspect * 0.9f, ph = picH - in * st.aspect * 0.4f;
                    box(x + in, py, tw - 2 * in, ph, light ? Color{255, 255, 255, 130} : Color{0, 0, 0, 80}, {}, rect::Solid, tr * 0.7f);
                    if (!it.image.empty()) picture(it.image, x + in, py, tw - 2 * in, ph, Color{255, 255, 255, 255}, people ? 2 : 1, tr * 0.7f);
                    else if (!it.icon.empty()) {
                        const float ih = ph * 0.42f;
                        picture(it.icon, x + (tw - ih * ax) * 0.5f, py + (ph - ih) * 0.5f, ih * ax, ih, sel ? st.textSelected : st.textDim, 1);
                    }
                    const float ns = itemScale * 0.86f;
                    text(FitText(it.label, tw - 0.006f, ns, st.boldFont, st), x + tw * 0.5f, mid(y + th - nameH, nameH, ns), ns, st.boldFont, sel ? st.textSelected : st.text,
                         Align::Center);
                    if (const std::string b = it.Badge(); !b.empty()) {
                        const float bs = st.tagScale, bhh = 0.017f * z, bw = TextWidth(Tr(b), bs, st.boldFont, st) + 0.007f * z;
                        if (it.tagIcon) text(b, x + tw - in * 2, py + 0.003f, ns, st.boldFont, st.accent, Align::Right);
                        else if (bw < tw - 2 * in) {
                            box(x + tw - in * 1.5f - bw, py + 0.003f, bw, bhh, alpha(st.sunset2, 225), {}, rect::Solid, bhh * 0.5f);
                            text(Tr(b), x + tw - in * 1.5f - bw * 0.5f, mid(py + 0.003f, bhh, bs), bs, st.boldFont, Color{255, 255, 255, 255}, Align::Center);
                        }
                    }
                    if (sel) mark(x, y + th * 0.5f, st.itemHeight * 1.1f);
                    hits_.push_back({x, y, tw, th, 1, idx});
                }
                y += th + vgap;
            }
        } else {
            // cards: one per section, each in the shorter of two columns
            struct Card { std::string head; int first, end, col, page; float y, h; };
            struct Sec { std::string head; int first, end; };
            std::vector<Sec> secs;
            {
                int start = 0;
                std::string title;
                for (int i = 0; i <= n; ++i) {
                    const bool sec = i < n && items[static_cast<std::size_t>(i)].kind == Item::Section;
                    if (i != n && !sec) continue;
                    if (i > start) secs.push_back({title, start, i});
                    if (sec) { title = items[static_cast<std::size_t>(i)].label; start = i + 1; }
                }
            }
            const float colGap = 0.009f * z, colW = (cx1 - cx0 - colGap) * 0.5f, rh = st.itemHeight, cardHead = 0.024f * z, cardGap = 0.009f * z;
            std::vector<Card> cards;
            auto place = [&](float area) {  // a long section is cut in parts that fit
                cards.clear();
                const int maxRows = std::max(1, static_cast<int>((area - cardHead) / rh));
                for (const Sec& sc : secs)
                    for (int s0 = sc.first; s0 < sc.end; s0 += maxRows) cards.push_back({s0 == sc.first ? sc.head : "", s0, std::min(sc.end, s0 + maxRows), 0, 0, 0, 0});
                // one section without a heading that fits in two halves: side by side, not one long column
                if (secs.size() == 1 && cards.size() == 1 && cards[0].end - cards[0].first > 7) {
                    const int half = cards[0].first + (cards[0].end - cards[0].first + 1) / 2;
                    cards.push_back({"", half, cards[0].end, 0, 0, 0, 0});
                    cards[0].end = half;
                }
                float colY[2] = {0, 0};
                int page = 0;
                for (std::size_t i = 0; i < cards.size(); ++i) {
                    Card& c = cards[i];
                    const bool more = c.head.empty() && i > 0 && c.first == cards[i - 1].end && !cards[i - 1].head.empty();  // level with the part before
                    c.h = (c.head.empty() && !more ? 0.0f : cardHead) + rh * static_cast<float>(c.end - c.first);
                    int col = colY[1] < colY[0] - 0.001f ? 1 : 0;
                    if (colY[col] > 0 && colY[col] + c.h > area + 0.001f) {
                        if (colY[1 - col] + c.h <= area + 0.001f) col = 1 - col;
                        else { ++page; colY[0] = colY[1] = 0; col = 0; }
                    }
                    c.col = col, c.page = page, c.y = colY[col];
                    colY[col] += c.h + cardGap;
                }
                return page + 1;
            };
            pageCount = place(areaBottom - areaTop);
            if (pageCount > 1) { areaBottom = fullBottom - tabH; pageCount = place(areaBottom - areaTop); }
            pageFirst_.assign(static_cast<std::size_t>(pageCount), -1);
            for (const Card& c : cards) {
                if (cur >= c.first && cur < c.end) pageNow = c.page;
                int& pf = pageFirst_[static_cast<std::size_t>(c.page)];
                if (pf < 0) pf = c.first;
            }
            for (const Card& c : cards) {
                if (c.page != pageNow) continue;
                const float x = cx0 + static_cast<float>(c.col) * (colW + colGap), bodyH = rh * static_cast<float>(c.end - c.first);
                float y = areaTop + c.y + (c.h - bodyH);
                if (!c.head.empty())
                    text(FitText(c.head, colW, st.subScale, st.boldFont, st), x + pad * 0.3f, mid(y - cardHead, cardHead, st.subScale), st.subScale, st.boldFont, head, Align::Left);
                box(x, y, colW, bodyH, card, {}, rect::Solid, 0.009f * z);
                if (light) box(x, y, colW, bodyH, line, alpha(line, line.a / 2), rect::Outline, 0.009f * z);
                for (int i = c.first; i < c.end; ++i, y += rh) {
                    const Item& it = items[static_cast<std::size_t>(i)];
                    const bool sel = i == cur, over = hovering_ && hoverIndex_ == i && hoverKind_ != 0 && hoverKind_ != 2;
                    if (i > c.first && !sel && i - 1 != cur) box(x + pad, y, colW - 2 * pad, 0.0008f, line);
                    if (sel) pill(x + 0.002f, y + rh * 0.06f, colW - 0.004f, rh * 0.88f, true);
                    else if (over) box(x + 0.002f, y + rh * 0.06f, colW - 0.004f, rh * 0.88f, faint, {}, rect::Solid, rh * 0.44f);
                    if (sel) mark(x + 0.002f, y + rh * 0.5f, rh);
                    const Color tc = sel ? st.textSelected : (it.dim ? st.textDim : st.text);
                    float right = x + colW - pad;
                    const float vs = itemScale * 0.92f;
                    std::string under = it.where;  // in small letters under the name: a search result's page, or a value too long to stand beside it
                    const bool values = it.kind == Item::Int || it.kind == Item::Float || (it.kind == Item::Choice && it.options.size() <= 6);
                    if (it.kind == Item::Toggle) {
                        const float th = rh * 0.52f, tw = th * 1.9f * ax, kh = th * 0.74f, kw = kh * ax, kp = (th - kh) * 0.5f, tx = right - tw, ty = y + (rh - th) * 0.5f;
                        const bool on = it.flag && *it.flag, ink = light && !sel;
                        if (on) box(tx, ty, tw, th, st.ocean, st.ocean2, rect::Horizontal, th * 0.5f);
                        else box(tx, ty, tw, th, ink ? alpha(st.text, 46) : alpha(sel ? st.textSelected : st.text, 50), {}, rect::Solid, th * 0.5f);
                        box(tx, ty, tw, th, ink && !on ? alpha(st.text, 120) : Color{255, 255, 255, 110}, ink && !on ? alpha(st.text, 60) : Color{255, 255, 255, 30}, rect::Outline, th * 0.5f);
                        box(on ? tx + tw - kw - kp * ax : tx + kp * ax, ty + kp, kw, kh, st.knob, Color{220, 220, 230, 255}, rect::Vertical, kh * 0.5f);
                        right = tx - pad * 0.7f;
                    } else if (values) {  // <  value  >, each arrow a button of its own
                        const bool dragged = dragIndex_ == i && dragPage_ == &p;
                        std::string v;
                        if (dragged) {
                            char b[48];
                            std::snprintf(b, sizeof(b), "%.*f", it.kind == Item::Int ? 0 : it.precision, static_cast<double>(dragValue_));
                            v = b;
                        } else v = ValueText(it);
                        if (it.kind == Item::Choice && under.empty() &&
                            TextWidth(v, vs, st.boldFont, st) + TextWidth(it.label, itemScale, st.boldFont, st) > colW - 6.0f * pad - 2.0f * rh * ax) {
                            under = v;
                            v.clear();
                        }
                        v = FitText(v, colW * 0.40f, vs, st.boldFont, st);
                        const float ah = rh * 0.62f, aw = ah * ax * 1.15f, ay = y + (rh - ah) * 0.5f, vw = under == it.where ? std::max(TextWidth(v, vs, st.boldFont, st), 0.016f * z) : 0.0f;
                        auto arrow = [&](int kind, float bx) {
                            const bool h = hovered(kind, i);
                            box(bx, ay, aw, ah, alpha(sel ? st.textSelected : st.text, h ? 90 : 28), {}, rect::Solid, ah * 0.5f);
                            text(kind == 3 ? "\xE2\x80\xB9" : "\xE2\x80\xBA", bx + aw * 0.5f, mid(ay, ah, itemScale) - ah * 0.05f, itemScale, st.boldFont, tc, Align::Center);
                            hits_.push_back({bx - 0.0015f, y, aw + 0.003f, Slides(it) ? rh * 0.80f : rh, kind, i});
                        };
                        arrow(4, right - aw);
                        text(v, right - aw - pad * 0.5f - vw * 0.5f, mid(y, rh, vs), vs, st.boldFont, tc, Align::Center);
                        arrow(3, right - 2 * aw - pad - vw);
                        right -= 2 * aw + pad * 1.6f + vw;
                        if (Slides(it)) {  // the value's track, under the row: click or drag it
                            const float lx = x + pad * 1.2f, lw = colW - 2.4f * pad, lh = 0.0030f * z, ly = y + rh * 0.88f - lh * 0.5f;
                            const float range = it.kind == Item::Int ? static_cast<float>(it.imax - it.imin) : it.fmax - it.fmin;
                            const float f = dragged ? (dragValue_ - (it.kind == Item::Int ? static_cast<float>(it.imin) : it.fmin)) / range : SlideAt(it);
                            box(lx, ly, lw, lh, alpha(sel ? st.textSelected : st.text, 44), {}, rect::Solid, lh * 0.5f);
                            if (f > 0.004f) box(lx, ly, lw * f, lh, st.ocean, st.ocean2, rect::Horizontal, lh * 0.5f);
                            if (sel || over || dragged) {
                                const float dh = 0.0095f * z, dw = dh * ax;
                                box(lx + lw * f - dw * 0.5f, ly + (lh - dh) * 0.5f, dw, dh, st.knob, alpha(st.ocean, 255), rect::Vertical, dh * 0.5f);
                            }
                            hits_.push_back({lx, y + rh * 0.74f, lw, rh * 0.26f, 5, i});
                        }
                    } else {
                        std::string v = it.kind == Item::Submenu ? "\xE2\x80\xBA" : it.kind == Item::Button ? it.detail : it.ival && !it.options.empty() ? it.options[static_cast<std::size_t>(std::clamp(*it.ival, 0, static_cast<int>(it.options.size()) - 1))] + "  \xE2\x80\xBA" : "";
                        if (it.kind != Item::Submenu && under.empty() && TextWidth(v, vs, st.boldFont, st) + TextWidth(it.label, itemScale, st.boldFont, st) > colW - 4.0f * pad) {
                            under = v;
                            v = it.kind == Item::Choice ? "\xE2\x80\xBA" : "";
                            if (it.kind == Item::Choice) under.resize(under.size() - 5);
                        }
                        if (it.kind == Item::Button && v.empty() && (sel || over)) v = Tr("Run");
                        const float s = it.kind == Item::Submenu ? itemScale * 1.15f : vs;
                        v = FitText(v, colW * 0.45f, s, st.boldFont, st);
                        if (!v.empty()) text(v, right, mid(y, rh, s), s, st.boldFont, sel ? st.textSelected : it.kind == Item::Choice ? tc : st.textDim, Align::Right);
                        if (!v.empty()) right -= TextWidth(v, s, st.boldFont, st) + pad * 0.7f;
                    }
                    if (const std::string b = it.Badge(); !b.empty() && it.tagIcon) {
                        const float bw = TextWidth(b, itemScale, st.boldFont, st);
                        text(b, right - bw, mid(y, rh, itemScale), itemScale, st.boldFont, sel ? st.textSelected : st.accent, Align::Left);
                        right -= bw + pad * 0.5f;
                    } else if (!b.empty()) {
                        const std::string tag = FitText(Tr(b), colW * 0.30f, st.tagScale, st.boldFont, st);
                        const float bw = TextWidth(tag, st.tagScale, st.boldFont, st) + 0.007f * z, bhh = rh * 0.56f, by = y + (rh - bhh) * 0.5f;
                        box(right - bw, by, bw, bhh, it.tagColor, {}, rect::Solid, bhh * 0.5f);
                        text(tag, right - bw * 0.5f, mid(by, bhh, st.tagScale), st.tagScale, st.boldFont,
                             it.tagColor.a < 128 ? tc : Color{255, 255, 255, 255}, Align::Center);
                        right -= bw + pad * 0.5f;
                    }
                    float lx = x + pad;
                    lx += PushIcon(out, it, lx, y + rh * 0.5f, rh, st, tc);
                    const int face = sel ? st.boldFont : st.font;
                    if (under.empty()) {
                        text(FitText(it.label, right - lx, itemScale, face, st), lx, mid(y, rh, itemScale), itemScale, face, tc, Align::Left);
                    } else {
                        const float ls = itemScale * 0.88f, ws = itemScale * 0.72f, y1 = y + (rh - (ls + ws) * st.textHeight * 0.94f) * 0.5f;
                        text(FitText(it.label, right - lx, ls, face, st), lx, y1, ls, face, tc, Align::Left);
                        text(FitText(under, right - lx, ws, st.font, st), lx, y1 + ls * st.textHeight * 0.92f, ws, st.font, sel ? alpha(st.textSelected, 215) : it.where.empty() ? key : st.hint, Align::Left);
                    }
                    hits_.push_back({x, y, colW, rh, 1, i});
                }
            }
        }
        pageNow_ = pageNow;
        if (pageCount > 1) {  // <  1  2  3 ... 9  >: a click opens that page, the wheel turns them
            const float ps = itemScale * 0.92f, nh = tabH * 0.80f, ny = fullBottom - nh, gap = 0.0035f * z;
            std::vector<int> nums;  // -1: a gap in the numbers
            for (int i = 0; i < pageCount; ++i) {
                if (i == 0 || i == pageCount - 1 || std::abs(i - pageNow) <= 2 || pageCount <= 9) nums.push_back(i);
                else if (nums.back() != -1) nums.push_back(-1);
            }
            struct Tab { std::string s; int page; float w; };
            std::vector<Tab> tabs{{"\xE2\x80\xB9", std::max(0, pageNow - 1), 0}};
            for (int i : nums) tabs.push_back({i < 0 ? "..." : std::to_string(i + 1), i, 0});
            tabs.push_back({"\xE2\x80\xBA", std::min(pageCount - 1, pageNow + 1), 0});
            float total = -gap;
            for (Tab& t : tabs) total += (t.w = std::max(nh * ax * 1.35f, TextWidth(t.s, ps, st.boldFont, st) + 0.010f * z)) + gap;
            float bx = (cx0 + cx1 - total) * 0.5f;
            for (std::size_t i = 0; i < tabs.size(); ++i) {
                const Tab& t = tabs[i];
                const bool end = i == 0 || i + 1 == tabs.size(), now = !end && t.page == pageNow;
                const int to = t.page < 0 ? -1 : pageFirst_[static_cast<std::size_t>(t.page)];
                if (now) pill(bx, ny, t.w, nh, false, nh * 0.5f);
                else if (t.page >= 0) box(bx, ny, t.w, nh, alpha(st.text, hovered(2, to) ? 60 : 24), {}, rect::Solid, nh * 0.5f);
                text(t.s, bx + t.w * 0.5f, mid(ny, nh, ps), ps, st.boldFont, now ? st.textSelected : st.text, Align::Center);
                if (t.page >= 0 && !now) hits_.push_back({bx - gap * 0.5f, ny - 0.003f, t.w + gap, nh + 0.006f, 2, to});
                bx += t.w + gap;
            }
        }

        // ---- the footer: what the selected option does, over two lines when long; how to go back
        box(wx, fy, ww, fh, alpha(st.footerShade, 0), st.footerShade, rect::Vertical | rect::Bottom, r);
        box(wx + sw + pad, fy, ww - sw - 2 * pad, 0.0010f, alpha(st.footerLine, 0), st.footerLine, rect::Horizontal);
        std::string hint = onRoot ? Tr("Click a page, or Up / Down and Enter") : std::string();
        if (cur >= 0 && cur < n) {
            const Item& it = items[static_cast<std::size_t>(cur)];
            hint = it.hint;
            if (hint.empty())
                hint = it.kind == Item::Toggle ? Tr(keys_.toggle) : it.kind == Item::Submenu ? Tr(keys_.open) : it.kind == Item::Button ? Tr(keys_.run) : Tr(keys_.change);
        }
        const float room = cx1 - cx0;
        float hs = st.hintScale;
        if (TextWidth(hint, hs, st.font, st) <= room) {
            text(hint, cx0, mid(fy, fh, hs), hs, st.font, st.hint, Align::Left);
        } else {
            hs *= 0.90f;
            const float lh = hs * st.textHeight, y0 = fy + (fh - 2.0f * lh) * 0.5f;
            std::size_t cut = 0;
            for (std::size_t sp = hint.find(' '); sp != std::string::npos && TextWidth(hint.substr(0, sp), hs, st.font, st) <= room; sp = hint.find(' ', sp + 1)) cut = sp;
            if (!cut) cut = hint.size();
            text(hint.substr(0, cut), cx0, y0, hs, st.font, st.hint, Align::Left);
            if (cut < hint.size()) text(FitText(hint.substr(cut + 1), room, hs, st.font, st), cx0, y0 + lh, hs, st.font, st.hint, Align::Left);
        }
        const float ks = st.hintScale * 0.88f;
        text(FitText(Tr("Right-click / B  Back"), sw - pad, ks, st.boldFont, st), wx + sw * 0.5f, mid(fy, fh, ks), ks, st.boldFont, st.barText, Align::Center);
        box(wx, wy, ww, wh, st.edgeTop, st.edgeBottom, rect::Outline, r);  // the glass edge over everything
        return out;
    }
    // On the main menu the page beside the sidebar is only shown: a click in it opens it first.
    bool EnterShown() {
        if (stack_.size() > 1) return true;
        const auto& roots = stack_.front().page->Items();
        const int rc = stack_.front().cursor;
        if (rc < 0 || rc >= static_cast<int>(roots.size())) return false;
        Activate(roots[static_cast<std::size_t>(rc)]);
        return stack_.size() > 1;
    }

public:
    // Where the selected row of the window is on screen (its left edge, its middle).
    std::pair<float, float> SelectedAt() const { return {selX_, selY_}; }
    // The mouse, for the window: x, y in screen fractions; left and right held; wheel > 0 away from the user; `now` in ms
    // (an arrow held down repeats). Moving over a row selects it; over the sidebar it only lights the page up, so crossing
    // it does not change what is open. A left click runs, a right click goes back, the wheel turns the pages. Returns what
    // was done as the key that does the same (Up: the cursor moved), so the caller can play its sound.
    Action Pointer(float x, float y, bool left, bool right, int wheel = 0, std::uint32_t now = 0) {
        if (!open_ || stack_.empty()) { lastLeft_ = left, lastRight_ = right, dragIndex_ = -1; return Action::None; }
        const bool moved = x != lastPx_ || y != lastPy_, click = left && !lastLeft_, rclick = right && !lastRight_;
        lastPx_ = x; lastPy_ = y; lastLeft_ = left; lastRight_ = right;
        if (dragIndex_ >= 0) {  // a track held: the value follows, and is set when the button is let go
            const auto& items = stack_.back().page->Items();
            if (dragPage_ != stack_.back().page || dragIndex_ >= static_cast<int>(items.size()) || !Slides(items[static_cast<std::size_t>(dragIndex_)])) {
                dragIndex_ = -1;
                return Action::None;
            }
            const Item& it = items[static_cast<std::size_t>(dragIndex_)];
            dragValue_ = SlideValue(it, (x - dragX_) / dragW_);
            if (left) return Action::None;
            dragIndex_ = -1;
            if (it.kind == Item::Int) *it.ival = static_cast<int>(std::lround(dragValue_));
            else *it.fval = dragValue_;
            Changed(it);
            return Action::Right;
        }
        if (wheel != 0 && pageFirst_.size() > 1) {
            const int to = std::clamp(pageNow_ + (wheel > 0 ? -1 : 1), 0, static_cast<int>(pageFirst_.size()) - 1);
            const int row = pageFirst_[static_cast<std::size_t>(to)];
            if (to == pageNow_ || row < 0 || !EnterShown()) return Action::None;
            stack_.back().cursor = Settle(*stack_.back().page, row, +1);
            hovering_ = false;
            return Action::Up;
        }
        const Hit* hit = nullptr;
        for (const Hit& h : hits_)
            if (x >= h.x && x < h.x + h.w && y >= h.y && y < h.y + h.h) { hit = &h; break; }
        if (moved || click || rclick) hovering_ = true;
        hoverKind_ = hit ? hit->kind : -1;
        hoverIndex_ = hit ? hit->index : -1;
        if (!left) holdKind_ = -1;
        if (rclick) {
            if (stack_.size() < 2) return Action::None;  // the main menu stays: closing it is the X, or F4
            Handle(Action::Back);
            return Action::Back;
        }
        if (!hit) return Action::None;
        const Hit h = *hit;
        if (h.kind == 0) {
            if (!click) return Action::None;
            stack_.resize(1);
            stack_.front().cursor = h.index;
            const auto& roots = stack_.front().page->Items();
            if (h.index >= 0 && h.index < static_cast<int>(roots.size())) Activate(roots[static_cast<std::size_t>(h.index)]);
            return Action::Select;
        }
        if (h.kind == 8) {
            if (!click) return Action::None;
            open_ = false;
            return Action::Open;
        }
        if (h.kind == 7) {
            if (!click) return Action::None;
            Handle(Action::Back);
            return Action::Back;
        }
        if (h.kind == 6) {  // the search box: this list's own search, or the search of the whole menu
            if (!click) return Action::None;
            if (Shown().IsSearchable()) return EnterShown() ? Action::Select : Action::None;
            const auto& roots = stack_.front().page->Items();
            for (std::size_t i = 0; i < roots.size(); ++i)
                if (roots[i].searchBox) {
                    stack_.resize(1);
                    stack_.front().cursor = static_cast<int>(i);
                    Activate(roots[i]);
                    return Action::Select;
                }
            return Action::None;
        }
        if (h.kind == 2) {
            if (!click || h.index < 0 || !EnterShown()) return Action::None;
            stack_.back().cursor = Settle(*stack_.back().page, h.index, +1);
            return Action::Up;
        }
        // a row or tile, or something on it
        const bool hold = left && !click && (h.kind == 3 || h.kind == 4) && holdKind_ == h.kind && holdIndex_ == h.index;
        if (stack_.size() == 1 && !click) return Action::None;
        if (!EnterShown()) return Action::None;
        Frame& f = stack_.back();
        const auto& items = f.page->Items();
        if (h.index < 0 || h.index >= static_cast<int>(items.size())) return Action::None;
        const bool other = (moved || click) && f.cursor != h.index;
        if (other) f.cursor = h.index;
        const Item& it = items[static_cast<std::size_t>(h.index)];
        if (h.kind == 5 && click) {
            const float px = h.x, pw = h.w;
            dragPage_ = f.page, dragIndex_ = h.index, dragX_ = px, dragW_ = pw > 0 ? pw : 1.0f;
            dragValue_ = SlideValue(it, (x - dragX_) / dragW_);
            return Action::None;
        }
        if (click && (h.kind == 3 || h.kind == 4)) {
            holdKind_ = h.kind, holdIndex_ = h.index, holdSince_ = holdLast_ = now;
            Adjust(it, h.kind == 3 ? -1 : +1);
            return h.kind == 3 ? Action::Left : Action::Right;
        }
        if (hold && Slides(it) && now - holdSince_ > 420u && now - holdLast_ > 70u) {
            holdLast_ = now;
            Adjust(it, h.kind == 3 ? -1 : +1);
            return h.kind == 3 ? Action::Left : Action::Right;
        }
        if (click && h.kind == 1) {
            if (it.kind == Item::Choice && it.options.size() <= 6) { Adjust(it, +1); return Action::Right; }
            if (it.kind == Item::Int || it.kind == Item::Float) return Action::None;  // its arrows and its track change it
            Activate(it);
            return Action::Select;
        }
        return other ? Action::Up : Action::None;
    }

    DrawList Layout(const Style& st) const {
        if (st.sidebar) return LayoutSidebar(st);
        if (st.glass) return LayoutGlass(st);
        if (st.look == Style::Look::Vi) return LayoutVi(st);
        DrawList out;
        if (!open_) return out;
        const Page& p = Current();
        const auto& items = p.Items();
        int n = static_cast<int>(items.size());
        int vis = std::max(1, st.maxVisible);
        int top = ScrollTop(st);
        int shown = std::min(vis, n - top);
        const float xr = st.x + st.width - st.padX;  // inner right edge

        auto rect = [&](float x, float y, float w, float h, Color c) {
            DrawCmd d;
            d.kind = DrawCmd::Rect;
            d.x = x; d.y = y; d.w = w; d.h = h; d.color = c;
            out.push_back(std::move(d));
        };
        auto text = [&](std::string s, float x, float y, float scale, int face, Color c, Align al) {
            DrawCmd d;
            d.kind = DrawCmd::Text;
            d.text = std::move(s);
            d.x = x; d.y = y; d.scale = scale; d.font = face; d.color = c; d.align = al;
            out.push_back(std::move(d));
        };
        // top of a text line of `scale` centred in a row at y of height h
        auto mid = [&](float y, float h, float scale) { return y + (h - scale * st.textHeight) * 0.5f; };

        const bool banner = !st.bannerName.empty();
        if (banner) {
            // banner: the menu's name on a dark vertical gradient, an accent edge on the left
            constexpr int kBands = 12;
            const float bh = st.headerHeight / kBands;
            for (int b = 0; b < kBands; ++b) {
                const float t = (static_cast<float>(b) + 0.5f) / kBands;
                auto mix = [t](std::uint8_t a, std::uint8_t c) {
                    return static_cast<std::uint8_t>(static_cast<float>(a) + (static_cast<float>(c) - static_cast<float>(a)) * t + 0.5f);
                };
                rect(st.x, st.y + bh * static_cast<float>(b), st.width, bh + 0.0005f,
                     {mix(st.header.r, st.bannerBottom.r), mix(st.header.g, st.bannerBottom.g),
                      mix(st.header.b, st.bannerBottom.b), mix(st.header.a, st.bannerBottom.a)});
            }
            if (st.bannerEdge > 0.0f) rect(st.x, st.y, st.bannerEdge, st.headerHeight, st.accent);
            const float cx = st.x + st.width * 0.5f;
            text(FitText(st.bannerName, st.width - 2 * st.padX, st.titleScale, st.titleFont, st), cx,
                 st.y + st.headerHeight * 0.42f - st.titleScale * st.textHeight * 0.5f, st.titleScale, st.titleFont, st.title,
                 Align::Center);
            if (!st.bannerTag.empty())
                text(st.bannerTag, cx, st.y + st.headerHeight * 0.82f - st.tagScale * st.textHeight * 0.5f, st.tagScale, st.font,
                     st.accent, Align::Center);
        } else {
            // header: title on a dark band, accent stripe below
            rect(st.x, st.y, st.width, st.headerHeight, st.header);
            text(FitText(p.Title(), st.width - 2 * st.padX, st.titleScale, st.titleFont, st), st.x + st.padX * 1.5f,
                 mid(st.y, st.headerHeight, st.titleScale), st.titleScale, st.titleFont, st.title, Align::Left);
        }
        float y = st.y + st.headerHeight;
        rect(st.x, y, st.width, st.accentHeight, st.accent);
        y += st.accentHeight;

        // sub-header: where we are, and the position in the page
        rect(st.x, y, st.width, st.subHeight, st.sub);
        auto [k, total] = Position();
        std::string count = std::to_string(k) + " / " + std::to_string(total);
        float countW = TextWidth(count, st.subScale, st.font, st);
        text(count, xr, mid(y, st.subHeight, st.subScale), st.subScale, st.font, st.counterText, Align::Right);
        const std::string typed = SearchLine(p);  // the letters typed into this page's search, in place of the path
        std::string where = !typed.empty() ? typed : stack_.size() > 1 || st.rootCaption.empty() ? Breadcrumb() : Tr(st.rootCaption);
        if (banner && typed.empty())
            for (char& c : where)
                if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        text(FitText(where, st.width - 3 * st.padX - countW, st.subScale, st.boldFont, st), st.x + st.padX,
             mid(y, st.subHeight, st.subScale), st.subScale, st.boldFont, typed.empty() ? st.subText : st.text, Align::Left);
        y += st.subHeight;
        if (st.separatorHeight > 0.0f) {
            rect(st.x, y, st.width, st.separatorHeight, st.separator);
            y += st.separatorHeight;
        }

        const float listTop = y;
        const bool scroll = n > vis;
        const float scrollW = scroll ? 0.0025f : 0.0f;
        const float rowW = st.width - scrollW;
        const float xv = st.x + rowW - st.padX;  // right edge of values (left of the scroll bar)
        for (int row = 0; row < shown; ++row) {
            int idx = top + row;
            const Item& it = items[static_cast<std::size_t>(idx)];
            float ry = listTop + static_cast<float>(row) * st.itemHeight;
            if (it.kind == Item::Section) {
                rect(st.x, ry, rowW, st.itemHeight, st.section);
                text(FitText(it.label, rowW - 2 * st.padX, st.subScale, st.boldFont, st), st.x + st.padX,
                     mid(ry, st.itemHeight, st.subScale) + st.itemHeight * 0.08f, st.subScale, st.boldFont, st.sectionText,
                     Align::Left);
                continue;
            }
            bool sel = idx == Cursor();
            rect(st.x, ry, rowW, st.itemHeight, sel ? st.highlight : st.background);
            if (sel && st.selectedEdge > 0.0f)  // a bright edge on the selected row
                rect(st.x, ry, st.selectedEdge, st.itemHeight, st.selectedEdgeColor);
            Color tc = sel ? st.textSelected : (it.dim ? st.textDim : st.text);
            float ty = mid(ry, st.itemHeight, st.itemScale);

            // right side, from the edge inwards: value (or switch), then the tag
            float right = xv;
            if (it.kind == Item::Toggle && st.toggleText) {
                const bool on = it.flag && *it.flag;
                const std::string v = on ? "ON" : "OFF";
                Color vc = on ? (sel ? st.toggleOnSelected : st.switchOn) : (sel ? st.toggleOffSelected : st.switchOff);
                text(v, right, ty, st.itemScale, st.boldFont, vc, Align::Right);
                right -= TextWidth(v, st.itemScale, st.boldFont, st) + st.padX;
            } else if (it.kind == Item::Toggle) {
                const float th = st.itemHeight * 0.46f, tw = th * 2.0f / st.aspect, kh = th * 0.70f, kw = kh / st.aspect;
                const bool on = it.flag && *it.flag;
                const float tx = right - tw, tyy = ry + (st.itemHeight - th) * 0.5f;
                rect(tx, tyy, tw, th, on ? st.switchOn : st.switchOff);
                const float kx = on ? tx + tw - kw - (th - kh) * 0.5f / st.aspect : tx + (th - kh) * 0.5f / st.aspect;
                rect(kx, tyy + (th - kh) * 0.5f, kw, kh, st.knob);
                right = tx - st.padX;
            } else {
                std::string v = ValueText(it, sel);
                if (!v.empty()) {
                    v = FitText(v, rowW * 0.45f, st.itemScale, st.font, st);
                    float vw = TextWidth(v, st.itemScale, st.font, st);
                    Color vc = sel ? st.textSelected : (it.kind == Item::Submenu || st.dimValues ? st.textDim : tc);
                    text(v, right, ty, st.itemScale, st.font, vc, Align::Right);
                    right -= vw + st.padX;
                }
            }
            if (const std::string badge = it.Badge(); !badge.empty() && it.tagIcon) {  // a symbol, no pill
                const float tw = TextWidth(badge, st.itemScale, st.boldFont, st);
                text(badge, right - tw, ty, st.itemScale, st.boldFont, sel ? st.textSelected : st.accent, Align::Left);
                right -= tw + st.padX * 0.6f;
            } else if (!badge.empty()) {
                const float tw = TextWidth(badge, st.tagScale, st.boldFont, st), padx = 0.0035f;
                const float th = st.itemHeight * 0.56f, tyy = ry + (st.itemHeight - th) * 0.5f;
                const float bx = right - tw - 2 * padx;
                rect(bx, tyy, tw + 2 * padx, th, it.tagColor);
                text(badge, bx + padx, mid(tyy, th, st.tagScale), st.tagScale, st.boldFont, st.textSelected, Align::Left);
                right = bx - st.padX * 0.6f;
            }
            const float labelX = st.x + st.padX + (sel ? 0.002f : 0.0f) +
                                 PushIcon(out, it, st.x + st.padX + (sel ? 0.002f : 0.0f), ry + st.itemHeight * 0.5f, st.itemHeight, st, tc);
            text(FitText(it.label, right - labelX, st.itemScale, sel ? st.boldFont : st.font, st), labelX, ty, st.itemScale,
                 sel ? st.boldFont : st.font, tc, Align::Left);
        }
        float fy = listTop + static_cast<float>(shown) * st.itemHeight;
        if (scroll) {  // track and thumb beside the rows
            float trackH = fy - listTop;
            rect(st.x + rowW, listTop, scrollW, trackH, st.scrollTrack);
            float thumbH = std::max(trackH * static_cast<float>(vis) / static_cast<float>(n), st.itemHeight * 0.5f);
            float thumbY = listTop + (trackH - thumbH) * static_cast<float>(top) / static_cast<float>(std::max(1, n - vis));
            rect(st.x + rowW, thumbY, scrollW, thumbH, st.accent);
        }

        if (st.separatorHeight > 0.0f) {
            rect(st.x, fy, st.width, st.separatorHeight, st.separator);
            fy += st.separatorHeight;
        }
        // footer: what the selected item does, or the keys
        rect(st.x, fy, st.width, st.footerHeight, st.footer);
        std::string hint;
        if (Cursor() >= 0 && Cursor() < n) {
            const Item& it = items[static_cast<std::size_t>(Cursor())];
            hint = it.hint;
            if (hint.empty()) {
                switch (it.kind) {
                case Item::Toggle: hint = Tr(keys_.toggle); break;
                case Item::Int: case Item::Float: case Item::Choice: hint = Tr(keys_.change); break;
                case Item::Submenu: hint = Tr(keys_.open); break;
                case Item::Button: hint = Tr(keys_.run); break;
                default: break;
                }
            }
            if (it.kind == Item::Choice && it.options.size() > 6)  // 2026-12-16: tell that Enter lists them all
                hint = Tr("Enter: see the whole list and pick (type to search)") + (it.hint.empty() ? "" : "  " + it.hint);
        }
        if (banner) {
            // the footer names the menu and the position; the hint goes to a box below, under an accent line
            const float fs = st.hintScale * 0.8f;
            text(st.bannerName + "  -  " + count, st.x + st.width * 0.5f, mid(fy, st.footerHeight, fs), fs, st.font, st.textDim,
                 Align::Center);
            if (!hint.empty()) {
                float by = fy + st.footerHeight + st.accentHeight * 1.5f;
                rect(st.x, by, st.width, st.accentHeight, st.accent);
                by += st.accentHeight;
                const float bh = st.subHeight * 1.2f;
                rect(st.x, by, st.width, bh, st.background);
                text(FitText(hint, st.width - 2 * st.padX, st.hintScale, st.font, st), st.x + st.padX, mid(by, bh, st.hintScale),
                     st.hintScale, st.font, st.hint, Align::Left);
            }
        } else if (!hint.empty()) {
            text(FitText(hint, st.width - 2 * st.padX, st.hintScale, st.font, st), st.x + st.padX, mid(fy, st.footerHeight, st.hintScale),
                 st.hintScale, st.font, st.hint, Align::Left);
        }
        return out;
    }

    // The glass look (Style::glass). Same rows, scrolling and hints as Layout; only the drawing differs.
    DrawList LayoutGlass(const Style& st) const {
        DrawList out;
        if (!open_) return out;
        // On the rail the panel shows the page under the rail's cursor, with no row lit.
        const bool onRail = st.dock && st.rail && stack_.size() == 1;
        const Page* pp = &Current();
        if (onRail) {
            const auto& roots = pages_.front()->Items();
            const int rc = Cursor();
            if (rc >= 0 && rc < static_cast<int>(roots.size()) && roots[static_cast<std::size_t>(rc)].page)
                pp = roots[static_cast<std::size_t>(rc)].page;
        }
        const Page& p = *pp;
        const int cur = onRail ? -1 : Cursor();
        const auto& items = p.Items();
        int n = static_cast<int>(items.size());
        int vis = std::max(1, st.maxVisible);
        // Dock: the page's sections are tabs and only the cursor's section is listed (rows first..last-1).
        struct Tab { std::string label; int first, end; };
        std::vector<Tab> tabs;
        if (st.dock && !p.IsFlat()) {
            int start = 0;
            std::string label = Tr("General");
            for (int i = 0; i <= n; ++i) {
                const bool head = i < n && items[static_cast<std::size_t>(i)].kind == Item::Section;
                if (i == n || head) {
                    bool any = false;
                    for (int j = start; j < i; ++j) any = any || items[static_cast<std::size_t>(j)].Selectable();
                    if (any) tabs.push_back({label, start, i});
                    if (head) { label = items[static_cast<std::size_t>(i)].label; start = i + 1; }
                }
            }
            if (tabs.size() < 2) tabs.clear();
        }
        int activeTab = -1, first = 0, last = n;
        for (int k = 0; k < static_cast<int>(tabs.size()); ++k)
            if (cur >= tabs[static_cast<std::size_t>(k)].first && cur < tabs[static_cast<std::size_t>(k)].end) activeTab = k;
        if (activeTab < 0 && !tabs.empty()) activeTab = 0;
        if (activeTab >= 0) first = tabs[static_cast<std::size_t>(activeTab)].first, last = tabs[static_cast<std::size_t>(activeTab)].end;
        int top = onRail ? 0 : ScrollTop(st);
        if (activeTab >= 0) {
            const int c = onRail ? first : std::clamp(cur, first, last - 1);
            top = c - first < vis ? first : c - vis + 1;
            n = last;  // rows past the section are not listed
        }
        int shown = std::min(vis, n - top);
        const float r = st.rounding, ax = 1.0f / st.aspect;  // ax: a screen-height length as a screen width

        auto box = [&](float x, float y, float w, float h, Color a, Color b = {}, std::uint32_t mode = rect::Solid,
                        float rounding = 0) {
            DrawCmd d;
            d.kind = DrawCmd::Rect;
            d.x = x; d.y = y; d.w = w; d.h = h; d.color = a; d.color2 = b;
            const std::uint32_t fill = mode & 0xFu;
            d.gradient = fill == rect::Vertical || fill == rect::Horizontal || (fill == rect::Outline && b != Color{});
            d.vertical = fill != rect::Horizontal;
            d.thickness = fill == rect::Outline ? 0.0011f : 0.0f;
            d.radius = rounding;
            d.corners = mode & 0xF0u;
            out.push_back(std::move(d));
        };
        auto text = [&](std::string s, float x, float y, float scale, int face, Color c, Align al) {
            DrawCmd d;
            d.kind = DrawCmd::Text;
            d.text = std::move(s);
            d.x = x; d.y = y; d.scale = scale; d.font = face; d.color = c; d.align = al;
            out.push_back(std::move(d));
        };
        auto mid = [&](float y, float h, float scale) { return y + (h - scale * st.textHeight) * 0.5f; };
        auto alpha = [](Color c, int a) { c.a = static_cast<std::uint8_t>(std::clamp(a, 0, 255)); return c; };

        const float x = st.x, w = st.width;
        const float bodyTop = st.y + st.headerHeight + st.accentHeight;
        const float listTop = bodyTop + st.subHeight;
        const float fy = listTop + static_cast<float>(shown) * st.itemHeight;
        const float bottom = fy + st.footerHeight + (st.buttonBar ? st.barHeight : 0.0f), H = bottom - st.y;

        // the rail: the root's pages as icons, the open one lit
        if (st.dock && st.rail) {
            const auto& roots = pages_.front()->Items();
            const int active = stack_.front().cursor;
            const float rw = st.railWidth, gap = 0.004f, rx = x - rw - gap;
            const float slot = std::min(st.itemHeight * 1.08f, H / std::max(1.0f, static_cast<float>(roots.size()) + 0.4f));
            const float rh = slot * static_cast<float>(roots.size()) + slot * 0.4f;
            box(rx, st.y, rw, rh, st.glassTop, st.glassBottom, rect::Vertical, r);
            for (int i = 0; i < static_cast<int>(roots.size()); ++i) {
                const Item& it = roots[static_cast<std::size_t>(i)];
                const float sy = st.y + slot * 0.2f + slot * static_cast<float>(i);
                const bool on = i == active;
                if (on) {
                    if (onRail)
                        box(rx + 0.0012f, sy + slot * 0.02f, rw - 0.0024f, slot * 0.96f, st.glow, {}, rect::Solid, slot * 0.32f);
                    box(rx + 0.0025f, sy + slot * 0.06f, rw - 0.005f, slot * 0.88f, st.pillLeft, st.pillRight, rect::Horizontal, slot * 0.3f);
                    box(rx, sy + slot * 0.2f, 0.0018f, slot * 0.6f, st.ocean, st.ocean2, rect::Vertical);
                }
                if (!it.icon.empty()) {
                    DrawCmd d;
                    d.kind = DrawCmd::Image;
                    d.text = it.icon;
                    const float ih = slot * 0.56f, iw = ih / st.aspect;
                    d.x = rx + (rw - iw) * 0.5f, d.y = sy + (slot - ih) * 0.5f, d.w = iw, d.h = ih;
                    d.color = on ? st.textSelected : (stack_.size() > 1 ? st.textDim : st.text);
                    d.fit = 1;
                    out.push_back(std::move(d));
                }
            }
            box(rx, st.y, rw, rh, st.edgeTop, st.edgeBottom, rect::Outline, r);
        }

        // soft shadow under the panel, then the tinted glass with its sheen
        for (int k = 3; k >= 1; --k) {
            const float e = 0.0045f * static_cast<float>(k);
            box(x - e * ax, st.y - e + 0.006f, w + 2 * e * ax, H + 2 * e, alpha(st.shadow, st.shadow.a / (k + 1)), {},
                 rect::Solid, r + e);
        }
        box(x, st.y, w, H, st.glassTop, st.glassBottom, rect::Vertical, r);
        if (!st.panelImage.empty()) {
            DrawCmd d;
            d.kind = DrawCmd::Image;
            d.text = st.panelImage;
            d.fit = 0;
            d.x = x, d.y = st.y, d.w = w, d.h = H;
            d.radius = r;
            d.color = {255, 255, 255, 255};
            out.push_back(std::move(d));
        }
        for (const DrawCmd& d : st.panelArt)
            if (d.y >= bodyTop && d.y + d.h <= bottom && d.x >= x && d.x + d.w <= x + w) out.push_back(d);
        box(x, st.y, w, H * 0.45f, st.sheen, alpha(st.sheen, 0), rect::Vertical | rect::Top, r);

        // banner: the sunset in two halves, a light sheen on top and a little depth at the bottom
        const float bh = st.headerHeight, half = w * 0.5f;
        box(x, st.y, half + 0.0008f, bh, st.sunset1, st.sunset2, rect::Horizontal | rect::TopLeft, r);
        box(x + half, st.y, w - half, bh, st.sunset2, st.sunset3, rect::Horizontal | rect::TopRight, r);
        box(x, st.y, w, bh * 0.55f, Color{255, 255, 255, 70}, Color{255, 255, 255, 0}, rect::Vertical | rect::Top, r);
        box(x, st.y + bh * 0.55f, w, bh * 0.45f, Color{0, 0, 0, 0}, Color{0, 0, 0, 55}, rect::Vertical);
        for (int k = 0; k < 3 && !st.bannerImage.empty(); ++k) {
            DrawCmd d;
            d.kind = DrawCmd::Image;
            d.text = st.bannerImage + "_" + std::to_string(k);
            d.fit = 0;
            d.x = x + w * static_cast<float>(k) / 3.0f, d.y = st.y, d.w = w / 3.0f, d.h = bh;
            d.color = {255, 255, 255, 255};
            out.push_back(std::move(d));
        }
        for (const DrawCmd& d : st.bannerArt)
            if (d.y >= st.y && d.y + d.h <= st.y + bh && d.x >= x && d.x + d.w <= x + w) out.push_back(d);
        const std::string name = st.bannerName.empty() ? p.Title() : st.bannerName;
        const bool tagLine = !st.bannerTag.empty();
        const float nameH = st.titleScale * st.textHeight, tagH = tagLine ? st.tagLineScale * st.textHeight : 0.0f;
        const float ny = st.y + (bh - nameH - tagH * 1.1f) * 0.5f, cx = x + w * 0.5f;
        const std::string fitName = FitText(name, w - 4 * st.padX, st.titleScale, st.titleFont, st);
        text(fitName, cx + 0.0012f, ny + 0.0016f, st.titleScale, st.titleFont, st.titleShadow, Align::Center);
        text(fitName, cx, ny, st.titleScale, st.titleFont, st.title, Align::Center);
        if (tagLine)
            text(st.bannerTag, cx, ny + nameH + tagH * 0.1f, st.tagLineScale, st.boldFont, Color{255, 255, 255, 215},
                 Align::Center);
        // the waterline under the banner
        box(x, st.y + bh, w, st.accentHeight, st.ocean, st.ocean2, rect::Horizontal);

        // sub-header: where we are, and the position in the page
        box(x, bodyTop, w, st.subHeight, st.subBar);
        auto [k, total] = Position();
        if (onRail) k = Cursor() + 1, total = static_cast<int>(pages_.front()->Items().size());
        std::string count = std::to_string(k) + " / " + std::to_string(total);
        float countW = TextWidth(count, st.subScale, st.boldFont, st);
        const float xr = x + w - st.padX;
        text(count, xr, mid(bodyTop, st.subHeight, st.subScale), st.subScale, st.boldFont, st.countText.a ? st.countText : st.ocean, Align::Right);
        const std::string typed = onRail ? std::string() : SearchLine(p);  // the typed search, in place of the tabs or the path
        if (!onRail && (p.IsRanked() || !typed.empty())) {  // 2026-12-22: a search box, with its magnifier and text cursor
            const float bx = x + st.padX * 0.5f, bw = w - 2.0f * st.padX - countW, fh = st.subHeight * 0.80f, by = bodyTop + (st.subHeight - fh) * 0.5f;
            const Color line = st.countText.a ? st.countText : st.ocean;
            box(bx, by, bw, fh, alpha(st.text, 16), {}, rect::Solid, fh * 0.5f);
            box(bx, by, bw, fh, alpha(line, 210), alpha(line, 110), rect::Outline, fh * 0.5f);
            float tx = bx + fh * 0.42f * ax;
            if (!st.searchIcon.empty()) {
                DrawCmd d;
                d.kind = DrawCmd::Image;
                d.text = st.searchIcon;
                d.h = fh * 0.62f, d.w = d.h * ax;
                d.x = tx, d.y = by + (fh - d.h) * 0.5f;
                d.color = line;
                tx += d.w + st.padX * 0.4f;
                out.push_back(std::move(d));
            }
            const float room = bx + bw - tx - st.padX * 0.6f, ty = mid(by, fh, st.subScale);
            const std::string shownText = FitText(p.Filter().empty() ? Tr("Type what you are looking for") : p.Filter(), room, st.subScale, st.boldFont, st);
            text(shownText, tx, ty, st.subScale, st.boldFont, p.Filter().empty() ? alpha(st.text, 130) : st.text, Align::Left);
            const float cx = p.Filter().empty() ? tx - 0.0012f : tx + TextWidth(p.Filter(), st.subScale, st.boldFont, st) + 0.001f;
            if (st.caret && cx < bx + bw - 0.004f) box(cx, by + fh * 0.2f, 0.0009f, fh * 0.6f, line);
        } else if (activeTab >= 0) {
            // tabs: pills from the left; when they don't fit, the run around the active one
            const float room = w - 3 * st.padX - countW, ph = st.subHeight * 0.74f, py = bodyTop + (st.subHeight - ph) * 0.5f;
            std::vector<float> tw;
            for (const Tab& t : tabs) tw.push_back(TextWidth(t.label, st.subScale, st.boldFont, st) + 2 * st.padX * 0.8f);
            int a = activeTab, b = activeTab;
            float used = tw[static_cast<std::size_t>(a)];
            for (bool grew = true; grew;) {
                grew = false;
                if (b + 1 < static_cast<int>(tabs.size()) && used + tw[static_cast<std::size_t>(b + 1)] + 0.002f <= room) used += tw[static_cast<std::size_t>(++b)] + 0.002f, grew = true;
                if (a > 0 && used + tw[static_cast<std::size_t>(a - 1)] + 0.002f <= room) used += tw[static_cast<std::size_t>(--a)] + 0.002f, grew = true;
            }
            float tx = x + st.padX * 0.6f;
            if (a > 0) text("<", tx, mid(bodyTop, st.subHeight, st.subScale), st.subScale, st.boldFont, st.textDim, Align::Left), tx += st.padX;
            for (int k = a; k <= b; ++k) {
                const bool on = k == activeTab;
                const float wk = tw[static_cast<std::size_t>(k)];
                if (on) box(tx, py, wk, ph, st.sunset1, st.sunset3, rect::Horizontal, ph * 0.5f);
                else box(tx, py, wk, ph, Color{255, 255, 255, 22}, {}, rect::Solid, ph * 0.5f);
                text(tabs[static_cast<std::size_t>(k)].label, tx + wk * 0.5f, mid(py, ph, st.subScale), st.subScale, st.boldFont,
                     on ? st.textSelected : st.subText, Align::Center);
                tx += wk + 0.002f;
            }
            if (b + 1 < static_cast<int>(tabs.size())) text(">", tx + 0.002f, mid(bodyTop, st.subHeight, st.subScale), st.subScale, st.boldFont, st.textDim, Align::Left);
        } else {
            std::string where = stack_.size() > 1 || st.rootCaption.empty() ? Breadcrumb() : Tr(st.rootCaption);
            text(FitText(where, w - 3 * st.padX - countW, st.subScale, st.boldFont, st), x + st.padX,
                 mid(bodyTop, st.subHeight, st.subScale), st.subScale, st.boldFont, st.subText, Align::Left);
        }

        const bool scroll = n - first > vis;
        const float scrollW = scroll ? 0.0022f : 0.0f;
        const float rowW = w - (scroll ? scrollW + 0.003f : 0.0f);
        const float xv = x + rowW - st.padX;
        for (int row = 0; row < shown; ++row) {
            int idx = top + row;
            const Item& it = items[static_cast<std::size_t>(idx)];
            float ry = listTop + static_cast<float>(row) * st.itemHeight;
            if (it.kind == Item::Section) {
                std::string label = FitText(it.label, rowW * 0.6f, st.subScale, st.boldFont, st);
                float ly = mid(ry, st.itemHeight, st.subScale) + st.itemHeight * 0.08f;
                text(label, x + st.padX, ly, st.subScale, st.boldFont, st.headText.a ? st.headText : st.sunset3, Align::Left);
                float lx = x + st.padX * 1.8f + TextWidth(label, st.subScale, st.boldFont, st);
                if (xv > lx)
                    box(lx, ly + st.subScale * st.textHeight * 0.55f, xv - lx, 0.0012f, st.headText.a ? alpha(st.headText, 90) : Color{255, 255, 255, 60},
                         st.headText.a ? alpha(st.headText, 0) : Color{255, 255, 255, 0}, rect::Horizontal);
                continue;
            }
            bool sel = idx == cur;
            if (sel) {  // a glow, then the pill
                const float mx = 0.0035f, my = st.itemHeight * 0.09f, pr = (st.itemHeight - 2 * my) * 0.5f;
                box(x + mx - 0.002f * ax * 2, ry + my - 0.002f, rowW - 2 * mx + 0.004f * ax * 2, st.itemHeight - 2 * my + 0.004f,
                     st.glow, {}, rect::Solid, pr + 0.002f);
                const float px = x + mx, pw = rowW - 2 * mx, py = ry + my, ph = st.itemHeight - 2 * my;
                auto picture = [&](const std::string& rel, float ix, float iy, float iw, float ih, Color c) {
                    DrawCmd d;
                    d.kind = DrawCmd::Image;
                    d.text = rel;
                    d.fit = 0;
                    d.x = ix, d.y = iy, d.w = iw, d.h = ih;
                    d.color = c;
                    out.push_back(std::move(d));
                };
                if (!st.pillImage.empty()) {
                    picture(st.pillImage, x + 0.001f, ry - st.itemHeight * 0.03f, rowW - 0.002f, st.itemHeight * 1.06f, st.pillLeft);
                } else {
                    box(px, py, pw, ph, st.pillLeft, st.pillRight, rect::Horizontal, pr);
                    box(px, py, pw, ph * 0.5f, Color{255, 255, 255, 50}, Color{255, 255, 255, 0}, rect::Vertical | rect::Top, pr);
                }
                if (st.shine >= 0.0f && st.shine <= 1.0f) {  // a soft light crossing the row, kept inside its round ends
                    const float sw = pw * 0.16f, in = pr * ax, sx = px + in + (pw - 2 * in - 2 * sw) * st.shine;
                    const int a = static_cast<int>(95.0f * std::min(1.0f, std::min(st.shine, 1.0f - st.shine) * 5.0f));
                    box(sx, py, sw, ph, Color{255, 255, 255, 0}, Color{255, 255, 255, static_cast<std::uint8_t>(a)}, rect::Horizontal);
                    box(sx + sw, py, sw, ph, Color{255, 255, 255, static_cast<std::uint8_t>(a)}, Color{255, 255, 255, 0}, rect::Horizontal);
                }
                if (!st.markImage.empty()) {
                    const float mh = st.itemHeight * st.markSize, mw = mh * ax;
                    picture(st.markImage, x - mw * 0.72f, ry + (st.itemHeight - mh) * 0.5f, mw, mh, st.markColor);
                }
            }
            Color tc = sel ? st.textSelected : (it.dim ? st.textDim : st.text);
            float ty = mid(ry, st.itemHeight, st.itemScale);
            if (it.searchBox && !sel) {
                const float bh2 = st.itemHeight * 0.80f, by = ry + (st.itemHeight - bh2) * 0.5f, bx = x + st.padX * 0.5f, bw = rowW - st.padX;
                const Color line = st.countText.a ? st.countText : st.ocean;
                box(bx, by, bw, bh2, alpha(st.text, 14), {}, rect::Solid, bh2 * 0.5f);
                box(bx, by, bw, bh2, alpha(line, 190), alpha(line, 90), rect::Outline, bh2 * 0.5f);
                tc = alpha(st.text, 170);
            }

            float right = xv;
            if (it.kind == Item::Toggle) {
                const float th = st.itemHeight * 0.50f, tw = th * (st.buttonBar ? 2.5f : 1.9f) * ax, kh = th * 0.74f, kw = kh * ax;
                const bool on = it.flag && *it.flag;
                const float tx = right - tw, tyy = ry + (st.itemHeight - th) * 0.5f;
                // dark text means a light panel: there a white "off" track vanished (2026-12-10), so it takes the
                // text colour, faint, with a visible edge
                const bool lightPanel = st.text.r < 128 && !sel;
                if (on) box(tx, tyy, tw, th, st.ocean, st.ocean2, rect::Horizontal, th * 0.5f);
                else if (lightPanel) box(tx, tyy, tw, th, Color{st.text.r, st.text.g, st.text.b, 46}, {}, rect::Solid, th * 0.5f);
                else box(tx, tyy, tw, th, Color{255, 255, 255, 38}, {}, rect::Solid, th * 0.5f);
                if (lightPanel && !on) box(tx, tyy, tw, th, Color{st.text.r, st.text.g, st.text.b, 120}, Color{st.text.r, st.text.g, st.text.b, 60}, rect::Outline, th * 0.5f);
                else box(tx, tyy, tw, th, Color{255, 255, 255, static_cast<std::uint8_t>(on ? 110 : 70)}, Color{255, 255, 255, 20}, rect::Outline, th * 0.5f);
                const float pad = (th - kh) * 0.5f;
                const float kx = on ? tx + tw - kw - pad * ax : tx + pad * ax;
                box(kx, tyy + pad, kw, kh, st.knob, Color{220, 220, 230, 255}, rect::Vertical, kh * 0.5f);
                if (st.buttonBar) {  // ON / OFF in the pill, on the side away from the knob (2026-12-09 menu plan)
                    const float ls = st.tagScale * 0.95f;
                    const float lx = on ? tx + (tw - kw - pad * ax) * 0.5f : kx + kw + (tx + tw - kx - kw) * 0.5f;
                    text(on ? Tr("ON") : Tr("OFF"), lx, mid(tyy, th, ls), ls, st.boldFont,
                         on ? Color{255, 255, 255, 255} : lightPanel ? Color{st.text.r, st.text.g, st.text.b, 200} : Color{255, 255, 255, 170},
                         Align::Center);
                }
                right = tx - st.padX;
            } else {
                std::string v = ValueText(it, sel);
                if (!v.empty()) {
                    v = FitText(v, rowW * 0.45f, st.itemScale, st.font, st);
                    float vw = TextWidth(v, st.itemScale, st.font, st);
                    Color vc = sel ? st.textSelected : (it.kind == Item::Submenu ? st.textDim : tc);
                    text(v, right, ty, st.itemScale, st.font, vc, Align::Right);
                    right -= vw + st.padX;
                }
            }
            if (const std::string badge = it.Badge(); !badge.empty() && it.tagIcon) {  // a symbol (a favourite's heart), no pill
                const float tw = TextWidth(badge, st.itemScale, st.boldFont, st);
                text(badge, right - tw, ty, st.itemScale, st.boldFont, sel ? st.textSelected : st.accent, Align::Left);
                right -= tw + st.padX * 0.6f;
            } else if (!badge.empty()) {
                const std::string tag = FitText(Tr(badge), rowW * 0.35f, st.tagScale, st.boldFont, st);
                const float tw = TextWidth(tag, st.tagScale, st.boldFont, st), padx = 0.0035f;
                const float th = st.itemHeight * 0.56f, tyy = ry + (st.itemHeight - th) * 0.5f;
                const float bx = right - tw - 2 * padx;
                box(bx, tyy, tw + 2 * padx, th, it.tagColor, {}, rect::Solid, th * 0.5f);
                // a faint tag ("owned") on a light panel takes the panel's text colour, else it is white on white
                const bool faint = it.tagColor.a < 128 && st.text.r < 128 && !(sel);
                text(tag, bx + padx, mid(tyy, th, st.tagScale), st.tagScale, st.boldFont, faint ? st.text : st.textSelected, Align::Left);
                right = bx - st.padX * 0.6f;
            }
            const float labelX = x + st.padX + (sel ? 0.0025f : 0.0f) +
                                 PushIcon(out, it, x + st.padX + (sel ? 0.0025f : 0.0f), ry + st.itemHeight * 0.5f, st.itemHeight, st, tc);
            const int face = sel ? st.boldFont : st.font;
            if (it.where.empty()) {
                text(FitText(it.label, right - labelX, st.itemScale, face, st), labelX, ty, st.itemScale, face, tc, Align::Left);
            } else {  // a search result: its name, and under it in small letters the pages it is on
                const float ls = st.itemScale * 0.88f, ws = st.itemScale * 0.62f;
                const float y0 = ry + (st.itemHeight - (ls + ws) * st.textHeight * 0.94f) * 0.5f;
                text(FitText(it.label, right - labelX, ls, face, st), labelX, y0, ls, face, tc, Align::Left);
                text(FitText(it.where, right - labelX, ws, st.font, st), labelX, y0 + ls * st.textHeight * 0.92f, ws, st.font,
                     sel ? alpha(st.textSelected, 215) : st.hint, Align::Left);
            }
        }
        if (scroll) {
            float trackH = fy - listTop - 0.006f, tx = x + w - scrollW - 0.0025f;
            box(tx, listTop + 0.003f, scrollW, trackH, Color{255, 255, 255, 26}, {}, rect::Solid, 0.004f);
            const int span = n - first;
            float thumbH = std::max(trackH * static_cast<float>(vis) / static_cast<float>(span), st.itemHeight * 0.5f);
            float thumbY = listTop + 0.003f + (trackH - thumbH) * static_cast<float>(top - first) / static_cast<float>(std::max(1, span - vis));
            box(tx, thumbY, scrollW, thumbH, st.sunset1, st.sunset3, rect::Vertical, 0.004f);
        }

        // footer: a hairline, then what the selected item does
        box(x, fy, w, st.footerHeight, alpha(st.footerShade, 0), st.footerShade, rect::Vertical | rect::Bottom, r);
        box(x + st.padX, fy, w - 2 * st.padX, 0.0012f, alpha(st.footerLine, 0), st.footerLine, rect::Horizontal);
        std::string hint;
        if (onRail) {
            hint = Tr(keys_.rail);
        } else if (cur >= 0 && cur < n) {
            const Item& it = items[static_cast<std::size_t>(cur)];
            hint = it.hint;
            if (hint.empty()) {
                switch (it.kind) {
                case Item::Toggle: hint = Tr(keys_.toggle); break;
                case Item::Int: case Item::Float: case Item::Choice: hint = Tr(keys_.change); break;
                case Item::Submenu: hint = Tr(keys_.open); break;
                case Item::Button: hint = Tr(keys_.run); break;
                default: break;
                }
            }
            if (it.kind == Item::Choice && it.options.size() > 6)  // 2026-12-16: tell that Enter lists them all
                hint = Tr("Enter: see the whole list and pick (type to search)") + (it.hint.empty() ? "" : "  " + it.hint);
        }
        if (activeTab >= 0 && !onRail) hint += Tr("      Num 7 / 9  tabs");
        if (!hint.empty()) {
            const float room = w - 2 * st.padX;
            if (TextWidth(hint, st.hintScale, st.font, st) <= room) {
                text(hint, x + st.padX, mid(fy, st.footerHeight, st.hintScale), st.hintScale, st.font, st.hint, Align::Left);
            } else {  // 2026-12-21: a long hint on two smaller lines, not cut with "..."
                const float hs = st.hintScale * 0.86f, lh = hs * st.textHeight;
                std::size_t cut = 0;
                for (std::size_t sp = hint.find(' '); sp != std::string::npos; sp = hint.find(' ', sp + 1)) {
                    if (TextWidth(hint.substr(0, sp), hs, st.font, st) > room) break;
                    cut = sp;
                }
                if (!cut) cut = hint.size();
                const float y0 = fy + (st.footerHeight - 2.0f * lh) * 0.5f;
                text(hint.substr(0, cut), x + st.padX, y0, hs, st.font, st.hint, Align::Left);
                if (cut < hint.size())
                    text(FitText(hint.substr(cut + 1), room, hs, st.font, st), x + st.padX, y0 + lh, hs, st.font, st.hint, Align::Left);
            }
        }

        if (st.buttonBar) {  // the keys, like the game's own menus
            const float by = fy + st.footerHeight;
            box(x, by, w, st.barHeight, st.barTop, st.barBottom, rect::Vertical | rect::Bottom, r);
            const std::string keys = Tr(keys_.barSelect) + "      " + Tr(keys_.barBack) + "      " + Tr(keys_.barChange);
            const float ks = st.hintScale * 0.92f;
            text(FitText(keys, w - 2 * st.padX, ks, st.boldFont, st), x + w * 0.5f, mid(by, st.barHeight, ks), ks, st.boldFont,
                 st.barText, Align::Center);
        }
        // the glass edge over everything
        box(x, st.y, w, H, st.edgeTop, st.edgeBottom, rect::Outline, r);
        return out;
    }

private:
    struct Frame {
        const Page* page;
        int cursor;
        mutable int top = 0;  // scroll position, kept by ScrollTop
    };
    // The nearest selectable index from i in direction dir (wrapping), or i when the page has none.
    static int Settle(const Page& p, int i, int dir) {
        const auto& items = p.Items();
        int n = static_cast<int>(items.size());
        for (int k = 0; k < n; ++k) {
            int j = ((i + dir * k) % n + n) % n;
            if (items[static_cast<std::size_t>(j)].Selectable()) return j;
        }
        return i;
    }

    static void Changed(const Item& it) {
        if (it.onSelect) it.onSelect();
    }
    void Adjust(const Item& it, int dir) {
        switch (it.kind) {
        case Item::Toggle:
            if (it.flag) { *it.flag = !*it.flag; Changed(it); }
            break;
        case Item::Int:
            if (it.ival) { *it.ival = std::clamp(*it.ival + dir * it.istep, it.imin, it.imax); Changed(it); }
            break;
        case Item::Float:
            if (it.fval) { *it.fval = std::clamp(*it.fval + static_cast<float>(dir) * it.fstep, it.fmin, it.fmax); Changed(it); }
            break;
        case Item::Choice:
            if (it.ival && it.options.size() > 6) { OpenPick(it); break; }  // 2026-12-16 (Malu): a long list opens, no stepping
            if (it.ival && !it.options.empty()) {
                int m = static_cast<int>(it.options.size());
                *it.ival = ((*it.ival + dir) % m + m) % m;
                Changed(it);
            }
            break;
        case Item::Button:
            if (it.onSide) it.onSide(dir);
            break;
        case Item::Submenu:
            if (dir > 0) Activate(it);
            break;
        default: break;
        }
    }
    // The first row of the previous / next section of the current page (the tabs of the dock); wraps.
    void JumpSection(int dir) {
        Frame& f = stack_.back();
        const auto& items = f.page->Items();
        const int n = static_cast<int>(items.size());
        std::vector<int> starts;  // first index of each section ("before the first heading" counts as one)
        for (int i = 0; i < n; ++i)
            if (items[static_cast<std::size_t>(i)].kind == Item::Section || i == 0) starts.push_back(i);
        if (starts.size() < 2) return;
        int cur = 0;
        for (int k = 0; k < static_cast<int>(starts.size()); ++k)
            if (starts[static_cast<std::size_t>(k)] <= f.cursor) cur = k;
        const int m = static_cast<int>(starts.size());
        for (int step = 1; step < m; ++step) {
            const int k = ((cur + dir * step) % m + m) % m;
            const int s0 = starts[static_cast<std::size_t>(k)], s1 = k + 1 < m ? starts[static_cast<std::size_t>(k + 1)] : n;
            for (int i = s0; i < s1; ++i)
                if (items[static_cast<std::size_t>(i)].Selectable()) { f.cursor = i; f.top = 0; return; }
        }
    }
    void Activate(const Item& it) {
        switch (it.kind) {
        case Item::Button: Changed(it); break;
        case Item::Toggle: Adjust(it, +1); break;
        case Item::Submenu:
            if (it.onSelect) it.onSelect();  // fills the page before it opens (a weapon's parts page, 2026-12-11)
            if (it.page) stack_.push_back({it.page, it.page->Items().empty() ? 0 : Settle(*it.page, 0, +1)});
            break;
        case Item::Choice:  // a long list (outfits, items...): Select opens all its values on one searchable page
            if (it.ival && it.options.size() > 6) OpenPick(it);
            break;
        default: break;  // sliders change with Left/Right
        }
    }
    std::unique_ptr<Page> pick_;  // the page a long list was opened on
    void OpenPick(const Item& it) {
        pick_ = std::make_unique<Page>(it.label);
        pick_->Searchable();
        int* iv = it.ival;
        const int cur = std::clamp(*iv, 0, static_cast<int>(it.options.size()) - 1);
        for (std::size_t k = 0; k < it.options.size(); ++k) {
            pick_->Button(it.options[k], [this, iv, k, cb = it.onSelect, pk = it.onPick] {
                *iv = static_cast<int>(k);
                if (cb) cb();
                if (pk) pk();
                if (stack_.size() > 1 && stack_.back().page == pick_.get()) stack_.pop_back();
            });
            if (static_cast<int>(k) == cur) pick_->Tag("*", Color{120, 230, 160, 255});
            if (it.optionImage) pick_->Image(it.optionImage(static_cast<int>(k)));
        }
        stack_.push_back({pick_.get(), cur});
    }

    // Opens the root cursor's page (the dock never shows the root list itself).
    void EnterRoot() {
        Frame& f = stack_.back();
        const auto& items = f.page->Items();
        if (items.empty()) return;
        f.cursor = Settle(*f.page, std::clamp(f.cursor, 0, static_cast<int>(items.size()) - 1), +1);
        const Item& it = items[static_cast<std::size_t>(f.cursor)];
        if (it.kind == Item::Submenu && it.page) Activate(it);
    }

    std::vector<std::unique_ptr<Page>> pages_;
    std::vector<Frame> stack_;
    bool open_ = false, dock_ = false, tabs_ = false;
    KeyNames keys_;
};

// Virtual-key codes (winuser.h values; spelled out so this header needs no <windows.h>).
// Every platform delivers keys as these codes: on PS5 the runtime maps the pad to them
// (R3+L1 -> F4, d-pad -> arrows, Cross -> Return, Circle -> Back, see platforms/ps5/README.md).
namespace vk {
inline constexpr std::uint32_t Back = 0x08, Tab = 0x09, Return = 0x0D, PageUp = 0x21, PageDown = 0x22, Left = 0x25, Up = 0x26,
                               Right = 0x27, Down = 0x28, Q = 'Q', E = 'E';
inline constexpr std::uint32_t Numpad0 = 0x60, Numpad1 = 0x61, Numpad7 = 0x67, Numpad2 = 0x62, Numpad3 = 0x63, Numpad4 = 0x64, Numpad5 = 0x65,
                               Numpad6 = 0x66, Numpad8 = 0x68, Numpad9 = 0x69, F4 = 0x73;
}  // namespace vk

struct KeyMap {
    std::vector<std::uint32_t> open{vk::F4};
    std::vector<std::uint32_t> up{vk::Numpad8, vk::Up}, down{vk::Numpad2, vk::Down};
    std::vector<std::uint32_t> left{vk::Numpad4, vk::Left}, right{vk::Numpad6, vk::Right};
    std::vector<std::uint32_t> select{vk::Numpad5, vk::Return}, back{vk::Numpad0, vk::Back};
    std::vector<std::uint32_t> tabPrev{vk::Numpad7, vk::PageUp}, tabNext{vk::Numpad9, vk::PageDown}, rail{vk::Numpad1, vk::Tab};

    Action Map(std::uint32_t key) const {
        auto has = [key](const std::vector<std::uint32_t>& v) { return std::find(v.begin(), v.end(), key) != v.end(); };
        if (has(open)) return Action::Open;
        if (has(up)) return Action::Up;
        if (has(down)) return Action::Down;
        if (has(left)) return Action::Left;
        if (has(right)) return Action::Right;
        if (has(select)) return Action::Select;
        if (has(back)) return Action::Back;
        if (has(tabPrev)) return Action::TabPrev;
        if (has(tabNext)) return Action::TabNext;
        if (has(rail)) return Action::Rail;
        return Action::None;
    }
};

// Thread-safe: OnKey runs on the game window's thread, Pop on the script fiber.
// Controller buttons (XInput's bit layout) to menu actions. RB + D-pad left opens and closes the menu;
// while it is open the D-pad moves (held, it repeats), A selects, B goes back, LB / RB (tapped) change tab
// where a page has tabs, and Y goes back to the main menu.
namespace pad {
inline constexpr std::uint16_t Up = 0x0001, Down = 0x0002, Left = 0x0004, Right = 0x0008, LB = 0x0100, RB = 0x0200,
                               A = 0x1000, B = 0x2000, X = 0x4000, Y = 0x8000;
}
// Sony pads read as raw HID input reports (no XInput without Steam Input or DS4Windows), turned into the XInput
// bits above: Cross A, Circle B, Square X, Triangle Y, L1 LB, R1 RB, the D-pad. 0 for a report it doesn't know.
// DualShock 4 (PS4): USB / short Bluetooth report 0x01 (buttons at 5, 6), full Bluetooth 0x11 (at 7, 8).
// DualSense (PS5): USB report 0x01 (buttons at 8, 9), Bluetooth 0x31 (at 9, 10), short Bluetooth 0x01 (at 5, 6).
inline std::uint16_t SonyButtons(const std::uint8_t* r, std::size_t n, bool dualSense) {
    if (!r || n < 10) return 0;
    std::size_t b = 0;
    if (r[0] == 0x11 && !dualSense) b = 7;
    else if (r[0] == 0x31 && dualSense) b = 9;
    else if (r[0] == 0x01) b = dualSense && n >= 64 ? 8 : 5;
    else return 0;
    if (b + 1 >= n) return 0;
    const std::uint8_t face = r[b], sh = r[b + 1];
    std::uint16_t out = 0;
    switch (face & 0x0F) {  // the hat: 0 up, clockwise to 7 up-left, 8 none
    case 0: out |= pad::Up; break;
    case 1: out |= pad::Up | pad::Right; break;
    case 2: out |= pad::Right; break;
    case 3: out |= pad::Down | pad::Right; break;
    case 4: out |= pad::Down; break;
    case 5: out |= pad::Down | pad::Left; break;
    case 6: out |= pad::Left; break;
    case 7: out |= pad::Up | pad::Left; break;
    default: break;
    }
    if (face & 0x10) out |= pad::X;   // Square
    if (face & 0x20) out |= pad::A;   // Cross
    if (face & 0x40) out |= pad::B;   // Circle
    if (face & 0x80) out |= pad::Y;   // Triangle
    if (sh & 0x01) out |= pad::LB;    // L1
    if (sh & 0x02) out |= pad::RB;    // R1
    return out;
}

class PadInput {
public:
    static constexpr std::uint32_t kDelayMs = 260, kRepeatMs = 65;  // 2026-12-10: quicker; at a low frame rate the
                                                                     // repeats a frame missed are caught up (up to 3)
    // One poll: the buttons held now. Appends what they mean to `out`.
    void Update(std::uint16_t buttons, std::uint32_t nowMs, bool menuOpen, std::vector<Action>& out) {
        const std::uint16_t pressed = static_cast<std::uint16_t>(buttons & ~prev_);
        prev_ = buttons;
        const std::uint16_t dirs = static_cast<std::uint16_t>(buttons & (pad::Up | pad::Down | pad::Left | pad::Right));
        const std::uint16_t released = static_cast<std::uint16_t>(prevHeld_ & ~buttons);
        prevHeld_ = buttons;
        if (pressed & pad::RB) rbCombo_ = false;
        if ((buttons & pad::RB) && (pressed & pad::Left)) {
            rbCombo_ = true;
            out.push_back(Action::Open);
            held_ = dirs;  // the D-pad still down after the combo does nothing until released
            next_ = UINT32_MAX;
            return;
        }
        if ((buttons & pad::RB) && (pressed & ~pad::RB)) rbCombo_ = true;  // RB was a modifier, not a tap
        if (!menuOpen || (buttons & pad::RB)) {
            held_ = dirs;
            next_ = UINT32_MAX;
            return;
        }
        if ((released & pad::RB) && !rbCombo_ && menuOpen) out.push_back(Action::TabNext);  // RB tapped alone
        if (pressed & pad::A) out.push_back(Action::Select);
        if (pressed & pad::B) out.push_back(Action::Back);
        if (pressed & pad::LB) out.push_back(Action::TabPrev);
        if (pressed & pad::Y) out.push_back(Action::Rail);
        if (dirs != held_) {
            held_ = dirs;
            if (dirs) {
                out.push_back(Dir(dirs));
                next_ = nowMs + kDelayMs;
            }
        } else if (dirs && nowMs >= next_) {
            int n = 0;
            while (nowMs >= next_ && n < 3) {
                out.push_back(Dir(dirs));
                next_ += kRepeatMs;
                ++n;
            }
            if (nowMs >= next_) next_ = nowMs + kRepeatMs;
        }
    }
    bool AnyHeld() const { return prev_ != 0; }

private:
    static Action Dir(std::uint16_t d) {
        if (d & pad::Up) return Action::Up;
        if (d & pad::Down) return Action::Down;
        if (d & pad::Left) return Action::Left;
        return Action::Right;
    }
    std::uint16_t prev_ = 0, held_ = 0, prevHeld_ = 0;
    bool rbCombo_ = false;
    std::uint32_t next_ = UINT32_MAX;
};

class InputQueue {
public:
    explicit InputQueue(KeyMap map = {}) : map_(std::move(map)) {}

    // Signature matches shvi_keyboard_fn: api->keyboard_register(&InputQueue::OnKey, &queue).
    static void OnKey(std::uint32_t key, int isDown, void* user) {
        auto* q = static_cast<InputQueue*>(user);
        if (!q) return;
        // The open key counts once per press: Windows repeats a held key ~30 times a second, and each repeat flipped
        // the menu open and shut (chiev-vi#4: the menu flickered for 4 s while F4 was held).
        const bool isOpenKey = q->map_.Map(key) == Action::Open || (key && key == q->extraOpen_.load(std::memory_order_relaxed));
        if (isOpenKey) {
            // A key-up lost while the game was in the background must not leave the key "held" for good: with no
            // repeat for half a second, the next key-down is a new press.
            const long long now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
            const long long last = q->openLastDown_.load(std::memory_order_relaxed);
            const bool was = q->openHeld_.exchange(isDown != 0, std::memory_order_relaxed);
            if (!isDown) return;
            q->openLastDown_.store(now, std::memory_order_relaxed);
            if (was && now - last < 500) return;
        }
        // Select and Back count once per press too: a held Numpad 5 ran a button again at every Windows repeat (one
        // press saved four car looks, 2026-12-13). The moving keys keep their repeat, to scroll.
        if (const Action once = q->map_.Map(key); (once == Action::Select || once == Action::Back) && key < 256) {
            const long long now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
            const bool was = q->onceHeld_[key].exchange(isDown != 0, std::memory_order_relaxed);
            if (!isDown) return;
            const long long last = q->onceLastDown_[key].exchange(now, std::memory_order_relaxed);
            if (was && now - last < 500) return;  // a repeat (a key-up lost in the background frees it after 0.5 s)
        }
        if (!isDown) return;
        // letters, top-row digits and space also go to the typed-text queue (Menu::Type)
        char ch = 0;
        if (key >= 'A' && key <= 'Z') ch = static_cast<char>(key - 'A' + 'a');
        else if (key >= '0' && key <= '9') ch = static_cast<char>(key);
        else if (key == 0x20) ch = ' ';
        Action a = q->map_.Map(key);
        // a second open key chosen by the player (trainer_settings.txt menu_key), as well as the map's
        if (a == Action::None && key && key == q->extraOpen_.load(std::memory_order_relaxed)) a = Action::Open;
        // on a page with a search the numpad keeps moving the menu (Numpad 0 goes back): digits are typed with the
        // keyboard's top row. Backspace erases the last typed letter (Menu::Type '\b')
        if (key == 0x08 && q->typing_.load(std::memory_order_relaxed)) {
            ch = '\b';
            a = Action::None;
        }
        std::lock_guard lock(q->mu_);
        if (ch && q->chars_.size() < 64) q->chars_.push_back(ch);
        if (a != Action::None && q->pending_.size() < 64) q->pending_.push_back(a);  // bounded: a stalled script can't grow it
    }
    // Set each frame by the script: true while the open page has a search (Menu::Searching).
    void SetTyping(bool on) { typing_.store(on, std::memory_order_relaxed); }

    // Another key that opens and closes the menu (0: none). Safe from any thread.
    void SetExtraOpenKey(std::uint32_t key) { extraOpen_.store(key, std::memory_order_relaxed); }
    // The next typed character, or 0.
    char PopChar() {
        std::lock_guard lock(mu_);
        if (chars_.empty()) return 0;
        char c = chars_.front();
        chars_.pop_front();
        return c;
    }

    Action Pop() {
        std::lock_guard lock(mu_);
        if (pending_.empty()) return Action::None;
        Action a = pending_.front();
        pending_.pop_front();
        return a;
    }

private:
    KeyMap map_;
    std::mutex mu_;
    std::deque<Action> pending_;
    std::deque<char> chars_;
    std::atomic<bool> typing_{false}, openHeld_{false};
    std::atomic<long long> openLastDown_{0};
    std::atomic<bool> onceHeld_[256]{};
    std::atomic<long long> onceLastDown_[256]{};
    std::atomic<std::uint32_t> extraOpen_{0};
};

}  // namespace shvi::ui
