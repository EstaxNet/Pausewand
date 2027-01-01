// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// A function of the game's made ready on the holder's thread, then asked at each picture on the game's own.

#include "objects.hpp"
#include "unreal/calls.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace asked {

using Three = std::array<double, 3>;

// Its parameters, filled once, and where its answer goes in them (0 when it gives none).
struct Asked {
    std::uintptr_t object = 0, function = 0;
    std::vector<std::uint8_t> params;
    std::size_t out = 0;

    // Called now, on the game's thread; false when it could not be.
    bool call() { return calls::callHere(object, function, params.data()); }

    // What it answered.
    template <class T>
    T answer() const
    {
        T value{};
        if (out + sizeof value <= params.size())
            std::memcpy(&value, params.data() + out, sizeof value);
        return value;
    }
};

inline double numberIn(const std::uint8_t* at, bool doubles)
{
    if (double wide = 0; doubles)
        return std::memcpy(&wide, at, sizeof wide), wide;
    float narrow = 0;
    return std::memcpy(&narrow, at, sizeof narrow), narrow;
}

inline Three threeIn(const std::uint8_t* at, bool doubles)
{
    Three three{};
    for (std::size_t i = 0; i < three.size(); ++i)
        three[i] = numberIn(at + i * (doubles ? sizeof(double) : sizeof(float)), doubles);
    return three;
}

// Numbers one after the other, as the game keeps them.
inline void writeNumbers(std::uint8_t* at, std::span<const double> numbers, bool doubles)
{
    for (std::size_t i = 0; i < numbers.size(); ++i)
        if (const float narrow = static_cast<float>(numbers[i]); doubles)
            std::memcpy(at + i * sizeof(double), &numbers[i], sizeof(double));
        else
            std::memcpy(at + i * sizeof(float), &narrow, sizeof(float));
}

// A place it answers; none when it could not be called.
inline std::optional<Three> placeFrom(Asked& asked, bool doubles)
{
    return asked.call() ? std::optional(threeIn(asked.params.data() + asked.out, doubles)) : std::nullopt;
}

// Where that parameter of a function lies, and its size; none without it.
inline std::optional<xm::unreal::Field> parameterOf(const xm::unreal::Reader& ue, std::uintptr_t function, const std::string& name)
{
    const auto fields = ue.fields(function);
    const auto found = std::ranges::find(fields, name, &xm::unreal::Field::name);
    return found == fields.end() ? std::nullopt : std::optional(*found);
}

// The function of that name made ready with those arguments; none when the object has not got it, or they do not fit.
inline std::optional<Asked> ready(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t object, const std::string& name,
                                  const std::vector<std::string>& args)
{
    Asked made{.object = object, .function = object ? calls::findFunction(ue, ue.classOf(object), name) : 0};
    if (!made.function || !calls::fillParams(ue, objects::gameRead(&host), made.function, args, made.params).empty())
        return std::nullopt;
    if (const auto out = parameterOf(ue, made.function, "ReturnValue")) {
        if (static_cast<std::size_t>(out->offset + out->size) > made.params.size())
            return std::nullopt;
        made.out = static_cast<std::size_t>(out->offset);
    }
    return made;
}

// The function of that name called with those arguments, waited for: its answer's bytes, empty without one; none, `why` said,
// when it was not. Any thread but the game's.
inline std::optional<std::vector<std::uint8_t>> callNow(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t object,
                                                        const std::string& name, const std::vector<std::string>& args, std::string& why)
{
    const std::uintptr_t function = calls::findFunction(ue, ue.classOf(object), name);
    std::vector<std::uint8_t> params;
    const std::string failed = function ? objects::callFilled(ue, host, object, function, args, params) : "no such function";
    if (!failed.empty())
        return why = std::format("{} on {}: {}", name, ue.nameOf(object), failed), std::nullopt;
    return objects::returned(ue, function, params);
}

// The object that function gives back; 0 when it gives none, or, `why` said, when it was not called.
inline std::uintptr_t objectNow(const xm::unreal::Reader& ue, const PwHost& host, std::uintptr_t object, const std::string& name,
                                const std::vector<std::string>& args, std::string& why)
{
    std::uintptr_t given = 0;
    if (const auto bytes = callNow(ue, host, object, name, args, why); bytes && bytes->size() == sizeof given)
        std::memcpy(&given, bytes->data(), sizeof given);
    return given;
}

} // namespace asked
