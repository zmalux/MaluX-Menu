// GENERIC. See draw.h.
#include "draw.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>

namespace shvi::draw {

DrawList::DrawList() : front_(std::make_shared<const Frame>()) {}

void DrawList::AddRect(float x, float y, float w, float h, std::uint32_t rgba) {
    Item it;
    it.kind = Item::Kind::Rect;
    it.x = x, it.y = y, it.w = w, it.h = h;
    it.rgba = rgba;
    back_.push_back(std::move(it));
}

void DrawList::AddRectEx(float x, float y, float w, float h, std::uint32_t rgba, std::uint32_t rgba2, float radius,
                         float thickness, float skew, int flags) {
    auto clamp01h = [](float v) { return v > 0 ? std::min(v, 0.5f) : 0.0f; };  // NaN goes to 0 too
    Item it;
    it.kind = Item::Kind::Rect;
    it.x = x, it.y = y, it.w = w, it.h = h;
    it.rgba = rgba;
    it.rgba2 = rgba2;
    it.radius = clamp01h(radius);
    it.thickness = clamp01h(thickness);
    it.skew = std::isfinite(skew) ? std::clamp(skew, -0.5f, 0.5f) : 0.0f;
    it.flags = flags & (kRectGradient | kRectVertical | kCornerTopLeft | kCornerTopRight | kCornerBottomLeft | kCornerBottomRight);
    back_.push_back(std::move(it));
}

void DrawList::AddText(std::string_view text, float x, float y, float scale, std::uint32_t rgba, int align, int font) {
    Item it;
    it.kind = Item::Kind::Text;
    it.x = x, it.y = y;
    it.rgba = rgba;
    it.scale = scale;
    it.align = std::clamp(align, 0, 2);
    it.font = font >= 0 && font < kFontCount ? font : kFontRegular;
    it.text.assign(text);
    back_.push_back(std::move(it));
}

void DrawList::AddImage(std::string_view path, float x, float y, float w, float h, std::uint32_t rgba, float radius, int fit) {
    if (path.empty()) return;
    Item it;
    it.kind = Item::Kind::Image;
    it.x = x, it.y = y, it.w = w, it.h = h;
    it.rgba = rgba;
    it.radius = radius > 0 ? std::min(radius, 0.5f) : 0.0f;
    it.flags = fit >= kImageStretch && fit <= kImagePointer ? fit : kImageStretch;
    it.text.assign(path);
    back_.push_back(std::move(it));
}

void DrawList::Swap(Frame next) {
    auto f = std::make_shared<const Frame>(std::move(next));
    std::shared_ptr<const Frame> old;
    {
        std::lock_guard<std::mutex> lock(mu_);
        old = std::move(front_);
        front_ = std::move(f);
        ++gen_;
    }
    // `old` is released here, outside the lock.
}

void DrawList::Publish() {
    Frame next;
    next.swap(back_);
    Swap(std::move(next));
}

void DrawList::Clear() {
    back_.clear();
    Swap(Frame{});
}

std::shared_ptr<const Frame> DrawList::Front() const {
    std::lock_guard<std::mutex> lock(mu_);
    return front_;
}

std::uint64_t DrawList::Generation() const {
    std::lock_guard<std::mutex> lock(mu_);
    return gen_;
}

DrawList& List() {
    static DrawList d;
    return d;
}

void FinishTick(bool pluginsRan) {
    if (pluginsRan) List().Publish();
    else List().Clear();
}

namespace {
std::atomic<Platform*> g_platform{nullptr};
}

void SetPlatform(Platform* p) { g_platform.store(p); }

void Rect(float x, float y, float w, float h, std::uint32_t rgba) { List().AddRect(x, y, w, h, rgba); }

void RectEx(float x, float y, float w, float h, std::uint32_t rgba, std::uint32_t rgba2, float radius, float thickness, float skew,
            std::int32_t flags) {
    List().AddRectEx(x, y, w, h, rgba, rgba2, radius, thickness, skew, flags);
}

void Text(const char* utf8, float x, float y, float scale, std::int32_t font, std::uint32_t rgba, std::int32_t align) {
    if (!utf8) return;
    List().AddText(std::string_view(utf8), x, y, scale, rgba, align, font);
}

namespace {
std::atomic<std::int64_t> g_menuHeldMs{0};  // when a plugin last held the game's menu controls (steady clock, ms)
std::int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
}  // namespace

void DisableMenuControls() {
    g_menuHeldMs.store(NowMs(), std::memory_order_relaxed);
    if (Platform* p = g_platform.load()) p->DisableMenuControls();
}

bool MenuHoldingControls() { return NowMs() - g_menuHeldMs.load(std::memory_order_relaxed) < 250; }

std::int32_t Image(const char* relative, float x, float y, float w, float h, std::uint32_t rgba, float radius, std::int32_t fit) {
    if (!relative || !*relative) return 0;
    Platform* p = g_platform.load();
    if (!p) return 0;
    std::string path = p->ResolveImage(relative);
    if (path.empty()) return 0;
    List().AddImage(path, x, y, w, h, rgba, radius, fit);
    return 1;
}

std::uint64_t Mouse(std::int32_t want) {
    Platform* p = g_platform.load();
    return p ? p->Mouse(want != 0) : 0;
}

}  // namespace shvi::draw
