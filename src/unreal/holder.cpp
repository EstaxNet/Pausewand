#include "unreal/holder.hpp"

#include "core/unreal.hpp"
#include "unreal/calls.hpp"
#include "unreal/map_entry.hpp"

#include <windows.h>

#include <algorithm>
#include <charconv>
#include <atomic>
#include <cstring>
#include <format>
#include <optional>
#include <thread>

namespace xm::unreal {

// One switch: a value written, or an effect removed. Where it lives is found again after each load.
struct Holder::Item {
    std::optional<ManifestValue> value;
    std::optional<ManifestEffect> effect;
    bool on = false;
    std::uintptr_t parent = 0; // the owner's Outer: the pawn, or the object the owner path leads to
    std::uintptr_t owner = 0;
    std::uintptr_t address = 0;  // value: the field (float, int32 or FGameplayAttributeData)
    std::uintptr_t max = 0;      // value: the field to copy, if the manifest names one instead of a number
    std::uintptr_t function = 0; // effect: the owner's RemoveActiveGameplayEffectBySourceEffect
    // value in a map ("Stats[6]"): where the map keeps its elements, and their address when found. The game may build
    // the map again (a save loaded after the character exists): the elements then move, and are looked for again.
    std::uintptr_t mapField = 0, mapData = 0;
    std::vector<std::uint8_t> params;
    std::string lastReport; // logged only when it changes: an effect's lookup is retried every 2 s
    // value with a number: what the field held before the switch went on, given back when it goes off (the game does
    // not compute a multiplier or a speed again by itself). 8 bytes: an attribute's base and current values.
    std::uintptr_t savedAt = 0;
    std::uint8_t saved[8] = {};

    bool isOn() const { return std::atomic_ref(const_cast<bool&>(on)).load(std::memory_order_relaxed); }
    bool ready() const { return value ? address && (max || value->constant) : !params.empty(); }
};

namespace {

constexpr DWORD kPassMs = 50;          // a pass: held values written 20 times a second
constexpr DWORD kNoCharacterMs = 2000; // no character yet (menus, loading screen): looked for again after this
constexpr unsigned kEffectPasses = 5;  // effects removed four times a second: each call waits for the game thread
constexpr unsigned kRetryPasses = 40;  // an effect whose class is not loaded yet: looked for every 2 s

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
}

// A value: its field on the owner the manifest names, and the field (or map entry) of its maximum.
void Holder::resolveValue(const Reader& ue, std::uintptr_t pawn, Item& item)
{
    const ManifestValue& value = *item.value;
    item.mapField = item.mapData = 0; // nothing watched until found again (the owner may be gone)
    item.owner = ownerOf(ue, pawn, value.owner, &item.parent);
    const std::uintptr_t structure = ue.classOf(item.owner);
    // A field, an entry of a map field ("Stats[6]"), or a place the engine does not describe: "+0x1A4" on the owner,
    // "MaxHealth+0x54" in a field (an open-world game keeps its health out of reflection). An update moves those: the
    // manifest's build line tells it.
    const auto address = [&](const std::string& name) -> std::uintptr_t {
        if (!item.owner || name.empty())
            return 0;
        if (const auto plus = name.find("+0x"); plus != std::string::npos) {
            std::uintptr_t extra = 0;
            const char* digits = name.data() + plus + 3;
            const char* end = name.data() + name.size();
            if (const auto [stop, failure] = std::from_chars(digits, end, extra, 16); failure != std::errc{} || stop != end)
                return 0;
            const std::int32_t offset = plus == 0 ? 0 : ue.offsetOf(structure, name.substr(0, plus));
            return offset >= 0 ? item.owner + static_cast<std::uintptr_t>(offset) + extra : 0;
        }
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
        item.mapField = field;
        item.mapData = data;
        return entry;
    };
    item.address = address(value.field);
    item.max = address(value.maxField);
    report(access_, item.lastReport, item.ready() ? std::format("{} found on {}", value.label, value.owner)
                                                  : std::format("{} not found ({} {})", value.label, value.owner, value.field));
}

// An effect: the owner's RemoveActiveGameplayEffectBySourceEffect, its parameters filled with the effect's class (once
// loaded) and every stack.
void Holder::resolveEffect(const Reader& ue, std::uintptr_t pawn, Item& item)
{
    const ManifestEffect& effect = *item.effect;
    item.owner = ownerOf(ue, pawn, effect.owner, &item.parent);
    const std::uintptr_t effectClass = ue.findClass(effect.effectClass);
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
    report(access_, item.lastReport, !item.params.empty()
               ? std::format("{} found: {} on {}", effect.label, effect.effectClass, effect.owner)
               : std::format("{} not found yet ({} {})", effect.label, effect.owner, effect.effectClass));
}

bool Holder::hook(const Reader& ue)
{
    const auto now = std::chrono::steady_clock::now();
    if (hooked_ || hookFailed_ || now < hookRetry_)
        return hooked_;
    const std::string result = calls::install(ue.object(0), processEventSlot_);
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

void Holder::setSpeed(const Reader& ue, std::uintptr_t controller, float speed)
{
    if (!dilate_) {
        dilate_ = ue.findFunction(ue.findClass("GameplayStatics"), "SetGlobalTimeDilation");
        for (std::size_t i = 0, count = ue.objectCount(); i < count && dilate_ && !statics_; ++i)
            if (const std::uintptr_t object = ue.object(i); object && ue.isA(object, "GameplayStatics") &&
                                                             ue.nameOf(object).starts_with("Default__"))
                statics_ = object;
    }
    std::vector<std::uint8_t> params(16, 0);
    for (const auto& p : dilate_ ? ue.fields(dilate_) : decltype(ue.fields(dilate_)){}) {
        if (p.offset < 0 || p.size <= 0 || p.offset + p.size > 256)
            continue;
        params.resize(std::max(params.size(), static_cast<std::size_t>(p.offset + p.size)));
        if (p.name == "WorldContextObject")
            std::memcpy(params.data() + p.offset, &controller, 8);
        else if (p.name == "TimeDilation")
            std::memcpy(params.data() + p.offset, &speed, 4);
    }
    if (pinSpeed_)
        pinWorldTime(ue, controller, speed);
    const std::string failed = !dilate_ || !statics_ ? "SetGlobalTimeDilation not found"
                               : processEventSlot_ < 0 ? "no ProcessEvent slot"
                               : !hook(ue)             ? "ProcessEvent cannot be detoured"
                                                       : calls::call(statics_, dilate_, params.data());
    access_.log(failed.empty() ? std::format("game speed: x{}", speed) : "game speed: " + failed);
}

// The values switched on: the maximum, or the number, written into each. An attribute of the Gameplay Ability System
// has a base value and a current value: both, otherwise the game recomputes the current one.
void Holder::holdValues(const Reader& ue, std::uintptr_t pawn)
{
    const auto readFloat = [this](std::uintptr_t address) {
        float value = 0;
        access_.read(address, &value, 4);
        return value;
    };
    const auto write = [this](std::uintptr_t address, float value) { access_.write(address, &value, 4); };
    for (const auto& item : items_) {
        if (item->value && item->value->constant && !item->isOn() && item->savedAt) {
            // shortcut: a change the game made to the field while the switch was on is lost; fine for the multipliers
            // and speeds such lines hold.
            if (item->savedAt == item->address)
                access_.write(item->savedAt + (item->value->kind == ValueKind::Gas ? kAttributeBaseValue : 0), item->saved,
                              item->value->kind == ValueKind::Gas ? 8 : 4);
            item->savedAt = 0;
        }
        if (!item->value || !item->isOn())
            continue;
        if (item->mapField) { // a map rebuilt by the game: its elements moved
            std::uintptr_t data = 0;
            access_.read(item->mapField, &data, 8);
            if (data != item->mapData) {
                item->lastReport.clear(); // say where it is found again
                resolve(ue, pawn, *item);
            }
        }
        if (!item->ready())
            continue;
        const ManifestValue& value = *item->value;
        if (value.constant && item->savedAt != item->address) {
            item->savedAt = item->address; // another character, or a field found again: its own value is kept
            access_.read(item->address + (value.kind == ValueKind::Gas ? kAttributeBaseValue : 0), item->saved,
                         value.kind == ValueKind::Gas ? 8 : 4);
        }
        if (value.kind == ValueKind::Int32) {
            std::int32_t held = static_cast<std::int32_t>(value.constant.value_or(0));
            if (!value.constant)
                access_.read(item->max, &held, 4);
            access_.write(item->address, &held, 4);
            continue;
        }
        const float held = value.constant ? static_cast<float>(*value.constant)
                                          : readFloat(item->max + (value.kind == ValueKind::Gas ? kAttributeCurrentValue : 0));
        if (value.kind == ValueKind::Gas)
            write(item->address + kAttributeBaseValue, held);
        write(item->address + (value.kind == ValueKind::Gas ? kAttributeCurrentValue : 0), held);
    }
}

// The effects switched on, removed through the game's own function (four times a second: each call waits for the game
// thread); one whose class was not loaded yet is looked for again every kRetryPasses passes.
void Holder::removeEffects(const Reader& ue, std::uintptr_t pawn, unsigned tick)
{
    for (const auto& item : items_) {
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
            access_.log(std::format("{}: {}", item->effect->label, failed));
    }
}

// A new character: every item looked for on it, and what it lacks reported when that changed. An effect whose class is
// not loaded yet comes later; one whose owner or removal call is absent will not.
std::uintptr_t Holder::ownerOf(const Reader& ue, std::uintptr_t pawn, const std::string& path, std::uintptr_t* parent)
{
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
        found.push_back(item->value && item->ready() ? Where{item->address, item->max} : Where{});
    return found;
}

void Holder::start()
{
    std::thread([this] { loop(); }).detach();
}

void Holder::loop()
{
    std::optional<Reader> ue;
    std::uintptr_t controller = 0;
    std::uintptr_t pawn = 0;
    unsigned tick = 0;
    bool checked = false; // what the manifest names was looked for once, to report what this game version lacks
    float appliedSpeed = 1.0f; // what the world runs at: 1 after each load
    for (;; Sleep(kPassMs)) {
        const std::lock_guard guard(lock_);
        const float wantedSpeed = speed_ ? speed_() : 1.0f;
        std::vector<Job> jobs;
        {
            const std::lock_guard waiting(jobsLock_);
            jobs.swap(jobs_);
        }
        // Idle when nothing is on, once every item was found: one reported missing (a title screen's character has none)
        // is looked for again at each new character, so that it is given back. A speed other than 1 keeps watching loads.
        // Not idle after a replace either: its items are looked for first.
        if (checked && !changed_ && lastMissing_.empty() && wantedSpeed == 1.0f && appliedSpeed == 1.0f && jobs.empty() &&
            std::ranges::none_of(items_, [](const auto& item) { return item->isOn(); }))
            continue;
        if (!ue) {
            ue = attach(access_.read, reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr)));
            if (!ue) {
                access_.log("no Unreal object table found: nothing can be held");
                return;
            }
        }

        // A load replaces the player: one read of the controller's Pawn field tells, and each owner must still belong to
        // what it was found on. All must still be in the object table: a freed controller's memory can still name the old
        // pawn, which kept every switch writing into the character that was unloaded.
        bool stale = changed_ || !pawn || !ue->itemOf(controller) || !ue->itemOf(pawn) || ue->pawnOf(controller) != pawn;
        for (const auto& item : items_)
            stale |= item->owner && (!ue->itemOf(item->owner) || ue->outerOf(item->owner) != item->parent);
        if (stale) {
            changed_ = false;
            controller = ue->playerController();
            pawn = ue->pawnOf(controller);
            if (!pawn) {
                // Kept for the next character: a request lost here would never be asked again (one waiting at most).
                {
                    const std::lock_guard waiting(jobsLock_);
                    jobs_.insert(jobs_.begin(), std::make_move_iterator(jobs.begin()), std::make_move_iterator(jobs.end()));
                }
                Sleep(kNoCharacterMs);
                changed_ = true;
                continue;
            }
            appliedSpeed = 1.0f; // a new world
            findItems(*ue, pawn);
            checked = true;
        }

        holdValues(*ue, pawn);

        // What the menu asked (teleports): run now, with the character of now.
        if (!jobs.empty()) {
            if (processEventSlot_ >= 0 && hook(*ue))
                for (const Job& job : jobs)
                    job(*ue, pawn);
            else
                access_.log("a request needs game functions, which cannot be called here");
        }

        // The game's speed: one call when it changes, and after a load; tried once, a failure is logged, not retried.
        if (wantedSpeed != appliedSpeed) {
            appliedSpeed = wantedSpeed;
            setSpeed(*ue, controller, wantedSpeed);
        }

        if (++tick % kEffectPasses == 0)
            removeEffects(*ue, pawn, tick);
    }
}

} // namespace xm::unreal
