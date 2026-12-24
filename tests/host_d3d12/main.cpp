// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

// D3D12 test program: shows the menu without a game.
//
//   host_d3d12                                     interactive window
//   host_d3d12 --size 5120x1440 --script dds --shot menu.bmp
//                                                  renders without a visible window, image written to disk
//   host_d3d12 --asi build\Release\Pausewand.asi --shot asi.bmp
//                                                  menu drawn by the ASI, as in a game
//   host_d3d12 --theme path\to\my.theme --script dds --shot themed.bmp
//                                                  the menu in a game's theme
//   host_d3d12 --theme my.theme --watch            theme editor: the window follows each save of the theme (colors,
//                                                  motif, radii, case; fonts at the next start), errors in the console
//
// --script letters: u up, d down, l left, r right, s select, b back.
// --text-size N: the menu drawn at xm::kTextSizes[N] (0 to 3); --text-size-later N: changed to it after a few frames.
// --pointer X,Y: the mouse pointer there for a --shot (what is under it outlined, a tile's description shown).

#include "core/menu.hpp"
#include "core/i18n.hpp"
#include "core/theme.hpp"
#include "demo_menu.hpp"
#include "host/nav_input.hpp"
#include "view/menu_view.hpp"

#include <imgui.h>
#include <imgui_impl_dx12.h>
#include <imgui_impl_win32.h>

#include <d3d12.h>
#include <dxgi1_5.h>
#include <windows.h>
#include <wrl/client.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace {

constexpr UINT kBuffers = 2;
constexpr UINT kSrvCount = 64;
constexpr DXGI_FORMAT kFormat = DXGI_FORMAT_R8G8B8A8_UNORM;

struct Options {
    UINT width = 1600;
    UINT height = 900;
    std::string script;
    std::string shot;
    std::string asi;
    std::string theme; // a theme file
    bool watch = false; // read the theme again each time it is saved
    std::string language; // a menu language ("ja")
    std::string unavailable; // labels greyed out, comma separated ("Remove,Infinite stamina")
    POINT pointer{-1, -1};   // --pointer, for a shot
    int textSize = 0;        // --text-size, an index into xm::kTextSizes
    int textSizeLater = -1;  // --text-size-later: given after a few frames at the menu's own (as a player changes it)
};

struct Gpu {
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<IDXGISwapChain3> swapChain;
    ComPtr<ID3D12DescriptorHeap> rtvHeap;
    ComPtr<ID3D12DescriptorHeap> srvHeap;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> fence;
    ComPtr<ID3D12Resource> targets[kBuffers];
    HANDLE fenceEvent = nullptr;
    UINT64 fenceValue = 0;
    UINT rtvSize = 0;
    UINT srvSize = 0;
    std::vector<UINT> freeSrv;
    UINT width = 0;
    UINT height = 0;
};

Gpu g;
UINT g_pendingWidth = 0;
UINT g_pendingHeight = 0;

void check(HRESULT hr, const char* what)
{
    if (FAILED(hr)) {
        std::fprintf(stderr, "%s: 0x%08lX\n", what, static_cast<unsigned long>(hr));
        std::exit(1);
    }
}

// shortcut: a single frame in flight, not worth optimizing for a test program.
void waitIdle()
{
    check(g.queue->Signal(g.fence.Get(), ++g.fenceValue), "Signal");
    if (g.fence->GetCompletedValue() < g.fenceValue) {
        check(g.fence->SetEventOnCompletion(g.fenceValue, g.fenceEvent), "SetEventOnCompletion");
        WaitForSingleObject(g.fenceEvent, INFINITE);
    }
}

D3D12_CPU_DESCRIPTOR_HANDLE rtv(UINT index)
{
    auto handle = g.rtvHeap->GetCPUDescriptorHandleForHeapStart();
    handle.ptr += static_cast<SIZE_T>(index) * g.rtvSize;
    return handle;
}

void createTargets()
{
    for (UINT i = 0; i < kBuffers; ++i) {
        check(g.swapChain->GetBuffer(i, IID_PPV_ARGS(&g.targets[i])), "GetBuffer");
        g.device->CreateRenderTargetView(g.targets[i].Get(), nullptr, rtv(i));
    }
}

void createGpu(HWND window, UINT width, UINT height)
{
    g.width = width;
    g.height = height;

    ComPtr<IDXGIFactory4> factory;
    check(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)), "CreateDXGIFactory2");
    check(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&g.device)), "D3D12CreateDevice");

    D3D12_COMMAND_QUEUE_DESC queueDesc{};
    queueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    check(g.device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&g.queue)), "CreateCommandQueue");

    DXGI_SWAP_CHAIN_DESC1 swapDesc{};
    swapDesc.Width = width;
    swapDesc.Height = height;
    swapDesc.Format = kFormat;
    swapDesc.SampleDesc.Count = 1;
    swapDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    swapDesc.BufferCount = kBuffers;
    // SEQUENTIAL keeps the image after Present, to capture what the ASI drew on it (see renderFrame).
    swapDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    ComPtr<IDXGISwapChain1> swapChain;
    check(factory->CreateSwapChainForHwnd(g.queue.Get(), window, &swapDesc, nullptr, nullptr, &swapChain), "CreateSwapChainForHwnd");
    check(swapChain.As(&g.swapChain), "IDXGISwapChain3");

    D3D12_DESCRIPTOR_HEAP_DESC rtvDesc{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, kBuffers, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
    check(g.device->CreateDescriptorHeap(&rtvDesc, IID_PPV_ARGS(&g.rtvHeap)), "RTV heap");
    g.rtvSize = g.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

    D3D12_DESCRIPTOR_HEAP_DESC srvDesc{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kSrvCount, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    check(g.device->CreateDescriptorHeap(&srvDesc, IID_PPV_ARGS(&g.srvHeap)), "SRV heap");
    g.srvSize = g.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    for (UINT i = kSrvCount; i > 0; --i)
        g.freeSrv.push_back(i - 1);

    check(g.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&g.allocator)), "CreateCommandAllocator");
    check(g.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g.allocator.Get(), nullptr, IID_PPV_ARGS(&g.list)), "CreateCommandList");
    check(g.list->Close(), "Close");
    check(g.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g.fence)), "CreateFence");
    g.fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);

    createTargets();
}

void resize(UINT width, UINT height)
{
    waitIdle();
    for (auto& target : g.targets)
        target.Reset();
    check(g.swapChain->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0), "ResizeBuffers");
    g.width = width;
    g.height = height;
    createTargets();
}

void transition(ID3D12Resource* resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
{
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = resource;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = before;
    barrier.Transition.StateAfter = after;
    g.list->ResourceBarrier(1, &barrier);
}

void initImGui(HWND window)
{
    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr; // nothing to persist, and no imgui.ini in the working directory
    ImGui_ImplWin32_Init(window);

    ImGui_ImplDX12_InitInfo init{};
    init.Device = g.device.Get();
    init.CommandQueue = g.queue.Get();
    init.NumFramesInFlight = kBuffers;
    init.RTVFormat = kFormat;
    init.DSVFormat = DXGI_FORMAT_UNKNOWN;
    init.SrvDescriptorHeap = g.srvHeap.Get();
    init.SrvDescriptorAllocFn = [](ImGui_ImplDX12_InitInfo*, D3D12_CPU_DESCRIPTOR_HANDLE* cpu, D3D12_GPU_DESCRIPTOR_HANDLE* gpu) {
        const UINT index = g.freeSrv.back();
        g.freeSrv.pop_back();
        cpu->ptr = g.srvHeap->GetCPUDescriptorHandleForHeapStart().ptr + static_cast<SIZE_T>(index) * g.srvSize;
        gpu->ptr = g.srvHeap->GetGPUDescriptorHandleForHeapStart().ptr + static_cast<UINT64>(index) * g.srvSize;
    };
    init.SrvDescriptorFreeFn = [](ImGui_ImplDX12_InitInfo*, D3D12_CPU_DESCRIPTOR_HANDLE cpu, D3D12_GPU_DESCRIPTOR_HANDLE) {
        g.freeSrv.push_back(static_cast<UINT>((cpu.ptr - g.srvHeap->GetCPUDescriptorHandleForHeapStart().ptr) / g.srvSize));
    };
    ImGui_ImplDX12_Init(&init);
}

// Copies the current buffer to a BMP file. The buffer must be in the RENDER_TARGET state.
void writeShot(ID3D12Resource* target, const std::string& path)
{
    D3D12_RESOURCE_DESC desc = target->GetDesc();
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
    check(g.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback)), "readback");

    transition(target, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
    D3D12_TEXTURE_COPY_LOCATION source{};
    source.pResource = target;
    source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    D3D12_TEXTURE_COPY_LOCATION destination{};
    destination.pResource = readback.Get();
    destination.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    destination.PlacedFootprint = footprint;
    g.list->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
    transition(target, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);

    check(g.list->Close(), "Close");
    ID3D12CommandList* lists[] = {g.list.Get()};
    g.queue->ExecuteCommandLists(1, lists);
    waitIdle();

    const auto width = static_cast<int32_t>(desc.Width);
    const auto height = static_cast<int32_t>(desc.Height);
    const auto imageSize = static_cast<uint32_t>(width) * static_cast<uint32_t>(height) * 4;

    BITMAPFILEHEADER file{};
    file.bfType = 0x4D42;
    file.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    file.bfSize = file.bfOffBits + imageSize;
    BITMAPINFOHEADER info{};
    info.biSize = sizeof(info);
    info.biWidth = width;
    info.biHeight = -height;
    info.biPlanes = 1;
    info.biBitCount = 32;
    info.biCompression = BI_RGB;

    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(&file), sizeof(file));
    out.write(reinterpret_cast<const char*>(&info), sizeof(info));

    void* mapped = nullptr;
    check(readback->Map(0, nullptr, &mapped), "Map");
    std::vector<uint8_t> line(static_cast<size_t>(width) * 4);
    for (int32_t y = 0; y < height; ++y) {
        const auto* row = static_cast<const uint8_t*>(mapped) + static_cast<size_t>(y) * footprint.Footprint.RowPitch;
        for (int32_t x = 0; x < width; ++x) {
            const uint8_t* pixel = row + static_cast<size_t>(x) * 4;
            uint8_t* bgra = line.data() + static_cast<size_t>(x) * 4;
            bgra[0] = pixel[2];
            bgra[1] = pixel[1];
            bgra[2] = pixel[0];
            bgra[3] = 255;
        }
        out.write(reinterpret_cast<const char*>(line.data()), static_cast<std::streamsize>(line.size()));
    }
    readback->Unmap(0, nullptr);
}

// The real cursor in the window (in a game, the overlay follows the mouse motion it hides instead).
std::vector<xm::Hotspot> g_spots;
POINT g_pointer{-1, -1};

xm::Theme g_theme = xm::defaultTheme();
ImTextureData* g_artwork = nullptr; // the theme's picture
ImTextureData* g_logo = nullptr;    // the theme's logo
ImTextureData* g_backdrop = nullptr; // the theme's picture behind the menu
ImTextureData* g_ornament = nullptr; // the theme's corner ornament
ImTextureData* g_brand = nullptr;    // the theme's picture in place of the brand mark

// Returns false when the image has been captured and the program must stop.
bool renderFrame(const xm::Menu& menu, const xm::Fonts& font, const std::string& shot, bool injected)
{
    ImGui_ImplDX12_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::GetIO().DisplaySize = {static_cast<float>(g.width), static_cast<float>(g.height)};
    ImGui::NewFrame();

    static const std::string activity[] = {"Added: Healing Potion x 3", "Unlimited Carry: on"};
    const xm::Frame frame = xm::frameFor(static_cast<float>(g.width), static_cast<float>(g.height), menu.zoom()); // as in a game
    if (menu.isOpen())
        xm::drawMenu(*ImGui::GetForegroundDrawList(), font, menu, frame, {"D3D12 host", 1, activity, "Added: Healing Potion x 3", {}, &g_theme, nullptr, g_artwork, g_logo,
                      static_cast<float>(g_pointer.x), static_cast<float>(g_pointer.y), PAUSEWAND_VERSION, "1.2.0", "", g_backdrop, g_ornament, g_brand}, &g_spots);
    if (menu.isOpen() && g_pointer.x >= 0) {
        const float x = static_cast<float>(g_pointer.x), y = static_cast<float>(g_pointer.y);
        xm::drawPointer(*ImGui::GetForegroundDrawList(), font, menu, g_spots, x, y, frame.scale);
    }
    ImGui::Render();

    const UINT index = g.swapChain->GetCurrentBackBufferIndex();
    ID3D12Resource* target = g.targets[index].Get();

    check(g.allocator->Reset(), "allocator Reset");
    check(g.list->Reset(g.allocator.Get(), nullptr), "list Reset");
    transition(target, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);

    // The ASI draws in Present, and D3D12 forbids reading a presented buffer: capture
    // the buffer when it comes back, before clearing it. SEQUENTIAL kept the ASI's drawing in it.
    static UINT presented = 0;
    // A few extra frames: the ASI loads its modules after the swapchain is created.
    if (!shot.empty() && injected && presented >= kBuffers + 30) {
        writeShot(target, shot);
        return false;
    }

    const float clear[4] = {0.22f, 0.27f, 0.32f, 1.0f};
    const auto view = rtv(index);
    g.list->ClearRenderTargetView(view, clear, 0, nullptr);
    g.list->OMSetRenderTargets(1, &view, FALSE, nullptr);
    ID3D12DescriptorHeap* heaps[] = {g.srvHeap.Get()};
    g.list->SetDescriptorHeaps(1, heaps);
    ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), g.list.Get());

    if (!shot.empty() && !injected) {
        writeShot(target, shot);
        return false;
    }

    transition(target, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
    check(g.list->Close(), "Close");
    ID3D12CommandList* lists[] = {g.list.Get()};
    g.queue->ExecuteCommandLists(1, lists);
    const HRESULT present = g.swapChain->Present(1, 0);
    check(present, "Present");
    waitIdle();
    ++presented;
    return true;
}

LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
{
    switch (message) {
    case WM_SIZE:
        if (wParam != SIZE_MINIMIZED) {
            g_pendingWidth = LOWORD(lParam);
            g_pendingHeight = HIWORD(lParam);
        }
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcW(window, message, wParam, lParam);
    }
}

Options parse(int argc, char** argv)
{
    Options options;
    for (int i = 1; i < argc; i += 2) {
        const std::string name = argv[i];
        if (name == "--watch") {
            options.watch = true;
            --i; // a flag: no value after it
            continue;
        }
        if (i + 1 >= argc) {
            std::fprintf(stderr, "%s expects a value\n", name.c_str());
            std::exit(2);
        }
        const std::string value = argv[i + 1];
        if (name == "--size") {
            if (sscanf_s(value.c_str(), "%ux%u", &options.width, &options.height) != 2) {
                std::fprintf(stderr, "--size expects WIDTHxHEIGHT\n");
                std::exit(2);
            }
        } else if (name == "--script") {
            options.script = value;
        } else if (name == "--shot") {
            options.shot = value;
        } else if (name == "--asi") {
            options.asi = value;
        } else if (name == "--theme") {
            options.theme = value;
        } else if (name == "--language") {
            options.language = value;
        } else if (name == "--text-size-later") {
            options.textSizeLater = std::atoi(value.c_str());
        } else if (name == "--text-size") {
            options.textSize = std::atoi(value.c_str());
        } else if (name == "--unavailable") {
            options.unavailable = value;
        } else if (name == "--pointer") {
            if (sscanf_s(value.c_str(), "%ld,%ld", &options.pointer.x, &options.pointer.y) != 2) {
                std::fprintf(stderr, "--pointer expects X,Y\n");
                std::exit(2);
            }
        } else {
            std::fprintf(stderr, "unknown option: %s\n", name.c_str());
            std::exit(2);
        }
    }
    return options;
}

// A theme file, parsed: nullopt with the reason in `error`.
std::optional<xm::Theme> readTheme(const std::string& path, std::string& error)
{
    std::ifstream file(path);
    if (!file) {
        error = "cannot read";
        return std::nullopt;
    }
    return xm::parseTheme(std::string(std::istreambuf_iterator<char>(file), {}), error);
}

} // namespace

int main(int argc, char** argv)
{
    const Options options = parse(argc, argv);
    const bool headless = !options.shot.empty();
    g_pointer = options.pointer;

    ImGui_ImplWin32_EnableDpiAwareness();
    WNDCLASSEXW windowClass{sizeof(windowClass)};
    windowClass.lpfnWndProc = windowProc;
    windowClass.hInstance = GetModuleHandleW(nullptr);
    windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    windowClass.lpszClassName = L"PausewandHost";
    RegisterClassExW(&windowClass);

    RECT rect{0, 0, static_cast<LONG>(options.width), static_cast<LONG>(options.height)};
    AdjustWindowRect(&rect, WS_OVERLAPPEDWINDOW, FALSE);
    HWND window = CreateWindowW(windowClass.lpszClassName, L"Pausewand - D3D12 host", WS_OVERLAPPEDWINDOW,
                                CW_USEDEFAULT, CW_USEDEFAULT, rect.right - rect.left, rect.bottom - rect.top,
                                nullptr, nullptr, windowClass.hInstance, nullptr);

    const bool injected = !options.asi.empty();
    if (injected) {
        if (!LoadLibraryA(options.asi.c_str())) {
            std::fprintf(stderr, "cannot load %s\n", options.asi.c_str());
            return 1;
        }
        // shortcut: the ASI hooks from its own thread with no handshake, one second is enough in practice.
        Sleep(1000);
    }

    createGpu(window, options.width, options.height);
    initImGui(window);
    g_pendingWidth = g_pendingHeight = 0;
    if (!headless)
        ShowWindow(window, SW_SHOWDEFAULT);

    xm::setLanguage(options.language); // before the fonts: their order follows the language
    xm::Fonts font;
    {
        font.regular = xm::loadFont(R"(C:\Windows\Fonts\segoeui.ttf)");
        if (!font.regular)
            font.regular = ImGui::GetIO().Fonts->AddFontDefault();
        font.semibold = xm::loadFont(R"(C:\Windows\Fonts\seguisb.ttf)");
        font.bold = xm::loadFont(R"(C:\Windows\Fonts\segoeuib.ttf)");
    }
    if (!options.theme.empty()) {
        std::string error;
        const auto theme = readTheme(options.theme, error);
        if (!theme) {
            std::fprintf(stderr, "%s: %s\n", options.theme.c_str(), error.empty() ? "cannot read" : error.c_str());
            return 2;
        }
        g_theme = *theme;
        const std::string folder = std::filesystem::path(options.theme).parent_path().string();
        if (const std::string failed = xm::loadThemeFonts(g_theme, folder, font); !failed.empty())
            std::fprintf(stderr, "fonts not loaded: %s\n", failed.c_str());
        // Each picture the theme names, from its folder: null, said, when it does not load.
        const auto picture = [&](const std::string& file) -> ImTextureData* {
            if (file.empty())
                return nullptr;
            std::string failed;
            ImTextureData* texture = xm::loadImage(folder + "\\" + file, std::nullopt, failed);
            if (!texture)
                std::fprintf(stderr, "picture not loaded: %s\n", failed.c_str());
            return texture;
        };
        g_artwork = picture(g_theme.artwork);
        g_logo = picture(g_theme.logo);
        g_backdrop = picture(g_theme.backdrop);
        g_ornament = picture(g_theme.ornament);
        g_brand = picture(g_theme.brand);
    }

    xm::DemoState state;
    xm::Menu menu("Pausewand");
    menu.textSize() = options.textSize;
    xm::fillDemo(menu, state);
    std::map<std::string, std::string> greyed;
    for (std::size_t at = 0; at < options.unavailable.size();) {
        const std::size_t end = (std::min)(options.unavailable.find(',', at), options.unavailable.size());
        greyed[options.unavailable.substr(at, end - at)] = "Not available in this game version";
        at = end + 1;
    }
    menu.setUnavailable(greyed);
    if (!injected)
        menu.toggleOpen();
    if (const char unknown = menu.play(options.script)) {
        std::fprintf(stderr, "unknown script letter: %c\n", unknown);
        return 2;
    }

    if (options.textSizeLater >= 0) { // a few frames first, the fonts' atlas built for them, then the size changed
        for (int i = 0; i < 3; ++i)
            renderFrame(menu, font, "", injected);
        menu.textSize() = options.textSizeLater;
    }

    xm::NavInput input;
    const auto start = std::chrono::steady_clock::now();
    // The theme editor: the file's date, looked at twice a second.
    std::error_code ignored;
    auto themeSaved = options.watch ? std::filesystem::last_write_time(options.theme, ignored) : std::filesystem::file_time_type{};
    auto themeLooked = start;
    bool running = true;
    while (running) {
        MSG message;
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            if (message.message == WM_QUIT)
                running = false;
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (!running)
            break;

        if (options.watch && !options.theme.empty() && std::chrono::steady_clock::now() - themeLooked > std::chrono::milliseconds(500)) {
            themeLooked = std::chrono::steady_clock::now();
            if (const auto saved = std::filesystem::last_write_time(options.theme, ignored); !ignored && saved != themeSaved) {
                themeSaved = saved;
                std::string error;
                if (const auto theme = readTheme(options.theme, error)) {
                    g_theme = *theme; // fonts stay those loaded at start
                    std::printf("theme reloaded\n");
                } else {
                    std::printf("theme kept, %s: %s\n", options.theme.c_str(), error.c_str());
                }
                std::fflush(stdout);
            }
        }

        if (g_pendingWidth && g_pendingHeight && !headless) {
            resize(g_pendingWidth, g_pendingHeight);
            g_pendingWidth = g_pendingHeight = 0;
        }

        if (!headless && !injected) {
            const double now = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            const xm::NavFrame frame = input.poll(now, GetForegroundWindow() == window, menu.editing());
            if (frame.toggle)
                menu.toggleOpen();
            if (frame.nav)
                menu.handle(*frame.nav);
            for (const xm::Nav pressed : frame.pressed)
                menu.handle(pressed);
            menu.type(frame.text);
            POINT cursor{};
            RECT client{};
            GetCursorPos(&cursor);
            ScreenToClient(window, &cursor);
            GetClientRect(window, &client);
            g_pointer = PtInRect(&client, cursor) ? cursor : POINT{-1, -1};
            if (frame.click || frame.rightClick)
                if (const xm::Hotspot* under = xm::hotspotAt(g_spots, static_cast<float>(cursor.x), static_cast<float>(cursor.y)))
                    menu.click(under->spot, under->index, frame.rightClick);
        }

        if (!renderFrame(menu, font, options.shot, injected))
            break;
    }

    waitIdle();
    ImGui_ImplDX12_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    DestroyWindow(window);
    return 0;
}
