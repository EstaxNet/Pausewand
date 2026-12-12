#include "unreal/inventory.hpp"

#include "core/i18n.hpp"
#include "core/manifest_syntax.hpp"
#include "core/menu.hpp"
#include "core/unreal.hpp"
#include "unreal/calls.hpp"
#include "unreal/details.hpp"
#include "unreal/map_entry.hpp"
#include "unreal/text_cache.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <regex>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cstring>
#include <tuple>
#include <format>
#include <optional>
#include <unordered_set>
#include <thread>
#include <unordered_map>

namespace xm::unreal {
namespace {

// The marker Unreal shows for a text whose translation is missing: an item left over from development.
constexpr const char* kMissingText = "<MISSING STRING TABLE ENTRY>";
constexpr int kCacheChecks = 3; // the first saved texts used, checked against the game's (see cachedText)

std::string hex(std::uintptr_t value)
{
    return std::format("{:X}", value);
}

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
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string utf8(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), utf8.data(), size, nullptr, nullptr);
    return utf8;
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

// A definition's category from its class, when its tag has no parts: what the subclass adds to the catalog class's
// name ("ItemFoodDataAsset" under "ItemDataAsset": "Consumable").
std::string categoryOfClass(const std::string& name, const std::string& base)
{
    std::size_t prefix = 0, suffix = 0;
    while (prefix < name.size() && prefix < base.size() && name[prefix] == base[prefix])
        ++prefix;
    while (suffix < name.size() - prefix && suffix < base.size() && name[name.size() - 1 - suffix] == base[base.size() - 1 - suffix])
        ++suffix;
    // Cut between words only: "ItemFoodDataAsset" and "ItemDataAsset" share "eDataAsset", not just "DataAsset".
    while (prefix > 0 && prefix < name.size() && !std::isupper(static_cast<unsigned char>(name[prefix])))
        --prefix;
    while (suffix > 0 && !std::isupper(static_cast<unsigned char>(name[name.size() - suffix])))
        --suffix;
    const std::string middle = name.substr(prefix, name.size() - prefix - suffix);
    return middle.empty() ? "Other" : middle;
}

// A field of a structure or class (and its parents) by name: exact, with underscores read as spaces, or the start of a
// Blueprint structure field's name, which carries a generated suffix ("Quantity_76_AD4B...").
std::optional<Field> fieldNamed(const Reader& ue, std::uintptr_t structure, const std::string& name)
{
    std::string spaced = name;
    std::ranges::replace(spaced, '_', ' ');
    for (int depth = 0; structure && depth < kMaxClassDepth; ++depth, structure = ue.superOf(structure))
        for (const Field& field : ue.fields(structure))
            if (field.name == name || field.name == spaced || field.name.starts_with(name + "_"))
                return field;
    return std::nullopt;
}

// A class's default object (a function library's, to call its static functions on), found by its name; 0 if none.
std::uintptr_t defaultObject(const Reader& ue, const std::string& className)
{
    const std::string name = "Default__" + className;
    for (std::size_t i = 0, count = ue.objectCount(); i < count; ++i)
        if (const std::uintptr_t object = ue.object(i); object && ue.nameOf(object) == name)
            return object;
    return 0;
}

// First live instance of a class, or its default object when there is none (a function library), or 0. A template
// (a Blueprint's component archetype, "..._GEN_VARIABLE", whose Outer is a class) is not a live instance either: it
// comes first in the table, and a call on it changes nothing in the game (seen with an RPG's gold).
// Walks the whole object table.
std::uintptr_t firstInstance(const Reader& ue, const std::string& className)
{
    std::uintptr_t fallback = 0;
    for (std::size_t i = 0, count = ue.objectCount(); i < count; ++i)
        if (const std::uintptr_t object = ue.object(i); object && ue.isA(object, className)) {
            const bool isDefault = ue.nameOf(object).starts_with("Default__");
            if (!isDefault && !ue.isClass(ue.outerOf(object)))
                return object;
            if (isDefault && !fallback)
                fallback = object;
        }
    return fallback;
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

// firstInstance, remembered: a walk of the object table takes seconds, and these objects (a subsystem, the game
// state's components, a library's default object) live as long as the game, or the world, does.
std::uintptr_t Inventory::instance(Reader& ue, const std::string& className)
{
    if (const auto known = instances_.find(className); known != instances_.end() && ue.isA(known->second, className))
        return known->second;
    const std::uintptr_t found = firstInstance(ue, className);
    if (found)
        instances_[className] = found;
    return found;
}

// Finding the controller and the inventory walks the object table (seconds): kept while the controller still has
// the same pawn and the inventory the same Outer, as the Holder does for values. A load, or another hero, finds it again.
std::uintptr_t Inventory::owner(Reader& ue)
{
    if (owner_.found && ue.pawnOf(owner_.controller) == owner_.pawn && ue.outerOf(owner_.found) == owner_.parent)
        return owner_.found;
    owner_ = {};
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
                       : arg == "{count}"      ? std::to_string(slots.count)
                       : arg == "{tag}"        ? "copy:" + hex(slots.tagAddress)
                       : arg == "{handle}"     ? "hex:" + slots.handle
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
void Inventory::buildCatalog(Reader& ue)
{
    const std::uintptr_t textLibrary = defaultObject(ue, "KismetTextLibrary");
    const std::uintptr_t toString = textLibrary ? ue.findFunction(ue.classOf(textLibrary), "Conv_TextToString") : 0;
    textLibrary_ = textLibrary;
    toString_ = toString;
    textReturn_ = -1;
    for (const auto& p : toString ? ue.fields(toString) : std::vector<Field>{})
        if (p.flags & kReturnParm)
            textReturn_ = p.offset;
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
        setStatus(tr("Catalog not readable in this game version"));
        return;
    }

    std::vector<std::uintptr_t> definitions;
    for (std::size_t i = 0, count = ue.objectCount(); i < count; ++i)
        if (const std::uintptr_t object = ue.object(i); object && ue.isA(object, manifest_.catalogClass) && !ue.nameOf(object).starts_with("Default__"))
            definitions.push_back(object);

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
    std::ranges::sort(items, {}, [](const CatalogItem& item) { return std::tie(item.category, item.title); });
    access_.log(std::format("inventory: catalog of {} items ({} definitions)", items.size(), definitions.size()));
    descriptionQueue_ = std::move(descriptions);
    descriptionsPending_ = !descriptionQueue_.empty();
    const std::lock_guard guard(lock_);
    catalog_ = std::move(items);
    titles_ = std::move(titles);
    descriptions_.clear();
    status_.clear();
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
        // All zero: nothing to say (a quest item weighs nothing, a key has no price).
        if (!values.empty() && values.size() == found->second[i].size() && std::ranges::any_of(values, [](double v) { return v != 0.0; }))
            text += std::format("{}{}: {}", text.empty() ? "" : "\n", tr(manifest_.details[i].label.c_str()), detailText(values, language()));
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
std::uintptr_t Inventory::findRowTables(Reader& ue, std::vector<std::pair<std::uintptr_t, std::uintptr_t>>& tables,
                                        std::unordered_map<std::uintptr_t, std::uintptr_t>& defaults, const std::string& rowStructure)
{
    std::uintptr_t rowStruct = 0;
    const std::uintptr_t tableClass = ue.findClass("DataTable");
    const std::int32_t rowStructOffset = tableClass ? ue.offsetOf(tableClass, "RowStruct") : -1;
    for (std::size_t i = 0, count = ue.objectCount(); i < count && rowStructOffset >= 0; ++i) {
        const std::uintptr_t object = ue.object(i);
        if (!object)
            continue;
        if (ue.nameOf(object).starts_with("Default__")) {
            defaults.emplace(ue.classOf(object), object);
            continue;
        }
        if (!ue.isA(object, "DataTable"))
            continue;
        std::uintptr_t structure = 0;
        access_.read(object + static_cast<std::uintptr_t>(rowStructOffset), &structure, 8);
        if (structure && ue.nameOf(structure) == rowStructure) {
            rowStruct = structure;
            // RowMap is not reflected: a TMap<FName, uint8*> right after RowStruct.
            tables.emplace_back(object, object + static_cast<std::uintptr_t>(rowStructOffset) + 8);
        }
    }
    return rowStruct;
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
    std::vector<std::pair<std::uintptr_t, std::uintptr_t>> tables; // table, its RowMap
    std::unordered_map<std::uintptr_t, std::uintptr_t> defaults;    // class -> its default object
    const std::uintptr_t rowStruct = findRowTables(ue, tables, defaults, manifest_.catalogClass);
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
        setStatus(tr("Catalog not readable in this game version"));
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
        std::uintptr_t data = 0;
        std::int32_t count = 0;
        access_.read(rowMap, &data, 8);
        access_.read(rowMap + 8, &count, 4);
        std::string category = ue.nameOf(table);
        if (category.starts_with("DT_"))
            category = category.substr(3);
        int kept = 0;
        // shortcut: a RowMap with removed rows (holes in its sparse array) would show stale rows; cooked tables have none.
        for (std::int32_t r = 0; r < std::clamp(count, 0, 100000); ++r) {
            std::uintptr_t row = 0;
            access_.read(data + 24 * static_cast<std::uintptr_t>(r) + 8, &row, 8);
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
    std::ranges::sort(items, {}, [](const CatalogItem& item) { return std::tie(item.category, item.title); });
    access_.log(std::format("inventory: catalog of {} items from rows of {}: {}{}", items.size(), manifest_.catalogClass, read,
                            manifest_.descriptionField.empty() ? "" : std::format(", {} descriptions", descriptions.size())));
    descriptionQueue_ = std::move(descriptions);
    descriptionsPending_ = !descriptionQueue_.empty();
    const std::lock_guard guard(lock_);
    catalog_ = std::move(items);
    titles_ = std::move(titles);
    descriptions_.clear();
    status_.clear();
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
        for (std::int32_t i = 0; i < std::clamp(count, 0, 10000); ++i) {
            const std::uintptr_t entry = data + stride * static_cast<std::uintptr_t>(i);
            std::uintptr_t itemClass = 0;
            std::int32_t quantity = 0;
            access_.read(entry + static_cast<std::uintptr_t>(rowDefinitionOffset_), &itemClass, 8);
            access_.read(entry + static_cast<std::uintptr_t>(rowCountOffset_), &quantity, 4);
            if (!itemClass || quantity <= 0)
                continue;
            const auto title = titles.find(itemClass);
            list.push_back({entry, itemClass, title != titles.end() && !title->second.empty() ? title->second : ue.nameOf(itemClass), quantity,
                            excludedDefinitions_.contains(itemClass)});
        }
    }
    std::ranges::stable_sort(list, {}, &CarriedItem::title);
    const std::lock_guard guard(lock_);
    carried_ = std::move(list);
}

// The names model's catalog: every row of the DataTables whose row structure is the manifest's, an item's id being its
// row's name (the RowMap's key), the definition the row itself. Title, description and picture are fields of the row;
// the category the catalog line's fifth word, a text field of the row (its subhead), else the table's name.
void Inventory::buildNames(Reader& ue)
{
    std::vector<std::pair<std::uintptr_t, std::string>> titles;
    std::deque<std::pair<std::uintptr_t, std::uintptr_t>> descriptions;
    // idNames_ is not cleared: the menu's copy of the catalog keeps pointing into it until it takes the new one (a few
    // hundred bytes per read). The lookups are made again, and given back if the main catalog cannot be read.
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
    mainEmpty_ = items.empty();
    mainTries_ = mainEmpty_ ? mainTries_ + 1 : 0;
    for (std::size_t s = 0; s < manifest_.sections.size(); ++s)
        if (auto more = namesOf(ue, manifest_.sections[s], s + 1, titles, descriptions))
            std::ranges::move(*more, std::back_inserter(items));
    std::ranges::sort(items, {}, [](const CatalogItem& item) { return std::tie(item.category, item.title); });
    descriptionQueue_ = std::move(descriptions);
    descriptionsPending_ = !descriptionQueue_.empty();
    const std::lock_guard guard(lock_);
    catalog_ = std::move(items);
    titles_ = std::move(titles);
    descriptions_.clear();
    status_.clear();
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
    std::vector<std::pair<std::uintptr_t, std::uintptr_t>> tables; // table, its RowMap
    std::unordered_map<std::uintptr_t, std::uintptr_t> defaults;
    const std::uintptr_t rowStruct = findRowTables(ue, tables, defaults, source.catalogClass);
    const auto title = rowStruct ? fieldNamed(ue, rowStruct, source.titleField) : std::nullopt;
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
    if (!title || (title->type != "TextProperty" && keyedKey_ < 0)) {
        access_.log(std::format("inventory: rows not readable ({} tables of {}, title {})", tables.size(), source.catalogClass,
                                title ? "not a text" : "-"));
        if (section == 0)
            setStatus(tr("Catalog not readable in this game version"));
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
        std::uintptr_t data = 0;
        std::int32_t count = 0;
        access_.read(rowMap, &data, 8);
        access_.read(rowMap + 8, &count, 4);
        std::string tableName = ue.nameOf(table);
        if (tableName.starts_with("DT_"))
            tableName = tableName.substr(3);
        // shortcut: a RowMap with removed rows (holes in its sparse array) would show stale rows; cooked tables have none.
        for (std::int32_t r = 0; r < std::clamp(count, 0, 100000); ++r) {
            const std::uintptr_t pair = data + 24 * static_cast<std::uintptr_t>(r); // the row's name, then its bytes
            std::uint32_t name[2] = {};
            std::uintptr_t row = 0;
            access_.read(pair, name, 8);
            access_.read(pair + 8, &row, 8);
            const std::string tag = name[0] ? ue.name(name[0], name[1]) : "";
            if (!row || tag.empty() || !seen.insert(tag).second)
                continue;
            const std::string text = cachedText(ue, keyOf(tag, source.titleField), row + static_cast<std::uintptr_t>(title->offset));
            if (text.empty())
                continue; // a row the game never shows (no name)
            std::string category = tableName;
            if (grouped && grouped->enumeration) { // an enum: its value's name ("Book", "Letter")
                std::int64_t value = 0;
                access_.read(row + static_cast<std::uintptr_t>(grouped->offset), &value, static_cast<std::size_t>(std::clamp(grouped->size, 1, 8)));
                for (const auto& [number, kind] : kinds)
                    if (number == value)
                        category = displayName(kind); // "MemoryFlower": "Memory Flower"
            } else if (grouped && (grouped->type == "TextProperty" || keyedKey_ >= 0))
                if (std::string subhead = cachedText(ue, keyOf(tag, source.categoryField), row + static_cast<std::uintptr_t>(grouped->offset));
                    !subhead.empty())
                    category = std::move(subhead);
            titles.emplace_back(row, text);
            if (excluded(tag, text, category)) {
                excludedDefinitions_[row] = true;
                continue;
            }
            items.push_back({tag, text, category, row, pair, row});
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
    constexpr std::string_view kRowName = "{row}"; // in an ids line of one word: where the row's name goes
    if (const std::size_t row = source.idsPattern.find(kRowName); row != std::string::npos && source.idsValid.empty()) {
        // Ids made of the rows' names ("AC_{row}": the game adds AC_Loot for the row Loot): those the engine knows, found
        // in its names (asking Conv_StringToName would make any text a name, a row without an id of its own included);
        // the walk stops once every one is found.
        const auto idOf = [&](const CatalogItem& item) { return std::string(source.idsPattern).replace(row, kRowName.size(), item.tag); };
        std::unordered_set<std::string> texts;
        for (const CatalogItem& item : items)
            texts.insert(idOf(item));
        std::unordered_map<std::string, std::uint64_t> named;
        ue.forEachName([&](std::uint32_t index, const std::string& text) {
            if (texts.contains(text))
                named.emplace(text, index);
            return named.size() < texts.size();
        });
        std::erase_if(items, [&](CatalogItem& item) {
            const auto id = named.find(idOf(item));
            if (id == named.end())
                return true;
            item.tag = id->first;
            idNames_.push_back({static_cast<std::uint32_t>(id->second), static_cast<std::uint32_t>(id->second >> 32)});
            item.tagAddress = reinterpret_cast<std::uintptr_t>(idNames_.back().data()); // {tag}: this id, copied from here
            return false;
        });
        access_.log(std::format("inventory: {} ids made of row names ({})", items.size(), source.idsPattern));
    } else if (!source.idsPattern.empty()) {
        // Items added by the game's own ids, not by row names: each row keeps the id whose picture is its own; a row
        // without one cannot be added, and is left out.
        const auto ids = findIds(ue, items, source, section);
        std::erase_if(items, [&](CatalogItem& item) {
            const auto id = ids.find(item.definition);
            if (id == ids.end())
                return true;
            item.tag = id->second.second;
            idNames_.push_back({static_cast<std::uint32_t>(id->second.first), static_cast<std::uint32_t>(id->second.first >> 32)});
            item.tagAddress = reinterpret_cast<std::uintptr_t>(idNames_.back().data()); // {tag}: this id, copied from here
            return false;
        });
        // Rows given one id are one item (a weapon's copies for a scene): the shortest title stays.
        std::ranges::stable_sort(items, {}, [](const CatalogItem& item) { return std::pair{item.tag, item.title.size()}; });
        const auto [first, last] = std::ranges::unique(items, {}, &CatalogItem::tag);
        items.erase(first, last);
    }
    // Rows left out (no id, a copy of another) are no item: their texts are not read.
    std::unordered_set<std::uintptr_t> kept;
    for (const CatalogItem& item : items)
        kept.insert(item.definition);
    titles.erase(std::remove_if(titles.begin() + static_cast<std::ptrdiff_t>(titlesFrom), titles.end(),
                                [&](const auto& entry) { return !kept.contains(entry.first); }),
                 titles.end());
    for (auto at = descriptions.begin() + static_cast<std::ptrdiff_t>(descriptionsFrom); at != descriptions.end();)
        at = kept.contains(at->first) ? at + 1 : descriptions.erase(at);
    for (const CatalogItem& item : items)
        rowTags_[item.definition] = keyOf(item.tag, source.descriptionField); // its description's key
    access_.log(std::format("inventory: catalog of {} items from rows of {} by name ({} tables)", items.size(), source.catalogClass,
                            tables.size()));
    return items;
}

// The names model's ids, for a game whose rows are named otherwise: the engine's names matching the ids line's pattern
// that the owner's valid function accepts, each matched to the row whose icon field holds the picture the owner's icon
// function gives for it (a soft object path, compared by its package and asset names). Both asked in batches, one pass
// of the game thread each. Row (its address) -> id.
std::unordered_map<std::uintptr_t, std::pair<std::uint64_t, std::string>> Inventory::findIds(Reader& ue, const std::vector<CatalogItem>& items,
                                                                                             const ManifestInventory& source, std::size_t section)
{
    // An id as an FName's 8 bytes: its index, then its number ("Weapon_Material" numbered 20 is Weapon_Material_19).
    std::unordered_map<std::uintptr_t, std::pair<std::uint64_t, std::string>> out;
    const std::uintptr_t inventory = owner(ue);
    // No valid function ("-"): an id is valid when the icon function gives it a picture.
    const bool byPicture = source.idsValid == "-";
    const std::uintptr_t valid = inventory && !byPicture ? calls::findFunction(ue, ue.classOf(inventory), source.idsValid) : 0;
    const std::uintptr_t icon = inventory ? calls::findFunction(ue, ue.classOf(inventory), source.idsIcon) : 0;
    const auto rowIcon = items.empty() ? std::nullopt : fieldNamed(ue, ue.findStruct(source.catalogClass), source.idsRowIcon);
    if ((!valid && !byPicture) || !icon || !rowIcon) {
        access_.log(std::format("inventory: ids not found ({} {} {})", valid ? "-" : source.idsValid, icon ? "-" : source.idsIcon,
                                rowIcon ? "-" : source.idsRowIcon));
        return out;
    }
    std::regex pattern;
    try {
        pattern = std::regex(source.idsPattern);
    } catch (const std::regex_error&) {
        access_.log("inventory: the ids pattern is not a regular expression");
        return out;
    }
    // The ids found last time (the text cache keeps them, with how many rows the catalog had and they matched): asked
    // first, a few hundred names instead of every one the pattern takes. The whole search again when the catalog's rows
    // changed in number (a game update adding items) or the ids match fewer. Kept by everything the search depends on.
    const std::string remembered = std::format("ids:{}|{}|{}|{}|{}", section, source.catalogClass, source.idsPattern, source.idsValid,
                                               source.idsIcon);
    const auto [before, rowsBefore] = rememberedIds(remembered, items.size());
    const IdsSearch how{std::move(pattern), valid, icon, *rowIcon};
    std::vector<std::string> keep; // the ids of the rows matched, saved for next time
    const auto remember = [&] {
        rememberIds(remembered, items.size(), out.size(), keep);
        return out;
    };
    if (!before.empty()) {
        out = searchIds(ue, items, source, section, &before, how, keep);
        if (out.size() >= rowsBefore)
            return remember();
        access_.log(std::format("inventory: the {} ids found last time match {} rows of {}: every name asked again", before.size(),
                                out.size(), rowsBefore));
        keep.clear();
    }
    out = searchIds(ue, items, source, section, nullptr, how, keep);
    return remember();
}

// The ids saved under `key` ("<rows in the catalog> <rows matched> <ids>..."), and how many rows they matched; none if
// the catalog had another number of rows then (a game update adding items).
std::pair<std::unordered_set<std::string>, std::size_t> Inventory::rememberedIds(const std::string& key, std::size_t rows) const
{
    std::unordered_set<std::string> ids;
    std::size_t rowsThen = 0, matched = 0;
    if (const auto hit = cached_.find(key); hit != cached_.end()) {
        std::istringstream words(hit->second);
        if (words >> rowsThen >> matched && rowsThen == rows)
            for (std::string word; words >> word;)
                ids.insert(word);
    }
    return {std::move(ids), matched};
}

// The ids saved under `key` for the next session (with the text cache), as rememberedIds reads them.
void Inventory::rememberIds(const std::string& key, std::size_t rows, std::size_t matched, const std::vector<std::string>& ids)
{
    std::string saved = std::format("{} {}", rows, matched);
    for (const std::string& id : ids)
        saved += " " + id;
    used_[key] = std::move(saved);
}

// The engine's names for these texts (an FName's index, then its number), asked of KismetStringLibrary's
// Conv_StringToName in one pass of the game thread; none if it cannot be (its default object looked for once).
std::vector<std::pair<std::uint64_t, std::string>> Inventory::namesOf(Reader& ue, const std::unordered_set<std::string>& texts)
{
    std::vector<std::pair<std::uint64_t, std::string>> out;
    if (!stringLibrary_)
        stringLibrary_ = defaultObject(ue, "KismetStringLibrary");
    const std::uintptr_t toName = stringLibrary_ ? ue.findFunction(ue.classOf(stringLibrary_), "Conv_StringToName") : 0;
    std::int32_t returnAt = -1;
    for (const Field& p : toName ? ue.fields(toName) : std::vector<Field>{})
        if (p.flags & kReturnParm)
            returnAt = p.offset;
    if (returnAt < 0)
        return out;
    // shortcut: names passed as ASCII text arguments, as the ids pattern takes; another script would not be asked.
    std::vector<std::string> asked(texts.begin(), texts.end());
    std::vector<std::vector<std::uint8_t>> params(asked.size());
    std::vector<void*> blocks;
    for (std::size_t i = 0; i < asked.size(); ++i) {
        if (!calls::fillParams(ue, access_.read, toName, {"text:" + asked[i]}, params[i]).empty() ||
            static_cast<std::size_t>(returnAt) + 8 > params[i].size())
            return out;
        blocks.push_back(params[i].data());
    }
    if (!calls::callEach(stringLibrary_, toName, blocks).empty())
        return out;
    for (std::size_t i = 0; i < asked.size(); ++i) {
        std::uint64_t name = 0;
        std::memcpy(&name, params[i].data() + returnAt, 8);
        if (static_cast<std::uint32_t>(name))
            out.emplace_back(name, asked[i]);
    }
    return out;
}

// One search of findIds: the engine's names that the pattern takes (all of them, or only those in `only`), each asked of
// the valid function (or weighed by its picture), then matched to the rows by picture; `keep` gets the ids of the rows
// matched (variants included, a numbered id by its base name), for the next search.
std::unordered_map<std::uintptr_t, std::pair<std::uint64_t, std::string>> Inventory::searchIds(
    Reader& ue, const std::vector<CatalogItem>& items, const ManifestInventory& source, std::size_t section,
    const std::unordered_set<std::string>* only, const IdsSearch& how, std::vector<std::string>& keep)
{
    std::unordered_map<std::uintptr_t, std::pair<std::uint64_t, std::string>> out;
    const std::uintptr_t inventory = owner(ue);
    const bool byPicture = source.idsValid == "-";
    // A soft object path's package and asset names (FSoftObjectPtr: a weak pointer, a tag, then the path).
    const auto pictureOf = [&](const std::uint8_t* soft) {
        std::uint32_t names[4] = {};
        std::memcpy(names, soft + 0x10, 16);
        return names[0] ? ue.name(names[0], names[1]) + "." + ue.name(names[2], names[3]) : std::string{};
    };
    // The names given: asked of the engine (KismetStringLibrary.Conv_StringToName, in one pass of the game thread)
    // rather than found among its 278,000 (a walk of seconds). Every name the pattern takes: the engine's table walked.
    std::vector<std::pair<std::uint64_t, std::string>> names = only ? namesOf(ue, *only) : decltype(names){};
    if (!only)
        ue.forEachName([&](std::uint32_t index, const std::string& text) {
            if (std::ranges::all_of(text, [](char c) { return c > 0x20 && c < 0x7F; }) && std::regex_match(text, how.pattern))
                names.emplace_back(index, text);
            return true;
        });
    // Each function takes the name first; the answer is its return value. Its bool parameters set, when the ids line says.
    const auto layout = [&](std::uintptr_t function) {
        std::int32_t nameAt = -1, answerAt = -1, size = 16;
        std::vector<std::int32_t> boolsAt;
        for (const Field& p : ue.fields(function)) {
            if (p.type == "NameProperty" && nameAt < 0 && !(p.flags & kReturnParm))
                nameAt = p.offset;
            if (p.flags & kReturnParm)
                answerAt = p.offset;
            else if (p.type == "BoolProperty" && source.idsBoolsSet)
                boolsAt.push_back(p.offset);
            size = std::max(size, p.offset + p.size);
        }
        return std::tuple{nameAt, answerAt, static_cast<std::size_t>(size) + 16, boolsAt};
    };
    const auto ask = [&](std::uintptr_t function, const std::vector<std::pair<std::uint64_t, std::string>>& asked,
                         const std::function<void(std::size_t, const std::uint8_t*)>& answer) {
        const auto [nameAt, answerAt, block, boolsAt] = layout(function);
        if (nameAt < 0 || answerAt < 0)
            return false;
        constexpr std::size_t kBatch = 4096;
        for (std::size_t first = 0; first < asked.size(); first += kBatch) {
            const std::size_t count = std::min(kBatch, asked.size() - first);
            std::vector<std::uint8_t> params(block * count, 0);
            std::vector<void*> blocks;
            for (std::size_t i = 0; i < count; ++i) {
                std::memcpy(params.data() + i * block + nameAt, &asked[first + i].first, 8);
                for (const std::int32_t at : boolsAt)
                    params[i * block + static_cast<std::size_t>(at)] = 1;
                blocks.push_back(params.data() + i * block);
            }
            if (!calls::callEach(inventory, function, blocks).empty())
                return false;
            for (std::size_t i = 0; i < count; ++i)
                answer(first + i, params.data() + i * block + answerAt);
        }
        return true;
    };
    std::vector<std::pair<std::uint64_t, std::string>> ids;
    if (byPicture)
        ids = names; // weighed by their pictures below. shortcut: every name the pattern takes is one call (278,000
                     // names: 10 s of batches, the game thread held a moment for each); a narrower pattern costs less
    else
        ask(how.valid, names, [&](std::size_t i, const std::uint8_t* yes) {
            if (*yes)
                ids.push_back(names[i]);
        });
    // Numbered variants: an id not ending in a digit may stand for a family the game numbers in its FName ("Weapon_Material"
    // numbered 1 to 99), which no name of the table spells out.
    std::vector<std::pair<std::uint64_t, std::string>> numbered;
    for (const auto& [name, text] : byPicture ? decltype(ids){} : ids) // by picture, every name is a candidate: too many
        if (!text.empty() && !std::isdigit(static_cast<unsigned char>(text.back())))
            for (std::uint64_t number = 1; number < 100; ++number)
                numbered.emplace_back(name | number << 32, std::format("{}_{}", text, number - 1));
    if (!byPicture)
        ask(how.valid, numbered, [&](std::size_t i, const std::uint8_t* yes) {
        if (*yes)
            ids.push_back(numbered[i]);
    });
    // Several ids with one picture are one item in its variants ("Tang", "Tang_Carriage"): the shortest is added, the
    // others are known as it when carried.
    std::unordered_map<std::string, std::pair<std::uint64_t, std::string>> idOfPicture;
    std::unordered_map<std::string, std::vector<std::string>> idsOfPicture;
    ask(how.icon, ids, [&](std::size_t i, const std::uint8_t* soft) {
        if (const std::string picture = pictureOf(soft); !picture.empty()) {
            if (const auto [at, made] = idOfPicture.emplace(picture, ids[i]); !made && ids[i].second.size() < at->second.second.size())
                at->second = ids[i];
            idsOfPicture[picture].push_back(ids[i].second);
        }
    });
    // A picture the game gives to many names is its default, for a name it does not know: no id's own.
    constexpr std::size_t kDefaultPicture = 8;
    if (byPicture) { // ids a valid function accepted may share a picture (a numbered family): they stay
        const auto most = std::ranges::max_element(idsOfPicture, {}, [](const auto& entry) { return entry.second.size(); });
        if (most != idsOfPicture.end() && most->second.size() > kDefaultPicture) {
            access_.log(std::format("inventory: {} given to {} names, the game's default: left out", most->first, most->second.size()));
            idOfPicture.erase(most->first);
        }
    }
    for (const auto& [picture, id] : idOfPicture)
        for (const std::string& alias : idsOfPicture[picture])
            if (alias != id.second)
                aliases_[sectionKey(section, alias)] = id.second;
    std::unordered_set<std::string> matched; // pictures given to a row
    for (const CatalogItem& item : items) {
        std::uint8_t soft[40] = {};
        access_.read(item.definition + static_cast<std::uintptr_t>(how.rowIcon.offset), soft, sizeof(soft));
        if (const std::string picture = pictureOf(soft); idOfPicture.contains(picture)) {
            out.emplace(item.definition, idOfPicture[picture]);
            matched.insert(picture);
        }
    }
    // Kept by the name the engine's table spells: a numbered id ("Weapon_Material_19") by its base, numbered again.
    std::unordered_map<std::string, std::string> baseOf;
    for (const auto& [name, text] : ids)
        baseOf.emplace(text, ue.name(static_cast<std::uint32_t>(name)));
    for (const std::string& picture : matched)
        for (const std::string& id : idsOfPicture[picture])
            keep.push_back(baseOf.contains(id) ? baseOf[id] : id);
    std::ranges::sort(keep);
    keep.erase(std::ranges::unique(keep).begin(), keep.end());
    access_.log(std::format("inventory: {} ids of {} names, {} rows matched by picture", byPicture ? idOfPicture.size() : ids.size(),
                            names.size(), out.size()));
    return out;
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
    for (std::size_t i = 0, count = idAt >= 0 && countAt >= 0 ? ue.objectCount() : 0; i < count; ++i) {
        const std::uintptr_t object = ue.object(i);
        if (!object || ue.classOf(object) != carriedClass || ue.outerOf(object) != inventory)
            continue;
        std::uint32_t name[2] = {};
        std::int32_t quantity = 0;
        access_.read(object + static_cast<std::uintptr_t>(idAt), name, 8);
        access_.read(object + static_cast<std::uintptr_t>(countAt), &quantity, 4);
        const auto* known = rowOf(0, name[0] ? ue.name(name[0], name[1]) : "");
        if (quantity <= 0 || !known)
            continue; // not in the catalog: a key its tables do not list
        list.push_back({object, known->first, known->second, quantity, excludedDefinitions_.contains(known->first)});
    }
    askSections(ue, inventory, rowOf);
    std::ranges::copy(sectionCarried_, std::back_inserter(list));
    std::ranges::stable_sort(list, {}, &CarriedItem::title);
    const std::lock_guard guard(lock_);
    carried_ = std::move(list);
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
    const std::uintptr_t inventory = owner(ue);
    if (manifest_.handles()) {
        readEntries(ue, inventory);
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
        const std::lock_guard guard(lock_);
        carried_.clear();
        return;
    }
    std::uintptr_t data = 0;
    std::int32_t count = 0;
    access_.read(inventory + static_cast<std::uintptr_t>(arrayOffset), &data, 8);
    access_.read(inventory + static_cast<std::uintptr_t>(arrayOffset) + 8, &count, 4);
    std::unordered_map<std::uintptr_t, CarriedItem> items;
    std::vector<std::uintptr_t> order;
    for (std::int32_t i = 0; i < std::clamp(count, 0, 10000); ++i) {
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
    for (std::size_t i = 0, total = ue.objectCount(); i < total; ++i) {
        const std::uintptr_t object = ue.object(i);
        const auto found = object ? items.find(ue.outerOf(object)) : items.end();
        if (found == items.end())
            continue;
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
    }
    std::vector<CarriedItem> list;
    for (const std::uintptr_t item : order)
        list.push_back(items[item]);
    std::ranges::stable_sort(list, {}, &CarriedItem::title);
    const std::lock_guard guard(lock_);
    carried_ = std::move(list);
}

// The handle model: the owner's items function returns entries (definition pointer, int32 quantity). Whether the
// game keeps an item (quest item) is asked once per definition.
void Inventory::readEntries(Reader& ue, std::uintptr_t inventory)
{
    std::vector<std::uint8_t> array;
    const std::string failed = inventory ? call(ue, inventory, {{}, manifest_.itemsFunction, {}}, {}, &array) : "no character";
    std::vector<CarriedItem> list;
    if (!failed.empty())
        access_.log("inventory: reading the items carried: " + failed);
    if (failed.empty() && array.size() >= 12) {
        // shortcut: the array the game returns is its allocation and is never freed (a few KB each time the
        // inventory page opens); upgrade by reading the owner's item field once its layout is known.
        std::uintptr_t data = 0;
        std::int32_t count = 0;
        std::memcpy(&data, array.data(), 8);
        std::memcpy(&count, array.data() + 8, 4);
        const auto titles = titlesCopy();
        const auto size = static_cast<std::uintptr_t>(manifest_.itemSize);
        for (std::int32_t i = 0; i < std::clamp(count, 0, 10000); ++i) {
            const std::uintptr_t entry = data + size * static_cast<std::uintptr_t>(i);
            std::uintptr_t definition = 0;
            std::int32_t quantity = 0;
            access_.read(entry + static_cast<std::uintptr_t>(manifest_.itemDefinitionOffset), &definition, 8);
            access_.read(entry + static_cast<std::uintptr_t>(manifest_.itemCountOffset), &quantity, 4);
            if (!definition)
                continue;
            const auto title = titles.find(definition);
            CarriedItem item{definition, definition, title != titles.end() && !title->second.empty() ? title->second : ue.nameOf(definition), quantity, false};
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
    std::ranges::stable_sort(list, {}, &CarriedItem::title);
    const std::lock_guard guard(lock_);
    carried_ = std::move(list);
}

void Inventory::add(const CatalogItem& item, int count)
{
    post([this, item, count](Reader& ue) {
        const std::uintptr_t inventory = owner(ue);
        std::string failed = inventory ? "" : "no character";
        Slots slots{.definition = item.definition, .tagAddress = item.tagAddress, .count = count, .owner = inventory};
        if (failed.empty() && manifest_.rows()) {
            // A copy of the catalog row, its quantity set: the game copies it into the inventory.
            std::vector<std::uint8_t> row(static_cast<std::size_t>(std::max(rowSize_, 0)));
            if (row.empty() || rowCountOffset_ < 0 || rowCountOffset_ + 4 > rowSize_ || !access_.read(item.row, row.data(), row.size()))
                failed = "catalog row not readable";
            if (failed.empty()) {
                std::memcpy(row.data() + rowCountOffset_, &count, 4);
                for (const std::uint8_t byte : row)
                    slots.row += std::format("{:02X}", byte);
            }
        } else if (failed.empty() && manifest_.handles()) {
            failed = makeHandle(ue, inventory, item.definition, slots.handle);
        } else if (manifest_.names()) {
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
        readCarried(ue);
    });
}

void Inventory::remove(const CarriedItem& item, int count)
{
    post([this, item, count](Reader& ue) {
        // The menu may show a list older than the last change: only an item still carried is removed, and the
        // quantity is the one carried now.
        readCarried(ue);
        const auto now = carried();
        const auto current = std::ranges::find(now, item.object, &CarriedItem::object);
        if (current == now.end() || current->locked) {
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
    return {icons_.size(), iconsPending_ ? iconsToLoad_.load() : icons_.size()};
}

std::uintptr_t Inventory::icon(std::uintptr_t definition) const
{
    const std::lock_guard guard(lock_);
    const auto found = icons_.find(definition);
    return found == icons_.end() ? 0 : found->second;
}

// Each picture: the texture object, loaded through the game's own KismetSystemLibrary.LoadAsset_Blocking when the
// field is a soft reference (a load blocks the game thread a moment: two per pass); kept from garbage collection
// (RootSet internal flag); then the manifest's offsets down to the Direct3D texture, which the render thread creates
// a little after the load: retried.
// Loads per picture whose texture the game freed before it was handed (loaded again each time).
constexpr int kIconTries = 200;
// How long the render thread may take to make a loaded picture's Direct3D texture: a time, not a count of tries, since
// the last pictures of the queue come back at every pass (50 ms), and the game makes them at its own pace (seconds,
// more while it streams a world).
constexpr std::chrono::minutes kRenderPatience{2};

bool Inventory::loadTexture(Reader& ue, IconJob& job)
{
    std::vector<std::uint8_t> returned;
    if (!iconSoft_)
        access_.read(job.source, &job.texture, 8);
    else if (systemLibrary_ && call(ue, systemLibrary_, {{}, "LoadAsset_Blocking", {"copy:" + hex(job.source)}}, {}, &returned).empty() &&
             returned.size() >= 8)
        std::memcpy(&job.texture, returned.data(), 8);
    if (!job.texture) {
        access_.log(std::format("inventory: no picture loaded for {}", hex(job.definition)));
        return false;
    }
    job.name = ue.nameOf(job.texture);
    job.loaded = std::chrono::steady_clock::now();
    if (calls::keep(ue, job.texture))
        ++iconsKept_;
    else
        ++iconsUnkept_;
    return true;
}

bool Inventory::sameTexture(const Reader& ue, const IconJob& job) const
{
    return ue.itemOf(job.texture) && ue.nameOf(job.texture) == job.name;
}

void Inventory::reloadFreed(IconJob& job)
{
    ++job.tries;
    job.texture = job.native = 0;
    iconQueue_.push_front(job);
}

void Inventory::loadIcons(Reader& ue)
{
    if (manifest_.iconField.empty() || manifest_.iconPath.empty()) {
        iconsQueued_ = true;
        return;
    }
    if (!iconsQueued_) {
        iconsQueued_ = true;
        std::unordered_set<std::uintptr_t> carriedDefinitions, queued;
        for (const CarriedItem& item : carried())
            carriedDefinitions.insert(item.definition);
        const auto items = catalog();
        for (const bool carriedPass : {true, false})
            for (const CatalogItem& item : items)
                if (item.iconSource && carriedDefinitions.contains(item.definition) == carriedPass && queued.insert(item.definition).second)
                    iconQueue_.push_back({item.definition, item.iconSource});
        iconsToLoad_ = iconQueue_.size();
        access_.log(std::format("inventory: {} pictures to load", iconQueue_.size()));
        if (iconSoft_ && !systemLibrary_)
            systemLibrary_ = defaultObject(ue, "KismetSystemLibrary");
    }
    // Loads wait for a settled world: a picture asked while the game leaves for another map froze it (calls::worldSettled).
    const bool settled = !iconSoft_ || iconQueue_.empty() || calls::worldSettled(ue);
    for (int n = 0; n < 2 && settled && !iconQueue_.empty(); ++n) {
        IconJob job = iconQueue_.front();
        iconQueue_.pop_front();
        if (!job.texture && !loadTexture(ue, job))
            continue;
        const bool alive = sameTexture(ue, job);
        if (const std::uintptr_t native = alive ? followIcon(job.texture) : 0) {
            job.native = native;
            job.seen = std::chrono::steady_clock::now();
            settling_.push_back(std::move(job));
        } else if (!alive && job.tries + 1 < kIconTries) {
            reloadFreed(job); // freed before the render thread made it (the game frees despite RootSet)
        } else if (alive && std::chrono::steady_clock::now() - job.loaded < kRenderPatience) {
            iconQueue_.push_back(job); // the render thread has not made it yet
        } else {
            access_.log(std::format("inventory: picture {} {}", job.name,
                                    alive ? "never made by the render thread" : "freed by the game at each load"));
        }
    }
    settleIcons(ue);
    if (iconQueue_.empty() && settling_.empty() && iconsPending_ && iconsToLoad_ > 0 && onMissing_) {
        bool none = false;
        {
            const std::lock_guard guard(lock_);
            none = icons_.empty();
        }
        if (none) // called without the lock: the host's own locks are taken in the other order by the menu
            onMissing_({"Item pictures"}); // the icon field or the offsets to the texture no longer hold
    }
    if (iconQueue_.empty() && settling_.empty() && iconsPending_) {
        std::size_t loaded = 0;
        {
            const std::lock_guard guard(lock_);
            loaded = icons_.size();
        }
        access_.log(std::format("inventory: {} pictures loaded, {} textures kept from garbage collection, {} without an object table entry",
                                loaded, iconsKept_, iconsUnkept_));
    }
    iconsPending_ = !iconQueue_.empty() || !settling_.empty();
}

// A picture is handed to the menu 3 s after its Direct3D texture appears (the engine uploads the picture into it a
// little after creating it), if the texture object is still alive and still leads to the same Direct3D texture: Unreal 5
// games free them quickly despite the RootSet flag (seen in an open-world RPG), and the menu copies them at once. A dead one is loaded
// again.
void Inventory::settleIcons(Reader& ue)
{
    const auto now = std::chrono::steady_clock::now();
    std::vector<IconJob> waiting;
    for (IconJob& job : settling_) {
        if (now - job.seen < std::chrono::seconds(3)) {
            waiting.push_back(std::move(job));
            continue;
        }
        if (sameTexture(ue, job) && followIcon(job.texture) == job.native) {
            if (iconReady_)
                iconReady_(job.native); // copied at the next frame
            const std::lock_guard guard(lock_);
            icons_[job.definition] = job.native;
        } else if (job.tries + 1 < kIconTries) {
            reloadFreed(job); // freed meanwhile
        }
    }
    settling_ = std::move(waiting);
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
    for (;;) {
        std::function<void(Reader&)> task;
        {
            std::unique_lock guard(lock_);
            // Faster while pictures load, a few at a time.
            wake_.wait_for(guard, iconsPending_ || descriptionsPending_ ? std::chrono::milliseconds(50) : std::chrono::milliseconds(2000),
                           [this] { return !tasks_.empty(); });
            if (!tasks_.empty()) {
                task = std::move(tasks_.front());
                tasks_.pop_front();
            }
        }
        if (!ue) {
            ue = attach(access_.read, reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr)));
            if (!ue) {
                access_.log("inventory: no Unreal object table found");
                setStatus(tr("Not an Unreal game"));
                return;
            }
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
        const std::uintptr_t pawn = catalog().empty() || (mainEmpty_ && mainTries_ < kMainTries) ? ue->playerPawn() : 0;
        std::int32_t pawnIndex = -1; // a save loaded may make the new character at the old one's address
        if (pawn && access_.read(pawn + xm::unreal::kInternalIndex, &pawnIndex, 4) && (pawn != pawnSeen_ || pawnIndex != pawnSeenIndex_)) {
            pawnSeen_ = pawn;
            pawnSeenIndex_ = pawnIndex;
            pawnSince_ = now;
        }
        if (pawn && now - pawnSince_ > std::chrono::seconds(10) && (waiting_ || now - catalogTried_ > std::chrono::seconds(30))) {
            if (!waiting_)
                catalogTried_ = now;
            if (waiting_ || pawn != catalogTriedFor_) {
                catalogTriedFor_ = pawn;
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
        const bool wanted = !manifest_.handles() || std::chrono::steady_clock::now() - wanted_.load() < std::chrono::seconds(30);
        if (iconsPending_ || !iconsQueued_)
            loadIcons(*ue);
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
    if (preparedFor_ && preparedFor_ == owner_.found && ue.pawnOf(owner_.controller) == owner_.pawn)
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
