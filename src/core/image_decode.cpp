// GENERIC (Windows). See image_decode.h.
#include "image_decode.h"

#include "log.h"

#include <windows.h>
#include <wincodec.h>
#include <d2d1_3.h>
#include <shlwapi.h>

#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_map>

namespace shvi::imgdec {
namespace {

enum class Slot { Queued, Ready, Taken, Failed };
struct Entry {
    Slot slot = Slot::Queued;
    Pixels px;
};

struct Worker {
    std::mutex mu;
    std::condition_variable cv;
    std::deque<std::string> queue;
    std::unordered_map<std::string, Entry> entries;
    bool started = false;
};

Worker& W() {
    static Worker* w = new Worker;  // lives as long as the process: the thread never stops
    return *w;
}

template <class T>
void Release(T*& p) {
    if (p) {
        p->Release();
        p = nullptr;
    }
}

// An SVG (menu icons): drawn by Direct2D's SVG renderer (Windows 10 1703+) into a kSvgSide square, straight alpha.
// The SVG's viewBox is scaled to the square. A failed picture where Direct2D has no SVG support.
constexpr UINT kSvgSide = 256;  // 2026-12-10: 256 so the Pride theme's cat stays sharp at menu size 1.6
bool DecodeSvg(IWICImagingFactory* f, const std::wstring& path, Pixels* out) {
    ID2D1Factory* d2d = nullptr;
    IStream* file = nullptr;
    IWICBitmap* bmp = nullptr;
    ID2D1RenderTarget* rt = nullptr;
    ID2D1DeviceContext5* dc = nullptr;
    ID2D1SvgDocument* doc = nullptr;
    IWICFormatConverter* conv = nullptr;
    bool ok = false;
    do {
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), nullptr, reinterpret_cast<void**>(&d2d)))) break;
        if (FAILED(SHCreateStreamOnFileEx(path.c_str(), STGM_READ | STGM_SHARE_DENY_WRITE, FILE_ATTRIBUTE_NORMAL, FALSE, nullptr, &file))) break;
        if (FAILED(f->CreateBitmap(kSvgSide, kSvgSide, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bmp))) break;
        const D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_SOFTWARE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        if (FAILED(d2d->CreateWicBitmapRenderTarget(bmp, props, &rt))) break;
        if (FAILED(rt->QueryInterface(__uuidof(ID2D1DeviceContext5), reinterpret_cast<void**>(&dc)))) break;
        if (FAILED(dc->CreateSvgDocument(file, D2D1::SizeF(static_cast<float>(kSvgSide), static_cast<float>(kSvgSide)), &doc))) break;
        rt->BeginDraw();
        rt->Clear(D2D1::ColorF(0, 0, 0, 0));
        dc->DrawSvgDocument(doc);
        if (FAILED(rt->EndDraw())) break;
        if (FAILED(f->CreateFormatConverter(&conv)) ||
            FAILED(conv->Initialize(bmp, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom)))
            break;
        out->w = kSvgSide;
        out->h = kSvgSide;
        out->rgba.resize(static_cast<std::size_t>(kSvgSide) * kSvgSide * 4);
        if (FAILED(conv->CopyPixels(nullptr, kSvgSide * 4, static_cast<UINT>(out->rgba.size()), out->rgba.data()))) break;
        ok = true;
    } while (false);
    Release(conv);
    Release(doc);
    Release(dc);
    Release(rt);
    Release(bmp);
    Release(file);
    Release(d2d);
    if (!ok) *out = Pixels{};
    return ok;
}

bool Decode(IWICImagingFactory* f, const std::string& utf8, Pixels* out) {
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, nullptr, 0);
    if (n <= 0) return false;
    std::wstring path(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, path.data(), n);
    path.resize(wcslen(path.c_str()));
    if (path.size() > 4 && _wcsicmp(path.c_str() + path.size() - 4, L".svg") == 0) return DecodeSvg(f, path, out);
    IWICBitmapDecoder* dec = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICBitmapScaler* scaler = nullptr;
    IWICFormatConverter* conv = nullptr;
    bool ok = false;
    do {
        if (FAILED(f->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec))) break;
        if (FAILED(dec->GetFrame(0, &frame))) break;
        UINT w = 0, h = 0;
        if (FAILED(frame->GetSize(&w, &h)) || w == 0 || h == 0 || w > 16384 || h > 16384) break;
        IWICBitmapSource* src = frame;
        if (w > kMaxSide || h > kMaxSide) {
            const double s = static_cast<double>(kMaxSide) / static_cast<double>(w > h ? w : h);
            UINT sw = static_cast<UINT>(w * s + 0.5), sh = static_cast<UINT>(h * s + 0.5);
            sw = sw ? sw : 1;
            sh = sh ? sh : 1;
            if (FAILED(f->CreateBitmapScaler(&scaler)) || FAILED(scaler->Initialize(frame, sw, sh, WICBitmapInterpolationModeFant))) break;
            src = scaler;
            w = sw;
            h = sh;
        }
        if (FAILED(f->CreateFormatConverter(&conv)) ||
            FAILED(conv->Initialize(src, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom)))
            break;
        out->w = w;
        out->h = h;
        out->rgba.resize(static_cast<std::size_t>(w) * h * 4);
        if (FAILED(conv->CopyPixels(nullptr, w * 4, static_cast<UINT>(out->rgba.size()), out->rgba.data()))) break;
        ok = true;
    } while (false);
    Release(conv);
    Release(scaler);
    Release(frame);
    Release(dec);
    if (!ok) *out = Pixels{};
    return ok;
}

void Run() {
    Worker& w = W();
    const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IWICImagingFactory* f = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f)))) {
        SHVI_LOG("images: Windows Imaging Component unavailable; menu pictures off");
        f = nullptr;
    }
    for (;;) {
        std::string path;
        {
            std::unique_lock<std::mutex> lock(w.mu);
            w.cv.wait(lock, [&] { return !w.queue.empty(); });
            path = std::move(w.queue.front());
            w.queue.pop_front();
        }
        Pixels px;
        const bool ok = f && Decode(f, path, &px);
        if (!ok) SHVI_LOG("images: could not read %s", path.c_str());
        std::lock_guard<std::mutex> lock(w.mu);
        Entry& e = w.entries[path];
        e.slot = ok ? Slot::Ready : Slot::Failed;
        e.px = std::move(px);
    }
    // not reached; kept for symmetry
    // f->Release(); if (SUCCEEDED(co)) CoUninitialize();
    (void)co;
}

}  // namespace

State Request(const std::string& utf8Path, Pixels* out) {
    Worker& w = W();
    std::lock_guard<std::mutex> lock(w.mu);
    if (!w.started) {
        w.started = true;
        std::thread(Run).detach();
    }
    auto it = w.entries.find(utf8Path);
    if (it == w.entries.end() || it->second.slot == Slot::Taken) {
        w.entries[utf8Path].slot = Slot::Queued;
        w.queue.push_back(utf8Path);
        w.cv.notify_one();
        return State::Pending;
    }
    switch (it->second.slot) {
        case Slot::Ready:
            *out = std::move(it->second.px);
            it->second.px = Pixels{};
            it->second.slot = Slot::Taken;
            return State::Ready;
        case Slot::Failed: return State::Failed;
        default: return State::Pending;
    }
}

}  // namespace shvi::imgdec
