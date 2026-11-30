#pragma once

namespace xm {

// A short sine sound, faded in and out: `frequency` in Hz, `milliseconds`, `volume` 0 to 1, clamped to sensible
// ranges. Played through XAudio2, made the first time; nothing if the machine has no audio output. Any thread.
void playTone(float frequency, int milliseconds, float volume);

} // namespace xm
