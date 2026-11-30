#include "host/diagnostic.hpp"
#include "host/files.hpp"
#include "host/log.hpp"

#include <windows.h>

#include <chrono>
#include <deque>
#include <format>
#include <fstream>
#include <string>

namespace xm {
namespace {

// A moment in the player's local time, through Windows: the C++ library's time zone database is missing on some
// Windows 10 builds, and its exception would turn the whole menu off.
std::chrono::local_seconds local(std::chrono::system_clock::time_point time)
{
    const auto seconds = std::chrono::floor<std::chrono::seconds>(time).time_since_epoch().count();
    constexpr long long kFrom1601 = 11644473600LL; // FILETIME counts 100 ns since 1601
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
    return error ? "unknown" : std::format("{:%Y-%m-%d %H:%M}", local(std::chrono::clock_cast<std::chrono::system_clock>(time)));
}

// The last `count` lines of a text file.
std::string tail(const std::filesystem::path& file, std::size_t count)
{
    std::ifstream stream(file, std::ios::binary);
    std::deque<std::string> lines;
    for (std::string line; std::getline(stream, line);) {
        lines.push_back(std::move(line));
        if (lines.size() > count)
            lines.pop_front();
    }
    std::string text;
    for (const std::string& line : lines)
        text += line + "\n";
    return text;
}

} // namespace

std::filesystem::path writeDiagnostic(const std::filesystem::path& dir, const Menu& menu)
{
    wchar_t exe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    const std::filesystem::path game = exe;
    std::error_code error;

    const auto now = local(std::chrono::system_clock::now());
    std::string text = std::format("Pausewand diagnostic, {:%Y-%m-%d %H:%M}\n\n", now);
    const auto size = std::filesystem::file_size(game, error);
    const std::string sizeText = error ? "unknown" : std::to_string(size);
    const auto date = std::filesystem::last_write_time(game, error);
    text += std::format("Game: {}\n  size {} bytes, dated {}\n", utf8(game.filename()), sizeText, stamp(date, error));
    text += std::format("Pausewand built {} {}\n\nPausewand.pak:\n", __DATE__, __TIME__);
    for (const std::string& name : files().list())
        text += std::format("  {} ({} bytes)\n", name, files().read(name).value_or("").size());
    text += "\nSettings kept:\n" + menu.settings();
    text += "\nEnd of Pausewand.log:\n" + tail(dir / L"Pausewand.log", 300);

    const std::filesystem::path file =
        dir / L"Pausewand" / L"diagnostics" / std::filesystem::path(std::format("diagnostic {:%Y-%m-%d %Hh%Mm%S}.txt", now));
    std::filesystem::create_directories(file.parent_path(), error);
    std::ofstream out(file, std::ios::binary);
    if (!out.write(text.data(), static_cast<std::streamsize>(text.size())))
        return {};
    log("diagnostic written: {}", utf8(file));
    return file;
}

} // namespace xm
