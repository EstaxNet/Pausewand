// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

// REDengine 4: the game's own functions, found through the engine's registry and run on the game's thread.
#pragma once

#include "red4/manifest.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace xm::red4 {

// Reads the engine's functions from the game's address file (beside its executable, the manifest's addresses line) and
// hooks the running state's tick; "" when ready, else what is missing.
std::string install(const std::filesystem::path& addresses);

// Runs calls ("gameTransactionSystem.GiveItemByTDBID(player, Items.money, 1000)", red4/manifest) at the game's next
// tick, maybe with its condition ("<call> if <getter> < 999": nothing done when it does not hold, true); `out` says why
// it could not run, or that the function returned false (a Bool result false refuses it). False when no tick took it within
// `timeoutMs` (the game not running: its main menu, a load; then it never runs), it was refused or it faulted.
// Several calls (a row's) run one after the other at the same tick, what one keeps ("$w = ...") given to the next ones;
// false at the first refused, `out` saying which and why.
// `kept`, when given, is the row's own between its runs (a switch's on then off calls, a hold's passes): what its calls
// keep stays there, holding its references (a modifier kept alive to be removed later) until replaced or released;
// without it, what they keep is given back at the end of the run. `last`, when given, gets the last call's result as a
// number (a show row's value), none when it returns none.
using Bytes = std::array<std::uint8_t, 16>; // a result's first bytes, a handle (object, reference count)
struct KeptValue {
    Bytes bytes{};           // a handle (object, reference count), or a result's first bytes
    std::uintptr_t type = 0; // its type, when the reference is held here (given back by it); 0: none held
    bool value = false;      // a value that is no handle (a number, an id): kept, even 0
};
using Kept = std::map<std::string, KeptValue>;
// `lastBytes`, when given, gets its first 16 bytes (a Vector4's x, y, z, w).
bool run(const std::vector<std::string>& calls, std::string& out, int timeoutMs, Kept* kept = nullptr,
         std::optional<double>* last = nullptr, Bytes* lastBytes = nullptr);
// What `kept` holds given back, at the game's next tick (the module's, when a switch is turned off); emptied.
void release(Kept& kept, int timeoutMs);

// How many times the game stopped ticking for a while since the hook: a load, a menu, a pause. What the game holds
// (a switch's state) may have been remade since.
unsigned stalls();
// Whether the game ticked lately (not its start, a load): asked without waiting. It keeps ticking while paused (calls ran
// with its menu open, 2026-12-07), so a stall is a load.
bool ticking();

// Whether the game has its character (a save loaded, not its menus or a load): asked at the game's next tick, false when
// none came within `timeoutMs`. Nothing is run before: a call at the game's start once closed it.
bool characterReady(int timeoutMs);
// How many times the character's object changed since it was first seen (characterReady): another save loaded, its world
// remade; what a row kept from before belongs to the old one.
unsigned worlds();

// Whether the game's time stands still (its pause menu, the menu open over it: gameTimeSystem.IsPausedState); true when
// it cannot tell. What the game updates as it runs (a status effect being applied) waits while it is.
bool gamePaused(int timeoutMs);

// An item of the game's TweakDB, for the Add items page.
struct Item {
    std::uint64_t id = 0;   // its record's TweakDBID
    std::string name;       // in the game's language, "" when it has none (an internal record)
    std::string description; // in the game's language too, "" when none
    std::string kind;        // its item type, in the game's language ("Assault rifle"), "" when none
    std::uint64_t type = 0; // its gamedataItemType value's name, hashed (nameHash("Wea_AssaultRifle")), 0 when none
    int quality = -1;       // its quality record's Value (higher is better), -1 when none
    std::uint64_t qualityName = 0; // its quality's gamedataQuality name, hashed (nameHash("EpicPlus")), 0 when none
    std::uint64_t icon = 0;        // its icon's UIIcon record (TweakDBID, its hash and length: iconKey), as the game's
                                   // inventory finds it (gameuiIconsNameResolver); 0 when none
    std::uint64_t iconPart = 0;    // its IconPath, hashed as a CName: the atlas part of a food's or a drink's picture,
                                   // for which no icon record exists; 0 when none
};
// Every item record of TweakDB (gamedataItem_Record and its subclasses), read at the game's ticks a few hundred at a time;
// false and `error` when the game did not answer or has no TweakDB to read.
bool readItems(std::vector<Item>& items, std::string& error);

// An icon of TweakDB (gamedataUIIcon_Record): its atlas's path, hashed (the archives' key), and its part's name, hashed.
struct Icon {
    std::uint64_t atlas = 0, part = 0;
};
// A TweakDBID as icons are matched: its name's hash and length, without the offset the game may add above.
constexpr std::uint64_t iconKey(std::uint64_t id) { return id & 0xFF'FFFF'FFFFull; }
// Every icon record of TweakDB, by its iconKey, read like the items; false and `error` when the game did not answer.
bool readIcons(std::map<std::uint64_t, Icon>& icons, std::string& error);

// A vehicle of the player's garage (gameVehicleSystem.GetPlayerVehicles), for the Summon page.
struct Vehicle {
    std::uint64_t id = 0; // its record's TweakDBID
    std::string name;     // in the game's language, "" when it has none
    int type = 0;         // its gamedataVehicleType (Bike 0, Car 1)
    std::uint64_t icon = 0; // its record's icon (a UIIcon record's TweakDBID, as the game's call menu shows it); 0 none
};
// The garage's vehicles, named from TweakDB's vehicle records (gamedataVehicle_Record's DisplayName), at the game's
// ticks; false and `error` when the game did not answer.
bool readVehicles(std::vector<Vehicle>& vehicles, std::string& error);

// A character of the game's TweakDB (gamedataCharacter_Record), for the Summon page.
struct Character {
    std::uint64_t id = 0; // its record's TweakDBID
    std::string name;     // its DisplayName in the game's language
    std::string group;    // its affiliation's LocalizedName in the game's language, "" when none
};
// The game's named characters, at the game's ticks a few hundred at a time; false and `error` when the game did not
// answer or has no TweakDB to read.
bool readCharacters(std::vector<Character>& characters, std::string& error);

// An item the character carries: its id (gameItemID's bytes: the record's TweakDBID, then the one item's own seed), how
// many.
struct Carried {
    Bytes id{};
    int quantity = 0;
    // Its own stats (gameItemData.GetStatValueByType), each -1 when it has none: its weight, its value, a weapon's damage
    // per second, a garment's armor, its quality (0 Common to 4 Legendary), above 0 when it is a quality's "+".
    float weight = -1, price = -1, dps = -1, armor = -1, quality = -1, plus = -1;
    bool quest = false; // it has one of the tags of a quest's items (loot alone tells it)
    std::uint64_t record() const; // its record's TweakDBID
    std::string item() const;     // its id as a line's {item} takes it: its bytes in memory order, "0x..."
};
// What the character carries (gameTransactionSystem.GetItemList), at the game's next tick; false and `error` when the
// game did not answer or has no character.
bool readCarried(std::vector<Carried>& carried, std::string& error);

// A thing the game's targeting system knows around the character (a character, a device, a container): its entity and
// where it stands.
struct Target {
    float x = 0, y = 0, z = 0;
    std::uintptr_t object = 0; // its entity, for telling one from another (an id, not to be followed)
    Bytes handle{};            // its entity's handle, without a reference: good on the game's thread, at that tick only
    std::string name;          // its GetDisplayName in the game's language, "" when it has none
    std::uint64_t record = 0;  // an item lying on the ground: its record's TweakDBID (named by the catalog); 0 otherwise
    float health = -1;         // its health, 0 to 1, when asked (TargetSearch::health); -1 when it has none
    float poise = -1;          // the same: what is left before it staggers
    std::uintptr_t placeAt = 0; // where the game keeps its place, to be read again (placeKept)
};
// What to look for: the things a manifest line names within `range` metres of the character, seen or not; `health`: their
// health and poise read too (a character's).
struct TargetSearch {
    Things things;
    float range = 0;
    bool health = false;
    std::vector<std::string> unlessToo; // Bool getters as Things::unless, asked besides it; "" asks nothing
};
// What `search` finds, at the game's next tick; false and `error` when the game did not answer, has no targeting
// system, or none of the entities found has one of the getters asked.
bool readTargets(const TargetSearch& search, std::vector<Target>& targets, std::string& error);
// The place kept there now (Target::placeAt): a plain memory read, on any thread; none when unread.
std::optional<std::array<float, 3>> placeKept(std::uintptr_t placeAt);

// Runs these calls (as run) for each thing `search` finds, at the game's next tick, kEachThing the thing in them; what they
// keep is each one's own, given back after it. One refused stops its thing's calls, not the others'. False, `out` saying the
// first refused, or why there was no search.
bool runEach(const TargetSearch& search, const std::vector<std::string>& calls, std::string& out);

// Auto loot: `calls` run for each item `takes` accepts of what each thing `search` finds holds, kEachThing the thing, {item}
// and {count} the item; those with one of `told`'s tags never. `takes`, then `took` once the item was taken, are called on the
// game's thread, the item's price what told.value's call says it sells for (asked when `priced`), else its own stat. How many lots
// were taken; none, `out` saying why, when the search or every call failed (one refused: said in `out`, the others taken).
std::optional<int> loot(const TargetSearch& search, const std::string& calls, const LootRules& told, bool priced,
                        const std::function<bool(const Carried&)>& takes, const std::function<void(const Carried&)>& took,
                        std::string& out);

// A fast travel point the player knows: its name in the game's language, where its pin stands on the game's map.
struct TravelPoint {
    std::string name;
    float x = 0, y = 0, z = 0;
};
// Those on the game's map now (gamemappinsMappinSystem.GetMappins), at the game's next tick; false and `error` when the
// game did not answer.
bool readTravelPoints(std::vector<TravelPoint>& points, std::string& error);

// What the game's journal says of an entry: not told yet (a place not discovered), under way, or over.
enum class EntryState { Unknown, Active, Done };
// The states of the journal's entries of these hashes, in their order, at the game's ticks a hundred at a time; false
// and `error` when the game did not answer.
bool readEntryStates(const std::vector<std::uint32_t>& entries, std::vector<EntryState>& states, std::string& error);

// The active camera (gameCameraSystem): where it is, the directions it looks and its up (unit vectors, z up), its field
// of view in degrees, as the game gives it.
struct Camera {
    float place[3]{}, ahead[3]{}, up[3]{};
    float fov = 0;
};
// The camera at the game's next tick; false and `error` when the game did not answer or has no camera system.
bool readCamera(Camera& camera, std::string& error);

using Place = std::array<float, 3>; // in metres
// A component: where it is in the world, turned how (a quaternion, i j k r), and its own place in what holds it. None when
// it cannot be read. On the game's thread.
struct Pose {
    Place place{}, local{};
    std::array<float, 4> turn{};
};
std::optional<Pose> poseOf(std::uintptr_t component);
// How far from `from`, in metres, the first thing that does not move stands on the way to each of `ends` (none: nothing on
// the way), by the engine's own collisions; false and `error` when the game did not answer.
bool readWays(const Place& from, const std::vector<Place>& ends, std::vector<std::optional<float>>& reached, std::string& error);

} // namespace xm::red4
