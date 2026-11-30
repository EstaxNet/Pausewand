#include "objects.hpp"

#include <pausewand.h>
#include <windows.h>

#include <algorithm>
#include <string>
#include <unordered_map>

namespace objects {

std::int32_t indexOf(const PwHost& host, std::uintptr_t object)
{
    std::int32_t index = -1;
    host.read(object + xm::unreal::kInternalIndex, &index, sizeof(index));
    return index;
}

bool alive(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t object, std::int32_t index)
{
    return ue.itemOf(object) && indexOf(host, object) == index;
}

bool settled(const PwHost& host, std::uintptr_t pawn)
{
    constexpr unsigned long long kSettleMs = 10000;
    static std::uintptr_t last = 0;
    static std::int32_t lastIndex = -1; // a save loaded may make the new character at the old one's address
    static unsigned long long since = 0;
    if (const std::int32_t index = indexOf(host, pawn); pawn != last || index != lastIndex) {
        last = pawn;
        lastIndex = index;
        since = GetTickCount64();
    }
    return GetTickCount64() - since > kSettleMs;
}

std::uintptr_t classNamed(const xm::unreal::Reader& ue, const PwHost& host, const std::string& name)
{
    struct Found {
        std::uintptr_t structure = 0;
        std::int32_t index = -1;
    };
    thread_local std::unordered_map<std::string, Found> known;
    Found& found = known[name];
    if (found.structure && alive(ue, host, found.structure, found.index))
        return found.structure;
    found.structure = ue.findClass(name);
    found.index = found.structure ? indexOf(host, found.structure) : -1;
    return found.structure;
}

std::optional<xm::unreal::Field> fieldOf(const xm::unreal::Reader& ue, std::uintptr_t structure, std::string_view name)
{
    // shortcut: a structure freed and another made at its address would get its fields; classes stay while a game runs.
    thread_local std::unordered_map<std::uintptr_t, std::unordered_map<std::string, std::optional<xm::unreal::Field>>> known;
    auto& ofStructure = known[structure];
    if (const auto found = ofStructure.find(std::string(name)); found != ofStructure.end())
        return found->second;
    std::optional<xm::unreal::Field> result;
    std::uintptr_t c = structure;
    for (int depth = 0; c && !result && depth < xm::unreal::kMaxClassDepth; ++depth, c = ue.superOf(c)) // a damaged chain ends
        for (const auto& field : ue.fields(c))
            if (field.name == name) {
                result = field;
                break;
            }
    return ofStructure[std::string(name)] = result;
}

std::uintptr_t fieldAddress(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t object, std::string_view path)
{
    const auto at = fieldAt(ue, host, object, path);
    return at ? at->address : 0;
}

std::optional<FieldAt> fieldAt(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t object, std::string_view path)
{
    std::uintptr_t structure = object ? ue.classOf(object) : 0; // where the next name is looked for
    for (std::size_t start = 0; object && structure;) {
        const std::size_t end = std::min(path.find_first_of("/.", start), path.size());
        const auto field = fieldOf(ue, structure, path.substr(start, end - start));
        if (!field)
            return std::nullopt;
        const std::uintptr_t at = object + static_cast<std::uintptr_t>(field->offset);
        if (end == path.size())
            return FieldAt{at, *field};
        if (path[end] == '.') { // into the structure the field holds, in place
            object = at;
            structure = field->structure;
        } else {
            object = 0;
            host.read(at, &object, 8);
            structure = object ? ue.classOf(object) : 0;
        }
        start = end + 1;
    }
    return std::nullopt;
}

std::uintptr_t follow(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t object, std::string_view path)
{
    const std::uintptr_t at = path.empty() ? 0 : fieldAddress(ue, host, object, path);
    std::uintptr_t next = 0;
    return path.empty() ? object : at && host.read(at, &next, 8) ? next : 0;
}

std::uintptr_t follow(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t object, std::span<const std::string> path)
{
    for (const std::string& name : path) {
        const auto field = object ? fieldOf(ue, ue.classOf(object), name) : std::nullopt;
        std::uintptr_t next = 0;
        if (!field || !host.read(object + static_cast<std::uintptr_t>(field->offset), &next, 8))
            return 0;
        object = next;
    }
    return object;
}

std::optional<std::array<double, 3>> placeOf(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t actor)
{
    const std::uintptr_t root = follow(ue, host, actor, std::string_view("RootComponent"));
    const auto location = root ? fieldOf(ue, ue.classOf(root), "RelativeLocation") : std::nullopt;
    if (!location)
        return std::nullopt;
    std::array<double, 3> at{};
    const std::uintptr_t address = root + static_cast<std::uintptr_t>(location->offset);
    if (location->size == 24)
        return host.read(address, at.data(), 24) ? std::optional(at) : std::nullopt;
    float f[3] = {};
    if (!host.read(address, f, 12))
        return std::nullopt;
    return std::array<double, 3>{f[0], f[1], f[2]};
}

} // namespace objects
