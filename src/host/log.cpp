#include "host/log.hpp"

#include <windows.h>

#include <string>

namespace xm {
namespace {

HANDLE g_file = INVALID_HANDLE_VALUE;

} // namespace

void openLog(const std::filesystem::path& path)
{
    // Other game processes also load the ASI (a crash reporter such as crashpad_handler.exe):
    // append to the log, never erase it while another process is writing to it.
    // shortcut: the log is only cleared past 4 MB, switch to one file per session if that gets in the way.
    std::error_code error;
    const auto size = std::filesystem::file_size(path, error);
    if (!error && size > 4 * 1024 * 1024)
        DeleteFileW(path.c_str());
    // FILE_APPEND_DATA alone: every write lands at the end of the file, even from several threads.
    g_file = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                         nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
}

std::string utf8(const std::filesystem::path& path)
{
    const std::u8string text = path.u8string();
    return {text.begin(), text.end()};
}

void logLine(std::string_view text)
{
    if (g_file == INVALID_HANDLE_VALUE)
        return;
    SYSTEMTIME time;
    GetLocalTime(&time);
    const std::string line = std::format("{:04}-{:02}-{:02} {:02}:{:02}:{:02}.{:03} [{}] {}\r\n", time.wYear, time.wMonth,
                                         time.wDay, time.wHour, time.wMinute, time.wSecond, time.wMilliseconds,
                                         GetCurrentProcessId(), text);
    DWORD written = 0;
    WriteFile(g_file, line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
}

} // namespace xm
