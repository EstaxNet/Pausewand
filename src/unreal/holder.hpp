// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// Keeps manifest values and effects held on the player of an Unreal game: "infinite health", "infinite movement".
// Values are found by name after each load (the player changes); effects are removed through the game's own
// function, called with ProcessEvent. Shared by the player module and creator tools, so that
// what a creator tests is what players get.

#include "unreal/manifest.hpp"
#include "unreal/reader.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace xm::unreal {

// Another row holding `row`'s field, its number written there (savedAt): the field no longer reads the game's own, which
// that row kept. Null without one. Flags apart: each row has its own bits of the field.
template <typename Row>
const Row* sharing(const std::vector<std::unique_ptr<Row>>& rows, const Row& row, bool switchesOnly = false)
{
    if (!row.value || !row.address || row.value->kind == ValueKind::Flag)
        return nullptr;
    for (const auto& other : rows)
        if (other.get() != &row && other->value && other->savedAt == row.address && other->value->kind == row.value->kind &&
            !(switchesOnly && other->value->scale))
            return other.get();
    return nullptr;
}

// A number a `+saved` scale wrote in a field the game saves, and the field's own one it was made from: read back from a
// save, ours is told from the game's.
struct Written {
    std::string label;
    float own = 0, held = 0;
};

// The field's own number when `now` is one of ours; none when it is the game's.
// shortcut: by the row and the number alone: a character whose own number is one written for another's (its own 2, where
// ×2 made 2 of 1) is given that one's; keyed by the character too, should a game ever tell them apart in its saves.
inline std::optional<float> ownBefore(const std::vector<Written>& written, const std::string& label, float now)
{
    for (const Written& each : written)
        if (each.label == label && each.held == now)
            return each.own;
    return std::nullopt;
}

// `now` added, over an older one of the same row and number, the oldest left out past kMostWritten. False: known already.
inline bool noteWritten(std::vector<Written>& written, const Written& now)
{
    constexpr std::size_t kMostWritten = 100; // a row's factors, times the few numbers its field has of its own
    if (now.held == now.own || ownBefore(written, now.label, now.held) == now.own)
        return false;
    std::erase_if(written, [&](const Written& each) { return each.label == now.label && each.held == now.held; });
    if (written.size() >= kMostWritten)
        written.erase(written.begin());
    written.push_back(now);
    return true;
}

struct Access {
    std::function<bool(std::uintptr_t address, void* out, std::size_t size)> read;
    std::function<bool(std::uintptr_t address, const void* data, std::size_t size)> write;
    std::function<void(const std::string& text)> log;
    // A class loaded by its path ("/Game/.../GE_X.GE_X_C"), 0 if it cannot be; the caller waits for it. Optional: an
    // effect's class given by path is then only found once the game loaded it itself.
    std::function<std::uintptr_t(const Reader& ue, const std::string& path)> loadClass;
};

class Holder {
public:
    explicit Holder(Access access);
    Holder(const Holder&) = delete;
    Holder& operator=(const Holder&) = delete;

    // Replaces what is held. Returns one switch per item, values then effects: the menu points to them,
    // so replaced items are kept allocated. processEventSlot -1: effects cannot be removed, their switches do nothing.
    std::vector<bool*> replace(const std::vector<ManifestValue>& values, const std::vector<ManifestEffect>& effects,
                               int processEventSlot);
    // Starts the thread that holds what is switched on.
    void start();
    // Called on the holder's thread after a game is loaded, with the labels it could not find on the character (a
    // value, or the call that removes an effect) when they differ from the last call: what a game update broke.
    void onMissing(std::function<void(const std::vector<std::string>& labels)> report) { onMissing_ = std::move(report); }
    // What +saved scales wrote in the past sessions, and who keeps it when it changes (the holder's thread). Before start.
    void remember(std::vector<Written> written, std::function<void(const std::vector<Written>&)> keep)
    {
        written_ = std::move(written);
        keepWritten_ = std::move(keep);
    }
    // Runs `job` on the holder's thread at its next pass, once a character is there and ProcessEvent detoured: game
    // functions may be called from it (never from the render thread, which the game thread may be waiting for).
    // Any thread.
    using Job = std::function<void(const Reader& ue, std::uintptr_t pawn)>;
    void run(Job job)
    {
        const std::lock_guard guard(jobsLock_);
        jobs_.push_back(std::move(job));
    }
    // The same before the jobs waiting, between two of them or in a long one's holdMeanwhile: a quick job the player waits
    // for, which a load's catalogs and maps would hold up for half a minute. Any thread.
    void runSoon(Job job)
    {
        const std::lock_guard guard(jobsLock_);
        soon_.push_back(std::move(job));
    }
    // Whether the last pass found no character (a load, a title screen). Any thread; not renewed while nothing is held nor
    // asked (run).
    bool withoutCharacter() const { return withoutCharacter_; }
    // For a job that takes long (a walk of the whole object table): writes the held values when a pass is due, and runs
    // the jobs of runSoon, as the thread does between two jobs. From within a job only.
    void holdMeanwhile(const Reader& ue);
    // Where each item was found on the character: a value's field and its maximum's (0 when held at a number), in the
    // order replace was given them; zeros for one not found yet, and for effects. For the creators' test bench, which
    // lowers a value to see it held. Any thread (waits for the pass in progress).
    struct Where {
        std::uintptr_t value = 0, max = 0;
        std::uintptr_t maxTimes = 0; // a max field "A*B": B's field, the max being A times B; 0 for none
    };
    std::vector<Where> where() const;
    // Holds the game's speed (Unreal's global time dilation, through GameplayStatics.SetGlobalTimeDilation) at what
    // `factor` gives, read at each pass: 1 is normal. Set again after each load, which brings the world back to 1.
    void holdSpeed(std::function<float()> factor)
    {
        const std::lock_guard guard(lock_);
        speed_ = std::move(factor);
    }
    // A game that sets the world's time itself: the speed pinned (see Manifest::pinSpeed).
    void pinSpeed()
    {
        const std::lock_guard guard(lock_);
        pinSpeed_ = true;
    }

private:
    struct Item;
    void loop();
    bool playerChanged(const Reader& ue) const; // a load replaced what the items were found on
    void findItems(const Reader& ue, std::uintptr_t pawn);
    void resolve(const Reader& ue, std::uintptr_t pawn, Item& item);
    void resolveValue(const Reader& ue, std::uintptr_t pawn, Item& item);
    void resolveInExe(Item& item);
    std::uintptr_t followed(Item& item, std::uintptr_t from, const std::vector<std::int32_t>& steps);
    void resolveEffect(const Reader& ue, std::uintptr_t pawn, Item& item);
    bool hook(const Reader& ue); // ProcessEvent detoured once, for the speed, the effects' removal and the jobs
    bool setSpeed(const Reader& ue, std::uintptr_t controller, float speed); // SetGlobalTimeDilation
    void pinWorldTime(const Reader& ue, std::uintptr_t controller, float speed);
    void holdValues(const Reader& ue, std::uintptr_t pawn);
    void holdValue(const Reader& ue, std::uintptr_t pawn, Item& item);
    void writeHeld(const Item& item); // a value switched on
    void note(const Item& item, float held); // a +saved scale's number, about to be written
    bool moved(const Item& item) const;
    bool lives(const Reader& ue, std::uintptr_t object, std::int32_t index) const; // still the object of that index
    void leaveOwner(const Reader& ue, Item& item);
    void followMoved(const Reader& ue, std::uintptr_t pawn, Item& item);
    void keepOwn(Item& item);  // a value with a number, about to be written
    void leaveOff(Item& item); // the same, its switch off
    void giveBack(Item& item);
    bool reads(const Item& item, float value) const;
    void holdAroundOwn(Item& item); // a scale line with own=
    void raise(const Reader& ue, Item& item); // a regen value's pass
    void giveOwed(const Reader& ue, Item& item); // what it owes, by the game's function
    float maxOf(const Item& item) const;      // a float value's max, its max field (times the second, "A*B")
    void removeEffects(const Reader& ue, std::uintptr_t pawn, unsigned tick);
    void grantEffect(const Reader& ue, std::uintptr_t pawn, Item& item, unsigned tick);
    bool takeBackGrant(const Reader& ue, Item& item);

    Access access_;
    mutable std::mutex lock_;
    std::vector<std::unique_ptr<Item>> items_;   // current
    std::vector<std::unique_ptr<Item>> retired_; // replaced, kept for the menu's pointers
    int processEventSlot_ = -1;
    bool changed_ = false;
    std::function<void(const std::vector<std::string>&)> onMissing_;
    std::vector<std::string> lastMissing_;
    // While findItems runs: each owner path followed once ("HeroAttributeSet"), with what it was found on. Most items
    // share a few owners, and each follow walks the object table (0.4 s each: 18 items kept nothing held for 8 s after
    // a load).
    std::unordered_map<std::string, std::pair<std::uintptr_t, std::uintptr_t>> owners_;
    bool caching_ = false;
    // The owner of `path` from the character, through owners_ while findItems runs.
    std::uintptr_t ownerOf(const Reader& ue, std::uintptr_t pawn, const std::string& path, std::uintptr_t* parent);
    std::function<float()> speed_;
    bool pinSpeed_ = false;
    std::atomic<bool> withoutCharacter_ = false;
    bool speedNotTaken_ = false; // said in the log: the game takes no call for now (the holder's thread)
    std::array<float, 2> worldBounds_{0.0001f, 20.0f}; // the world's own time bounds, given back at speed 1
    std::mutex jobsLock_; // apart from lock_, which a pass holds for seconds
    std::vector<Job> jobs_, soon_;
    void runSoonJobs(const Reader& ue); // the holder's thread, from where a job may run
    // The holder's thread only.
    std::vector<Written> written_;
    std::function<void(const std::vector<Written>&)> keepWritten_;
    std::uintptr_t controller_ = 0, pawn_ = 0;         // the player's, as the last pass found them
    std::chrono::steady_clock::time_point heldAt_{};   // when the held values were last written
    bool hooked_ = false;
    bool hookFailed_ = false;                               // the detour cannot be made in this game
    std::chrono::steady_clock::time_point hookRetry_{};      // a detour that may pass is not tried before
    std::uintptr_t statics_ = 0, dilate_ = 0; // GameplayStatics' default object and its SetGlobalTimeDilation
};

} // namespace xm::unreal
