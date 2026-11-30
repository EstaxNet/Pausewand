// An image file (a theme's picture) decoded by Windows Imaging Component into an ImGui texture.

#include "view/menu_view.hpp"

#include <imgui.h>
#include <imgui_internal.h> // RegisterUserTexture

#include <wincodec.h>
#include <windows.h>
#include <wrl/client.h>

#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>

namespace xm {

using Microsoft::WRL::ComPtr;

ImTextureData* loadImage(const std::string& path, const std::optional<std::string>& bytes, std::string& error)
{
    std::string data;
    if (bytes) {
        data = *bytes;
    } else {
        std::ifstream file(std::filesystem::path(std::u8string(path.begin(), path.end())), std::ios::binary);
        data.assign(std::istreambuf_iterator<char>(file), {});
    }
    if (data.empty()) {
        error = path + " not found";
        return nullptr;
    }
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED); // the thread may have COM already: fine
    ImTextureData* texture = nullptr;
    {
        ComPtr<IWICImagingFactory> factory;
        ComPtr<IWICStream> stream;
        ComPtr<IWICBitmapDecoder> decoder;
        ComPtr<IWICBitmapFrameDecode> frame;
        ComPtr<IWICFormatConverter> converter;
        UINT width = 0, height = 0;
        const char* failed = nullptr;
        const auto check = [&](HRESULT hr, const char* what) {
            if (FAILED(hr) && !failed)
                failed = what;
            return SUCCEEDED(hr);
        };
        if (check(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)), "WIC") &&
            check(factory->CreateStream(&stream), "WIC stream") &&
            check(stream->InitializeFromMemory(reinterpret_cast<BYTE*>(data.data()), static_cast<DWORD>(data.size())), "image bytes") &&
            check(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder), "not an image") &&
            check(decoder->GetFrame(0, &frame), "image frame") && check(factory->CreateFormatConverter(&converter), "image converter") &&
            check(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0,
                                        WICBitmapPaletteTypeCustom), "image to RGBA") &&
            check(converter->GetSize(&width, &height), "image size")) {
            if (width == 0 || height == 0 || width > 8192 || height > 8192) {
                error = std::format("{}: {}x{} pixels, 8192 at most", path, width, height);
            } else {
                texture = new ImTextureData();
                texture->Create(ImTextureFormat_RGBA32, static_cast<int>(width), static_cast<int>(height));
                texture->UseColors = true;
                if (check(converter->CopyPixels(nullptr, width * 4, width * height * 4, static_cast<BYTE*>(texture->GetPixels())), "image pixels")) {
                    ImGui::RegisterUserTexture(texture);
                } else {
                    delete texture;
                    texture = nullptr;
                }
            }
        }
        if (failed)
            error = std::format("{}: {}", path, failed);
    }
    if (SUCCEEDED(com))
        CoUninitialize();
    return texture;
}

} // namespace xm
