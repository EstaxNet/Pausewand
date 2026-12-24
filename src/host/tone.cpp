// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

// Tones for the modules (a detector's beep): XAudio2, the audio engine every Windows 10 has, with a voice per tone
// playing a buffer made here. Voices done are freed at the next tone.

#include "tone.hpp"

#include "log.hpp"

#include <windows.h>
#include <xaudio2.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <mutex>
#include <vector>

namespace xm {
namespace {

constexpr int kRate = 44100;

struct Playing {
    IXAudio2SourceVoice* voice;
    std::unique_ptr<std::vector<short>> samples; // alive while the voice reads them
};

std::mutex g_lock;
IXAudio2* g_audio = nullptr;
IXAudio2MasteringVoice* g_master = nullptr;
bool g_failed = false;
std::vector<Playing> g_playing;

bool ready()
{
    if (g_audio || g_failed)
        return g_audio != nullptr;
    // XAudio2 needs COM: the process's multithreaded apartment kept alive, without setting this thread's (a game's
    // thread may call; one it later makes single-threaded would fail with RPC_E_CHANGED_MODE).
    CO_MTA_USAGE_COOKIE cookie = nullptr;
    CoIncrementMTAUsage(&cookie); // never released: the audio lives as long as the process
    if (FAILED(XAudio2Create(&g_audio, 0, XAUDIO2_DEFAULT_PROCESSOR)) || FAILED(g_audio->CreateMasteringVoice(&g_master))) {
        log("tone: no audio output");
        if (g_audio)
            g_audio->Release();
        g_audio = nullptr;
        g_failed = true;
    }
    return g_audio != nullptr;
}

} // namespace

void playTone(float frequency, int milliseconds, float volume)
{
    const std::lock_guard lock(g_lock);
    if (!ready())
        return;
    std::erase_if(g_playing, [](const Playing& playing) {
        XAUDIO2_VOICE_STATE state{};
        playing.voice->GetState(&state, XAUDIO2_VOICE_NOSAMPLESPLAYED);
        if (state.BuffersQueued == 0) {
            playing.voice->DestroyVoice();
            return true;
        }
        return false;
    });
    if (g_playing.size() >= 8)
        return; // enough at once
    frequency = std::clamp(frequency, 200.0f, 4000.0f);
    milliseconds = std::clamp(milliseconds, 10, 2000);
    volume = std::clamp(volume, 0.0f, 1.0f);
    const int count = kRate * milliseconds / 1000, fade = std::min(count / 4, kRate / 200); // 5 ms: no click
    auto samples = std::make_unique<std::vector<short>>(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i) {
        const float edge = std::min({1.0f, static_cast<float>(i) / static_cast<float>(fade), static_cast<float>(count - i) / static_cast<float>(fade)});
        (*samples)[static_cast<std::size_t>(i)] =
            static_cast<short>(std::sin(6.2831853f * frequency * static_cast<float>(i) / kRate) * edge * volume * 30000.0f);
    }
    WAVEFORMATEX format{WAVE_FORMAT_PCM, 1, kRate, kRate * 2, 2, 16, 0};
    IXAudio2SourceVoice* voice = nullptr;
    if (FAILED(g_audio->CreateSourceVoice(&voice, &format)))
        return;
    XAUDIO2_BUFFER buffer{};
    buffer.AudioBytes = static_cast<UINT32>(samples->size() * sizeof(short));
    buffer.pAudioData = reinterpret_cast<const BYTE*>(samples->data());
    buffer.Flags = XAUDIO2_END_OF_STREAM;
    if (FAILED(voice->SubmitSourceBuffer(&buffer)) || FAILED(voice->Start())) {
        voice->DestroyVoice();
        return;
    }
    g_playing.push_back({voice, std::move(samples)});
}

} // namespace xm
