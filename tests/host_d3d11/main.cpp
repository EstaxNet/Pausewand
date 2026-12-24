// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

// D3D11 test program: a game-like D3D11 swapchain, for the menu drawn by the ASI.
//
//   host_d3d11 Pausewand.asi shot.bmp [WIDTHxHEIGHT]
//
// Creates the swapchain through IDXGIFactory::CreateSwapChain (as Unreal Engine 4 does), clears and presents
// frames, then writes the last image shown, menu included (Pausewand.ini next to the ASI: [debug] open=1).
// Exit code 1 if the ASI changed what the "game" had bound: D3D11 state is shared, the menu must restore it.

#include <d3d11.h>
#include <dxgi1_2.h>
#include <windows.h>
#include <wrl/client.h>

#include <cstdio>
#include <fstream>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace {

void check(HRESULT hr, const char* what)
{
    if (FAILED(hr)) {
        std::fprintf(stderr, "%s failed: 0x%08X\n", what, static_cast<unsigned>(hr));
        std::exit(1);
    }
}

// 32-bit BMP, bottom-up, from BGRA rows.
void writeBmp(const char* path, UINT width, UINT height, const std::uint8_t* data, UINT pitch)
{
    BITMAPFILEHEADER file{};
    BITMAPINFOHEADER info{sizeof(info)};
    info.biWidth = static_cast<LONG>(width);
    info.biHeight = static_cast<LONG>(height);
    info.biPlanes = 1;
    info.biBitCount = 32;
    const DWORD size = width * height * 4;
    file.bfType = 0x4D42;
    file.bfOffBits = sizeof(file) + sizeof(info);
    file.bfSize = file.bfOffBits + size;
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(&file), sizeof(file));
    out.write(reinterpret_cast<const char*>(&info), sizeof(info));
    for (UINT y = height; y-- > 0;)
        out.write(reinterpret_cast<const char*>(data + static_cast<std::size_t>(y) * pitch), width * 4);
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 3) {
        std::fprintf(stderr, "host_d3d11 <asi> <shot.bmp> [WIDTHxHEIGHT]\n");
        return 2;
    }
    UINT width = 1280, height = 720;
    if (argc > 3 && sscanf_s(argv[3], "%ux%u", &width, &height) != 2)
        return 2;

    WNDCLASSEXW windowClass{sizeof(windowClass)};
    windowClass.lpfnWndProc = DefWindowProcW;
    windowClass.hInstance = GetModuleHandleW(nullptr);
    windowClass.lpszClassName = L"PausewandHost11";
    RegisterClassExW(&windowClass);
    HWND window = CreateWindowW(windowClass.lpszClassName, L"Pausewand - D3D11 host", WS_OVERLAPPEDWINDOW, 0, 0,
                                static_cast<int>(width), static_cast<int>(height), nullptr, nullptr, windowClass.hInstance, nullptr);

    if (!LoadLibraryA(argv[1])) {
        std::fprintf(stderr, "cannot load %s\n", argv[1]);
        return 1;
    }
    Sleep(1000); // the ASI hooks from its own thread

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context),
          "D3D11CreateDevice");
    ComPtr<IDXGIFactory1> factory;
    check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "CreateDXGIFactory1");
    DXGI_SWAP_CHAIN_DESC desc{};
    desc.BufferDesc = {width, height, {0, 1}, DXGI_FORMAT_R8G8B8A8_UNORM};
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 1;
    desc.OutputWindow = window;
    desc.Windowed = TRUE;
    // SEQUENTIAL (bit-block transfer) keeps the image after Present: what the ASI drew can be read back.
    desc.SwapEffect = DXGI_SWAP_EFFECT_SEQUENTIAL;
    ComPtr<IDXGISwapChain> swapChain;
    check(factory->CreateSwapChain(device.Get(), &desc, &swapChain), "CreateSwapChain");

    ComPtr<ID3D11Texture2D> buffer;
    check(swapChain->GetBuffer(0, IID_PPV_ARGS(&buffer)), "GetBuffer");
    ComPtr<ID3D11RenderTargetView> target;
    check(device->CreateRenderTargetView(buffer.Get(), nullptr, &target), "CreateRenderTargetView");
    // The "game's" state: a target and an odd viewport, which must come back unchanged after each Present.
    const D3D11_VIEWPORT viewport{10.0f, 20.0f, 300.0f, 200.0f, 0.0f, 1.0f};
    bool kept = true;
    for (int frame = 0; frame < 60; ++frame) {
        const float clear[4] = {0.22f, 0.27f, 0.32f, 1.0f};
        context->ClearRenderTargetView(target.Get(), clear);
        ID3D11RenderTargetView* targets[] = {target.Get()};
        context->OMSetRenderTargets(1, targets, nullptr);
        context->RSSetViewports(1, &viewport);
        check(swapChain->Present(0, 0), "Present");

        ComPtr<ID3D11RenderTargetView> bound;
        context->OMGetRenderTargets(1, &bound, nullptr);
        UINT count = 1;
        D3D11_VIEWPORT after{};
        context->RSGetViewports(&count, &after);
        if (bound.Get() != target.Get() || count != 1 || after.TopLeftX != viewport.TopLeftX || after.Width != viewport.Width)
            kept = false;
        Sleep(16);
    }

    // The image shown last, menu included.
    D3D11_TEXTURE2D_DESC stagingDesc{};
    buffer->GetDesc(&stagingDesc);
    stagingDesc.Usage = D3D11_USAGE_STAGING;
    stagingDesc.BindFlags = 0;
    stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    check(device->CreateTexture2D(&stagingDesc, nullptr, &staging), "staging texture");
    context->CopyResource(staging.Get(), buffer.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    check(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped), "Map");
    std::vector<std::uint8_t> bgra(static_cast<std::size_t>(width) * height * 4);
    for (UINT y = 0; y < height; ++y)
        for (UINT x = 0; x < width; ++x) {
            const auto* rgba = static_cast<const std::uint8_t*>(mapped.pData) + static_cast<std::size_t>(y) * mapped.RowPitch + x * 4;
            std::uint8_t* out = bgra.data() + (static_cast<std::size_t>(y) * width + x) * 4;
            out[0] = rgba[2], out[1] = rgba[1], out[2] = rgba[0], out[3] = 255;
        }
    context->Unmap(staging.Get(), 0);
    writeBmp(argv[2], width, height, bgra.data(), width * 4);
    std::printf("state kept by the menu: %s\n", kept ? "yes" : "NO");
    return kept ? 0 : 1;
}
