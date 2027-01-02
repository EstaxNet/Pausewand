// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "host/log.hpp"

#include "core/report.hpp"

#include <windows.h>

#include <atomic>
#include <cstdio>
#include <string>

namespace xm {
namespace {

HANDLE g_file = INVALID_HANDLE_VALUE;

constexpr int kExceptionsLogged = 32;   // per window: past that, a loop of caught faults would only fill the log
constexpr ULONGLONG kBudgetWindowMs = 10 * 60 * 1000; // then the budget comes back: early caught faults hide no later crash
constexpr int kAddressesRemembered = 8; // the last faulting addresses, each logged once
constexpr USHORT kStackFrames = 16;     // a call stack's frames logged
constexpr ULONG kFramesSkipped = 1;     // the handler's own
constexpr std::size_t kLineSize = 2048; // a stack buffer: the heap may be what broke
constexpr int kFrameRoom = MAX_PATH + 64; // a frame logged only with room for its module name, its offset and the line end
constexpr ULONG kCalledFirst = 1;       // AddVectoredExceptionHandler: before the handlers already there
constexpr DWORD kAccessParameters = 2;  // an access violation's: what the access was, then its address
constexpr std::size_t kStampSize = 64;  // a line's start: "2026-12-08 11:24:41.991 [74248] "

std::atomic<int> g_exceptionsLogged{0};
std::atomic<ULONGLONG> g_budgetSince{0};
std::atomic<void*> g_recentAddresses[kAddressesRemembered]{};
void* g_exeBase = nullptr;     // set before the handler is added
char g_exeName[MAX_PATH] = {}; // its file name

// A log line's start, its time and process, into `out` (a stack buffer: the exception handler's heap may be broken);
// the characters written.
int stamp(char* out, std::size_t size)
{
    SYSTEMTIME time;
    GetLocalTime(&time);
    return std::snprintf(out, size, "%04u-%02u-%02u %02u:%02u:%02u.%03u [%lu] ", time.wYear, time.wMonth, time.wDay, time.wHour,
                         time.wMinute, time.wSecond, time.wMilliseconds, GetCurrentProcessId());
}

// A loaded module's name from its export directory (a DLL's own name), or null: read from its mapped headers, without
// the loader's functions, whose lock a faulting thread may wait on forever.
const char* exportedName(const char* base)
{
    __try {
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE)
            return nullptr;
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
        const IMAGE_DATA_DIRECTORY& exports = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
        if (!exports.VirtualAddress)
            return nullptr;
        const auto* directory = reinterpret_cast<const IMAGE_EXPORT_DIRECTORY*>(base + exports.VirtualAddress);
        const char* name = base + directory->Name;
        return directory->Name && name[0] ? name : nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

// "<module>+0x<rva>" of an address into `out`; "?<address>" when in no module (generated code, freed memory).
int where(void* address, char* out, std::size_t size)
{
    void* base = nullptr;
    if (!RtlPcToFileHeader(address, &base) || !base)
        return std::snprintf(out, size, "?%p", address);
    const char* name = base == g_exeBase ? g_exeName : exportedName(static_cast<const char*>(base));
    return std::snprintf(out, size, "%s+0x%llX", name ? name : "module",
                         static_cast<unsigned long long>(static_cast<char*>(address) - static_cast<char*>(base)));
}

// Whether the budget allows one more line: kExceptionsLogged per kBudgetWindowMs.
bool withinBudget()
{
    const ULONGLONG now = GetTickCount64();
    ULONGLONG since = g_budgetSince.load();
    if (now - since > kBudgetWindowMs && g_budgetSince.compare_exchange_strong(since, now))
        g_exceptionsLogged.store(0);
    return g_exceptionsLogged.fetch_add(1) < kExceptionsLogged;
}

// Whether a fault at that address was logged among the last kAddressesRemembered: each is logged once.
bool seenRecently(void* address)
{
    for (const auto& recent : g_recentAddresses)
        if (recent.load() == address)
            return true;
    return false;
}

void remember(void* address)
{
    static std::atomic<unsigned> next{0};
    g_recentAddresses[next.fetch_add(1) % kAddressesRemembered].store(address);
}

// Not a stack overflow: the few KB of stack left would not hold this handler's buffers and stack walk, and a second
// overflow in it ends the process before the game's crash reporter runs.
bool fatalLooking(DWORD code)
{
    return code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_ILLEGAL_INSTRUCTION || code == EXCEPTION_IN_PAGE_ERROR ||
           code == STATUS_STACK_BUFFER_OVERRUN || code == EXCEPTION_PRIV_INSTRUCTION;
}

// Logs and lets the exception go on to the handlers that were there (the game's, the menu's guards): never handles it.
LONG CALLBACK logException(EXCEPTION_POINTERS* info)
{
    const EXCEPTION_RECORD& record = *info->ExceptionRecord;
    if (g_file == INVALID_HANDLE_VALUE || !fatalLooking(record.ExceptionCode))
        return EXCEPTION_CONTINUE_SEARCH;
    if (seenRecently(record.ExceptionAddress) || !withinBudget())
        return EXCEPTION_CONTINUE_SEARCH;
    remember(record.ExceptionAddress);

    char line[kLineSize];
    int at = stamp(line, sizeof line);
    at += std::snprintf(line + at, sizeof line - at, "exception 0x%08lX on thread %lu at ", record.ExceptionCode,
                        GetCurrentThreadId());
    at += where(record.ExceptionAddress, line + at, sizeof line - at);
    if (record.ExceptionCode == EXCEPTION_ACCESS_VIOLATION && record.NumberParameters >= kAccessParameters)
        at += std::snprintf(line + at, sizeof line - at, " (%s 0x%llX)",
                            record.ExceptionInformation[0] == EXCEPTION_WRITE_FAULT     ? "writing"
                            : record.ExceptionInformation[0] == EXCEPTION_EXECUTE_FAULT ? "running"
                                                                                        : "reading",
                            static_cast<unsigned long long>(record.ExceptionInformation[1]));
    at += std::snprintf(line + at, sizeof line - at, "; stack:");
    void* frames[kStackFrames] = {};
    const USHORT taken = RtlCaptureStackBackTrace(kFramesSkipped, kStackFrames, frames, nullptr);
    for (USHORT i = 0; i < taken && at < static_cast<int>(sizeof line) - kFrameRoom; ++i) {
        line[at++] = ' ';
        at += where(frames[i], line + at, sizeof line - at);
    }
    at += std::snprintf(line + at, sizeof line - at, "\r\n");
    DWORD written = 0;
    WriteFile(g_file, line, static_cast<DWORD>(at), &written, nullptr); // one write: whole, among other threads' lines
    return EXCEPTION_CONTINUE_SEARCH;
}

} // namespace

void logExceptions()
{
    g_exeBase = GetModuleHandleW(nullptr);
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    strncpy_s(g_exeName, utf8(std::filesystem::path(path).filename()).c_str(), _TRUNCATE);
    static const PVOID handler = AddVectoredExceptionHandler(kCalledFirst, logException);
    (void)handler;
}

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

void logLine(std::string_view text)
{
    if (g_file == INVALID_HANDLE_VALUE)
        return;
    char start[kStampSize];
    const std::string line = std::format("{}{}\r\n", std::string_view(start, stamp(start, sizeof start)), report::withoutAccounts(std::string(text)));
    DWORD written = 0;
    WriteFile(g_file, line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
}

} // namespace xm
