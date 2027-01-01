// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// A hold pausewand line: the world seen from the character's eyes while the View row says so, the game itself staying in
// third person. The camera drawn alone is moved, once the game has settled it, and only while it is the one that follows
// the character: a scene and the free camera keep theirs. The head is not drawn meanwhile, and the body faces the look.

struct PwHost;

namespace firstperson {

// Adds the View row to the Pausewand page, with the line. Once.
void start(const PwHost* host);

// One pass of the worker's: the game's functions are left as they are until the player first asks for that view.
void pass();

// While the world is seen from the eyes, their place (three floats, the game's axes) written there; else nothing.
void placeInto(float* place);

} // namespace firstperson
