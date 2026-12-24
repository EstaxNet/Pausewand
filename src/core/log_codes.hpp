// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// A player's log, told without what a sealed manifest keeps: a game's own names (classes, fields, functions) are written
// as short codes and its addresses left out, the sentence around them kept. Whoever holds the pack keys reads the codes
// back; to anyone else they say only that two lines speak of the same thing.

#include <functional>
#include <string>
#include <string_view>

namespace xm {

// `text` with each technical name replaced by `code(name)` and each address by "0x?". A name is technical when it has an
// underscore, a capital after its first letter beside small ones, or digits and letters mixed over 8 characters or more.
// An object's own number is left after its name's code ("Foe_C_2147435026": the code of "Foe_C", then the number).
// Kept: plain words, the engines' names, the files of Pausewand ("Game.pwpack"), an executable's build
// ("1A2B3C4D-123456789") and Windows' error codes (0xC0000005).
std::string coded(std::string_view text, const std::function<std::string(std::string_view)>& code);

} // namespace xm
