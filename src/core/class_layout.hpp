// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// What the compiler (MSVC, 64 bits) writes beside a class's virtual functions: which object a pointer to one of its bases
// belongs to, and where another base of it lies. For engines whose functions take one base or another of the same object.
// Header only; plain reads: the object must be alive.

#include <cstdint>
#include <string_view>

namespace xm::class_layout {

// The compiler's records; every address in them counts from the module's base.
struct Locator { // one before a vtable's first function
    std::uint32_t signature, offset, constructorOffset, type, hierarchy, self;
};
struct Hierarchy {
    std::uint32_t signature, attributes, count, bases;
};
struct Base {
    std::uint32_t type, contained;
    std::int32_t at, virtualTable, virtualAt; // virtualTable -1: a plain base, `at` bytes into the object
};
inline constexpr std::uint32_t kSignature64 = 1;
inline constexpr std::uintptr_t kTypeName = 16; // in a type's record: its decorated name (".?AVThing@@")
inline constexpr std::int32_t kPlainBase = -1;

inline const Locator* locatorOf(std::uintptr_t part)
{
    const auto* table = *reinterpret_cast<const std::uintptr_t* const*>(part);
    const auto* locator = reinterpret_cast<const Locator*>(table[-1]);
    return locator->signature == kSignature64 ? locator : nullptr;
}

// A record's name of a type as the code writes it ("CThing"); "" for a template or a type within another.
inline std::string_view typeName(std::string_view decorated)
{
    const bool plain = decorated.starts_with(".?AV") && decorated.ends_with("@@");
    return plain ? decorated.substr(4, decorated.size() - 6) : std::string_view();
}

// The class of the object `part` is a base of, as typeName says it.
inline std::string_view classOf(std::uintptr_t part)
{
    const Locator* locator = part ? locatorOf(part) : nullptr;
    if (!locator)
        return "";
    return typeName(reinterpret_cast<const char*>(reinterpret_cast<std::uintptr_t>(locator) - locator->self + locator->type + kTypeName));
}

// Whether `part` is where its object starts, rather than another of its bases, further in it.
inline bool startsObject(std::uintptr_t part)
{
    const Locator* locator = part ? locatorOf(part) : nullptr;
    return locator && locator->offset == 0;
}

// The base named so ("CThing": a class, no template) of the object `part` is a base of; 0 when it has none so, or a
// virtual one.
inline std::uintptr_t baseOf(std::uintptr_t part, std::string_view name)
{
    const Locator* locator = part ? locatorOf(part) : nullptr;
    if (!locator)
        return 0;
    const std::uintptr_t object = part - locator->offset;
    const std::uintptr_t image = reinterpret_cast<std::uintptr_t>(locator) - locator->self;
    const auto* hierarchy = reinterpret_cast<const Hierarchy*>(image + locator->hierarchy);
    const auto* bases = reinterpret_cast<const std::uint32_t*>(image + hierarchy->bases);
    for (std::uint32_t i = 0; i < hierarchy->count; ++i) {
        const auto* base = reinterpret_cast<const Base*>(image + bases[i]);
        if (typeName(reinterpret_cast<const char*>(image + base->type + kTypeName)) == name)
            return base->virtualTable == kPlainBase ? object + static_cast<std::uintptr_t>(static_cast<std::intptr_t>(base->at)) : 0;
    }
    return 0;
}

} // namespace xm::class_layout
