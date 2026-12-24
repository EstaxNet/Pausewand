// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

// "Game values" module for games read through their memory (memory/manifest): values found from the executable's own
// code by signatures, then followed through pointers. The counterpart of the other engines' modules, for an engine
// with no names to read.

#include "core/i18n.hpp"
#include "memory/manifest.hpp"
#include "core/detour.hpp"
#include "../common/work_queue.hpp"

#include <pausewand.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <deque>
#include <functional>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "game.hpp"
#include "memory/texts.hpp"

namespace game {

const PwHost* g_host = nullptr;
const xm::memory::Manifest* g_manifest = nullptr;



void say(const std::string& text)
{
    g_host->log(g_host, text.c_str());
}


// ---- The game's memory, read and written through the process's own handle: a page that is not there (an object
// freed meanwhile) fails the call instead of crashing the game.

bool readBytes(std::uintptr_t address, void* out, std::size_t size)
{
    SIZE_T done = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address), out, size, &done) && done == size;
}

bool writeBytes(std::uintptr_t address, const void* in, std::size_t size)
{
    SIZE_T done = 0;
    return WriteProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(address), in, size, &done) && done == size;
}

std::optional<std::uintptr_t> readPointer(std::uintptr_t address)
{
    std::uintptr_t pointer = 0;
    return readBytes(address, &pointer, sizeof(pointer)) ? std::optional(pointer) : std::nullopt;
}

// ---- Jobs the menu gives the worker (the World page's saved positions), run at each of its passes.

xm::modules::WorkQueue g_later;

void later(std::function<void()> job)
{
    g_later.push(std::move(job));
}

void runLater()
{
    g_later.runAll();
}

// ---- The game's own thread (tick line): jobs run there, before the tick function the game calls often, once it is
// detoured (core/detour); else on the worker, beside the game.

struct GameJob {
    std::function<void()> run;
    std::chrono::steady_clock::time_point until; // not run by then: dropped (the game no longer calls the tick)
};
constexpr auto kGameJobLife = std::chrono::seconds(5);
std::mutex g_gameJobsLock;
std::deque<GameJob> g_gameJobs;                  // under g_gameJobsLock
std::atomic<bool> g_gameJobsWaiting{false};      // some are queued: checked first, without the lock
std::atomic<bool> g_tickHooked{false};           // the tick function detoured: jobs go to the game's thread
std::atomic<DWORD> g_workerThread{0};            // the worker's id, for the log
std::atomic<std::chrono::steady_clock::time_point> g_asked{}; // when the game was last asked something (askGame)
std::atomic<bool> g_paused{false};
std::atomic<bool> g_fullWidth{false};

bool expired(const GameJob& job, std::chrono::steady_clock::time_point now)
{
    return now > job.until;
}

void askGame()
{
    g_asked = std::chrono::steady_clock::now();
}

// Before the tick function, on the game's thread: the jobs queued, never waiting for the lock (taken: the next call).
void onTick()
{
    if (!g_gameJobsWaiting.load(std::memory_order_acquire))
        return;
    std::deque<GameJob> jobs;
    {
        const std::unique_lock lock(g_gameJobsLock, std::try_to_lock);
        if (!lock.owns_lock())
            return;
        jobs.swap(g_gameJobs);
        askGame(); // before the flag: the worker sees one or the other
        g_gameJobsWaiting.store(false, std::memory_order_release);
    }
    static std::atomic<bool> said{false};
    if (!said.exchange(true))
        say(std::format("gives run on the game's thread {} (the module's worker: {})", GetCurrentThreadId(), g_workerThread.load()));
    const auto now = std::chrono::steady_clock::now();
    for (auto& job : jobs)
        if (!expired(job, now))
            job.run();
}

// Gives the game no longer took (its tick not called: a menu, a load): dropped and said, never run on a later save.
void dropStaleGameJobs()
{
    std::size_t dropped = 0;
    {
        const std::lock_guard lock(g_gameJobsLock);
        const auto now = std::chrono::steady_clock::now();
        dropped = static_cast<std::size_t>(std::erase_if(g_gameJobs, [&](const GameJob& job) { return expired(job, now); }));
        if (g_gameJobs.empty())
            g_gameJobsWaiting.store(false, std::memory_order_release);
    }
    if (dropped) {
        say(std::format("{} gives dropped: the game did not take them within {} s", dropped, kGameJobLife.count()));
        g_host->notify(xm::tr("Load a save first"));
    }
}

bool gameAsked()
{
    constexpr auto kLetRun = std::chrono::seconds(1);
    return g_gameJobsWaiting.load(std::memory_order_acquire) || std::chrono::steady_clock::now() - g_asked.load() < kLetRun;
}

// Runs `job` on the game's own thread when the tick function is detoured, else on the worker.
void onGameThread(std::function<void()> job)
{
    if (!g_tickHooked.load()) {
        later(std::move(job));
        return;
    }
    const std::lock_guard lock(g_gameJobsLock);
    g_gameJobs.push_back({std::move(job), std::chrono::steady_clock::now() + kGameJobLife});
    g_gameJobsWaiting.store(true, std::memory_order_release);
}

// ---- Bases: each signature looked for in the executable's code (the host's find); again every few seconds until all
// are found or kBasesSaid went by (some games put parts of their code in place only once they run).

// One per base line, 0 not found yet: written once by the worker, read by the render thread too (each atomic).
std::unique_ptr<std::atomic<std::uintptr_t>[]> g_bases;

constexpr auto kBasesRetry = std::chrono::seconds(5);
constexpr auto kBasesSaid = std::chrono::minutes(2); // still missing after this long: given up, said once in the log

// The bases not found yet looked for once more; true when all are found.
bool findBases()
{
    const auto image = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    bool all = true;
    for (std::size_t i = 0; i < g_manifest->bases.size(); ++i) {
        if (g_bases[i])
            continue;
        const xm::memory::Base& base = g_manifest->bases[i];
        const std::uintptr_t match = g_host->find(base.signature.c_str());
        std::int32_t displacement = 0;
        if (!match || !readBytes(match + base.displacement, &displacement, sizeof(displacement))) {
            all = false;
            continue;
        }
        g_bases[i] = base.code ? match : xm::memory::baseAddress(match, base, displacement); // its rows work from now on
        say(std::format("base {}: at +{:#x}", base.name, g_bases[i] - image));
    }
    return all;
}

// The bases looked for until all are found; those missing after kBasesSaid said once (their rows do nothing).
void findAllBases(const std::function<void()>& meanwhile)
{
    const auto giveUp = std::chrono::steady_clock::now() + kBasesSaid;
    while (!findBases()) {
        if (std::chrono::steady_clock::now() >= giveUp) {
            for (std::size_t i = 0; i < g_manifest->bases.size(); ++i)
                if (!g_bases[i])
                    say("base " + g_manifest->bases[i].name + ": its signature is not in this game's executable (a game update?)");
            break;
        }
        runLater(); // a click meanwhile answered now (the position not read yet), not minutes later
        meanwhile();
        std::this_thread::sleep_for(kBasesRetry);
    }
}

// The base line named so: its address, 0 before it is found or without such a line.
std::uintptr_t baseNamed(const std::string& name)
{
    const auto& bases = g_manifest->bases;
    const auto found = std::ranges::find(bases, name, &xm::memory::Base::name);
    return found == bases.end() ? 0 : g_bases[static_cast<std::size_t>(found - bases.begin())].load();
}

// Where a place lies now; none before its base is found, or while the game has not made it.
std::optional<std::uintptr_t> addressOf(const xm::memory::Place& place)
{
    const std::uintptr_t base = baseNamed(place.base);
    return base ? xm::memory::follow(base, place, readPointer) : std::nullopt;
}

std::optional<std::uint32_t> valueAt(const xm::memory::Place& place, xm::memory::Kind kind)
{
    std::uint32_t value = 0;
    const auto address = addressOf(place);
    return address && readBytes(*address, &value, xm::memory::sizeOf(kind)) ? std::optional(value) : std::nullopt;
}

bool setValue(const xm::memory::Place& place, xm::memory::Kind kind, std::uint32_t value)
{
    const auto address = addressOf(place);
    return address && writeBytes(*address, &value, xm::memory::sizeOf(kind));
}

// The tick line's function detoured, once its base is found; said in the log either way.
void hookTick()
{
    if (g_manifest->tick.empty())
        return;
    const std::uintptr_t code = baseNamed(g_manifest->tick);
    const std::string failed = code ? xm::detour::callBefore(code, onTick) : "its signature was not found";
    if (!failed.empty()) {
        say("tick " + g_manifest->tick + " not detoured (gives run on the module's thread): " + failed);
        return;
    }
    g_tickHooked = true;
    say("tick " + g_manifest->tick + " detoured: gives run on the game's thread");
}

// ---- The game's tables (params line): found by name among its list, each row its id and where its data lies.

std::string utf8(std::u16string_view text)
{
    const auto* wide = reinterpret_cast<const wchar_t*>(text.data());
    const int size = WideCharToMultiByte(CP_UTF8, 0, wide, static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(std::max(size, 0)), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide, static_cast<int>(text.size()), out.data(), size, nullptr, nullptr);
    return out;
}


// The game's params: a list of entries, each its name (a short string) and its file, whose rows give each id and data.
constexpr std::uintptr_t kParamNameAt = 0x18;       // an entry's name: the characters, or a pointer to them (long)
constexpr std::uintptr_t kParamNameLengthAt = 0x28; // and its length
constexpr std::uintptr_t kParamFileAt = 0x80;       // an entry's file, then that file's data, each a pointer there
constexpr std::uintptr_t kParamRowsCountAt = 0xA;   // in the data: its count of rows (16 bits)
constexpr std::uintptr_t kParamRowsAt = 0x40;       // and where its rows start
constexpr std::uintptr_t kParamRowSize = 24;        // a row: its id, its data's offset, its name's
constexpr std::uint64_t kShortName = 7;   // a name of 7 characters or less lies in the entry itself (a short string)
// The data of the table named `wanted` among the params' list at `list`; none without it.
namespace {

std::optional<std::uintptr_t> paramData(std::uintptr_t list, const std::string& wanted)
{
    constexpr std::uintptr_t kMostParams = 4096; // more entries is no params list: a wrong pointer, not a long walk
    const auto begin = readPointer(list), end = readPointer(list + sizeof(std::uintptr_t));
    if (!begin || !end || *end < *begin || (*end - *begin) / sizeof(std::uintptr_t) > kMostParams)
        return std::nullopt;
    for (std::uintptr_t at = *begin; at < *end; at += sizeof(std::uintptr_t)) {
        const auto entry = readPointer(at);
        const auto length = entry ? readAs<std::uint64_t>(*entry + kParamNameLengthAt) : std::nullopt;
        if (!length || *length != wanted.size())
            continue;
        const auto text = *length <= kShortName ? std::optional(*entry + kParamNameAt) : readPointer(*entry + kParamNameAt);
        std::u16string name(wanted.size(), u'\0'); // as long as the name looked for: a longer one is no match
        if (!text || !readBytes(*text, name.data(), name.size() * sizeof(char16_t)) || utf8(name) != wanted)
            continue;
        const auto file = readPointer(*entry + kParamFileAt);
        return file ? readPointer(*file + kParamFileAt) : std::nullopt;
    }
    return std::nullopt;
}

// A table's rows, from its data: each its id and where its own data lies.
std::optional<ParamRows> rowsOf(std::uintptr_t data)
{
    const auto count = readAs<std::uint16_t>(data + kParamRowsCountAt);
    if (!count)
        return std::nullopt;
    ParamRows rows;
    for (std::uint16_t k = 0; k < *count; ++k) {
        const std::uintptr_t row = data + kParamRowsAt + k * kParamRowSize;
        const auto id = readAs<std::uint64_t>(row);
        const auto offset = readAs<std::int64_t>(row + sizeof(std::uint64_t));
        if (id && offset)
            rows.emplace_back(*id, data + static_cast<std::uintptr_t>(*offset));
    }
    return rows;
}

} // namespace

// The text file (FMG) at `fmg` in the game's memory: its texts by id (memory/texts).
Texts readTexts(std::uintptr_t fmg)
{
    const auto size = readAs<std::uint32_t>(fmg + xm::memory::kTextsSizeAt);
    if (!size || *size < xm::memory::kTextsHeader || *size > xm::memory::kTextsMostBytes)
        return {};
    std::vector<std::uint8_t> data(*size);
    if (!readBytes(fmg, data.data(), data.size()))
        return {};
    return xm::memory::parseTexts(data, fmg);
}

Texts categoryTexts(int category)
{
    const auto table = addressOf(*g_manifest->messages);
    const auto texts = table ? readPointer(*table) : std::nullopt;
    const auto fmg = texts && *texts ? readPointer(*texts + static_cast<std::uintptr_t>(category) * sizeof(std::uintptr_t)) : std::nullopt;
    return fmg && *fmg ? readTexts(*fmg) : Texts{};
}

std::optional<ParamRows> tableRows(std::uintptr_t list, const std::string& table)
{
    const auto data = paramData(list, table);
    return data && *data ? rowsOf(*data) : std::nullopt;
}

std::optional<ParamRows> tableRows(const std::string& table)
{
    const auto list = g_manifest->params ? addressOf(*g_manifest->params) : std::nullopt;
    return list ? tableRows(*list, table) : std::nullopt;
}

bool tickHooked()
{
    return g_tickHooked.load();
}

std::optional<GameFunction> gameFunction(const std::string& base, const xm::memory::Place& objectPointer)
{
    const std::uintptr_t code = baseNamed(base);
    const auto at = addressOf(objectPointer);
    const auto object = at ? readPointer(*at) : std::nullopt;
    if (!code || !object || !*object)
        return std::nullopt;
    return GameFunction{code, reinterpret_cast<void*>(*object)};
}

void makeBases()
{
    g_bases = std::make_unique<std::atomic<std::uintptr_t>[]>(g_manifest->bases.size());
}

void setWorkerThread()
{
    g_workerThread = GetCurrentThreadId();
}

} // namespace game
