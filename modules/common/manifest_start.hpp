#pragma once

// What every player module does with its game's manifest at start, the same in each kit: its theme and translations
// given to the menu, a game update said, a row's explanation looked up, an amount row's file named.

#include "manifest_search.hpp" // packFile

#include "core/build.hpp"
#include "core/i18n.hpp"

#include <pausewand.h>

#include <filesystem>
#include <format>
#include <map>
#include <string>
#include <string_view>

namespace xm::modules {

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

// The running executable's own path.
inline std::filesystem::path executablePath()
{
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    return path;
}

// A row's explanation: its describe line's, else `fallback`.
inline const char* describedOr(const std::map<std::string, std::string>& descriptions, const std::string& row, const char* fallback)
{
    const auto found = descriptions.find(row);
    return found != descriptions.end() ? found->second.c_str() : fallback;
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

} // namespace xm::modules
