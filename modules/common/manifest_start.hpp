// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// What every player module does with its game's manifest at start, the same in each kit: found, its theme, translations
// and support version given to the menu, a game update said, a row's explanation looked up, the game's files named.

#include "executable_path.hpp"
#include "manifest_search.hpp" // packFile
#include "module.hpp"
#include "page_rows.hpp"

#include "core/build.hpp"
#include "core/i18n.hpp"

#include <pausewand.h>

#include <atomic>
#include <filesystem>
#include <format>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace xm::modules {

// The switches of lines whose label makes one switch: the first line of each label gives it, on the page `pageOf` gives
// for it (none: another pass's).
template <typename Line, typename State, typename PageOf>
void addLabelSwitches(const PwHost* host, PageOf pageOf, const std::vector<Line>& lines, State* states)
{
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (switchOf(lines, i) != i)
            continue; // its label's switch already given
        const std::string& label = lines[i].label;
        if (PwPage* page = pageOf(lines[i])) {
            host->toggle(page, label.c_str(), &states[i].on);
            host->describe(page, describedOr(label, kHeldLine));
        }
    }
}

// Whether the switch of line `i` is on, its label's first line's. Any thread.
template <typename Line, typename State>
bool labelOn(const std::vector<Line>& lines, State* states, std::size_t i)
{
    return std::atomic_ref(states[switchOf(lines, i)].on).load();
}

inline void sayTo(const PwHost* host, const std::string& text)
{
    host->log(host, text.c_str());
}

// The manifest's theme (the one sealed with it, else the file it names in modules/) given to the menu; fonts are
// relative to modules/.
inline void giveTheme(const PwHost* host, const std::string& sealed, const std::string& name)
{
    if (sealed.empty() && name.empty())
        return;
    const std::string text = packFile(host, sealed, name).value_or("");
    if (text.empty())
        sayTo(host, "theme " + name + " not found in modules/");
    else if (!host->theme(text.c_str(), "modules"))
        sayTo(host, "theme " + name + " refused (see the line above)");
}

// The game's own texts (its rows, its items' kinds), sealed with the manifest or the file it names: to the menu, which
// shows them, and to this module's copy of the translations, for what it says itself.
inline void giveTranslations(const PwHost* host, const std::string& sealed, const std::string& name)
{
    if (sealed.empty() && name.empty())
        return;
    const std::optional<std::string> file = packFile(host, sealed, name);
    if (!file)
        sayTo(host, "translations " + name + " not found in modules/");
    else if (file->empty())
        sayTo(host, "translations " + name + " is empty");
    else {
        xm::addTranslations(*file); // this module's own messages, whatever the menu's version
        if (PW_HAS(host, addTranslations))
            host->addTranslations(file->c_str());
        else
            sayTo(host, "translations shown in English by this menu, older than SDK 1.4");
    }
}

// The game's build (the file holding its code) compared with the one its manifest was made on: another one said in
// the log and to the player.
inline void sayIfUpdated(const PwHost* host, const std::filesystem::path& code, const std::string& made)
{
    if (made.empty())
        return;
    if (const std::string build = xm::exeBuild(code); build != made) {
        sayTo(host, std::format("game updated since its manifest: made on build {}, running {}", made, build));
        host->notify(xm::tr("This game was updated since its menu was made: some of it may no longer work"));
    }
}

// The module's start: `host` made the module's own (its log coded) and kept for all its parts (module.hpp), then this game's manifest found
// (`parse`, `claims`: findManifest's), its theme, translations and support version given to the menu. The manifest lives as
// long as the game; null when the menu is too old or no manifest is this game's, said as "no <kind>manifest".
template <typename Parse>
auto startModule(const PwHost*& host, const char* kind, Parse parse, const std::function<bool(std::string_view)>& claims)
{
    using Manifest = typename decltype(parse(std::string(), std::declval<std::string&>()))::value_type;
    const Manifest* none = nullptr;
    if (host->version >> 16 != PW_SDK_VERSION_MAJOR || !PW_HAS(host, factor))
        return none;
    host = g_host = codedHost(host);
    xm::setLanguageSource(host->language);
    std::string sealedTheme, sealedTranslations;
    auto found = findManifest(host, parse, claims, sealedTheme, sealedTranslations);
    if (!found) {
        sayTo(host, std::format("no {}manifest for this game in Pausewand.pak (modules/)", kind));
        return none;
    }
    const Manifest* manifest = new Manifest(std::move(*found));
    g_header = manifest;
    giveTheme(host, sealedTheme, manifest->theme);
    giveTranslations(host, sealedTranslations, manifest->translations);
    if (!manifest->supportVersion.empty() && PW_HAS(host, supportVersion))
        host->supportVersion(manifest->supportVersion.c_str());
    return manifest;
}

// A manifest claimed by the kit whose engine line it has ("engine redengine3").
inline std::function<bool(std::string_view)> engineIs(std::string line)
{
    return [line = std::move(line)](std::string_view text) { return text.contains(line); };
}

// A file kept for the game, one per kind: "teleport/<game>.txt".
inline std::string gameFile(std::string_view folder, const std::string& exe)
{
    return std::format("{}/{}.txt", folder, std::filesystem::path(exe).stem().string());
}

// Where an amount row keeps the amount last typed: under amounts/<game>/, its label as a file name (what a name cannot
// hold replaced).
inline std::string amountFile(const std::string& exe, const std::string& label)
{
    std::string name = label;
    constexpr unsigned char kFirstPrintable = 32;
    for (char& c : name)
        if (std::string_view("<>:\"/\\|?*").find(c) != std::string_view::npos || static_cast<unsigned char>(c) < kFirstPrintable)
            c = '_';
    return std::format("amounts/{}/{}.txt", std::filesystem::path(exe).stem().string(), name);
}

// A line's amount typed on a page, `first` at first: `give` runs at each Enter.
inline void addAmount(const PwHost* host, PwPage* page, const std::string& label, std::string_view first, const char* fallback,
                      std::function<void(int)> give)
{
    addAmountRow(host, page, label.c_str(), amountFile(g_header->exe, label), first, describedOr(label, fallback), std::move(give));
}
inline constexpr const char* kAddsAmount = "Enter, then Enter again, adds this amount; another one typed is kept.";
inline constexpr const char* kGivesAmount = "Enter, then Enter again, gives this amount; another one typed is kept.";

} // namespace xm::modules
