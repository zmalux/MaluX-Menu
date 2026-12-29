// GENERIC. D3D12 overlay. See overlay_d3d12.h for the contract.
#include <algorithm>
#include "overlay_d3d12.h"
#include "image_decode.h"
#include "ui_win.h"

#include "log.h"
#include "shvi/shvi.h"

#include <MinHook.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <imgui.h>
#include <imgui_impl_dx12.h>
#include <windows.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>
#include <cstdio>
#include <unordered_map>
#include <utility>
#include <vector>

namespace shvi::overlay {
namespace {

template <class T>
void SafeRelease(T*& p) {
    if (p) {
        p->Release();
        p = nullptr;
    }
}

// ------------------------------------------------------------------ hooked signatures
using PresentPfn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using Present1Pfn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);
using ResizeBuffersPfn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
using ResizeBuffers1Pfn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain3*, UINT, UINT, UINT, DXGI_FORMAT, UINT,
                                                      const UINT*, IUnknown* const*);
using CreateSwapChainPfn = HRESULT(STDMETHODCALLTYPE*)(IDXGIFactory*, IUnknown*, DXGI_SWAP_CHAIN_DESC*,
                                                       IDXGISwapChain**);
using CreateForHwndPfn = HRESULT(STDMETHODCALLTYPE*)(IDXGIFactory2*, IUnknown*, HWND, const DXGI_SWAP_CHAIN_DESC1*,
                                                     const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*,
                                                     IDXGISwapChain1**);
using CreateForCoreWindowPfn = HRESULT(STDMETHODCALLTYPE*)(IDXGIFactory2*, IUnknown*, IUnknown*,
                                                           const DXGI_SWAP_CHAIN_DESC1*, IDXGIOutput*,
                                                           IDXGISwapChain1**);
using CreateForCompositionPfn = HRESULT(STDMETHODCALLTYPE*)(IDXGIFactory2*, IUnknown*, const DXGI_SWAP_CHAIN_DESC1*,
                                                            IDXGIOutput*, IDXGISwapChain1**);
using ExecutePfn = void(STDMETHODCALLTYPE*)(ID3D12CommandQueue*, UINT, ID3D12CommandList* const*);

// ------------------------------------------------------------------ state
struct BufferState {
    ID3D12CommandAllocator* alloc = nullptr;
    UINT64 fenceValue = 0;
};

constexpr UINT kSrvDescriptors = 192;
// UI_DRAW_IMAGE textures: at most this many live (a few descriptors stay free for ImGui and the composite
// target), and at most kImageUploadsPerFrame new ones a frame so a page of pictures never stalls a present.
constexpr std::size_t kMaxImages = 160;
constexpr int kImageUploadsPerFrame = 4;

struct ImageTex {
    ID3D12Resource* res = nullptr;     // shader resource once uploaded
    ID3D12Resource* upload = nullptr;  // freed when the GPU passed uploadFence
    UINT64 uploadFence = 0;
    UINT64 lastFence = 0;              // fence value of the last frame that drew it
    std::uint64_t lastFrame = 0;
    D3D12_CPU_DESCRIPTOR_HANDLE cpu{};
    D3D12_GPU_DESCRIPTOR_HANDLE gpu{};
    std::uint32_t w = 0, h = 0;
    bool failed = false;
    bool loggedFull = false;           // "no room" logged once
    imgdec::Pixels pending;            // decoded, waiting for an upload slot
};

// The one swap chain the overlay draws on, and everything it built for it.
struct Chain {
    IDXGISwapChain* sc = nullptr;  // identity only: no reference held
    ID3D12Device* device = nullptr;
    ID3D12CommandQueue* queue = nullptr;
    QueueSource source = QueueSource::None;

    // per-buffer state, rebuilt after a resize
    bool built = false;
    UINT width = 0, height = 0, bufferCount = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    std::vector<BufferState> buffers;
    ID3D12DescriptorHeap* rtvHeap = nullptr;
    UINT rtvSize = 0;
    ID3D12GraphicsCommandList* list = nullptr;

    // lives as long as the device
    ID3D12Fence* fence = nullptr;
    UINT64 fenceLast = 0;
    HANDLE event = nullptr;

    // Dear ImGui
    ImGuiContext* imgui = nullptr;
    ImFont* fonts[draw::kFontCount] = {};  // regular, bold, display; null falls back to the regular face
    ID3D12DescriptorHeap* srvHeap = nullptr;
    UINT srvSize = 0;
    bool srvUsed[kSrvDescriptors] = {};
    bool backendInit = false;
    DXGI_FORMAT backendFormat = DXGI_FORMAT_UNKNOWN;
    UINT backendFrames = 0;
    DXGI_FORMAT formatLogged = DXGI_FORMAT_UNKNOWN;

    // FP16 (scRGB) swap chains: ImGui draws into an 8-bit offscreen target, a composite
    // pass blends it over the back buffer in linear light. The target is per-size state.
    ID3D12Resource* offscreen = nullptr;
    ID3D12DescriptorHeap* offscreenRtvHeap = nullptr;
    D3D12_CPU_DESCRIPTOR_HANDLE offscreenSrvCpu{};
    D3D12_GPU_DESCRIPTOR_HANDLE offscreenSrvGpu{};
    bool offscreenSrv = false;
    ID3D12RootSignature* compositeRoot = nullptr;  // built once
    ID3D12PipelineState* compositePso = nullptr;

    std::unordered_map<std::string, ImageTex> images;  // UI_DRAW_IMAGE, by file path
};

struct Global {
    std::recursive_mutex mu;  // present / resize / status / callbacks
    draw::DrawList* list = nullptr;

    PresentPfn origPresent = nullptr;
    Present1Pfn origPresent1 = nullptr;
    ResizeBuffersPfn origResizeBuffers = nullptr;
    ResizeBuffers1Pfn origResizeBuffers1 = nullptr;
    CreateSwapChainPfn origCreateSwapChain = nullptr;
    CreateForHwndPfn origCreateForHwnd = nullptr;
    CreateForCoreWindowPfn origCreateForCoreWindow = nullptr;
    CreateForCompositionPfn origCreateForComposition = nullptr;
    ExecutePfn origExecute = nullptr;

    std::mutex mapMu;  // swap chain -> queue, from the creation hooks (AddRef'd queues)
    std::unordered_map<void*, ID3D12CommandQueue*> queues;

    bool haveChain = false;
    Chain chain;
    bool loggedOther = false;
    int unmatchedPresents = 0;  // late attach: presents with no queue found
    int othersSinceOurs = 0;    // presents of other swap chains since ours last presented
    bool fallbackGaveUp = false;
    bool disabled = false;
    std::uint64_t frames = 0;
    std::vector<std::pair<PresentFn, void*>> callbacks;
    bool testPattern = false;
    bool enabled = true;          // SetEnabled: false = pass straight through
    bool faultNextFrame = false;  // testing::FaultNextFrame
    // Stale-frame cut-off: the generation the present thread last saw and when it changed.
    std::uint64_t seenGeneration = 0;
    ULONGLONG generationSeenAt = 0;
};
Global* G = nullptr;
thread_local int t_depth = 0;  // >0 inside a hooked DXGI call: nested hooked calls pass straight through
// Late attach: the last DIRECT queue that executed on this thread since its last present
// (no reference: it is used, and cleared, by the present that follows on the same thread).
thread_local ID3D12CommandQueue* t_lastDirect = nullptr;
constexpr int kFallbackPresents = 120;
constexpr int kTakeoverPresents = 60;  // ~1 s at 60 fps with the attached swap chain silent

// ------------------------------------------------------------------ SEH
using StepFn = void (*)(void*);

int CaptureFault(EXCEPTION_POINTERS* ep, DWORD* code, void** addr) {
    *code = ep->ExceptionRecord->ExceptionCode;
    *addr = ep->ExceptionRecord->ExceptionAddress;
    return EXCEPTION_EXECUTE_HANDLER;
}

// No C++ objects here: __try cannot unwind them. Callers hold their locks outside.
bool SehRun(StepFn fn, void* arg, DWORD* code, void** addr) {
    __try {
        fn(arg);
        return true;
    } __except (CaptureFault(GetExceptionInformation(), code, addr)) {
        return false;
    }
}

std::string ModuleRva(const void* addr) {
    HMODULE m = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            static_cast<LPCWSTR>(addr), &m) || !m) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%p", addr);
        return buf;
    }
    char path[MAX_PATH] = {};
    GetModuleFileNameA(m, path, MAX_PATH);
    const char* base = std::strrchr(path, '\\');
    base = base ? base + 1 : path;
    char buf[MAX_PATH + 32];
    std::snprintf(buf, sizeof(buf), "%s+0x%llX", base,
                  static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(addr) -
                                                  reinterpret_cast<std::uintptr_t>(m)));
    return buf;
}

// ------------------------------------------------------------------ helpers
D3D12_RESOURCE_BARRIER Transition(ID3D12Resource* r, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = r;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = from;
    b.Transition.StateAfter = to;
    return b;
}

void WaitFence(Chain& c, UINT64 value) {
    if (!c.fence || c.fence->GetCompletedValue() >= value) return;
    c.fence->SetEventOnCompletion(value, c.event);
    WaitForSingleObject(c.event, INFINITE);
}

void WaitAll(Chain& c) { WaitFence(c, c.fenceLast); }

// Per-buffer state only (and the FP16 offscreen target); ImGui, the fence, the
// composite pipeline and the device stay.
void ReleaseBuffers(Chain& c) {
    for (auto& b : c.buffers) SafeRelease(b.alloc);
    c.buffers.clear();
    SafeRelease(c.rtvHeap);
    SafeRelease(c.list);
    SafeRelease(c.offscreen);
    SafeRelease(c.offscreenRtvHeap);
    if (c.offscreenSrv) {
        SIZE_T i = (c.offscreenSrvCpu.ptr - c.srvHeap->GetCPUDescriptorHandleForHeapStart().ptr) / c.srvSize;
        if (i < kSrvDescriptors) c.srvUsed[i] = false;
        c.offscreenSrv = false;
    }
    c.built = false;
}

void SrvAlloc(ImGui_ImplDX12_InitInfo* info, D3D12_CPU_DESCRIPTOR_HANDLE* cpu, D3D12_GPU_DESCRIPTOR_HANDLE* gpu) {
    auto* c = static_cast<Chain*>(info->UserData);
    for (UINT i = 0; i < kSrvDescriptors; ++i) {
        if (c->srvUsed[i]) continue;
        c->srvUsed[i] = true;
        *cpu = c->srvHeap->GetCPUDescriptorHandleForHeapStart();
        *gpu = c->srvHeap->GetGPUDescriptorHandleForHeapStart();
        cpu->ptr += SIZE_T(i) * c->srvSize;
        gpu->ptr += UINT64(i) * c->srvSize;
        return;
    }
    // Out of descriptors: hand out slot 0 again (wrong texture, never a crash).
    *cpu = c->srvHeap->GetCPUDescriptorHandleForHeapStart();
    *gpu = c->srvHeap->GetGPUDescriptorHandleForHeapStart();
}

void SrvFree(ImGui_ImplDX12_InitInfo* info, D3D12_CPU_DESCRIPTOR_HANDLE cpu, D3D12_GPU_DESCRIPTOR_HANDLE) {
    auto* c = static_cast<Chain*>(info->UserData);
    SIZE_T i = (cpu.ptr - c->srvHeap->GetCPUDescriptorHandleForHeapStart().ptr) / c->srvSize;
    if (i < kSrvDescriptors) c->srvUsed[i] = false;
}

ImU32 Col(std::uint32_t rgba);

// ------------------------------------------------------------------ UI_DRAW_IMAGE textures
bool SrvTryAlloc(Chain& c, D3D12_CPU_DESCRIPTOR_HANDLE* cpu, D3D12_GPU_DESCRIPTOR_HANDLE* gpu) {
    UINT free = 0;
    for (UINT i = 0; i < kSrvDescriptors; ++i) free += c.srvUsed[i] ? 0 : 1;
    if (free <= 8) return false;  // leave room for ImGui's own textures and the composite target
    ImGui_ImplDX12_InitInfo info;
    info.UserData = &c;
    SrvAlloc(&info, cpu, gpu);
    return true;
}

void FreeImage(Chain& c, ImageTex& t) {
    SafeRelease(t.upload);
    SafeRelease(t.res);
    if (t.cpu.ptr) {
        ImGui_ImplDX12_InitInfo info;
        info.UserData = &c;
        SrvFree(&info, t.cpu, t.gpu);
        t.cpu = {};
        t.gpu = {};
    }
}

// The GPU must be idle (WaitAll) or the device going away.
void ReleaseImages(Chain& c) {
    for (auto& [path, t] : c.images) FreeImage(c, t);
    c.images.clear();
}

// Drops the least recently drawn texture the GPU no longer uses; false when none can go.
bool EvictOneImage(Chain& c) {
    const UINT64 done = c.fence ? c.fence->GetCompletedValue() : 0;
    auto victim = c.images.end();
    for (auto it = c.images.begin(); it != c.images.end(); ++it) {
        const ImageTex& t = it->second;
        if (!t.res || t.lastFrame >= G->frames || t.lastFence > done || t.uploadFence > done) continue;
        if (victim == c.images.end() || t.lastFrame < victim->second.lastFrame) victim = it;
    }
    if (victim == c.images.end()) return false;
    FreeImage(c, victim->second);
    c.images.erase(victim);
    return true;
}

bool UploadImage(Chain& c, ImageTex& t) {
    const imgdec::Pixels& px = t.pending;
    std::size_t live = 0;
    for (auto& [path, other] : c.images) live += other.res ? 1 : 0;
    while (live >= kMaxImages && EvictOneImage(c)) --live;
    if (live >= kMaxImages) return false;
    D3D12_CPU_DESCRIPTOR_HANDLE cpu{};
    D3D12_GPU_DESCRIPTOR_HANDLE gpu{};
    if (!SrvTryAlloc(c, &cpu, &gpu)) {
        if (!EvictOneImage(c) || !SrvTryAlloc(c, &cpu, &gpu)) return false;
    }
    D3D12_HEAP_PROPERTIES def{D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = px.w;
    rd.Height = px.h;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    rd.SampleDesc.Count = 1;
    ID3D12Resource* res = nullptr;
    ID3D12Resource* upload = nullptr;
    auto fail = [&] {
        SafeRelease(upload);
        SafeRelease(res);
        ImGui_ImplDX12_InitInfo info;
        info.UserData = &c;
        SrvFree(&info, cpu, gpu);
        return false;
    };
    if (FAILED(c.device->CreateCommittedResource(&def, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                 IID_PPV_ARGS(&res))))
        return fail();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
    UINT rows = 0;
    UINT64 rowBytes = 0, total = 0;
    c.device->GetCopyableFootprints(&rd, 0, 1, 0, &fp, &rows, &rowBytes, &total);
    D3D12_HEAP_PROPERTIES up{D3D12_HEAP_TYPE_UPLOAD};
    D3D12_RESOURCE_DESC bd{};
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bd.Width = total;
    bd.Height = 1;
    bd.DepthOrArraySize = 1;
    bd.MipLevels = 1;
    bd.SampleDesc.Count = 1;
    bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(c.device->CreateCommittedResource(&up, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                 IID_PPV_ARGS(&upload))))
        return fail();
    void* mapped = nullptr;
    D3D12_RANGE none{0, 0};
    if (FAILED(upload->Map(0, &none, &mapped))) return fail();
    const std::size_t srcPitch = static_cast<std::size_t>(px.w) * 4;
    for (UINT y = 0; y < rows && y < px.h; ++y)
        std::memcpy(static_cast<std::uint8_t*>(mapped) + fp.Offset + std::size_t(y) * fp.Footprint.RowPitch,
                    px.rgba.data() + std::size_t(y) * srcPitch, srcPitch);
    upload->Unmap(0, nullptr);
    D3D12_TEXTURE_COPY_LOCATION dst{res, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    dst.SubresourceIndex = 0;
    D3D12_TEXTURE_COPY_LOCATION src{upload, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
    src.PlacedFootprint = fp;
    c.list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    auto toSrv = Transition(res, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    c.list->ResourceBarrier(1, &toSrv);
    D3D12_SHADER_RESOURCE_VIEW_DESC sd{};
    sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sd.Texture2D.MipLevels = 1;
    c.device->CreateShaderResourceView(res, &sd, cpu);
    t.res = res;
    t.upload = upload;
    t.uploadFence = c.fenceLast + 1;  // the Signal after this frame's ExecuteCommandLists
    t.cpu = cpu;
    t.gpu = gpu;
    t.w = px.w;
    t.h = px.h;
    t.pending = imgdec::Pixels{};
    return true;
}

// Before DrawItems, on the frame's open command list: frees finished upload buffers, asks the decoder for
// new pictures and uploads up to kImageUploadsPerFrame of them.
void PrepareImages(Chain& c, const draw::Frame& frame) {
    const UINT64 done = c.fence ? c.fence->GetCompletedValue() : 0;
    for (auto& [path, t] : c.images)
        if (t.upload && t.uploadFence <= done) SafeRelease(t.upload);
    int uploads = 0;
    for (const draw::Item& it : frame) {
        if (it.kind != draw::Item::Kind::Image) continue;
        ImageTex& t = c.images[it.text];
        t.lastFrame = G->frames;
        t.lastFence = c.fenceLast + 1;
        if (t.res || t.failed) continue;
        if (t.pending.rgba.empty()) {
            switch (imgdec::Request(it.text, &t.pending)) {
                case imgdec::State::Failed: t.failed = true; SHVI_LOG("overlay: picture %s could not be decoded", it.text.c_str()); continue;
                case imgdec::State::Pending: continue;
                case imgdec::State::Ready: break;
            }
        }
        if (uploads >= kImageUploadsPerFrame || t.pending.rgba.empty()) continue;
        if (UploadImage(c, t)) ++uploads;
        else if (!t.loggedFull) { t.loggedFull = true; SHVI_LOG("overlay: no room on the GPU for picture %s (%zu cached)", it.text.c_str(), c.images.size()); }
    }
    // pictures nobody drew for a while and that never uploaded: forget them (keeps the map small)
    if (c.images.size() > kMaxImages * 2) {
        for (auto it = c.images.begin(); it != c.images.end();) {
            if (!it->second.res && it->second.lastFrame + 600 < G->frames) it = c.images.erase(it);
            else ++it;
        }
    }
}

void DrawImage(const Chain& c, ImDrawList* dl, const draw::Item& it, float W, float H) {
    auto f = c.images.find(it.text);
    if (f == c.images.end() || !f->second.res) return;
    const ImageTex& t = f->second;
    ImVec2 p0(it.x * W, it.y * H), p1((it.x + it.w) * W, (it.y + it.h) * H);
    ImVec2 uv0(0, 0), uv1(1, 1);
    const float rw = p1.x - p0.x, rh = p1.y - p0.y;
    if (!(rw > 0.0f) || !(rh > 0.0f) || !t.w || !t.h) return;
    const float tw = static_cast<float>(t.w), th = static_cast<float>(t.h);
    if (it.flags == draw::kImageContain) {
        const float s = std::min(rw / tw, rh / th), dw = tw * s, dh = th * s;
        p0 = ImVec2(p0.x + (rw - dw) * 0.5f, p0.y + (rh - dh) * 0.5f);
        p1 = ImVec2(p0.x + dw, p0.y + dh);
    } else if (it.flags == draw::kImageCover) {
        const float s = std::max(rw / tw, rh / th), fx = rw / (tw * s), fy = rh / (th * s);
        uv0 = ImVec2(0.5f - fx * 0.5f, 0.5f - fy * 0.5f);
        uv1 = ImVec2(0.5f + fx * 0.5f, 0.5f + fy * 0.5f);
    }
    const ImTextureRef tex(static_cast<ImTextureID>(t.gpu.ptr));
    const float r = it.radius * H;
    if (r > 0.0f) dl->AddImageRounded(tex, p0, p1, uv0, uv1, Col(it.rgba), r, ImDrawFlags_RoundAll);
    else dl->AddImage(tex, p0, p1, uv0, uv1, Col(it.rgba));
}

// The pointer while a menu has it (ui_win.h): an arrow with a dark outline, sized to the screen height.
void DrawCursor(ImDrawList* dl, float x, float y, float H) {
    const float s = std::max(12.0f, H * 0.022f);
    const ImVec2 pts[7] = {ImVec2(x, y),
                           ImVec2(x, y + s),
                           ImVec2(x + s * 0.27f, y + s * 0.76f),
                           ImVec2(x + s * 0.47f, y + s * 1.15f),
                           ImVec2(x + s * 0.62f, y + s * 1.08f),
                           ImVec2(x + s * 0.43f, y + s * 0.70f),
                           ImVec2(x + s * 0.74f, y + s * 0.70f)};
    dl->AddConcavePolyFilled(pts, 7, IM_COL32(255, 255, 255, 255));
    dl->AddPolyline(pts, 7, IM_COL32(10, 10, 16, 230), std::max(1.0f, s * 0.08f), ImDrawFlags_Closed);
}

// How the overlay draws on a format. Rtv: ImGui straight into the back buffer.
// Composite: ImGui into an 8-bit offscreen target, blended over the back buffer in
// linear light (scRGB: sRGB -> linear, x kScRgbWhite).
enum class FormatPath { Rtv, Composite, Skip };

// 200 nits paper white / 80 nits (scRGB 1.0).
constexpr float kScRgbWhite = 2.5f;

FormatPath PathFor(DXGI_FORMAT f) {
    switch (f) {
        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_R10G10B10A2_UNORM:  // SDR values written unchanged (dim under HDR10), logged once
            return FormatPath::Rtv;
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
            return FormatPath::Composite;
        default:
            return FormatPath::Skip;
    }
}

// Fullscreen triangle; the offscreen target holds premultiplied sRGB-encoded colour
// (ImGui's alpha blend onto transparent black). Un-premultiply, decode, scale, re-premultiply.
constexpr char kCompositeHlsl[] = R"(
Texture2D t0 : register(t0);
SamplerState s0 : register(s0);
struct V { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
V vs(uint id : SV_VertexID) {
    V o;
    o.uv = float2((id << 1) & 2, id & 2);
    o.pos = float4(o.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}
float3 ToLinear(float3 c) {
    return c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
}
float4 ps(V i) : SV_Target {
    float4 c = t0.Sample(s0, i.uv);
    if (c.a <= 0.0) return float4(0, 0, 0, 0);
    float3 lin = ToLinear(saturate(c.rgb / c.a)) * WHITE;
    return float4(lin * c.a, c.a);
}
)";

bool BuildCompositePipeline(Chain& c) {
    if (c.compositePso) return true;
    D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, 0};
    D3D12_ROOT_PARAMETER param{};
    param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    param.DescriptorTable.NumDescriptorRanges = 1;
    param.DescriptorTable.pDescriptorRanges = &range;
    param.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_STATIC_SAMPLER_DESC sampler{};
    sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.MaxLOD = D3D12_FLOAT32_MAX;
    sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_ROOT_SIGNATURE_DESC rd{1, &param, 1, &sampler, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    ID3DBlob* blob = nullptr;
    ID3DBlob* errors = nullptr;
    HRESULT hr = D3D12SerializeRootSignature(&rd, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors);
    SafeRelease(errors);
    if (FAILED(hr)) return false;
    hr = c.device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                       IID_PPV_ARGS(&c.compositeRoot));
    SafeRelease(blob);
    if (FAILED(hr)) return false;

    char white[32];
    std::snprintf(white, sizeof(white), "%.4f", kScRgbWhite);
    const D3D_SHADER_MACRO defines[] = {{"WHITE", white}, {nullptr, nullptr}};
    ID3DBlob* vs = nullptr;
    ID3DBlob* ps = nullptr;
    bool ok = SUCCEEDED(D3DCompile(kCompositeHlsl, sizeof(kCompositeHlsl) - 1, nullptr, defines, nullptr, "vs",
                                   "vs_5_0", 0, 0, &vs, nullptr)) &&
              SUCCEEDED(D3DCompile(kCompositeHlsl, sizeof(kCompositeHlsl) - 1, nullptr, defines, nullptr, "ps",
                                   "ps_5_0", 0, 0, &ps, &errors));
    if (errors) {
        SHVI_LOG("overlay: composite shader: %s", static_cast<const char*>(errors->GetBufferPointer()));
        SafeRelease(errors);
    }
    if (ok) {
        D3D12_GRAPHICS_PIPELINE_STATE_DESC pd{};
        pd.pRootSignature = c.compositeRoot;
        pd.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
        pd.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
        auto& bl = pd.BlendState.RenderTarget[0];
        bl.BlendEnable = TRUE;
        bl.SrcBlend = D3D12_BLEND_ONE;
        bl.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
        bl.BlendOp = D3D12_BLEND_OP_ADD;
        bl.SrcBlendAlpha = D3D12_BLEND_ONE;
        bl.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
        bl.BlendOpAlpha = D3D12_BLEND_OP_ADD;
        bl.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        pd.SampleMask = UINT_MAX;
        pd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        pd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        pd.RasterizerState.DepthClipEnable = TRUE;
        pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        pd.NumRenderTargets = 1;
        pd.RTVFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
        pd.SampleDesc.Count = 1;
        ok = SUCCEEDED(c.device->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(&c.compositePso)));
    }
    SafeRelease(vs);
    SafeRelease(ps);
    return ok;
}

bool BuildOffscreen(Chain& c) {
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = c.width;
    rd.Height = c.height;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    rd.SampleDesc.Count = 1;
    rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    D3D12_CLEAR_VALUE clear{DXGI_FORMAT_R8G8B8A8_UNORM, {0, 0, 0, 0}};
    if (FAILED(c.device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd,
                                                 D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &clear,
                                                 IID_PPV_ARGS(&c.offscreen))))
        return false;
    D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1};
    if (FAILED(c.device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&c.offscreenRtvHeap)))) return false;
    c.device->CreateRenderTargetView(c.offscreen, nullptr, c.offscreenRtvHeap->GetCPUDescriptorHandleForHeapStart());
    ImGui_ImplDX12_InitInfo info;
    info.UserData = &c;
    SrvAlloc(&info, &c.offscreenSrvCpu, &c.offscreenSrvGpu);
    c.offscreenSrv = true;
    c.device->CreateShaderResourceView(c.offscreen, nullptr, c.offscreenSrvCpu);
    return true;
}

// Builds the per-buffer state (and, the first time, ImGui) for desc d.
// Menu faces from the system font folder: Segoe UI, Segoe UI Bold, Bahnschrift (a narrow display face for
// titles). A missing file falls back to the built-in vector font, so text always draws. The SDK's
// ui::TextWidth uses these faces' advance widths to fit labels into a panel.
void LoadFonts(Chain& c, ImGuiIO& io) {
    char dir[MAX_PATH] = {};
    UINT n = GetWindowsDirectoryA(dir, MAX_PATH);
    std::string fonts = (n > 0 && n < MAX_PATH) ? std::string(dir) + "\\Fonts\\" : std::string("C:\\Windows\\Fonts\\");
    static const char* const kFiles[draw::kFontCount] = {"segoeui.ttf", "segoeuib.ttf", "bahnschrift.ttf", "ARIALNB.TTF"};
    for (int i = 0; i < draw::kFontCount; ++i) {
        std::string path = fonts + kFiles[i];
        if (GetFileAttributesA(path.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
        ImFontConfig cfg;
        cfg.OversampleH = 2;
        c.fonts[i] = io.Fonts->AddFontFromFileTTF(path.c_str(), 0.0f, &cfg);
        if (!c.fonts[i]) continue;
        // Fallbacks merged into every face, for menus in other languages: Arial for the Arabic letter forms
        // (the SDK draws Arabic pre-shaped), Microsoft YaHei for Chinese. Each file is read once and shared by
        // all faces (the atlas does not own or copy it); glyphs are rasterised only when drawn.
        for (const char* fb : {"arial.ttf", "msyh.ttc"}) {
            static std::unordered_map<std::string, std::vector<char>> data;
            auto& bytes = data[fb];
            if (bytes.empty()) {
                if (std::FILE* f = std::fopen((fonts + fb).c_str(), "rb")) {
                    std::fseek(f, 0, SEEK_END);
                    const long size = std::ftell(f);
                    std::fseek(f, 0, SEEK_SET);
                    if (size > 0 && size < 64L * 1024 * 1024) {
                        bytes.resize(static_cast<std::size_t>(size));
                        if (std::fread(bytes.data(), 1, bytes.size(), f) != bytes.size()) bytes.clear();
                    }
                    std::fclose(f);
                }
            }
            if (bytes.empty()) continue;
            ImFontConfig merge;
            merge.MergeMode = true;
            merge.FontDataOwnedByAtlas = false;
            merge.OversampleH = 1;
            io.Fonts->AddFontFromMemoryTTF(bytes.data(), static_cast<int>(bytes.size()), 0.0f, &merge);
        }
    }
    if (!c.fonts[draw::kFontRegular]) c.fonts[draw::kFontRegular] = io.Fonts->AddFontDefaultVector();
    SHVI_LOG("overlay: fonts %s / %s / %s / %s", c.fonts[0] ? "regular" : "-", c.fonts[1] ? "bold" : "-",
             c.fonts[2] ? "display" : "-", c.fonts[3] ? "condensed" : "-");
}

bool Build(Chain& c, const DXGI_SWAP_CHAIN_DESC1& d) {
    c.width = d.Width;
    c.height = d.Height;
    c.format = d.Format;
    c.bufferCount = d.BufferCount;
    if (!c.fence) {
        if (FAILED(c.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&c.fence)))) return false;
        c.event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    }
    D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, d.BufferCount};
    if (FAILED(c.device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&c.rtvHeap)))) return false;
    c.rtvSize = c.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    c.buffers.resize(d.BufferCount);
    for (auto& b : c.buffers) {
        if (FAILED(c.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&b.alloc))))
            return false;
        b.fenceValue = 0;
    }
    if (FAILED(c.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, c.buffers[0].alloc, nullptr,
                                           IID_PPV_ARGS(&c.list))))
        return false;
    c.list->Close();

    if (!c.imgui) {
        ImGuiContext* prev = ImGui::GetCurrentContext();
        c.imgui = ImGui::CreateContext();
        ImGui::SetCurrentContext(c.imgui);
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.LogFilename = nullptr;
        LoadFonts(c, io);
        ImGui::SetCurrentContext(prev);
    }
    if (!c.srvHeap) {
        D3D12_DESCRIPTOR_HEAP_DESC sd{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kSrvDescriptors,
                                      D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
        if (FAILED(c.device->CreateDescriptorHeap(&sd, IID_PPV_ARGS(&c.srvHeap)))) return false;
        c.srvSize = c.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    }
    const bool composite = PathFor(d.Format) == FormatPath::Composite;
    if (composite && (!BuildCompositePipeline(c) || !BuildOffscreen(c))) return false;
    DXGI_FORMAT rtvFormat = composite ? DXGI_FORMAT_R8G8B8A8_UNORM : d.Format;
    ImGui::SetCurrentContext(c.imgui);
    if (c.backendInit && (c.backendFormat != rtvFormat || c.backendFrames != d.BufferCount)) {
        ImGui_ImplDX12_Shutdown();  // the GPU is idle: WaitAll ran before the rebuild
        c.backendInit = false;
    }
    if (!c.backendInit) {
        ImGui_ImplDX12_InitInfo info;
        info.Device = c.device;
        info.CommandQueue = c.queue;
        info.NumFramesInFlight = static_cast<int>(d.BufferCount);
        info.RTVFormat = rtvFormat;
        info.DSVFormat = DXGI_FORMAT_UNKNOWN;
        info.UserData = &c;
        info.SrvDescriptorHeap = c.srvHeap;
        info.SrvDescriptorAllocFn = &SrvAlloc;
        info.SrvDescriptorFreeFn = &SrvFree;
        if (!ImGui_ImplDX12_Init(&info)) return false;
        c.backendInit = true;
        c.backendFormat = rtvFormat;
        c.backendFrames = d.BufferCount;
    }
    c.built = true;
    return true;
}

ImU32 Col(std::uint32_t rgba) {
    return IM_COL32((rgba >> 24) & 0xFF, (rgba >> 16) & 0xFF, (rgba >> 8) & 0xFF, rgba & 0xFF);
}

// Each channel of a and b mixed by t (0: a, 1: b).
ImU32 LerpCol(ImU32 a, ImU32 b, float t) {
    t = t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t;
    ImU32 out = 0;
    for (int sh = 0; sh < 32; sh += 8) {
        const float ca = static_cast<float>((a >> sh) & 0xFF), cb = static_cast<float>((b >> sh) & 0xFF);
        out |= static_cast<ImU32>(ca + (cb - ca) * t + 0.5f) << sh;
    }
    return out;
}

// UI_DRAW_RECT_EX (draw.h Item's rect extras): rounded corners, outlines, gradients and the skewed
// parallelogram of a tab. A plain UI_DRAW_RECT has none of them and draws as before. Gradients recolour the
// vertices the shape was built from, so rounded corners and anti-aliased edges follow the gradient too.
void DrawRect(ImDrawList* dl, const draw::Item& it, float W, float H, ImU32 col) {
    const ImVec2 p0(it.x * W, it.y * H), p1((it.x + it.w) * W, (it.y + it.h) * H);
    const bool gradient = (it.flags & draw::kRectGradient) != 0, vertical = (it.flags & draw::kRectVertical) != 0;
    const float t = it.thickness * H;
    if (!gradient && it.radius <= 0.0f && t <= 0.0f && it.skew == 0.0f) {
        dl->AddRectFilled(p0, p1, col);
        return;
    }
    const int first = dl->VtxBuffer.Size;
    if (it.skew != 0.0f) {  // parallelogram: the top edge shifted right; corners stay square
        const float sk = it.skew * W;
        const ImVec2 q1(p0.x + sk, p0.y), q2(p1.x + sk, p0.y), q3(p1.x, p1.y), q4(p0.x, p1.y);
        if (t > 0.0f) dl->AddQuad(q1, q2, q3, q4, col, std::max(1.0f, t));
        else dl->AddQuadFilled(q1, q2, q3, q4, col);
    } else {
        float r = it.radius * H;
        r = std::min(r, 0.5f * std::min(std::fabs(p1.x - p0.x), std::fabs(p1.y - p0.y)));
        ImDrawFlags corners = ImDrawFlags_None;
        if (it.flags & draw::kCornerTopLeft) corners |= ImDrawFlags_RoundTopLeft;
        if (it.flags & draw::kCornerTopRight) corners |= ImDrawFlags_RoundTopRight;
        if (it.flags & draw::kCornerBottomLeft) corners |= ImDrawFlags_RoundBottomLeft;
        if (it.flags & draw::kCornerBottomRight) corners |= ImDrawFlags_RoundBottomRight;
        if (r <= 0.0f) corners = ImDrawFlags_RoundNone;
        else if (corners == ImDrawFlags_None) corners = ImDrawFlags_RoundAll;
        if (t > 0.0f) dl->AddRect(p0, p1, col, r, std::max(1.0f, t), corners);
        else dl->AddRectFilled(p0, p1, col, r, corners);
    }
    if (!gradient) return;
    const ImU32 col2 = Col(it.rgba2);
    const float a = vertical ? p0.y : p0.x, len = vertical ? p1.y - p0.y : p1.x - p0.x;
    if (!(std::fabs(len) > 0.0f)) return;
    const ImU32 baseAlpha = (col >> IM_COL32_A_SHIFT) & 0xFF;
    for (int v = first; v < dl->VtxBuffer.Size; ++v) {
        ImDrawVert& vert = dl->VtxBuffer[v];
        const ImU32 mixed = LerpCol(col, col2, ((vertical ? vert.pos.y : vert.pos.x) - a) / len);
        // the anti-aliasing fringe was made with a lower alpha than the shape: keep its falloff
        const ImU32 aaAlpha = (vert.col >> IM_COL32_A_SHIFT) & 0xFF;
        if (aaAlpha < baseAlpha) {
            const ImU32 ma = (mixed >> IM_COL32_A_SHIFT) & 0xFF;
            vert.col = (mixed & ~IM_COL32_A_MASK) | ((baseAlpha ? ma * aaAlpha / baseAlpha : 0) << IM_COL32_A_SHIFT);
        } else {
            vert.col = mixed;
        }
    }
}

void DrawItems(const Chain& c, ImDrawList* dl, const draw::Frame& frame, float W, float H) {
    ImFont* fallback = c.fonts[draw::kFontRegular] ? c.fonts[draw::kFontRegular] : ImGui::GetFont();
    for (const draw::Item& it : frame) {
        ImFont* font = it.font >= 0 && it.font < draw::kFontCount && c.fonts[it.font] ? c.fonts[it.font] : fallback;
        ImU32 col = Col(it.rgba);
        if (it.kind == draw::Item::Kind::Rect) {
            DrawRect(dl, it, W, H, col);
            continue;
        }
        if (it.kind == draw::Item::Kind::Image) {
            if (it.flags != draw::kImagePointer) DrawImage(c, dl, it, W, H);  // the pointer goes last, over everything
            continue;
        }
        float size = it.scale * H * kTextScale;
        if (!(size >= 1.0f) || it.text.empty()) continue;
        const char* b = it.text.data();
        const char* e = b + it.text.size();
        ImVec2 ts = font->CalcTextSizeA(size, FLT_MAX, 0.0f, b, e);
        float px = it.x * W;
        if (it.align == 1) px -= ts.x * 0.5f;
        else if (it.align == 2) px -= ts.x;
        dl->AddText(font, size, ImVec2(px, it.y * H), col, b, e);
    }
}

// ------------------------------------------------------------------ the present step
// Everything the step acquires lives here, outside the SEH frame: after a fault OnPresent
// still releases the back buffer (a leaked reference would fail the host's ResizeBuffers).
struct FrameArgs {
    IDXGISwapChain* sc = nullptr;
    IDXGISwapChain3* sc3 = nullptr;
    ID3D12Resource* bb = nullptr;
    std::shared_ptr<const draw::Frame> frame;
};

struct CallbackArgs {
    PresentFn fn;
    void* user;
    const PresentContext* ctx;
};

void RunCallback(void* p) {
    auto* a = static_cast<CallbackArgs*>(p);
    a->fn(*a->ctx, a->user);
}

// Each callback under its own SEH guard: a fault unregisters that callback only.
void RunCallbacks(const PresentContext& ctx) {
    auto callbacks = G->callbacks;  // a callback may (un)register
    for (auto& [fn, user] : callbacks) {
        CallbackArgs a{fn, user, &ctx};
        DWORD code = 0;
        void* addr = nullptr;
        if (SehRun(&RunCallback, &a, &code, &addr)) continue;
        SHVI_LOG("overlay: present callback %s faulted (0x%08lX at %s); unregistered",
                 ModuleRva(reinterpret_cast<const void*>(fn)).c_str(), static_cast<unsigned long>(code),
                 ModuleRva(addr).c_str());
        UnregisterPresent(fn, user);
    }
}

void DrawFrame(void* p) {
    auto* a = static_cast<FrameArgs*>(p);
    Chain& c = G->chain;
    IDXGISwapChain3*& sc3 = a->sc3;  // held in FrameArgs: released by OnPresent even after a fault
    if (FAILED(a->sc->QueryInterface(IID_PPV_ARGS(&sc3)))) return;
    DXGI_SWAP_CHAIN_DESC1 d{};
    sc3->GetDesc1(&d);
    if (c.built && (d.Width != c.width || d.Height != c.height || d.Format != c.format ||
                    d.BufferCount != c.bufferCount)) {
        WaitAll(c);  // resized behind our back (no resize hook ran): rebuild
        ReleaseBuffers(c);
    }
    const FormatPath path = PathFor(d.Format);
    if (c.formatLogged != d.Format) {
        c.formatLogged = d.Format;
        if (path == FormatPath::Skip)
            SHVI_LOG("overlay: swap chain format %u not supported; not drawing", static_cast<unsigned>(d.Format));
        else if (d.Format == DXGI_FORMAT_R10G10B10A2_UNORM)
            SHVI_LOG("overlay: R10G10B10A2 swap chain: SDR values written unchanged (dim if the output is HDR10)");
        else if (path == FormatPath::Composite)
            SHVI_LOG("overlay: FP16 swap chain: composited as scRGB, paper white %.1f", kScRgbWhite);
    }
    if (path == FormatPath::Skip) {
        c.width = d.Width, c.height = d.Height, c.format = d.Format;
        return;
    }
    if (!c.built && !Build(c, d)) {
        SHVI_LOG("overlay: building D3D12 state failed; overlay off");
        G->disabled = true;
        ReleaseBuffers(c);
        return;
    }

    UINT i = sc3->GetCurrentBackBufferIndex();
    if (i >= c.buffers.size()) {
        return;
    }
    BufferState& b = c.buffers[i];
    WaitFence(c, b.fenceValue);  // normally already complete
    ID3D12Resource*& bb = a->bb;
    if (FAILED(sc3->GetBuffer(i, IID_PPV_ARGS(&bb)))) {
        return;
    }
    if (G->faultNextFrame) {  // testing::FaultNextFrame: fault with the back buffer held
        G->faultNextFrame = false;
        *static_cast<volatile int*>(nullptr) = 1;
    }
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = c.rtvHeap->GetCPUDescriptorHandleForHeapStart();
    rtv.ptr += SIZE_T(i) * c.rtvSize;
    c.device->CreateRenderTargetView(bb, nullptr, rtv);
    b.alloc->Reset();
    c.list->Reset(b.alloc, nullptr);
    const bool composite = path == FormatPath::Composite;
    D3D12_RESOURCE_BARRIER barriers[2] = {
        Transition(bb, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET),
        Transition(c.offscreen, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET),
    };
    c.list->ResourceBarrier(composite ? 2 : 1, barriers);
    D3D12_CPU_DESCRIPTOR_HANDLE imguiRtv = rtv;
    if (composite) {
        imguiRtv = c.offscreenRtvHeap->GetCPUDescriptorHandleForHeapStart();
        const float transparent[4] = {0, 0, 0, 0};
        c.list->ClearRenderTargetView(imguiRtv, transparent, 0, nullptr);
    }
    c.list->OMSetRenderTargets(1, &imguiRtv, FALSE, nullptr);
    D3D12_VIEWPORT vp{0, 0, float(d.Width), float(d.Height), 0, 1};
    D3D12_RECT sr{0, 0, LONG(d.Width), LONG(d.Height)};
    c.list->RSSetViewports(1, &vp);
    c.list->RSSetScissorRects(1, &sr);
    c.list->SetDescriptorHeaps(1, &c.srvHeap);

    ImGui::SetCurrentContext(c.imgui);
    ImGuiIO& io = ImGui::GetIO();
    // A chain shown 1:1 from the top left (DXGI_SCALING_NONE, KLBF Lab v26.11.15's letterbox) may have buffers
    // bigger than its window: only the client-sized top-left part is seen, so the menu is laid out in that part.
    float drawW = float(d.Width), drawH = float(d.Height);
    {
        HWND hwnd = nullptr;
        RECT rc{};
        if (SUCCEEDED(sc3->GetHwnd(&hwnd)) && hwnd && GetClientRect(hwnd, &rc) && rc.right > 0 && rc.bottom > 0) {
            if (d.Scaling == DXGI_SCALING_NONE) {
                drawW = std::min(drawW, float(rc.right));
                drawH = std::min(drawH, float(rc.bottom));
                uiwin::SetView(hwnd, drawW, drawH);  // buffer pixels are client pixels here
            } else {
                uiwin::SetView(hwnd, float(rc.right), float(rc.bottom));  // the buffer is stretched over the client
            }
        }
    }
    io.DisplaySize = ImVec2(float(d.Width), float(d.Height));
    io.DeltaTime = 1.0f / 60.0f;
    ImGui_ImplDX12_NewFrame();
    ImGui::NewFrame();
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    std::shared_ptr<const draw::Frame>& frame = a->frame;
    frame = G->list ? G->list->Front() : nullptr;
    // Stale cut-off: ticks publish every frame, so a generation that stops moving means ticks stopped.
    const ULONGLONG now = GetTickCount64();
    const std::uint64_t gen = G->list ? G->list->Generation() : 0;
    if (gen != G->seenGeneration || G->generationSeenAt == 0) {
        G->seenGeneration = gen;
        G->generationSeenAt = now;
    }
    const bool stale = now - G->generationSeenAt > kStaleFrameMs;
    if (frame && !stale) {
        PrepareImages(c, *frame);
        DrawItems(c, dl, *frame, drawW, drawH);
    }
    const draw::Item* pointer = nullptr;  // the menu's own, once its picture is on the GPU
    if (frame && !stale)
        for (const draw::Item& it : *frame)
            if (it.kind == draw::Item::Kind::Image && it.flags == draw::kImagePointer)
                if (auto f = c.images.find(it.text); f != c.images.end() && f->second.res) pointer = &it;
    if (float mx = 0, my = 0; uiwin::CursorForPresent(&mx, &my, pointer != nullptr)) {
        if (pointer) {
            draw::Item at = *pointer;
            at.x += mx, at.y += my;
            DrawImage(c, dl, at, drawW, drawH);
        } else {
            DrawCursor(dl, mx * drawW, my * drawH, drawH);
        }
    }
    if (G->testPattern) dl->AddRectFilled(ImVec2(8, 8), ImVec2(72, 40), IM_COL32(255, 0, 255, 255));
    ImGui::Render();
    ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), c.list);

    if (composite) {
        auto toSrv = Transition(c.offscreen, D3D12_RESOURCE_STATE_RENDER_TARGET,
                                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        c.list->ResourceBarrier(1, &toSrv);
        c.list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
        c.list->RSSetViewports(1, &vp);
        c.list->RSSetScissorRects(1, &sr);
        c.list->SetGraphicsRootSignature(c.compositeRoot);
        c.list->SetPipelineState(c.compositePso);
        c.list->SetDescriptorHeaps(1, &c.srvHeap);
        c.list->SetGraphicsRootDescriptorTable(0, c.offscreenSrvGpu);
        c.list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        c.list->DrawInstanced(3, 1, 0, 0);
    }

    // Back buffer bound as RTV 0 for the callbacks (ImGui left its own state behind).
    c.list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    c.list->RSSetViewports(1, &vp);
    c.list->RSSetScissorRects(1, &sr);
    PresentContext ctx{d.Width, d.Height, static_cast<std::uint32_t>(d.Format), i, sc3, c.device, c.queue, c.list};
    RunCallbacks(ctx);

    auto barrier = Transition(bb, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
    c.list->ResourceBarrier(1, &barrier);
    if (HRESULT hr = c.list->Close(); FAILED(hr)) {
        // A callback broke the list (closed it, recorded something invalid). Executing it could
        // remove the game's device; drop the frame and turn the overlay off instead.
        G->disabled = true;
        SHVI_LOG("overlay: command list Close failed (0x%08lX) after the present callbacks; overlay off for "
                 "this session", static_cast<unsigned long>(hr));
        return;
    }
    ID3D12CommandList* lists[] = {c.list};
    c.queue->ExecuteCommandLists(1, lists);
    c.queue->Signal(c.fence, ++c.fenceLast);
    b.fenceValue = c.fenceLast;
    ++G->frames;
}

// The swap chain's queue from the creation hooks (AddRef'd), or null.
ID3D12CommandQueue* TakeCreationQueue(IDXGISwapChain* sc) {
    std::lock_guard<std::mutex> lock(G->mapMu);
    auto it = G->queues.find(sc);
    if (it == G->queues.end()) return nullptr;
    it->second->AddRef();
    return it->second;
}

void HookChainVtable(IDXGISwapChain* sc);

bool Attach(IDXGISwapChain* sc, ID3D12CommandQueue* queue, QueueSource source) {
    ID3D12Device* device = nullptr;
    if (FAILED(queue->GetDevice(IID_PPV_ARGS(&device)))) {
        queue->Release();
        return false;
    }
    Chain& c = G->chain;
    if (c.device) {  // re-attach after a re-created swap chain: drop everything bound to the old device/queue
        WaitAll(c);
        ReleaseBuffers(c);
        if (c.backendInit) {
            ImGui::SetCurrentContext(c.imgui);
            ImGui_ImplDX12_Shutdown();
            c.backendInit = false;
        }
        ReleaseImages(c);
        SafeRelease(c.srvHeap);
        std::memset(c.srvUsed, 0, sizeof(c.srvUsed));
        SafeRelease(c.compositePso);
        SafeRelease(c.compositeRoot);
        SafeRelease(c.fence);
        c.fenceLast = 0;
        SafeRelease(c.queue);
        SafeRelease(c.device);
    }
    c.sc = sc;
    c.queue = queue;  // keeps the reference
    c.device = device;
    c.source = source;
    G->haveChain = true;
    SHVI_LOG("overlay: attached (queue via %s) to swap chain %p",
             source == QueueSource::Creation ? "creation hook" : "ExecuteCommandLists", static_cast<void*>(sc));
    HookChainVtable(sc);
    return true;
}

// True when sc is the swap chain the overlay draws on (attaching it if it is the first).
bool SelectChain(IDXGISwapChain* sc, ID3D12CommandQueue* lastDirect) {
    if (G->haveChain) {
        if (G->chain.sc == sc) {
            G->othersSinceOurs = 0;
            return true;
        }
        if (!G->loggedOther) {
            G->loggedOther = true;
            SHVI_LOG("overlay: another swap chain %p presents; passed through", static_cast<void*>(sc));
        }
        // Takeover: the game replaced its swap chain (fullscreen/HDR toggle, device recovery) and the
        // old one stopped presenting. A D3D12 swap chain seen by the creation hooks takes its place.
        if (++G->othersSinceOurs < kTakeoverPresents) return false;
        ID3D12CommandQueue* q = TakeCreationQueue(sc);
        if (!q) return false;
        IDXGISwapChain* old = G->chain.sc;
        SHVI_LOG("overlay: swap chain %p stopped presenting; %p takes over", static_cast<void*>(old),
                 static_cast<void*>(sc));
        {
            std::lock_guard<std::mutex> lock(G->mapMu);
            if (auto it = G->queues.find(old); it != G->queues.end()) {
                it->second->Release();
                G->queues.erase(it);
            }
        }
        G->othersSinceOurs = 0;
        G->loggedOther = false;
        return Attach(sc, q, QueueSource::Creation);
    }
    if (ID3D12CommandQueue* q = TakeCreationQueue(sc)) return Attach(sc, q, QueueSource::Creation);

    // Late attach: a swap chain created before Install. Use the last DIRECT queue that
    // executed on this thread, if it belongs to the swap chain's device.
    if (G->fallbackGaveUp) return false;
    if (lastDirect) {
        ID3D12Device* scDevice = nullptr;
        ID3D12Device* qDevice = nullptr;
        bool match = SUCCEEDED(sc->GetDevice(IID_PPV_ARGS(&scDevice))) &&
                     SUCCEEDED(lastDirect->GetDevice(IID_PPV_ARGS(&qDevice))) && scDevice == qDevice;
        SafeRelease(scDevice);
        SafeRelease(qDevice);
        if (match) {
            lastDirect->AddRef();
            return Attach(sc, lastDirect, QueueSource::ExecuteFallback);
        }
    }
    if (++G->unmatchedPresents >= kFallbackPresents) {
        G->fallbackGaveUp = true;
        SHVI_LOG("overlay: no D3D12 queue found for the presenting swap chain after %d presents; "
                 "only swap chains created from now on can attach", kFallbackPresents);
    }
    return false;
}

void OnPresent(IDXGISwapChain* sc, ID3D12CommandQueue* lastDirect) {
    std::lock_guard<std::recursive_mutex> lock(G->mu);
    if (!G->enabled || G->disabled || !SelectChain(sc, lastDirect)) return;
    FrameArgs a;
    a.sc = sc;
    DWORD code = 0;
    void* addr = nullptr;
    if (!SehRun(&DrawFrame, &a, &code, &addr)) {
        G->disabled = true;
        SHVI_LOG("overlay: fault 0x%08lX at %s on the present thread; overlay off for this session",
                 static_cast<unsigned long>(code), ModuleRva(addr).c_str());
    }
    // Success or fault: nothing the step acquired outlives the present.
    SafeRelease(a.bb);
    SafeRelease(a.sc3);
}

void OnResize(IDXGISwapChain* sc) {
    std::lock_guard<std::recursive_mutex> lock(G->mu);
    if (!G->haveChain || G->chain.sc != sc) return;
    WaitAll(G->chain);
    ReleaseBuffers(G->chain);
}

// ------------------------------------------------------------------ hooks
HRESULT STDMETHODCALLTYPE HookPresent(IDXGISwapChain* sc, UINT sync, UINT flags) {
    ID3D12CommandQueue* lastDirect = std::exchange(t_lastDirect, nullptr);
    if (t_depth == 0 && !(flags & DXGI_PRESENT_TEST)) OnPresent(sc, lastDirect);
    ++t_depth;
    HRESULT hr = G->origPresent(sc, sync, flags);
    --t_depth;
    return hr;
}

HRESULT STDMETHODCALLTYPE HookPresent1(IDXGISwapChain1* sc, UINT sync, UINT flags,
                                       const DXGI_PRESENT_PARAMETERS* params) {
    ID3D12CommandQueue* lastDirect = std::exchange(t_lastDirect, nullptr);
    if (t_depth == 0 && !(flags & DXGI_PRESENT_TEST)) OnPresent(sc, lastDirect);
    ++t_depth;
    HRESULT hr = G->origPresent1(sc, sync, flags, params);
    --t_depth;
    return hr;
}

// A second way in: the swap chain's own Present slots. Another overlay (Steam, Discord, RTSS, the NVIDIA app) that
// hooks dxgi's Present after us can leave our inline hook out of the chain; the menu then drew 1 frame and never again
// while every F4 press still reached it (chiev-vi#1, #4). The game calls Present through this table, so we are called
// either way; the inline hook below it sees t_depth > 0 and passes straight through (no frame is drawn twice).
PresentPfn g_vtPresent = nullptr;
Present1Pfn g_vtPresent1 = nullptr;
HRESULT STDMETHODCALLTYPE VtPresent(IDXGISwapChain* sc, UINT sync, UINT flags) {
    ID3D12CommandQueue* lastDirect = std::exchange(t_lastDirect, nullptr);
    if (t_depth == 0 && !(flags & DXGI_PRESENT_TEST)) OnPresent(sc, lastDirect);
    ++t_depth;
    HRESULT hr = g_vtPresent(sc, sync, flags);
    --t_depth;
    return hr;
}
HRESULT STDMETHODCALLTYPE VtPresent1(IDXGISwapChain1* sc, UINT sync, UINT flags, const DXGI_PRESENT_PARAMETERS* params) {
    ID3D12CommandQueue* lastDirect = std::exchange(t_lastDirect, nullptr);
    if (t_depth == 0 && !(flags & DXGI_PRESENT_TEST)) OnPresent(sc, lastDirect);
    ++t_depth;
    HRESULT hr = g_vtPresent1(sc, sync, flags, params);
    --t_depth;
    return hr;
}
bool PatchSlot(void** slot, void* to, void** orig) {
    if (*slot == to) return true;  // this table is already ours
    DWORD old = 0;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old)) return false;
    *orig = *slot;
    *slot = to;
    DWORD tmp = 0;
    VirtualProtect(slot, sizeof(void*), old, &tmp);
    return true;
}
void HookChainVtable(IDXGISwapChain* sc) {
    if (g_vtPresent || !sc) return;  // once: every swap chain of the game shares dxgi's table
    void** vt = *reinterpret_cast<void***>(sc);
    bool ok = PatchSlot(&vt[8], reinterpret_cast<void*>(&VtPresent), reinterpret_cast<void**>(&g_vtPresent));
    IDXGISwapChain1* sc1 = nullptr;
    if (ok && SUCCEEDED(sc->QueryInterface(IID_PPV_ARGS(&sc1))) && sc1) {
        void** vt1 = *reinterpret_cast<void***>(sc1);
        PatchSlot(&vt1[22], reinterpret_cast<void*>(&VtPresent1), reinterpret_cast<void**>(&g_vtPresent1));
        sc1->Release();
    }
    SHVI_LOG("overlay: swap chain's own Present %s", ok ? "hooked as well (survives other overlays)" : "could not be hooked");
    // Other overlays that also hook Present: named in the log so a "menu doesn't show" report says which one
    // (MSI Afterburner's RivaTuner hid the menu for chiev-vi#4, 2026-12-08).
    static const struct { const wchar_t* dll; const char* name; } kOthers[] = {
        {L"RTSSHooks64.dll", "RivaTuner / MSI Afterburner"}, {L"GameOverlayRenderer64.dll", "Steam overlay"},
        {L"DiscordHook64.dll", "Discord overlay"}, {L"overlay64.dll", "Overwolf / other overlay"},
        {L"ReShade64.dll", "ReShade"}, {L"dxgi_reshade.dll", "ReShade"}};
    for (const auto& o : kOthers)
        if (GetModuleHandleW(o.dll)) SHVI_LOG("overlay: other overlay loaded: %s; if the menu doesn't show, turn it off for this game", o.name);
}

HRESULT STDMETHODCALLTYPE HookResizeBuffers(IDXGISwapChain* sc, UINT count, UINT w, UINT h, DXGI_FORMAT f,
                                            UINT flags) {
    if (t_depth == 0) OnResize(sc);
    ++t_depth;
    HRESULT hr = G->origResizeBuffers(sc, count, w, h, f, flags);
    --t_depth;
    return hr;
}

HRESULT STDMETHODCALLTYPE HookResizeBuffers1(IDXGISwapChain3* sc, UINT count, UINT w, UINT h, DXGI_FORMAT f,
                                             UINT flags, const UINT* nodeMasks, IUnknown* const* queues) {
    if (t_depth == 0) OnResize(sc);
    ++t_depth;
    HRESULT hr = G->origResizeBuffers1(sc, count, w, h, f, flags, nodeMasks, queues);
    --t_depth;
    return hr;
}

void STDMETHODCALLTYPE HookExecute(ID3D12CommandQueue* q, UINT n, ID3D12CommandList* const* lists) {
    if (q && q->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT) t_lastDirect = q;
    G->origExecute(q, n, lists);
}

// A new swap chain: remember its queue if it is a D3D12 one.
void Created(IUnknown* device, IDXGISwapChain* sc) {
    if (!device || !sc) return;
    ID3D12CommandQueue* q = nullptr;
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&q)))) return;  // D3D11 and others: not ours
    {
        std::lock_guard<std::mutex> lock(G->mapMu);
        auto& slot = G->queues[sc];
        if (slot) slot->Release();
        slot = q;
    }
    // Same address as the swap chain we draw on: the old one is gone, start over on the next present.
    std::lock_guard<std::recursive_mutex> lock(G->mu);
    if (G->haveChain && G->chain.sc == sc) {
        Chain& c = G->chain;
        WaitAll(c);
        ReleaseBuffers(c);
        c.sc = nullptr;
        G->haveChain = false;
        G->loggedOther = false;
        SHVI_LOG("overlay: swap chain %p was re-created; re-attaching on its next present", static_cast<void*>(sc));
    }
}

HRESULT STDMETHODCALLTYPE HookCreateSwapChain(IDXGIFactory* f, IUnknown* device, DXGI_SWAP_CHAIN_DESC* desc,
                                              IDXGISwapChain** out) {
    ++t_depth;
    HRESULT hr = G->origCreateSwapChain(f, device, desc, out);
    --t_depth;
    if (SUCCEEDED(hr) && out && *out) Created(device, *out);
    return hr;
}

HRESULT STDMETHODCALLTYPE HookCreateForHwnd(IDXGIFactory2* f, IUnknown* device, HWND hwnd,
                                            const DXGI_SWAP_CHAIN_DESC1* desc,
                                            const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fs, IDXGIOutput* output,
                                            IDXGISwapChain1** out) {
    ++t_depth;
    HRESULT hr = G->origCreateForHwnd(f, device, hwnd, desc, fs, output, out);
    --t_depth;
    if (SUCCEEDED(hr) && out && *out) Created(device, *out);
    return hr;
}

HRESULT STDMETHODCALLTYPE HookCreateForCoreWindow(IDXGIFactory2* f, IUnknown* device, IUnknown* window,
                                                  const DXGI_SWAP_CHAIN_DESC1* desc, IDXGIOutput* output,
                                                  IDXGISwapChain1** out) {
    ++t_depth;
    HRESULT hr = G->origCreateForCoreWindow(f, device, window, desc, output, out);
    --t_depth;
    if (SUCCEEDED(hr) && out && *out) Created(device, *out);
    return hr;
}

HRESULT STDMETHODCALLTYPE HookCreateForComposition(IDXGIFactory2* f, IUnknown* device,
                                                   const DXGI_SWAP_CHAIN_DESC1* desc, IDXGIOutput* output,
                                                   IDXGISwapChain1** out) {
    ++t_depth;
    HRESULT hr = G->origCreateForComposition(f, device, desc, output, out);
    --t_depth;
    if (SUCCEEDED(hr) && out && *out) Created(device, *out);
    return hr;
}

// ------------------------------------------------------------------ install
struct Targets {
    void* present = nullptr;
    void* present1 = nullptr;
    void* resize = nullptr;
    void* resize1 = nullptr;
    void* createSwapChain = nullptr;
    void* createForHwnd = nullptr;
    void* createForCoreWindow = nullptr;
    void* createForComposition = nullptr;
    void* execute = nullptr;
};

void* Slot(void* obj, int slot) { return (*static_cast<void***>(obj))[slot]; }

// Throwaway factory, WARP device, queue, hidden 1x1 window and swap chain: read the code
// addresses from their vtables, then release everything.
bool FindTargets(Targets* t, std::string* err) {
    const Slots s = VtableSlots();
    IDXGIFactory4* factory = nullptr;
    IDXGIAdapter* warp = nullptr;
    ID3D12Device* device = nullptr;
    ID3D12CommandQueue* queue = nullptr;
    IDXGISwapChain1* sc = nullptr;
    HWND hwnd = nullptr;
    const wchar_t* cls = L"shvi_overlay_probe";
    HINSTANCE inst = GetModuleHandleW(nullptr);
    bool ok = false;
    do {
        if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)))) { *err = "CreateDXGIFactory2"; break; }
        t->createSwapChain = Slot(factory, s.fCreateSwapChain);
        t->createForHwnd = Slot(factory, s.fCreateForHwnd);
        t->createForCoreWindow = Slot(factory, s.fCreateForCoreWindow);
        t->createForComposition = Slot(factory, s.fCreateForComposition);
        if (FAILED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)))) { *err = "EnumWarpAdapter"; break; }
        if (FAILED(D3D12CreateDevice(warp, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)))) {
            *err = "D3D12CreateDevice(WARP)";
            break;
        }
        D3D12_COMMAND_QUEUE_DESC qd{};
        qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        if (FAILED(device->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue)))) { *err = "CreateCommandQueue"; break; }
        t->execute = Slot(queue, s.qExecuteCommandLists);
        WNDCLASSW wc{};
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = inst;
        wc.lpszClassName = cls;
        RegisterClassW(&wc);
        hwnd = CreateWindowExW(0, cls, L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, inst, nullptr);
        if (!hwnd) { *err = "CreateWindowExW"; break; }
        DXGI_SWAP_CHAIN_DESC1 sd{};
        sd.Width = 1;
        sd.Height = 1;
        sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        sd.SampleDesc.Count = 1;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.BufferCount = 2;
        sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        if (FAILED(factory->CreateSwapChainForHwnd(queue, hwnd, &sd, nullptr, nullptr, &sc))) {
            *err = "CreateSwapChainForHwnd";
            break;
        }
        t->present = Slot(sc, s.scPresent);
        t->present1 = Slot(sc, s.scPresent1);
        t->resize = Slot(sc, s.scResizeBuffers);
        t->resize1 = Slot(sc, s.scResizeBuffers1);
        ok = true;
    } while (false);
    SafeRelease(sc);
    SafeRelease(queue);
    SafeRelease(device);
    SafeRelease(warp);
    SafeRelease(factory);
    if (hwnd) DestroyWindow(hwnd);
    UnregisterClassW(cls, inst);
    return ok;
}

struct HookSpec {
    const char* name;
    void* target;
    void* detour;
    void** orig;
};

bool InstallOnce(draw::DrawList* list) {
    G = new Global;  // lives for the process: hooks may run until exit
    G->list = list;
    Targets t;
    std::string err;
    if (!FindTargets(&t, &err)) {
        SHVI_LOG("overlay: probe failed at %s; overlay off", err.c_str());
        return false;
    }
    MH_STATUS st = MH_Initialize();
    if (st != MH_OK && st != MH_ERROR_ALREADY_INITIALIZED) {
        SHVI_LOG("overlay: MH_Initialize failed (%s); overlay off", MH_StatusToString(st));
        return false;
    }
    const HookSpec specs[] = {
        {"Present", t.present, reinterpret_cast<void*>(&HookPresent), reinterpret_cast<void**>(&G->origPresent)},
        {"Present1", t.present1, reinterpret_cast<void*>(&HookPresent1), reinterpret_cast<void**>(&G->origPresent1)},
        {"ResizeBuffers", t.resize, reinterpret_cast<void*>(&HookResizeBuffers),
         reinterpret_cast<void**>(&G->origResizeBuffers)},
        {"ResizeBuffers1", t.resize1, reinterpret_cast<void*>(&HookResizeBuffers1),
         reinterpret_cast<void**>(&G->origResizeBuffers1)},
        {"CreateSwapChain", t.createSwapChain, reinterpret_cast<void*>(&HookCreateSwapChain),
         reinterpret_cast<void**>(&G->origCreateSwapChain)},
        {"CreateSwapChainForHwnd", t.createForHwnd, reinterpret_cast<void*>(&HookCreateForHwnd),
         reinterpret_cast<void**>(&G->origCreateForHwnd)},
        {"CreateSwapChainForCoreWindow", t.createForCoreWindow, reinterpret_cast<void*>(&HookCreateForCoreWindow),
         reinterpret_cast<void**>(&G->origCreateForCoreWindow)},
        {"CreateSwapChainForComposition", t.createForComposition, reinterpret_cast<void*>(&HookCreateForComposition),
         reinterpret_cast<void**>(&G->origCreateForComposition)},
        {"ExecuteCommandLists", t.execute, reinterpret_cast<void*>(&HookExecute),
         reinterpret_cast<void**>(&G->origExecute)},
    };
    std::vector<void*> created;
    for (const HookSpec& h : specs) {
        st = MH_CreateHook(h.target, h.detour, h.orig);
        if (st != MH_OK) {
            SHVI_LOG("overlay: hook %s at %s failed (%s); overlay off", h.name, ModuleRva(h.target).c_str(),
                     MH_StatusToString(st));
            for (void* c : created) MH_RemoveHook(c);
            return false;
        }
        created.push_back(h.target);
    }
    for (void* c : created) {
        st = MH_EnableHook(c);
        if (st != MH_OK) {
            SHVI_LOG("overlay: enabling hook at %s failed (%s); overlay off", ModuleRva(c).c_str(),
                     MH_StatusToString(st));
            for (void* r : created) MH_RemoveHook(r);
            return false;
        }
    }
    SHVI_LOG("overlay: DXGI hooks in (Present %s, ResizeBuffers %s, CreateSwapChainForHwnd %s)",
             ModuleRva(t.present).c_str(), ModuleRva(t.resize).c_str(), ModuleRva(t.createForHwnd).c_str());
    return true;
}

}  // namespace

bool Install(draw::DrawList* list) {
    static std::once_flag once;
    static bool ok = false;
    std::call_once(once, [list] { ok = InstallOnce(list); });
    return ok;
}

Status GetStatus() {
    Status s{};
    if (!G) return s;
    std::lock_guard<std::recursive_mutex> lock(G->mu);
    s.attached = G->haveChain;
    s.source = G->haveChain ? G->chain.source : QueueSource::None;
    s.frames = G->frames;
    s.width = G->chain.width;
    s.height = G->chain.height;
    s.format = static_cast<std::uint32_t>(G->chain.format);
    s.disabled = G->disabled;
    return s;
}

int RegisterPresent(PresentFn fn, void* user) {
    if (!fn || !G) return SHVI_E_INVALID_ARG;
    std::lock_guard<std::recursive_mutex> lock(G->mu);
    for (auto& cb : G->callbacks)
        if (cb.first == fn && cb.second == user) return SHVI_E_INVALID_ARG;
    G->callbacks.emplace_back(fn, user);
    return SHVI_OK;
}

int UnregisterPresent(PresentFn fn, void* user) {
    if (!fn || !G) return SHVI_E_INVALID_ARG;
    std::lock_guard<std::recursive_mutex> lock(G->mu);
    for (auto it = G->callbacks.begin(); it != G->callbacks.end(); ++it) {
        if (it->first == fn && it->second == user) {
            G->callbacks.erase(it);
            return SHVI_OK;
        }
    }
    return SHVI_E_INVALID_ARG;
}

void SetEnabled(bool on) {
    if (!G) return;
    std::lock_guard<std::recursive_mutex> lock(G->mu);
    if (G->enabled != on) SHVI_LOG("overlay: %s", on ? "enabled" : "disabled by the core (inert)");
    G->enabled = on;
}
namespace testing {
void FaultNextFrame() {
    if (!G) return;
    std::lock_guard<std::recursive_mutex> lock(G->mu);
    G->faultNextFrame = true;
}
}  // namespace testing

void SetTestPattern(bool on) {
    if (!G) return;
    std::lock_guard<std::recursive_mutex> lock(G->mu);
    G->testPattern = on;
}

}  // namespace shvi::overlay
