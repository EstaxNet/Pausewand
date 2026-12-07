#pragma once

// The manifest of a REDengine 4 game: what its menu holds, written as calls of the game's own functions, found through
// the engine's registry (red4/engine) and run on the game's thread.
//
//     game My Game
//     exe MyGame.exe
//     engine redengine4
//     addresses <file>       the game's address file, beside its executable (the engine's functions, by id)
//     version 1.0.0 | theme <file> | translations <file> | build <exeBuild> | requires <menu version>
//
// A call: [<receiver>.]<Function>(<argument>, ...)
//     receiver   none: a global function; `player`: the character; any other: a game system's class
//                ("gameTransactionSystem"), its instance asked of the game
//     arguments  read by their parameter's type: Bool (true, false), the integers, Float, CName and String (quoted or
//                not), TweakDBID (a record's name, "Items.money"), any other type a whole number (an enum's value);
//                `player` the character's handle, `playerid` its EntityID, `game` the game instance, whatever the type
//
// Rows follow the grammar every engine shares (core/manifest_syntax): <kind> [world] <label> [options] <call>.
//
//     button [world] <label> <call>          a button on the Player page, or the World page (several calls: separated
//                                            by "; ", one frame)
//     switch [world] <label> <on> / <off>    a switch on the Player page, or the World page: its on calls at each
//                                            turn on, and again after a load (the game remade what they changed);
//                                            its off calls at each turn off
//     gold <call>                            adds {count} money: the Player page's Gold to add
//     amount <label> default=<amount> <call> an amount typed on the Player page, run with {count} at each Enter
//     describe <row text> <line>             an explanation under that row
//
// A label with spaces is quoted. Lines starting with # are comments; one starting with a space continues the line before.

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace xm::red4 {

struct Line {
    std::string label;
    std::string call;
    std::string amount; // an amount line's default
    std::string off;    // a switch's off calls (its call: the on ones)
};

struct Manifest {
    std::string game, exe, engine, supportVersion, theme, translations, build, requiredMenu, addresses, gold;
    std::vector<Line> calls, worldCalls, amounts;
    std::vector<Line> toggles, worldToggles;
    std::map<std::string, std::string> descriptions;
};

std::optional<Manifest> parseManifest(std::string_view text, std::string& error);

// One call of a game's function, as written: its receiver ("" for a global function), the function's name, the
// arguments' texts (a quoted one without its quotes).
struct Call {
    std::string receiver, function;
    std::vector<std::string> arguments;
};

// A call's parts; none, with `error`, when it is not <receiver>.<Function>(<arguments>) or <Function>(<arguments>).
std::optional<Call> parseCall(std::string_view text, std::string& error);
// The calls of a row, separated by "; " (outside quotes) or on continuation lines.
std::vector<std::string> calls(const std::string& text);

// The text with each {name} replaced by its value.
std::string fill(std::string text, const std::map<std::string, std::string>& values);

// A name's hash as the engine keys it (CName: FNV-1a, 64 bits).
std::uint64_t nameHash(std::string_view name);
// A TweakDB record's id from its name ("Items.money"): its CRC-32, its length above.
std::uint64_t tweakDbId(std::string_view name);

} // namespace xm::red4
