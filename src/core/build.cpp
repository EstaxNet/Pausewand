// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "core/build.hpp"

#include <cstdint>
#include <cstring>
#include <format>
#include <fstream>

namespace xm {

std::string exeBuild(const std::filesystem::path& exe)
{
    std::error_code error;
    const auto size = std::filesystem::file_size(exe, error);
    std::ifstream file(exe, std::ios::binary);
    char header[0x1000] = {};
    file.read(header, sizeof(header));
    if (error || file.gcount() < 0x40 || header[0] != 'M' || header[1] != 'Z')
        return {};
    // The DOS header gives where the PE header is: its signature, then IMAGE_FILE_HEADER, whose TimeDateStamp is 4 bytes in.
    std::uint32_t pe = 0, linked = 0;
    std::memcpy(&pe, header + 0x3C, 4);
    if (pe + 12 > static_cast<std::uint32_t>(file.gcount()) || std::memcmp(header + pe, "PE\0\0", 4) != 0)
        return {};
    std::memcpy(&linked, header + pe + 8, 4);
    return std::format("{:08X}-{}", linked, size);
}

} // namespace xm
