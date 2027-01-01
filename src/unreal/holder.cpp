// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "unreal/holder.hpp"

#include "unreal/reader.hpp"
#include "unreal/calls.hpp"
#include "unreal/map_entry.hpp"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <charconv>
#include <atomic>
#include <cstring>
#include <format>
#include <optional>
#include <thread>

namespace xm::unreal {

namespace {

// The factor or rate chosen on a choice row: the menu's thread writes it.
float chosen(const float* source)
{
    return std::atomic_ref(const_cast<float&>(*source)).load();
}

// Where a value's number is read and written: an attribute's current value, else the field itself.
constexpr std::uintptr_t currentAt(ValueKind kind)
{
    return kind == ValueKind::Gas ? kAttributeCurrentValue : 0;
}

// What a value with a number keeps of its field before the switch goes on: an attribute's base and current values,
// else the field.
constexpr std::uintptr_t keptFrom(ValueKind kind)
{
    return kind == ValueKind::Gas ? kAttributeBaseValue : 0;
}

constexpr std::size_t keptSize(ValueKind kind)
{
    return kind == ValueKind::Gas ? 8 : 4;
}

// A grant's call on its owner (an ability system component): the parameter block filled by name (the effect's class,
// level 1, every stack of a copy), where its return value and its Handle parameter are. Function 0 if the owner lacks it.
struct GrantCall {
    std::uintptr_t function = 0;
    std::vector<std::uint8_t> params;
    std::int32_t returnAt = -1, returnSize = 0, handleAt = -1;
};

} // namespace

// One switch: a value written, or an effect removed. Where it lives is found again after each load.
struct Holder::Item {
    std::optional<ManifestValue> value;
    std::optional<ManifestEffect> effect;
    bool on = false;
    std::uintptr_t parent = 0; // the owner's Outer: the pawn, or the object the owner path leads to
    std::uintptr_t owner = 0;
    std::int32_t ownerIndex = -1; // its InternalIndex: another object may be made at its address
    std::uintptr_t address = 0;  // value: the field (float, int32 or FGameplayAttributeData)
    std::uintptr_t max = 0;      // value: the field to copy, if the manifest names one instead of a number
    float held = 0;              // a scale with own=: what was last written, 0 for nothing
    std::uintptr_t maxTimes = 0; // value: a max field "A*B": B, the max being A times B
    std::uintptr_t function = 0; // effect: the owner's RemoveActiveGameplayEffectBySourceEffect
    // grant: the owner's BP_ApplyGameplayEffectToSelf (returns the copy's handle), GetGameplayEffectCount (returns the
    // count) and RemoveActiveGameplayEffect (takes a handle).
    GrantCall apply, count, removeOne;
    // What the menu applied: on which owner, and the call that removes that copy only (its handle filled in), made
    // apart from the current owner's lookups: a form changed or a load does not lose it. Failed removals are counted.
    std::uintptr_t grantedOn = 0, grantedRemove = 0;
    std::int32_t grantedIndex = -1; // that owner's InternalIndex
    std::vector<std::uint8_t> grantedParams;
    int takeBackFailures = 0;
    // value in a map ("Stats[6]"): where the map keeps its elements, and their address when found. The game may build
    // the map again (a save loaded after the character exists): the elements then move, and are looked for again. The
    // same for a value behind native pointers ("+0x230>+0x5C"): where each pointer is, and what it pointed to.
    struct Watched {
        std::uintptr_t field = 0, data = 0;
    };
    std::vector<Watched> watched; // in the order they are followed: a pointer is compared before those behind it
    std::vector<std::uint8_t> params;
    std::string lastReport; // logged only when it changes: an effect's lookup is retried every 2 s
    std::uintptr_t loadTriedFor = 0; // effect by path: the character its load failed for, not tried again until another
    // value with a number: what the field held before the switch went on, given back when it goes off (the game does
    // not compute a multiplier or a speed again by itself). 8 bytes: an attribute's base and current values.
    std::uintptr_t savedAt = 0;
    std::uint8_t saved[8] = {};
    std::chrono::steady_clock::time_point regenAt; // a regen value: when it was last raised (the holder's thread)
    // A regen by the game's function: the health due not given yet, when it was last called, the function found.
    float regenOwed = 0;
    std::chrono::steady_clock::time_point regenCalled;
    std::uintptr_t regenFunction = 0;

    bool isOn() const { return std::atomic_ref(const_cast<bool&>(on)).load(std::memory_order_relaxed); }
    // Something of ours is still in the game: a number written over its own, an effect applied.
    bool toGiveBack() const { return savedAt || held != 0 || grantedOn; }
    bool ready() const { return value ? address && (max || value->constant) : !params.empty(); }
};

namespace {

constexpr auto kAttachAgain = std::chrono::seconds(5); // the game's object table not made yet: looked for again after this
constexpr DWORD kPassMs = 50;          // a pass: held values written 20 times a second
constexpr DWORD kNoCharacterMs = 2000; // no character yet (menus, loading screen): looked for again after this
constexpr unsigned kEffectPasses = 5;  // effects removed four times a second: each call waits for the game thread
constexpr unsigned kRetryPasses = 40;  // an effect whose class is not loaded yet: looked for every 2 s
constexpr int kTakeBackTries = 10;     // a grant's copy not taken back after this many failed calls: tried more slowly
constexpr int kTakeBackSlowly = 8;     // then one pass in this many (every 2 s), until it is taken back or its owner gone
constexpr float kSameFloat = 1e-4f; // a field reads a number within this share of it
constexpr int kGrantParamsMax = 1 << 16; // a grant call's parameter block, at most: larger is a misread function

// A scale line's number for the slider at `factor`: the field's own value (`saved` before the first write: an attribute's
// base then current value) times it for a "times" line; for a "less" line (a reduction) what gets through, 1 less it,
// times the factor, taken back from 1 (the armor's reduction kept); else the factor plus the line's offset.
float scaled(const ManifestValue& value, float factor, const std::uint8_t* saved)
{
    if (!value.scale->times && !value.scale->less)
        return factor + static_cast<float>(value.scale->offset);
    const std::size_t at = value.kind == ValueKind::Gas ? kAttributeCurrentValue - kAttributeBaseValue : 0;
    float own = 0;
    std::memcpy(&own, saved + at, sizeof own);
    return value.scale->less ? 1 - (1 - own) * factor : own * factor;
}

GrantCall grantCall(const Reader& ue, std::uintptr_t owner, std::uintptr_t effectClass, const char* name)
{
    GrantCall out;
    out.function = owner && effectClass ? ue.findFunction(ue.classOf(owner), name) : 0;
    if (!out.function)
        return out;
    const auto parameters = ue.fields(out.function);
    std::size_t size = 16;
    for (const auto& p : parameters)
        if (p.offset >= 0 && p.size >= 0 && p.offset + p.size <= kGrantParamsMax)
            size = std::max(size, static_cast<std::size_t>(p.offset + p.size));
    out.params.assign(size, 0);
    for (const auto& p : parameters) {
        if (p.offset < 0 || p.size <= 0 || static_cast<std::size_t>(p.offset + p.size) > out.params.size())
            continue;
        if ((p.name == "GameplayEffectClass" || p.name == "SourceGameplayEffect") && p.size == 8)
            std::memcpy(out.params.data() + p.offset, &effectClass, 8);
        else if (p.name == "Level" && p.size == 4) {
            const float level = 1.0f;
            std::memcpy(out.params.data() + p.offset, &level, 4);
        } else if (p.name == "StacksToRemove" && p.size == 4)
            std::memset(out.params.data() + p.offset, 0xFF, 4); // -1: every stack of that copy
        else if (p.name == "Handle")
            out.handleAt = p.offset;
        else if (p.flags & kReturnParm) {
            out.returnAt = p.offset;
            out.returnSize = p.size;
        }
    }
    return out;
}

std::uint32_t flagBits(const ManifestValue& value)
{
    return static_cast<std::uint32_t>(*value.constant);
}

// Those `bits` of the 4 bytes there set as in `to`, the others left as the game has them.
void writeFlag(const Access& access, std::uintptr_t address, std::uint32_t bits, std::uint32_t to)
{
    std::uint32_t now = 0;
    if (!access.read(address, &now, sizeof now) || (now & bits) == to)
        return;
    now = (now & ~bits) | to;
    access.write(address, &now, sizeof now);
}

// A value's number written: an attribute's base value too, otherwise the game computes the current one again.
void writeNumber(const Access& access, std::uintptr_t address, ValueKind kind, float number)
{
    if (kind == ValueKind::Gas)
        access.write(address + kAttributeBaseValue, &number, 4);
    access.write(address + currentAt(kind), &number, 4);
}

// "+0x1A4" on the owner, "MaxHealth+0x54" in one of its fields (the "+0x" at `plus`): the place, 0 when the field
// or the number cannot be read.
std::uintptr_t offsetPlace(const Reader& ue, std::uintptr_t owner, std::uintptr_t structure, const std::string& name,
                           std::size_t plus)
{
    std::uintptr_t extra = 0;
    const char* digits = name.data() + plus + 3;
    const char* end = name.data() + name.size();
    if (const auto [stop, failure] = std::from_chars(digits, end, extra, 16); failure != std::errc{} || stop != end)
        return 0;
    const std::int32_t offset = plus == 0 ? 0 : ue.offsetOf(structure, name.substr(0, plus));
    return offset >= 0 ? owner + static_cast<std::uintptr_t>(offset) + extra : 0;
}

void report(const Access& access, std::string& last, std::string text)
{
    if (text != last)
        access.log(text);
    last = std::move(text);
}

} // namespace

Holder::Holder(Access access) : access_(std::move(access)) {}

std::vector<bool*> Holder::replace(const std::vector<ManifestValue>& values, const std::vector<ManifestEffect>& effects,
                                   int processEventSlot)
{
    const std::lock_guard guard(lock_);
    for (auto& item : items_)
        retired_.push_back(std::move(item));
    items_.clear();
    for (const ManifestValue& value : values) {
        auto item = std::make_unique<Item>();
        item->value = value;
        items_.push_back(std::move(item));
    }
    for (const ManifestEffect& effect : effects) {
        auto item = std::make_unique<Item>();
        item->effect = effect;
        items_.push_back(std::move(item));
    }
    processEventSlot_ = processEventSlot;
    changed_ = true;
    std::vector<bool*> switches;
    for (const auto& item : items_)
        switches.push_back(&item->on);
    return switches;
}

// Finds an item on the character by name: a value's field, an effect's removal call. Slow (whole object table): after a
// load, after a replace, for a map the game built again, and every 2 s for an effect whose class is not loaded yet
// (loaded with its first use).
void Holder::resolve(const Reader& ue, std::uintptr_t pawn, Item& item)
{
    if (item.value)
        resolveValue(ue, pawn, item);
    else
        resolveEffect(ue, pawn, item);
    item.ownerIndex = indexOf(access_.read, item.owner);
}

bool Holder::lives(const Reader& ue, std::uintptr_t object, std::int32_t index) const
{
    return ue.itemOf(object) && indexOf(access_.read, object) == index;
}

// Where the steps lead from `from`, a pointer followed at each but the last; 0 when one is null. Each pointer is watched
// from now on, even null: the game may free what it points to and make another.
std::uintptr_t Holder::followed(Item& item, std::uintptr_t from, const std::vector<std::int32_t>& steps)
{
    for (std::size_t i = 0; from && i + 1 < steps.size(); ++i) {
        const std::uintptr_t field = from + static_cast<std::uintptr_t>(steps[i]);
        from = 0;
        access_.read(field, &from, sizeof from);
        item.watched.push_back({field, from});
    }
    return from ? from + static_cast<std::uintptr_t>(steps.back()) : 0;
}

// A value in what the executable's own pointers lead to: no owner, no character.
void Holder::resolveInExe(Item& item)
{
    const ManifestValue& value = *item.value;
    const auto steps = exePath(value.field); // checked by the manifest's reader
    item.address = steps ? followed(item, reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr)), *steps) : 0;
    report(access_, item.lastReport, std::format("{} {} in the executable ({})", value.label, item.address ? "found" : "not found", value.field));
}

// A value: its field on the owner the manifest names, and the field (or map entry) of its maximum.
void Holder::resolveValue(const Reader& ue, std::uintptr_t pawn, Item& item)
{
    const ManifestValue& value = *item.value;
    item.watched.clear(); // nothing watched until found again (the owner may be gone)
    item.regenFunction = 0; // its owner's class may have been loaded again
    if (value.inExe()) {
        resolveInExe(item);
        return;
    }
    item.owner = ownerOf(ue, pawn, value.owner, &item.parent);
    const std::uintptr_t structure = ue.classOf(item.owner);
    // A field, an entry of a map field ("Stats[6]"), or a place the engine does not describe: "+0x1A4" on the owner,
    // "MaxHealth+0x54" in a field (an open-world game keeps its health out of reflection), "+0x230>+0x5C" behind a
    // native pointer of the owner's. An update moves those: the manifest's build line tells it.
    const auto address = [&](const std::string& name) -> std::uintptr_t {
        if (!item.owner || name.empty())
            return 0;
        if (name.contains('>')) {
            const auto steps = offsetSteps(name);
            // Past the owner's end, another object's memory: the character ("-") may be of a class without that place.
            if (!steps || !pointerAt(access_.read, item.owner, ue.structSize(structure), steps->front()))
                return 0;
            return followed(item, item.owner, *steps);
        }
        if (const auto plus = name.find("+0x"); plus != std::string::npos)
            return offsetPlace(ue, item.owner, structure, name, plus);
        const auto open = name.find('[');
        if (open == std::string::npos || !name.ends_with(']')) {
            const std::int32_t offset = ue.offsetOf(structure, name);
            return offset >= 0 ? item.owner + static_cast<std::uintptr_t>(offset) : 0;
        }
        const std::int32_t offset = ue.offsetOf(structure, name.substr(0, open));
        int key = 0;
        const char* digits = name.data() + open + 1;
        const char* close = name.data() + name.size() - 1;
        if (const auto [end, failure] = std::from_chars(digits, close, key); offset < 0 || failure != std::errc{} || end != close)
            return 0; // no such field, or "Stats[Str]": not a key
        const std::uintptr_t field = item.owner + static_cast<std::uintptr_t>(offset);
        std::uintptr_t data = 0;
        const std::uintptr_t entry = xm::unreal::mapEntry(access_.read, field, key, data);
        // Watched from now on, even empty: a map built again moves its elements.
        item.watched.push_back({field, data});
        return entry;
    };
    item.address = address(value.field);
    item.max = address(value.maxField);
    item.maxTimes = value.maxTimes.empty() ? 0 : address(value.maxTimes);
    if (!value.maxTimes.empty() && !item.maxTimes)
        item.max = 0; // half of a max "A*B" found: not ready
    report(access_, item.lastReport, item.ready() ? std::format("{} found on {}", value.label, value.owner)
                                                  : std::format("{} not found ({} {})", value.label, value.owner, value.field));
}

// An effect: the owner's RemoveActiveGameplayEffectBySourceEffect, its parameters filled with the effect's class (once
// loaded) and every stack.
void Holder::resolveEffect(const Reader& ue, std::uintptr_t pawn, Item& item)
{
    const ManifestEffect& effect = *item.effect;
    item.owner = ownerOf(ue, pawn, effect.owner, &item.parent);
    // A class given by its path ("/Game/.../GE_X.GE_X_C") is found by its name after the last dot, or loaded while the
    // switch is on: a debug effect the game never loads by itself.
    const bool byPath = effect.effectClass.starts_with('/');
    const std::string name = byPath ? effect.effectClass.substr(effect.effectClass.rfind('.') + 1) : effect.effectClass;
    std::uintptr_t effectClass = ue.findClass(name);
    if (!effectClass && byPath && item.on && access_.loadClass && item.loadTriedFor != pawn) {
        // Kept for the session: the items hold its address, and nothing of the game's refers to it once taken off.
        effectClass = access_.loadClass(ue, effect.effectClass);
        if (effectClass)
            calls::keep(ue, effectClass);
        item.loadTriedFor = effectClass ? 0 : pawn; // a load failed: tried again after the next load of a save
        access_.log(std::format("{}: {} {}", effect.label, effect.effectClass, effectClass ? "loaded" : "could not be loaded"));
    }
    item.function = item.owner ? ue.findFunction(ue.classOf(item.owner), "RemoveActiveGameplayEffectBySourceEffect") : 0;
    item.params.clear();
    if (item.function && effectClass) {
        const auto parameters = ue.fields(item.function);
        std::size_t size = 16;
        bool readable = true;
        for (const auto& p : parameters) {
            readable &= p.offset >= 0 && p.size >= 0 && static_cast<std::int64_t>(p.offset) + p.size <= (1 << 20);
            if (readable)
                size = std::max(size, static_cast<std::size_t>(p.offset + p.size));
        }
        if (readable)
            item.params.assign(size, 0);
        for (const auto& p : readable ? parameters : decltype(parameters){}) {
            if (p.name == "GameplayEffect")
                std::memcpy(item.params.data() + p.offset, &effectClass, 8);
            else if (p.name == "StacksToRemove")
                std::memset(item.params.data() + p.offset, 0xFF, 4); // -1: all of them
        }
    }
    if (effect.grant) {
        item.apply = grantCall(ue, item.owner, effectClass, "BP_ApplyGameplayEffectToSelf");
        item.count = grantCall(ue, item.owner, effectClass, "GetGameplayEffectCount");
        item.removeOne = grantCall(ue, item.owner, effectClass, "RemoveActiveGameplayEffect");
        // Ready with what applies it and takes that copy back; the removal of every copy (params) is not used by a grant.
        const bool ready = item.apply.function && item.apply.returnAt >= 0 && item.removeOne.function && item.removeOne.handleAt >= 0 &&
                           static_cast<std::size_t>(item.removeOne.handleAt + item.apply.returnSize) <= item.removeOne.params.size();
        item.params.assign(ready ? 1 : 0, 0); // what ready() and the passes look at
    }
    report(access_, item.lastReport, !item.params.empty()
               ? std::format("{} found: {} on {}", effect.label, effect.effectClass, effect.owner)
               : std::format("{} not found yet ({} {})", effect.label, effect.owner, effect.effectClass));
}

bool Holder::hook(const Reader& ue)
{
    const auto now = std::chrono::steady_clock::now();
    if (hooked_ || hookFailed_ || now < hookRetry_)
        return hooked_;
    const std::string result = calls::install(ue, processEventSlot_);
    access_.log(result.empty() ? "ProcessEvent already detoured" : result);
    hooked_ = !result.starts_with("error");
    // Each try suspends the game's threads: one that may pass later waits 2 s, one that cannot is not tried again.
    if (!hooked_ && calls::retryable(result))
        hookRetry_ = now + std::chrono::seconds(2);
    else if (!hooked_)
        hookFailed_ = true;
    return hooked_;
}

// A game that sets the world's time itself: the world's bounds (AWorldSettings::SetTimeDilation clamps to them) set to
// the speed, so that whatever the game asks, the world runs at it; back to what they were at 1. The world settings of
// the controller's level: a new one after each load, when the speed is applied again.
void Holder::pinWorldTime(const Reader& ue, std::uintptr_t controller, float speed)
{
    const std::uintptr_t level = ue.outerOf(controller);
    const std::int32_t settingsAt = level ? ue.offsetOf(ue.classOf(level), "WorldSettings") : -1;
    std::uintptr_t settings = 0;
    if (settingsAt >= 0)
        access_.read(level + static_cast<std::uintptr_t>(settingsAt), &settings, 8);
    const std::int32_t minAt = settings ? ue.offsetOf(ue.classOf(settings), "MinGlobalTimeDilation") : -1;
    const std::int32_t maxAt = settings ? ue.offsetOf(ue.classOf(settings), "MaxGlobalTimeDilation") : -1;
    if (minAt < 0 || maxAt < 0) {
        access_.log("game speed: no world settings to pin");
        return;
    }
    float bounds[2] = {};
    access_.read(settings + static_cast<std::uintptr_t>(minAt), &bounds[0], 4);
    access_.read(settings + static_cast<std::uintptr_t>(maxAt), &bounds[1], 4);
    if (bounds[0] != bounds[1]) // not pinned yet: the game's own, to give back
        worldBounds_ = {bounds[0], bounds[1]};
    const float low = speed == 1.0f ? worldBounds_[0] : speed, high = speed == 1.0f ? worldBounds_[1] : speed;
    access_.write(settings + static_cast<std::uintptr_t>(minAt), &low, 4);
    access_.write(settings + static_cast<std::uintptr_t>(maxAt), &high, 4);
}

// False when the game took none of the call (its thread held for a while, or not detoured yet): to be asked again.
bool Holder::setSpeed(const Reader& ue, std::uintptr_t controller, float speed)
{
    if (!dilate_) { // one walk, by name: by class, the first pause took 2.3 s in one game
        statics_ = ue.defaultObject("GameplayStatics");
        dilate_ = statics_ ? ue.findFunction(ue.classOf(statics_), "SetGlobalTimeDilation") : 0;
    }
    constexpr std::size_t kParams = 16;      // its parameters: a world object and a float
    constexpr std::int32_t kParamsMost = 256; // a parameter past this is a misread
    std::vector<std::uint8_t> params(kParams, 0);
    for (const auto& p : dilate_ ? ue.fields(dilate_) : decltype(ue.fields(dilate_)){}) {
        if (p.offset < 0 || p.size <= 0 || p.offset + p.size > kParamsMost)
            continue;
        params.resize(std::max(params.size(), static_cast<std::size_t>(p.offset + p.size)));
        if (p.name == "WorldContextObject")
            std::memcpy(params.data() + p.offset, &controller, 8);
        else if (p.name == "TimeDilation")
            std::memcpy(params.data() + p.offset, &speed, 4);
    }
    const bool callable = dilate_ && statics_ && processEventSlot_ >= 0;
    const bool hooked = callable && hook(ue);
    if (pinSpeed_ && (hooked || !callable || hookFailed_)) // not at each try of the detour
        pinWorldTime(ue, controller, speed);
    const std::string failed = !dilate_ || !statics_ ? "SetGlobalTimeDilation not found"
                               : !callable             ? "no ProcessEvent slot"
                               : !hooked               ? "ProcessEvent cannot be detoured"
                                                       : calls::call(statics_, dilate_, params.data());
    const bool taken = callable && !hooked ? hookFailed_ : !calls::notTaken(failed); // the detour is tried again in a moment
    if (taken || !std::exchange(speedNotTaken_, true)) // said once, not at each try
        access_.log(failed.empty() ? std::format("game speed: x{}", speed) : "game speed: " + failed);
    if (taken)
        speedNotTaken_ = false;
    return taken;
}

// A float or an attribute's max: its max field's (current) value, times the second one's for a max "A*B".
float Holder::maxOf(const Item& item) const
{
    const std::uintptr_t at = currentAt(item.value->kind);
    float max = 0, times = 1;
    access_.read(item.max + at, &max, 4);
    if (item.maxTimes)
        access_.read(item.maxTimes + at, &times, 4);
    return max * times;
}

// The health a regen value owes, given through the game's own function (`by`); still owed when the call fails.
void Holder::giveOwed(const Reader& ue, Item& item)
{
    const ManifestValue& value = *item.value;
    if (processEventSlot_ < 0 || !hook(ue)) {
        report(access_, item.lastReport, value.label + ": no ProcessEvent slot, the game's function cannot be called");
        return;
    }
    if (!item.regenFunction && !(item.regenFunction = calls::findFunction(ue, ue.classOf(item.owner), value.regenBy))) {
        report(access_, item.lastReport, std::format("{}: no {} on its owner", value.label, value.regenBy));
        return;
    }
    std::vector<std::string> args = value.regenArgs;
    std::ranges::replace(args, std::string(kRegenAmount), std::format("{}", item.regenOwed));
    std::vector<std::uint8_t> params;
    std::string failed = calls::fillParams(ue, access_.read, item.regenFunction, args, params);
    if (failed.empty())
        failed = calls::call(item.owner, item.regenFunction, params.data());
    if (!failed.empty()) {
        report(access_, item.lastReport, std::format("{}: {} {}", value.label, value.regenBy, failed));
        return;
    }
    item.regenOwed = 0;
}

// A regen value raised toward its max by the time gone since its last pass: a float, or an attribute's current value and
// its base, or (`by`) the game's own function given the health due once a second. Left alone full, or at 0 (a death is
// the game's).
void Holder::raise(const Reader& ue, Item& item)
{
    // A pass may wait about 2 s for the game's thread (a grant's calls, seen 2026-12-08): counted whole; longer (a load)
    // counts as this much.
    constexpr auto kLongestStep = std::chrono::seconds(5);
    const ManifestValue& value = *item.value;
    const auto now = std::chrono::steady_clock::now();
    const float seconds = item.regenAt == std::chrono::steady_clock::time_point{} // its first pass: nothing yet
                              ? 0.0f
                              : std::chrono::duration<float>(std::min<std::chrono::steady_clock::duration>(
                                    now - item.regenAt, kLongestStep)).count();
    item.regenAt = now;
    const float percent = value.regen.size() > 1 && value.source ? chosen(value.source)
                                                                 : static_cast<float>(value.regen.front());
    const float rate = percent / 100.0f * seconds; // of the max
    const std::uintptr_t current = item.address + currentAt(value.kind);
    float have = 0;
    access_.read(current, &have, 4);
    const float max = maxOf(item);
    if (have >= max || have <= 0) {
        item.regenOwed = 0;
        return;
    }
    if (!value.regenBy.empty()) {
        constexpr auto kCallEvery = std::chrono::seconds(1); // each call waits for the game's thread
        item.regenOwed += max * rate;
        if (now - item.regenCalled < kCallEvery)
            return;
        item.regenCalled = now;
        giveOwed(ue, item);
        return;
    }
    writeNumber(access_, item.address, value.kind, std::min(max, have + max * rate));
}

// Whether the item's float reads `value`.
bool Holder::reads(const Item& item, float value) const
{
    float now = 0;
    return access_.read(item.address, &now, 4) && std::abs(now - value) < kSameFloat * std::max(1.0f, std::abs(value));
}

// A scale with own=: its field held at the game's own number times the factor while on, written only while the field
// reads the game's number or the last one written (the game may set others for a moment: a plunge's gravity).
void Holder::holdAroundOwn(Item& item)
{
    const float own = *item.value->scale->own;
    if (!item.ready())
        return;
    const float held = item.isOn() ? own * chosen(item.value->source) : own;
    if (reads(item, own) || (item.held != 0 && reads(item, item.held))) {
        if (held != own || item.held != 0)
            access_.write(item.address, &held, 4);
        item.held = held != own ? held : 0;
    } else if (!item.isOn()) {
        item.held = 0; // the game wrote its own over it: nothing left to give back
    }
}

// What the field of a value with a number holds before the switch writes it: another character, or a field found again.
// With another row's number there already, the game's own is the one that row kept.
void Holder::keepOwn(Item& item)
{
    const ManifestValue& value = *item.value;
    item.savedAt = item.address;
    if (const Item* const other = sharing(items_, item))
        std::memcpy(item.saved, other->saved, sizeof item.saved);
    else
        access_.read(item.address + keptFrom(value.kind), item.saved, keptSize(value.kind));
    if (value.off) // what it holds may be this switch's own number, out of a save
        std::memcpy(item.saved, &*value.off, sizeof *value.off);
    if (value.saved) {
        float now = 0;
        std::memcpy(&now, item.saved, sizeof now);
        if (const auto own = ownBefore(written_, value.label, now))
            std::memcpy(item.saved, &*own, sizeof *own);
    }
}

// A value with a number while its switch is off: its own given back once, and its off= number written whenever the field
// holds the switch's (a save made with it on, loaded with it off); a +saved scale's own too, when it holds a number it
// wrote. Not while another row holds the field: its number stays.
void Holder::leaveOff(Item& item)
{
    const ManifestValue& value = *item.value;
    if (item.savedAt) {
        giveBack(item);
        return;
    }
    if (!item.ready() || sharing(items_, item))
        return;
    if (value.off && reads(item, static_cast<float>(*value.constant)))
        access_.write(item.address, &*value.off, sizeof *value.off);
    float now = 0;
    if (!value.saved || !access_.read(item.address, &now, sizeof now))
        return;
    if (const auto own = ownBefore(written_, value.label, now))
        access_.write(item.address, &*own, sizeof *own);
}

void Holder::note(const Item& item, float held)
{
    float own = 0;
    std::memcpy(&own, item.saved, sizeof own);
    if (noteWritten(written_, {item.value->label, own, held}) && keepWritten_)
        keepWritten_(written_);
}

// A value with a number switched off: its field given what it held before (a multiplier, a speed); left to the other row
// still holding it, which gives it back in its turn.
void Holder::giveBack(Item& item)
{
    if (std::exchange(item.savedAt, 0) != item.address)
        return; // kept from a field no longer this one
    if (sharing(items_, item))
        return;
    const ManifestValue& value = *item.value;
    if (value.kind == ValueKind::Flag) { // its bits only: the others stay as the game has them now
        std::uint32_t was = 0;
        std::memcpy(&was, item.saved, sizeof was);
        writeFlag(access_, item.address, flagBits(value), was & flagBits(value));
        return;
    }
    // shortcut: a change the game made to the field while the switch was on is lost; fine for the multipliers
    // and speeds such lines hold.
    access_.write(item.address + keptFrom(value.kind), item.saved, keptSize(value.kind));
}

// What a value switched on holds, written: a flag's bits, else its factor's number, its own or its maximum.
void Holder::writeHeld(const Item& item)
{
    const ManifestValue& value = *item.value;
    if (value.kind == ValueKind::Flag) {
        writeFlag(access_, item.address, flagBits(value), flagBits(value));
        return;
    }
    if (value.kind == ValueKind::Int32) {
        std::int32_t held = static_cast<std::int32_t>(value.constant.value_or(0));
        if (!value.constant)
            access_.read(item.max, &held, 4);
        access_.write(item.address, &held, 4);
        return;
    }
    const float held = value.source ? scaled(value, chosen(value.source), item.saved)
                       : value.constant ? static_cast<float>(*value.constant)
                                      : maxOf(item);
    if (value.saved)
        note(item, held);
    writeNumber(access_, item.address, value.kind, held);
}

// Whether a map its field is in was rebuilt, or a native pointer on the way to it changed.
bool Holder::moved(const Item& item) const
{
    return std::ranges::any_of(item.watched, [this](const Item::Watched& pointer) {
        std::uintptr_t data = 0;
        access_.read(pointer.field, &data, sizeof data);
        return data != pointer.data;
    });
}

// The character the value was found on given its own number back before another is looked at (a form, a party member):
// come back to, the number held there would be taken for its own, and multiplied again.
void Holder::leaveOwner(const Reader& ue, Item& item)
{
    if (!item.value || !item.owner)
        return;
    if (!lives(ue, item.owner, item.ownerIndex) || moved(item)) { // freed: nothing to give back
        item.savedAt = 0;
        item.held = 0;
        return;
    }
    if (item.savedAt)
        giveBack(item);
    if (item.held != 0 && reads(item, item.held)) {
        const float own = *item.value->scale->own;
        access_.write(item.address, &own, sizeof own);
    }
    item.held = 0;
}

// A value behind a map the game rebuilt, or a native pointer that changed: found again.
void Holder::followMoved(const Reader& ue, std::uintptr_t pawn, Item& item)
{
    if (!moved(item))
        return;
    item.lastReport.clear(); // say where it is found again
    resolve(ue, pawn, item);
}

// The values switched on: the maximum, or the number, written into each. An attribute of the Gameplay Ability System
// has a base value and a current value: both, otherwise the game recomputes the current one.
void Holder::holdValues(const Reader& ue, std::uintptr_t pawn)
{
    heldAt_ = std::chrono::steady_clock::now();
    for (const auto& item : items_)
        if (item->value)
            holdValue(ue, pawn, *item);
}

void Holder::holdValue(const Reader& ue, std::uintptr_t pawn, Item& item)
{
    const ManifestValue& value = *item.value;
    followMoved(ue, pawn, item); // before any write, one giving back a number too: the old place may be freed memory
    if (value.scale && value.scale->own) {
        holdAroundOwn(item);
        return;
    }
    if (!item.isOn()) {
        if (value.constant)
            leaveOff(item);
        item.regenAt = {}; // a regen switched on again starts from then, owing nothing
        item.regenOwed = 0;
        return;
    }
    if (!item.ready())
        return;
    if (value.constant && !value.clear && item.savedAt != item.address)
        keepOwn(item);
    if (!value.regen.empty())
        raise(ue, item);
    else if (!value.scale || !sharing(items_, item, true)) // a switch holds that field too (Invincible over Damage taken):
        writeHeld(item);                                   // it wins, whatever the lines' order
}

// The effects switched on, removed through the game's own function (four times a second: each call waits for the game
// thread); one whose class was not loaded yet is looked for again every kRetryPasses passes.
void Holder::removeEffects(const Reader& ue, std::uintptr_t pawn, unsigned tick)
{
    for (const auto& item : retired_) // a replaced manifest's grants: their copies taken back
        takeBackGrant(ue, *item);
    for (const auto& item : items_) {
        if (item->effect && item->effect->grant) {
            grantEffect(ue, pawn, *item, tick);
            continue;
        }
        if (!item->effect || !item->isOn())
            continue;
        if (item->params.empty()) {
            if (tick % kRetryPasses == 0)
                resolve(ue, pawn, *item);
            continue;
        }
        if (processEventSlot_ < 0) {
            report(access_, item->lastReport, item->effect->label + ": no ProcessEvent slot, cannot remove effects");
            continue;
        }
        if (!hook(ue))
            continue; // tried again later, or never if it cannot be done (hook says so once in the log)
        std::vector<std::uint8_t> params = item->params; // the call may write into them
        if (const std::string failed = calls::call(item->owner, item->function, params.data()); !failed.empty())
            report(access_, item->lastReport, std::format("{}: {}", item->effect->label, failed));
    }
}

// The menu's own copy of a grant taken back: once the switch is off, or before another owner gets one (a form changed,
// a load). Forgotten once removed or once that owner is gone, never before: after kTakeBackTries failed calls, tried
// again more slowly (logged once). False while it is still to be taken back.
bool Holder::takeBackGrant(const Reader& ue, Item& item)
{
    if (!item.grantedOn)
        return true;
    if (!lives(ue, item.grantedOn, item.grantedIndex)) { // gone, or another at its address
        item.grantedOn = 0;
        return true;
    }
    if (item.takeBackFailures >= kTakeBackTries && ++item.takeBackFailures % kTakeBackSlowly != 0)
        return false;
    if (!hook(ue))
        return false;
    std::vector<std::uint8_t> params = item.grantedParams;
    if (const std::string failed = calls::call(item.grantedOn, item.grantedRemove, params.data()); !failed.empty()) {
        if (item.takeBackFailures < kTakeBackTries) {
            access_.log(std::format("{}: {}", item.effect->label, failed));
            if (++item.takeBackFailures == kTakeBackTries)
                access_.log(item.effect->label + ": not taken back yet, tried again every 2 s");
        }
        return false;
    }
    item.grantedOn = 0;
    item.takeBackFailures = 0;
    return true;
}

// A grant line: its effect applied while the switch is on, when the owner has none (checked every 2 s: the game removes
// effects at death, a load makes another owner); removed from the owner it was applied on once the switch is off.
void Holder::grantEffect(const Reader& ue, std::uintptr_t pawn, Item& item, unsigned tick)
{
    if (!item.isOn()) {
        takeBackGrant(ue, item);
        return;
    }
    if (item.grantedOn && (item.grantedOn != item.owner || item.grantedIndex != item.ownerIndex) && !takeBackGrant(ue, item))
        return; // the old owner's copy first, even while the new owner is not found yet
    if (item.params.empty()) {
        if (tick % kRetryPasses == 0)
            resolve(ue, pawn, item);
        return;
    }
    // Looked at every 2 s: the game may have one already (its own: left alone, and not counted as the menu's), or may
    // have taken the menu's away (a death). Without a count, applied once per owner.
    const bool counted = item.count.function && item.count.returnAt >= 0;
    if (tick % kRetryPasses != 0 || (item.grantedOn == item.owner && !counted))
        return;
    if (!hook(ue))
        return;
    if (counted) {
        std::vector<std::uint8_t> params = item.count.params;
        std::int32_t held = 0;
        if (!calls::call(item.owner, item.count.function, params.data()).empty())
            return; // not known: nothing applied on a guess
        std::memcpy(&held, params.data() + item.count.returnAt, 4);
        if (held > 0)
            return;
        item.grantedOn = 0; // the game took the menu's away
    }
    std::vector<std::uint8_t> params = item.apply.params;
    if (const std::string failed = calls::call(item.owner, item.apply.function, params.data()); !failed.empty()) {
        report(access_, item.lastReport, std::format("{}: {}", item.effect->label, failed));
        return;
    }
    item.grantedOn = item.owner;
    item.grantedIndex = item.ownerIndex;
    item.grantedRemove = item.removeOne.function;
    item.grantedParams = item.removeOne.params; // with the handle of the copy just applied
    std::memcpy(item.grantedParams.data() + item.removeOne.handleAt, params.data() + item.apply.returnAt,
                static_cast<std::size_t>(item.apply.returnSize));
}

// A new character: every item looked for on it, and what it lacks reported when that changed. An effect whose class is
// not loaded yet comes later; one whose owner or removal call is absent will not.
std::uintptr_t Holder::ownerOf(const Reader& ue, std::uintptr_t pawn, const std::string& path, std::uintptr_t* parent)
{
    if (path == "-") { // the character itself
        *parent = ue.outerOf(pawn);
        return pawn;
    }
    if (!caching_)
        return ue.follow(pawn, path, parent);
    auto [found, fresh] = owners_.try_emplace(path);
    if (fresh)
        found->second.first = ue.follow(pawn, path, &found->second.second);
    *parent = found->second.second;
    return found->second.first;
}

void Holder::findItems(const Reader& ue, std::uintptr_t pawn)
{
    for (const auto& item : items_)
        leaveOwner(ue, *item);
    owners_.clear();
    caching_ = true;
    for (const auto& item : items_)
        resolve(ue, pawn, *item);
    caching_ = false;
    access_.log(std::format("items looked for on {}: {} owner(s), {} item(s)", ue.nameOf(pawn), owners_.size(), items_.size()));
    owners_.clear();
    std::vector<std::string> missing;
    for (const auto& item : items_)
        if (item->value ? !item->ready() : !item->owner || !item->function)
            missing.push_back(item->value ? item->value->label : item->effect->label);
    if (onMissing_ && missing != lastMissing_)
        onMissing_(missing);
    lastMissing_ = std::move(missing);
}

std::vector<Holder::Where> Holder::where() const
{
    const std::lock_guard guard(lock_);
    std::vector<Where> found;
    for (const auto& item : items_)
        found.push_back(item->value && item->ready() ? Where{item->address, item->max, item->maxTimes} : Where{});
    return found;
}

void Holder::start()
{
    std::thread([this] { loop(); }).detach();
}

// A load replaces the player: one read of the controller's Pawn field tells, and each owner must still belong to what it
// was found on. All must still be in the object table (stillPlays): every switch kept writing into the character that was
// unloaded.
bool Holder::playerChanged(const Reader& ue) const
{
    return !ue.stillPlays(controller_, pawn_) ||
           std::ranges::any_of(items_, [&](const auto& item) {
               return item->owner && (!lives(ue, item->owner, item->ownerIndex) || ue.outerOf(item->owner) != item->parent);
           });
}

void Holder::runSoonJobs(const Reader& ue)
{
    std::vector<Job> jobs;
    {
        const std::lock_guard waiting(jobsLock_);
        if (soon_.empty() || playerChanged(ue)) // a load during the job before: left for the next pass, with its character
            return;
        jobs.swap(soon_);
    }
    for (const Job& job : jobs)
        job(ue, pawn_);
}

void Holder::holdMeanwhile(const Reader& ue)
{
    if (std::chrono::steady_clock::now() - heldAt_ >= std::chrono::milliseconds(kPassMs) && !playerChanged(ue)) {
        holdValues(ue, pawn_);
        runSoonJobs(ue);
    }
}

void Holder::loop()
{
    std::optional<Reader> ue;
    unsigned tick = 0;
    bool checked = false; // what the manifest names was looked for once, to report what this game version lacks
    float appliedSpeed = 1.0f; // what the world was last set to
    std::chrono::steady_clock::time_point attachAgain{}; // no other look for the object table before
    bool speedAgain = false;   // given once more: another character, maybe in another world at its own speed, or a call not taken
    for (;; Sleep(kPassMs)) {
        const std::lock_guard guard(lock_);
        const float wantedSpeed = speed_ ? speed_() : 1.0f;
        std::vector<Job> jobs;
        bool soon = false;
        {
            const std::lock_guard waiting(jobsLock_);
            jobs.swap(jobs_);
            soon = !soon_.empty();
        }
        // Kept for a later pass, before those asked since: a request lost would never be asked again (who asks one waits
        // for its answer before the next).
        const auto keepJobs = [&] {
            const std::lock_guard waiting(jobsLock_);
            jobs_.insert(jobs_.begin(), std::make_move_iterator(jobs.begin()), std::make_move_iterator(jobs.end()));
        };
        // Idle when nothing is on, once every item was found: one reported missing (a title screen's character has none)
        // is looked for again at each new character, so that it is given back. A speed other than 1 keeps watching loads.
        // Not idle after a replace either: its items are looked for first. Nor with an off= or a +saved line: any load may
        // bring its number back. Nor before what the last switch turned off held is given back.
        if (checked && !changed_ && lastMissing_.empty() && wantedSpeed == 1.0f && appliedSpeed == 1.0f && !speedAgain && jobs.empty() && !soon &&
            std::ranges::none_of(items_, [](const auto& item) { return item->isOn() || item->toGiveBack() || (item->value && (item->value->off || item->value->saved)); }) &&
            std::ranges::none_of(retired_, [](const auto& item) { return item->grantedOn != 0; }))
            continue;
        if (!ue) { // no Sleep here: lock_ is held, and the menu draws with it
            const auto now = std::chrono::steady_clock::now();
            if (now >= attachAgain)
                ue = attach(access_.read, reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr)));
            if (!ue) {
                keepJobs();
                if (attachAgain == std::chrono::steady_clock::time_point{})
                    access_.log("no Unreal object table found yet: nothing can be held until it is");
                if (now >= attachAgain)
                    attachAgain = now + kAttachAgain;
                continue;
            }
        }

        if (changed_ || playerChanged(*ue)) {
            changed_ = false;
            controller_ = ue->playerController();
            pawn_ = ue->pawnOf(controller_);
            withoutCharacter_ = !pawn_;
            if (!pawn_) {
                keepJobs(); // for the next character
                Sleep(kNoCharacterMs);
                changed_ = true;
                continue;
            }
            speedAgain = speedAgain || appliedSpeed != 1.0f; // one the game did not take is still owed
            findItems(*ue, pawn_);
            checked = true;
        }

        holdValues(*ue, pawn_);

        // What the menu asked (teleports): run now, with the character of now.
        if (!jobs.empty() || soon) {
            if (processEventSlot_ >= 0 && hook(*ue)) {
                runSoonJobs(*ue);
                for (const Job& job : jobs) {
                    job(*ue, pawn_);
                    runSoonJobs(*ue);
                }
            } else if (processEventSlot_ >= 0 && !hookFailed_)
                keepJobs(); // the detour is tried again in a moment
            else {
                const std::lock_guard waiting(jobsLock_);
                soon_.clear(); // dropped as the others are: kept, they would be said again at each pass
                access_.log("a request needs game functions, which cannot be called here");
            }
        }

        // The game's speed: one call when it changes, and after a load; a failure is logged, not retried, but for a game
        // that took none of the call: the menu closing as a travel starts would leave the world paused.
        if (wantedSpeed != appliedSpeed || speedAgain) {
            speedAgain = !setSpeed(*ue, controller_, wantedSpeed);
            if (!speedAgain)
                appliedSpeed = wantedSpeed;
        }

        if (++tick % kEffectPasses == 0)
            removeEffects(*ue, pawn_, tick);
    }
}

} // namespace xm::unreal
