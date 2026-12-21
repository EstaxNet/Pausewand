// The inventory's listed model: a game that keeps its items out of reflection (in a database). The manifest lists their
// ids by kind; a static function of the game (or the engine's text of a localization key) gives their names, a DataTable
// (or an asset path) their pictures, another function how many of each are carried.

#include "core/unreal.hpp"
#include "core/lower_case.hpp"
#include "unreal/calls.hpp"
#include "unreal/inventory.hpp"

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <format>
#include <optional>
#include <span>

namespace xm::unreal {
namespace {

// Calls in one pass of the game's thread, and the wait before the next one, for another frame: the frames stay short
// (200 at once took 60 to 90 ms in a game, 2026-12-15).
constexpr std::size_t kCallsPerPass = 25;
constexpr DWORD kBetweenPassesMs = 10;

// The function's return value's place in its parameters, or -1.
std::int32_t returnOffset(const Reader& ue, std::uintptr_t function)
{
    for (const Field& p : function ? ue.fields(function) : std::vector<Field>{})
        if (p.flags & kReturnParm)
            return p.offset;
    return -1;
}

// `function` called once per parameter block, kCallsPerPass at a time. "" on success.
std::string callInPasses(std::uintptr_t object, std::uintptr_t function, std::vector<std::vector<std::uint8_t>>& blocks)
{
    std::vector<void*> params;
    for (std::vector<std::uint8_t>& block : blocks)
        params.push_back(block.data());
    for (std::size_t from = 0; from < params.size(); from += kCallsPerPass) {
        if (from)
            Sleep(kBetweenPassesMs);
        if (std::string failed = calls::callEach(object, function, std::span<void* const>(params).subspan(from, std::min(kCallsPerPass, params.size() - from)));
            !failed.empty())
            return failed;
    }
    return {};
}

// A name as the engine compares it: without its case (it spells a name as it first met it).
std::string folded(std::string_view name)
{
    return lowered(name);
}

} // namespace

bool untranslated(const std::string& text, const std::string& key)
{
    return text.empty() || (text.starts_with('[') && text.ends_with(key + "]"));
}

Inventory::Answers Inventory::askTexts(Reader& ue, const ManifestCall& what, const std::vector<std::string>& texts)
{
    const std::uintptr_t object = instance(ue, what.objectClass);
    const std::uintptr_t function = object ? calls::findFunction(ue, ue.classOf(object), what.function) : 0;
    Answers answers{.at = returnOffset(ue, function), .blocks = std::vector<std::vector<std::uint8_t>>(texts.size())};
    std::string failed = answers.at < 0 ? "no function " + what.function + " on " + what.objectClass : "";
    for (std::size_t i = 0; i < texts.size() && failed.empty(); ++i)
        failed = calls::fillParams(ue, access_.read, function, {"text:" + texts[i]}, answers.blocks[i]);
    if (failed.empty())
        failed = callInPasses(object, function, answers.blocks);
    if (!failed.empty()) {
        access_.log(std::format("inventory: {} not asked: {}", what.function, failed));
        answers.blocks.clear();
    }
    return answers;
}

// The texts of localization keys in the catalog's namespace (title=<namespace>:<key>), asked of the engine
// (KismetTextLibrary's FindTextInLocalizationTable, then Conv_TextToString), kCallsPerPass at a time; "" for a key the game
// lacks. None when the engine cannot be asked.
std::optional<std::vector<std::string>> Inventory::keyedTexts(Reader& ue, const std::vector<std::string>& keys)
{
    const std::uintptr_t library = ue.defaultObject("KismetTextLibrary");
    const std::uintptr_t find = library ? ue.findFunction(ue.classOf(library), "FindTextInLocalizationTable") : 0;
    const std::uintptr_t toString = library ? ue.findFunction(ue.classOf(library), "Conv_TextToString") : 0;
    std::int32_t outAt = -1;
    for (const Field& p : find ? ue.fields(find) : std::vector<Field>{})
        if (p.name == "OutText")
            outAt = p.offset;
    const std::int32_t foundAt = returnOffset(ue, find), stringAt = returnOffset(ue, toString);
    std::string failed = outAt < 0 || foundAt < 0 || stringAt < 0 ? "no FindTextInLocalizationTable or Conv_TextToString" : "";
    std::vector<std::vector<std::uint8_t>> asked(keys.size());
    for (std::size_t i = 0; i < keys.size() && failed.empty(); ++i)
        failed = calls::fillParams(ue, access_.read, find, {"text:" + manifest_.titleSpace, "text:" + keys[i]}, asked[i]);
    if (failed.empty())
        failed = callInPasses(library, find, asked);
    // Only a text found is read: a key the game lacks leaves OutText without text data, which Conv_TextToString reads at 0.
    std::vector<std::size_t> found;
    std::vector<std::vector<std::uint8_t>> strings;
    for (std::size_t i = 0; i < asked.size() && failed.empty(); ++i) {
        std::uintptr_t textData = 0;
        std::memcpy(&textData, asked[i].data() + outAt, 8);
        if (!asked[i][static_cast<std::size_t>(foundAt)] || !textData)
            continue;
        found.push_back(i);
        failed = calls::fillParams(ue, access_.read, toString,
                                   {std::format("copy:0x{:X}", reinterpret_cast<std::uintptr_t>(asked[i].data() + outAt))}, strings.emplace_back());
    }
    if (failed.empty())
        failed = callInPasses(library, toString, strings);
    if (!failed.empty()) {
        access_.log("inventory: texts by key not asked: " + failed);
        return std::nullopt;
    }
    std::vector<std::string> texts(keys.size());
    for (std::size_t i = 0; i < found.size(); ++i)
        texts[found[i]] = readString(access_, strings[i].data() + stringAt);
    return texts;
}

// The pictures by path (catalog pictures=): each item's soft reference, made by the engine from its path
// (KismetSystemLibrary's MakeSoftObjectPath, then Conv_SoftObjPathToSoftObjRef) and kept for the session in
// listedPictures_; where each is, by the item's place in `paths`, 0 for one not made.
std::vector<std::uintptr_t> Inventory::picturesByPath(Reader& ue, const std::vector<std::string>& paths)
{
    const std::uintptr_t library = ue.defaultObject("KismetSystemLibrary");
    const std::uintptr_t make = library ? ue.findFunction(ue.classOf(library), "MakeSoftObjectPath") : 0;
    const std::uintptr_t toSoft = library ? ue.findFunction(ue.classOf(library), "Conv_SoftObjPathToSoftObjRef") : 0;
    const std::int32_t pathAt = returnOffset(ue, make), softAt = returnOffset(ue, toSoft);
    std::string failed = pathAt < 0 || softAt < 0 ? "no MakeSoftObjectPath or Conv_SoftObjPathToSoftObjRef" : "";
    std::vector<std::vector<std::uint8_t>> made(paths.size());
    for (std::size_t i = 0; i < paths.size() && failed.empty(); ++i) {
        // An asset's path names its object after a dot: the texture's own name when the manifest leaves it out.
        std::string path = manifest_.picturesPath + paths[i];
        if (const std::size_t name = path.rfind('/'); path.find('.', name) == std::string::npos)
            path += "." + path.substr(name + 1);
        failed = calls::fillParams(ue, access_.read, make, {"text:" + path}, made[i]);
    }
    if (failed.empty())
        failed = callInPasses(library, make, made);
    listedPictures_.assign(paths.size(), {});
    for (std::size_t i = 0; i < paths.size() && failed.empty(); ++i)
        failed = calls::fillParams(ue, access_.read, toSoft,
                                   {std::format("copy:0x{:X}", reinterpret_cast<std::uintptr_t>(made[i].data() + pathAt))}, listedPictures_[i]);
    if (failed.empty())
        failed = callInPasses(library, toSoft, listedPictures_);
    std::vector<std::uintptr_t> places(paths.size());
    if (!failed.empty()) {
        access_.log("inventory: pictures by path not made: " + failed);
        return places;
    }
    iconSoft_ = true;
    for (std::size_t i = 0; i < paths.size(); ++i)
        places[i] = reinterpret_cast<std::uintptr_t>(listedPictures_[i].data() + softAt);
    return places;
}

// shortcut: the strings the game returns are never freed (one per text, once per session), as in textAt.
std::optional<std::vector<std::string>> Inventory::translated(Reader& ue, const std::vector<std::string>& keys)
{
    if (!manifest_.titleKey.empty())
        return keyedTexts(ue, keys);
    const Answers answers = askTexts(ue, manifest_.titled, keys);
    if (answers.blocks.size() != keys.size())
        return std::nullopt;
    std::vector<std::string> texts(keys.size());
    for (std::size_t i = 0; i < answers.blocks.size(); ++i)
        if (std::string text = readString(access_, answers.blocks[i].data() + answers.at); !untranslated(text, keys[i]))
            texts[i] = std::move(text);
    return texts;
}

// The pictures: where each row of every table of the catalog's structure keeps its own, by the row's name (folded).
std::unordered_map<std::string, std::uintptr_t> Inventory::listedPictures(Reader& ue)
{
    const auto [rowStruct, tables, defaults] = findRowTables(ue, manifest_.catalogClass);
    const auto fields = rowStruct ? ue.fields(rowStruct) : std::vector<Field>{};
    const auto picture = std::ranges::find(fields, manifest_.iconField, &Field::name);
    iconSoft_ = picture != fields.end() && picture->type == "SoftObjectProperty";
    std::unordered_map<std::string, std::uintptr_t> pictures;
    if (picture != fields.end())
        for (const auto& [table, rowMap] : tables)
            for (const auto& [name, row] : rowsOf(rowMap))
                if (name[0] && row)
                    pictures.emplace(folded(ue.name(name[0], name[1])), row + static_cast<std::uintptr_t>(picture->offset));
    return pictures;
}

// The texts of `keys` with that suffix; for those without one, of the key at the same place in `others`. `whole` is false
// when the game could not be asked them all: those left empty may have a text.
std::vector<std::string> Inventory::translatedOr(Reader& ue, const std::vector<std::string>& keys, const std::vector<std::string>& others,
                                                 const std::string& suffix, bool& whole)
{
    // A suffix, or a key with {} standing for the name (title=<namespace>:<key>).
    const auto suffixed = [&](std::vector<std::string> names) {
        for (std::string& name : names)
            if (const std::size_t at = suffix.find("{}"); at != std::string::npos)
                name = suffix.substr(0, at) + name + suffix.substr(at + 2);
            else
                name += suffix;
        return names;
    };
    const auto own = translated(ue, suffixed(keys));
    whole = own.has_value();
    if (!whole)
        return std::vector<std::string>(keys.size());
    std::vector<std::string> texts = *own;
    std::vector<std::size_t> missing;
    std::vector<std::string> asked;
    for (std::size_t i = 0; i < texts.size(); ++i)
        if (texts[i].empty() && others[i] != keys[i])
            missing.push_back(i), asked.push_back(others[i]);
    if (asked.empty())
        return texts;
    const auto found = translated(ue, suffixed(asked));
    whole = found.has_value();
    for (std::size_t i = 0; whole && i < found->size(); ++i)
        texts[missing[i]] = (*found)[i];
    return texts;
}

void Inventory::buildListed(Reader& ue)
{
    std::vector<std::string> ids;
    std::vector<std::pair<std::string, std::string>> filed; // kind, the row of its picture
    for (const ManifestKind& kind : manifest_.kinds)
        for (const auto& [id, row] : kind.items)
            ids.push_back(id), filed.emplace_back(kind.category, row);
    setStatus(trf("Reading the catalog: {}", ids.size()));
    // An item without a text of its own takes its picture's row's (a recipe shown as what it makes); a picture given by
    // path has no row to take a text from.
    const bool byPath = !manifest_.picturesPath.empty();
    std::vector<std::string> rows;
    for (std::size_t i = 0; i < filed.size(); ++i)
        rows.push_back(byPath ? ids[i] : filed[i].second);
    bool allNamed = false, allDescribed = false; // a description missing is no reason to do without the catalog
    const std::vector<std::string> titles = translatedOr(ue, ids, rows, manifest_.titleKey, allNamed);
    const std::vector<std::string> texts =
        manifest_.describeSuffix.empty() ? std::vector<std::string>(ids.size()) : translatedOr(ue, ids, rows, manifest_.describeSuffix, allDescribed);
    // Each id as the game's own name, made by the engine: looked for in its table of names, each would be a walk of it.
    const Answers names = askTexts(ue, {"KismetStringLibrary", "Conv_StringToName", {}}, ids);
    if (!allNamed || names.blocks.empty() || std::ranges::all_of(titles, &std::string::empty)) {
        access_.log("inventory: listed items not readable");
        setStatus(tr("Catalog not readable in this game version"));
        return;
    }
    listedNames_.assign(ids.size(), {});
    for (std::size_t i = 0; i < ids.size(); ++i)
        std::memcpy(listedNames_[i].data(), names.blocks[i].data() + names.at, 8);
    countParams_.clear();
    const std::unordered_map<std::string, std::uintptr_t> pictures = byPath ? std::unordered_map<std::string, std::uintptr_t>{} : listedPictures(ue);
    std::vector<std::string> paths;
    for (const auto& [kind, path] : filed)
        paths.push_back(path);
    const std::vector<std::uintptr_t> pathPictures = byPath ? picturesByPath(ue, paths) : std::vector<std::uintptr_t>(ids.size());

    std::vector<CatalogItem> items;
    std::vector<std::pair<std::uintptr_t, std::string>> named;
    std::unordered_map<std::uintptr_t, std::string> described;
    std::size_t unnamed = 0;
    for (std::size_t i = 0; i < ids.size(); ++i) {
        if (titles[i].empty()) {
            ++unnamed; // an item left over from development, or one this game version no longer has
            continue;
        }
        if (excluded(ids[i], titles[i], filed[i].first))
            continue;
        const std::uintptr_t definition = reinterpret_cast<std::uintptr_t>(listedNames_[i].data());
        items.push_back({ids[i], titles[i], filed[i].first, definition, definition});
        if (const auto picture = pictures.find(folded(filed[i].second)); picture != pictures.end())
            items.back().iconSource = picture->second;
        else if (pathPictures[i])
            items.back().iconSource = pathPictures[i];
        named.emplace_back(definition, titles[i]);
        if (!texts[i].empty())
            described.emplace(definition, texts[i]);
    }
    sortCatalog(items);
    access_.log(std::format("inventory: catalog of {} listed items, {} without a name, {} pictures", items.size(), unnamed,
                            byPath ? std::ranges::count_if(pathPictures, [](std::uintptr_t p) { return p != 0; }) : static_cast<std::ptrdiff_t>(pictures.size())));
    const std::lock_guard guard(lock_);
    catalog_ = std::move(items);
    titles_ = std::move(named);
    descriptions_ = std::move(described);
    status_.clear();
}

// From the catalog, not from the engine's name: that one may be spelled in another case.
std::string Inventory::listedId(std::uintptr_t definition) const
{
    const std::lock_guard guard(lock_);
    const auto item = std::ranges::find(catalog_, definition, &CatalogItem::definition);
    return item == catalog_.end() ? std::string{} : item->tag;
}

// How many of each are carried, asked of the game; none without a character (a title screen, a load): not asked then.
void Inventory::readListed(Reader& ue, std::uintptr_t inventory)
{
    if (!inventory) {
        const std::lock_guard guard(lock_);
        carried_.clear();
        return;
    }
    const std::vector<CatalogItem> items = catalog();
    const std::uintptr_t object = instance(ue, manifest_.counted.objectClass);
    const std::uintptr_t function = object ? calls::findFunction(ue, ue.classOf(object), manifest_.counted.function) : 0;
    const std::int32_t at = returnOffset(ue, function);
    std::string failed = at < 0 ? "no function " + manifest_.counted.function : "";
    if ((countParams_.size() != items.size() || countPawn_ != owner_.pawn) && failed.empty()) {
        std::vector<std::vector<std::uint8_t>> blocks(items.size());
        for (std::size_t i = 0; i < items.size() && failed.empty(); ++i) {
            std::vector<std::string> args = manifest_.counted.args;
            std::ranges::replace(args, "{tag}", std::format("copy:0x{:X}", items[i].tagAddress));
            std::ranges::replace(args, "text:{id}", "text:" + items[i].tag);
            std::ranges::replace(args, "{pawn}", std::format("0x{:X}", owner_.pawn)); // the character
            failed = calls::fillParams(ue, access_.read, function, args, blocks[i]);
        }
        if (failed.empty())
            countParams_ = std::move(blocks), countPawn_ = owner_.pawn;
    }
    if (failed.empty())
        failed = callInPasses(object, function, countParams_);
    if (!failed.empty()) {
        access_.log("inventory: items carried not read: " + failed);
        return;
    }
    std::vector<CarriedItem> list;
    for (std::size_t i = 0; i < items.size(); ++i) {
        std::int32_t count = 0;
        std::memcpy(&count, countParams_[i].data() + at, 4);
        if (count > 0)
            list.push_back({.object = items[i].definition, .definition = items[i].definition, .title = items[i].title, .count = count});
    }
    listedRead_ = std::chrono::steady_clock::now();
    publishCarried(std::move(list));
}

} // namespace xm::unreal
