// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// Values and pieces read out of a game's files, never past their end.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>

namespace xm::bytes {

// The value of that type at `offset` in `data` (a string's or a span's bytes), little-endian; none past its end.
template <typename T, typename Data>
std::optional<T> at(const Data& data, std::uint64_t offset)
{
    static_assert(sizeof(*std::data(data)) == 1);
    T value{};
    if (offset > std::size(data) || std::size(data) - offset < sizeof(T))
        return std::nullopt;
    std::memcpy(&value, std::data(data) + offset, sizeof(T));
    return value;
}

// `size` bytes of a file from `offset`; "" when it does not hold them.
inline std::string ofFile(const std::filesystem::path& file, std::uint64_t offset, std::size_t size)
{
    std::ifstream in(file, std::ios::binary);
    std::string read(size, '\0');
    if (!in.seekg(static_cast<std::streamoff>(offset)) || !in.read(read.data(), static_cast<std::streamsize>(size)))
        return {};
    return read;
}

} // namespace xm::bytes
