// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

// An image file (a theme's picture) decoded by Windows Imaging Component into an ImGui texture.

#include "view/menu_view.hpp"

#include <imgui.h>
#include <imgui_internal.h> // RegisterUserTexture

#include <wincodec.h>
#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <unordered_set>
#include <memory>
#include <vector>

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

namespace {

struct ModulePicture {
    std::vector<unsigned char> rgba; // kept: a texture let go is made again from it
    int width = 0, height = 0;
    ImTextureData* texture = nullptr;
    bool leaving = false; // its texture is being destroyed by the backend
    int drawn = 0;        // the last frame it was asked for
};
std::map<std::string, std::unique_ptr<ModulePicture>> g_modulePictures; // kept until their module forgets them: tiles point to them
std::vector<std::unique_ptr<ModulePicture>> g_forgotten;                 // forgotten, their texture still leaving
std::unordered_set<const void*> g_modulePictureSet;                      // the same, to know a tile's image is one
std::vector<ModulePicture*> g_withTexture;                               // those whose texture is alive or leaving
// Each texture takes one of the D3D12 heap's 4,096 descriptors, shared with ImGui's fonts and the game's pictures: a
// catalog of thousands scrolled through keeps the pictures seen last, the others are let go and made again if seen.
constexpr std::size_t kLiveTextures = 1024;
int g_swept = -1; // the frame the leaving textures were last looked at
bool (*g_textureRoom)() = nullptr;

// Textures the backend has destroyed: forgotten by ImGui, then freed. Once a frame.
void sweep(int frame)
{
    if (g_swept == frame)
        return;
    g_swept = frame;
    std::erase_if(g_withTexture, [](ModulePicture* picture) {
        if (!picture->leaving || picture->texture->Status != ImTextureStatus_Destroyed)
            return false;
        ImGui::UnregisterUserTexture(picture->texture);
        delete picture->texture;
        picture->texture = nullptr;
        picture->leaving = false;
        return true;
    });
    std::erase_if(g_forgotten, [](const std::unique_ptr<ModulePicture>& picture) { return !picture->texture; });
}

} // namespace

const void* modulePicture(const std::string& key, const void* rgba, int width, int height)
{
    if (const auto found = g_modulePictures.find(key); found != g_modulePictures.end())
        return found->second.get();
    if (!rgba || width <= 0 || height <= 0 || width > 1024 || height > 1024)
        return nullptr;
    auto picture = std::make_unique<ModulePicture>();
    const auto* bytes = static_cast<const unsigned char*>(rgba);
    picture->rgba.assign(bytes, bytes + static_cast<std::size_t>(width) * height * 4);
    picture->width = width;
    picture->height = height;
    g_modulePictureSet.insert(picture.get());
    return g_modulePictures.emplace(key, std::move(picture)).first->second.get();
}

void forgetModulePicture(const std::string& key)
{
    const auto found = g_modulePictures.find(key);
    if (found == g_modulePictures.end())
        return;
    std::unique_ptr<ModulePicture> picture = std::move(found->second);
    g_modulePictures.erase(found);
    g_modulePictureSet.erase(picture.get());
    picture->rgba = {};
    if (picture->texture && picture->texture->Status == ImTextureStatus_WantCreate && !picture->leaving &&
        picture->drawn < ImGui::GetFrameCount()) {
        // Never uploaded nor in this frame's drawing: nothing of the backend's to wait for.
        ImGui::UnregisterUserTexture(picture->texture);
        delete picture->texture;
        picture->texture = nullptr;
        std::erase(g_withTexture, picture.get());
    }
    if (!picture->texture)
        return; // nothing drawn from it: freed now
    if (!picture->leaving) { // drawn this frame perhaps: the backend destroys it at the next
        picture->texture->WantDestroyNextFrame = true;
        picture->leaving = true;
    }
    g_forgotten.push_back(std::move(picture));
}

void setTextureRoom(bool (*room)())
{
    g_textureRoom = room;
}

bool isModulePicture(const void* image)
{
    return g_modulePictureSet.contains(image);
}

// The texture of a module's picture, made from its pixels when first drawn; null if `image` is not one, or while its
// texture is being let go.
ImTextureData* modulePictureTexture(const void* image)
{
    if (!g_modulePictureSet.contains(image))
        return nullptr;
    const int frame = ImGui::GetFrameCount();
    sweep(frame);
    auto* picture = const_cast<ModulePicture*>(static_cast<const ModulePicture*>(image));
    picture->drawn = frame;
    if (picture->leaving)
        return nullptr;
    if (!picture->texture) {
        if (std::ranges::count(g_withTexture, false, &ModulePicture::leaving) >= static_cast<std::ptrdiff_t>(kLiveTextures)) {
            // The one seen longest ago goes, unless every one is on screen now.
            ModulePicture* oldest = nullptr;
            for (ModulePicture* other : g_withTexture)
                if (!other->leaving && other->drawn < frame && (!oldest || other->drawn < oldest->drawn))
                    oldest = other;
            if (!oldest)
                return nullptr;
            oldest->texture->WantDestroyNextFrame = true;
            oldest->leaving = true;
        }
        if (g_textureRoom && !g_textureRoom()) // the descriptors are taken (game pictures too): none for now
            return nullptr;
        picture->texture = new ImTextureData();
        picture->texture->Create(ImTextureFormat_RGBA32, picture->width, picture->height);
        std::memcpy(picture->texture->GetPixels(), picture->rgba.data(), picture->rgba.size());
        picture->texture->UseColors = true;
        ImGui::RegisterUserTexture(picture->texture);
        g_withTexture.push_back(picture);
    }
    return picture->texture;
}

} // namespace xm
