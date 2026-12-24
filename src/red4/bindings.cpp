// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "red4/bindings.hpp"

#include "red3/bindings.hpp" // the engine's key names, the same in REDengine 3 and 4

#include <algorithm>
#include <string>
#include <utility>

namespace xm::red4 {
namespace {

// The locomotion group's options read, each into its list of keys.
constexpr std::pair<std::string_view, std::vector<int> Bindings::*> kOptions[] = {
    {"forward", &Bindings::forward},  {"back", &Bindings::back},       {"left", &Bindings::left},
    {"right", &Bindings::right},      {"jump", &Bindings::up},         {"crouchHold", &Bindings::down},
    {"crouchToggle", &Bindings::down}, {"sprintHold", &Bindings::fast}, {"sprintToggle", &Bindings::fast}};

// A JSON key as it opens its field, with its colon: "name" is also a value there ("type": "name").
std::string keyOf(std::string_view key)
{
    return "\"" + std::string(key) + "\":";
}

// The text of a JSON string field ("key": "text") from `from` on, before `end`; "" when none.
std::string_view field(std::string_view json, std::string_view key, std::size_t from, std::size_t end)
{
    const std::string opening = keyOf(key);
    const std::size_t at = json.find(opening, from);
    if (at == std::string_view::npos || at >= end)
        return {};
    const std::size_t open = json.find('"', at + opening.size());
    const std::size_t close = open == std::string_view::npos ? open : json.find('"', open + 1);
    if (open == std::string_view::npos || close == std::string_view::npos || close >= end)
        return {};
    return json.substr(open + 1, close - open - 1);
}

// An option's key name in the group between `from` and `end` ("IK_E"): its value, else its default; "" when absent.
// The options taken one by one, each from its name to the next one's.
std::string_view optionKey(std::string_view json, std::string_view option, std::size_t from, std::size_t end)
{
    const std::string name = keyOf("name");
    for (std::size_t at = json.find(name, from); at < end;) {
        const std::size_t next = std::min(json.find(name, at + 1), end);
        if (field(json, "name", at, next) == option) {
            const std::string_view value = field(json, "value", at, next);
            return value.empty() ? field(json, "default_value", at, next) : value;
        }
        at = next;
    }
    return {};
}

} // namespace

Bindings parseBindings(std::string_view json)
{
    Bindings bindings;
    const std::size_t group = json.find("\"/key_bindings/SettingsLocomotion\"");
    if (group == std::string_view::npos)
        return bindings;
    const std::size_t end = std::min(json.find(keyOf("group_name"), group + 1), json.size()); // the next group's
    for (const auto& [option, keys] : kOptions)
        if (const int code = xm::red3::virtualKey(optionKey(json, option, group, end)))
            (bindings.*keys).push_back(code);
    return bindings;
}

} // namespace xm::red4
