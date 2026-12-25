// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "core/utf16_text.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace xm {

std::wstring widened(std::string_view utf8)
{
    std::wstring out(utf8.size(), L'\0'); // never more units than UTF-8 bytes
    out.resize(static_cast<std::size_t>(
        MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), static_cast<int>(out.size()))));
    return out;
}

std::string narrowed(std::wstring_view utf16)
{
    std::string out(utf16.size() * 3, '\0'); // three bytes at most for a unit
    out.resize(static_cast<std::size_t>(WideCharToMultiByte(CP_UTF8, 0, utf16.data(), static_cast<int>(utf16.size()), out.data(),
                                                            static_cast<int>(out.size()), nullptr, nullptr)));
    return out;
}

std::string narrowed(std::u16string_view utf16)
{
    static_assert(sizeof(wchar_t) == sizeof(char16_t));
    return narrowed(std::wstring_view(reinterpret_cast<const wchar_t*>(utf16.data()), utf16.size()));
}

} // namespace xm
