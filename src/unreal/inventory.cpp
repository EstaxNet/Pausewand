// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "unreal/inventory.hpp"

#include "core/i18n.hpp"
#include "core/manifest_syntax.hpp"
#include "core/menu.hpp"
#include "core/utf16_text.hpp"
#include "unreal/reader.hpp"
#include "unreal/calls.hpp"
#include "unreal/details.hpp"
#include "unreal/map_entry.hpp"
#include "unreal/text_cache.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstring>
#include <tuple>
#include <format>
#include <optional>
#include <ranges>
#include <regex>
#include <unordered_set>
#include <thread>
#include <utility>
#include <unordered_map>

namespace xm::unreal {

// An FString (character pointer, count with the terminating zero, capacity) as UTF-8.
std::string readString(const Access& access, const std::uint8_t* bytes)
{
    std::uintptr_t data = 0;
    std::int32_t count = 0;
    std::memcpy(&data, bytes, 8);
    std::memcpy(&count, bytes + 8, 4);
    if (!data || count < 1 || count > 4096)
        return {};
    std::wstring text(static_cast<std::size_t>(count), L'\0');
    if (!access.read(data, text.data(), text.size() * 2))
        return {};
    text.resize(wcsnlen(text.c_str(), text.size()));
    return narrowed(text);
}

std::string categoryOfClass(const std::string& name, const std::string& base)
{
    std::size_t prefix = 0, suffix = 0;
    while (prefix < name.size() && prefix < base.size() && name[prefix] == base[prefix])
        ++prefix;
    while (suffix < name.size() - prefix && suffix < base.size() && name[name.size() - 1 - suffix] == base[base.size() - 1 - suffix])
        ++suffix;
    // Cut between words only: "ThingFoodDataAsset" and "ThingDataAsset" share "eDataAsset", not just "DataAsset".
    while (prefix > 0 && prefix < name.size() && !std::isupper(static_cast<unsigned char>(name[prefix])))
        --prefix;
    while (suffix > 0 && !std::isupper(static_cast<unsigned char>(name[name.size() - suffix])))
        --suffix;
    const std::string middle = name.substr(prefix, name.size() - prefix - suffix);
    return middle.empty() ? "Other" : middle;
}

namespace {

// The marker Unreal shows for a text whose translation is missing: an item left over from development.
constexpr const char* kMissingText = "<MISSING STRING TABLE ENTRY>";
constexpr int kCacheChecks = 3; // the first saved texts used, checked against the game's (see cachedText)

std::string hex(std::uintptr_t value)
{
    return std::format("{:X}", value);
}

// "Equipment.Potion.Healing" -> "Potion".
std::string categoryOf(const std::string& tag)
{
    const auto first = tag.find('.');
    if (first == std::string::npos)
        return "Other";
    const auto second = tag.find('.', first + 1);
    return second == std::string::npos ? tag.substr(0, first) : tag.substr(first + 1, second - first - 1);
}

// A field of a structure or class (and its parents) by name: exact, with underscores read as spaces, or the start of a
// Blueprint structure field's name, which carries a generated suffix ("Quantity_76_AD4B...").
std::optional<Field> fieldNamed(const Reader& ue, std::uintptr_t structure, const std::string& name)
{
    std::string spaced = name;
    std::ranges::replace(spaced, '_', ' ');
    return ue.fieldWhere(structure, [&](const Field& field) {
        return field.name == name || field.name == spaced || field.name.starts_with(name + "_");
    });
}

// A definition's title, or its object's name when it has none.
std::string titleOrName(const Reader& ue, const std::unordered_map<std::uintptr_t, std::string>& titles, std::uintptr_t definition)
{
    const auto title = titles.find(definition);
    return title != titles.end() && !title->second.empty() ? title->second : ue.nameOf(definition);
}

// A table's name as a category's: "DT_Weapons" is "Weapons".
std::string tableName(const Reader& ue, std::uintptr_t table)
{
    constexpr std::string_view kPrefix = "DT_";
    const std::string name = ue.nameOf(table);
    return name.starts_with(kPrefix) ? name.substr(kPrefix.size()) : name;
}

// An id within its catalog (0 the main one, else a section's number): two catalogs may hold the same id.
std::string sectionKey(std::size_t section, const std::string& id)
{
    return std::format("{}|{}", section, id);
}

// A text without the engine's rich text forms, "<Highlight>word</>" and "<img id=Key/>": the menu draws plain
// text. A word in angle brackets with no closing "</>" ("<Undead>") is the text's own and stays.
std::string withoutMarkup(const std::string& text)
{
    if (text.find('<') == std::string::npos)
        return text;
    static const std::regex kSelfClosed("<[A-Za-z_][^<>]*/>");
    static const std::regex kStyled("<[A-Za-z_][A-Za-z0-9_.]*(\\s[^<>]*)?>([^<]*)</>");
    return std::regex_replace(std::regex_replace(text, kSelfClosed, ""), kStyled, "$2");
}

// A definition's text in the cache: its package and name (its address changes from one launch to the next), then the
// field the text comes from.
std::string cacheKey(Reader& ue, std::uintptr_t definition, const std::string& field)
{
    return ue.nameOf(ue.outerOf(definition)) + "." + ue.nameOf(definition) + "|" + field;
}

} // namespace

Inventory::Inventory(Access access, std::function<void(const std::string&)> notify, ManifestInventory manifest, int processEventSlot)
    : access_(std::move(access)), notify_(std::move(notify)), manifest_(std::move(manifest)), processEventSlot_(processEventSlot)
{
}

void Inventory::start()
{
    std::thread([this] { loop(); }).detach();
}

std::vector<CatalogItem> Inventory::catalog() const
{
    const std::lock_guard guard(lock_);
    return catalog_;
}

void Inventory::publishCarried(std::vector<CarriedItem> list)
{
    std::ranges::stable_sort(list, {}, &CarriedItem::title);
    const std::lock_guard guard(lock_);
    carried_ = std::move(list);
    carriedAt_ = readBegan_;
}

void Inventory::forgetCarried()
{
    const std::lock_guard guard(lock_);
    carried_.clear();
    carriedAt_ = {};
}

std::chrono::steady_clock::time_point Inventory::carriedAt() const
{
    const std::lock_guard guard(lock_);
    return carriedAt_;
}

std::vector<CarriedItem> Inventory::carried() const
{
    const std::lock_guard guard(lock_);
    return carried_;
}

std::string Inventory::status() const
{
    const std::lock_guard guard(lock_);
    return status_;
}

void Inventory::setStatus(std::string text)
{
    const std::lock_guard guard(lock_);
    status_ = std::move(text);
    waiting_ = false;
}

void Inventory::post(std::function<void(Reader&)> task)
{
    {
        const std::lock_guard guard(lock_);
        tasks_.push_back(std::move(task));
    }
    wake_.notify_one();
}

void Inventory::refresh()
{
    // Called about once a second by an open grid: the worker rereads every 2 s while wanted, a read is only queued
    // when the menu comes back after a while.
    const auto now = std::chrono::steady_clock::now();
    const bool stale = now - wanted_.load() > std::chrono::seconds(2);
    wanted_ = now;
    if (stale)
        post([this](Reader& ue) { readCarried(ue); });
}

bool Inventory::lockedTag(const std::string& tag) const
{
    return std::ranges::any_of(manifest_.excluded, [&](const std::string& rule) { return tag.starts_with(rule); });
}

bool Inventory::excluded(const std::string& tag, const std::string& title, const std::string& category) const
{
    return title.empty() || title == kMissingText || lockedTag(tag) ||
           std::ranges::any_of(manifest_.excluded, [&](const std::string& rule) { return title == rule || category == rule; });
}

// Reader::firstInstance, remembered: a walk of the object table is slow, and these objects (a subsystem, the game
// state's components, a library's default object) live as long as the game, or the world, does.
std::uintptr_t Inventory::instance(Reader& ue, const std::string& className)
{
    if (const auto known = instances_.find(className); known != instances_.end() && ue.itemOf(known->second) && ue.isA(known->second, className))
        return known->second;
    const std::uintptr_t found = ue.firstInstance(className);
    if (found)
        instances_[className] = found;
    return found;
}

bool Inventory::sameOwner(Reader& ue) const
{
    return ue.stillPlays(owner_.controller, owner_.pawn) && ue.itemOf(owner_.found) && ue.outerOf(owner_.found) == owner_.parent;
}

// Finding the controller and the inventory walks the object table (seconds): kept while the controller still has
// the same pawn and the inventory the same Outer, as the Holder does for values. A load, or another hero, finds it again.
std::uintptr_t Inventory::owner(Reader& ue)
{
    if (sameOwner(ue))
        return owner_.found;
    owner_ = {};
    // A class with its default object only until now (a title screen) may have its live one: looked for again. A library
    // never has another.
    std::erase_if(instances_, [&ue](const auto& known) { return ue.isDefault(known.second) && !ue.isA(known.second, "BlueprintFunctionLibrary"); });
    owner_.controller = ue.playerController();
    owner_.pawn = ue.pawnOf(owner_.controller);
    owner_.found = owner_.pawn ? ue.follow(owner_.pawn, manifest_.owner, &owner_.parent) : 0;
    // Not reached from the character (a world subsystem holding the backpack): the first live object of the class.
    if (owner_.pawn && !owner_.found && !manifest_.owner.contains('/') && (owner_.found = instance(ue, manifest_.owner)))
        owner_.parent = ue.outerOf(owner_.found);
    return owner_.found;
}

std::string Inventory::call(Reader& ue, std::uintptr_t object, const ManifestCall& what, const Slots& slots,
                            std::vector<std::uint8_t>* returned)
{
    const std::uintptr_t function = object ? calls::findFunction(ue, ue.classOf(object), what.function) : 0;
    if (!function)
        return std::format("error: no function {} on {}", what.function, ue.nameOf(ue.classOf(object)));
    std::vector<std::string> args;
    for (const std::string& arg : what.args) {
        if (arg.starts_with("{field:") && arg.ends_with("}")) {
            // An object field of the owner, by name.
            const auto field = slots.owner ? fieldNamed(ue, ue.classOf(slots.owner), arg.substr(7, arg.size() - 8)) : std::nullopt;
            std::uintptr_t value = 0;
            if (!field || !access_.read(slots.owner + static_cast<std::uintptr_t>(field->offset), &value, 8))
                return "error: no field " + arg.substr(7, arg.size() - 8) + " on the inventory owner";
            args.push_back(hex(value));
            continue;
        }
        args.push_back(arg == "{row}"          ? "hex:" + slots.row
                       : arg == "{entry}"      ? "copy:" + hex(slots.entry)
                       : arg == "{item}"       ? hex(slots.item)
                       : arg == "{definition}" ? hex(slots.definition)
                       : arg == "{owner}"      ? hex(slots.owner)
                       : arg == "{pawn}"       ? hex(owner_.pawn)
                       : arg == "{count}"      ? std::to_string(slots.count)
                       : arg == "{tag}"        ? "copy:" + hex(slots.tagAddress)
                       : arg == "{handle}"     ? "hex:" + slots.handle
                       : arg == "-{count}"     ? std::to_string(-slots.count)
                       : arg == "text:{id}"    ? "text:" + slots.id
                                               : arg);
    }
    std::vector<std::uint8_t> params;
    if (std::string failed = calls::fillParams(ue, access_.read, function, args, params); !failed.empty())
        return failed;
    if (std::string failed = calls::call(object, function, params.data()); !failed.empty())
        return failed;
    if (returned)
        for (const auto& p : ue.fields(function))
            if (p.flags & kReturnParm)
                returned->assign(params.data() + p.offset, params.data() + p.offset + p.size);
    return {};
}

// The handle model's id for a definition, from the manifest's handle call, as hex bytes.
std::string Inventory::makeHandle(Reader& ue, std::uintptr_t owner, std::uintptr_t definition, std::string& handle)
{
    std::vector<std::uint8_t> bytes;
    if (std::string failed = call(ue, instance(ue, manifest_.handle.objectClass), manifest_.handle,
                                  {.definition = definition, .owner = owner}, &bytes);
        !failed.empty())
        return failed;
    handle.clear();
    for (const std::uint8_t byte : bytes)
        handle += std::format("{:02X}", byte);
    return handle.empty() ? "error: the handle call returns nothing" : "";
}

// The object a call returned, from its return value's bytes.
static std::uintptr_t objectIn(const std::vector<std::uint8_t>& bytes)
{
    std::uintptr_t object = 0;
    if (bytes.size() >= 8)
        std::memcpy(&object, bytes.data(), 8);
    return object;
}

// Every definition of the catalog class, its title read through the engine: a translated FText holds its string
// behind the engine's text tables, so KismetTextLibrary.Conv_TextToString reads it, one call per item.
// The catalog in the order the pages show it.
void Inventory::sortCatalog(std::vector<CatalogItem>& items)
{
    std::ranges::sort(items, {}, [](const CatalogItem& item) { return std::tie(item.category, item.title); });
}

// A catalog read, given to the pages; its descriptions left to read, a few at each pass.
void Inventory::publish(std::vector<CatalogItem> items, std::vector<std::pair<std::uintptr_t, std::string>> titles,
                        std::deque<std::pair<std::uintptr_t, std::uintptr_t>> descriptions)
{
    descriptionQueue_ = std::move(descriptions);
    descriptionsPending_ = !descriptionQueue_.empty();
    const std::lock_guard guard(lock_);
    catalog_ = std::move(items);
    titles_ = std::move(titles);
    descriptions_.clear();
    status_.clear();
}

void Inventory::buildCatalog(Reader& ue)
{
    const std::uintptr_t textLibrary = ue.defaultObject("KismetTextLibrary");
    const std::uintptr_t toString = textLibrary ? ue.findFunction(ue.classOf(textLibrary), "Conv_TextToString") : 0;
    textLibrary_ = textLibrary;
    toString_ = toString;
    textReturn_ = -1;
    for (const auto& p : toString ? ue.fields(toString) : std::vector<Field>{})
        if (p.flags & kReturnParm)
            textReturn_ = p.offset;
    if (manifest_.listed()) {
        buildListed(ue);
        return;
    }
    if (manifest_.names()) {
        buildNames(ue);
        return;
    }
    if (manifest_.rows()) {
        buildRows(ue);
        return;
    }

    const std::uintptr_t definitionClass = ue.findClass(manifest_.catalogClass);
    const std::int32_t tagOffset = definitionClass ? ue.offsetOf(definitionClass, manifest_.tagField) : -1;
    const std::int32_t titleOffset = definitionClass ? ue.offsetOf(definitionClass, manifest_.titleField) : -1;
    const std::int32_t descriptionOffset =
        definitionClass && !manifest_.descriptionField.empty() ? ue.offsetOf(definitionClass, manifest_.descriptionField) : -1;
    if (!manifest_.descriptionField.empty() && descriptionOffset < 0)
        access_.log("inventory: no description field " + manifest_.descriptionField + " on " + manifest_.catalogClass);
    const auto iconField = definitionClass && !manifest_.iconField.empty() ? fieldNamed(ue, definitionClass, manifest_.iconField) : std::nullopt;
    iconSoft_ = iconField && iconField->type == "SoftObjectProperty";
    if (tagOffset < 0 || titleOffset < 0 || !toString) {
        access_.log(std::format("inventory: catalog not readable ({} {} {}, Conv_TextToString {})", manifest_.catalogClass,
                                manifest_.tagField, manifest_.titleField, toString ? "found" : "missing"));
        setStatus(tr(kNoCatalog));
        return;
    }

    std::vector<std::uintptr_t> definitions;
    ue.eachObject([&, of = ue.ofClass(manifest_.catalogClass)](std::uintptr_t object) mutable {
        if (of(object) && !ue.isDefault(object))
            definitions.push_back(object);
    });

    std::vector<CatalogItem> items;
    std::vector<std::pair<std::uintptr_t, std::string>> titles;
    std::deque<std::pair<std::uintptr_t, std::uintptr_t>> descriptions;
    for (std::size_t n = 0; n < definitions.size(); ++n) {
        if (n % 25 == 0)
            setStatus(trf("Reading the catalog: {}/{}", n, definitions.size()));
        const std::uintptr_t definition = definitions[n];
        std::uint32_t tagName = 0;
        access_.read(definition + static_cast<std::uintptr_t>(tagOffset), &tagName, 4);
        const std::string title = cachedText(ue, cacheKey(ue, definition, manifest_.titleField), definition + static_cast<std::uintptr_t>(titleOffset));
        titles.emplace_back(definition, title);
        const std::string tag = tagName ? ue.name(tagName) : "";
        const std::string category = tag.contains('.') ? categoryOf(tag) : categoryOfClass(ue.nameOf(ue.classOf(definition)), manifest_.catalogClass);
        if (excluded(tag, title, category))
            continue;
        items.push_back({tag, title, category, definition, definition + static_cast<std::uintptr_t>(tagOffset), 0,
                         iconField ? definition + static_cast<std::uintptr_t>(iconField->offset) : 0});
        items.back().details = detailsOf(ue, definition);
        if (descriptionOffset >= 0)
            descriptions.emplace_back(definition, definition + static_cast<std::uintptr_t>(descriptionOffset));
    }
    for (CatalogItem& item : items)
        item.category = displayName(item.category); // after the manifest's exclusions, which use the game's names
    sortCatalog(items);
    access_.log(std::format("inventory: catalog of {} items ({} definitions)", items.size(), definitions.size()));
    publish(std::move(items), std::move(titles), std::move(descriptions));
}

// The manifest's detail lines, read from a definition: a number field of its class (float, double, or a whole number)
// for each, under its translated label; a line whose field its class lacks, or whose values are all zero, is left out.
// `layout`: the structure the definition is, when it is no object (a DataTable row); else the definition's class.
std::string Inventory::detailsOf(const Reader& ue, std::uintptr_t definition, std::uintptr_t layout)
{
    if (manifest_.details.empty())
        return {};
    const std::uintptr_t itemClass = layout ? layout : ue.classOf(definition);
    auto [found, fresh] = detailFields_.try_emplace(itemClass);
    if (fresh)
        for (const ManifestDetail& detail : manifest_.details) {
            std::vector<DetailField> fields;
            for (const std::string& name : detail.fields) {
                // "Stats[10]": the entry of key 10 in an array of (key, value) pairs, read as a float.
                const auto keyed = xm::unreal::keyedName(name);
                const int key = keyed ? keyed->second : -1;
                const std::string base(keyed ? keyed->first : std::string_view(name));
                if (const auto field = fieldNamed(ue, itemClass, base); field && (key < 0 || field->type == "ArrayProperty"))
                    fields.push_back({*field, key});
            }
            found->second.push_back(fields.size() == detail.fields.size() ? fields : std::vector<DetailField>{});
        }
    std::string text;
    for (std::size_t i = 0; i < manifest_.details.size(); ++i) {
        std::vector<double> values;
        for (const auto& [field, key] : found->second[i]) {
            const std::uintptr_t at = definition + static_cast<std::uintptr_t>(field.offset);
            if (key >= 0) {
                const std::uintptr_t entry = xm::unreal::arrayEntry(access_.read, at, key);
                float value = 0;
                if (entry)
                    access_.read(entry, &value, 4);
                values.push_back(value); // absent: 0 (a sword has no armor)
            } else if (field.type == "FloatProperty") {
                float value = 0;
                access_.read(at, &value, 4);
                values.push_back(value);
            } else if (field.type == "DoubleProperty") {
                double value = 0;
                access_.read(at, &value, 8);
                values.push_back(value);
            } else if (field.type == "IntProperty" || field.type == "ByteProperty") {
                std::int32_t value = 0;
                access_.read(at, &value, field.type == "ByteProperty" ? 1 : 4);
                values.push_back(value);
            }
        }
        if (values.size() == found->second[i].size())
            addDetail(text, tr(manifest_.details[i].label.c_str()), values, language());
    }
    return text;
}

// The text a localization key at `address` names (its namespace and key at the catalog's keyed offsets), as the engine's
// tables give it (calls::findKeyedText), read by textAt.
std::string Inventory::keyedTextAt(Reader& ue, std::uintptr_t address)
{
    std::uint8_t namespaceBytes[16] = {}, keyBytes[16] = {};
    access_.read(address + static_cast<std::uintptr_t>(keyedNamespace_), namespaceBytes, 16);
    access_.read(address + static_cast<std::uintptr_t>(keyedKey_), keyBytes, 16);
    const auto params = calls::findKeyedText(ue, access_.read, textLibrary_, findText_, findTextOut_, readString(access_, namespaceBytes),
                                             readString(access_, keyBytes));
    return params ? textAt(ue, reinterpret_cast<std::uintptr_t>(params->data() + findTextOut_)) : std::string{}; // in this process
}

// The text an FText at `address` shows: a translated FText holds its string behind the engine's text tables, so
// KismetTextLibrary.Conv_TextToString reads it. shortcut: the FString returned is the game's allocation and is never
// freed (one per text, once per session).
std::string Inventory::textAt(Reader& ue, std::uintptr_t address)
{
    // An FText without its text data (never set) is not passed on: the engine reads it at 0, in the game thread.
    std::uintptr_t textData = 0;
    if (!access_.read(address, &textData, 8) || !textData)
        return {};
    std::vector<std::uint8_t> params;
    return toString_ && textReturn_ >= 0 && calls::fillParams(ue, access_.read, toString_, {"copy:" + hex(address)}, params).empty() &&
                   calls::call(textLibrary_, toString_, params.data()).empty()
               ? readString(access_, params.data() + textReturn_)
               : std::string{};
}

// A few descriptions per pass, so that a request waits for 25 calls at most.
void Inventory::loadDescriptions(Reader& ue)
{
    constexpr std::size_t kPerPass = 25;
    std::vector<std::pair<std::uintptr_t, std::string>> read;
    for (std::size_t n = 0; n < kPerPass && !descriptionQueue_.empty(); ++n) {
        const auto [definition, text] = descriptionQueue_.front();
        descriptionQueue_.pop_front();
        // A names model's row is no object (its name says nothing): its id keys its text.
        const auto tag = rowTags_.find(definition);
        const std::string key = tag != rowTags_.end() ? tag->second : cacheKey(ue, definition, manifest_.descriptionField);
        if (const auto mode = keyedOf_.find(definition); mode != keyedOf_.end())
            std::tie(keyedNamespace_, keyedKey_) = mode->second; // the text mode of the catalog it comes from
        read.emplace_back(definition, cachedText(ue, key, text));
    }
    descriptionsPending_ = !descriptionQueue_.empty();
    if (!descriptionsPending_)
        saveCache();
    const std::lock_guard guard(lock_);
    for (auto& [definition, text] : read)
        descriptions_[definition] = std::move(text);
}

void Inventory::useCache(std::string_view saved, std::function<void(const std::string& text)> save)
{
    saveCache_ = std::move(save);
    cached_ = readTextCache(saved);
    access_.log(std::format("inventory: {} texts in the cache", cached_.size()));
}

// textAt, or the text saved last time under `key`. The first three saved texts used are checked against the game: one
// that differs (the game's language changed) drops the cache, the texts after it are read through the engine; one the
// game gives empty (not readable now) is no check. Empty texts are not kept.
std::string Inventory::cachedText(Reader& ue, const std::string& key, std::uintptr_t address)
{
    std::string text;
    // A names model's texts may be localization keys, resolved by the engine.
    const auto read = [&] { return keyedKey_ >= 0 ? keyedTextAt(ue, address) : textAt(ue, address); };
    if (const auto found = cached_.find(key); found == cached_.end()) {
        text = read();
    } else if (cacheChecks_ < kCacheChecks && !(text = read()).empty()) {
        ++cacheChecks_;
        if (text != found->second) {
            access_.log("inventory: the cached texts are not the game's (another language?): read again");
            cached_.clear();
        }
    } else {
        text = found->second;
    }
    if (!text.empty())
        used_[key] = text;
    return withoutMarkup(text);
}

// Writes what this session used: texts no longer in the game are left out.
void Inventory::saveCache() const
{
    if (!saveCache_ || used_.empty() || mainEmpty_) // the main catalog unread: its texts are not in used_
        return;
    saveCache_(writeTextCache(used_));
}

std::string Inventory::description(std::uintptr_t definition) const
{
    const std::lock_guard guard(lock_);
    const auto found = descriptions_.find(definition);
    return found == descriptions_.end() ? std::string{} : found->second;
}

// The rows model's catalog: every DataTable whose row structure is the manifest's, each row an item. The category is
// the table's name ("DT_Consumables": "Consumables"); the title is an FText of the row, or of the default object of
// the row's definition class. An id seen in an earlier table (a loot table reusing the structure) is skipped.
// One pass over the object table: the DataTables whose rows are the catalog's structure (with their RowMap), and the
// default object of each class. Returns that structure, or 0 if no table has it.
Inventory::RowTables Inventory::findRowTables(Reader& ue, const std::string& rowStructure)
{
    RowTables found;
    const std::uintptr_t tableClass = ue.findClass("DataTable");
    const std::int32_t rowStructOffset = tableClass ? ue.offsetOf(tableClass, "RowStruct") : -1;
    if (rowStructOffset < 0)
        return found;
    ue.eachObject([&, of = ue.ofClass("DataTable")](std::uintptr_t object) mutable {
        if (ue.isDefault(object)) {
            found.defaults.emplace(ue.classOf(object), object);
            return;
        }
        if (!of(object))
            return;
        std::uintptr_t structure = 0;
        access_.read(object + static_cast<std::uintptr_t>(rowStructOffset), &structure, 8);
        if (structure && ue.nameOf(structure) == rowStructure) {
            found.structure = structure;
            // RowMap is not reflected: a TMap<FName, uint8*> right after RowStruct.
            found.tables.emplace_back(object, object + static_cast<std::uintptr_t>(rowStructOffset) + 8);
        }
    });
    return found;
}

// shortcut: a RowMap with removed rows (holes in its sparse array) would show stale rows; cooked tables have none.
std::vector<std::pair<std::array<std::uint32_t, 2>, std::uintptr_t>> Inventory::rowsOf(std::uintptr_t rowMap) const
{
    constexpr std::int32_t kMostRows = 100000;
    constexpr std::size_t kEntry = 24; // the row's name, its bytes' address, the set's links
    std::uintptr_t data = 0;
    std::int32_t count = 0;
    access_.read(rowMap, &data, 8);
    access_.read(rowMap + 8, &count, 4);
    std::vector<std::pair<std::array<std::uint32_t, 2>, std::uintptr_t>> rows(static_cast<std::size_t>(std::clamp(count, 0, kMostRows)));
    for (std::size_t r = 0; r < rows.size(); ++r) {
        access_.read(data + kEntry * r, rows[r].first.data(), 8);
        access_.read(data + kEntry * r + 8, &rows[r].second, 8);
    }
    return rows;
}

// A catalog row's id: its string or name field `id`.
std::string Inventory::rowTag(Reader& ue, std::uintptr_t row, const Field& id)
{
    if (id.type == "StrProperty") {
        std::uint8_t bytes[16] = {};
        access_.read(row + static_cast<std::uintptr_t>(id.offset), bytes, 16);
        return readString(access_, bytes);
    }
    std::uint32_t name[2] = {}; // its index, then its number: "Arrow_2" is "Arrow" numbered 3
    access_.read(row + static_cast<std::uintptr_t>(id.offset), name, 8);
    return name[0] ? ue.name(name[0], name[1]) : "";
}

// A catalog row's title: the row's own text field when it has one, else the text field of its item class's defaults
// (a Name field on BP_BaseItem_C); "" if neither.
std::string Inventory::rowTitle(Reader& ue, std::uintptr_t row, const std::optional<Field>& titleInRow, std::uintptr_t itemClass,
                                const std::unordered_map<std::uintptr_t, std::uintptr_t>& defaults,
                                const std::function<std::string(std::uintptr_t)>& titleOf)
{
    if (titleInRow && titleInRow->type == "TextProperty")
        return titleOf(row + static_cast<std::uintptr_t>(titleInRow->offset));
    if (const auto object = defaults.find(itemClass); object != defaults.end())
        if (const auto field = fieldNamed(ue, itemClass, manifest_.titleField); field && field->type == "TextProperty")
            return titleOf(object->second + static_cast<std::uintptr_t>(field->offset));
    return {};
}

void Inventory::buildRows(Reader& ue)
{
    auto [rowStruct, tables, defaults] = findRowTables(ue, manifest_.catalogClass);
    const auto id = rowStruct ? fieldNamed(ue, rowStruct, manifest_.tagField) : std::nullopt;
    const auto definition = rowStruct ? fieldNamed(ue, rowStruct, manifest_.rowDefinition) : std::nullopt;
    const auto quantity = rowStruct ? fieldNamed(ue, rowStruct, manifest_.rowCount) : std::nullopt;
    const auto titleInRow = rowStruct ? fieldNamed(ue, rowStruct, manifest_.titleField) : std::nullopt;
    // The description (the catalog line's fourth word): the row's own text field, else its item class's defaults'.
    const auto descriptionInRow =
        rowStruct && !manifest_.descriptionField.empty() ? fieldNamed(ue, rowStruct, manifest_.descriptionField) : std::nullopt;
    if (!id || !definition || !quantity) {
        access_.log(std::format("inventory: rows not readable ({} tables of {}, fields {} {} {})", tables.size(), manifest_.catalogClass,
                                id ? "id" : "-", definition ? "definition" : "-", quantity ? "quantity" : "-"));
        setStatus(tr(kNoCatalog));
        return;
    }
    rowSize_ = ue.structSize(rowStruct);
    rowDefinitionOffset_ = definition->offset;
    rowCountOffset_ = quantity->offset;

    // The largest tables first: the main lists (DT_Weapons) keep their items, and a small loot table reusing the
    // structure only adds what is its own.
    std::ranges::sort(tables, std::greater{}, [&](const auto& table) {
        std::int32_t count = 0;
        access_.read(table.second + 8, &count, 4);
        return count;
    });
    std::vector<CatalogItem> items;
    std::vector<std::pair<std::uintptr_t, std::string>> titles;
    std::deque<std::pair<std::uintptr_t, std::uintptr_t>> descriptions; // item class, its text: read a few per pass
    std::unordered_set<std::uintptr_t> described;                        // the classes queued: one text each
    std::unordered_set<std::string> seen;
    std::string read;
    for (const auto& [table, rowMap] : tables) {
        std::string category = tableName(ue, table);
        const auto rows = rowsOf(rowMap);
        const int count = static_cast<int>(rows.size());
        int kept = 0;
        for (const auto& [name, row] : rows) {
            if (!row)
                continue;
            const std::string tag = rowTag(ue, row, *id);
            std::uintptr_t itemClass = 0;
            access_.read(row + static_cast<std::uintptr_t>(definition->offset), &itemClass, 8);
            if (tag.empty() || !itemClass || !seen.insert(tag).second)
                continue;
            const std::string title = rowTitle(ue, row, titleInRow, itemClass, defaults,
                                               [&](std::uintptr_t address) { return cachedText(ue, tag + "|" + manifest_.titleField, address); });
            titles.emplace_back(itemClass, title);
            if (excluded(tag, title, category)) {
                excludedDefinitions_[itemClass] = true;
                continue;
            }
            items.push_back({tag, title, category, itemClass, 0, row});
            if (const auto object = defaults.find(itemClass); object != defaults.end()) {
                items.back().details = detailsOf(ue, object->second); // its class's defaults: the item's base values
                items.back().defaults = object->second;
            }
            // shortcut: kept by item class, as the pages ask for it; rows sharing one class show the first row's text.
            // Key it by the row's id if a game's rows share classes.
            if (!described.insert(itemClass).second) {
            } else if (descriptionInRow && descriptionInRow->type == "TextProperty") {
                descriptions.emplace_back(itemClass, row + static_cast<std::uintptr_t>(descriptionInRow->offset));
            } else if (!manifest_.descriptionField.empty()) {
                if (const auto object = defaults.find(itemClass); object != defaults.end())
                    if (const auto field = fieldNamed(ue, itemClass, manifest_.descriptionField); field && field->type == "TextProperty")
                        descriptions.emplace_back(itemClass, object->second + static_cast<std::uintptr_t>(field->offset));
            }
            // The picture is a field of the item class defaults.
            if (const auto object = defaults.find(itemClass); object != defaults.end() && !manifest_.iconField.empty())
                if (const auto field = fieldNamed(ue, itemClass, manifest_.iconField)) {
                    items.back().iconSource = object->second + static_cast<std::uintptr_t>(field->offset);
                    iconSoft_ = field->type == "SoftObjectProperty";
                }
            ++kept;
        }
        // A small loot table (a few items of its own, the rest found in larger tables, or one or two rows: "CoinsRND_10",
        // "Rank2_NPC") is not a category for players: its items go with the miscellaneous ones.
        if (kept > 0 && kept < 10 && (kept < count || count < 3))
            for (auto it = items.end() - kept; it != items.end(); ++it)
                it->category = "Other items";
        read += std::format("{}{} {}/{}", read.empty() ? "" : ", ", ue.nameOf(table), kept, count);
        setStatus(trf("Reading the catalog: {}", items.size()));
    }
    for (CatalogItem& item : items)
        item.category = displayName(item.category); // after the manifest's exclusions, which use the game's names
    sortCatalog(items);
    access_.log(std::format("inventory: catalog of {} items from rows of {}: {}{}", items.size(), manifest_.catalogClass, read,
                            manifest_.descriptionField.empty() ? "" : std::format(", {} descriptions", descriptions.size())));
    publish(std::move(items), std::move(titles), std::move(descriptions));
}

// The rows model's carried items: the owner's slot arrays hold rows of the structure; an empty slot has no definition
// or no quantity. Each item is its slot, removed by copying it.
void Inventory::readRows(Reader& ue, std::uintptr_t inventory)
{
    const auto titles = titlesCopy();
    std::vector<CarriedItem> list;
    const auto stride = static_cast<std::uintptr_t>((rowSize_ + 7) / 8 * 8); // array elements are 8-byte aligned
    for (const std::string& slot : inventory && rowSize_ > 0 ? manifest_.slots : std::vector<std::string>{}) {
        const auto field = fieldNamed(ue, ue.classOf(inventory), slot);
        std::uintptr_t data = 0;
        std::int32_t count = 0;
        if (!field || !access_.read(inventory + static_cast<std::uintptr_t>(field->offset), &data, 8) ||
            !access_.read(inventory + static_cast<std::uintptr_t>(field->offset) + 8, &count, 4))
            continue;
        for (std::int32_t i = 0; i < std::clamp(count, 0, kMostCarried); ++i) {
            const std::uintptr_t entry = data + stride * static_cast<std::uintptr_t>(i);
            std::uintptr_t itemClass = 0;
            std::int32_t quantity = 0;
            access_.read(entry + static_cast<std::uintptr_t>(rowDefinitionOffset_), &itemClass, 8);
            access_.read(entry + static_cast<std::uintptr_t>(rowCountOffset_), &quantity, 4);
            if (!itemClass || quantity <= 0)
                continue;
            list.push_back({entry, itemClass, titleOrName(ue, titles, itemClass), quantity, excludedDefinitions_.contains(itemClass)});
        }
    }
    publishCarried(std::move(list));
}

// The names model's catalog: every row of the DataTables whose row structure is the manifest's, an item's id being its
// row's name (the RowMap's key), the definition the row itself. Title, description and picture are fields of the row;
// the category the catalog line's fifth word, a text field of the row (its subhead), else the table's name.
void Inventory::buildNames(Reader& ue)
{
    std::vector<std::pair<std::uintptr_t, std::string>> titles;
    std::deque<std::pair<std::uintptr_t, std::uintptr_t>> descriptions;
    // idNames_ is not cleared: the menu's copy of the catalog keeps pointing into it until it takes the new one (a few
    // thousand bytes per read). The lookups are made again, and given back if the main catalog cannot be read.
    auto rowTags = std::exchange(rowTags_, {});
    auto aliases = std::exchange(aliases_, {});
    auto keyedOf = std::exchange(keyedOf_, {});
    sectionsStale_ = true;
    auto main = namesOf(ue, manifest_, 0, titles, descriptions);
    if (!main) { // not readable: its status says so, the catalog shown stays as it was
        rowTags_ = std::move(rowTags);
        aliases_ = std::move(aliases);
        keyedOf_ = std::move(keyedOf);
        return;
    }
    std::vector<CatalogItem> items = std::move(*main);
    if (std::exchange(mainEmpty_, items.empty()) && !mainEmpty_)
        iconsQueued_ = false; // the sections' pictures alone were asked: the main catalog's too now
    mainTries_ = mainEmpty_ ? mainTries_ + 1 : 0;
    for (std::size_t s = 0; s < manifest_.sections.size(); ++s)
        if (auto more = namesOf(ue, manifest_.sections[s], s + 1, titles, descriptions))
            std::ranges::move(*more, std::back_inserter(items));
    sortCatalog(items);
    publish(std::move(items), std::move(titles), std::move(descriptions));
}

// The catalog's unique lines: each one's enum field of the row, and the values (read from the enum, by name) that make
// an item unique.
std::vector<std::pair<Field, std::vector<std::int64_t>>> Inventory::uniqueValues(Reader& ue, std::uintptr_t rowStruct,
                                                                                 const ManifestInventory& source)
{
    std::vector<std::pair<Field, std::vector<std::int64_t>>> out;
    for (const auto& [name, values] : source.unique)
        if (const auto field = rowStruct ? fieldNamed(ue, rowStruct, name) : std::nullopt; field && field->enumeration) {
            out.emplace_back(*field, std::vector<std::int64_t>{});
            for (const auto& [number, kind] : ue.enumNames(field->enumeration))
                if (std::ranges::contains(values, kind))
                    out.back().second.push_back(number);
        } else {
            access_.log("inventory: unique line ignored, no enum field " + name + " on " + source.catalogClass);
        }
    return out;
}

// Nothing if its rows cannot be read.
std::optional<std::vector<CatalogItem>> Inventory::namesOf(Reader& ue, const ManifestInventory& source, std::size_t section,
                                            std::vector<std::pair<std::uintptr_t, std::string>>& titles,
                                            std::deque<std::pair<std::uintptr_t, std::uintptr_t>>& descriptions)
{
    const auto [rowStruct, tables, defaults] = findRowTables(ue, source.catalogClass);
    const auto title = rowStruct ? fieldNamed(ue, rowStruct, source.titleField) : std::nullopt;
    // The row's field holding its id, for a game that does not add by its rows' names ("-").
    const bool ownId = source.tagField != "-";
    const auto id = rowStruct && ownId ? fieldNamed(ue, rowStruct, source.tagField) : std::nullopt;
    const auto described = rowStruct && !source.descriptionField.empty() ? fieldNamed(ue, rowStruct, source.descriptionField) : std::nullopt;
    const auto grouped = rowStruct && !source.categoryField.empty() ? fieldNamed(ue, rowStruct, source.categoryField) : std::nullopt;
    const auto picture = rowStruct && !source.iconField.empty() ? fieldNamed(ue, rowStruct, source.iconField) : std::nullopt;
    // A title kept as a localization key (Namespace and Key strings): every text of the rows is, read through the engine.
    const auto keyed = title && title->type == "StructProperty" ? calls::keyedTextParts(ue, title->structure) : std::nullopt;
    std::tie(keyedNamespace_, keyedKey_) = keyed.value_or(std::pair{-1, -1});
    if (keyed && textLibrary_) {
        findText_ = ue.findFunction(ue.classOf(textLibrary_), "FindTextInLocalizationTable");
        for (const Field& p : findText_ ? ue.fields(findText_) : std::vector<Field>{})
            if (p.name == "OutText")
                findTextOut_ = p.offset;
    } else {
        keyedKey_ = -1;
    }
    const bool idRead = !ownId || (id && id->type == "NameProperty");
    if (!title || (title->type != "TextProperty" && keyedKey_ < 0) || !idRead) {
        access_.log(std::format("inventory: rows not readable ({} tables of {}, title {}, id {})", tables.size(), source.catalogClass,
                                title ? title->type : "-", idRead ? "ok" : "not a name"));
        if (section == 0)
            setStatus(tr(kNoCatalog));
        return std::nullopt;
    }
    if (section == 0)
        iconSoft_ = picture && picture->type == "SoftObjectProperty"; // the sections' pictures are of the same kind
    const auto kinds = grouped && grouped->enumeration ? ue.enumNames(grouped->enumeration) : std::vector<std::pair<std::int64_t, std::string>>{};
    const auto uniqueWhen = uniqueValues(ue, rowStruct, source);
    std::vector<CatalogItem> items;
    std::unordered_set<std::string> seen;
    const std::size_t titlesFrom = titles.size(), descriptionsFrom = descriptions.size(); // this catalog's entries
    // A row's texts in the cache: by its name, a section's prefixed with its row structure (two catalogs may name a row
    // alike); the main catalog's unprefixed, as cached by earlier versions.
    const auto keyOf = [&](const std::string& name, const std::string& field) {
        return (section ? source.catalogClass + ":" + name : name) + "|" + field;
    };
    for (const auto& [table, rowMap] : tables) {
        const std::string ofTable = tableName(ue, table);
        for (auto [name, row] : rowsOf(rowMap)) {
            const std::string rowName = name[0] ? ue.name(name[0], name[1]) : "";
            if (!row || rowName.empty())
                continue;
            if (id && !access_.read(row + static_cast<std::uintptr_t>(id->offset), name.data(), 8))
                continue;
            const std::string tag = !id ? rowName : name[0] ? ue.name(name[0], name[1]) : "";
            if (tag.empty() || tag == "None" || seen.contains(tag))
                continue;
            // Its texts' name in the cache: with its id, as rows of two tables may be named alike.
            const std::string textName = id ? tag + "@" + rowName : rowName;
            const std::string text = cachedText(ue, keyOf(textName, source.titleField), row + static_cast<std::uintptr_t>(title->offset));
            if (text.empty())
                continue; // a row the game never shows (no name): it must not hide a named one of the same id
            seen.insert(tag);
            std::string category = ofTable;
            if (grouped && grouped->enumeration) { // an enum: its value's name ("Book", "Letter")
                std::int64_t value = 0;
                access_.read(row + static_cast<std::uintptr_t>(grouped->offset), &value, static_cast<std::size_t>(std::clamp(grouped->size, 1, 8)));
                for (const auto& [number, kind] : kinds)
                    if (number == value)
                        category = displayName(kind); // "AmberFlower": "Amber Flower"
            } else if (grouped && (grouped->type == "TextProperty" || keyedKey_ >= 0))
                if (std::string subhead = cachedText(ue, keyOf(textName, source.categoryField), row + static_cast<std::uintptr_t>(grouped->offset));
                    !subhead.empty())
                    category = std::move(subhead);
            titles.emplace_back(row, text);
            if (excluded(tag, text, category)) {
                excludedDefinitions_[row] = true;
                continue;
            }
            idNames_.push_back({name[0], name[1]}); // {tag} is copied from here: the game may free its table later
            items.push_back({tag, text, category, row, reinterpret_cast<std::uintptr_t>(idNames_.back().data()), row});
            rowTags_[row] = keyOf(textName, source.descriptionField); // its description's key
            items.back().details = detailsOf(ue, row, rowStruct);
            items.back().section = section;
            items.back().unique = section != 0; // a section's items are carried once each
            for (const auto& [field, numbers] : uniqueWhen) {
                std::int64_t value = 0;
                access_.read(row + static_cast<std::uintptr_t>(field.offset), &value, static_cast<std::size_t>(std::clamp(field.size, 1, 8)));
                items.back().unique = items.back().unique || std::ranges::contains(numbers, value);
            }
            if (described && (described->type == "TextProperty" || keyedKey_ >= 0)) {
                descriptions.emplace_back(row, row + static_cast<std::uintptr_t>(described->offset));
                keyedOf_[row] = {keyedNamespace_, keyedKey_};
            }
            if (picture)
                items.back().iconSource = row + static_cast<std::uintptr_t>(picture->offset);
        }
        setStatus(trf("Reading the catalog: {}", items.size()));
    }
    // A section's rows of one title are one item in its variants (a weapon's copies for a scene): the shortest id is added,
    // the others are known as it when carried.
    if (section) {
        std::ranges::stable_sort(items, {}, [](const CatalogItem& item) { return std::pair{item.title, item.tag.size()}; });
        for (std::size_t i = 1, first = 0; i < items.size(); ++i)
            if (items[i].title == items[first].title)
                aliases_[sectionKey(section, items[i].tag)] = items[first].tag;
            else
                first = i;
        const auto [from, to] = std::ranges::unique(items, {}, &CatalogItem::title);
        items.erase(from, to);
    }
    // Rows left out (a copy of another) are no item: their texts are not read.
    std::unordered_set<std::uintptr_t> kept;
    for (const CatalogItem& item : items)
        kept.insert(item.definition);
    titles.erase(std::remove_if(titles.begin() + static_cast<std::ptrdiff_t>(titlesFrom), titles.end(),
                                [&](const auto& entry) { return !kept.contains(entry.first); }),
                 titles.end());
    for (auto at = descriptions.begin() + static_cast<std::ptrdiff_t>(descriptionsFrom); at != descriptions.end();)
        at = kept.contains(at->first) ? at + 1 : descriptions.erase(at);
    access_.log(std::format("inventory: catalog of {} items from rows of {} by name ({} tables)", items.size(), source.catalogClass,
                            tables.size()));
    return items;
}

// The names model's carried items: the objects of the carried class the inventory owns, each with its id (the catalog
// row's name) and quantity; removed by that id. Then each section's: the ids its carried function returns, one of each.
void Inventory::readNames(Reader& ue, std::uintptr_t inventory)
{
    std::unordered_map<std::string, std::pair<std::uintptr_t, std::string>> byTag; // section|id -> row, title
    {
        const std::lock_guard guard(lock_);
        for (const CatalogItem& item : catalog_)
            byTag.emplace(sectionKey(item.section, item.tag), std::pair{item.definition, item.title});
    }
    // A carried id's catalog row (its address, its title), or null: a variant's id is known as the one its item is
    // added by.
    const RowOf rowOf = [&](std::size_t section, std::string id) -> const std::pair<std::uintptr_t, std::string>* {
        if (const auto alias = aliases_.find(sectionKey(section, id)); alias != aliases_.end())
            id = alias->second;
        const auto found = id.empty() ? byTag.end() : byTag.find(sectionKey(section, id));
        return found == byTag.end() ? nullptr : &found->second;
    };
    const std::uintptr_t carriedClass = inventory ? ue.findClass(manifest_.carriedClass) : 0;
    const std::int32_t idAt = carriedClass ? ue.offsetOf(carriedClass, manifest_.carriedId) : -1;
    const std::int32_t countAt = carriedClass ? ue.offsetOf(carriedClass, manifest_.carriedCount) : -1;
    carriedIdOffset_ = idAt;
    std::vector<CarriedItem> list;
    const auto look = [&](std::uintptr_t object) {
        if (ue.classOf(object) != carriedClass || ue.outerOf(object) != inventory)
            return;
        std::uint32_t name[2] = {};
        std::int32_t quantity = 0;
        access_.read(object + static_cast<std::uintptr_t>(idAt), name, 8);
        access_.read(object + static_cast<std::uintptr_t>(countAt), &quantity, 4);
        const auto* known = rowOf(0, name[0] ? ue.name(name[0], name[1]) : "");
        if (quantity <= 0 || !known)
            return; // not in the catalog: a key its tables do not list
        list.push_back({object, known->first, known->second, quantity, excludedDefinitions_.contains(known->first)});
    };
    if (idAt >= 0 && countAt >= 0)
        ue.eachObject(look);
    askSections(ue, inventory, rowOf);
    std::ranges::copy(sectionCarried_, std::back_inserter(list));
    publishCarried(std::move(list));
}

// The sections' items, asked of the game every 10 s, at once after an add or a removal: the ids each section's carried
// function returns, one tile per item. shortcut: the array the game returns is never freed (a few bytes per ask);
// reading the owner's own map instead would need its layout.
void Inventory::askSections(Reader& ue, std::uintptr_t inventory, const RowOf& rowOf)
{
    const auto now = std::chrono::steady_clock::now();
    if (!sectionsStale_ && now - sectionsRead_ <= std::chrono::seconds(10))
        return;
    sectionsStale_ = false;
    sectionsRead_ = now;
    std::vector<CarriedItem> sections;
    std::deque<std::array<std::uint32_t, 2>> idsHeld; // becomes sectionIds_
    for (std::size_t s = 0; s < manifest_.sections.size() && inventory; ++s) {
        const ManifestInventory& section = manifest_.sections[s];
        if (section.carriedFunction.empty())
            continue;
        std::vector<std::uint8_t> returned;
        if (!call(ue, inventory, {{}, section.carriedFunction, {}}, {}, &returned).empty()) {
            // Not known now: its last items stay (shown owned, not added twice), asked again at the next pass.
            sectionsStale_ = true;
            for (CarriedItem item : sectionCarried_)
                if (item.section == s + 1) {
                    idsHeld.push_back(*reinterpret_cast<const std::array<std::uint32_t, 2>*>(item.tagAddress));
                    item.tagAddress = reinterpret_cast<std::uintptr_t>(idsHeld.back().data());
                    sections.push_back(std::move(item));
                }
            continue;
        }
        const auto ids = calls::arrayIn(returned, 0);
        std::unordered_set<std::uintptr_t> listed; // two ids of one item (its variants): one tile
        for (std::int32_t i = 0; ids && i < std::clamp(ids->count, 0, 1000); ++i) {
            std::uint32_t name[2] = {};
            access_.read(ids->data + 8 * static_cast<std::uintptr_t>(i), name, 8);
            const auto* known = rowOf(s + 1, name[0] ? ue.name(name[0], name[1]) : "");
            if (!known || !listed.insert(known->first).second)
                continue;
            idsHeld.push_back({name[0], name[1]});
            sections.push_back({.object = known->first, // the row stands for the item
                                .definition = known->first,
                                .title = known->second,
                                .count = 1,
                                .locked = excludedDefinitions_.contains(known->first),
                                .section = s + 1,
                                .tagAddress = reinterpret_cast<std::uintptr_t>(idsHeld.back().data())});
        }
    }
    sectionCarried_ = std::move(sections);
    sectionIds_ = std::move(idsHeld); // a deque moved keeps its elements where they are
}

// The items carried by the character controlled, with their title and quantity. One pass over the object table
// finds each item's definition component and quantity attribute set (their Outer is the item).
// The titles of the definitions (definition: title), copied under the lock: the catalog's thread may be filling them.
std::unordered_map<std::uintptr_t, std::string> Inventory::titlesCopy() const
{
    const std::lock_guard guard(lock_);
    return {titles_.begin(), titles_.end()};
}

void Inventory::readCarried(Reader& ue)
{
    readBegan_ = std::chrono::steady_clock::now();
    const std::uintptr_t inventory = owner(ue);
    if (!inventory)
        readBegan_ = {};
    if (manifest_.handles()) {
        readEntries(ue, inventory);
        return;
    }
    if (manifest_.listed()) {
        readListed(ue, inventory);
        return;
    }
    if (manifest_.names()) {
        readNames(ue, inventory);
        return;
    }
    if (manifest_.rows()) {
        readRows(ue, inventory);
        return;
    }
    const std::int32_t arrayOffset = inventory ? ue.offsetOf(ue.classOf(inventory), manifest_.array) : -1;
    if (arrayOffset < 0) {
        forgetCarried();
        return;
    }
    std::uintptr_t data = 0;
    std::int32_t count = 0;
    access_.read(inventory + static_cast<std::uintptr_t>(arrayOffset), &data, 8);
    access_.read(inventory + static_cast<std::uintptr_t>(arrayOffset) + 8, &count, 4);
    std::unordered_map<std::uintptr_t, CarriedItem> items;
    std::vector<std::uintptr_t> order;
    for (std::int32_t i = 0; i < std::clamp(count, 0, kMostCarried); ++i) {
        std::uintptr_t item = 0;
        access_.read(data + 8 * static_cast<std::uintptr_t>(i), &item, 8);
        if (item && !items.contains(item)) {
            items[item] = {item, 0, ue.nameOf(item), 1, false};
            order.push_back(item);
        }
    }

    const auto titles = titlesCopy();
    const std::uintptr_t definitionClass = ue.findClass(manifest_.catalogClass);
    const std::int32_t tagOffset = definitionClass ? ue.offsetOf(definitionClass, manifest_.tagField) : -1;
    ue.eachObject([&](std::uintptr_t object) {
        const auto found = items.find(ue.outerOf(object));
        if (found == items.end())
            return;
        CarriedItem& item = found->second;
        if (ue.isA(object, manifest_.definitionClass)) {
            const std::int32_t offset = ue.offsetOf(ue.classOf(object), manifest_.definitionField);
            std::uintptr_t definition = 0;
            if (offset >= 0)
                access_.read(object + static_cast<std::uintptr_t>(offset), &definition, 8);
            std::uint32_t tagName = 0;
            if (definition && tagOffset >= 0)
                access_.read(definition + static_cast<std::uintptr_t>(tagOffset), &tagName, 4);
            const auto title = titles.find(definition);
            if (title != titles.end() && !title->second.empty())
                item.title = title->second;
            item.definition = definition;
            item.locked = !tagName || lockedTag(ue.name(tagName));
        } else if (ue.isA(object, manifest_.countClass)) {
            // A Gameplay Ability System attribute: its current value.
            const std::int32_t offset = ue.offsetOf(ue.classOf(object), manifest_.countField);
            float value = 0;
            if (offset >= 0 && access_.read(object + static_cast<std::uintptr_t>(offset) + kAttributeCurrentValue, &value, 4))
                item.count = static_cast<int>(value + 0.5f);
        }
    });
    std::vector<CarriedItem> list;
    for (const std::uintptr_t item : order)
        list.push_back(items[item]);
    publishCarried(std::move(list));
}

// The handle model: the owner's items function returns entries (definition pointer, int32 quantity). Whether the
// game keeps an item (quest item) is asked once per definition.
void Inventory::readEntries(Reader& ue, std::uintptr_t inventory)
{
    std::vector<std::uint8_t> array;
    const std::string failed = inventory ? call(ue, inventory, {{}, manifest_.itemsFunction, {}}, {}, &array) : "no character";
    std::vector<CarriedItem> list;
    if (!failed.empty()) {
        access_.log("inventory: reading the items carried: " + failed);
        forgetCarried();
        return;
    }
    if (array.size() >= 12) {
        // shortcut: the array the game returns is its allocation and is never freed (a few KB each time the
        // inventory page opens); upgrade by reading the owner's item field once its layout is known.
        std::uintptr_t data = 0;
        std::int32_t count = 0;
        std::memcpy(&data, array.data(), 8);
        std::memcpy(&count, array.data() + 8, 4);
        const auto titles = titlesCopy();
        const auto size = static_cast<std::uintptr_t>(manifest_.itemSize);
        for (std::int32_t i = 0; i < std::clamp(count, 0, kMostCarried); ++i) {
            const std::uintptr_t entry = data + size * static_cast<std::uintptr_t>(i);
            std::uintptr_t definition = 0;
            std::int32_t quantity = 0;
            access_.read(entry + static_cast<std::uintptr_t>(manifest_.itemDefinitionOffset), &definition, 8);
            access_.read(entry + static_cast<std::uintptr_t>(manifest_.itemCountOffset), &quantity, 4);
            if (!definition)
                continue;
            CarriedItem item{definition, definition, titleOrName(ue, titles, definition), quantity, false};
            if (!manifest_.locked.function.empty()) {
                auto known = lockedDefinitions_.find(definition);
                if (known == lockedDefinitions_.end()) {
                    std::string handle;
                    std::vector<std::uint8_t> answer;
                    const bool asked = makeHandle(ue, inventory, definition, handle).empty() &&
                                       call(ue, instance(ue, manifest_.locked.objectClass), manifest_.locked, {.handle = handle}, &answer).empty();
                    if (!asked) { // no answer (the game thread busy): kept for this read, asked again at the next
                        item.locked = true;
                        list.push_back(item);
                        continue;
                    }
                    known = lockedDefinitions_.emplace(definition, answer.empty() || answer[0]).first;
                }
                item.locked = known->second;
            }
            list.push_back(item);
        }
    }
    publishCarried(std::move(list));
}

void Inventory::add(const CatalogItem& item, int count)
{
    post([this, item, count](Reader& ue) {
        const std::uintptr_t inventory = owner(ue);
        std::string failed = inventory ? "" : "no character";
        Slots slots{.definition = item.definition, .tagAddress = item.tagAddress, .count = count, .owner = inventory, .id = item.tag};
        if (failed.empty() && manifest_.rows()) {
            // A copy of the catalog row, its quantity set: the game copies it into the inventory.
            std::vector<std::uint8_t> row(static_cast<std::size_t>(std::max(rowSize_, 0)));
            if (row.empty() || rowCountOffset_ < 0 || rowCountOffset_ + 4 > rowSize_ || !access_.read(item.row, row.data(), row.size()))
                failed = "catalog row not readable";
            // The table unloaded since, other data at the row's place: never given to the character, whose save would keep it.
            std::uintptr_t definition = 0;
            if (failed.empty() && (!access_.read(item.row + static_cast<std::uintptr_t>(rowDefinitionOffset_), &definition, 8) || definition != item.definition))
                failed = "catalog row no longer the item's";
            if (failed.empty()) {
                std::memcpy(row.data() + rowCountOffset_, &count, 4);
                for (const std::uint8_t byte : row)
                    slots.row += std::format("{:02X}", byte);
            }
        } else if (failed.empty() && manifest_.handles()) {
            failed = makeHandle(ue, inventory, item.definition, slots.handle);
        } else if (manifest_.names() || manifest_.listed()) {
            // The game adds by id ({tag}: the row's name, as the catalog read it).
        } else if (failed.empty()) {
            std::vector<std::uint8_t> created;
            const std::uintptr_t factory = instance(ue, manifest_.create.objectClass);
            failed = factory ? call(ue, factory, manifest_.create, slots, &created) : "no " + manifest_.create.objectClass;
            slots.item = objectIn(created);
            if (failed.empty() && !slots.item)
                failed = "the game created nothing";
        }
        if (failed.empty())
            failed = call(ue, inventory, item.section ? manifest_.sections[item.section - 1].give : manifest_.give, slots);
        access_.log(std::format("inventory: add {} x{}: {}", item.tag, count, failed.empty() ? "done" : failed));
        sectionsStale_ = true;
        if (!failed.empty())
            notify_(trf("Could not add {}", item.title));
        if (manifest_.listed()) { // several items added: counted once, after the last
            listedRead_ = {};
            const std::lock_guard guard(lock_);
            if (!tasks_.empty())
                return;
        }
        readCarried(ue);
    });
}

void Inventory::remove(const CarriedItem& item, int count)
{
    post([this, item, count](Reader& ue) {
        // The menu may show a list older than the last change: only an item still carried is removed, and the
        // quantity is the one carried now. Listed items just counted (several removed) are not counted again: each
        // removal keeps the list right.
        if (!manifest_.listed() || std::chrono::steady_clock::now() - listedRead_ > std::chrono::seconds(2))
            readCarried(ue);
        const auto now = carried();
        const auto current = std::ranges::find(now, item.object, &CarriedItem::object);
        // Another item at its place (a row freed, the array packed): not the one asked.
        if (current == now.end() || current->locked || current->definition != item.definition) {
            notify_(trf("Could not remove {}", item.title));
            return;
        }
        // The handle and rows models remove a quantity; the object model removes the whole item, or part of it with consume.
        const bool part = count < current->count && (quantities() || !manifest_.consume.function.empty());
        const std::uintptr_t inventory = owner(ue);
        Slots slots{.item = item.object, .definition = item.definition, .count = part ? count : current->count, .owner = inventory,
                    .entry = item.object};
        if (manifest_.names() && carriedIdOffset_ >= 0) // {tag}: the carried item's id
            slots.tagAddress = item.object + static_cast<std::uintptr_t>(carriedIdOffset_);
        if (manifest_.listed())
            slots.tagAddress = item.object, slots.id = listedId(item.object);
        if (item.section) // a section's item: the id the game holds it by, as read just now
            slots.tagAddress = current->tagAddress;
        const ManifestCall& removal = part && !quantities() ? manifest_.consume
                                      : item.section           ? manifest_.sections[item.section - 1].remove
                                                               : manifest_.remove;
        std::string failed = manifest_.handles() ? makeHandle(ue, inventory, item.definition, slots.handle) : "";
        if (failed.empty() && (removal.function.empty() || (item.section && !slots.tagAddress)))
            failed = "not removable";
        if (failed.empty())
            failed = call(ue, inventory, removal, slots);
        const std::string what = part ? std::format("{} x{}", item.title, count) : item.title;
        access_.log(std::format("inventory: remove {}: {}", what, failed.empty() ? "done" : failed));
        sectionsStale_ = true;
        notify_(failed.empty() ? trf("Removed {}", what) : trf("Could not remove {}", what));
        // The game updates its quantity, or destroys the item, a little later: rereading now would show the old state.
        if (failed.empty() && part) {
            const std::lock_guard guard(lock_);
            for (CarriedItem& c : carried_)
                if (c.object == item.object)
                    c.count -= count;
            return;
        }
        if (failed.empty()) {
            const std::lock_guard guard(lock_);
            std::erase_if(carried_, [&](const CarriedItem& c) { return c.object == item.object; });
        }
    });
}

void Inventory::addGold(int amount)
{
    post([this, amount](Reader& ue) {
        // The inventory itself when it is of that class (a Blueprint inventory), else the first live object of it.
        const std::uintptr_t inventory = owner(ue);
        const std::uintptr_t holder = inventory && ue.isA(inventory, manifest_.gold.objectClass) ? inventory : instance(ue, manifest_.gold.objectClass);
        const std::string failed = holder ? call(ue, holder, manifest_.gold, {.count = amount}) : "no " + manifest_.gold.objectClass;
        access_.log(std::format("inventory: add {} gold: {}", amount, failed.empty() ? "done" : failed));
        notify_(failed.empty() ? syntax::goldNotice(manifest_.currency, amount) : std::string(tr("Could not add gold")));
    });
}

std::pair<std::size_t, std::size_t> Inventory::iconProgress() const
{
    const std::lock_guard guard(lock_);
    return {icons_.size(), icons_.size() + iconsLeft_.size()};
}

std::size_t Inventory::wantIcons(const std::vector<std::uintptr_t>& definitions, bool page)
{
    std::size_t left = 0;
    const std::lock_guard guard(lock_);
    if (page) {
        iconPageAt_ = std::chrono::steady_clock::now();
        iconsAsked_.clear();
        iconsReplaced_ = true;
    }
    for (const std::uintptr_t definition : definitions)
        if (iconsLeft_.contains(definition)) {
            ++left;
            if (std::ranges::find(iconsAsked_, definition) == iconsAsked_.end())
                iconsAsked_.push_back(definition);
        }
    if (left > 0)
        wake_.notify_one(); // the worker sleeps 2 s at a time while nothing loads
    return left;
}

std::uintptr_t Inventory::icon(std::uintptr_t definition) const
{
    const std::lock_guard guard(lock_);
    const auto found = icons_.find(definition);
    return found == icons_.end() ? 0 : found->second;
}

// Each picture: the texture object, loaded in the background by the engine when the field is a soft reference
// (calls::askSoft), several together; kept from garbage collection (RootSet internal flag); then the manifest's offsets
// down to the Direct3D texture, which the render thread creates a little after the load: retried.
// Loads per picture whose texture the game freed before it was handed (loaded again each time).
constexpr int kIconTries = 200;
// How long the render thread may take to make a loaded picture's Direct3D texture: a time, not a count of tries, since
// the last pictures of the queue come back at every pass (50 ms), and the game makes them at its own pace (seconds,
// more while it streams a world).
constexpr std::chrono::minutes kRenderPatience{2};

// The next pictures, those asked first (the rest of the catalog only while its page is `open`): their loads asked of the
// engine together, then taken as they come. None is waited for: one the game cannot load would hold the player's adds and
// removals for calls::kLoadPatience. Its wait is counted in passes: its page may close meanwhile.
void Inventory::loadNext(Reader& ue, bool open)
{
    if (iconSoft_ && !calls::worldSettled(ue))
        return; // a picture asked while the game leaves for another map may never come
    constexpr std::size_t kAtOnce = 16;
    constexpr int kLooks = 200, kAskEvery = 100; // passes a load has to come (10 s, one every 50 ms), and those between two asks
    std::vector<IconJob> next;
    for (std::deque<IconJob>* jobs : {&iconUrgent_, open ? &iconQueue_ : nullptr})
        for (; jobs && !jobs->empty() && next.size() < kAtOnce; jobs->pop_front())
            next.push_back(std::move(jobs->front()));
    if (next.empty())
        return;
    std::vector<const void*> softs;
    for (const IconJob& job : next)
        softs.push_back(job.soft.data());
    std::vector<std::uintptr_t> textures(next.size());
    if (iconSoft_)
        textures = calls::loadedSoft(ue, access_.read, systemLibrary_, softs, false);
    else
        for (std::size_t n = 0; n < next.size(); ++n)
            access_.read(next[n].source, &textures[n], 8);
    const auto now = std::chrono::steady_clock::now();
    std::vector<const void*> asked;
    std::vector<IconJob> waiting;
    for (std::size_t n = 0; n < next.size(); ++n) {
        IconJob& job = next[n];
        if (textures[n]) {
            job.texture = textures[n];
            job.name = ue.nameOf(job.texture);
            job.loaded = now;
            ++(calls::keep(ue, job.texture) ? iconsKept_ : iconsUnkept_);
            settling_.push_back(std::move(job));
            continue;
        }
        if (!iconSoft_ || job.looks >= kLooks) {
            // Asked ahead, no page open: the game may still be streaming its world. Once, back for its page to ask again.
            if (iconSoft_ && !open && job.tries++ == 0) {
                job.looks = 0;
                iconQueue_.push_front(std::move(job));
                continue;
            }
            access_.log(std::format("inventory: no picture loaded for {}", hex(job.definition)));
            iconDone(job.definition);
            continue;
        }
        if (job.looks++ % kAskEvery == 0) // again: one that came while it was not looked at may be freed since
            asked.push_back(softs[n]);
        waiting.push_back(std::move(job));
    }
    if (!asked.empty())
        calls::askSoft(ue, access_.read, systemLibrary_, asked, false);
    iconUrgent_.insert(iconUrgent_.begin(), std::make_move_iterator(waiting.begin()), std::make_move_iterator(waiting.end()));
}

bool Inventory::sameTexture(const Reader& ue, const IconJob& job) const
{
    return ue.itemOf(job.texture) && ue.nameOf(job.texture) == job.name;
}

void Inventory::iconDone(std::uintptr_t definition)
{
    const std::lock_guard guard(lock_);
    iconsLeft_.erase(definition);
}

// A texture the game freed: loaded again next, kIconTries at most.
void Inventory::reloadFreed(IconJob& job)
{
    if (++job.tries >= kIconTries) {
        access_.log(std::format("inventory: picture {} freed by the game at each load", job.name));
        iconDone(job.definition);
        return;
    }
    job.texture = job.native = 0;
    job.looks = 0;
    iconUrgent_.push_front(job);
}

// The pictures asked since the last pass put first, in their order; with a page's, those it no longer shows go back.
void Inventory::takeAskedIcons()
{
    std::vector<std::uintptr_t> asked;
    bool replaced = false;
    {
        const std::lock_guard guard(lock_);
        asked.swap(iconsAsked_);
        replaced = std::exchange(iconsReplaced_, false);
    }
    if (replaced)
        for (; !iconUrgent_.empty(); iconUrgent_.pop_back())
            iconQueue_.push_front(std::move(iconUrgent_.back()));
    for (const std::uintptr_t definition : asked)
        if (const auto found = std::ranges::find(iconQueue_, definition, &IconJob::definition); found != iconQueue_.end()) {
            iconUrgent_.push_back(std::move(*found));
            iconQueue_.erase(found);
        }
}

void Inventory::loadIcons(Reader& ue)
{
    if (manifest_.iconField.empty() || manifest_.iconPath.empty()) {
        iconsQueued_ = true;
        return;
    }
    if (!iconsQueued_) {
        iconsQueued_ = true;
        const auto items = catalog();
        if (iconSoft_ && !systemLibrary_)
            systemLibrary_ = ue.defaultObject("KismetSystemLibrary");
        std::size_t softSize = 0; // a soft reference's: the load function's parameter
        if (const std::uintptr_t load = iconSoft_ && systemLibrary_ ? ue.findFunction(ue.classOf(systemLibrary_), "LoadAsset") : 0)
            for (const Field& p : ue.fields(load))
                if (p.type == "SoftObjectProperty")
                    softSize = static_cast<std::size_t>(std::max(p.size, 0));
        std::size_t pictures = 0;
        {
            const std::lock_guard guard(lock_);
            for (const CatalogItem& item : items) {
                if (!item.iconSource || iconsLeft_.contains(item.definition) || icons_.contains(item.definition))
                    continue;
                ++pictures;
                IconJob job{item.definition, item.iconSource};
                job.soft.resize(softSize);
                if (iconSoft_ && (!softSize || !access_.read(job.source, job.soft.data(), softSize)))
                    continue;
                iconsLeft_.insert(item.definition);
                iconQueue_.push_back(std::move(job));
            }
        }
        iconsToLoad_ = pictures;
        access_.log(std::format("inventory: {} pictures, loaded as they are shown", iconQueue_.size()));
        // But those the item pages open on, a screen of each: ahead, not to open on tiles without a picture.
        constexpr std::size_t kFirstPictures = 30;
        std::vector<std::uintptr_t> first;
        for (const CarriedItem& item : carried() | std::views::take(kFirstPictures))
            first.push_back(item.definition);
        for (const CatalogItem& item : items | std::views::take(kFirstPictures))
            first.push_back(item.definition);
        wantIcons(first, false);
    }
    takeAskedIcons();
    bool open = false;
    {
        const std::lock_guard guard(lock_);
        open = iconPageOpen();
    }
    loadNext(ue, open);
    settleIcons(ue);
    const bool none = iconQueue_.empty() && iconUrgent_.empty() && settling_.empty();
    iconsPending_ = !iconUrgent_.empty() || !settling_.empty() || (open && !iconQueue_.empty());
    if (!none || iconsToLoad_.exchange(0) == 0)
        return;
    std::size_t loaded = 0;
    {
        const std::lock_guard guard(lock_);
        loaded = icons_.size();
    }
    if (!loaded && onMissing_) // called without the lock: the host's own locks are taken in the other order by the menu
        onMissing_({"Item pictures"}); // the icon field or the offsets to the texture no longer hold
    access_.log(std::format("inventory: {} pictures loaded, {} textures kept from garbage collection, {} without an object table entry",
                            loaded, iconsKept_, iconsUnkept_));
}

// A picture is handed to the menu 3 s after its Direct3D texture appears (the engine uploads the picture into it a
// little after creating it), if the texture object is still alive and still leads to the same Direct3D texture: Unreal 5
// games free them quickly despite the RootSet flag (seen in an open-world RPG), and the menu copies them at once. A dead one is loaded
// again.
void Inventory::settleIcons(Reader& ue)
{
    const auto now = std::chrono::steady_clock::now();
    for (IconJob& job : std::exchange(settling_, {})) {
        if (!sameTexture(ue, job)) {
            reloadFreed(job);
            continue;
        }
        const std::uintptr_t native = followIcon(job.texture);
        if (!native && now - job.loaded >= kRenderPatience) {
            access_.log(std::format("inventory: picture {} never made by the render thread", job.name));
            iconDone(job.definition);
            continue;
        }
        if (native != job.native) {
            job.native = native;
            job.seen = now;
        }
        if (!native || now - job.seen < std::chrono::seconds(3)) {
            settling_.push_back(std::move(job));
            continue;
        }
        if (iconReady_)
            iconReady_(native); // copied at the next frame
        const std::lock_guard guard(lock_);
        icons_[job.definition] = native;
        iconsLeft_.erase(job.definition);
    }
}

std::uintptr_t Inventory::followIcon(std::uintptr_t texture) const
{
    std::uintptr_t native = texture;
    for (const std::int32_t offset : manifest_.iconPath)
        if (!native || !access_.read(native + static_cast<std::uintptr_t>(offset), &native, 8))
            native = 0;
    return native;
}

void Inventory::loop()
{
    std::optional<Reader> ue;
    bool attachFailed = false; // said once
    for (;;) {
        std::function<void(Reader&)> task;
        {
            std::unique_lock guard(lock_);
            // Faster while pictures load, a few at a time.
            wake_.wait_for(guard, iconsPending_ || descriptionsPending_ ? std::chrono::milliseconds(50) : std::chrono::milliseconds(2000),
                           [this] { return !tasks_.empty() || (!iconsPending_ && !iconsAsked_.empty()); });
            if (!tasks_.empty()) {
                task = std::move(tasks_.front());
                tasks_.pop_front();
            }
        }
        if (!ue) {
            ue = attach(access_.read, reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr)));
            if (!ue) {
                // Not made yet, maybe: looked for again, the request taken kept for then.
                if (!std::exchange(attachFailed, true)) {
                    access_.log("inventory: no Unreal object table found yet");
                    setStatus(tr("Not an Unreal game"));
                }
                if (task) {
                    const std::lock_guard guard(lock_);
                    tasks_.push_front(std::move(task));
                }
                constexpr DWORD kAttachAgainMs = 5000;
                Sleep(kAttachAgainMs);
                continue;
            }
            if (std::exchange(attachFailed, false))
                setStatus(tr("Waiting for a game to be loaded"));
            const std::string hooked = calls::install(*ue, processEventSlot_);
            if (hooked.starts_with("error")) {
                access_.log("inventory: " + hooked);
                if (!calls::retryable(hooked)) {
                    setStatus(tr("Game functions cannot be called"));
                    return;
                }
                // A matter of timing: tried again in 2 s, the request taken kept for then.
                if (task) {
                    const std::lock_guard guard(lock_);
                    tasks_.push_front(std::move(task));
                }
                ue.reset();
                Sleep(2000);
                continue;
            }
        }
        // The catalog waits for a game to be loaded: some definitions load with the world. And for the character to be
        // there for 10 s: its reading calls the game, and a call into a part not set up yet (a save just loaded) crashed
        // the game. Not readable once (a title screen's world): tried again with another character, every 30 s at most,
        // since each try walks the object table.
        const auto now = std::chrono::steady_clock::now();
        constexpr int kMainTries = 3;
        constexpr auto kCharacterSettles = std::chrono::seconds(10), kTryCatalogAgain = std::chrono::seconds(30);
        const std::uintptr_t pawn = catalog().empty() || (mainEmpty_ && mainTries_ < kMainTries) ? ue->playerPawn() : 0;
        const std::int32_t pawnIndex = indexOf(access_.read, pawn); // a save loaded may make the new character at the old one's address
        if (pawnIndex >= 0 && (pawn != pawnSeen_ || pawnIndex != pawnSeenIndex_)) {
            pawnSeen_ = pawn;
            pawnSeenIndex_ = pawnIndex;
            pawnSince_ = now;
            catalogTries_ = 0;
        }
        if (pawn && now - pawnSince_ > kCharacterSettles && (waiting_ || now - catalogTried_ > kTryCatalogAgain)) {
            if (!waiting_)
                catalogTried_ = now;
            // The listed model asks the game hundreds of things: one it was too busy to answer fails the whole read.
            constexpr int kListedTries = 3;
            if (waiting_ || catalogTries_ < (manifest_.listed() ? kListedTries : 1)) {
                ++catalogTries_;
                const auto started = std::chrono::steady_clock::now();
                buildCatalog(*ue);
                // Not with descriptions pending (saved once they are read) nor an empty catalog (a title screen): a save
                // now would drop last time's texts.
                if (!descriptionsPending_ && !catalog().empty())
                    saveCache();
                access_.log(std::format("inventory: catalog read in {} ms",
                                        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count()));
                readCarried(*ue);
                carriedRead_ = true;
            }
        }
        // A request runs even without a catalog (gold needs none): taken from the queue, it would be lost otherwise.
        if (task) {
            task(*ue);
            continue;
        }
        if (catalog().empty())
            continue;
        // Every 2 s, so that the menu opens on what the character carries now. The handle model calls the game to read
        // its items: only while the inventory page has been opened in the last 30 s.
        const bool wanted = !(manifest_.handles() || manifest_.listed()) || std::chrono::steady_clock::now() - wanted_.load() < std::chrono::seconds(30);
        loadIcons(*ue); // nothing to do: the pictures asked looked at
        if (descriptionsPending_)
            loadDescriptions(*ue);
        if ((iconsPending_ || descriptionsPending_) && std::chrono::steady_clock::now() - lastRead_ < std::chrono::seconds(2))
            continue; // the 2 s pace for the rest
        lastRead_ = std::chrono::steady_clock::now();
        if (wanted)
            readCarried(*ue);
        prepare(*ue); // costs nothing once ready
    }
}

// Finds ahead what the first action needs, each a walk of the object table (6 s in an open-world RPG): the player's inventory
// and the objects of the classes the manifest names. Otherwise the player's first add waits for all of them. Until there
// is an inventory (main menu), tried every 30 s only, not to keep a core busy.
void Inventory::prepare(Reader& ue)
{
    const auto now = std::chrono::steady_clock::now();
    // Ready for this inventory, and the same character: nothing to do. (The periodic read may already have found the
    // inventory: what counts is that the other objects were looked for too.)
    if (preparedFor_ && preparedFor_ == owner_.found && sameOwner(ue))
        return;
    if (now - lastPrepare_ < std::chrono::seconds(30))
        return;
    lastPrepare_ = now;
    const std::uintptr_t inventory = owner(ue);
    if (!inventory)
        return;
    for (const ManifestCall* call : {&manifest_.create, &manifest_.handle, &manifest_.locked, &manifest_.gold})
        if (!call->objectClass.empty())
            instance(ue, call->objectClass);
    preparedFor_ = inventory;
    access_.log("inventory: ready for the first action");

    // What a game update may have broken: each call the manifest names, on the class it is called on.
    if (checked_)
        return;
    checked_ = true;
    std::vector<std::string> missing;
    const auto has = [&](std::uintptr_t structure, const std::string& function) {
        return function.empty() || (structure && calls::findFunction(ue, structure, function));
    };
    const std::uintptr_t ownerClass = ue.classOf(inventory);
    const auto classOf = [&](const ManifestCall& call) { return call.objectClass.empty() ? ownerClass : ue.findClass(call.objectClass); };
    if (!has(ownerClass, manifest_.give.function) || !has(classOf(manifest_.create), manifest_.create.function) ||
        !has(classOf(manifest_.handle), manifest_.handle.function))
        missing.push_back("Add items");
    if (!has(ownerClass, manifest_.remove.function))
        missing.push_back("Remove");
    if (hasGold() && !has(classOf(manifest_.gold), manifest_.gold.function))
        missing.push_back("Gold");
    for (const std::string& feature : missing)
        access_.log("inventory: not available in this game version: " + feature);
    if (!missing.empty() && onMissing_)
        onMissing_(missing);
}

} // namespace xm::unreal
