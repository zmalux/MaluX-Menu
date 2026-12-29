// The Pride, MiMi, Yoru and Pride Night themes' own dressing (2026-12-21): a painted panel, shapes drifting in the banner,
// in the panel and around the menu, a living light on the selected row, and the menu's sounds.
// The pictures are made by tools/theme_art/make_theme_art.py; one that is missing is left out. The sounds are computed
// here when first needed: no sound files.
#pragma once
#include <shvi/ui.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace decor {

using shvi::ui::Color;
using shvi::ui::DrawCmd;
using shvi::ui::Style;

inline bool Themed(int theme) { return theme >= 1 && theme <= 4; }  // 1 Pride, 2 MiMi, 3 Yoru, 4 Pride Night

inline DrawCmd Shape(const char* rel, float cx, float cy, float h, float aspect, Color c, float a) {
    DrawCmd d;
    d.kind = DrawCmd::Image;
    d.text = rel;
    d.fit = 0;
    d.h = h, d.w = h / aspect;
    d.x = cx - d.w * 0.5f, d.y = cy - d.h * 0.5f;
    d.color = c;
    d.color.a = static_cast<std::uint8_t>(std::clamp(a, 0.0f, 255.0f));
    return d;
}
// A number 0..1 that is the same for the same i (each shape's lane, size and speed).
inline float Rnd(std::uint32_t i) {
    i = (i ^ 61u) ^ (i >> 16);
    i *= 9u;
    i ^= i >> 4;
    i *= 0x27d4eb2du;
    i ^= i >> 15;
    return static_cast<float>(i & 0xFFFFu) / 65535.0f;
}

struct Look {
    const char* shapes[2];
    Color tint[3];
};
inline Look LookOf(int theme) {
    switch (theme) {
    case 2: return {{"themes/paw", "themes/heart"}, {{176, 108, 66, 255}, {236, 150, 74, 255}, {232, 128, 112, 255}}};
    case 3: return {{"themes/petal", "themes/petal"}, {{205, 30, 45, 255}, {232, 96, 108, 255}, {150, 16, 30, 255}}};
    default: return {{"themes/heart", "themes/sparkle"}, {{244, 130, 192, 255}, {170, 126, 244, 255}, {104, 182, 250, 255}}};
    }
}

// Fills what the glass layout draws for a theme this frame. `has` tells whether a picture is installed; `pick` is when
// the cursor last moved (the light runs over the selected row then, and again every few seconds).
template <class Has>
void Dress(Style& s, int theme, std::uint32_t now, std::uint32_t pick, float k, Has&& has) {
    s.panelArt.clear();
    s.bannerArt.clear();
    s.panelImage.clear();
    s.pillImage.clear();
    s.markImage.clear();
    s.bannerImage.clear();
    s.shine = -1.0f;
    const float t = static_cast<float>(now % 3600000u) * 0.001f, bh = s.headerHeight;
    static const char* const kBanner[5] = {"themes/watch_banner", "themes/pride_banner", "themes/mimi_banner", "themes/yoru_banner", "themes/night_banner"};
    const bool scene = theme >= 0 && theme <= 4 && has((std::string(kBanner[theme]) + "_0").c_str());
    if (scene) {  // a painted scene behind the name, whose shadow is stronger over it
        s.bannerImage = kBanner[theme];
        s.bannerTiles = 3;
        static const char* const kWide[5] = {"themes/watch_wide", "themes/pride_wide", "themes/mimi_wide", "themes/yoru_wide", "themes/night_wide"};
        if (s.sidebar && has((std::string(kWide[theme]) + "_5").c_str())) s.bannerImage = kWide[theme], s.bannerTiles = 6;  // the window's long banner
        s.titleShadow.a = theme == 0 ? 120 : 210;  // Watch Dogs: a cyan one, kept light
        if (theme == 0)  // Watch Dogs: a scan line of light crossing the city now and then
            if (const float f = std::fmod(t, 5.0f) / 1.4f; f < 1.0f)
                for (int side = 0; side < 2; ++side) {
                    DrawCmd d;
                    const float w = s.width * 0.07f, a = 90.0f * std::min(1.0f, std::min(f, 1.0f - f) * 6.0f);
                    d.x = s.x + s.width * 0.04f + (s.width * 0.92f - 2.0f * w) * f + w * static_cast<float>(side), d.y = s.y;
                    d.w = w, d.h = bh;
                    d.gradient = true;
                    const Color on{0, 220, 255, static_cast<std::uint8_t>(a)}, off{0, 220, 255, 0};
                    d.color = side ? on : off, d.color2 = side ? off : on;
                    s.bannerArt.push_back(d);
                }
    }
    if (!Themed(theme)) return;
    const Look lk = LookOf(theme);

    static const char* const kPanel[5] = {"", "themes/pride_bg", "themes/mimi_bg", "themes/yoru_bg", "themes/night_bg"};
    if (has(kPanel[theme])) s.panelImage = kPanel[theme];
    if (const std::string wide = std::string(kPanel[theme]) + "_wide"; s.sidebar && has(wide.c_str())) s.panelImage = wide;

    // the selected row: a slow breathing glow, a light crossing it, and the theme's mark beside it
    const std::uint32_t since = now - pick;
    const std::uint32_t phase = since < 520u ? since : (since - 520u) % 4200u - (4200u - 900u);  // again every 4.2 s
    if (since < 520u) s.shine = static_cast<float>(since) / 520.0f;
    else if (phase < 900u) s.shine = static_cast<float>(phase) / 900.0f;
    const float breathe = 0.5f + 0.5f * std::sin(t * 2.6f);
    s.glow.a = static_cast<std::uint8_t>(std::min(255.0f, static_cast<float>(s.glow.a) * (0.9f + 0.8f * breathe)));
    if (has(lk.shapes[0])) {
        s.markImage = lk.shapes[0];
        s.markColor = lk.tint[0];
        s.markSize = 0.62f + 0.07f * breathe;
    }
    if (theme == 3 && has("themes/brush")) {  // Yoru: the selected row is a brush stroke, with no round glow under it
        s.pillImage = "themes/brush";
        s.glow.a = 0;
    }

    // over the scene: a wandering light and small shapes drifting across
    if (theme == 3) {
        if (!scene && has("themes/sun"))  // the scene has its own
            s.bannerArt.push_back(Shape("themes/sun", s.x + s.width * 0.5f, s.y + bh * 0.5f, bh * 0.92f, s.aspect, {214, 34, 48, 255}, 235.0f));
    } else if (has("themes/glow")) {
        const float gx = s.x + s.width * (0.5f + 0.34f * std::sin(t * 0.45f));  // a light wandering behind the name
        s.bannerArt.push_back(Shape("themes/glow", gx, s.y + bh * 0.5f, bh * 0.98f, s.aspect, {255, 255, 255, 255}, scene ? 60.0f : 120.0f));
    }
    for (std::uint32_t i = 0; i < (s.sidebar ? 12u : scene ? 6u : 9u); ++i) {
        const char* rel = lk.shapes[i % 2u];
        if (!has(rel)) continue;
        const float speed = 0.018f + 0.020f * Rnd(i + 11u);
        const float f = std::fmod(Rnd(i) + t * speed, 1.0f), h = bh * (0.16f + 0.16f * Rnd(i + 31u));
        const float cx = s.x + s.width * (0.04f + 0.92f * f);
        const float cy = s.y + bh * (0.22f + 0.56f * Rnd(i + 51u)) + bh * 0.06f * std::sin(t * 1.3f + static_cast<float>(i));
        const float twinkle = 0.55f + 0.45f * std::sin(t * (1.4f + Rnd(i + 71u)) + static_cast<float>(i) * 2.1f);
        const float edge = std::min(1.0f, std::min(f, 1.0f - f) * 8.0f);
        const Color c = theme == 3 ? Color{232, 70, 84, 255} : Color{255, 255, 255, 255};
        s.bannerArt.push_back(Shape(rel, cx, cy, h, s.aspect, c, 150.0f * twinkle * edge));
    }

    // in the panel, behind the rows: faint, so the text stays easy to read
    const float top = s.y + bh, span = s.sidebar ? s.sideHeight - bh : std::min(0.72f * k, 0.98f - top);
    for (std::uint32_t i = 0; i < (s.sidebar ? 14u : 8u); ++i) {
        const char* rel = lk.shapes[(i + 1u) % 2u];
        if (!has(rel)) continue;
        const float period = 15.0f + 10.0f * Rnd(i + 101u);
        float f = std::fmod(Rnd(i + 111u) + t / period, 1.0f);
        const float fade = std::min(1.0f, std::min(f, 1.0f - f) * 6.0f);
        if (theme != 3) f = 1.0f - f;  // petals fall, the rest rises
        const float h = (0.018f + 0.022f * Rnd(i + 121u)) * k;
        const float cx = s.x + s.width * (0.07f + 0.86f * Rnd(i + 131u)) + 0.010f * k * std::sin(t * 0.7f + static_cast<float>(i) * 1.7f);
        s.panelArt.push_back(Shape(rel, cx, top + span * f, h, s.aspect, lk.tint[i % 3u], (theme == 4 ? 60.0f : 46.0f) * fade));
    }
}

// Around the menu, behind it: hearts and sparkles rising, paws, or petals blown across. `draw` takes each DrawCmd.
template <class Has, class Draw>
void Around(const Style& s, int theme, std::uint32_t now, float k, Has&& has, Draw&& draw) {
    if (!Themed(theme)) return;
    const Look lk = LookOf(theme);
    const float t = static_cast<float>(now % 3600000u) * 0.001f;
    const float top = std::max(0.0f, s.y - 0.10f * k), bottom = std::min(1.0f, s.y + 0.80f * k);
    const std::uint32_t count = theme == 2 ? 6u : 12u;  // MiMi has her bones too
    for (std::uint32_t i = 0; i < count; ++i) {
        const char* rel = lk.shapes[i % 2u];
        if (!has(rel)) continue;
        const float period = 8.0f + 7.0f * Rnd(i + 201u);
        const float f = std::fmod(Rnd(i + 211u) + t / period, 1.0f);
        const float fade = std::min(1.0f, std::min(f, 1.0f - f) * 6.0f);
        const float h = (0.016f + 0.020f * Rnd(i + 221u)) * k;
        const bool left = i % 2u == 0u;
        const float lane = left ? -0.02f - 0.17f * Rnd(i + 231u) : 1.01f + 0.08f * Rnd(i + 231u);
        float cx = s.x + s.width * lane + 0.008f * k * std::sin(t * 1.1f + static_cast<float>(i) * 1.9f);
        float cy = bottom - (bottom - top) * f;
        if (theme == 3) cx += s.width * 0.10f * (0.5f - f), cy = top + (bottom - top) * f;
        const float twinkle = i % 2u ? 0.65f + 0.35f * std::sin(t * 3.0f + static_cast<float>(i)) : 1.0f;
        draw(Shape(rel, cx, cy, h, s.aspect, lk.tint[i % 3u], 215.0f * fade * twinkle));
    }
}

// Something was picked (`since` ms ago) at x, y: the theme's shapes burst out of the row, over the menu.
template <class Has, class Draw>
void Burst(int theme, std::uint32_t since, std::uint32_t seed, float x, float y, float aspect, float k, Has&& has, Draw&& draw) {
    constexpr std::uint32_t kLife = 750;
    if (since >= kLife || theme < 0 || theme > 4) return;
    const Look lk = LookOf(theme);
    const float t = static_cast<float>(since) * 0.001f, f = static_cast<float>(since) / static_cast<float>(kLife);
    for (std::uint32_t i = 0; i < 12; ++i) {
        const std::uint32_t id = seed * 31u + i;
        const float ang = -2.9f + 2.6f * Rnd(id), speed = (0.10f + 0.16f * Rnd(id + 7u)) * k;
        const float px = x + std::cos(ang) * speed * t * 1.5f / aspect * 1.6f, py = y + std::sin(ang) * speed * t * 1.6f + 0.22f * k * t * t;
        const float h = (0.014f + 0.016f * Rnd(id + 13u)) * k * std::min(1.0f, t / 0.07f) * (1.0f - 0.35f * f);
        const float a = 255.0f * std::min(1.0f, (1.0f - f) * 2.2f);
        if (theme == 0) {  // Watch Dogs: broken pixels
            DrawCmd d;
            d.h = h * 0.45f, d.w = h * (0.5f + 1.2f * Rnd(id + 17u)) / aspect;
            d.x = px, d.y = py;
            d.color = i % 2u ? Color{255, 0, 160, 255} : Color{0, 220, 255, 255};
            d.color.a = static_cast<std::uint8_t>(a);
            draw(d);
            continue;
        }
        const bool kiss = (theme == 1 || theme == 4) && i % 3u == 0u && has("themes/kiss");
        const char* rel = kiss ? "themes/kiss" : lk.shapes[i % 2u];
        if (has(rel)) draw(Shape(rel, px, py, kiss ? h * 1.25f : h, aspect, kiss ? Color{255, 74, 140, 255} : lk.tint[i % 3u], a));
    }
}

// Behind the mouse's arrow, over the menu: the theme's shapes where it was a moment ago, smaller and fainter the older
// (Watch Dogs: pixels). Nothing while it rests.
class Trail {
public:
    template <class Has, class Draw>
    void Step(int theme, std::uint32_t now, float x, float y, float aspect, float k, Has&& has, Draw&& draw) {
        if (dots_.empty() || std::hypot((x - lastX_) * aspect, y - lastY_) > 0.022f * k) {
            if (!dots_.empty() || lastX_ >= 0) dots_.push_back({x, y, now, count_++});
            lastX_ = x, lastY_ = y;
        }
        while (!dots_.empty() && (now - dots_.front().at > kLife || dots_.size() > 14)) dots_.erase(dots_.begin());
        const Look lk = LookOf(theme);
        for (const Dot& d : dots_) {
            const float f = static_cast<float>(now - d.at) / static_cast<float>(kLife), h = (0.017f - 0.008f * f) * k, a = 190.0f * (1.0f - f);
            const float cx = d.x + (Rnd(d.id) - 0.5f) * 0.008f * k, cy = d.y + 0.012f * k + 0.030f * k * f * (theme == 3 ? 1.0f : 0.5f);
            if (theme == 0) {
                DrawCmd p;
                p.h = h * 0.45f, p.w = h * (0.4f + 0.8f * Rnd(d.id + 3u)) / aspect;
                p.x = cx, p.y = cy;
                p.color = d.id % 2u ? Color{255, 0, 160, 255} : Color{0, 220, 255, 255};
                p.color.a = static_cast<std::uint8_t>(a);
                draw(p);
            } else if (has(lk.shapes[d.id % 2u])) {
                draw(Shape(lk.shapes[d.id % 2u], cx, cy, h, aspect, lk.tint[d.id % 3u], a));
            }
        }
    }
    void Clear() { dots_.clear(), lastX_ = -1; }
    std::size_t Size() const { return dots_.size(); }

private:
    static constexpr std::uint32_t kLife = 520;
    struct Dot { float x, y; std::uint32_t at, id; };
    std::vector<Dot> dots_;
    float lastX_ = -1, lastY_ = -1;
    std::uint32_t count_ = 0;
};

// The theme's own mouse pointer (themes/<name>_cursor; _cursor_on over something a click works on), a little smaller while
// the button is down. The host puts it where the mouse is; without the picture the host draws its plain arrow.
inline constexpr float kPointerTip = 0.14f;  // where the tip is in the picture, from its top left (make_cursors.py)
template <class Has>
inline bool PointerPicture(int theme, bool over, bool down, float aspect, float k, Has&& has, DrawCmd* out) {
    static const char* const kName[5] = {"themes/watch_cursor", "themes/pride_cursor", "themes/mimi_cursor", "themes/yoru_cursor", "themes/night_cursor"};
    static const char* const kOver[5] = {"themes/watch_cursor_on", "themes/pride_cursor_on", "themes/mimi_cursor_on", "themes/yoru_cursor_on",
                                         "themes/night_cursor_on"};
    const int t = std::clamp(theme, 0, 4);
    const char* name = over && has(kOver[t]) ? kOver[t] : kName[t];
    if (!has(name)) return false;
    DrawCmd d;
    d.kind = DrawCmd::Image;
    d.text = name;
    d.fit = 3;
    d.h = 0.050f * std::clamp(k, 0.8f, 1.3f) * (down ? 0.88f : 1.0f);
    d.w = d.h / aspect;
    d.x = -d.w * kPointerTip, d.y = -d.h * kPointerTip;
    d.color = {255, 255, 255, 255};
    *out = d;
    return true;
}

// ------------------------------------------------------------------ sounds

enum class Sfx { Move, Change, Select, Off, Back, Open, Close };
inline constexpr int kSfxCount = 7;
inline constexpr int kRate = 44100;
inline bool HasSounds(int theme) { return theme >= 0 && theme <= 4; }

// The instruments. Each adds its sound to `mix` at `at` seconds; everything is computed, no recording is used.
class Band {
public:
    std::vector<float> mix;

    // A small voice: a buzz with the mouth's resonances moving from closed (m) to open (a) and round again (u), which is
    // what a mew is. f0, f1, f2: the pitch at the start, the middle and the end; trill: the "rr" in "mrrp".
    void Mew(float at, float len, float f0, float f1, float f2, float gain, float trill = 0.0f, float open = 1.0f) {
        Add(at, len, [&, phase = 0.0f](float t) mutable {
            const float u = t / len, up = std::min(1.0f, u / 0.38f), down = std::clamp((u - 0.38f) / 0.62f, 0.0f, 1.0f);
            const float f = (f0 + (f1 - f0) * Ease(up) + (f2 - f1) * Ease(down)) * (1.0f + 0.012f * std::sin(t * 38.0f));
            phase += f / kRate;
            const float mouth = open * Ease(up) * (1.0f - 0.75f * Ease(down));
            const float r1 = 480.0f + 720.0f * mouth, r2 = 2300.0f - 500.0f * mouth - 700.0f * down, r3 = 3500.0f;
            float v = 0.0f;
            for (int n = 1; n <= 9 && f * static_cast<float>(n) < 7500.0f; ++n) {
                const float h = f * static_cast<float>(n);
                const float amp = Res(h, r1, 260.0f) + (0.20f + 0.50f * mouth) * Res(h, r2, 420.0f) + 0.16f * mouth * Res(h, r3, 700.0f) + (n == 1 ? 0.30f : 0.0f);
                v += amp * std::sin(6.2831853f * phase * static_cast<float>(n)) / std::pow(static_cast<float>(n), 0.55f);
            }
            const float body = std::min(1.0f, t / 0.020f) * std::min(1.0f, (len - t) / (len * 0.45f)) * (0.45f + 0.55f * mouth);
            const float rr = 1.0f - trill * (0.5f + 0.5f * std::sin(6.2831853f * 27.0f * t)) * (1.0f - 0.6f * down);
            return gain * v * body * rr;
        });
    }
    // "chu": lips drawing in air, then letting go with a pop.
    void Kiss(float at, float gain) {
        float lo = 0.0f, band = 0.0f;
        Add(at, 0.075f, [&, i = 0u](float t) mutable {
            const float u = t / 0.075f, cut = 2.0f * std::sin(3.14159f * (1500.0f + 2600.0f * u) / kRate);
            const float n = Rnd(++i + 4001u) * 2.0f - 1.0f;
            lo += cut * band;
            band += cut * (n - lo - 0.55f * band);
            return gain * 0.55f * band * u * u * std::min(1.0f, (0.075f - t) / 0.004f);
        });
        Add(at + 0.072f, 0.060f, [&, phase = 0.0f](float t) mutable {
            phase += (620.0f + 1500.0f * std::min(1.0f, t / 0.028f)) / kRate;
            return gain * std::sin(6.2831853f * phase) * std::exp(-t * 62.0f) * std::min(1.0f, t / 0.0015f);
        });
    }
    // A bubble: a short round tone that jumps up.
    void Pop(float at, float f, float gain) {
        Add(at, 0.075f, [&, phase = 0.0f](float t) mutable {
            phase += f * (0.72f + 0.55f * std::min(1.0f, t / 0.035f)) / kRate;
            return gain * std::sin(6.2831853f * phase) * std::exp(-t * 46.0f) * std::min(1.0f, t / 0.002f);
        });
    }
    void Bell(float at, float len, float f, float gain) {
        Add(at, len, [&](float t) {
            const float w = 6.2831853f * f * t;
            return gain * std::min(1.0f, t / 0.003f) * std::min(1.0f, (len - t) / 0.05f) *
                   (0.72f * std::sin(w) * std::exp(-t * 10.0f) + 0.24f * std::sin(w * 2.0f) * std::exp(-t * 16.0f) + 0.10f * std::sin(w * 3.01f) * std::exp(-t * 28.0f));
        });
    }
    void Wood(float at, float f, float gain) {
        Add(at, 0.24f, [&](float t) {
            const float w = 6.2831853f * f * t;
            return gain * std::min(1.0f, t / 0.002f) * std::min(1.0f, (0.24f - t) / 0.05f) *
                   (std::sin(w) * std::exp(-t * 17.0f) + 0.32f * std::sin(w * 3.93f) * std::exp(-t * 50.0f));
        });
    }
    // A purr: breath through a slow flutter.
    void Purr(float at, float len, float gain) {
        float lo = 0.0f, lo2 = 0.0f;
        Add(at, len, [&, i = 0u](float t) mutable {
            const float n = Rnd(++i + 9001u) * 2.0f - 1.0f;
            lo += 0.075f * (n - lo);
            lo2 += 0.075f * (lo - lo2);
            const float beat = std::pow(0.5f + 0.5f * std::sin(6.2831853f * 24.0f * t), 2.0f);
            return gain * (5.0f * lo2 + 0.35f * std::sin(6.2831853f * 118.0f * t)) * beat * std::sin(3.14159f * t / len);
        });
    }
    // A plucked string (Karplus-Strong): noise that settles into the note.
    void Koto(float at, float len, float f, float gain, float damp = 0.4985f) {
        std::vector<float> s(static_cast<std::size_t>(kRate / f));
        for (std::size_t i = 0; i < s.size(); ++i) s[i] = Rnd(static_cast<std::uint32_t>(i) + 977u) * 2.0f - 1.0f;
        for (int soft = 0; soft < 2; ++soft)
            for (std::size_t i = 1; i < s.size(); ++i) s[i] = 0.5f * (s[i] + s[i - 1]);
        Add(at, len, [&, i = std::size_t{0}](float t) mutable {
            const std::size_t p = i++ % s.size();
            const float v = s[p];
            s[p] = damp * (s[p] + s[(p + 1) % s.size()]);
            return gain * 1.5f * v * std::min(1.0f, t / 0.002f) * std::min(1.0f, (len - t) / 0.06f);
        });
    }
    void Drum(float at, float gain) {
        Add(at, 0.30f, [&, phase = 0.0f, i = 0u](float t) mutable {
            phase += (78.0f + 95.0f * std::exp(-t * 34.0f)) / kRate;
            const float hit = (Rnd(++i + 5003u) * 2.0f - 1.0f) * std::exp(-t * 170.0f) * 0.35f;
            return gain * (std::sin(6.2831853f * phase) * std::exp(-t * 13.0f) + 0.30f * std::sin(6.2831853f * phase * 2.3f) * std::exp(-t * 26.0f) + hit) *
                   std::min(1.0f, t / 0.0015f) * std::min(1.0f, (0.30f - t) / 0.05f);
        });
    }
    // A brush drawn over paper.
    void Brush(float at, float len, float gain) {
        float lo = 0.0f, band = 0.0f;
        Add(at, len, [&, i = 0u](float t) mutable {
            const float u = t / len, cut = 2.0f * std::sin(3.14159f * (3400.0f - 1900.0f * u) / kRate);
            const float n = Rnd(++i + 7001u) * 2.0f - 1.0f;
            lo += cut * band;
            band += cut * (n - lo - 0.9f * band);
            return gain * 0.8f * band * std::pow(std::sin(3.14159f * std::pow(u, 0.6f)), 1.5f);
        });
    }
    // A computer: a hollow tone gliding from f to g in steps.
    void Bit(float at, float len, float f, float g, float gain) {
        Add(at, len, [&, phase = 0.0f](float t) mutable {
            const float u = std::floor(t / len * 6.0f) / 5.0f;
            phase += (f + (g - f) * std::min(1.0f, u)) / kRate;
            const float w = 6.2831853f * phase;
            return gain * (std::sin(w) + 0.33f * std::sin(w * 3.0f) + 0.16f * std::sin(w * 5.0f)) * std::min(1.0f, t / 0.002f) * std::min(1.0f, (len - t) / 0.012f) *
                   std::exp(-t * 7.0f);
        });
    }
    void Glitch(float at, int cuts, float gain, std::uint32_t seed) {
        for (int c = 0; c < cuts; ++c) Bit(at + 0.021f * static_cast<float>(c), 0.019f, 500.0f + 2600.0f * Rnd(seed + static_cast<std::uint32_t>(c)), 400.0f, gain);
    }
    void Echo(float delay, float gain) {
        const std::size_t d = static_cast<std::size_t>(delay * kRate);
        mix.resize(mix.size() + d * 2, 0.0f);
        for (std::size_t i = d; i < mix.size(); ++i) mix[i] += gain * mix[i - d];
    }

private:
    static float Ease(float u) { return u * u * (3.0f - 2.0f * u); }
    static float Res(float f, float at, float width) { const float d = (f - at) / width; return 1.0f / (1.0f + d * d); }
    template <class F>
    void Add(float at, float len, F&& f) {
        const std::size_t from = static_cast<std::size_t>(at * kRate), n = static_cast<std::size_t>(len * kRate);
        if (mix.size() < from + n) mix.resize(from + n, 0.0f);
        for (std::size_t i = 0; i < n; ++i) mix[from + i] += f(static_cast<float>(i) / kRate);
    }
};

// One sound, 16-bit mono. Pride (2026-12-22, Malu: "um som que combine com o boykisser"): the kitty: it says "mrrp?" when
// the menu opens, gives a kiss for what is picked, mews when something is turned off; bubbles move the cursor. Pride Night:
// the same kitty, sleepy, with an echo and a purr. MiMi: a puppy, her squeaky toy and wood. Yoru: koto, drum and brush.
// Watch Dogs: a computer. `note` picks the step of the theme's scale, so moving down a list plays a little tune.
inline std::vector<std::int16_t> Synth(int theme, Sfx sfx, int note, float volume) {
    static constexpr int kPenta[8] = {0, 2, 4, 7, 9, 12, 14, 16}, kInsen[8] = {0, 1, 5, 7, 10, 12, 13, 17};
    const int n = ((note % 5) + 5) % 5;
    auto step = [&](float root, int k) { return root * std::pow(2.0f, static_cast<float>((theme == 3 ? kInsen : kPenta)[k]) / 12.0f); };
    Band b;
    switch (theme) {
    case 1:
        switch (sfx) {
        case Sfx::Move: b.Pop(0.0f, step(880.0f, n), 0.9f); b.Bell(0.0f, 0.16f, step(1760.0f, n), 0.16f); break;
        case Sfx::Change: b.Pop(0.0f, step(880.0f, 5), 0.9f); break;
        case Sfx::Select: b.Kiss(0.0f, 1.0f); b.Bell(0.085f, 0.34f, step(1046.5f, 3), 0.28f); b.Bell(0.135f, 0.34f, step(1046.5f, 5), 0.28f); break;
        case Sfx::Off: b.Mew(0.0f, 0.24f, 760.0f, 820.0f, 520.0f, 1.0f); break;
        case Sfx::Back: b.Mew(0.0f, 0.15f, 470.0f, 560.0f, 500.0f, 1.0f, 0.75f, 0.45f); break;
        case Sfx::Open: b.Mew(0.0f, 0.30f, 440.0f, 620.0f, 980.0f, 1.0f, 0.80f, 0.85f); b.Bell(0.22f, 0.36f, step(1046.5f, 3), 0.22f); b.Bell(0.29f, 0.36f, step(1046.5f, 5), 0.24f); break;
        case Sfx::Close: b.Mew(0.0f, 0.36f, 620.0f, 880.0f, 560.0f, 1.0f); break;
        }
        break;
    case 4:
        switch (sfx) {
        case Sfx::Move: b.Bell(0.0f, 0.20f, step(587.3f, n), 0.8f); break;
        case Sfx::Change: b.Bell(0.0f, 0.20f, step(587.3f, 5), 0.8f); break;
        case Sfx::Select: b.Kiss(0.0f, 1.0f); b.Bell(0.085f, 0.36f, step(587.3f, 3), 0.40f); b.Echo(0.13f, 0.30f); break;
        case Sfx::Off: b.Mew(0.0f, 0.28f, 560.0f, 600.0f, 390.0f, 1.0f, 0.0f, 0.8f); b.Echo(0.13f, 0.25f); break;
        case Sfx::Back: b.Mew(0.0f, 0.17f, 360.0f, 420.0f, 370.0f, 1.0f, 0.75f, 0.40f); break;
        case Sfx::Open: b.Mew(0.0f, 0.46f, 430.0f, 690.0f, 450.0f, 1.0f, 0.15f, 0.9f); b.Bell(0.18f, 0.40f, step(587.3f, 3), 0.25f); b.Echo(0.14f, 0.28f); break;
        case Sfx::Close: b.Purr(0.0f, 0.62f, 1.0f); break;
        }
        break;
    case 2:
        switch (sfx) {
        case Sfx::Move: b.Wood(0.0f, step(523.3f, n), 0.9f); break;
        case Sfx::Change: b.Wood(0.0f, step(523.3f, 5), 0.9f); break;
        case Sfx::Select:  // the squeaky toy, pressed and let go
            b.Mew(0.0f, 0.085f, 1150.0f, 1750.0f, 1500.0f, 0.9f, 0.0f, 0.5f); b.Mew(0.095f, 0.10f, 1700.0f, 1500.0f, 1050.0f, 0.65f, 0.0f, 0.5f); b.Wood(0.0f, step(523.3f, 3), 0.35f); break;
        case Sfx::Off: b.Mew(0.0f, 0.26f, 900.0f, 780.0f, 480.0f, 1.0f, 0.0f, 0.35f); break;
        case Sfx::Back: b.Wood(0.0f, step(523.3f, 2), 0.8f); b.Wood(0.07f, step(523.3f, 0), 0.8f); break;
        case Sfx::Open:  // arf arf
            b.Mew(0.0f, 0.105f, 420.0f, 780.0f, 430.0f, 1.0f, 0.0f, 1.3f); b.Mew(0.165f, 0.125f, 460.0f, 900.0f, 450.0f, 1.0f, 0.0f, 1.3f); b.Wood(0.30f, step(523.3f, 5), 0.30f); break;
        case Sfx::Close: b.Mew(0.0f, 0.13f, 480.0f, 700.0f, 330.0f, 1.0f, 0.0f, 1.2f); b.Wood(0.12f, step(523.3f, 0), 0.35f); break;
        }
        break;
    case 3:
        switch (sfx) {
        case Sfx::Move: b.Koto(0.0f, 0.22f, step(293.7f, n), 0.8f); break;
        case Sfx::Change: b.Koto(0.0f, 0.22f, step(293.7f, 5), 0.8f); break;
        case Sfx::Select: b.Drum(0.0f, 0.75f); b.Koto(0.015f, 0.40f, step(293.7f, 3), 0.75f); b.Koto(0.08f, 0.42f, step(293.7f, 5), 0.8f); break;
        case Sfx::Off: b.Koto(0.0f, 0.24f, step(293.7f, 3), 0.8f, 0.488f); b.Koto(0.075f, 0.30f, step(293.7f, 1), 0.8f, 0.490f); break;
        case Sfx::Back: b.Brush(0.0f, 0.17f, 1.0f); break;
        case Sfx::Open: b.Drum(0.0f, 0.9f); b.Koto(0.06f, 0.5f, step(293.7f, 0), 0.6f); b.Koto(0.13f, 0.5f, step(293.7f, 2), 0.65f); b.Koto(0.20f, 0.5f, step(293.7f, 4), 0.7f); b.Koto(0.27f, 0.5f, step(293.7f, 6), 0.75f); break;
        case Sfx::Close: b.Brush(0.0f, 0.22f, 0.7f); b.Drum(0.17f, 0.7f); b.Koto(0.17f, 0.45f, step(146.8f, 0), 0.7f); break;
        }
        break;
    default:
        switch (sfx) {
        case Sfx::Move: b.Bit(0.0f, 0.045f, step(659.3f, n), step(659.3f, n), 0.8f); break;
        case Sfx::Change: b.Bit(0.0f, 0.045f, step(659.3f, 5), step(659.3f, 5), 0.8f); break;
        case Sfx::Select: b.Bit(0.0f, 0.06f, 880.0f, 880.0f, 0.8f); b.Bit(0.055f, 0.13f, 1318.5f, 1318.5f, 0.8f); b.Glitch(0.19f, 3, 0.35f, 11u); break;
        case Sfx::Off: b.Bit(0.0f, 0.06f, 880.0f, 880.0f, 0.8f); b.Bit(0.055f, 0.15f, 587.3f, 440.0f, 0.8f); break;
        case Sfx::Back: b.Bit(0.0f, 0.09f, 660.0f, 440.0f, 0.8f); break;
        case Sfx::Open: b.Glitch(0.0f, 5, 0.55f, 29u); b.Bit(0.105f, 0.20f, 220.0f, 1318.5f, 0.8f); b.Bit(0.31f, 0.13f, 1760.0f, 1760.0f, 0.5f); break;
        case Sfx::Close: b.Bit(0.0f, 0.20f, 1318.5f, 165.0f, 0.8f); b.Glitch(0.20f, 4, 0.40f, 47u); break;
        }
        break;
    }
    std::vector<float>& mix = b.mix;
    const std::size_t tail = std::min<std::size_t>(mix.size(), kRate / 80);
    for (std::size_t i = 0; i < tail; ++i) mix[mix.size() - 1 - i] *= static_cast<float>(i) / static_cast<float>(tail);
    float peak = 1e-6f;
    for (float v : mix) peak = std::max(peak, std::abs(v));
    const float level = (sfx == Sfx::Move || sfx == Sfx::Change ? 0.55f : 0.90f) * volume / peak;  // the cursor quieter than the rest
    std::vector<std::int16_t> out(mix.size());
    for (std::size_t i = 0; i < mix.size(); ++i) out[i] = static_cast<std::int16_t>(std::clamp(mix[i] * level, -1.0f, 1.0f) * 32767.0f);
    return out;
}

// Settings > Menu sounds: 0 off, 1 low, 2 medium, 3 high.
inline float VolumeOf(int level) { return level <= 0 ? 0.0f : level == 1 ? 0.06f : level == 2 ? 0.14f : 0.28f; }

}  // namespace decor
