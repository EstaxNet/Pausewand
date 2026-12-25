// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "host/diagnostic.hpp"
#include "core/i18n.hpp"
#include "core/report.hpp"
#include "host/files.hpp"
#include "host/log.hpp"

#include <windows.h>
#include <shellapi.h>

#include <chrono>
#include <format>
#include <fstream>
#include <functional>
#include <string>
#include <thread>

namespace xm {
namespace {

constexpr long long kFrom1601 = 11644473600LL; // seconds from 1601, where FILETIME and the files' clock start, to 1970

// A moment in the player's local time, through Windows: the C++ library's time zone database is missing on some
// Windows 10 builds, and its exception would turn the whole menu off.
std::chrono::local_seconds local(std::chrono::system_clock::time_point time)
{
    const auto seconds = std::chrono::floor<std::chrono::seconds>(time).time_since_epoch().count();
    ULARGE_INTEGER utc{};
    utc.QuadPart = static_cast<ULONGLONG>((seconds + kFrom1601) * 10000000LL);
    FILETIME there{};
    const FILETIME here{utc.LowPart, utc.HighPart};
    long long offset = 0;
    if (FileTimeToLocalFileTime(&here, &there))
        offset = static_cast<long long>((ULARGE_INTEGER{there.dwLowDateTime, there.dwHighDateTime}.QuadPart - utc.QuadPart)) / 10000000LL;
    return std::chrono::local_seconds{std::chrono::seconds{seconds + offset}};
}

// A file's date, or "unknown" when it cannot be read.
std::string stamp(const std::filesystem::file_time_type& time, const std::error_code& error)
{
    if (error)
        return "unknown";
    // By hand: clock_cast reads that same database.
    const auto since1601 = std::chrono::floor<std::chrono::seconds>(time.time_since_epoch());
    return std::format("{:%Y-%m-%d %H:%M}", local(std::chrono::system_clock::time_point{since1601 - std::chrono::seconds{kFrom1601}}));
}

constexpr std::uintmax_t kLogRead = 8u << 20; // the log's end read at most: two sessions fit many times over
constexpr int kSessions = 2;                   // the one running and the one before (a crash is reported after it)
constexpr std::size_t kErrorsInTicket = 1500;  // characters of the log's errors in the ticket
// The ticket travels in its page's address: GitHub refused one of about 6900 characters, measured on 2026-12-04 (to a
// player not signed in, sent on to sign in first); the log's end fills what is left below this.
constexpr std::size_t kAddressMax = 6000;
constexpr std::size_t kLogLinesMost = 80; // of each session: the ticket's log shortened from there until it fits

// `text` without the player's own folder (its short 8.3 form too) and user name: what goes in a report.
std::string withoutUser(std::string text)
{
    wchar_t profile[MAX_PATH] = {}, shortProfile[MAX_PATH] = {}, name[256] = {};
    GetEnvironmentVariableW(L"USERPROFILE", profile, MAX_PATH);
    GetShortPathNameW(profile, shortProfile, MAX_PATH);
    DWORD nameSize = 256;
    GetUserNameW(name, &nameSize);
    text = report::scrubbed(std::move(text), utf8(std::filesystem::path(profile)));
    if (shortProfile[0])
        text = report::scrubbed(std::move(text), utf8(std::filesystem::path(shortProfile)));
    return report::withoutName(std::move(text), utf8(std::filesystem::path(name)));
}

// The log's last sessions, without the player's folder and name.
std::string logSessions(const std::filesystem::path& file)
{
    std::ifstream stream(file, std::ios::binary);
    std::error_code error;
    const std::uintmax_t size = std::filesystem::file_size(file, error);
    if (!error && size > kLogRead) { // read from a line's start: not half a line, nor half a character
        stream.seekg(static_cast<std::streamoff>(size - kLogRead));
        std::string skipped;
        std::getline(stream, skipped);
    }
    std::string log((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
    return withoutUser(report::lastSessions(log, kSessions));
}

// What the report says before the log: the versions (as the menu's bottom line shows them), the game's executable,
// Pausewand's build, the pack's files, the settings kept.
std::string reportHeader(const std::string& settings, const GameShown& shown, std::chrono::local_seconds now)
{
    wchar_t exe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    const std::filesystem::path game = exe;
    std::error_code error;
    std::string text = std::format("Pausewand diagnostic, {:%Y-%m-%d %H:%M}\n\n", now);
    text += std::format("{}: game {}, support {}, Pausewand {}\n", shown.title.empty() ? "?" : shown.title,
                        shown.version.empty() ? "?" : shown.version, shown.support.empty() ? "?" : shown.support, PAUSEWAND_VERSION);
    const auto size = std::filesystem::file_size(game, error);
    const std::string sizeText = error ? "unknown" : std::to_string(size);
    const auto date = std::filesystem::last_write_time(game, error);
    text += std::format("Game: {}\n  size {} bytes, dated {}\n", utf8(game.filename()), sizeText, stamp(date, error));
    text += std::format("Pausewand built {} {}\n\nPausewand.pak:\n", __DATE__, __TIME__);
    for (const std::string& name : files().list())
        text += std::format("  {} ({} bytes)\n", name, files().read(name).value_or("").size());
    text += "\nSettings kept:\n" + settings;
    return text + "\nPausewand.log, its last sessions:\n";
}

constexpr std::size_t kClipboardMax = 50000; // characters: a GitHub issue's body holds 65,536 with the rest of the form
constexpr std::size_t kTitleWords = 60;      // characters of the player's words in the ticket's title

std::filesystem::path writeReport(const std::filesystem::path& dir, const std::string& text, std::chrono::local_seconds now)
{
    std::error_code error;
    const std::filesystem::path file = dir / L"Pausewand" / L"diagnostics" /
                                       std::filesystem::path(std::format("Pausewand report {:%Y-%m-%d %Hh%Mm%S}.txt", now));
    std::filesystem::create_directories(file.parent_path(), error);
    std::ofstream out(file, std::ios::binary);
    if (!out.write(text.data(), static_cast<std::streamsize>(text.size())))
        return {};
    log("report written: {}", utf8(file));
    return file;
}

// The report on the clipboard: its header whole (the game, the versions, the settings), then the log, from a line's
// start, its newest part when too long (the log's end matters most). False if it could not be put.
bool copyToClipboard(const std::string& header, const std::string& log)
{
    std::string kept = header + log;
    if (kept.size() > kClipboardMax) {
        const std::size_t room = kClipboardMax > header.size() ? kClipboardMax - header.size() : 0;
        const std::size_t from = log.find('\n', log.size() - std::min(room, log.size()));
        kept = header + "(...)\n" + (from == std::string::npos ? std::string() : log.substr(from + 1));
    }
    const int length = MultiByteToWideChar(CP_UTF8, 0, kept.data(), static_cast<int>(kept.size()), nullptr, 0);
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, (static_cast<std::size_t>(length) + 1) * sizeof(wchar_t));
    if (!memory)
        return false;
    auto* wide = static_cast<wchar_t*>(GlobalLock(memory));
    if (!wide) {
        GlobalFree(memory);
        return false;
    }
    MultiByteToWideChar(CP_UTF8, 0, kept.data(), static_cast<int>(kept.size()), wide, length);
    wide[length] = L'\0';
    GlobalUnlock(memory);
    // Owned by the window in front (the game's): with no owner, Windows may refuse SetClipboardData. Another program
    // may hold the clipboard a moment (a clipboard manager): asked again a few times.
    bool open = false;
    for (int attempt = 0; attempt < 10 && !(open = OpenClipboard(GetForegroundWindow())); ++attempt)
        Sleep(20);
    if (!open) {
        GlobalFree(memory);
        return false;
    }
    EmptyClipboard();
    const bool put = SetClipboardData(CF_UNICODETEXT, memory) != nullptr;
    CloseClipboard();
    if (!put)
        GlobalFree(memory);
    return put;
}

// The ticket's address, within kAddressMax whatever it takes: as much of the log's end as fits; without it, the
// player's words shortened; then the errors and the modules left to the whole report; last, the game and the title only.
std::string fittedUrl(report::Ticket ticket, const std::string& sessions, const std::function<std::string(const std::string&)>& titled)
{
    for (int lines = static_cast<int>(kLogLinesMost); lines > 0; lines -= 5) {
        ticket.log = report::logExcerpt(sessions, static_cast<std::size_t>(lines));
        if (std::string url = report::issueUrl(ticket); url.size() <= kAddressMax)
            return url;
    }
    ticket.log.clear();
    std::string url = report::issueUrl(ticket);
    if (url.size() > kAddressMax && !ticket.errors.empty()) { // errors there were: said where they are
        ticket.errors = "(in the whole report)\n";
        url = report::issueUrl(ticket);
    }
    const std::string what = ticket.what; // the player's words last: they matter most
    for (std::size_t keep = what.size(); url.size() > kAddressMax && keep > 0;) { // a long text in a wide script
        keep /= 2;
        ticket.what = report::cut(what, keep) + "...";
        ticket.title = titled(ticket.what);
        url = report::issueUrl(ticket);
    }
    if (url.size() > kAddressMax) {
        ticket.modules.clear();
        url = report::issueUrl(ticket);
    }
    if (url.size() > kAddressMax) // a game's title alone too long: the bare page, the report named in nothing but the log
        url = report::issueUrl({report::cut(ticket.title, 100), "", report::cut(ticket.game, 200), "", "", "", ticket.report});
    return url.size() <= kAddressMax ? url : std::string(report::kNewIssue);
}

// The browser asked to open `url`, in front of the game; told to the player if none does.
void openInBrowser(const std::string& url)
{
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const std::wstring address(url.begin(), url.end()); // ASCII: every other byte is %-encoded
    // NOASYNC: the launch finished before this thread ends (Microsoft's advice for a thread that does not stay).
    SHELLEXECUTEINFOW info{sizeof(info)};
    info.fMask = SEE_MASK_NOASYNC;
    info.lpVerb = L"open";
    info.lpFile = address.c_str();
    info.nShow = SW_SHOWNORMAL;
    const bool shown = ShellExecuteExW(&info);
    const auto opened = reinterpret_cast<INT_PTR>(info.hInstApp);
    CoUninitialize();
    if (shown) {
        log("bug report: page opened, {} characters of address", url.size());
        notify(tr("Opening your browser on the ticket, written for you: check it, then click Create."));
        return;
    }
    // No browser to open it (none set as Windows' default, or it refused): the address to paste in one by hand.
    log("bug report: no browser opened the page (ShellExecute {})", opened);
    notify(copyToClipboard(url, "") ? tr("No browser opened: the ticket's address is copied, paste it in your browser (Ctrl+V).")
                                    : tr("No browser opened the bug page: set one as Windows' default browser."));
}

} // namespace

void reportBug(const std::filesystem::path& dir, const Menu& menu, const GameShown& game, const std::string& what, bool onGitHub)
{
    // What reads the menu, here, on its thread; the rest (the log read, the address made, the browser and the clipboard,
    // which may each take a moment) on a thread of its own, the game going on meanwhile. Each outcome said in a banner.
    const auto now = local(std::chrono::system_clock::now());
    const std::string settings = menu.settings(); // the menu's, read on its thread
    std::string modules;
    for (const std::string& name : files().list())
        if (name.starts_with("modules/") && (name.ends_with(".dll") || name.ends_with(".pwpack")))
            modules += name.substr(8) + "\n";
    // The browser may come in front of the game: Windows lets only the program in front give that, and it is the game.
    if (onGitHub)
        AllowSetForegroundWindow(ASFW_ANY);
    std::thread([dir, game, what, onGitHub, now, settings, modules] {
        // The pack's files read for their sizes here, away from the game's frames. The settings may hold a path.
        const std::string header = withoutUser(reportHeader(settings, game, now));
        const std::string sessions = logSessions(dir / L"Pausewand.log");
        const std::filesystem::path file = writeReport(dir, header + sessions, now); // kept as a backup
        if (file.empty()) {
            notify(tr("Couldn't write the report. Try again, or restart the game."));
            return;
        }
        // Copied only when asked: the ticket carries what it needs, the player's clipboard is left alone.
        if (!onGitHub) {
            if (copyToClipboard(header, sessions)) {
                notify(tr("Report copied. Paste it (Ctrl+V) in Discord, Nexus or a message."));
                return;
            }
            log("bug report: the clipboard refused the report");
            notify(tr("The report is written, but another program holds the clipboard: try again in a moment."));
            return;
        }
        const auto titled = [&game](const std::string& words) { // the game, then the player's own words, their start
            const std::string start = game.title.empty() ? "Bug" : game.title;
            return words.empty() ? start : start + ": " + (words.size() > kTitleWords ? report::cut(words, kTitleWords) + "..." : words);
        };
        const report::Ticket ticket{titled(what), what,
                                    std::format("{} (game {}, support {}, Pausewand {})", game.title.empty() ? "?" : game.title,
                                                game.version.empty() ? "?" : game.version, game.support.empty() ? "?" : game.support,
                                                PAUSEWAND_VERSION),
                                    modules, report::errorSummary(sessions, kErrorsInTicket), "", utf8(file.filename())};
        openInBrowser(fittedUrl(ticket, sessions, titled));
    }).detach();
}

} // namespace xm
