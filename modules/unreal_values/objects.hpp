#pragma once

// What the module's parts read the same way on any object: its index in the object table, a field by name, a path of
// fields, an actor's place.

#include "core/unreal.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

struct PwHost;

namespace objects {

// UObjectBase::InternalIndex, after the vtable and the object flags: an object freed and another made at its address
// has another. -1 if unreadable.
std::int32_t indexOf(const PwHost& host, std::uintptr_t object);

// Whether `object`, kept with its `index`, is still the same object: in the object table, at the same index.
bool alive(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t object, std::int32_t index);

// Whether `pawn` has been the character for 10 s. A character just made (a save loaded) has parts still being set up
// (its AI, the subsystems), and a game function called into one not ready yet crashed the game: what calls the game by
// itself (the overlay, show lines, unavailable lines) waits. Holder thread only.
bool settled(const PwHost& host, std::uintptr_t pawn);

// A class by name (Reader::findClass, a walk of the object table), kept per name and thread while it lives. 0 if none.
std::uintptr_t classNamed(const xm::unreal::Reader& ue, const PwHost& host, const std::string& name);

// A field by name, in the structure or its parents; kept per structure and name, per thread (reading a class's fields
// is many reads).
std::optional<xm::unreal::Field> fieldOf(const xm::unreal::Reader& ue, std::uintptr_t structure, std::string_view name);

// Where a path of fields ("Interaction/State", "Config.Item") ends from `object`: the address of the last field; a
// field before a '/' holds an object, before a '.' a structure the next is in. 0 if a step is missing.
std::uintptr_t fieldAddress(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t object, std::string_view path);
// The same, with the last field itself (its type, its size); none if a step is missing.
struct FieldAt {
    std::uintptr_t address;
    xm::unreal::Field field;
};
std::optional<FieldAt> fieldAt(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t object, std::string_view path);

// The object a path of object fields ("AgentComponent/Agent", or its names one by one) leads to; 0 if a step is missing.
std::uintptr_t follow(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t object, std::string_view path);
std::uintptr_t follow(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t object, std::span<const std::string> path);

// An actor's place: its RootComponent's RelativeLocation, doubles (UE5) or floats (UE4).
std::optional<std::array<double, 3>> placeOf(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t actor);

} // namespace objects
