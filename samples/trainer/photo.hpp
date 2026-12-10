// Chiev VI, GPL-3.0-or-later. The menu's photo studio (2026-12-10): pictures for the preview beside the menu,
// taken on the player's own PC from the game's own frame. Windows only.
//
// The trainer puts a script camera on the subject (a vehicle, the player in an outfit, a weapon), keeps the menu
// off the screen, and asks for one picture here. The copy happens in a present callback (ABI 1.4), after the
// overlay's draw list: the back buffer goes to a readback buffer in the same command list. The next present's
// callback signals a fence on the swap chain's queue (behind the list that copied); once the fence passes, the
// part of the frame that was asked for is read, turned into 8-bit RGBA and written as a PNG on its own thread.
#pragma once
#if defined(_WIN32)
#include <windows.h>
// trainer.hpp takes `near` and `far` away (names in its code); the COM headers spell FAR with them
#ifndef far
#define far
#define SHVI_PHOTO_FAR
#endif
#ifndef near
#define near
#define SHVI_PHOTO_NEAR
#endif
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wincodec.h>
#ifdef SHVI_PHOTO_FAR
#undef far
#undef SHVI_PHOTO_FAR
#endif
#ifdef SHVI_PHOTO_NEAR
#undef near
#undef SHVI_PHOTO_NEAR
#endif

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <shvi/shvi.h>

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")
#pragma comment(lib, "windowscodecs.lib")

namespace photo {

enum State : int { kIdle = 0, kBusy = 1, kDone = 2, kFailed = 3 };

namespace detail {
struct Job {
    std::wstring path;
    float x = 0, y = 0, w = 1, h = 1;  // the part of the screen, 0..1
    int delay = 0;                     // presents to let pass first (the camera cut shows a frame late)
    std::uint32_t maxW = 480;
};
inline std::mutex g_mu;
inline Job g_job;
inline std::atomic<int> g_state{kIdle};
inline int g_phase = 0;  // present thread: 0 none, 1 waiting, 2 copied, 3 signalled, 4 encoding
inline int g_waitFrames = 0;
inline ID3D12Resource* g_readback = nullptr;
inline ID3D12Fence* g_fence = nullptr;
inline UINT64 g_fenceValue = 0;
inline D3D12_PLACED_SUBRESOURCE_FOOTPRINT g_foot{};
inline UINT g_cropW = 0, g_cropH = 0;
inline DXGI_FORMAT g_format = DXGI_FORMAT_UNKNOWN;
inline bool g_registered = false;
inline void (*g_log)(const char*) = nullptr;

inline void Log(const char* s) {
    if (g_log) g_log(s);
}
template <class T>
void Release(T*& p) {
    if (p) p->Release();
    p = nullptr;
}

inline float Half(std::uint16_t h) {
    const std::uint32_t s = (h >> 15) & 1u, e = (h >> 10) & 0x1Fu, m = h & 0x3FFu;
    float v;
    if (e == 0) v = std::ldexp(static_cast<float>(m), -24);
    else if (e == 31) v = 65504.0f;
    else v = std::ldexp(static_cast<float>(m | 0x400u), static_cast<int>(e) - 25);
    return s ? -v : v;
}
inline std::uint8_t Srgb(float linear) {
    if (!(linear > 0.0f)) return 0;
    if (linear >= 1.0f) return 255;
    const float c = linear <= 0.0031308f ? linear * 12.92f : 1.055f * std::pow(linear, 1.0f / 2.4f) - 0.055f;
    return static_cast<std::uint8_t>(c * 255.0f + 0.5f);
}

// One row of the frame as B, G, R, A bytes (what the PNG encoder takes). False for a format not handled.
inline bool ConvertRow(DXGI_FORMAT f, const std::uint8_t* src, std::uint8_t* dst, UINT w) {
    switch (f) {
    case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: case DXGI_FORMAT_B8G8R8A8_TYPELESS:
    case DXGI_FORMAT_B8G8R8X8_UNORM: case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
        for (UINT i = 0; i < w; ++i, src += 4, dst += 4) dst[0] = src[0], dst[1] = src[1], dst[2] = src[2], dst[3] = 255;
        return true;
    case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        for (UINT i = 0; i < w; ++i, src += 4, dst += 4) dst[0] = src[2], dst[1] = src[1], dst[2] = src[0], dst[3] = 255;
        return true;
    case DXGI_FORMAT_R10G10B10A2_UNORM: case DXGI_FORMAT_R10G10B10A2_TYPELESS:
        for (UINT i = 0; i < w; ++i, src += 4, dst += 4) {
            std::uint32_t p;
            std::memcpy(&p, src, 4);
            dst[2] = static_cast<std::uint8_t>((p & 0x3FFu) >> 2);
            dst[1] = static_cast<std::uint8_t>(((p >> 10) & 0x3FFu) >> 2);
            dst[0] = static_cast<std::uint8_t>(((p >> 20) & 0x3FFu) >> 2);
            dst[3] = 255;
        }
        return true;
    case DXGI_FORMAT_R16G16B16A16_FLOAT: case DXGI_FORMAT_R16G16B16A16_TYPELESS:
        // scRGB: linear, 1.0 = 80 nits. The game's paper white sits near 2.5 (200 nits); scaled back to 1.0.
        for (UINT i = 0; i < w; ++i, src += 8, dst += 4) {
            std::uint16_t c[3];
            std::memcpy(c, src, 6);
            dst[2] = Srgb(Half(c[0]) / 2.5f);
            dst[1] = Srgb(Half(c[1]) / 2.5f);
            dst[0] = Srgb(Half(c[2]) / 2.5f);
            dst[3] = 255;
        }
        return true;
    default:
        return false;
    }
}

// The picture, scaled down to at most maxW wide, as a PNG at `path` (written beside it first, then moved over it).
inline bool WritePng(const std::wstring& path, std::vector<std::uint8_t> bgra, UINT w, UINT h, UINT maxW) {
    const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IWICImagingFactory* f = nullptr;
    IWICBitmap* bmp = nullptr;
    IWICBitmapScaler* scaler = nullptr;
    IWICStream* stream = nullptr;
    IWICBitmapEncoder* enc = nullptr;
    IWICBitmapFrameEncode* frame = nullptr;
    IWICFormatConverter* conv = nullptr;
    const std::wstring tmp = path + L".part";
    bool ok = false;
    do {
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f)))) break;
        if (FAILED(f->CreateBitmapFromMemory(w, h, GUID_WICPixelFormat32bppBGRA, w * 4, static_cast<UINT>(bgra.size()), bgra.data(), &bmp)))
            break;
        IWICBitmapSource* src = bmp;
        UINT ow = w, oh = h;
        if (w > maxW) {
            ow = maxW;
            oh = static_cast<UINT>(static_cast<double>(h) * maxW / w + 0.5);
            if (!oh) oh = 1;
            if (FAILED(f->CreateBitmapScaler(&scaler)) || FAILED(scaler->Initialize(bmp, ow, oh, WICBitmapInterpolationModeFant))) break;
            src = scaler;
        }
        if (FAILED(f->CreateStream(&stream)) || FAILED(stream->InitializeFromFilename(tmp.c_str(), GENERIC_WRITE))) break;
        // .jpg: a JPEG at quality 0.88 (the pictures shipped with the menu stay small); otherwise a PNG
        const bool jpeg = path.size() > 4 && _wcsicmp(path.c_str() + path.size() - 4, L".jpg") == 0;
        if (FAILED(f->CreateEncoder(jpeg ? GUID_ContainerFormatJpeg : GUID_ContainerFormatPng, nullptr, &enc)) ||
            FAILED(enc->Initialize(stream, WICBitmapEncoderNoCache)))
            break;
        IPropertyBag2* props = nullptr;
        if (FAILED(enc->CreateNewFrame(&frame, &props))) break;
        if (jpeg && props) {
            PROPBAG2 opt{};
            opt.pstrName = const_cast<LPOLESTR>(L"ImageQuality");
            VARIANT v;
            VariantInit(&v);
            v.vt = VT_R4;
            v.fltVal = 0.88f;
            props->Write(1, &opt, &v);
        }
        const HRESULT init = frame->Initialize(props);
        if (props) props->Release();
        if (FAILED(init)) break;
        if (jpeg) {  // JPEG has no alpha: 24-bit BGR
            if (FAILED(f->CreateFormatConverter(&conv)) ||
                FAILED(conv->Initialize(src, GUID_WICPixelFormat24bppBGR, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom)))
                break;
            src = conv;
        }
        WICPixelFormatGUID fmt = jpeg ? GUID_WICPixelFormat24bppBGR : GUID_WICPixelFormat32bppBGRA;
        if (FAILED(frame->SetSize(ow, oh)) || FAILED(frame->SetPixelFormat(&fmt))) break;
        if (FAILED(frame->WriteSource(src, nullptr)) || FAILED(frame->Commit()) || FAILED(enc->Commit())) break;
        ok = true;
    } while (false);
    Release(frame);
    Release(conv);
    Release(enc);
    Release(stream);
    Release(scaler);
    Release(bmp);
    Release(f);
    if (SUCCEEDED(co)) CoUninitialize();
    if (ok) ok = MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
    if (!ok) DeleteFileW(tmp.c_str());
    return ok;
}

inline D3D12_RESOURCE_BARRIER Barrier(ID3D12Resource* r, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = r;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = from;
    b.Transition.StateAfter = to;
    return b;
}

inline void Fail(const char* why) {
    Release(g_readback);
    g_phase = 0;
    g_state = kFailed;
    std::string s = std::string("trainer: photo: ") + why;
    Log(s.c_str());
}

// Records the copy of the asked part of the back buffer into a readback buffer.
inline void Copy(const shvi_present_info* info) {
    auto* sc = static_cast<IDXGISwapChain3*>(info->swap_chain);
    auto* dev = static_cast<ID3D12Device*>(info->device);
    auto* list = static_cast<ID3D12GraphicsCommandList*>(info->command_list);
    ID3D12Resource* bb = nullptr;
    if (!sc || !dev || !list || FAILED(sc->GetBuffer(info->back_buffer_index, IID_PPV_ARGS(&bb)))) { Fail("no back buffer"); return; }
    const D3D12_RESOURCE_DESC bd = bb->GetDesc();
    const UINT W = static_cast<UINT>(bd.Width), H = bd.Height;
    std::uint8_t probe[8] = {};
    if (!ConvertRow(bd.Format, probe, probe, 0)) {  // w = 0: only asks whether the format is handled
        char b[96];
        std::snprintf(b, sizeof(b), "the screen's format %u is not handled", static_cast<unsigned>(bd.Format));
        Release(bb);
        Fail(b);
        return;
    }
    const Job& j = g_job;
    UINT x0 = static_cast<UINT>(std::fmax(0.0f, j.x) * W), y0 = static_cast<UINT>(std::fmax(0.0f, j.y) * H);
    UINT x1 = static_cast<UINT>(std::fmin(1.0f, j.x + j.w) * W), y1 = static_cast<UINT>(std::fmin(1.0f, j.y + j.h) * H);
    if (x1 <= x0 + 8 || y1 <= y0 + 8) { Release(bb); Fail("empty part of the screen"); return; }
    g_cropW = x1 - x0;
    g_cropH = y1 - y0;
    g_format = bd.Format;
    D3D12_RESOURCE_DESC cd = bd;
    cd.Width = g_cropW;
    cd.Height = g_cropH;
    cd.MipLevels = 1;
    cd.DepthOrArraySize = 1;
    UINT64 total = 0;
    dev->GetCopyableFootprints(&cd, 0, 1, 0, &g_foot, nullptr, nullptr, &total);
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = total;
    rd.Height = 1;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.SampleDesc.Count = 1;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    Release(g_readback);
    if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&g_readback)))) {
        Release(bb);
        Fail("no readback buffer");
        return;
    }
    if (!g_fence && FAILED(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_fence)))) {
        Release(bb);
        Fail("no fence");
        return;
    }
    D3D12_TEXTURE_COPY_LOCATION dst{}, src{};
    dst.pResource = g_readback;
    dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dst.PlacedFootprint = g_foot;
    src.pResource = bb;
    src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    src.SubresourceIndex = 0;
    D3D12_BOX box{x0, y0, 0, x1, y1, 1};
    D3D12_RESOURCE_BARRIER b1 = Barrier(bb, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list->ResourceBarrier(1, &b1);
    list->CopyTextureRegion(&dst, 0, 0, 0, &src, &box);
    D3D12_RESOURCE_BARRIER b2 = Barrier(bb, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    list->ResourceBarrier(1, &b2);
    Release(bb);  // the swap chain keeps it
    g_phase = 2;
}

// Reads the copied pixels and starts the PNG writer.
inline void Read() {
    std::vector<std::uint8_t> bgra(static_cast<std::size_t>(g_cropW) * g_cropH * 4);
    void* mapped = nullptr;
    D3D12_RANGE range{0, static_cast<SIZE_T>(g_foot.Footprint.RowPitch) * g_cropH};
    if (FAILED(g_readback->Map(0, &range, &mapped)) || !mapped) { Fail("readback map failed"); return; }
    const auto* base = static_cast<const std::uint8_t*>(mapped) + g_foot.Offset;
    for (UINT row = 0; row < g_cropH; ++row)
        ConvertRow(g_format, base + static_cast<std::size_t>(row) * g_foot.Footprint.RowPitch, bgra.data() + static_cast<std::size_t>(row) * g_cropW * 4,
                   g_cropW);
    D3D12_RANGE none{0, 0};
    g_readback->Unmap(0, &none);
    Release(g_readback);
    g_phase = 4;
    std::wstring path = g_job.path;
    const UINT w = g_cropW, h = g_cropH, maxW = g_job.maxW;
    std::thread([path, px = std::move(bgra), w, h, maxW]() mutable {
        const bool ok = WritePng(path, std::move(px), w, h, maxW);
        std::lock_guard<std::mutex> lock(g_mu);
        g_phase = 0;
        g_state = ok ? kDone : kFailed;
        if (!ok) Log("trainer: photo: the PNG could not be written");
    }).detach();
}

inline void OnPresent(const shvi_present_info* info, void*) {
    if (!info || info->struct_size < sizeof(shvi_present_info)) return;
    std::lock_guard<std::mutex> lock(g_mu);
    switch (g_phase) {
    case 1:
        if (g_job.delay-- > 0) return;
        Copy(info);
        return;
    case 2:  // the copy was executed after the last callback: signal behind it
        if (FAILED(static_cast<ID3D12CommandQueue*>(info->queue)->Signal(g_fence, ++g_fenceValue))) { Fail("signal failed"); return; }
        g_phase = 3;
        g_waitFrames = 0;
        return;
    case 3:
        if (g_fence->GetCompletedValue() >= g_fenceValue) Read();
        else if (++g_waitFrames > 240) Fail("the copy never finished");
        return;
    default:
        return;
    }
}
}  // namespace detail

// Once, from the script thread. False when the core has no present callbacks.
inline bool Start(const shvi_api* api, void (*log)(const char*)) {
    if (detail::g_registered) return true;
    detail::g_log = log;
    if (!api || !SHVI_API_HAS(api, present_register) || !api->present_register) return false;
    detail::g_registered = api->present_register(&detail::OnPresent, nullptr) == SHVI_OK;
    return detail::g_registered;
}
inline void Stop(const shvi_api* api) {
    if (!detail::g_registered || !api || !SHVI_API_HAS(api, present_unregister) || !api->present_unregister) return;
    api->present_unregister(&detail::OnPresent, nullptr);
    detail::g_registered = false;
}

// Asks for one picture of the part (x, y, w, h) of the screen, `delay` presents from now. False while one is in
// flight or without present callbacks.
inline bool Take(const std::string& utf8Path, float x, float y, float w, float h, int delay = 2, std::uint32_t maxW = 480) {
    if (!detail::g_registered) return false;
    std::lock_guard<std::mutex> lock(detail::g_mu);
    if (detail::g_phase != 0) return false;
    const int n = MultiByteToWideChar(CP_UTF8, 0, utf8Path.c_str(), -1, nullptr, 0);
    if (n <= 1) return false;
    std::wstring wp(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8Path.c_str(), -1, wp.data(), n);
    wp.resize(wcslen(wp.c_str()));
    detail::g_job = {wp, x, y, w, h, delay, maxW};
    detail::g_phase = 1;
    detail::g_state = kBusy;
    return true;
}
// Drops a picture that has not been copied yet (the camera went away first).
inline void Cancel() {
    std::lock_guard<std::mutex> lock(detail::g_mu);
    if (detail::g_phase == 1) {
        detail::g_phase = 0;
        detail::g_state = kIdle;
    }
}
// kBusy while in flight; kDone / kFailed once (then kIdle).
inline int Poll() {
    const int s = detail::g_state.load();
    if (s == kDone || s == kFailed) detail::g_state = kIdle;
    return s;
}

}  // namespace photo
#endif
