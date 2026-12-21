#pragma once

// A name in lower case (ASCII letters), to compare names an engine writes in any case. Header only.

#include <algorithm>
#include <cctype>
#include <string>

namespace xm::modules {

inline std::string lowered(std::string text)
{
    std::ranges::transform(text, text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

} // namespace xm::modules
