// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "red4/native.hpp"

#include "core/executable.hpp"
#include "core/read_number.hpp"
#include "red4/layout.hpp"

#include <format>
#include <string_view>

namespace xm::red4 {

std::uintptr_t entryAddress(const std::string& text, const std::string& key)
{
    const std::size_t at = text.find(key);
    const std::size_t end = at == std::string::npos ? at : text.find('}', at);
    const std::size_t offsetAt = at == std::string::npos ? at : text.find("\"offset\": \"", at);
    if (offsetAt == std::string::npos || offsetAt > end)
        return 0;
    // "0001:00A3F1C0": its section, then its offset in it. Written otherwise (a game's update), no address.
    unsigned section = 0;
    std::uintptr_t offset = 0;
    const std::string_view place = std::string_view(text).substr(offsetAt + 11);
    if (place.size() < 13 || !readNumber(place.substr(0, 4), section, 16) || !readNumber(place.substr(5, 8), offset, 16))
        return 0;
    const std::uintptr_t base = executable::base();
    const auto sections = executable::sections(base);
    return section >= 1 && section <= sections.size() ? base + sections[section - 1].VirtualAddress + offset : 0;
}

std::string idKey(std::uint32_t id)
{
    return std::format("\"hash\": \"{}\"", id);
}

std::string symbolKey(const std::string& symbol)
{
    return std::format("\"symbol\": \"{}\"", symbol);
}

namespace {

bool readWord(std::uintptr_t at, std::uint64_t& value)
{
    __try {
        value = *reinterpret_cast<const std::uint64_t*>(at);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

} // namespace

std::uint64_t word(std::uintptr_t at)
{
    std::uint64_t value = 0;
    return at && readWord(at, value) ? value : 0;
}

std::uint32_t half(std::uintptr_t at)
{
    return static_cast<std::uint32_t>(word(at));
}

std::uintptr_t callPointer(std::uintptr_t function)
{
    __try {
        return reinterpret_cast<std::uintptr_t (*)()>(function)();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

std::uintptr_t callVirtual(std::uintptr_t object, std::size_t slot, std::uint64_t argument)
{
    __try {
        const auto* table = *reinterpret_cast<std::uintptr_t* const*>(object);
        return reinterpret_cast<std::uintptr_t (*)(std::uintptr_t, std::uint64_t)>(table[slot / 8])(object, argument);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

std::uintptr_t gameInstance(std::uintptr_t engineAt)
{
    const std::uintptr_t engine = word(engineAt);
    const std::uintptr_t framework = engine ? word(engine + kEngineFramework) : 0;
    return framework ? word(framework + kFrameworkInstance) : 0;
}

bool makeString(std::uintptr_t constructor, void* string, const char* text)
{
    __try {
        reinterpret_cast<void* (*)(void*, const char*)>(constructor)(string, text);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool execute(std::uintptr_t executeNative, std::uintptr_t executeScripted, std::uintptr_t function, Stack* stack, bool& ok)
{
    __try {
        const bool native = *reinterpret_cast<const std::uint32_t*>(function + kFuncFlags) & kFlagNative;
        ok = native ? reinterpret_cast<bool (*)(std::uintptr_t, Stack*)>(executeNative)(function, stack)
                    : reinterpret_cast<bool (*)(std::uintptr_t, Stack*, void*)>(executeScripted)(function, stack, nullptr);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

} // namespace xm::red4
