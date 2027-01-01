// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "red3/player_camera.hpp"

#include "red3/image.hpp"

namespace xm::red3 {
namespace {

using Answer = bool (*)(void* camera, PlayerCamera* answer);
constexpr int kAnswerSlot = 2; // ICamera's

Answer g_answer = nullptr;                // the game's own, set before the table points here
void (*g_moved)(PlayerCamera&) = nullptr; // as above

bool answer(void* camera, PlayerCamera* given)
{
    const bool seen = g_answer(camera, given);
    if (seen)
        g_moved(*given);
    return seen;
}

} // namespace

std::string followPlayerCamera(void (*moved)(PlayerCamera&))
{
    void** const table = vtableOf(game(), ".?AVCCustomCamera@@", ".?AVICamera@@");
    if (!table || !inCode(game(), static_cast<const std::uint8_t*>(table[kAnswerSlot])))
        return "the player's camera was not found in the game's code";
    g_moved = moved;
    g_answer = reinterpret_cast<Answer>(table[kAnswerSlot]);
    return replaceSlot(table, kAnswerSlot, reinterpret_cast<const void*>(&answer)) ? "" : "the player's camera's virtual table cannot be written";
}

} // namespace xm::red3
