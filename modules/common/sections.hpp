// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// A manifest's section lines given to the menu (PwHost::section, SDK 1.7) for one of the module's pages: each page takes
// the rows of its own, so every page gets them all. Nothing with an older menu: its pages show no sections. Header only.

#include <pausewand.h>

#include "core/manifest_syntax.hpp"

#include <vector>

namespace xm::modules {

// On the module's start (render thread), before or after `page`'s rows are added: the menu matches labels as it shows.
inline void giveSections(const PwHost* host, PwPage* page, const std::vector<xm::syntax::Section>& sections)
{
    if (!page || !PW_HAS(host, section))
        return;
    for (const xm::syntax::Section& section : sections)
        for (const std::string& label : section.labels)
            host->section(page, section.title.c_str(), label.c_str());
}

} // namespace xm::modules
