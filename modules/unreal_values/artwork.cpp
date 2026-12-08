// The game picture of the right panel: the manifest's texture, found among the loaded objects or loaded through the
// engine (objects::loadAsset), kept from garbage collection, then followed down to
// its Direct3D texture, which the render thread creates a little after the load.

#include "artwork.hpp"

#include "objects.hpp"
#include "unreal/calls.hpp"

#include <pausewand.h>
#include <windows.h>

#include <atomic>
#include <cstddef>
#include <string>
#include <thread>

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
        if (!s.texture && !calls::worldSettled(ue))
            return; // loadAsset would refuse it (a travel maybe under way): tried again in a second
        if (!s.texture)
            s.texture = objects::loadAsset(ue, *g_host, g_line.path, false);
        if (!s.texture) {
            g_host->log(g_host, ("artwork: cannot load " + g_line.path).c_str());
            g_done = true;
            return;
        }
        calls::keep(ue, s.texture);
    }
    if (const std::uintptr_t native = objects::nativeOf(*g_host, s.texture, g_line.offsets)) {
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
