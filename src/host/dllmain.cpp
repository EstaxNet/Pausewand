// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "host/d3d12_overlay.hpp"
#include "host/diagnostic.hpp"

#include "core/anticheat.hpp"
#include "core/i18n.hpp"
#include "core/mod_loader.hpp"
#include "host/early_patches.hpp"
#include "host/files.hpp"
#include "host/log.hpp"
#include "host/modules.hpp"
#include "host/nav_input.hpp"

#include <windows.h>
#include <tlhelp32.h>

#include <chrono>
#include <cmath>
#include <filesystem>
#include <format>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

namespace {

// The language choice of the menu's page: 0 Automatic (Windows' language), then languages() in order.
int g_languageChoice = 0;

const char* windowsLanguage()
{
    static char code[LOCALE_NAME_MAX_LENGTH] = {};
    wchar_t name[LOCALE_NAME_MAX_LENGTH] = {};
    if (GetUserDefaultLocaleName(name, LOCALE_NAME_MAX_LENGTH))
        WideCharToMultiByte(CP_UTF8, 0, name, -1, code, sizeof(code), nullptr, nullptr);
    return code;
}

// The menu's language from the player's choice (0: Windows' own), said in the log.
void applyLanguageChoice(int choice)
{
    const auto list = xm::languages();
    xm::setLanguage(choice > 0 && static_cast<std::size_t>(choice) <= list.size() ? list[static_cast<std::size_t>(choice - 1)].code
                                                                                   : windowsLanguage());
    xm::log("menu language: {}", xm::language());
}

// The choice the settings file keeps ("Pausewand/Language<TAB>Français"), read before the modules start so that their
// pages are made in it.
int savedLanguageChoice(const std::string& settings)
{
    const std::string key = "Pausewand/Language\t";
    const auto at = settings.find(key);
    if (at == std::string::npos)
        return 0;
    const std::string name = settings.substr(at + key.size(), settings.find('\n', at) - at - key.size());
    const auto list = xm::languages();
    for (std::size_t i = 0; i < list.size(); ++i)
        if (name == list[i].name)
            return static_cast<int>(i + 1);
    return 0;
}

// Every shortcut given, and where: rebuilt each time it opens. Taking them all away asks twice, within 4 seconds.
void addShortcutsPage(xm::Page& own, xm::Menu& menu)
{
    xm::Page& page = own.dynamic("Shortcuts", [&menu](xm::Page& shown) {
        const auto given = menu.shortcuts();
        shown.decorate("settings", given.empty() ? std::string(xm::tr("No shortcut yet: K on a switch or an action gives one"))
                                                 : xm::trf("Shortcuts given: {}", given.size()));
        for (const auto& shortcut : given) {
            std::string where; // the page's path, each part translated
            for (std::size_t at = 0; at <= shortcut.page.size();) {
                const std::size_t end = std::min(shortcut.page.find('/', at), shortcut.page.size());
                where += (where.empty() ? "" : " / ") + std::string(xm::tr(shortcut.page.substr(at, end - at).c_str()));
                at = end + 1;
            }
            const std::string key = xm::shortcutName(shortcut.shortcut);
            shown.info(shortcut.label, [key] { return key; });
            shown.describe(where);
        }
        if (given.empty())
            return;
        shown.action("Remove every shortcut", [&menu] {
            static std::chrono::steady_clock::time_point asked{};
            const auto now = std::chrono::steady_clock::now();
            if (now - asked > std::chrono::seconds(4)) {
                asked = now;
                xm::notify(xm::tr("Press Enter again to remove every shortcut"));
                return;
            }
            asked = {};
            xm::notify(xm::trf("Shortcuts removed: {}", menu.clearShortcuts()));
        });
        shown.describe("Asks a second press, within 4 seconds.");
    });
    page.decorate("settings", "");
}

// The menu's own page, its first rows made before the modules start: its language and the pinned options. Modules may
// add theirs to it after these (the picture: black bars, field of view).
void addOwnSettings(xm::Menu& menu)
{
    xm::Page& own = menu.page("Pausewand");
    own.decorate("settings", "The menu itself");
    std::vector<std::string> names{"Automatic"};
    for (const xm::Language& language : xm::languages())
        names.push_back(language.name);
    own.choice("Language", &g_languageChoice, names);
    own.describe("The menu's language. Automatic follows Windows.");
    own.toggle("Pinned options in game", &menu.showPinned());
    own.describe("The options pinned with P, at the top left while playing.");
    std::vector<std::string> sizes;
    for (const float size : xm::kTextSizes)
        sizes.push_back(std::format("{}%", std::lround(size * 100.0f)));
    own.choice("Text size", &menu.textSize(), sizes);
    own.describe("Everything in the menu larger: the sections become icons, fewer rows show at once.");
    own.toggle("One section open at a time", &menu.oneSectionOpen());
    own.describe("On pages split into sections, opening one closes the others.");
}

// A bug told from the menu: the player may say what happened, sees what goes with it, and one button opens the ticket,
// already written, on Pausewand's public bug page; another copies the report for anywhere else. Nothing is sent by
// Pausewand: the player's browser shows the ticket, the player sends it.
void addBugPage(xm::Page& own, xm::Menu& menu, const std::filesystem::path& dir)
{
    static std::string what; // what the player typed, kept while the game runs
    constexpr std::size_t kWhatMax = 600; // the ticket travels in an address: a few sentences
    own.dynamic("Report a bug", [&menu, dir](xm::Page& page) {
        page.decorate("status", xm::tr("Something broke? Two clicks and we get everything we need."));
        page.text("What happened", [] { return what; }, [](std::string text) { what = std::move(text); }, kWhatMax);
        page.describe("Optional. A sentence: what you did, what went wrong. You can also write it on GitHub.");
        const xm::GameShown game = xm::gameShown();
        page.info("Game", [game] { return game.version.empty() ? game.title : game.title + " " + game.version; });
        page.info("Included", [] { return std::string(xm::tr("Game and mod versions, the log")); });
        page.describe("Your Windows user name is removed from it.");
        page.action("Report on GitHub", [&menu, dir] { xm::reportBug(dir, menu, xm::gameShown(), what, true); });
        page.describe("Opens your browser over the game. Free GitHub account needed. Not signed in? Sign in, then click this again.");
        page.action("Copy the report", [&menu, dir] { xm::reportBug(dir, menu, xm::gameShown(), what, false); });
        page.describe("For Discord, Nexus or anywhere else: paste it with Ctrl+V.");
    });
}

// The rest of the menu's own page, after the modules' rows: what helps when something goes wrong.
void addOwnTools(xm::Menu& menu, const std::filesystem::path& dir)
{
    xm::Page& own = menu.page("Pausewand");
    if (!xm::drawingHeld()) { // a module that holds the drawing from its start shows no logo: nothing to hide
        own.toggle("Logo at the title screen", &xm::titleLogoShown());
        own.describe("Pausewand's logo at the top right of the game's title screen, before a save is loaded.");
    }
    addShortcutsPage(own, menu);
    own.action("Clear the cache", [] {
        xm::clearCache();
        xm::notify(xm::tr("Cache cleared: read again from the game at the next launch"));
    });
    own.describe("What modules read from the game once and keep (the item catalog). Emptied by itself when the game is updated.");
    addBugPage(own, menu, dir);
}

// For automated tests: Pausewand.ini's [debug] open=1 opens the menu from the first frame, then plays its script letters.
void playDebugScript(xm::Menu& menu, const std::filesystem::path& dir)
{
    const std::wstring ini = (dir / L"Pausewand.ini").wstring();
    if (!GetPrivateProfileIntW(L"debug", L"open", 0, ini.c_str()))
        return;
    menu.toggleOpen();
    wchar_t script[256] = {};
    GetPrivateProfileStringW(L"debug", L"script", L"", script, 256, ini.c_str());
    std::string letters;
    for (const wchar_t* letter = script; *letter; ++letter)
        letters += static_cast<char>(*letter); // ASCII letters; anything else is reported as unknown
    if (const char unknown = menu.play(letters))
        xm::log("unknown script letter: {}", unknown);
}

// Pausewand.ini's [keys] menu: the key that opens the menu in place of Insert (another program may keep Insert for
// itself), named as the menu names shortcuts, any case: "F8", "Ctrl+F8", "Page Up". A key that types (letters, digits,
// the numeric keypad) needs Ctrl or Alt, not both: alone, it would close the menu while the player types a search.
// Insert kept when absent or refused.
void readMenuKey(const std::filesystem::path& dir)
{
    wchar_t text[64] = {};
    GetPrivateProfileStringW(L"keys", L"menu", L"", text, 64, (dir / L"Pausewand.ini").wstring().c_str());
    std::string name;
    for (const wchar_t* letter = text; *letter && *letter != L';'; ++letter) // an inline comment left out
        name += *letter < 0x80 ? static_cast<char>(*letter) : '?';          // key names are ASCII
    if (name.find_first_not_of(" \t") == std::string::npos)
        return;
    const xm::Shortcut key = xm::shortcutNamed(name);
    if (!key)
        xm::log("menu key \"{}\" in Pausewand.ini is not a key name (F8, Ctrl+F8, Page Up...): Insert kept", name);
    else if (xm::typesText(key & 0xFF) && !(key & xm::kCtrl) == !(key & xm::kAlt)) // neither, or both: AltGr, which types too
        xm::log("menu key \"{}\" in Pausewand.ini types text: give it Ctrl+ or Alt+ (one of them); Insert kept", name);
    else {
        xm::log("menu key: {} (Pausewand.ini)", xm::shortcutName(key));
        xm::setMenuKey(key);
        xm::reserveShortcut(key); // after its name is taken: reserved, it has none
    }
}

// A snapshot of the game's own modules; INVALID_HANDLE_VALUE when none could be taken.
HANDLE moduleSnapshot()
{
    constexpr int kSnapshotTries = 10; // ERROR_BAD_LENGTH: a module loading meanwhile, the snapshot is asked again
    HANDLE modules = INVALID_HANDLE_VALUE;
    for (int i = 0; i < kSnapshotTries && modules == INVALID_HANDLE_VALUE; ++i)
        if ((modules = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, 0)) == INVALID_HANDLE_VALUE && GetLastError() != ERROR_BAD_LENGTH)
            break;
    return modules;
}

// The anti-cheat loaded in the game's own process, if any (its modules only: no other process is looked at), said in
// the log; Pausewand then stays off, as it is for single-player play only.
bool antiCheatLoaded()
{
    const HANDLE modules = moduleSnapshot();
    if (modules == INVALID_HANDLE_VALUE) {
        xm::log("the game's modules could not be listed: an anti-cheat loaded in it is not known");
        return false;
    }
    MODULEENTRY32W entry{.dwSize = sizeof(entry)};
    std::optional<std::string> found;
    for (BOOL more = Module32FirstW(modules, &entry); more && !found; more = Module32NextW(modules, &entry))
        if ((found = xm::antiCheatOf(xm::utf8(std::filesystem::path(entry.szModule)))))
            xm::log("{} is loaded in the game ({}): it can be online, and Pausewand is for single-player play only: it stays off",
                    *found, xm::utf8(std::filesystem::path(entry.szModule)));
    CloseHandle(modules);
    return found.has_value();
}

// A mod loader that leaves online play on (a mod's own servers, the game's): said in the log, Pausewand stays off too.
bool onlineModLoader()
{
    const std::optional<xm::ModLoader> loader = xm::modLoader();
    if (!loader || !loader->online)
        return false;
    xm::log("the game was started through me3 with online play on, and Pausewand is for single-player play only: it stays off");
    return true;
}

// A number of Pausewand.ini's [debug] section, 0 without it.
UINT debugSetting(const std::filesystem::path& dir, const wchar_t* name)
{
    return GetPrivateProfileIntW(L"debug", name, 0, (dir / L"Pausewand.ini").c_str());
}

DWORD WINAPI start(LPVOID module)
{
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(static_cast<HMODULE>(module), path, MAX_PATH);
    const std::filesystem::path dir = std::filesystem::path(path).parent_path();
    xm::openLog(dir / L"Pausewand.log");
    xm::logExceptions();

    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    xm::log("Pausewand loaded in {}", xm::utf8(std::filesystem::path(exe).filename()));

    // Before the game makes its Direct3D 12 device: the debug layer applies to devices made after it is on.
    if (const UINT debugLayer = debugSetting(dir, L"d3d12"))
        xm::enableD3D12DebugLayer(debugLayer >= 2); // 2: GPU-based validation too
    if (debugSetting(dir, L"composite"))
        xm::enableCompositeTest();
    if (debugSetting(dir, L"clear"))
        xm::enableClearTest();
    readMenuKey(dir);
    if (onlineModLoader() || antiCheatLoaded())
        return 0;
    wchar_t local[MAX_PATH] = {};
    GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH);
    const std::filesystem::path appData = std::filesystem::path(local) / L"Pausewand", game = std::filesystem::path(exe).stem();
    // Beside the overlay's start: the game may ask for its first films at any moment.
    std::jthread early([&](std::stop_token stop) { xm::writeEarlyPatches(appData / game, xm::utf8(game), stop); });
    if (!xm::installD3D12Overlay())
        return 0;
    // The ASI is also loaded by processes that render nothing (crashpad_handler.exe, launch
    // relays): modules never start there.
    xm::waitForSwapchain();
    early.request_stop();
    early.join(); // the module takes over
    // Looked at again once the game draws: an anti-cheat may load after Pausewand. The overlay hooked meanwhile shows
    // nothing without a menu; it has no way to be taken out, and stays until the game closes.
    if (antiCheatLoaded()) {
        xm::giveBackEarlyPatches();
        xm::log("no menu and no module start; the drawing hook made before it loaded stays until the game closes");
        return 0;
    }

    // What is shipped, in one compressed file next to the ASI (modules, packs, fonts, images), and what the player makes
    // (settings, saved positions), in a store of their own that no update replaces.
    xm::openFiles(dir, appData / game);
    xm::keepCacheFor(exe);
    xm::startSavingFiles();
    // What the player set last time, per game. The language first, before the modules make their pages.
    const std::string settings = "settings/" + xm::utf8(game) + ".txt";
    std::string saved = xm::files().read(settings).value_or("");
    g_languageChoice = savedLanguageChoice(saved);
    applyLanguageChoice(g_languageChoice);

    // Lives until the process ends: nothing is destroyed during game shutdown.
    auto* menu = new xm::Menu("Pausewand");
    // The pages in the same order in every game.
    menu->root().order({"Player", "World", "Overlay", "Map", "Inventory", "Add items", "Summon", "Auto loot", "Pausewand"});
    // DLLs load from files only: the modules are copied out of the store into a cache of their own.
    const std::filesystem::path cache = appData / L"cache" / game;
    addOwnSettings(*menu);
    const int started = xm::loadModules(*menu, cache);
    if (started == 0)
        xm::log("no module started from Pausewand.pak");
    addOwnTools(*menu, dir);
    // Written back at once: the overlay keeps the lines of no row as they were read, the old names' would come back.
    if (std::string renamed = menu->renamedSettings(saved); renamed != saved) {
        xm::files().write(settings, renamed);
        saved = std::move(renamed);
    }
    if (!saved.empty())
        xm::log("settings: {} values put back from {}", menu->applySettings(saved), settings);
    playDebugScript(*menu, dir);
    // The language follows the choice: a change takes effect at once for what the menu draws.
    xm::onFrame([last = g_languageChoice]() mutable {
        if (g_languageChoice != last) {
            last = g_languageChoice;
            applyLanguageChoice(last);
        }
    });
    xm::showMenu(*menu, started, settings);
    return 0;
}

} // namespace

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(module);
        // Nothing heavy under the loader lock: DXGI is set up from a separate thread.
        if (HANDLE thread = CreateThread(nullptr, 0, start, module, 0, nullptr))
            CloseHandle(thread);
    }
    return TRUE;
}
