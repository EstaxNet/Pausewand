// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "red3/bindings.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <utility>

namespace xm::red3 {
namespace {

// The engine's names of the keyboard's other keys (letters, digits and F1 to F12 are read from the name itself).
constexpr std::array<std::pair<std::string_view, int>, 26> kNamedKeys{{
    {"LShift", VK_LSHIFT},   {"RShift", VK_RSHIFT},     {"Shift", VK_SHIFT},     {"LControl", VK_LCONTROL},
    {"RControl", VK_RCONTROL}, {"Ctrl", VK_CONTROL},    {"Alt", VK_MENU},        {"Space", VK_SPACE},
    {"Tab", VK_TAB},         {"Enter", VK_RETURN},      {"Escape", VK_ESCAPE},   {"Backspace", VK_BACK},
    {"Home", VK_HOME},       {"End", VK_END},           {"PageUp", VK_PRIOR},    {"PageDown", VK_NEXT},
    {"Insert", VK_INSERT},   {"Delete", VK_DELETE},     {"Up", VK_UP},           {"Down", VK_DOWN},
    {"Left", VK_LEFT},       {"Right", VK_RIGHT},       {"CapsLock", VK_CAPITAL}, {"Tilde", VK_OEM_3},
    {"Comma", VK_OEM_COMMA}, {"Period", VK_OEM_PERIOD},
}};

constexpr std::string_view kWalkingSection = "[Exploration]";

void add(std::vector<int>& keys, int key)
{
    if (key && std::ranges::find(keys, key) == keys.end())
        keys.push_back(key);
}

// Whether a binding ("(Action=Jump)", "(Action=Jump,State=...)") is that action's, not one whose name starts alike.
bool isAction(std::string_view binding, std::string_view action)
{
    const std::string_view prefix = "(Action=";
    if (!binding.starts_with(prefix))
        return false;
    binding.remove_prefix(prefix.size());
    return binding.starts_with(action) && binding.size() > action.size() && (binding[action.size()] == ')' || binding[action.size()] == ',');
}

} // namespace

int virtualKey(std::string_view name)
{
    if (!name.starts_with("IK_"))
        return 0;
    name.remove_prefix(3);
    if (name.size() == 1 && ((name[0] >= 'A' && name[0] <= 'Z') || (name[0] >= '0' && name[0] <= '9')))
        return name[0];
    if (name.starts_with("NumPad") && name.size() == 7 && name[6] >= '0' && name[6] <= '9')
        return VK_NUMPAD0 + (name[6] - '0');
    if (name.size() >= 2 && name.size() <= 3 && name[0] == 'F') {
        int number = 0;
        for (const char c : name.substr(1))
            number = c >= '0' && c <= '9' ? number * 10 + (c - '0') : 100;
        if (number >= 1 && number <= 12)
            return VK_F1 + number - 1;
    }
    for (const auto& [known, key] : kNamedKeys)
        if (name == known)
            return key;
    return 0;
}

Bindings parseBindings(std::string_view text)
{
    Bindings found;
    bool walking = false; // in the on-foot section: the horse's, the boat's, the menus' keys are not the walking ones
    while (!text.empty()) {
        const std::size_t end = text.find('\n');
        std::string_view line = text.substr(0, end);
        text = end == std::string_view::npos ? std::string_view() : text.substr(end + 1);
        if (!line.empty() && line.back() == '\r')
            line.remove_suffix(1);
        if (line.starts_with('[')) {
            walking = line == kWalkingSection;
            continue;
        }
        if (!walking)
            continue;
        const std::size_t equals = line.find("=(");
        if (equals == std::string_view::npos)
            continue;
        const int key = virtualKey(line.substr(0, equals));
        const std::string_view binding = line.substr(equals + 1);
        const bool positive = binding.find("Value=1") != std::string_view::npos;
        const bool negative = binding.find("Value=-1") != std::string_view::npos;
        if (isAction(binding, "GI_AxisLeftY") && (positive || negative))
            add(positive ? found.forward : found.back, key);
        else if (isAction(binding, "GI_AxisLeftX") && (positive || negative))
            add(positive ? found.right : found.left, key);
        else if (isAction(binding, "Jump"))
            add(found.up, key);
        else if (isAction(binding, "Sprint"))
            add(found.fast, key);
    }
    return found;
}

} // namespace xm::red3
