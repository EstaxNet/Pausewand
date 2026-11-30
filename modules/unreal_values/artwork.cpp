// The game picture of the right panel: the manifest's texture, found among the loaded objects or loaded through the
// engine (KismetSystemLibrary.MakeSoftObjectPath, then LoadAsset_Blocking), kept from garbage collection, then followed
// down to its Direct3D texture, which the render thread creates a little after the load.

#include "artwork.hpp"

#include "unreal/calls.hpp"

#include <pausewand.h>
#include <windows.h>

#include <atomic>
#include <cstddef>
#include <cstring>
#include <format>
#include <string>
#include <thread>
#include <vector>

namespace artwork {
namespace {

const PwHost* g_host = nullptr;
xm::ManifestArtwork g_line;

// "/Game/UI/T_Loading.T_Loading": the texture is named after the dot, and its package is what comes before.
std::uintptr_t findLoaded(const xm::unreal::Reader& ue)
{
    const std::size_t dot = g_line.path.rfind('.');
    const std::string package = g_line.path.substr(0, dot);
    const std::string name = dot == std::string::npos ? g_line.path.substr(g_line.path.rfind('/') + 1) : g_line.path.substr(dot + 1);
    for (std::size_t i = 0, count = ue.objectCount(); i < count; ++i)
        if (const std::uintptr_t object = ue.object(i); object && ue.nameOf(object) == name && ue.nameOf(ue.outerOf(object)) == package &&
                                                        ue.isA(object, "Texture"))
            return object;
    return 0;
}

// The return value of a call made with `params`, `size` bytes, or empty if the call failed.
std::vector<std::uint8_t> returned(const xm::unreal::Reader& ue, std::uintptr_t function, const std::vector<std::uint8_t>& params)
{
    for (const auto& p : ue.fields(function))
        if (p.flags & xm::unreal::kReturnParm)
            return {params.begin() + p.offset, params.begin() + p.offset + p.size};
    return {};
}

std::uintptr_t load(const xm::unreal::Reader& ue)
{
    std::uintptr_t library = 0;
    for (std::size_t i = 0, count = ue.objectCount(); i < count && !library; ++i)
        if (const std::uintptr_t object = ue.object(i); object && ue.nameOf(object) == "Default__KismetSystemLibrary")
            library = object;
    const std::uintptr_t make = library ? ue.findFunction(ue.classOf(library), "MakeSoftObjectPath") : 0;
    const std::uintptr_t loadAsset = library ? ue.findFunction(ue.classOf(library), "LoadAsset_Blocking") : 0;
    if (!make || !loadAsset)
        return 0;
    const auto read = [](std::uintptr_t address, void* out, std::size_t size) { return g_host->read(address, out, size); };
    // An FString of our own: the call only reads it.
    const std::wstring wide(g_line.path.begin(), g_line.path.end());
    struct {
        const wchar_t* data;
        std::int32_t count, capacity;
    } text{wide.c_str(), static_cast<std::int32_t>(wide.size() + 1), static_cast<std::int32_t>(wide.size() + 1)};
    std::vector<std::uint8_t> params;
    if (!calls::fillParams(ue, read, make, {std::format("copy:{:X}", reinterpret_cast<std::uintptr_t>(&text))}, params).empty() ||
        !calls::call(library, make, params.data()).empty())
        return 0;
    const std::vector<std::uint8_t> path = returned(ue, make, params);
    // The soft reference: a weak pointer left empty, then the path at its end.
    std::int32_t softSize = 0;
    for (const auto& p : ue.fields(loadAsset))
        if (p.name == "Asset")
            softSize = p.size;
    if (path.empty() || softSize < static_cast<std::int32_t>(path.size()))
        return 0;
    std::vector<std::uint8_t> soft(static_cast<std::size_t>(softSize), 0);
    std::memcpy(soft.data() + soft.size() - path.size(), path.data(), path.size());
    if (!calls::fillParams(ue, read, loadAsset, {std::format("copy:{:X}", reinterpret_cast<std::uintptr_t>(soft.data()))}, params).empty() ||
        !calls::call(library, loadAsset, params.data()).empty())
        return 0;
    const std::vector<std::uint8_t> object = returned(ue, loadAsset, params);
    std::uintptr_t texture = 0;
    if (object.size() == 8)
        std::memcpy(&texture, object.data(), 8);
    return texture;
}

struct State {
    std::uintptr_t texture = 0;
    int tries = 0;
};
State g_state;                 // the holder's thread only
std::atomic<bool> g_done = false; // set by the holder's thread, read by the one asking it

void look(const xm::unreal::Reader& ue)
{
    State& s = g_state;
    if (!s.texture) {
        s.texture = findLoaded(ue);
        if (!s.texture)
            s.texture = load(ue);
        if (!s.texture) {
            g_host->log(g_host, ("artwork: cannot load " + g_line.path).c_str());
            g_done = true;
            return;
        }
        // EInternalObjectFlags::RootSet: never garbage collected (in one step, the collector changes the same flags).
        if (const std::uintptr_t item = ue.itemOf(s.texture))
            InterlockedOr(reinterpret_cast<volatile LONG*>(item + 8), 1 << 30);
    }
    std::uintptr_t native = s.texture;
    for (const std::int32_t offset : g_line.offsets)
        if (!native || !g_host->read(native + static_cast<std::uintptr_t>(offset), &native, 8))
            native = 0;
    if (native) {
        g_host->keep(reinterpret_cast<void*>(native));
        g_host->artwork(reinterpret_cast<void*>(native));
        g_host->log(g_host, ("artwork: " + g_line.path).c_str());
        g_done = true;
    } else if (++s.tries >= 30) {
        g_host->log(g_host, "artwork: loaded, but no Direct3D texture at the manifest's offsets");
        g_done = true;
    }
}

} // namespace

void start(const PwHost* host, xm::unreal::Holder& holder, const xm::ManifestArtwork& line)
{
    if (!PW_HAS(host, artwork))
        return;
    g_host = host;
    g_line = line;
    // Once a second until shown, through the holder (game functions need its thread and a character in the world).
    std::thread([&holder] {
        static std::atomic<bool> queued = false;
        while (!g_done) {
            if (!queued.exchange(true))
                holder.run([](const xm::unreal::Reader& ue, std::uintptr_t) {
                    look(ue);
                    queued = false;
                });
            Sleep(1000);
        }
    }).detach();
}

} // namespace artwork
