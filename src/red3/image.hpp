// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

// REDengine 3: the game's executable as it is loaded, read in place: its sections, texts and virtual tables.
#pragma once

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace xm::red3 {

struct Image {
    const std::uint8_t* base = nullptr;
    std::size_t size = 0;
};

struct Span {
    const std::uint8_t* from;
    std::size_t size;
};

// The game's executable.
Image game();

// The image's sections with all of `flags` (IMAGE_SCN_MEM_READ, ..._EXECUTE): only those are read, never the gaps
// between them.
std::vector<Span> sections(const Image& image, DWORD flags);

// The first place of these bytes in the readable sections; null if none.
const std::uint8_t* findBytes(const Image& image, std::string_view bytes);

// The virtual table of a class, from its MSVC type name (".?AVCR4GameEngine@@"), or the one of a base of it named the same
// way, when it has several; null if not found.
void** vtableOf(const Image& image, std::string_view mangled, std::string_view base = {});
// That slot of a virtual table pointed to `ours`, for the game's life: what it held is kept by the caller first. False when
// the table cannot be written.
bool replaceSlot(void** table, int slot, const void* ours);

// Whether that address is in the executable's code.
bool inCode(const Image& image, const std::uint8_t* at);

// The first rip-relative reference to `target` in the code: where its rel32 sits, after a ModRM byte naming
// [rip+disp32] (mod 00, r/m 101), so that four bytes landing there by chance do not count. Null if none.
const std::uint8_t* firstReference(const Image& image, const std::uint8_t* target);

// A native script method's stub, found from its registration (its name, the stub's address loaded beside it); null if not.
const std::uint8_t* nativeStub(const Image& image, std::string_view name);

// The virtual function a native script method of the engine calls ("EnableFreeCamera", a CGame method), as its slot in
// the object's virtual table: its stub reads its parameters, then "call [rax+disp32]". Nothing when not found.
std::optional<int> nativeSlot(const Image& image, std::string_view name);

// The member a native getter of the engine reads from its object, a pointer or a bool ("GetFreeCameraPosition" reads
// CGame's free camera, "IsFreeCameraEnabled" its flag), as its offset in the object. Nothing when not found.
std::optional<std::uint32_t> nativeMember(const Image& image, std::string_view name);

// The same, one step further: a getter giving one of the game's systems ("GetCommonMapManager") reads an array of them
// in its object, then one of its items: their offsets, in the object and in the array. Nothing when not found.
struct SystemPlace {
    std::uint32_t array = 0, item = 0;
};
std::optional<SystemPlace> nativeSystem(const Image& image, std::string_view name);

// The set of names a native method looks its one name up in ("IsEntityMapPinKnown"): the offset of its root in the
// object ("mov rcx, [rdi+disp32]", after its parameter is read). Nothing when not found.
std::optional<std::uint32_t> nativeNameSet(const Image& image, std::string_view name);

// The 32-bit member a native getter returns ("GetPinCount" a count, "GetAreaName" a name's index), as its offset
// in the object ("mov eax, [rcx+disp32]"). Nothing when not found.
std::optional<std::uint32_t> nativeNumber(const Image& image, std::string_view name);

// The engine's function a native method hands its object and its one name to, by address ("mov rcx, rdi", then
// "call rel32", its parameter read before). Null when not found.
const std::uint8_t* nativeOfName(const Image& image, std::string_view name);

} // namespace xm::red3
