// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// What every part of a player module works with, the same in each kit: the menu it belongs to, its log, the jobs of its
// worker, its rows' explanations. One of each per module (each is its own DLL), set by startModule (manifest_start).
// Header only.

#include "work_queue.hpp"

#include "core/i18n.hpp"
#include "core/manifest_syntax.hpp"

#include <pausewand.h>

#include <functional>
#include <string>
#include <utility>

namespace xm::modules {

inline const PwHost* g_host = nullptr;                    // the menu, its log coded; set before anything else runs
inline const syntax::ManifestHeader* g_header = nullptr; // this game's manifest, whatever the kit: lives as long as the game

// To the log. Any thread.
inline void say(const std::string& text)
{
    g_host->log(g_host, text.c_str());
}

// A retried line's error said when it changes, not at each try: `last`, the caller's (one thread's), the last one. An
// empty text (the line worked) lets the next error be said, the same one too.
inline void sayChanged(std::string& last, const std::string& text)
{
    if (text != last && !text.empty())
        say(text);
    last = text;
}

// What the menu asked needs a save, and none is in: told to the player. Any thread.
inline void sayNoSave()
{
    g_host->notify(xm::tr("Load a save first"));
}

// The worker's jobs: what the menu's rows ask is done there, never on the menu's thread.
inline WorkQueue g_work;

inline void later(WorkQueue::Job job)
{
    g_work.push(std::move(job));
}

// The menu's own page, made before the modules start.
inline PwPage* menuPage(const PwHost* host)
{
    return host->page(host->root, "Pausewand");
}

// A row's explanation: its describe line's, else `fallback`.
inline const char* describedOr(const std::string& row, const char* fallback)
{
    const auto found = g_header->descriptions.find(row);
    return found != g_header->descriptions.end() ? found->second.c_str() : fallback;
}

} // namespace xm::modules
