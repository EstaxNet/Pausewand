// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The player's inventory in an Unreal game, described by the manifest's inventory lines: the catalog of every item
// the game defines (with titles in the player's language), the items carried by the character controlled, and
// adding or removing items through the game's own functions, so that its interface, quests and saves follow.
// A worker thread does the work: menu actions run on the render thread and must not wait for the game thread.

#include "core/i18n.hpp"
#include "unreal/manifest.hpp"
#include "unreal/holder.hpp"

#include <array>
#include <unordered_set>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace xm::unreal {

class Reader;

struct CatalogItem {
    std::string tag;      // "Equipment.Potion.Healing"
    std::string title;    // "Potion de soin"
    std::string category; // "Potion": the tag's second part, or what the definition's class adds to the catalog class
    std::uintptr_t definition = 0;
    std::uintptr_t tagAddress = 0; // the definition's tag field, passed to the create function
    std::uintptr_t row = 0;        // rows model: the DataTable row, copied to add the item
    std::uintptr_t iconSource = 0; // the manifest's icon field, in the definition or its class defaults; 0 without
    std::string details;           // the manifest's detail lines read from the definition: "Weight: 2,2", one per line
    std::uintptr_t defaults = 0;   // rows model: the item class's default object (its base values); 0 otherwise
    std::size_t section = 0;       // names model: 0 for the main catalog, else the manifest's sections[section - 1]
    bool unique = false;           // carried once at most: added one at a time, not when carried already
};

struct CarriedItem {
    std::uintptr_t object = 0; // the item object, its definition in the handle model, the carried row in the rows model
    std::uintptr_t definition = 0;
    std::string title;
    int count = 0;
    bool locked = false; // excluded by the manifest, or a quest item for the game: never removed
    std::size_t section = 0; // names model: 0 for the main catalog's items, else the section's (as CatalogItem::section)
    std::uintptr_t tagAddress = 0; // a section's item: the id the game holds it by (a variant's), for its removal
};

// An FString (character pointer, count with the terminating zero, capacity) as UTF-8.
std::string readString(const Access& access, const std::uint8_t* bytes);

// An asset's path names its object after a dot: the texture's own name when the manifest leaves it out
// (/Game/Food/T_bread is /Game/Food/T_bread.T_bread).
std::string assetPath(std::string path);

// Whether a key's text is one the game does not have: it gives the key back in brackets ("[enUS:OldItem]").
bool untranslated(const std::string& text, const std::string& key);

// Entries read of the items carried, at most: a longer list is a pointer misread.
inline constexpr std::int32_t kMostCarried = 10000;
// The page's word when the catalog cannot be read.
inline constexpr const char* kNoCatalog = "Catalog not readable in this game version";

// A definition's category from its class, when its tag has no parts: what the subclass adds to the catalog class's
// name ("ItemConsumableAsset" under "ItemAsset": "Consumable"); "Other" when it adds nothing.
std::string categoryOfClass(const std::string& name, const std::string& base);

class Inventory {
public:
    // `notify` shows a banner to the player.
    Inventory(Access access, std::function<void(const std::string&)> notify, ManifestInventory manifest, int processEventSlot);
    Inventory(const Inventory&) = delete;
    Inventory& operator=(const Inventory&) = delete;

    void start();

    // Snapshots, from any thread. The catalog is built once, with the first game loaded.
    std::vector<CatalogItem> catalog() const;
    std::vector<CarriedItem> carried() const;
    std::chrono::steady_clock::time_point carriedAt() const; // when the reading of that list began; none when it could not be read
    // Whether the game can take this item back: its catalog (main one or section) has a remove line.
    bool removable(const CarriedItem& item) const
    {
        return !(item.section && item.section <= manifest_.sections.size() ? manifest_.sections[item.section - 1].remove : manifest_.remove)
                    .function.empty();
    }
    std::string status() const; // what is going on, "" when ready
    bool carriedRead() const { return carriedRead_; } // the items carried have been read once
    // Pictures loaded so far, and how many there are to load (0 before the catalog, or without pictures).
    std::pair<std::size_t, std::size_t> iconProgress() const;
    // Pictures load only while asked: those of `definitions` next. With `page` (an item page open, said at each of its
    // fills) they replace the ones asked before, and the rest of the catalog follows while the page stays open. Returns
    // how many of them are still to come.
    std::size_t wantIcons(const std::vector<std::uintptr_t>& definitions, bool page);

    // Queued for the worker. refresh rereads the items carried, and keeps them read every 2 s for 30 s.
    void refresh();
    void add(const CatalogItem& item, int count);
    // Removes `count` of the item: part of its stack through the manifest's consume line, if there is one,
    // otherwise the whole stack.
    void remove(const CarriedItem& item, int count);
    // Money, through the manifest's gold line; hasGold is false without one.
    bool hasGold() const { return !manifest_.gold.function.empty(); }
    void addGold(int amount);
    // The item's picture: the Direct3D texture the game draws it with (ID3D11Resource or ID3D12Resource), 0 until
    // loaded (wantIcons).
    std::uintptr_t icon(std::uintptr_t definition) const;
    // The item's description, from the manifest's catalog line; "" without one, or until read: descriptions are read in
    // the background once the catalog is, a few per pass.
    std::string description(std::uintptr_t definition) const;
    // Called on the worker thread with what this game version lacks of the manifest's inventory ("Add items", "Gold",
    // "Item pictures"), once found out; an empty list is not reported.
    void onMissing(std::function<void(const std::vector<std::string>& features)> report) { onMissing_ = std::move(report); }
    // Called on the worker thread with each picture's Direct3D texture as soon as it exists, before icon() gives it.
    void onIcon(std::function<void(std::uintptr_t texture)> ready) { iconReady_ = std::move(ready); }
    // The texts read from the game last time (titles, descriptions), as `save` was given them: read from there rather
    // than through the engine, one call per text. Before start().
    void useCache(std::string_view saved, std::function<void(const std::string& text)> save);

private:
    void loop();
    void post(std::function<void(Reader&)> task);
    bool lockedTag(const std::string& tag) const;                            // an "exclude" tag prefix
    bool excluded(const std::string& tag, const std::string& title, const std::string& category) const; // kept out of the catalog
    static void sortCatalog(std::vector<CatalogItem>& items);
    void publish(std::vector<CatalogItem> items, std::vector<std::pair<std::uintptr_t, std::string>> titles,
                 std::deque<std::pair<std::uintptr_t, std::uintptr_t>> descriptions);
    void buildCatalog(Reader& ue);
    void readCarried(Reader& ue);
    std::unordered_map<std::uintptr_t, std::string> titlesCopy() const;
    void publishCarried(std::vector<CarriedItem> list); // sorted by title, then shown
    void forgetCarried();                               // not readable now: none shown, nor counted
    std::uintptr_t owner(Reader& ue); // the inventory of the character controlled, or 0
    bool sameOwner(Reader& ue) const; // owner_ still holds
    std::uintptr_t instance(Reader& ue, const std::string& className); // firstInstance, remembered
    void prepare(Reader& ue);                                           // finds ahead what the first action needs
    void loadIcons(Reader& ue);                                         // a few pictures per pass
    void loadDescriptions(Reader& ue);                                  // a few descriptions per pass
    std::string textAt(Reader& ue, std::uintptr_t address);             // an FText's string, through the engine
    std::string keyedTextAt(Reader& ue, std::uintptr_t address);        // a localization key's text (see keyedKey_)
    std::string cachedText(Reader& ue, const std::string& key, std::uintptr_t address); // textAt, through the cache
    void saveCache() const;
    std::string detailsOf(const Reader& ue, std::uintptr_t definition, std::uintptr_t layout = 0); // the manifest's detail lines, read
    std::string listedDetails(const std::string& id) const; // the same, from the numbers the manifest gives a listed item
    void settleIcons(Reader& ue);                                       // hands the settled ones to the menu
    std::uintptr_t followIcon(std::uintptr_t texture) const;            // the manifest's offsets, or 0
    // What a manifest call's {placeholders} stand for.
    struct Slots {
        std::uintptr_t item = 0;
        std::uintptr_t definition = 0;
        std::uintptr_t tagAddress = 0;
        int count = 0;
        std::string handle; // hex bytes, from the handle call
        std::uintptr_t owner = 0;
        std::string row;          // rows model: hex bytes of the catalog row, quantity set
        std::uintptr_t entry = 0; // rows model: the carried row
        std::string id;           // listed model: the item's id, in an argument's {id}
    };
    // Calls a manifest function on `object`; `returned` receives the bytes of its return value.
    std::string call(Reader& ue, std::uintptr_t object, const ManifestCall& what, const Slots& slots,
                     std::vector<std::uint8_t>* returned = nullptr);
    std::string makeHandle(Reader& ue, std::uintptr_t owner, std::uintptr_t definition, std::string& handle);
    void readEntries(Reader& ue, std::uintptr_t inventory); // the handle model's readCarried
    void readRows(Reader& ue, std::uintptr_t inventory);    // the rows model's readCarried
    // Rows model: the catalog from every DataTable of the row structure.
    void buildRows(Reader& ue);
    void buildListed(Reader& ue);  // the listed model's catalog (inventory_listed.cpp)
    void readListed(Reader& ue, std::uintptr_t inventory); // the listed model's readCarried
    std::string listedId(std::uintptr_t definition) const; // an item's id, as the catalog listed it
    // A function of a class's object (a library's) called with each text, its one string argument, a few per pass of the
    // game: each call's parameters after it, what it returns at `at`; no blocks when it could not (said in the log).
    struct Answers {
        std::int32_t at = -1;
        std::vector<std::vector<std::uint8_t>> blocks;
    };
    Answers askTexts(Reader& ue, const ManifestCall& what, const std::vector<std::string>& texts);
    std::string askEach(Reader& ue, std::uintptr_t object, std::uintptr_t function,
                        const std::vector<std::vector<std::string>>& args, std::vector<std::vector<std::uint8_t>>& blocks);
    // By the listed model's function: "" for a key without a text; none when the game could not be asked.
    std::optional<std::vector<std::string>> translated(Reader& ue, const std::vector<std::string>& keys);
    std::optional<std::vector<std::string>> keyedTexts(Reader& ue, const std::vector<std::string>& keys); // title=<namespace>:<key>
    std::vector<std::uintptr_t> picturesByPath(Reader& ue, const std::vector<std::string>& paths);       // pictures=
    std::vector<std::string> translatedOr(Reader& ue, const std::vector<std::string>& keys, const std::vector<std::string>& others,
                                          const std::string& suffix, bool& whole);
    std::unordered_map<std::string, std::uintptr_t> listedPictures(Reader& ue);
    // The rows of a DataTable, by its RowMap's address: each one's name (an FName) and its bytes.
    std::vector<std::pair<std::array<std::uint32_t, 2>, std::uintptr_t>> rowsOf(std::uintptr_t rowMap) const;
    void buildNames(Reader& ue);                                  // the names model's catalog
    // One catalog of the names model (the main one, or a section), its rows' titles and descriptions added to the lists.
    std::optional<std::vector<CatalogItem>> namesOf(Reader& ue, const ManifestInventory& source, std::size_t section,
                                     std::vector<std::pair<std::uintptr_t, std::string>>& titles,
                                     std::deque<std::pair<std::uintptr_t, std::uintptr_t>>& descriptions);
    std::vector<std::pair<Field, std::vector<std::int64_t>>> uniqueValues(Reader& ue, std::uintptr_t rowStruct,
                                                                          const ManifestInventory& source);
    void readNames(Reader& ue, std::uintptr_t inventory);         // the names model's readCarried
    // A carried id's catalog row (its address, its title), or null, by catalog (0 the main one, else a section's number).
    using RowOf = std::function<const std::pair<std::uintptr_t, std::string>*(std::size_t section, std::string id)>;
    void askSections(Reader& ue, std::uintptr_t inventory, const RowOf& rowOf); // readNames: the sections' items
    // The DataTables of a row structure; no structure when no table has it.
    struct RowTables {
        std::uintptr_t structure = 0;
        std::vector<std::pair<std::uintptr_t, std::uintptr_t>> tables; // each one, its RowMap
        std::unordered_map<std::uintptr_t, std::uintptr_t> defaults;   // every class -> its default object
    };
    RowTables findRowTables(Reader& ue, const std::string& rowStructure);
    std::string rowTag(Reader& ue, std::uintptr_t row, const Field& id);
    std::string rowTitle(Reader& ue, std::uintptr_t row, const std::optional<Field>& titleInRow, std::uintptr_t itemClass,
                         const std::unordered_map<std::uintptr_t, std::uintptr_t>& defaults,
                         const std::function<std::string(std::uintptr_t)>& titleOf);
    bool quantities() const { return manifest_.handles() || manifest_.rows() || manifest_.names() || manifest_.listed(); } // removes a quantity
    void setStatus(std::string text);

    Access access_;
    std::function<void(const std::string&)> notify_;
    ManifestInventory manifest_;
    int processEventSlot_;

    mutable std::mutex lock_;
    std::condition_variable wake_;
    std::deque<std::function<void(Reader&)>> tasks_;
    std::vector<CatalogItem> catalog_;
    std::vector<std::pair<std::uintptr_t, std::string>> titles_; // definition -> title, for the items carried
    std::vector<CarriedItem> carried_;
    struct Owner {
        std::uintptr_t controller = 0, pawn = 0, parent = 0, found = 0;
    } owner_;                                                      // owner(), remembered (worker only)
    std::unordered_map<std::string, std::uintptr_t> instances_;    // instance(): class name -> object (worker only)
    std::int32_t rowSize_ = 0, rowDefinitionOffset_ = -1, rowCountOffset_ = -1; // rows model (worker only)
    std::unordered_map<std::uintptr_t, bool> excludedDefinitions_;               // rows model: kept, never removed
    std::int32_t carriedIdOffset_ = -1;                                          // names model: the carried item's id
    // Listed model (worker only): each item's id as the game's name ({tag}, and the item's definition: its address), and
    // the parameters of the call counting it, made once.
    std::vector<std::array<std::uint32_t, 2>> listedNames_;
    std::vector<std::vector<std::uint8_t>> countParams_;
    std::uintptr_t countPawn_ = 0; // the character countParams_ were made for ({pawn}): made again for another
    std::vector<std::vector<std::uint8_t>> listedPictures_; // pictures by path: each soft reference's parameter block, kept
    std::chrono::steady_clock::time_point readBegan_{}; // of the list carried (worker only)
    std::chrono::steady_clock::time_point carriedAt_{}; // the same for the one published (lock_)
    std::chrono::steady_clock::time_point listedRead_{}; // when they were last counted, none since an add: long to count
    std::unordered_map<std::uintptr_t, std::string> rowTags_; // names model: row -> its id, the texts' cache key (worker)
    std::vector<CarriedItem> sectionCarried_; // the sections' items, as last asked of the game
    std::deque<std::array<std::uint32_t, 2>> sectionIds_; // their ids as the game holds them ({tag} copies from here)
    std::chrono::steady_clock::time_point sectionsRead_{};
    bool sectionsStale_ = true; // an add or a removal since: asked again at once
    bool mainEmpty_ = false;    // names model: the main catalog read no item (a title screen's): read again later
    int mainTries_ = 0;         // reads in a row that found it empty: given up after kMainTries (each reads the sections)
    std::unordered_map<std::string, std::string> aliases_; // names model: "section|id" of a variant -> the id it is known as
    std::deque<std::array<std::uint32_t, 2>> idNames_; // names model: each item's id (an FName), where {tag} copies it from
    // Names model whose texts are localization keys (a structure with Namespace and Key strings, as a game's rows keep
    // their names): those offsets, and the engine's FindTextInLocalizationTable; -1 for plain FTexts (worker only).
    std::int32_t keyedNamespace_ = -1, keyedKey_ = -1, findTextOut_ = -1;
    // names model: each row's catalog text mode (its keyedNamespace_ and keyedKey_), for its description read later
    std::unordered_map<std::uintptr_t, std::pair<std::int32_t, std::int32_t>> keyedOf_;
    std::uintptr_t findText_ = 0;
    std::unordered_map<std::uintptr_t, bool> lockedDefinitions_; // handle model: the game's answer, per definition (worker only)
    std::atomic<std::chrono::steady_clock::time_point> wanted_{}; // when the menu last asked for the items carried
    std::chrono::steady_clock::time_point lastPrepare_{};          // prepare(), worker only
    std::chrono::steady_clock::time_point lastRead_{};             // the periodic read, worker only
    std::uintptr_t preparedFor_ = 0;                               // the inventory prepare() last got ready for
    std::string status_ = tr("Waiting for a game to be loaded");
    bool waiting_ = true; // no catalog read yet, nothing failed
    int catalogTries_ = 0;                                         // reads of the catalog tried with this character
    std::uintptr_t pawnSeen_ = 0;                                  // the character, its InternalIndex, since when (worker)
    std::int32_t pawnSeenIndex_ = -1;
    std::chrono::steady_clock::time_point pawnSince_{};
    std::chrono::steady_clock::time_point catalogTried_{};        // when it was last tried again after a failure
    // Pictures (worker only, but icons_ under lock_).
    struct IconJob {
        std::uintptr_t definition = 0, source = 0, texture = 0;
        int tries = 0;
        std::uintptr_t native = 0;                  // the Direct3D texture, once there
        std::string name;                           // the texture object's name, to tell it is still the same object
        std::chrono::steady_clock::time_point seen; // when native was found
        std::chrono::steady_clock::time_point loaded; // when the texture object was loaded, the render thread's to make
        std::vector<std::uint8_t> soft; // its soft reference, copied with the catalog: the game may free its table later
        int looks = 0;                  // passes it was looked for in, its load asked of the engine
    };
    void loadNext(Reader& ue, bool open);                         // the next ones' texture objects asked, taken and kept
    bool sameTexture(const Reader& ue, const IconJob& job) const; // its texture object still alive and still that one
    void reloadFreed(IconJob& job);                           // a texture the game freed: loaded again first, kIconTries at most
    std::vector<IconJob> settling_; // native found, waiting for the engine to fill it
    std::unordered_map<std::uintptr_t, std::uintptr_t> icons_; // definition -> Direct3D texture
    std::deque<IconJob> iconQueue_;  // the catalog's pictures not asked yet
    std::deque<IconJob> iconUrgent_; // those asked, taken first
    std::unordered_set<std::uintptr_t> iconsLeft_; // under lock_: the definitions whose picture is still to come
    std::vector<std::uintptr_t> iconsAsked_;       // under lock_: wantIcons's, for the worker to take
    bool iconsReplaced_ = false;                   // under lock_: they replace the urgent ones
    std::chrono::steady_clock::time_point iconPageAt_{}; // under lock_: an item page's last fill
    bool iconPageOpen() const { return std::chrono::steady_clock::now() - iconPageAt_ < std::chrono::seconds(3); } // under lock_
    void takeAskedIcons();
    void iconDone(std::uintptr_t definition);
    bool iconsQueued_ = false, iconSoft_ = false;
    std::atomic<bool> iconsPending_{false}; // pictures to load now
    std::uintptr_t systemLibrary_ = 0; // Default__KismetSystemLibrary
    std::function<void(std::uintptr_t)> iconReady_;
    std::function<void(const std::vector<std::string>&)> onMissing_;
    // Text reading (worker only), found by buildCatalog: KismetTextLibrary.Conv_TextToString.
    std::uintptr_t textLibrary_ = 0, toString_ = 0;
    std::int32_t textReturn_ = -1;
    // Descriptions: definition and its FText still to read (worker only); what was read, under lock_.
    std::deque<std::pair<std::uintptr_t, std::uintptr_t>> descriptionQueue_;
    std::unordered_map<std::uintptr_t, std::string> descriptions_;
    std::atomic<bool> descriptionsPending_{false};
    // The texts cache (worker only): what was saved (key: the object's outer, '.', its name, as two assets may share a
    // name; or a row's id; then '|', the field), what this session used, and how many of the saved ones were checked
    // against the game (a language change).
    std::unordered_map<std::string, std::string> cached_, used_;
    std::function<void(const std::string&)> saveCache_;
    int cacheChecks_ = 0;
    // A detail line's field: a plain one, or an entry of an array of (key, value) pairs ("Stats[10]", key >= 0).
    struct DetailField {
        Field field;
        int key = -1;
    };
    std::unordered_map<std::uintptr_t, std::vector<std::vector<DetailField>>> detailFields_; // class -> per detail line (worker only)
    bool checked_ = false; // the manifest's calls were checked on this game
    int iconsKept_ = 0, iconsUnkept_ = 0;
    std::atomic<std::size_t> iconsToLoad_{0};
    std::atomic<bool> carriedRead_{false};
};

} // namespace xm::unreal
