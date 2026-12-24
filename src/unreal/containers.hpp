// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// An Unreal game's own files, read from its containers without the engine: a .pak's file by its path (index version 11,
// Unreal 4.25 to 5), an IoStore container's chunk by its id. Only read, never written, and only what is not encrypted.
// Their blocks are often packed with Oodle, which every such game carries in its executable: its own function is found
// there and called.

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace xm::unreal::containers {

using Bytes = std::vector<std::uint8_t>;
// An Oodle block unpacked into exactly `out`; false when it cannot be.
using Oodle = std::function<bool(std::span<const std::uint8_t> packed, std::span<std::uint8_t> out)>;

constexpr std::size_t kChunkId = 12; // bytes of an IoStore chunk's id
using ChunkId = std::array<std::uint8_t, kChunkId>;

// 24 hex digits; none for another text.
std::optional<ChunkId> chunkId(std::string_view hex);

// The folder of the running game's containers: Content/Paks beside its Binaries folder; empty when there is none.
std::filesystem::path folder();

// The file at `path` (from the project's parent folder: "MyGame/Content/Data/Game.db"), in the first .pak of `folder`
// that has it, the newest patch's ("..._1_P.pak") before the others; none when no pak has it or it cannot be unpacked.
std::optional<Bytes> file(const std::filesystem::path& folder, std::string_view path, const Oodle& oodle);

// The chunk of that id, in the first IoStore container (.utoc, its .ucas) of `folder` that has it.
std::optional<Bytes> chunk(const std::filesystem::path& folder, const ChunkId& id, const Oodle& oodle);

// The game's own OodleLZ_Decompress, found in the running executable by the error text only it says; an empty function
// when there is none. Walks the executable's code once (a tenth of a second).
Oodle gameOodle();

} // namespace xm::unreal::containers
