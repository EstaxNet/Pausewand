// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

// Menu rendering in a D3D12 or D3D11 game.
//
// Method taken from Trinity (MIT, github.com/XeTrinityz/Trinity), which validated it on
// a D3D12 game: we replace CreateSwapChainForHwnd in the DXGI factory vtable
// and hand the game a wrapper around its swapchain. The menu is drawn in Present,
// on the game's buffers, before frame generation receives them.
//
// The menu is first drawn into an SDR texture, then composited onto the game's image
// in its real color space (SDR, scRGB or HDR10), otherwise it comes out blown out in HDR.

#include "host/d3d12_overlay.hpp"
#include "host/files.hpp"
#include "host/iat.hpp"
#include "host/input_guard.hpp"
#include "host/log.hpp"
#include "host/nav_input.hpp"
#include "view/menu_view.hpp"
#include "core/executable.hpp"

#include "core/i18n.hpp"
#include "core/game_window.hpp"
#include "core/pixels.hpp"
#include "core/scripts.hpp"
#include "core/theme.hpp"

#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_dx12.h>

#include <d3d11_1.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_5.h>
#include <intrin.h>
#include <wincodec.h>
#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <climits>
#include <charconv>
#include <condition_variable>
#include <cstdlib>
#include <map>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace xm {
namespace {

using Clock = std::chrono::steady_clock;

constexpr UINT kFramesInFlight = 3;
// ImGui uses a few; the rest are tile pictures, one per game texture shown (1 111 in one RPG's inventory).
constexpr UINT kSrvCount = 4096;
constexpr DXGI_FORMAT kOffscreenFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
// UI white level in HDR, recommended by the ITU (BT.2408).
constexpr float kPaperWhiteNits = 203.0f;

// The offscreen menu uses premultiplied alpha: ImGui draws it on a transparent background.
constexpr char kCompositeHlsl[] = R"(
Texture2D menu : register(t0);
cbuffer Params : register(b0) { uint mode; float paperWhite; };

static const float3x3 bt709To2020 = {
    0.6274040, 0.3292820, 0.0433136,
    0.0690970, 0.9195400, 0.0113612,
    0.0163916, 0.0880132, 0.8955950,
};

float4 vs(uint id : SV_VertexID) : SV_Position
{
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}

// One point of a picture made smaller: the mean of the square of its points that falls there, by how much each shows.
cbuffer Shrink : register(b0) { uint side; };
float4 shrink(float4 position : SV_Position) : SV_Target
{
    float4 sum = 0.0;
    for (uint y = 0; y < side; ++y)
        for (uint x = 0; x < side; ++x) {
            float4 c = menu.Load(int3(uint2(position.xy) * side + uint2(x, y), 0));
            sum += float4(c.rgb * c.a, c.a);
        }
    return float4(sum.a > 0.0 ? sum.rgb / sum.a : 0.0, sum.a / (side * side));
}

float3 toLinear(float3 c)
{
    return c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
}

// ST.2084: nits to PQ code.
float3 toPq(float3 nits)
{
    float3 y = pow(max(nits / 10000.0, 0.0), 0.1593017578125);
    return pow((0.8359375 + 18.8515625 * y) / (1.0 + 18.6875 * y), 78.84375);
}

float4 ps(float4 position : SV_Position) : SV_Target
{
    float4 c = menu.Load(int3(position.xy, 0));
    if (mode == 3) // diagnostics: red where the menu's own picture has something, a faint veil elsewhere
        return c.a > 0.0 ? float4(1.0, 0.0, 0.0, 1.0) : float4(0.1, 0.0, 0.0, 0.1);
    if (mode == 0 || c.a <= 0.0)
        return c;
    float3 nits = toLinear(c.rgb / c.a) * paperWhite;
    float3 rgb = mode == 1 ? nits / 80.0 : toPq(mul(bt709To2020, nits));
    return float4(rgb * c.a, c.a);
}
)";

// A frame capture asked by another thread, filled on the render thread at the next Present.
struct CaptureRequest {
    int step = 1;
    bool done = false;
    UINT width = 0;
    UINT height = 0;
    std::vector<std::uint8_t> bgra;
};

struct Renderer {
    std::atomic<Menu*> menu = nullptr;
    std::atomic<bool> inputHeld = false;   // a module takes the keyboard and mouse from the game (free camera)
    std::atomic<long> heldDx = 0, heldDy = 0; // the mouse motion kept for it meanwhile
    std::atomic<int> picturesMade = 0; // game pictures turned into the menu's (copies, views): for the hitch log
    NavInput input;
    std::string menuKeyName; // the menu key's name (Pausewand.ini [keys] menu, setMenuKey), empty for Insert
    Clock::time_point start = Clock::now();
    Clock::time_point last = start;
    Clock::time_point refilled = start; // last Menu::refill
    std::string settingsFile;           // what the player sets, kept between sessions: its name in Pausewand.pak
    std::string savedSettings;          // as last written (as read at start, until then)
    std::string startSettings;          // as read at start: the lines of a module that did not start are kept from it
    Clock::time_point settingsChecked{}; // the first frame checks at once
    // The menu's mouse pointer, in swapchain pixels, and what can be clicked in the last frame drawn.
    float pointerX = -1, pointerY = -1;
    int canvasClicks = 0; // a drawing page's: what was clicked at this frame (bit 0 left, bit 1 right), render thread
    int canvasWheel = 0;  // and the wheel's notches since its last draw (on a drawing page the wheel is not navigation)
    float screenWidth = 0, screenHeight = 0;
    std::vector<Hotspot> spots;
    std::function<void()> frameHook; // onFrame
    // The game's textures shown as tile pictures (D3D11): a view of each, made once and kept, as the textures are.
    std::unordered_map<void*, ID3D11ShaderResourceView*> pictures11;
    std::unordered_map<void*, UINT64> pictures12; // D3D12: the GPU handle of a descriptor in srvHeap, 0 if not shown
    // D3D12: game textures waiting to be copied (any thread adds, under copyLock), then the menu's copies.
    std::mutex copyLock;
    std::vector<void*> toCopy;
    std::unordered_map<void*, ComPtr<ID3D12Resource>> copies;
    // D3D12: a tile's picture from a large game texture without smaller sizes of its own, made smaller once (shrinkPictures):
    // waiting for it, then the texture and its descriptor; no texture: the copy itself is drawn.
    std::vector<void*> toShrink;
    struct Small {
        ComPtr<ID3D12Resource> texture;
        UINT64 handle = 0;
    };
    std::unordered_map<void*, Small> smalls;
    ComPtr<ID3D12PipelineState> shrinkPso;
    std::vector<ID3D12Resource*> copySources; // a reference on each source, never released: the copy may still run
    std::atomic<bool> failed = false; // the menu off for the session; set from a resize's thread too
    ULONGLONG stalledSince = 0; // when the menu's GPU work stopped getting done; 0 while it does (see waitFor)
    std::mutex waitLock;        // waitFor's state: Present's thread, and a resize the game may make from another
    bool loggedFirstFrame = false;
    bool debugLayer = false;          // Direct3D 12's debug layer on: its messages go to the log
    bool compositeTest = false;       // diagnostics: a red veil composited instead of the menu
    bool clearTest = false;           // diagnostics: the menu's picture cleared to a faint magenta (enableClearTest)
    int clearTestFrames = 0;          // frames drawn with it: its picture read back once, after a few
    ComPtr<ID3D12InfoQueue> debugMessages;
    int debugMessagesLogged = 0;

    ComPtr<ID3D12Device> device;
    // The menu's own queue, for ImGui's texture uploads (it waits for each on the CPU, holding no reference). Not the
    // game's: the game may have its queue wait on a fence it signals only after Present (frame generation, frame
    // pacing), and an upload waited for there, inside Present, would never end: the game frozen.
    ComPtr<ID3D12CommandQueue> uploadQueue;
    ComPtr<ID3D12DescriptorHeap> rtvHeap; // 0: menu texture, 1: game buffer, 2: a picture made smaller
    ComPtr<ID3D12DescriptorHeap> srvHeap;
    // The composite's own view of the menu's picture, in a heap of its own, made again whenever the picture is, the
    // menu opens, the title logo appears or the drawing resumes: a CryEngine game drawn over during its loading read
    // the picture through the big heap as empty for the session (CHANGELOG, known issues). Under g_drawLock, as every
    // field the drawing touches.
    ComPtr<ID3D12DescriptorHeap> compositeHeap;
    bool compositeHeapStale = true;
    bool drewLastFrame = false; // the last Present drew the menu, a banner or the overlay: drawing that resumes remakes it
    // Heaps replaced while a frame in flight may still read them: each kept until the fence passes its value.
    std::vector<std::pair<ComPtr<ID3D12DescriptorHeap>, UINT64>> retiredHeaps;
    std::vector<UINT> freeSrv;
    UINT rtvSize = 0;
    UINT srvSize = 0;

    std::array<ComPtr<ID3D12CommandAllocator>, kFramesInFlight> allocators;
    std::array<UINT64, kFramesInFlight> allocatorFence{};
    UINT frame = 0;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> fence;
    UINT64 fenceValue = 0;
    HANDLE fenceEvent = nullptr;
    const ID3D12CommandQueue* lastQueue = nullptr; // identity only

    ComPtr<ID3DBlob> vs;
    ComPtr<ID3DBlob> ps;
    ComPtr<ID3D12RootSignature> rootSignature;
    ComPtr<ID3D12PipelineState> pso;
    DXGI_FORMAT psoFormat = DXGI_FORMAT_UNKNOWN;
    ComPtr<ID3D12Resource> offscreen;
    UINT offscreenWidth = 0;
    UINT offscreenHeight = 0;
    Fonts fonts;
    Theme theme = defaultTheme(); // render thread
    std::mutex themeLock;
    std::optional<std::pair<Theme, std::string>> pendingTheme; // and the folder of its fonts
    std::string game; // the game window's title, read once
    std::mutex versionLock;
    std::string gameVersion; // a module's, else the executable's when short and readable (see setGameVersion)
    std::string supportVersion; // the game's manifest's, from its module (see setSupportVersion)
    float logoOpacity = 0; // the title logo's fade, 0 to 1: render thread only (prepareFrame steps it, buildUi draws)
    std::atomic<bool> atTitle = false; // the game at its title screen, as its module says (setAtTitle): the logo shown
    std::atomic<bool> drawingHeld = false; // a module's holdDrawing: nothing drawn, the menu shut, its keys ignored
    bool openWhenDrawn = false; // the menu's key pressed while the drawing was held: opened once it is not (g_drawLock)
    int modules = 0;

    // D3D11: the menu draws in its own context state, swapped in and out around it, so the game's bindings
    // come back untouched.
    ComPtr<ID3D11Device> device11;
    ComPtr<ID3D11DeviceContext1> context11;
    ComPtr<ID3DDeviceContextState> state11;
    ComPtr<ID3DDeviceContextState> gameState11; // the game's, while the menu's is in place: given back if drawing throws
    ComPtr<ID3D11VertexShader> vs11;
    ComPtr<ID3D11PixelShader> ps11;
    ComPtr<ID3D11Buffer> constants11;
    ComPtr<ID3D11BlendState> blend11;
    ComPtr<ID3D11RasterizerState> raster11;
    ComPtr<ID3D11Texture2D> offscreen11;
    ComPtr<ID3D11RenderTargetView> offscreenTarget11;
    ComPtr<ID3D11ShaderResourceView> offscreenView11;

    // Written from any thread (modules), read when rendering.
    std::mutex noticeLock;
    std::string notice;
    std::map<std::string, std::string> unavailable; // label: reason, see setUnavailable
    bool unavailableChanged = false;
    // Said that nothing is kept (keepFile): once at each opening of the menu. Not before the first: the settings are written
    // as the game starts, when nobody has changed any.
    std::atomic<bool> lossTold = true;
    std::atomic<bool> menuOpen = false; // menu->isOpen() for the modules' threads, set by the render thread
    std::atomic<void*> artwork = nullptr; // a module's game picture for the right panel, see setArtwork
    ImTextureData* themeArtwork = nullptr; // the theme's picture for it (render thread)
    ImTextureData* themeLogo = nullptr;    // the theme's logo for the top band (render thread)
    ImTextureData* themeBackdrop = nullptr;  // the theme's picture behind the menu (render thread)
    ImTextureData* themeOrnament = nullptr;  // the theme's corner ornament (render thread)
    ImTextureData* themeBrand = nullptr;     // the theme's picture in place of the brand mark (render thread)
    std::vector<std::string> activity; // the latest notices, most recent first
    std::mutex scriptLock;
    std::string script; // menu letters waiting for the next frame
    // A script's pointer ("@x,y", screen pixels), held until the real mouse moves from `scriptCursor`; "@x,y!" clicks.
    std::optional<std::pair<float, float>> scriptPointer;
    POINT scriptCursor{};
    long scriptDrift = 0; // the raw mouse motion since
    bool scriptClick = false;
    bool scriptRightClick = false; // "@x,y?": a right click there
    bool scriptHeld = false; // "@x,y[" holds the left button there, "@x,y]" lets it go
    bool canvasHeld = false; // the left button down over a drawing page now (render thread)
    bool canvasTyping = false; // the drawing page shown takes text (canvasText's typing): + and - typed (render thread)
    Clock::time_point noticeUntil;
    HANDLE wrapped = nullptr; // signaled on the first wrapped swapchain

    // Held by the render thread for the whole capture: the requester cannot leave while it is filled.
    std::mutex captureLock;
    std::condition_variable captureDone;
    CaptureRequest* capture = nullptr;
};

// Never destroyed: nothing is freed during game shutdown, when D3D12 may already be gone.
Renderer& g = *new Renderer;

// Whether a call went well; a failure is logged, the same one again at each frame only once.
bool ok(HRESULT hr, const char* what)
{
    static std::atomic<const char*> lastFailed = nullptr;
    if (FAILED(hr) && lastFailed.exchange(what) != what)
        log("failed: {} (0x{:08X})", what, static_cast<unsigned>(hr));
    return SUCCEEDED(hr);
}

std::string moduleOf(const void* address)
{
    HMODULE module = nullptr;
    char path[MAX_PATH] = "?";
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           static_cast<const char*>(address), &module))
        GetModuleFileNameA(module, path, MAX_PATH);
    const std::string full = path;
    return full.substr(full.find_last_of('\\') + 1);
}

D3D12_CPU_DESCRIPTOR_HANDLE rtv(UINT index)
{
    auto handle = g.rtvHeap->GetCPUDescriptorHandleForHeapStart();
    handle.ptr += static_cast<SIZE_T>(index) * g.rtvSize;
    return handle;
}

D3D12_CPU_DESCRIPTOR_HANDLE srvCpu(UINT index)
{
    auto handle = g.srvHeap->GetCPUDescriptorHandleForHeapStart();
    handle.ptr += static_cast<SIZE_T>(index) * g.srvSize;
    return handle;
}

D3D12_GPU_DESCRIPTOR_HANDLE srvGpu(UINT index)
{
    auto handle = g.srvHeap->GetGPUDescriptorHandleForHeapStart();
    handle.ptr += static_cast<UINT64>(index) * g.srvSize;
    return handle;
}

D3D12_RESOURCE_BARRIER transition(ID3D12Resource* resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
{
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = resource;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = before;
    barrier.Transition.StateAfter = after;
    return barrier;
}

// Waits for the menu's GPU work up to `value`, never forever: the game must go on. Past kGpuWaitMs (the game's queue
// held: a long load, or something it waits for after Present), false, and the menu is stalled: every wait is false at
// once, so nothing is submitted, reused or freed, until the menu's latest work (g.fenceValue) is done. Only after
// kGpuGiveUpMs of it is the menu turned off for the session.
constexpr DWORD kGpuWaitMs = 5000;
constexpr ULONGLONG kGpuGiveUpMs = 30000;

constexpr UINT64 kLatest = ~UINT64{0}; // waitFor's value for the menu's latest work, read under its lock

bool waitFor(UINT64 value)
{
    const std::lock_guard lock(g.waitLock);
    if (value == kLatest)
        value = g.fenceValue;
    const ULONGLONG now = GetTickCount64();
    if (g.stalledSince) {
        if (g.fence->GetCompletedValue() < g.fenceValue) {
            if (now - g.stalledSince > kGpuGiveUpMs && !g.failed) {
                log("the GPU has not done the menu's work for {} s: menu turned off, game continues", kGpuGiveUpMs / 1000);
                g.failed = true;
            }
            return false;
        }
        log("the GPU did the menu's work after {} ms: {}", now - g.stalledSince,
            g.failed ? "the menu stays off for this session" : "the menu draws again");
        g.stalledSince = 0;
    }
    if (!value || g.fence->GetCompletedValue() >= value)
        return true;
    // The fence itself says when it is done: a signal from an older registration may still be pending on the event.
    const ULONGLONG deadline = now + kGpuWaitMs;
    for (ULONGLONG at = now; at < deadline; at = GetTickCount64()) {
        ResetEvent(g.fenceEvent);
        g.fence->SetEventOnCompletion(value, g.fenceEvent);
        if (g.fence->GetCompletedValue() >= value)
            return true;
        WaitForSingleObject(g.fenceEvent, static_cast<DWORD>(deadline - at));
        if (g.fence->GetCompletedValue() >= value)
            return true;
    }
    g.stalledSince = now;
    log("the GPU did not do the menu's work within {} ms (the game's queue held): frames skipped meanwhile", kGpuWaitMs);
    return false;
}

// Waits for the menu's last GPU work to finish, before freeing what it uses. False when it did not finish in time: the
// GPU may still use all of it once the game's queue moves again, so nothing of it may be freed (the menu is off).
bool waitIdle()
{
    return !g.fence || waitFor(kLatest);
}

// Every frame's drawing and every resize, one at a time: a CryEngine game presents from its render thread in play and
// may from its loading thread during loads (CryEngine 5's RenderLoadingThread). "Render thread" in this file means
// whichever thread presents: what it alone touches is guarded by this lock.
std::mutex g_drawLock;

// Each thread that presents, said in the log the first time (a second thread drawing is what the lock above is for).
// Called under g_drawLock.
void noteDrawingThread()
{
    constexpr std::size_t kMostThreadsSaid = 8; // more: a game presenting from a pool, not worth a line each
    static std::vector<DWORD> seen;
    if (const DWORD now = GetCurrentThreadId(); seen.size() < kMostThreadsSaid && std::ranges::find(seen, now) == seen.end()) {
        seen.push_back(now);
        log("Present from thread {}", now);
    }
}

// Before the game resizes its buffers: the menu's work on them done. The resize is the game's and goes on whatever: the
// menu keeps no reference to its buffers, and its queue, held, holds the game's own work on them too.
void waitBeforeResize()
{
    const std::lock_guard drawing(g_drawLock);
    if (waitIdle())
        return;
    // The menu's last work on the old buffers is not done: it never touches the new ones, off for the session.
    log("buffers resized while the menu's last GPU work is not done (the game's queue held): menu turned off, game continues");
    const std::lock_guard lock(g.waitLock);
    g.failed = true;
}

// The menu's command list, open on the next frame slot once the GPU is done with that slot's allocator; the slot, or
// nullopt if a reset failed. submitList sends it and marks the slot busy until the GPU gets there.
std::optional<UINT> beginList()
{
    const UINT slot = g.frame % kFramesInFlight;
    if (!waitFor(g.allocatorFence[slot])) // the slot stays the next one: its allocator may still be in use
        return std::nullopt;
    ++g.frame;
    if (!ok(g.allocators[slot]->Reset(), "allocator Reset") || !ok(g.list->Reset(g.allocators[slot].Get(), nullptr), "list Reset"))
        return std::nullopt;
    return slot;
}

bool submitList(ID3D12CommandQueue* queue, UINT slot)
{
    if (!ok(g.list->Close(), "Close"))
        return false;
    ID3D12CommandList* lists[] = {g.list.Get()};
    const std::lock_guard lock(g.waitLock); // the value a resize on another thread waits for
    queue->ExecuteCommandLists(1, lists);
    queue->Signal(g.fence.Get(), ++g.fenceValue);
    g.allocatorFence[slot] = g.fenceValue;
    return true;
}

bool compile(const char* entry, const char* target, ComPtr<ID3DBlob>& out)
{
    ComPtr<ID3DBlob> errors;
    const HRESULT hr = D3DCompile(kCompositeHlsl, sizeof(kCompositeHlsl) - 1, "composite", nullptr, nullptr, entry,
                                  target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &out, &errors);
    if (FAILED(hr) && errors)
        log("{}", static_cast<const char*>(errors->GetBufferPointer()));
    return ok(hr, entry);
}

// A d3d12.dll function, looked up by name in the d3d12.dll the game loaded: linked through d3d12.lib, some are imported
// by ordinal, and Windows refuses to load the ASI ("Ordinal Not Found") where the d3d12.dll in place lacks it (an old
// one, or a mod's own next to the game). Null when missing: the caller says so.
template <typename Function>
Function* d3d12Function(const char* name)
{
    HMODULE module = GetModuleHandleW(L"d3d12.dll");
    if (!module)
        module = LoadLibraryW(L"d3d12.dll");
    return module ? reinterpret_cast<Function*>(GetProcAddress(module, name)) : nullptr;
}

bool createRootSignature()
{
    const D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, 0};
    D3D12_ROOT_PARAMETER params[2]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[0].Constants = {0, 0, 2};
    params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[1].DescriptorTable = {1, &range};
    params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    const D3D12_ROOT_SIGNATURE_DESC desc{2, params, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};

    ComPtr<ID3DBlob> blob;
    ComPtr<ID3DBlob> errors;
    const auto serialize = d3d12Function<decltype(D3D12SerializeRootSignature)>("D3D12SerializeRootSignature");
    if (!serialize) {
        log("d3d12.dll has no D3D12SerializeRootSignature: the menu cannot draw in D3D12");
        return false;
    }
    return ok(serialize(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors), "root signature")
        && ok(g.device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                            IID_PPV_ARGS(&g.rootSignature)), "CreateRootSignature");
}

// The ImGui context and font, shared by the D3D12 and D3D11 paths: only one of them renders in a process.
void initImGui()
{
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    // Every script the menu's languages and the games' item names use: Windows' CJK fonts merged behind Segoe UI.
    g.fonts.regular = loadFont(kWindowsRegular);
    if (!g.fonts.regular)
        g.fonts.regular = io.Fonts->AddFontDefault();
    g.fonts.semibold = loadFont(kWindowsSemibold);
    g.fonts.bold = loadFont(kWindowsBold);
}

bool init(IDXGISwapChain3* swapChain)
{
    if (!ok(swapChain->GetDevice(IID_PPV_ARGS(&g.device)), "GetDevice"))
        return false;
    const D3D12_COMMAND_QUEUE_DESC uploads{D3D12_COMMAND_LIST_TYPE_DIRECT, 0, D3D12_COMMAND_QUEUE_FLAG_NONE, 0};
    if (!ok(g.device->CreateCommandQueue(&uploads, IID_PPV_ARGS(&g.uploadQueue)), "upload queue"))
        return false;
    g.uploadQueue->SetName(L"Pausewand uploads");

    const D3D12_DESCRIPTOR_HEAP_DESC rtvDesc{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 3, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
    const D3D12_DESCRIPTOR_HEAP_DESC srvDesc{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kSrvCount,
                                             D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    if (!ok(g.device->CreateDescriptorHeap(&rtvDesc, IID_PPV_ARGS(&g.rtvHeap)), "RTV heap")
        || !ok(g.device->CreateDescriptorHeap(&srvDesc, IID_PPV_ARGS(&g.srvHeap)), "SRV heap"))
        return false;
    g.rtvSize = g.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    g.srvSize = g.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    for (UINT i = kSrvCount; i > 0; --i)
        g.freeSrv.push_back(i - 1);

    for (auto& allocator : g.allocators)
        if (!ok(g.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)), "allocator"))
            return false;
    if (!ok(g.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g.allocators[0].Get(), nullptr,
                                        IID_PPV_ARGS(&g.list)), "command list")
        || !ok(g.list->Close(), "Close")
        || !ok(g.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g.fence)), "fence"))
        return false;
    g.list->SetName(L"Pausewand");
    g.fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);

    if (!compile("vs", "vs_5_0", g.vs) || !compile("ps", "ps_5_0", g.ps) || !createRootSignature())
        return false;

    initImGui();
    ImGui_ImplDX12_InitInfo info{};
    info.Device = g.device.Get();
    info.CommandQueue = g.uploadQueue.Get();
    info.NumFramesInFlight = kFramesInFlight;
    info.RTVFormat = kOffscreenFormat;
    info.DSVFormat = DXGI_FORMAT_UNKNOWN;
    info.SrvDescriptorHeap = g.srvHeap.Get();
    info.SrvDescriptorAllocFn = [](ImGui_ImplDX12_InitInfo*, D3D12_CPU_DESCRIPTOR_HANDLE* cpu, D3D12_GPU_DESCRIPTOR_HANDLE* gpu) {
        const UINT index = g.freeSrv.back();
        g.freeSrv.pop_back();
        *cpu = srvCpu(index);
        *gpu = srvGpu(index);
    };
    info.SrvDescriptorFreeFn = [](ImGui_ImplDX12_InitInfo*, D3D12_CPU_DESCRIPTOR_HANDLE cpu, D3D12_GPU_DESCRIPTOR_HANDLE) {
        g.freeSrv.push_back(static_cast<UINT>((cpu.ptr - srvCpu(0).ptr) / g.srvSize));
    };
    if (!ImGui_ImplDX12_Init(&info)) {
        log("failed: ImGui_ImplDX12_Init");
        return false;
    }
    // Module pictures leave descriptors for ImGui's own textures and the game's pictures (picture12 keeps 8).
    setTextureRoom([] { return g.freeSrv.size() > 16; });
    log("menu rendering ready (D3D12)");
    reportUnguardedInputs();
    return true;
}

bool ensureOffscreen(UINT width, UINT height)
{
    if (g.offscreen && g.offscreenWidth == width && g.offscreenHeight == height)
        return true;
    if (!waitIdle())
        return false;
    g.offscreen.Reset();

    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = width;
    desc.Height = height;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = kOffscreenFormat;
    desc.SampleDesc.Count = 1;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    D3D12_CLEAR_VALUE clear{};
    clear.Format = kOffscreenFormat;
    if (!ok(g.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                              D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &clear,
                                              IID_PPV_ARGS(&g.offscreen)), "menu texture"))
        return false;
    g.offscreen->SetName(L"Pausewand");
    g.device->CreateRenderTargetView(g.offscreen.Get(), nullptr, rtv(0));
    g.offscreenWidth = width;
    g.offscreenHeight = height;
    g.compositeHeapStale = true;
    return true;
}

// The composite's heap, made again when stale (the picture made again, the menu opened): one shader-visible view of
// the menu's picture. The old one is kept until the GPU is past the frames that may read it, without waiting for it.
bool ensureCompositeHeap()
{
    const UINT64 done = g.fence->GetCompletedValue();
    std::erase_if(g.retiredHeaps, [&](const auto& retired) { return retired.second <= done; });
    if (g.compositeHeap && !g.compositeHeapStale)
        return true;
    const D3D12_DESCRIPTOR_HEAP_DESC desc{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 1, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    ComPtr<ID3D12DescriptorHeap> heap;
    if (!ok(g.device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&heap)), "composite heap"))
        return false;
    g.device->CreateShaderResourceView(g.offscreen.Get(), nullptr, heap->GetCPUDescriptorHandleForHeapStart());
    if (g.compositeHeap) {
        const std::lock_guard lock(g.waitLock); // g.fenceValue: the latest work submitted, which may read the old heap
        g.retiredHeaps.emplace_back(std::move(g.compositeHeap), g.fenceValue);
    }
    g.compositeHeap = std::move(heap);
    g.compositeHeapStale = false;
    return true;
}

// A whole-target drawing by one of the shaders above; `over`: over what is there, its alpha untouched. Null when refused.
ComPtr<ID3D12PipelineState> makePipeline(ID3DBlob* shader, DXGI_FORMAT format, bool over)
{
    D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
    desc.pRootSignature = g.rootSignature.Get();
    desc.VS = {g.vs->GetBufferPointer(), g.vs->GetBufferSize()};
    desc.PS = {shader->GetBufferPointer(), shader->GetBufferSize()};
    auto& blend = desc.BlendState.RenderTarget[0];
    blend.BlendEnable = over;
    blend.SrcBlend = D3D12_BLEND_ONE;
    blend.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
    blend.BlendOp = D3D12_BLEND_OP_ADD;
    blend.SrcBlendAlpha = D3D12_BLEND_ONE;
    blend.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
    blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
    blend.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    if (over) // the image alpha belongs to the game and to frame generation: left untouched
        blend.RenderTargetWriteMask &= ~D3D12_COLOR_WRITE_ENABLE_ALPHA;
    desc.SampleMask = UINT_MAX;
    desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    desc.RasterizerState.DepthClipEnable = TRUE;
    desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    desc.NumRenderTargets = 1;
    desc.RTVFormats[0] = format;
    desc.SampleDesc.Count = 1;
    ComPtr<ID3D12PipelineState> made;
    ok(g.device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&made)), over ? "composite pipeline" : "pictures' pipeline");
    return made;
}

bool ensurePipeline(DXGI_FORMAT format)
{
    if (g.pso && g.psoFormat == format)
        return true;
    if (!waitIdle())
        return false;
    g.pso = makePipeline(g.ps.Get(), format, true);
    g.psoFormat = format;
    return g.pso != nullptr;
}

// 0: SDR as is, 1: linear scRGB, 2: HDR10 (PQ).
UINT compositeMode(DXGI_COLOR_SPACE_TYPE colorSpace, DXGI_FORMAT format)
{
    if (colorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020)
        return 2;
    if (colorSpace == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709 || format == DXGI_FORMAT_R16G16B16A16_FLOAT)
        return 1;
    return 0;
}

// What a frame shows, whatever the graphics API.
struct FrameUi {
    Menu* menu = nullptr;
    std::string notice;
    std::vector<std::string> activity;
    float delta = 0;
};

// The menu's own pointer: moved by the mouse motion kept from the game (Raw Input), or the real cursor otherwise.
void pointer(Menu& menu, const NavFrame& nav, HWND window)
{
    const PointerMotion motion = takePointerMotion();
    const bool scriptClick = std::exchange(g.scriptClick, false);
    const bool rightClick = nav.rightClick || std::exchange(g.scriptRightClick, false);
    if (!menu.isOpen() && g.inputHeld) { // the module holding the input reads the mouse
        g.heldDx += motion.dx;
        g.heldDy += motion.dy;
    }
    if (!menu.isOpen() || g.screenWidth <= 0) {
        g.pointerX = g.pointerY = -1; // back to the middle when the menu opens again
        g.spots.clear();
        g.scriptHeld = g.canvasHeld = false; // a script's press does not outlive the menu
        return;
    }
    if (g.pointerX < 0) {
        g.pointerX = g.screenWidth / 2.0f;
        g.pointerY = g.screenHeight / 2.0f;
    }
    if (motion.raw) {
        g.pointerX += static_cast<float>(motion.dx);
        g.pointerY += static_cast<float>(motion.dy);
    } else {
        POINT cursor{};
        RECT client{};
        if (GetCursorPos(&cursor) && ScreenToClient(window, &cursor) && GetClientRect(window, &client) && client.right > 0 && client.bottom > 0) {
            g.pointerX = static_cast<float>(cursor.x) * g.screenWidth / static_cast<float>(client.right);
            g.pointerY = static_cast<float>(cursor.y) * g.screenHeight / static_cast<float>(client.bottom);
        }
    }
    // The player's mouse takes over once it moves with the game in front, by more than a game's own nudges of the cursor
    // (one pixel back to the middle); a mouse used in another window is not the menu's player's.
    if (g.scriptPointer && GetForegroundWindow() == window) {
        constexpr long kNudge = 8;
        POINT real{};
        g.scriptDrift += std::abs(motion.dx) + std::abs(motion.dy);
        const bool cursorMoved = GetCursorPos(&real) && std::abs(real.x - g.scriptCursor.x) + std::abs(real.y - g.scriptCursor.y) > kNudge;
        if (cursorMoved || g.scriptDrift > kNudge) {
            g.scriptPointer.reset();
            g.scriptHeld = false; // the player's button now: a script's press left held would drag with it up
        }
    }
    if (g.scriptPointer)
        std::tie(g.pointerX, g.pointerY) = *g.scriptPointer;
    g.pointerX = std::clamp(g.pointerX, 0.0f, g.screenWidth - 1.0f);
    g.pointerY = std::clamp(g.pointerY, 0.0f, g.screenHeight - 1.0f);
    const auto onCanvas = [&] { return menu.path().size() > 1 && menu.current().isCanvas(); };
    const bool wasOnCanvas = onCanvas(); // before the click: the one that opens a drawing page is not the drawing's
    const bool click = nav.click || scriptClick;
    if (click || rightClick)
        if (const Hotspot* under = hotspotAt(g.spots, g.pointerX, g.pointerY))
            menu.click(under->spot, under->index, rightClick);
    if (wasOnCanvas && onCanvas()) // neither the click that opened it nor one that left it, kept for a later opening
        g.canvasClicks |= (click ? 1 : 0) | (rightClick ? 2 : 0);
    g.canvasHeld = wasOnCanvas && onCanvas() && (nav.held || g.scriptHeld);
    static int wheel = 0;
    if (onCanvas()) { // the drawing reads the wheel itself (a map zooms)
        wheel += motion.wheel;
        g.canvasWheel += wheel / WHEEL_DELTA;
        wheel %= WHEEL_DELTA;
        return;
    }
    // A notch of the wheel moves as an arrow key does; what is left of a notch is kept (fine wheels, touchpads).
    wheel += motion.wheel;
    const int turned = wheel / WHEEL_DELTA;
    wheel -= turned * WHEEL_DELTA;
    for (int notches = turned; notches != 0; notches += notches > 0 ? -1 : 1)
        menu.handle(notches > 0 ? Nav::Up : Nav::Down);
}

// What the player sets, written to Pausewand.pak when it changes, every 2 s at most, from the render thread (the only one
// that touches the menu); the store's own thread saves it to disk.
void saveSettings(const Menu& menu, Clock::time_point now)
{
    if (g.settingsFile.empty() || now - g.settingsChecked <= std::chrono::seconds(2))
        return;
    g.settingsChecked = now;
    if (std::string current = menu.settings(g.startSettings); current != g.savedSettings) {
        keepFile(g.settingsFile, current);
        g.savedSettings = std::move(current);
    }
}

// A window's class, which tells its program apart; "?" when Windows does not say. Never its title: the log goes in the
// player's public reports, and a title may hold a mail's subject or a page's name. Asked of the window: no other process is
// opened.
std::string windowClass(HWND window)
{
    constexpr int kLongestClass = 256; // Windows' limit
    wchar_t name[kLongestClass + 1] = {};
    return GetClassNameW(window, name, kLongestClass + 1) ? utf8(std::filesystem::path(name)) : "?";
}

// The player's keys, buttons, typing and pointer, applied to the menu.
void applyInput(Menu& menu, HWND window, Clock::time_point now)
{
    // The game quits, or asks whether to: under an open menu its question is hidden, and paused by it a game never ends
    // (a process without a window left behind, 2026-12-23).
    if (takeCloseAsked() && menu.isOpen()) {
        menu.toggleOpen();
        log("menu closed: the game's window is asked to close");
    }
    const bool inFront = gameInFront(window);
    const bool canvasTyping = g.canvasTyping && menu.isOpen() && menu.path().size() > 1 && menu.current().isCanvas();
    const NavFrame nav = g.input.poll(std::chrono::duration<double>(now - g.start).count(), inFront, menu.editing() || canvasTyping);
    // The menu's key pressed while another program is in front: said once, with what is in front (a report's clue).
    static bool keyOutOfFrontSaid = false;
    if (!inFront && !keyOutOfFrontSaid && (GetAsyncKeyState(g.input.menuKey() & 0xFF) & 0x8000)) {
        keyOutOfFrontSaid = true;
        log("{} pressed while another program is in front: window class {}", g.menuKeyName.empty() ? "Insert" : g.menuKeyName,
            windowClass(GetForegroundWindow()));
    }
    if (g.drawingHeld) { // a module holds the drawing (holdDrawing): its keys and shortcuts not taken (shut by prepareFrame)
        // The menu's key is kept, though: the menu opens as soon as it can be drawn; pressed again, it no longer will. Not
        // at the title screen, where the menu does not open anyway: a press there is forgotten.
        if (g.atTitle)
            g.openWhenDrawn = false;
        else if (nav.toggle) {
            g.openWhenDrawn = !g.openWhenDrawn;
            log("menu key while the game loads: {}", g.openWhenDrawn ? "the menu opens once it can be drawn" : "no longer");
        }
        return;
    }
    // At the game's title screen (its module says so: atTitle), menu closed, the menu does not open and the rows'
    // shortcuts do nothing: nothing of a game is there yet. Asked again after a toggle, which may have closed it.
    const auto waiting = [&] { return g.atTitle && !menu.isOpen(); };
    if (nav.toggle && waiting())
        notify(tr("Load a save first"));
    else if (nav.toggle) {
        menu.toggleOpen();
        log("menu {}", menu.isOpen() ? "opened" : "closed");
    }
    // A shortcut given to a row says why instead.
    if (waiting()) {
        if (nav.shortcut && std::ranges::any_of(menu.shortcuts(), [&](const auto& given) { return given.shortcut == nav.shortcut; }))
            notify(tr("Load a save first"));
    } else if (const std::string done = menu.press(nav.shortcut); !done.empty()) {
        notify(done);
    }
    if (nav.nav)
        menu.handle(*nav.nav);
    for (const Nav pressed : nav.pressed)
        menu.handle(pressed);
    menu.type(nav.text);
    pointer(menu, nav, window);
}

// Letters queued by playMenu, played here, on the only thread that touches the menu.
void playQueuedLetters(Menu& menu)
{
    std::string script;
    {
        const std::lock_guard lock(g.scriptLock);
        script.swap(g.script);
    }
    // "@x,y" (the game's screen pixels) moves the pointer there, "@x,y!" clicks there too, at the next frame (one click a
    // script); "@x,y?" right-clicks there; "@x,y[" presses the left button there and holds it, "@x,y]" lets it go there
    // (a drag).
    for (std::size_t at = script.find('@'); at != std::string::npos; at = script.find('@')) {
        float x = 0, y = 0;
        const char* const last = script.data() + script.size();
        const auto [afterX, badX] = std::from_chars(script.data() + at + 1, last, x);
        const auto [afterY, badY] = afterX < last && *afterX == ',' ? std::from_chars(afterX + 1, last, y) : std::from_chars_result{afterX, std::errc::invalid_argument};
        if (badX != std::errc{} || badY != std::errc{}) {
            log("menu script: @x,y wanted at {}", script.substr(at));
            return;
        }
        std::size_t end = static_cast<std::size_t>(afterY - script.data());
        const char after = end < script.size() ? script[end] : '\0';
        g.scriptClick = after == '!' || after == '[';
        g.scriptRightClick = after == '?';
        g.scriptHeld = after == '[' || (g.scriptHeld && after != ']');
        end += after == '!' || after == '?' || after == '[' || after == ']' ? 1 : 0;
        g.scriptPointer = std::pair(x, y);
        g.scriptDrift = 0;
        GetCursorPos(&g.scriptCursor);
        script.erase(at, end - at);
    }
    if (!script.empty())
        if (const char unknown = menu.play(script))
            log("unknown menu letter: {}", unknown);
}

std::string executableVersion(); // below
std::string gameVersion();
std::string supportVersion();

// The game window's title in UTF-8, shown in the menu's header; "game" when it has none.
std::string windowTitle(HWND window)
{
    wchar_t title[256] = {};
    InternalGetWindowText(window, title, static_cast<int>(std::size(title))); // no message sent: the window's thread may be waiting for g_drawLock
    char text[3 * std::size(title)] = {}; // a UTF-16 unit is 3 bytes of UTF-8 at most
    WideCharToMultiByte(CP_UTF8, 0, title, -1, text, sizeof(text), nullptr, nullptr);
    return text[0] ? text : "game";
}

// What the modules sent since the last frame (any thread): the functions greyed out, given to the menu; the banner
// still shown and, menu open, the recent activity, into this frame.
void takeNews(Menu& menu, FrameUi& frame, Clock::time_point now)
{
    const std::lock_guard lock(g.noticeLock);
    if (g.unavailableChanged) {
        g.unavailableChanged = false;
        menu.setUnavailable(g.unavailable);
    }
    if (now < g.noticeUntil)
        frame.notice = g.notice;
    if (menu.isOpen())
        frame.activity = g.activity;
}

struct Overlay {
    const void* owner;
    void (*draw)(PwCanvas* canvas, void* user);
    void* user;
};
std::mutex g_overlayLock;
std::vector<Overlay> g_overlays;
std::atomic<bool> g_anyOverlay = false;

struct Canvas {
    ImDrawList* list;
    float width, height, scale;
    float x0 = 0, y0 = 0; // where its coordinates start on the screen: a drawing page's content, the overlay's none
    ImVec2 at(float x, float y) const { return {x0 + x, y0 + y}; } // a canvas point on the screen
};

// The SDK's PwCanvas is opaque to modules: here it is a Canvas.
Canvas& canvasOf(PwCanvas* canvas)
{
    return *reinterpret_cast<Canvas*>(canvas);
}

unsigned long long picture11(void* texture, bool tile); // below, with the D3D11 path
unsigned long long picture12(void* texture, bool tile);

// What turns a game's texture into what ImGui draws, for the API the game draws with.
GamePictures gamePictures()
{
    return g.device11 ? picture11 : picture12;
}

// The modules' overlays, menu closed, under the pinned options and banners.
void drawOverlays(float width, float height, float scale)
{
    std::vector<Overlay> overlays;
    {
        const std::lock_guard lock(g_overlayLock);
        overlays = g_overlays;
    }
    Canvas canvas{ImGui::GetBackgroundDrawList(), width, height, scale};
    const GamePictures pictures = gamePictures(); // a minimap's tiles may be game textures
    usePictures(&pictures);
    for (const Overlay& overlay : overlays)
        overlay.draw(reinterpret_cast<PwCanvas*>(&canvas), overlay.user);
    usePictures(nullptr);
}

// Whether Pausewand's logo is wanted now: the game at its title screen and the player's switch on (the menu closed:
// stepLogoFade's own test).
bool titleLogoWanted()
{
    return g.atTitle && titleLogoShown();
}

// The title logo's fade, a frame of `seconds` on: in at the title screen, out when it leaves (a save loading); gone at
// once when the menu opens, so that it is never drawn with it. Render thread.
void stepLogoFade(bool menuOpen, float seconds)
{
    constexpr float kFadeIn = 0.8f, kFadeOut = 0.4f; // seconds from nothing to full, and back
    constexpr float kLongestStep = 0.1f;            // a long frame (a load's hitch) steps no more: the fade still seen
    const float step = std::min(seconds, kLongestStep);
    if (menuOpen) {
        g.logoOpacity = 0;
    } else if (titleLogoWanted()) {
        if (g.logoOpacity == 0) // appearing: the composite's view made anew, as when the menu opens (drawn early, it stayed unseen)
            g.compositeHeapStale = true;
        g.logoOpacity = std::min(1.0f, g.logoOpacity + step / kFadeIn);
    } else {
        g.logoOpacity = std::max(0.0f, g.logoOpacity - step / kFadeOut);
    }
}

// Reads input and queued letters into the menu, once per Present. Null when there is nothing to draw.
std::optional<FrameUi> prepareFrame(HWND window)
{
    Menu* menu = g.menu;
    if (!menu)
        return std::nullopt;
    const auto now = Clock::now();
    if (g.frameHook)
        g.frameHook();
    applyInput(*menu, window, now);
    saveSettings(*menu, now);
    // An item grid follows what changes while it is open (items added or removed by its own commands).
    if (now - g.refilled > std::chrono::seconds(1)) {
        g.refilled = now;
        menu->refill();
    }
    playQueuedLetters(*menu);
    if (g.game.empty()) {
        g.game = windowTitle(window);
        const std::lock_guard lock(g.versionLock);
        if (g.gameVersion.empty())
            g.gameVersion = executableVersion();
    }
    FrameUi frame{menu, {}, {}, std::max(std::chrono::duration<float>(now - g.last).count(), 1e-4f)};
    g.last = now;
    takeNews(*menu, frame, now);
    if (g.drawingHeld) { // a module holds the drawing (holdDrawing): nothing at all, the menu shut (a script's letters too)
        if (menu->isOpen())
            menu->toggleOpen();
        g.menuOpen = false;
        g.logoOpacity = 0;
        return std::nullopt;
    }
    if (g.openWhenDrawn && !g.atTitle) { // asked while the drawing was held (applyInput): now it is drawn
        g.openWhenDrawn = false;
        if (!menu->isOpen()) {
            menu->toggleOpen();
            log("menu opened (asked while the game loaded)");
        }
    }
    if (menu->isOpen() && !g.menuOpen) {
        g.compositeHeapStale = true; // opened, whatever was drawn while it was closed: the composite's view made anew
        g.lossTold = false;
    }
    g.menuOpen = menu->isOpen();
    stepLogoFade(menu->isOpen(), frame.delta);
    // Menu closed: drawn only for a banner, the pinned options, a module's overlay or the title screen's logo (fading).
    if (!menu->isOpen() && frame.notice.empty() && !(menu->showPinned() && !menu->pinned().empty()) && !g_anyOverlay &&
        g.logoOpacity <= 0)
        return std::nullopt;
    return frame;
}

void recordCopies(ID3D12GraphicsCommandList* list);
void shrinkPictures(ID3D12GraphicsCommandList* list);

// The game executable's product version, when it reads as one ("1.2.0", "1.0.4.2"): digits and dots, 24 characters
// at most. Empty otherwise (one game's is "rpg-pc-104233-shipping-Patch2-all-CL-104233": a module gives a better one).
std::string executableVersion()
{
    wchar_t exe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    DWORD ignored = 0;
    std::vector<std::uint8_t> info(GetFileVersionInfoSizeW(exe, &ignored));
    wchar_t* text = nullptr;
    UINT length = 0;
    if (info.empty() || !GetFileVersionInfoW(exe, 0, static_cast<DWORD>(info.size()), info.data()))
        return {};
    // The first language and code page the file lists.
    struct Translation {
        WORD language, codePage;
    }* translation = nullptr;
    UINT size = 0;
    if (!VerQueryValueW(info.data(), L"\\VarFileInfo\\Translation", reinterpret_cast<void**>(&translation), &size) || size < sizeof(Translation))
        return {};
    const std::wstring key = std::format(L"\\StringFileInfo\\{:04x}{:04x}\\ProductVersion", translation->language, translation->codePage);
    if (!VerQueryValueW(info.data(), key.c_str(), reinterpret_cast<void**>(&text), &length) || !text || length == 0)
        return {};
    const std::wstring version(text);
    if (version.empty() || version.size() > 24 || !(version[0] >= L'0' && version[0] <= L'9') ||
        !std::ranges::all_of(version, [](wchar_t c) { return (c >= L'0' && c <= L'9') || c == L'.'; }))
        return {};
    std::string ascii; // digits and dots only, checked above
    for (const wchar_t c : version)
        ascii += static_cast<char>(c);
    return ascii;
}

std::string gameVersion()
{
    const std::lock_guard lock(g.versionLock);
    return g.gameVersion;
}

std::string supportVersion()
{
    const std::lock_guard lock(g.versionLock);
    return g.supportVersion;
}

// Pausewand's logo, built into the ASI (CMakeLists: docs/logo/pausewand-logo.png), made a texture the first time it is
// shown; null if it cannot be (said once in the log). Render thread.
ImTextureData* titleLogo()
{
    static const unsigned char kLogo[] = {
#include "pausewand_logo.inc"
    };
    static ImTextureData* const logo = [] {
        std::string failed;
        ImTextureData* texture = loadImage("pausewand-logo.png", std::string(reinterpret_cast<const char*>(kLogo), sizeof kLogo), failed);
        if (!texture)
            log("Pausewand's logo not loaded: {}", failed);
        return texture;
    }();
    return logo;
}

// A theme handed by a module, put in place between two frames: its fonts join ImGui's atlas, its picture becomes a
// texture.
void applyPendingTheme()
{
    std::optional<std::pair<Theme, std::string>> pending;
    {
        const std::lock_guard lock(g.themeLock);
        pending.swap(g.pendingTheme);
    }
    if (!pending)
        return;
    Fonts fonts = g.fonts;
    const auto stored = [](const std::string& name) { return files().read(name); };
    if (const std::string failed = loadThemeFonts(pending->first, pending->second, fonts, stored); !failed.empty())
        log("theme {}: fonts not loaded, the menu's own are kept: {}", pending->first.name, failed);
    g.fonts = fonts;
    // shortcut: a picture replaced by a later theme stays loaded (one theme per game session); unregister it if themes
    // ever change while playing.
    const auto image = [&](const std::string& file) -> ImTextureData* {
        if (file.empty())
            return nullptr;
        const std::string& folder = pending->second;
        std::string name = folder.empty() ? file : folder + "/" + file; // in the store, '/' between folders
        std::ranges::replace(name, '\\', '/');
        std::string failed;
        ImTextureData* texture = loadImage(folder.empty() ? file : folder + "\\" + file, stored(name), failed);
        if (!texture)
            log("theme {}: image not loaded: {}", pending->first.name, failed);
        return texture;
    };
    g.themeArtwork = image(pending->first.artwork);
    g.themeLogo = image(pending->first.logo);
    g.themeBackdrop = image(pending->first.backdrop);
    g.themeOrnament = image(pending->first.ornament);
    g.themeBrand = image(pending->first.brand);
    g.theme = std::move(pending->first);
    log("theme {} in place", g.theme.name.empty() ? "(unnamed)" : g.theme.name);
}

// The menu and banner as ImGui draw data, after the backend's NewFrame.
void buildUi(const FrameUi& frame, UINT width, UINT height)
{
    applyPendingTheme();
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = {static_cast<float>(width), static_cast<float>(height)};
    io.DeltaTime = frame.delta;
    ImGui::NewFrame();
    useTheme(&g.theme); // the pinned options and banners too, before the menu is ever opened
    const Frame area = frameFor(static_cast<float>(width), static_cast<float>(height), frame.menu->zoom());
    if (!frame.menu->isOpen() && g_anyOverlay)
        drawOverlays(static_cast<float>(width), static_cast<float>(height), area.scale);
    if (frame.menu->isOpen())
        drawMenu(*ImGui::GetForegroundDrawList(), g.fonts, *frame.menu, area,
                 {g.game, g.modules, frame.activity, frame.notice, gamePictures(), &g.theme,
                  g.artwork.load(), g.themeArtwork, g.themeLogo, g.pointerX, g.pointerY, PAUSEWAND_VERSION, gameVersion(), supportVersion(), g.themeBackdrop, g.themeOrnament, g.themeBrand, g.menuKeyName},
                 &g.spots);
    else if (frame.menu->showPinned())
        drawPinned(*ImGui::GetForegroundDrawList(), g.fonts, *frame.menu, area);
    if (!frame.notice.empty() && !frame.menu->isOpen()) // open: in the menu's footer
        drawNotice(*ImGui::GetForegroundDrawList(), g.fonts, frame.notice, area);
    if (g.logoOpacity > 0) // never with the menu: stepLogoFade puts it at 0 as the menu opens
        if (ImTextureData* logo = titleLogo())
            drawTitleLogo(*ImGui::GetForegroundDrawList(), *logo, area, g.logoOpacity);
    g.screenWidth = static_cast<float>(width);
    g.screenHeight = static_cast<float>(height);
    if (frame.menu->isOpen() && g.pointerX >= 0)
        drawPointer(*ImGui::GetForegroundDrawList(), g.fonts, *frame.menu, g.spots, g.pointerX, g.pointerY, area.scale);
    ImGui::Render();
}

// What the debug layer reported since the last frame, to the log (the game's messages too). Render thread.
void logDebugMessages()
{
    constexpr int kMostLogged = 200;
    if (!g.debugLayer || !g.device || g.debugMessagesLogged >= kMostLogged)
        return;
    if (!g.debugMessages && FAILED(g.device.As(&g.debugMessages)))
        return;
    const UINT64 count = g.debugMessages->GetNumStoredMessages();
    for (UINT64 i = 0; i < count && g.debugMessagesLogged < kMostLogged; ++i) {
        SIZE_T size = 0;
        g.debugMessages->GetMessage(i, nullptr, &size);
        std::vector<std::uint8_t> bytes(size);
        auto* message = reinterpret_cast<D3D12_MESSAGE*>(bytes.data());
        if (size && SUCCEEDED(g.debugMessages->GetMessage(i, message, &size)) && message->Severity <= D3D12_MESSAGE_SEVERITY_WARNING) {
            log("D3D12 debug layer ({}): {}", static_cast<int>(message->Severity), message->pDescription);
            ++g.debugMessagesLogged;
        }
    }
    g.debugMessages->ClearStoredMessages();
}

// A texture copied back to the CPU on the game's queue, the game waiting for it: `use` reads its first subresource's bytes
// (rows `RowPitch` apart). `state` is the texture's state, given back after. False when any step failed (logged).
bool copyBack(ID3D12Resource* texture, D3D12_RESOURCE_STATES state, ID3D12CommandQueue* queue, const char* what,
              const std::function<void(const std::uint8_t*, const D3D12_PLACED_SUBRESOURCE_FOOTPRINT&)>& use)
{
    const D3D12_RESOURCE_DESC desc = texture->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    UINT64 total = 0;
    g.device->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, nullptr, nullptr, &total);
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC buffer{};
    buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer.Width = total;
    buffer.Height = 1;
    buffer.DepthOrArraySize = 1;
    buffer.MipLevels = 1;
    buffer.SampleDesc.Count = 1;
    buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ComPtr<ID3D12Resource> readback;
    if (!ok(g.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                              IID_PPV_ARGS(&readback)), what))
        return false;
    if (queue != g.lastQueue) {
        if (!waitIdle())
            return false;
        g.lastQueue = queue;
    }
    const auto slot = beginList();
    if (!slot)
        return false;
    const auto toCopy = transition(texture, state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    g.list->ResourceBarrier(1, &toCopy);
    D3D12_TEXTURE_COPY_LOCATION source{};
    source.pResource = texture;
    source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    D3D12_TEXTURE_COPY_LOCATION destination{};
    destination.pResource = readback.Get();
    destination.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    destination.PlacedFootprint = footprint;
    g.list->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
    const auto back = transition(texture, D3D12_RESOURCE_STATE_COPY_SOURCE, state);
    g.list->ResourceBarrier(1, &back);
    if (!submitList(queue, *slot))
        return false;
    if (!waitFor(kLatest)) {
        readback.Detach(); // the copy into it may still run: left alive on purpose
        return false;
    }
    void* mapped = nullptr;
    if (!ok(readback->Map(0, nullptr, &mapped), "Map"))
        return false;
    use(static_cast<const std::uint8_t*>(mapped), footprint);
    readback->Unmap(0, nullptr);
    return true;
}

// Diagnostics (clear test): the menu's own picture copied back once and its middle pixel said in the log, to tell whether
// what is drawn into it is there when the composite reads it. The game waits for the copy (once).
void logOffscreenPixel(ID3D12CommandQueue* queue)
{
    constexpr UINT64 kPixelBytes = 4; // the menu's picture: RGBA8
    const D3D12_RESOURCE_DESC desc = g.offscreen->GetDesc();
    copyBack(g.offscreen.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, queue, "clear test buffer",
             [&](const std::uint8_t* bytes, const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& footprint) {
                 const std::uint8_t* pixel = bytes + static_cast<UINT64>(desc.Height / 2) * footprint.Footprint.RowPitch +
                                             (desc.Width / 2) * kPixelBytes;
                 log("clear test: the menu's picture read back, its middle pixel {} {} {} {} (rgba; a faint magenta is "
                     "76 0 76 76)", pixel[0], pixel[1], pixel[2], pixel[3]);
             });
}

// Whether this Present draws: drawing that resumes after Presents that did not (the overlay after a load, a banner, the
// menu) gets the composite's view made anew.
void noteDrawing(bool drawing)
{
    if (drawing && !g.drewLastFrame)
        g.compositeHeapStale = true;
    g.drewLastFrame = drawing;
}

// The whole of that target, width x height, drawn into from now on.
void drawInto(ID3D12GraphicsCommandList* list, D3D12_CPU_DESCRIPTOR_HANDLE target, UINT width, UINT height)
{
    list->OMSetRenderTargets(1, &target, FALSE, nullptr);
    const D3D12_VIEWPORT viewport{0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f};
    const D3D12_RECT scissor{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
    list->RSSetViewports(1, &viewport);
    list->RSSetScissorRects(1, &scissor);
}

// Returns true if GPU work was submitted.
bool drawFrame(IDXGISwapChain3* swapChain, ID3D12CommandQueue* queue, HWND window, DXGI_COLOR_SPACE_TYPE colorSpace)
{
    const auto frame = prepareFrame(window);
    noteDrawing(frame.has_value());
    bool copiesWaiting = false;
    {
        const std::lock_guard lock(g.copyLock);
        copiesWaiting = !g.toCopy.empty();
    }
    if (!frame && !copiesWaiting)
        return false;

    if (!g.device && !init(swapChain)) {
        g.failed = true;
        log("menu disabled for this session");
        return false;
    }

    ComPtr<ID3D12Resource> target;
    if (!ok(swapChain->GetBuffer(swapChain->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&target)), "GetBuffer"))
        return false;
    const D3D12_RESOURCE_DESC targetDesc = target->GetDesc();
    const auto width = static_cast<UINT>(targetDesc.Width);
    const UINT height = targetDesc.Height;

    // Fence values must keep increasing: drain the old queue before switching.
    if (queue != g.lastQueue) {
        if (!waitIdle())
            return false;
        g.lastQueue = queue;
    }
    if (!frame) {
        // Menu closed: only the texture copies.
        const auto slot = beginList();
        if (!slot)
            return false;
        recordCopies(g.list.Get());
        return submitList(queue, *slot);
    }
    if (!ensureOffscreen(width, height) || !ensurePipeline(targetDesc.Format) || !ensureCompositeHeap())
        return false;

    const UINT mode = compositeMode(colorSpace, targetDesc.Format);
    if (!g.loggedFirstFrame) {
        g.loggedFirstFrame = true;
        log("first frame: {}x{}, format {}, color space {}, composite mode {}", width, height,
            static_cast<int>(targetDesc.Format), static_cast<int>(colorSpace), mode);
    }

    ImGui_ImplDX12_NewFrame();
    buildUi(*frame, width, height);

    const auto slot = beginList();
    if (!slot)
        return false;
    ID3D12GraphicsCommandList* list = g.list.Get();
    recordCopies(list);
    shrinkPictures(list);

    const auto toDraw = transition(g.offscreen.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    list->ResourceBarrier(1, &toDraw);
    constexpr float kTransparent[4] = {}, kClearTest[4] = {0.3f, 0.0f, 0.3f, 0.3f}; // premultiplied: a faint magenta
    const auto menuView = rtv(0);
    list->ClearRenderTargetView(menuView, g.clearTest ? kClearTest : kTransparent, 0, nullptr);
    list->OMSetRenderTargets(1, &menuView, FALSE, nullptr);
    ID3D12DescriptorHeap* heaps[] = {g.srvHeap.Get()};
    list->SetDescriptorHeaps(1, heaps);
    ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), list);

    const D3D12_RESOURCE_BARRIER toComposite[] = {
        transition(g.offscreen.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE),
        transition(target.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET),
    };
    list->ResourceBarrier(2, toComposite);
    // An RTV is read at record time: the slot can be rewritten every frame.
    const auto gameView = rtv(1);
    g.device->CreateRenderTargetView(target.Get(), nullptr, gameView);
    drawInto(list, gameView, width, height);
    ID3D12DescriptorHeap* compositeHeaps[] = {g.compositeHeap.Get()};
    list->SetDescriptorHeaps(1, compositeHeaps);
    list->SetGraphicsRootSignature(g.rootSignature.Get());
    list->SetPipelineState(g.pso.Get());
    const UINT constants[2] = {g.compositeTest ? 3u : mode, std::bit_cast<UINT>(kPaperWhiteNits)};
    list->SetGraphicsRoot32BitConstants(0, 2, constants, 0);
    list->SetGraphicsRootDescriptorTable(1, g.compositeHeap->GetGPUDescriptorHandleForHeapStart());
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    list->DrawInstanced(3, 1, 0, 0);
    const auto toPresent = transition(target.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
    list->ResourceBarrier(1, &toPresent);
    const bool submitted = submitList(queue, *slot);
    constexpr int kClearTestAfter = 120; // frames: the menu drawn for a while first
    if (submitted && g.clearTest && ++g.clearTestFrames == kClearTestAfter)
        logOffscreenPixel(queue);
    return submitted;
}

// How a back buffer format is read for a capture.
std::optional<PixelLayout> pixelLayout(DXGI_FORMAT format)
{
    switch (format) {
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return PixelLayout::Rgba8;
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: return PixelLayout::Bgra8;
    case DXGI_FORMAT_R10G10B10A2_UNORM: return PixelLayout::Rgb10a2;
    case DXGI_FORMAT_R16G16B16A16_FLOAT: return PixelLayout::Rgba16f; // scRGB (a CryEngine game in HDR)
    default: return std::nullopt;
    }
}

// The capture request filled from a mapped copy of a width x height buffer: one pixel out of the request's step, in 8-bit
// BGRA (composite mode 2: HDR10, PQ-encoded; 1: scRGB; otherwise sRGB).
void fillCapture(CaptureRequest& request, const std::uint8_t* pixels, UINT width, UINT height, UINT pitch, PixelLayout layout, UINT mode)
{
    const auto step = static_cast<UINT>(request.step);
    request.width = width / step;
    request.height = height / step;
    request.bgra.resize(static_cast<std::size_t>(request.width) * request.height * 4);
    for (UINT y = 0; y < request.height; ++y)
        toBgra8(pixels + static_cast<std::size_t>(y) * step * pitch, layout,
                mode == 2 ? PixelEncoding::Pq : mode == 1 ? PixelEncoding::ScRgb : PixelEncoding::Srgb,
                kPaperWhiteNits, request.width, step, request.bgra.data() + static_cast<std::size_t>(y) * request.width * 4);
}

// The capture waited for, none when there is none: done from now on, even on failure (the requester sees an empty image).
// Under captureLock.
CaptureRequest* takeCapture()
{
    if (!g.capture || g.capture->done)
        return nullptr;
    g.capture->done = true;
    g.captureDone.notify_all();
    return &*g.capture;
}

// Copies the buffer about to be shown into the pending capture request, if any. Render thread only.
// The game waits for the copy: a hitch of a few dozen ms, only when a capture is asked.
void captureIfAsked(IDXGISwapChain3* swapChain, ID3D12CommandQueue* queue, DXGI_COLOR_SPACE_TYPE colorSpace)
{
    const std::unique_lock lock(g.captureLock, std::try_to_lock);
    CaptureRequest* const asked = lock ? takeCapture() : nullptr;
    if (!asked)
        return;
    CaptureRequest& request = *asked;

    if (!g.device && !init(swapChain)) {
        g.failed = true; // half made: never drawn with (as when drawFrame's own init fails)
        return;
    }
    ComPtr<ID3D12Resource> target;
    if (!ok(swapChain->GetBuffer(swapChain->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&target)), "GetBuffer"))
        return;
    const D3D12_RESOURCE_DESC desc = target->GetDesc();
    const auto pixels = pixelLayout(desc.Format);
    if (!pixels) {
        log("capture: buffer format {} not supported", static_cast<int>(desc.Format));
        return;
    }
    const PixelLayout layout = *pixels;
    const UINT mode = compositeMode(colorSpace, desc.Format);
    if (mode == 1 && layout != PixelLayout::Rgba16f) { // scRGB is read from floats only
        log("capture: buffer format {} in scRGB not supported", static_cast<int>(desc.Format));
        return;
    }

    copyBack(target.Get(), D3D12_RESOURCE_STATE_PRESENT, queue, "capture buffer",
             [&](const std::uint8_t* bytes, const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& footprint) {
                 fillCapture(request, bytes, static_cast<UINT>(desc.Width), desc.Height, footprint.Footprint.RowPitch,
                             layout, mode);
             });
}

// The device the menu was made on, or none made yet: a game that made a new one (renderer restart) is not drawn on, and
// the menu then takes no key either.
bool sameDevice(IDXGISwapChain3* swapChain)
{
    if (g.device11) {
        ComPtr<ID3D11Device> device;
        return SUCCEEDED(swapChain->GetDevice(IID_PPV_ARGS(&device))) && device == g.device11;
    }
    if (g.device) {
        ComPtr<ID3D12Device> device;
        return SUCCEEDED(swapChain->GetDevice(IID_PPV_ARGS(&device))) && device == g.device;
    }
    return true;
}

// Menu off (failed, or another device): the game gets its input back, but for what a module holds (the free camera).
bool skipped(IDXGISwapChain3* swapChain)
{
    if (!g.failed && sameDevice(swapChain))
        return false;
    g.menuOpen = false;
    setInputBlocked(!g.failed && g.inputHeld);
    return true;
}

// ---- D3D11: the same menu, drawn the same way (offscreen SDR texture, then composited in the game's color space).

bool init11(IDXGISwapChain3* swapChain)
{
    ComPtr<ID3D11DeviceContext> context;
    if (!ok(swapChain->GetDevice(IID_PPV_ARGS(&g.device11)), "GetDevice (D3D11)"))
        return false;
    g.device11->GetImmediateContext(&context);
    // ID3D11DeviceContext1 (Windows 8 and later): SwapDeviceContextState keeps the menu's state apart from the game's.
    if (!ok(context.As(&g.context11), "ID3D11DeviceContext1"))
        return false;
    const D3D_FEATURE_LEVEL level = g.device11->GetFeatureLevel();
    ComPtr<ID3D11Device1> device1;
    if (!ok(g.device11.As(&device1), "ID3D11Device1")
        || !ok(device1->CreateDeviceContextState(0, &level, 1, D3D11_SDK_VERSION, __uuidof(ID3D11Device), nullptr, &g.state11),
               "CreateDeviceContextState"))
        return false;

    if (!compile("vs", "vs_5_0", g.vs) || !compile("ps", "ps_5_0", g.ps)
        || !ok(g.device11->CreateVertexShader(g.vs->GetBufferPointer(), g.vs->GetBufferSize(), nullptr, &g.vs11), "vertex shader")
        || !ok(g.device11->CreatePixelShader(g.ps->GetBufferPointer(), g.ps->GetBufferSize(), nullptr, &g.ps11), "pixel shader"))
        return false;
    const D3D11_BUFFER_DESC constants{16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    D3D11_BLEND_DESC blend{};
    auto& target = blend.RenderTarget[0];
    target.BlendEnable = TRUE;
    target.SrcBlend = D3D11_BLEND_ONE;
    target.DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    target.BlendOp = D3D11_BLEND_OP_ADD;
    target.SrcBlendAlpha = D3D11_BLEND_ONE;
    target.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    target.BlendOpAlpha = D3D11_BLEND_OP_ADD;
    // The image alpha belongs to the game: leave it untouched, as in D3D12.
    target.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE;
    D3D11_RASTERIZER_DESC raster{};
    raster.FillMode = D3D11_FILL_SOLID;
    raster.CullMode = D3D11_CULL_NONE;
    raster.DepthClipEnable = TRUE;
    if (!ok(g.device11->CreateBuffer(&constants, nullptr, &g.constants11), "constant buffer")
        || !ok(g.device11->CreateBlendState(&blend, &g.blend11), "blend state")
        || !ok(g.device11->CreateRasterizerState(&raster, &g.raster11), "rasterizer state"))
        return false;

    initImGui();
    if (!ImGui_ImplDX11_Init(g.device11.Get(), g.context11.Get())) {
        log("failed: ImGui_ImplDX11_Init");
        return false;
    }
    log("menu rendering ready (D3D11, feature level 0x{:X})", static_cast<unsigned>(level));
    reportUnguardedInputs();
    return true;
}

bool ensureOffscreen11(UINT width, UINT height)
{
    if (g.offscreen11 && g.offscreenWidth == width && g.offscreenHeight == height)
        return true;
    g.offscreenView11.Reset();
    g.offscreenTarget11.Reset();
    g.offscreen11.Reset();
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = kOffscreenFormat;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (!ok(g.device11->CreateTexture2D(&desc, nullptr, &g.offscreen11), "menu texture")
        || !ok(g.device11->CreateRenderTargetView(g.offscreen11.Get(), nullptr, &g.offscreenTarget11), "menu texture RTV")
        || !ok(g.device11->CreateShaderResourceView(g.offscreen11.Get(), nullptr, &g.offscreenView11), "menu texture SRV"))
        return false;
    g.offscreenWidth = width;
    g.offscreenHeight = height;
    return true;
}

// A view format for a typeless back buffer or texture, which cannot be bound as is: plain UNORM, as the menu draws in
// an UNORM texture (an sRGB view would darken the picture). Unknown: not handled.
DXGI_FORMAT viewFormat(DXGI_FORMAT format)
{
    switch (format) {
    case DXGI_FORMAT_BC1_TYPELESS: return DXGI_FORMAT_BC1_UNORM;
    case DXGI_FORMAT_BC2_TYPELESS: return DXGI_FORMAT_BC2_UNORM;
    case DXGI_FORMAT_BC3_TYPELESS: return DXGI_FORMAT_BC3_UNORM;
    case DXGI_FORMAT_BC4_TYPELESS: return DXGI_FORMAT_BC4_UNORM;
    case DXGI_FORMAT_BC5_TYPELESS: return DXGI_FORMAT_BC5_UNORM;
    case DXGI_FORMAT_BC7_TYPELESS: return DXGI_FORMAT_BC7_UNORM;
    case DXGI_FORMAT_R8G8B8A8_TYPELESS: return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS: return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS: return DXGI_FORMAT_R10G10B10A2_UNORM;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    default: return format;
    }
}

// A texture pointer from a module is only used when its vtable lies in the Direct3D runtime of that API.
bool vtableIn(const void* object, std::initializer_list<std::pair<std::uintptr_t, std::uintptr_t>> images)
{
    std::uintptr_t vtable = 0;
    SIZE_T done = 0;
    if (!ReadProcessMemory(GetCurrentProcess(), object, &vtable, 8, &done))
        return false;
    for (const auto& [begin, end] : images)
        if (begin && vtable >= begin && vtable < end)
            return true;
    return false;
}

bool inD3D11(const void* object)
{
    static const auto d3d11 = executable::extent(executable::base(L"d3d11.dll"));
    return vtableIn(object, {d3d11});
}

bool inD3D12(const void* object)
{
    // The runtime proper: D3D12Core.dll (the system's, or the Agility SDK copy a game ships).
    static const auto core = executable::extent(executable::base(L"D3D12Core.dll")), d3d12 = executable::extent(executable::base(L"d3d12.dll"));
    return vtableIn(object, {core, d3d12});
}

// The game texture as an ID3D12Resource with its description, or null; the reference is the caller's. No C++ object
// with a destructor here: __try does not allow it.
ID3D12Resource* gameTexture12(void* texture, D3D12_RESOURCE_DESC* desc)
{
    ID3D12Resource* resource = nullptr;
    __try {
        if (FAILED(static_cast<IUnknown*>(texture)->QueryInterface(IID_PPV_ARGS(&resource))))
            return nullptr;
        *desc = resource->GetDesc();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
    if (desc->Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc->DepthOrArraySize != 1 || desc->SampleDesc.Count != 1) {
        resource->Release();
        return nullptr;
    }
    return resource;
}

// The textures handed by keepTexture, copied into textures of the menu's own: Unreal 5 may free a texture it loaded for
// the menu (seen in an open-world RPG, despite the RootSet flag), and its memory then holds another texture. The source is
// assumed in the state Unreal leaves textures in (readable by shaders).
void recordCopies(ID3D12GraphicsCommandList* list)
{
    // Copied at the next frame: the module hands a texture once the engine has filled it, and checked it alive just
    // before (Unreal 5 frees them within seconds).
    std::vector<void*> pending;
    {
        const std::lock_guard lock(g.copyLock);
        pending.swap(g.toCopy);
    }
    constexpr auto kReadable = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    for (void* texture : pending) {
        if (g.copies.contains(texture) || !inD3D12(texture))
            continue;
        D3D12_RESOURCE_DESC desc{};
        ID3D12Resource* source = gameTexture12(texture, &desc);
        if (!source)
            continue;
        D3D12_RESOURCE_DESC own = desc;
        own.Alignment = 0;
        own.Flags = D3D12_RESOURCE_FLAG_NONE;
        const D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT};
        ComPtr<ID3D12Resource> copy;
        if (FAILED(g.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &own, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                     IID_PPV_ARGS(&copy)))) {
            source->Release();
            continue;
        }
        g.copySources.push_back(source);
        const auto toSource = transition(source, kReadable, D3D12_RESOURCE_STATE_COPY_SOURCE);
        list->ResourceBarrier(1, &toSource);
        list->CopyResource(copy.Get(), source);
        const D3D12_RESOURCE_BARRIER back[] = {transition(source, D3D12_RESOURCE_STATE_COPY_SOURCE, kReadable),
                                               transition(copy.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE)};
        list->ResourceBarrier(2, back);
        g.copies.emplace(texture, std::move(copy));
        ++g.picturesMade;
    }
}

// A descriptor of a texture of the menu's own; 0 when none is left (a few are, for ImGui).
UINT64 describePicture(ID3D12Resource* texture)
{
    if (g.freeSrv.size() <= 8)
        return 0;
    const UINT index = g.freeSrv.back();
    g.freeSrv.pop_back();
    D3D12_SHADER_RESOURCE_VIEW_DESC view{};
    view.Format = viewFormat(texture->GetDesc().Format);
    view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    view.Texture2D.MipLevels = static_cast<UINT>(-1);
    g.device->CreateShaderResourceView(texture, &view, srvCpu(index));
    return srvGpu(index).ptr;
}

// A picture made smaller: its format, its longest side at most, its sizes.
constexpr DXGI_FORMAT kSmallFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
constexpr UINT kSmallLongest = 256; // a tile's side on a 4K screen is under 200 points
constexpr UINT16 kSmallSizes = 3;   // 256, 128, 64: a tile on a small window is about 60

// An empty texture for a picture of that size made `side` times smaller, to draw in; null when refused.
ComPtr<ID3D12Resource> smallTexture(const D3D12_RESOURCE_DESC& whole, UINT side)
{
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = std::max<UINT64>(whole.Width / side, 1);
    desc.Height = std::max(whole.Height / side, 1u);
    desc.DepthOrArraySize = 1;
    desc.MipLevels = std::min(kSmallSizes, static_cast<UINT16>(std::bit_width(static_cast<UINT>(std::min<UINT64>(desc.Width, desc.Height)))));
    desc.Format = kSmallFormat;
    desc.SampleDesc.Count = 1;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    const D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT};
    ComPtr<ID3D12Resource> made;
    if (FAILED(g.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr, IID_PPV_ARGS(&made))))
        return nullptr;
    return made;
}

// The picture that descriptor shows drawn in each size of `smaller`, the first `side` times smaller, each next half the one before.
void drawSmaller(ID3D12GraphicsCommandList* list, UINT64 picture, ID3D12Resource* smaller, UINT side)
{
    ID3D12DescriptorHeap* heaps[] = {g.srvHeap.Get()};
    list->SetDescriptorHeaps(1, heaps);
    list->SetGraphicsRootSignature(g.rootSignature.Get());
    list->SetPipelineState(g.shrinkPso.Get());
    list->SetGraphicsRootDescriptorTable(1, {picture});
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    const D3D12_RESOURCE_DESC desc = smaller->GetDesc();
    for (UINT size = 0; size < desc.MipLevels; ++size) {
        D3D12_RENDER_TARGET_VIEW_DESC view{};
        view.Format = kSmallFormat;
        view.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
        view.Texture2D.MipSlice = size;
        const auto target = rtv(2); // read at record time: written again for each size
        g.device->CreateRenderTargetView(smaller, &view, target);
        drawInto(list, target, static_cast<UINT>(desc.Width) >> size, desc.Height >> size);
        list->SetGraphicsRoot32BitConstant(0, side << size, 0);
        list->DrawInstanced(3, 1, 0, 0);
    }
    const auto toRead = transition(smaller, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    list->ResourceBarrier(1, &toRead);
}

// The pictures of tiles asked for since the last frame (picture12), made smaller from the menu's copies, in several sizes:
// drawn straight from a large texture that has one size only, a tile reads one point in ten, and a drawing in fine ink
// comes out as scattered dots.
void shrinkPictures(ID3D12GraphicsCommandList* list)
{
    std::vector<void*> pending;
    pending.swap(g.toShrink);
    if (!pending.empty() && !g.shrinkPso) {
        ComPtr<ID3DBlob> shader;
        if (compile("shrink", "ps_5_0", shader))
            g.shrinkPso = makePipeline(shader.Get(), kSmallFormat, false);
    }
    for (void* texture : pending) {
        Renderer::Small& reduced = g.smalls[texture]; // kept whatever comes: asked once
        const D3D12_RESOURCE_DESC whole = g.copies.at(texture)->GetDesc();
        const auto longest = static_cast<UINT>(std::max<UINT64>(whole.Width, whole.Height));
        if (!g.shrinkPso || whole.MipLevels > 1 || longest <= kSmallLongest)
            continue;
        const UINT side = (longest + kSmallLongest - 1) / kSmallLongest;
        reduced.texture = smallTexture(whole, side); // kept even without a descriptor: the GPU draws in it
        if (!reduced.texture)
            continue;
        drawSmaller(list, g.pictures12.at(texture), reduced.texture.Get(), side);
        reduced.handle = describePicture(reduced.texture.Get());
    }
}

// What ImGui draws for a game's picture in D3D12: a descriptor of the menu's copy of the texture, made once; for a tile,
// of the copy made smaller once it is. 0 while the copy is not made.
unsigned long long picture12(void* texture, bool tile)
{
    if (const auto found = g.pictures12.find(texture); found != g.pictures12.end()) {
        if (!tile)
            return found->second;
        if (const auto reduced = g.smalls.find(texture); reduced != g.smalls.end())
            return reduced->second.handle ? reduced->second.handle : found->second;
        if (std::ranges::find(g.toShrink, texture) == g.toShrink.end())
            g.toShrink.push_back(texture);
        return found->second;
    }
    const auto copy = g.copies.find(texture);
    if (copy == g.copies.end())
        return 0;
    const UINT64 handle = describePicture(copy->second.Get());
    static bool logged = false;
    if (!logged && handle) {
        const D3D12_RESOURCE_DESC desc = copy->second->GetDesc();
        log("first tile picture shown, format {}, {}x{}, {} size(s)", static_cast<int>(desc.Format), desc.Width, desc.Height, desc.MipLevels);
    }
    logged |= handle != 0;
    // A refusal is not kept: the module follows the texture again when the engine moves it.
    if (handle)
        g.pictures12.emplace(texture, handle);
    return handle;
}

// A view of a game texture, or null. No C++ object with a destructor here: __try does not allow it.
ID3D11ShaderResourceView* makeView11(void* texture, DXGI_FORMAT* format)
{
    ID3D11ShaderResourceView* view = nullptr;
    __try {
        ID3D11Texture2D* texture2d = nullptr;
        if (FAILED(static_cast<IUnknown*>(texture)->QueryInterface(IID_PPV_ARGS(&texture2d))))
            return nullptr;
        D3D11_TEXTURE2D_DESC desc{};
        texture2d->GetDesc(&desc);
        *format = desc.Format;
        D3D11_SHADER_RESOURCE_VIEW_DESC viewDesc{};
        viewDesc.Format = viewFormat(desc.Format);
        viewDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        viewDesc.Texture2D.MipLevels = static_cast<UINT>(-1);
        if (FAILED(g.device11->CreateShaderResourceView(texture2d, &viewDesc, &view)))
            view = nullptr;
        texture2d->Release();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        view = nullptr;
    }
    return view;
}

// What ImGui draws for a tile's picture: the view of the game's texture, made once.
// shortcut: a tile's picture is not made smaller here (picture12 does): add it if a D3D11 game's tiles look dotted.
unsigned long long picture11(void* texture, bool)
{
    if (const auto found = g.pictures11.find(texture); found != g.pictures11.end())
        return reinterpret_cast<unsigned long long>(found->second);
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    ID3D11ShaderResourceView* view = inD3D11(texture) ? makeView11(texture, &format) : nullptr;
    if (g.pictures11.empty() && view)
        log("first tile picture shown, format {}", static_cast<int>(format));
    // A refusal is not kept: the module follows the texture again when the engine moves it.
    if (view) {
        g.pictures11.emplace(texture, view);
        ++g.picturesMade;
    }
    return reinterpret_cast<unsigned long long>(view);
}

bool drawFrame11(IDXGISwapChain3* swapChain, HWND window, DXGI_COLOR_SPACE_TYPE colorSpace)
{
    const auto frame = prepareFrame(window);
    if (!frame)
        return false;
    if (!g.device11 && !init11(swapChain)) {
        g.failed = true;
        log("menu disabled for this session");
        return false;
    }
    // In D3D11, buffer 0 is always the one about to be shown.
    ComPtr<ID3D11Texture2D> target;
    if (!ok(swapChain->GetBuffer(0, IID_PPV_ARGS(&target)), "GetBuffer"))
        return false;
    D3D11_TEXTURE2D_DESC desc{};
    target->GetDesc(&desc);
    if (desc.SampleDesc.Count > 1) {
        // shortcut: multisampled back buffers are not drawn on; add a resolve if a game uses one.
        log("multisampled back buffer: menu not drawn");
        g.failed = true;
        return false;
    }
    D3D11_RENDER_TARGET_VIEW_DESC viewDesc{};
    viewDesc.Format = viewFormat(desc.Format);
    viewDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    ComPtr<ID3D11RenderTargetView> gameView;
    if (!ensureOffscreen11(desc.Width, desc.Height)
        || !ok(g.device11->CreateRenderTargetView(target.Get(), &viewDesc, &gameView), "back buffer RTV"))
        return false;

    const UINT mode = compositeMode(colorSpace, viewDesc.Format);
    if (!g.loggedFirstFrame) {
        g.loggedFirstFrame = true;
        log("first frame: {}x{}, format {}, color space {}, composite mode {}", desc.Width, desc.Height,
            static_cast<int>(desc.Format), static_cast<int>(colorSpace), mode);
    }
    ImGui_ImplDX11_NewFrame();
    buildUi(*frame, desc.Width, desc.Height);

    ID3D11DeviceContext1* context = g.context11.Get();
    context->SwapDeviceContextState(g.state11.Get(), &g.gameState11);
    const float transparent[4] = {};
    context->ClearRenderTargetView(g.offscreenTarget11.Get(), transparent);
    ID3D11RenderTargetView* menuTarget = g.offscreenTarget11.Get();
    context->OMSetRenderTargets(1, &menuTarget, nullptr);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());

    ID3D11RenderTargetView* gameTarget = gameView.Get();
    context->OMSetRenderTargets(1, &gameTarget, nullptr);
    const D3D11_VIEWPORT viewport{0.0f, 0.0f, static_cast<float>(desc.Width), static_cast<float>(desc.Height), 0.0f, 1.0f};
    context->RSSetViewports(1, &viewport);
    context->RSSetState(g.raster11.Get());
    context->OMSetBlendState(g.blend11.Get(), nullptr, UINT_MAX);
    const UINT constants[4] = {mode, std::bit_cast<UINT>(kPaperWhiteNits), 0, 0};
    context->UpdateSubresource(g.constants11.Get(), 0, nullptr, constants, 0, 0);
    ID3D11Buffer* buffers[] = {g.constants11.Get()};
    context->PSSetConstantBuffers(0, 1, buffers);
    ID3D11ShaderResourceView* views[] = {g.offscreenView11.Get()};
    context->PSSetShaderResources(0, 1, views);
    context->IASetInputLayout(nullptr);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(g.vs11.Get(), nullptr, 0);
    context->PSSetShader(g.ps11.Get(), nullptr, 0);
    context->Draw(3, 0);
    // Nothing of the game stays bound in the menu's state: ResizeBuffers needs every reference to the buffers gone.
    ID3D11ShaderResourceView* noView = nullptr;
    context->PSSetShaderResources(0, 1, &noView);
    context->OMSetRenderTargets(0, nullptr, nullptr);
    context->SwapDeviceContextState(g.gameState11.Get(), nullptr);
    g.gameState11.Reset();
    return true;
}

// Copies the buffer about to be shown into the pending capture request, if any. Render thread only.
void captureIfAsked11(IDXGISwapChain3* swapChain, DXGI_COLOR_SPACE_TYPE colorSpace)
{
    const std::unique_lock lock(g.captureLock, std::try_to_lock);
    CaptureRequest* const asked = lock ? takeCapture() : nullptr;
    if (!asked)
        return;
    CaptureRequest& request = *asked;
    if (!g.device11 && !init11(swapChain)) {
        g.failed = true; // half made: never drawn with (as when drawFrame11's own init fails)
        return;
    }

    ComPtr<ID3D11Texture2D> target;
    if (!ok(swapChain->GetBuffer(0, IID_PPV_ARGS(&target)), "GetBuffer"))
        return;
    D3D11_TEXTURE2D_DESC desc{};
    target->GetDesc(&desc);
    const auto layout = pixelLayout(viewFormat(desc.Format));
    const UINT mode = compositeMode(colorSpace, viewFormat(desc.Format));
    if (!layout || (mode == 1 && *layout != PixelLayout::Rgba16f) || desc.SampleDesc.Count > 1) {
        log("capture: buffer format {} not supported", static_cast<int>(desc.Format));
        return;
    }
    D3D11_TEXTURE2D_DESC stagingDesc = desc;
    stagingDesc.Usage = D3D11_USAGE_STAGING;
    stagingDesc.BindFlags = 0;
    stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    stagingDesc.MiscFlags = 0;
    ComPtr<ID3D11Texture2D> staging;
    if (!ok(g.device11->CreateTexture2D(&stagingDesc, nullptr, &staging), "capture texture"))
        return;
    g.context11->CopyResource(staging.Get(), target.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (!ok(g.context11->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped), "Map"))
        return;
    fillCapture(request, static_cast<const std::uint8_t*>(mapped.pData), desc.Width, desc.Height, mapped.RowPitch, *layout, mode);
    g.context11->Unmap(staging.Get(), 0);
}

// The key that closed the menu, still down: kept from the game until it is up (it would take it for a fresh press: a dodge
// on the gamepad's B, its own pause menu on Esc), kClosingMost at most.
bool closing(bool open)
{
    constexpr auto kClosingMost = std::chrono::milliseconds(500);
    static Clock::time_point until; // the render thread's
    const auto now = Clock::now();
    if (open)
        until = now + kClosingMost;
    else if (!g.input.closingHeld())
        until = {};
    return !open && now < until;
}

// The menu drawn on the frame about to be shown: D3D12 with the game's queue, D3D11 without. An exception turns the menu
// off for the session and gives the game back its input (and, in D3D11, its graphics state). No C++ object to destroy:
// __try does not allow it in the same function.
bool drawGuarded(IDXGISwapChain3* swapChain, ID3D12CommandQueue* queue, HWND window, DXGI_COLOR_SPACE_TYPE colorSpace)
{
    if (skipped(swapChain))
        return false;
    if (queue)
        logDebugMessages();
    DWORD code = 0;
    __try {
        // Input is hidden from the game only if the menu is really on screen.
        const bool drew = queue ? drawFrame(swapChain, queue, window, colorSpace) : drawFrame11(swapChain, window, colorSpace);
        const Menu* menu = g.menu;
        const bool open = drew && menu && menu->isOpen();
        setInputBlocked(open || closing(open) || g.inputHeld);
        if (queue)
            captureIfAsked(swapChain, queue, colorSpace);
        else
            captureIfAsked11(swapChain, colorSpace);
        return drew;
    } __except (code = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        g.failed = true;
        setInputBlocked(false);
        if (g.gameState11) { // thrown while the menu's D3D11 state was in place
            g.context11->SwapDeviceContextState(g.gameState11.Get(), nullptr);
            g.gameState11.Reset();
        }
    }
    log("exception 0x{:08X} in menu rendering{}, menu turned off, game continues", code, queue ? "" : " (D3D11)");
    return false;
}

void checkDevice()
{
    const HRESULT reason = g.device11 ? g.device11->GetDeviceRemovedReason() : g.device->GetDeviceRemovedReason();
    if (reason != S_OK) {
        g.failed = true;
        log("GPU lost after drawing the menu (0x{:08X}), menu turned off", static_cast<unsigned>(reason));
    }
}

// Present rate of a swapchain, logged when it changes by more than 30%: frame generation doubles the Presents.
// Hitches too: frames over 50 ms in each 5 s, with what the menu did meanwhile, to tell its own from the game's.
struct PresentRate {
    Clock::time_point since = Clock::now();
    Clock::time_point last = since;
    int count = 0;
    int logged = 0;
    int hitches = 0;
    double longest = 0; // ms
    bool menuOpen = false;
    int pictures = g.picturesMade;
    bool first = true; // no frame before it to measure from

    void add(int id)
    {
        const auto now = Clock::now();
        const double frame = std::chrono::duration<double, std::milli>(now - last).count();
        last = now;
        const bool measured = !std::exchange(first, false);
        if (measured && frame > 50.0) {
            ++hitches;
            longest = std::max(longest, frame);
        }
        if (const Menu* menu = g.menu; menu && menu->isOpen())
            menuOpen = true;
        ++count;
        const auto elapsed = std::chrono::duration<double>(now - since).count();
        if (elapsed < 5.0)
            return;
        if (hitches > 0)
            log("swapchain #{}: {} frames over 50 ms in {:.0f} s, longest {:.0f} ms; menu {}; pictures made {}", id, hitches, elapsed,
                longest, menuOpen ? "open" : "closed", g.picturesMade - pictures);
        hitches = 0;
        longest = 0;
        menuOpen = false;
        pictures = g.picturesMade;
        const auto rate = static_cast<int>(count / elapsed);
        if (rate * 10 > logged * 13 || rate * 13 < logged * 10) {
            log("swapchain #{}: {} Present per second", id, rate);
            logged = rate;
        }
        count = 0;
        since = Clock::now();
    }
};

// Forwards everything to the real swapchain, except Present, which draws the menu first.
class SwapChain final : public IDXGISwapChain4 {
public:
    SwapChain(int id, ComPtr<IDXGISwapChain4> inner, ComPtr<ID3D12CommandQueue> queue, HWND window)
        : id_(id), inner_(std::move(inner)), queue_(std::move(queue)), window_(window) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override
    {
        if (!out)
            return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IDXGIObject) || riid == __uuidof(IDXGIDeviceSubObject)
            || riid == __uuidof(IDXGISwapChain) || riid == __uuidof(IDXGISwapChain1) || riid == __uuidof(IDXGISwapChain2)
            || riid == __uuidof(IDXGISwapChain3) || riid == __uuidof(IDXGISwapChain4)) {
            *out = static_cast<IDXGISwapChain4*>(this);
            AddRef();
            return S_OK;
        }
        return inner_->QueryInterface(riid, out);
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&refs_); }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG refs = InterlockedDecrement(&refs_);
        if (refs == 0) {
            log("swapchain #{} released", id_);
            delete this;
        }
        return refs;
    }

    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID name, UINT size, const void* data) override { return inner_->SetPrivateData(name, size, data); }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID name, const IUnknown* unknown) override { return inner_->SetPrivateDataInterface(name, unknown); }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID name, UINT* size, void* data) override { return inner_->GetPrivateData(name, size, data); }
    HRESULT STDMETHODCALLTYPE GetParent(REFIID riid, void** parent) override { return inner_->GetParent(riid, parent); }
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID riid, void** device) override { return inner_->GetDevice(riid, device); }

    HRESULT STDMETHODCALLTYPE Present(UINT sync, UINT flags) override
    {
        rate_.add(id_);
        const bool drew = !(flags & DXGI_PRESENT_TEST) && draw();
        const HRESULT hr = inner_->Present(sync, flags);
        if (drew)
            checkDevice();
        return hr;
    }
    HRESULT STDMETHODCALLTYPE Present1(UINT sync, UINT flags, const DXGI_PRESENT_PARAMETERS* params) override
    {
        rate_.add(id_);
        const bool drew = !(flags & DXGI_PRESENT_TEST) && draw();
        const HRESULT hr = inner_->Present1(sync, flags, params);
        if (drew)
            checkDevice();
        return hr;
    }
    // The menu keeps no buffer between frames: waiting for its work to finish is enough.
    HRESULT STDMETHODCALLTYPE ResizeBuffers(UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT flags) override
    {
        waitBeforeResize();
        const HRESULT hr = inner_->ResizeBuffers(count, width, height, format, flags);
        logResize(hr, count, width, height, format);
        return hr;
    }
    HRESULT STDMETHODCALLTYPE ResizeBuffers1(UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT flags,
                                             const UINT* nodeMasks, IUnknown* const* queues) override
    {
        waitBeforeResize();
        const HRESULT hr = inner_->ResizeBuffers1(count, width, height, format, flags, nodeMasks, queues);
        logResize(hr, count, width, height, format);
        return hr;
    }
    // DXGI cannot report the current color space: track it as it is set.
    HRESULT STDMETHODCALLTYPE SetColorSpace1(DXGI_COLOR_SPACE_TYPE colorSpace) override
    {
        const HRESULT hr = inner_->SetColorSpace1(colorSpace);
        if (SUCCEEDED(hr) && colorSpace != colorSpace_) {
            colorSpace_ = colorSpace;
            log("color space {}", static_cast<int>(colorSpace));
        }
        return hr;
    }

    HRESULT STDMETHODCALLTYPE GetBuffer(UINT index, REFIID riid, void** surface) override { return inner_->GetBuffer(index, riid, surface); }
    HRESULT STDMETHODCALLTYPE SetFullscreenState(BOOL fullscreen, IDXGIOutput* target) override { return inner_->SetFullscreenState(fullscreen, target); }
    HRESULT STDMETHODCALLTYPE GetFullscreenState(BOOL* fullscreen, IDXGIOutput** target) override { return inner_->GetFullscreenState(fullscreen, target); }
    HRESULT STDMETHODCALLTYPE GetDesc(DXGI_SWAP_CHAIN_DESC* desc) override { return inner_->GetDesc(desc); }
    HRESULT STDMETHODCALLTYPE ResizeTarget(const DXGI_MODE_DESC* params) override { return inner_->ResizeTarget(params); }
    HRESULT STDMETHODCALLTYPE GetContainingOutput(IDXGIOutput** output) override { return inner_->GetContainingOutput(output); }
    HRESULT STDMETHODCALLTYPE GetFrameStatistics(DXGI_FRAME_STATISTICS* stats) override { return inner_->GetFrameStatistics(stats); }
    HRESULT STDMETHODCALLTYPE GetLastPresentCount(UINT* count) override { return inner_->GetLastPresentCount(count); }
    HRESULT STDMETHODCALLTYPE GetDesc1(DXGI_SWAP_CHAIN_DESC1* desc) override { return inner_->GetDesc1(desc); }
    HRESULT STDMETHODCALLTYPE GetFullscreenDesc(DXGI_SWAP_CHAIN_FULLSCREEN_DESC* desc) override { return inner_->GetFullscreenDesc(desc); }
    HRESULT STDMETHODCALLTYPE GetHwnd(HWND* window) override { return inner_->GetHwnd(window); }
    HRESULT STDMETHODCALLTYPE GetCoreWindow(REFIID riid, void** window) override { return inner_->GetCoreWindow(riid, window); }
    BOOL STDMETHODCALLTYPE IsTemporaryMonoSupported() override { return inner_->IsTemporaryMonoSupported(); }
    HRESULT STDMETHODCALLTYPE GetRestrictToOutput(IDXGIOutput** output) override { return inner_->GetRestrictToOutput(output); }
    HRESULT STDMETHODCALLTYPE SetBackgroundColor(const DXGI_RGBA* color) override { return inner_->SetBackgroundColor(color); }
    HRESULT STDMETHODCALLTYPE GetBackgroundColor(DXGI_RGBA* color) override { return inner_->GetBackgroundColor(color); }
    HRESULT STDMETHODCALLTYPE SetRotation(DXGI_MODE_ROTATION rotation) override { return inner_->SetRotation(rotation); }
    HRESULT STDMETHODCALLTYPE GetRotation(DXGI_MODE_ROTATION* rotation) override { return inner_->GetRotation(rotation); }
    HRESULT STDMETHODCALLTYPE SetSourceSize(UINT width, UINT height) override { return inner_->SetSourceSize(width, height); }
    HRESULT STDMETHODCALLTYPE GetSourceSize(UINT* width, UINT* height) override { return inner_->GetSourceSize(width, height); }
    HRESULT STDMETHODCALLTYPE SetMaximumFrameLatency(UINT latency) override { return inner_->SetMaximumFrameLatency(latency); }
    HRESULT STDMETHODCALLTYPE GetMaximumFrameLatency(UINT* latency) override { return inner_->GetMaximumFrameLatency(latency); }
    HANDLE STDMETHODCALLTYPE GetFrameLatencyWaitableObject() override { return inner_->GetFrameLatencyWaitableObject(); }
    HRESULT STDMETHODCALLTYPE SetMatrixTransform(const DXGI_MATRIX_3X2_F* matrix) override { return inner_->SetMatrixTransform(matrix); }
    HRESULT STDMETHODCALLTYPE GetMatrixTransform(DXGI_MATRIX_3X2_F* matrix) override { return inner_->GetMatrixTransform(matrix); }
    UINT STDMETHODCALLTYPE GetCurrentBackBufferIndex() override { return inner_->GetCurrentBackBufferIndex(); }
    HRESULT STDMETHODCALLTYPE CheckColorSpaceSupport(DXGI_COLOR_SPACE_TYPE colorSpace, UINT* support) override { return inner_->CheckColorSpaceSupport(colorSpace, support); }
    HRESULT STDMETHODCALLTYPE SetHDRMetaData(DXGI_HDR_METADATA_TYPE type, UINT size, void* metadata) override { return inner_->SetHDRMetaData(type, size, metadata); }

private:
    // D3D12 when the swapchain was created on a queue, D3D11 otherwise (created on the device).
    bool draw()
    {
        const std::lock_guard drawing(g_drawLock);
        noteDrawingThread();
        return drawGuarded(inner_.Get(), queue_.Get(), window_, colorSpace_);
    }

    // 0 in the request means "unchanged": log what the swapchain actually took.
    void logResize(HRESULT hr, UINT count, UINT width, UINT height, DXGI_FORMAT format)
    {
        DXGI_SWAP_CHAIN_DESC1 desc{};
        inner_->GetDesc1(&desc);
        log("ResizeBuffers({}, {}x{}, format {}): 0x{:08X}, now {}x{}, format {}, {} buffers", count, width,
            height, static_cast<int>(format), static_cast<unsigned>(hr), desc.Width, desc.Height,
            static_cast<int>(desc.Format), desc.BufferCount);
    }

    const int id_;
    PresentRate rate_;
    ComPtr<IDXGISwapChain4> inner_;
    ComPtr<ID3D12CommandQueue> queue_; // in D3D12, the queue passed at creation owns the buffers; null in D3D11
    HWND window_;
    DXGI_COLOR_SPACE_TYPE colorSpace_ = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    LONG refs_ = 1;
};

using CreateLegacy = HRESULT(STDMETHODCALLTYPE*)(IDXGIFactory*, IUnknown*, DXGI_SWAP_CHAIN_DESC*, IDXGISwapChain**);
using CreateForHwnd = HRESULT(STDMETHODCALLTYPE*)(IDXGIFactory2*, IUnknown*, HWND, const DXGI_SWAP_CHAIN_DESC1*,
                                                  const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*, IDXGISwapChain1**);

// One entry per factory class: the one from dxgi.dll, and the one from a layer like Streamline when the game
// goes through it. Each class keeps its original functions.
struct FactoryClass {
    void* const* vtable;
    CreateLegacy legacy;
    CreateForHwnd forHwnd;
};
std::array<FactoryClass, 8> g_classes{};
std::atomic<size_t> g_classCount = 0;
std::mutex g_patchLock;
HWND g_window = nullptr;
// Streamline creates its own swapchain inside the game's call: only the outermost call is wrapped.
thread_local int t_depth = 0;

const FactoryClass* classOf(const void* factory)
{
    void* const* vtable = *static_cast<void* const* const*>(factory);
    const size_t count = g_classCount.load(std::memory_order_acquire);
    for (size_t i = 0; i < count; ++i)
        if (g_classes[i].vtable == vtable)
            return &g_classes[i];
    return nullptr;
}

// The class whose originals a call goes to; for a factory whose table was copied from a patched one, the class it was
// copied from: the one sharing the most functions with it.
const FactoryClass& originalsOf(const void* factory)
{
    if (const FactoryClass* const known = classOf(factory))
        return *known;
    constexpr size_t kFunctions = 25; // IDXGIFactory2's
    void* const* vtable = *static_cast<void* const* const*>(factory);
    const auto shared = [&](const FactoryClass& one) {
        size_t same = 0;
        for (size_t i = 0; i < kFunctions; ++i)
            same += one.vtable[i] == vtable[i];
        return same;
    };
    return *std::ranges::max_element(g_classes.begin(), g_classes.begin() + g_classCount.load(std::memory_order_acquire), {}, shared);
}

void wrap(IUnknown* device, HWND window, const void* caller, void** out)
{
    auto* created = static_cast<IUnknown*>(*out);
    const std::string from = moduleOf(caller);
    ComPtr<IDXGISwapChain4> inner;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D11Device> device11;
    DXGI_SWAP_CHAIN_DESC1 desc{};
    if (SUCCEEDED(created->QueryInterface(IID_PPV_ARGS(&inner))))
        inner->GetDesc1(&desc);
    // D3D12 swapchains are created on a command queue, D3D11 ones on the device.
    const bool d3d12 = SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&queue)));
    const bool d3d11 = !d3d12 && SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&device11)));
    // Small swapchains are probes, and only one window gets the menu.
    constexpr UINT kSmallestGame = 100;
    if (!inner || desc.Width < kSmallestGame || desc.Height < kSmallestGame || (g_window && window != g_window) || (!d3d12 && !d3d11)) {
        log("swapchain skipped: {}x{}, created by {}{}", desc.Width, desc.Height, from, d3d12 || d3d11 ? "" : " (neither D3D12 nor D3D11)");
        return;
    }
    if (!g_window) {
        HMODULE creator = nullptr; // the game's own code: the executable, or the DLL holding the engine
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           static_cast<LPCWSTR>(caller), &creator);
        installInputGuard(window, creator);
        SetEvent(g.wrapped);
    }
    g_window = window;
    const void* present = (*reinterpret_cast<void* const* const*>(inner.Get()))[8];
    static std::atomic<int> count = 0;
    const int id = ++count;
    log("swapchain #{} wrapped ({}): {}x{}, {} buffers, format {}, flags 0x{:X}, created by {}, Present in {}", id,
        d3d12 ? "D3D12" : "D3D11", desc.Width, desc.Height, desc.BufferCount, static_cast<int>(desc.Format), desc.Flags, from,
        moduleOf(present));
    created->Release();
    *out = static_cast<IDXGISwapChain4*>(new SwapChain(id, std::move(inner), std::move(queue), window));
}

HRESULT STDMETHODCALLTYPE createSwapChain(IDXGIFactory* factory, IUnknown* device, DXGI_SWAP_CHAIN_DESC* desc,
                                          IDXGISwapChain** out)
{
    const void* caller = _ReturnAddress();
    ++t_depth;
    const HRESULT hr = originalsOf(factory).legacy(factory, device, desc, out);
    --t_depth;
    if (t_depth == 0 && SUCCEEDED(hr) && device && desc && out && *out)
        wrap(device, desc->OutputWindow, caller, reinterpret_cast<void**>(out));
    return hr;
}

HRESULT STDMETHODCALLTYPE createForHwnd(IDXGIFactory2* factory, IUnknown* device, HWND window,
                                        const DXGI_SWAP_CHAIN_DESC1* desc, const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreen,
                                        IDXGIOutput* output, IDXGISwapChain1** out)
{
    const void* caller = _ReturnAddress();
    ++t_depth;
    const HRESULT hr = originalsOf(factory).forHwnd(factory, device, window, desc, fullscreen, output, out);
    --t_depth;
    if (t_depth == 0 && SUCCEEDED(hr) && device && out && *out)
        wrap(device, window, caller, reinterpret_cast<void**>(out));
    return hr;
}

bool writeSlot(void** slot, void* function)
{
    DWORD protection = 0;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &protection))
        return false;
    *slot = function;
    VirtualProtect(slot, sizeof(void*), protection, &protection);
    return true;
}

// The vtable is shared by every factory of the class, including those the game will create.
void patchClass(IUnknown* object)
{
    ComPtr<IDXGIFactory2> factory;
    if (!object || FAILED(object->QueryInterface(IID_PPV_ARGS(&factory))))
        return;
    const std::lock_guard lock(g_patchLock);
    if (classOf(factory.Get()))
        return;
    const size_t count = g_classCount.load();
    if (count == g_classes.size()) {
        log("failed: too many factory classes");
        return;
    }
    constexpr int kCreateSwapChain = 10;
    constexpr int kCreateSwapChainForHwnd = 15;
    auto** vtable = *reinterpret_cast<void***>(factory.Get());
    if (vtable[kCreateSwapChainForHwnd] == reinterpret_cast<void*>(&createForHwnd) ||
        vtable[kCreateSwapChain] == reinterpret_cast<void*>(&createSwapChain))
        return; // copied from a patched table: ours taken as its originals would call itself for ever
    // The entry is published before the patches: a concurrent call always finds it.
    g_classes[count] = {vtable, reinterpret_cast<CreateLegacy>(vtable[kCreateSwapChain]),
                        reinterpret_cast<CreateForHwnd>(vtable[kCreateSwapChainForHwnd])};
    g_classCount.store(count + 1, std::memory_order_release);
    if (!writeSlot(vtable + kCreateSwapChain, reinterpret_cast<void*>(&createSwapChain))
        || !writeSlot(vtable + kCreateSwapChainForHwnd, reinterpret_cast<void*>(&createForHwnd))) {
        log("failed: VirtualProtect on the factory vtable");
        return;
    }
    log("swapchain creation hooked in a factory from {}",
        moduleOf(reinterpret_cast<const void*>(g_classes[count].forHwnd)));
}

// One copy per hooked import: each DLL has its own original function.
template <int N>
struct FactoryExport {
    using Fn = HRESULT(WINAPI*)(REFIID, void**);
    static inline Fn original = nullptr;
    static HRESULT WINAPI hook(REFIID riid, void** out)
    {
        const HRESULT hr = original(riid, out);
        if (SUCCEEDED(hr) && out)
            patchClass(static_cast<IUnknown*>(*out));
        return hr;
    }
};

template <int N>
struct FactoryExport2 {
    using Fn = HRESULT(WINAPI*)(UINT, REFIID, void**);
    static inline Fn original = nullptr;
    static HRESULT WINAPI hook(UINT flags, REFIID riid, void** out)
    {
        const HRESULT hr = original(flags, riid, out);
        if (SUCCEEDED(hr) && out)
            patchClass(static_cast<IUnknown*>(*out));
        return hr;
    }
};

template <int N>
void hookFactoryExports(const char* dll)
{
    hookImport(dll, "CreateDXGIFactory", 0, &FactoryExport<N>::hook, FactoryExport<N>::original);
    hookImport(dll, "CreateDXGIFactory1", 0, &FactoryExport<N + 1>::hook, FactoryExport<N + 1>::original);
    hookImport(dll, "CreateDXGIFactory2", 0, &FactoryExport2<N>::hook, FactoryExport2<N>::original);
}

} // namespace

void showMenu(Menu& menu, int modules, std::string settings)
{
    g.modules = modules;
    g.settingsFile = std::move(settings);
    g.startSettings = g.savedSettings = files().read(g.settingsFile).value_or("");
    g.menu = &menu;
}

void waitForSwapchain()
{
    WaitForSingleObject(g.wrapped, INFINITE);
}

bool setTheme(std::string_view text, std::string folder, std::string& error)
{
    auto theme = parseTheme(text, error);
    if (!theme)
        return false;
    const std::lock_guard lock(g.themeLock);
    g.pendingTheme.emplace(std::move(*theme), std::move(folder));
    return true;
}

void holdInput(bool hold)
{
    g.inputHeld = hold;
    g.heldDx = 0;
    g.heldDy = 0;
}

void heldPointerMotion(long* dx, long* dy)
{
    const long x = g.heldDx.exchange(0), y = g.heldDy.exchange(0);
    if (dx)
        *dx = x;
    if (dy)
        *dy = y;
}

void setMenuKey(Shortcut key)
{
    g.menuKeyName = shortcutName(key);
    g.input.setMenuKey(key);
}

bool menuIsOpen()
{
    return g.menuOpen;
}

void onFrame(std::function<void()> hook)
{
    g.frameHook = std::move(hook);
}

void keepTexture(void* texture)
{
    if (g.device11)
        return; // D3D11 draws the game's texture itself (picture11): nothing would ever empty the queue
    const std::lock_guard lock(g.copyLock);
    g.toCopy.push_back(texture);
}

// How long a notice stays: long enough to read it, a long one (a game updated since its menu was made) longer.
std::chrono::milliseconds noticeTime(const std::string& text)
{
    constexpr std::chrono::milliseconds kShortest{4000}, kLongest{10000};
    constexpr std::chrono::milliseconds kPerCharacter{100}; // a reading pace: 80 characters, 8 seconds
    return std::clamp(kPerCharacter * static_cast<long long>(text.size()), kShortest, kLongest);
}

bool keepFile(const std::string& name, std::string_view content)
{
    if (filesUsable()) {
        files().write(name, content);
        return true;
    }
    if (!g.lossTold.exchange(true))
        notify(tr(kNothingSaved));
    return false;
}

void notify(std::string text)
{
    log("notification: {}", text);
    const std::lock_guard lock(g.noticeLock);
    g.activity.insert(g.activity.begin(), text);
    if (g.activity.size() > 12)
        g.activity.pop_back();
    g.noticeUntil = Clock::now() + noticeTime(text);
    g.notice = std::move(text);
}

void setArtwork(void* texture)
{
    g.artwork = texture;
}

void setOverlay(const void* owner, void (*draw)(PwCanvas* canvas, void* user), void* user)
{
    const std::lock_guard lock(g_overlayLock);
    std::erase_if(g_overlays, [&](const Overlay& overlay) { return overlay.owner == owner; });
    if (draw)
        g_overlays.push_back({owner, draw, user});
    g_anyOverlay = !g_overlays.empty();
}

void canvasInfo(PwCanvas* canvas, float* width, float* height, float* scale)
{
    const Canvas& c = canvasOf(canvas);
    if (width)
        *width = c.width;
    if (height)
        *height = c.height;
    if (scale)
        *scale = c.scale;
}

void canvasLine(PwCanvas* canvas, float x0, float y0, float x1, float y1, std::uint32_t color, float thickness)
{
    const Canvas& c = canvasOf(canvas);
    c.list->AddLine(c.at(x0, y0), c.at(x1, y1), color, std::max(thickness, 1.0f));
}

void canvasCircle(PwCanvas* canvas, float x, float y, float radius, std::uint32_t color, float thickness)
{
    const Canvas& c = canvasOf(canvas);
    if (thickness <= 0.0f)
        c.list->AddCircleFilled(c.at(x, y), radius, color);
    else
        c.list->AddCircle(c.at(x, y), radius, color, 0, thickness);
}

void canvasRect(PwCanvas* canvas, float x0, float y0, float x1, float y1, std::uint32_t color, float rounding, float thickness)
{
    const Canvas& c = canvasOf(canvas);
    if (thickness <= 0.0f)
        c.list->AddRectFilled(c.at(x0, y0), c.at(x1, y1), color, rounding);
    else
        c.list->AddRect(c.at(x0, y0), c.at(x1, y1), color, rounding, 0, thickness);
}

void canvasText(PwCanvas* canvas, float x, float y, const char* text, std::uint32_t color, float size, int align)
{
    ImDrawList& list = *canvasOf(canvas).list;
    const ImVec2 point = canvasOf(canvas).at(x, y);
    x = point.x, y = point.y;
    ImFont* font = g.fonts.semibold ? g.fonts.semibold : g.fonts.regular;
    if (!font || !text || !*text)
        return;
    const std::string shown = visualOrder(text);
    text = shown.c_str();
    const float width = font->CalcTextSizeA(size, FLT_MAX, 0.0f, text).x;
    const float left = align == 1 ? x - width / 2.0f : align == 2 ? x - width : x;
    const ImU32 outline = IM_COL32(0, 0, 0, (color >> 24) * 3 / 4); // readable over snow and night alike
    for (const ImVec2 off : {ImVec2{-1, 0}, ImVec2{1, 0}, ImVec2{0, -1}, ImVec2{0, 1}})
        list.AddText(font, size, {left + off.x, y + off.y}, outline, text);
    list.AddText(font, size, {left, y}, color, text);
}

void drawCanvasPage(void* list, float x0, float y0, float x1, float y1, float scale, void (*draw)(PwCanvas*, void*), void* user)
{
    Canvas canvas{static_cast<ImDrawList*>(list), x1 - x0, y1 - y0, scale, x0, y0};
    g.canvasTyping = false; // said again by the page's draw (canvasText): a page that never asks takes no text
    draw(reinterpret_cast<PwCanvas*>(&canvas), user);
    if (Menu* const menu = g.menu)
        menu->takeCanvasTyped(); // what the page did not ask for: never given to the next one
    g.canvasClicks = 0; // given once
    g.canvasWheel = 0;
}

bool canvasImage(PwCanvas* canvas, void* texture, float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1,
                 std::uint32_t tint)
{
    const Canvas& c = canvasOf(canvas);
    const ImVec2 from = c.at(x0, y0), to = c.at(x1, y1);
    return drawPicture(*c.list, texture, from.x, from.y, to.x, to.y, u0, v0, u1, v1, tint);
}

void canvasLoading(PwCanvas* canvas, const char* text)
{
    const Canvas& c = canvasOf(canvas);
    drawLoading(*c.list, g.fonts, c.x0, c.y0, c.x0 + c.width, c.y0 + c.height, c.scale, text ? text : "");
}

size_t canvasText(PwCanvas*, char* buffer, size_t capacity, int typing)
{
    g.canvasTyping = typing != 0;
    Menu* const menu = g.menu;
    const std::string typed = menu ? menu->takeCanvasTyped() : std::string();
    if (buffer)
        std::memcpy(buffer, typed.data(), std::min(capacity, typed.size()));
    return typed.size();
}

void canvasPointer(PwCanvas* canvas, float* x, float* y, int* clicks, int* wheel)
{
    const Canvas& c = canvasOf(canvas);
    const bool inside = g.pointerX >= c.x0 && g.pointerY >= c.y0 && g.pointerX < c.x0 + c.width && g.pointerY < c.y0 + c.height;
    if (x)
        *x = inside ? g.pointerX - c.x0 : -1.0f;
    if (y)
        *y = inside ? g.pointerY - c.y0 : -1.0f;
    if (clicks)
        *clicks = (inside ? g.canvasClicks : 0) | (g.canvasHeld ? 4 : 0);
    if (wheel)
        *wheel = g.canvasWheel;
}

void setGameVersion(std::string text)
{
    const std::lock_guard lock(g.versionLock);
    g.gameVersion = std::move(text);
}

void holdDrawing(bool hold)
{
    g.drawingHeld = hold;
}

bool drawingHeld()
{
    return g.drawingHeld;
}

bool& titleLogoShown()
{
    static bool shown = true; // the menu's switch, read on the render thread where the menu runs
    return shown;
}

void setAtTitle(bool atTitle)
{
    g.atTitle = atTitle;
}

void setSupportVersion(std::string text)
{
    const std::lock_guard lock(g.versionLock);
    g.supportVersion = std::move(text);
}

void setUnavailable(std::string label, std::string reason)
{
    const std::lock_guard lock(g.noticeLock);
    if (reason.empty())
        g.unavailable.erase(label);
    else
        g.unavailable[std::move(label)] = std::move(reason);
    g.unavailableChanged = true;
}

void playMenu(std::string letters)
{
    const std::lock_guard lock(g.scriptLock);
    g.script += letters;
}

void* gameWindow()
{
    return g_window;
}

bool captureFrame(const std::wstring& path, int step)
{
    CaptureRequest request;
    request.step = std::clamp(step, 1, 16);
    {
        std::unique_lock lock(g.captureLock);
        if (g.capture)
            return false; // one capture at a time
        g.capture = &request;
        const bool shown = g.captureDone.wait_for(lock, std::chrono::seconds(5), [&] { return request.done; });
        g.capture = nullptr;
        if (!shown) {
            log("capture: no frame shown within 5 s (game minimized?)");
            return false;
        }
    }
    if (request.bgra.empty())
        return false;

    // WIC writes the PNG. This thread belongs to the caller, not to the game.
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool written = false;
    {
        ComPtr<IWICImagingFactory> factory;
        ComPtr<IWICStream> stream;
        ComPtr<IWICBitmapEncoder> encoder;
        ComPtr<IWICBitmapFrameEncode> frame;
        WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
        const UINT stride = request.width * 4;
        written = ok(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)), "WIC")
            && ok(factory->CreateStream(&stream), "WIC stream")
            && ok(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE), "capture file")
            && ok(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder), "PNG encoder")
            && ok(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache), "PNG Initialize")
            && ok(encoder->CreateNewFrame(&frame, nullptr), "PNG frame")
            && ok(frame->Initialize(nullptr), "PNG frame Initialize")
            && ok(frame->SetSize(request.width, request.height), "PNG SetSize")
            && ok(frame->SetPixelFormat(&format), "PNG SetPixelFormat")
            && ok(frame->WritePixels(request.height, stride, static_cast<UINT>(request.bgra.size()), request.bgra.data()),
                  "PNG WritePixels")
            && ok(frame->Commit(), "PNG frame Commit")
            && ok(encoder->Commit(), "PNG Commit");
    }
    if (SUCCEEDED(com))
        CoUninitialize();
    return written;
}

void enableClearTest()
{
    g.clearTest = true;
    log("clear test on: the menu's picture cleared to a faint magenta, under what the menu draws");
}

void enableCompositeTest()
{
    g.compositeTest = true;
    log("composite test on: red where the composite reads the menu's picture, a faint veil elsewhere");
}

void enableD3D12DebugLayer(bool gpuValidation)
{
    ComPtr<ID3D12Debug> debug;
    const auto getDebug = d3d12Function<decltype(D3D12GetDebugInterface)>("D3D12GetDebugInterface");
    if (!getDebug || FAILED(getDebug(IID_PPV_ARGS(&debug)))) {
        log("D3D12 debug layer not available (Windows' Graphics Tools not installed?)");
        return;
    }
    debug->EnableDebugLayer();
    g.debugLayer = true;
    // GPU-based validation: what each shader reads checked on the GPU (a descriptor, a resource's state or residency).
    if (ComPtr<ID3D12Debug1> gpu; gpuValidation && SUCCEEDED(debug.As(&gpu))) {
        gpu->SetEnableGPUBasedValidation(TRUE);
        log("D3D12 GPU-based validation on: much slower");
    }
    // Microsoft: a device made before the layer is turned on is removed. The ASI loads before the game's first frame in
    // the games tried; a proxy that loads it later would make the game lose its device.
    log("D3D12 debug layer on: the game is slower, its messages go to this log; a device made before now is removed");
}

bool installD3D12Overlay()
{
    g.wrapped = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    ComPtr<IDXGIFactory2> factory;
    if (!ok(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)), "CreateDXGIFactory2"))
        return false;
    patchClass(factory.Get());
    // A game that goes through a layer (Streamline) gets a factory of another class: catch it when it is created.
    hookFactoryExports<0>("dxgi.dll");
    hookFactoryExports<2>("sl.interposer.dll");
    return true;
}

GameShown gameShown()
{
    return {g.game, gameVersion(), supportVersion()};
}

} // namespace xm
