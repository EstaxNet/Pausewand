// "Game values" module for games read through their memory (memory/manifest): values found from the executable's own
// code by signatures, then followed through pointers. The counterpart of the other engines' modules, for an engine
// with no names to read.

#include "core/i18n.hpp"
#include "memory/manifest.hpp"
#include "pack/pack.hpp"
#ifdef XM_PACK_KEYS
#include "pack_keys.inc" // written by the creators' pwpack tool, kept outside every repository
#endif
#include "../common/manifest_search.hpp"
#include "../common/manifest_start.hpp"
#include "../common/sections.hpp"

#include <pausewand.h>
#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

const PwHost* g_host = nullptr;
const xm::memory::Manifest* g_manifest = nullptr; // lives as long as the game: rows point into it

void say(const std::string& text)
{
    g_host->log(g_host, text.c_str());
}

const char* describedOr(const std::string& row, const char* fallback)
{
    return xm::modules::describedOr(g_manifest->descriptions, row, fallback);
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
        g_bases[i] = xm::memory::baseAddress(match, base, displacement); // its rows work from now on
        say(std::format("base {}: at +{:#x}", base.name, g_bases[i] - image));
    }
    return all;
}

// The bases looked for until all are found; those missing after kBasesSaid said once (their rows do nothing).
void findAllBases()
{
    const auto giveUp = std::chrono::steady_clock::now() + kBasesSaid;
    while (!findBases()) {
        if (std::chrono::steady_clock::now() >= giveUp) {
            for (std::size_t i = 0; i < g_manifest->bases.size(); ++i)
                if (!g_bases[i])
                    say("base " + g_manifest->bases[i].name + ": its signature is not in this game's executable (a game update?)");
            break;
        }
        std::this_thread::sleep_for(kBasesRetry);
    }
}

// Where a place lies now; none before its base is found, or while the game has not made it.
std::optional<std::uintptr_t> addressOf(const xm::memory::Place& place)
{
    for (std::size_t i = 0; i < g_manifest->bases.size(); ++i)
        if (g_manifest->bases[i].name == place.base) {
            const std::uintptr_t base = g_bases[i];
            return base ? xm::memory::follow(base, place, readPointer) : std::nullopt;
        }
    return std::nullopt;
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

// ---- Held values (hold lines): kept at the line's value while on, written again at each pass where the game has
// another (a load remakes the object); the game's own given back once when switched off.

struct HeldState {
    bool on = false;                  // the menu's switch (read through atomic_ref)
    std::optional<std::uint32_t> own; // the game's own, the first value seen that is not the line's (the worker's)
    bool given = false;               // the line's value is in the game (the worker's)
};
std::unique_ptr<HeldState[]> g_held;

void applyHolds()
{
    for (std::size_t i = 0; i < g_manifest->holds.size(); ++i) {
        const xm::memory::Hold& line = g_manifest->holds[i];
        HeldState& held = g_held[i];
        if (!std::atomic_ref(held.on).load()) {
            if (held.given && held.own && !setValue(line.place, line.kind, *held.own) && valueAt(line.place, line.kind))
                continue; // there, the write failed: tried again at the next pass
            held.given = false;
            held.own.reset(); // read again at the next switching on: an older one would undo the game's own since
            continue;
        }
        const auto now = valueAt(line.place, line.kind);
        if (!now)
            continue; // not made yet (a load): written once it is there
        if (!held.own && *now != line.value) // already the line's value when switched on: the game's own taken when it differs
            held.own = now;
        if (*now != line.value)
            setValue(line.place, line.kind, line.value);
        held.given = true;
    }
}

// ---- Shown values (show lines), read once a second by the worker.

constexpr auto kShownEvery = std::chrono::seconds(1);
std::mutex g_shownLock;
std::vector<std::string> g_shown; // one per show line: "" while unread (under g_shownLock)

std::string shownText(const xm::memory::Show& show)
{
    const auto bits = valueAt(show.place, show.kind);
    if (!bits)
        return "";
    switch (show.kind) {
    case xm::memory::Kind::Byte:
        return std::to_string(static_cast<std::uint8_t>(*bits)); // the one byte read, the rest 0
    case xm::memory::Kind::Int:
        return std::to_string(static_cast<std::int32_t>(*bits));
    case xm::memory::Kind::Float:
        return std::format("{:.1f}", std::bit_cast<float>(*bits));
    }
    return "";
}

void readShown()
{
    std::vector<std::string> values;
    for (const xm::memory::Show& show : g_manifest->shows)
        values.push_back(shownText(show));
    std::lock_guard lock(g_shownLock);
    g_shown = std::move(values);
}

void shownValue(void* user, char* buffer, std::size_t size)
{
    std::lock_guard lock(g_shownLock);
    const auto i = reinterpret_cast<std::size_t>(user);
    std::snprintf(buffer, size, "%s", i < g_shown.size() ? g_shown[i].c_str() : "");
}

// ---- Amounts (amount lines): the amount typed added to the int there, at each Enter.

struct AmountRow {
    const xm::memory::Amount* line = nullptr;
    std::string file;
    char text[16] = {};
};
std::vector<std::unique_ptr<AmountRow>> g_amounts;

// An int plus an amount, kept between 0 (a negative amount takes away what there is, no more) and the int's most.
std::int32_t added(std::int32_t now, int amount)
{
    const long long sum = std::max(0LL, static_cast<long long>(now) + amount);
    return static_cast<std::int32_t>(std::min<long long>(sum, INT32_MAX));
}

void giveAmount(void* user)
{
    auto* row = static_cast<AmountRow*>(user);
    g_host->fileWrite(row->file.c_str(), row->text, std::strlen(row->text));
    const int count = std::atoi(row->text);
    const auto now = valueAt(row->line->place, xm::memory::Kind::Int);
    if (!count || !now) {
        if (count)
            g_host->notify(xm::tr("Load a save first"));
        return;
    }
    if (setValue(row->line->place, xm::memory::Kind::Int, static_cast<std::uint32_t>(added(static_cast<std::int32_t>(*now), count))))
        g_host->notify(std::format("{} {:+}", xm::tr(row->line->label.c_str()), count).c_str());
}

void addAmount(const PwHost* host, PwPage* page, const xm::memory::Amount& line)
{
    auto row = std::make_unique<AmountRow>();
    row->line = &line;
    row->file = xm::modules::amountFile(g_manifest->exe, line.label);
    std::snprintf(row->text, sizeof(row->text), "%s", line.amount.c_str());
    char kept[sizeof(row->text)] = {};
    if (const std::size_t size = host->fileRead(row->file.c_str(), kept, sizeof(kept) - 1); size > 0 && size < sizeof(kept))
        std::memcpy(row->text, kept, sizeof(kept));
    host->text(page, line.label.c_str(), row->text, sizeof(row->text), giveAmount, row.get());
    host->describe(page, describedOr(line.label, "Enter, then Enter again, gives this amount; another one typed is kept."));
    g_amounts.push_back(std::move(row));
}

constexpr auto kPass = std::chrono::milliseconds(250);

void work()
{
    findAllBases();
    auto nextShown = std::chrono::steady_clock::now();
    for (;;) {
        applyHolds();
        if (const auto now = std::chrono::steady_clock::now(); now >= nextShown) {
            nextShown = now + kShownEvery;
            readShown();
        }
        std::this_thread::sleep_for(kPass);
    }
}

void addPages(const PwHost* host)
{
    const xm::memory::Manifest& manifest = *g_manifest;
    PwPage* player = host->page(host->root, "Player");
    host->decorate(player, "player", xm::later("{}: what the character controlled keeps", manifest.game).c_str());
    xm::modules::giveSections(host, player, manifest.sections);
    for (std::size_t i = 0; i < manifest.shows.size(); ++i)
        host->info(player, manifest.shows[i].label.c_str(), shownValue, reinterpret_cast<void*>(i));
    for (const xm::memory::Amount& amount : manifest.amounts)
        addAmount(host, player, amount);
    g_held = std::make_unique<HeldState[]>(manifest.holds.size());
    for (std::size_t i = 0; i < manifest.holds.size(); ++i) {
        const std::string& label = manifest.holds[i].label;
        host->toggle(player, label.c_str(), &g_held[i].on);
        host->describe(player, describedOr(label, "Kept while on, after each load too; the game's own given back when off."));
    }
}

} // namespace

PW_EXPORT bool pw_module_start(const PwHost* host)
{
    if (host->version >> 16 != PW_SDK_VERSION_MAJOR || !PW_HAS(host, info))
        return false;
    g_host = host;
    xm::setLanguageSource(host->language);
    std::string sealedTheme, sealedTranslations;
    auto manifest = xm::modules::findManifest(
        host, xm::memory::parseManifest, [](std::string_view text) { return text.find("engine memory") != std::string_view::npos; },
        sealedTheme, sealedTranslations);
    if (!manifest) {
        say("no memory manifest for this game in Pausewand.pak (modules/)");
        return false;
    }
    g_manifest = new xm::memory::Manifest(std::move(*manifest));
    xm::modules::giveTheme(host, sealedTheme, g_manifest->theme);
    xm::modules::giveTranslations(host, sealedTranslations, g_manifest->translations);
    xm::modules::sayIfUpdated(host, xm::modules::executablePath(), g_manifest->build);
    if (!g_manifest->supportVersion.empty() && PW_HAS(host, supportVersion))
        host->supportVersion(g_manifest->supportVersion.c_str());
    // Before the rows that read it and the worker that writes it.
    g_bases = std::make_unique<std::atomic<std::uintptr_t>[]>(g_manifest->bases.size());
    addPages(host);
    std::thread(work).detach();
    return true;
}
