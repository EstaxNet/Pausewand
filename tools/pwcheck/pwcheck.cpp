// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

// pwcheck: a game's manifest read as its kit reads it, and its translations file beside it, without the game.
//
//     pwcheck <manifest>...
//     pwcheck --canonical <manifest>
//
// For each: the engine line picks the parser (unreal4/unreal5, cryengine, redengine3, redengine4, memory); the translations line's
// file is read as the menu reads it. Prints "ok" or what is wrong; exits 1 when anything is.
// --canonical prints the manifest as its kit understood it, in one written form: two manifests saying the same print
// the same, the proof that a rewrite of a manifest's lines changed nothing. The Unreal kit's whole manifest (its own
// toText); the other kits' parts the manifest audit's slices rewrote so far, field by field (their ×N choices, the
// memory kit's summonkeep).

#include "core/i18n.hpp"
#include "unreal/manifest.hpp"
#include "core/manifest_syntax.hpp"
#include "chrome/manifest.hpp"
#include "cry/manifest.hpp"
#include "memory/manifest.hpp"
#include "red3/manifest.hpp"
#include "red4/manifest.hpp"

#include <cstdio>
#include <format>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>

namespace {

std::optional<std::string> readFile(const std::filesystem::path& path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return std::nullopt;
    return std::string{std::istreambuf_iterator<char>(in), {}};
}

// A manifest as it is sealed: each "include <file>" line (a file beside it holding generated lines) replaced by that
// file's text, as the creator tools do before sealing; none when a file cannot be read. Lines count in the whole text.
std::optional<std::string> readManifest(const std::filesystem::path& path)
{
    constexpr std::string_view kInclude = "include ";
    const auto text = readFile(path);
    if (!text)
        return std::nullopt;
    std::string whole;
    for (std::size_t at = 0; at < text->size();) {
        const std::size_t end = std::min(text->find('\n', at), text->size());
        std::string_view line = std::string_view(*text).substr(at, end - at);
        if (line.ends_with('\r'))
            line.remove_suffix(1);
        if (line.starts_with(kInclude)) {
            const auto included = readFile(path.parent_path() / std::string(line.substr(kInclude.size())));
            if (!included)
                return std::nullopt;
            whole += *included;
            if (!included->ends_with('\n')) // the next line on its own line
                whole += '\n';
        } else {
            whole.append(*text, at, end - at).append(end < text->size() ? "\n" : "");
        }
        at = end + 1;
    }
    return whole;
}

// A manifest's line ("engine unreal5") read by the kits' grammar, the last one winning as in the kits: its value, ""
// when none.
std::string lineValue(std::string_view text, std::string_view key)
{
    std::string error, value;
    if (const auto read = xm::syntax::lines(text, error))
        for (const xm::syntax::Line& line : *read)
            if (line.kind == key)
                value = line.rest;
    return value;
}

// The manifest parsed by its engine's kit; "" when it reads, else why not.
std::string parsed(std::string_view text, const std::string& engine)
{
    std::string error;
    bool read = false;
    if (engine == "unreal5" || engine == "unreal4") // the only ones unreal_values loads
        read = xm::parseManifest(text, error).has_value();
    else if (engine == "cryengine")
        read = xm::cry::parseManifest(text, error).has_value();
    else if (engine == "redengine3")
        read = xm::red3::parseManifest(text, error).has_value();
    else if (engine == "redengine4")
        read = xm::red4::parseManifest(text, error).has_value();
    else if (engine == "memory")
        read = xm::memory::parseManifest(text, error).has_value();
    else if (engine == "chrome")
        read = xm::chrome::parseManifest(text, error).has_value();
    else
        return "no kit for engine \"" + engine + "\"";
    return read ? "" : error.empty() ? "refused" : error;
}

// A list of numbers, comma-separated, as read.
template <typename Number>
std::string listOf(const std::vector<Number>& values)
{
    std::string text;
    for (const Number value : values)
        text += (text.empty() ? "" : ",") + std::format("{}", value);
    return text;
}

// The parts of a manifest of another kit than Unreal's that the audit's slices rewrote, field by field; none with why.
std::optional<std::string> canonicalOther(std::string_view text, const std::string& engine, std::string& error)
{
    std::string out;
    if (engine == "memory") {
        const auto manifest = xm::memory::parseManifest(text, error);
        if (!manifest)
            return std::nullopt;
        for (const xm::memory::Multiplier& m : manifest->multipliers) {
            out += std::format("choice world={} label={} factors={} base={} offset={:x} hops={} table={}", m.world, m.label, listOf(m.factors),
                               m.place.base, m.place.offset, listOf(m.place.hops), m.table);
            for (const xm::memory::TableField& f : m.fields)
                out += std::format(" field={}@{:x}={}", static_cast<int>(f.width), f.at, f.value);
            if (m.from) {
                out += std::format(" from={}:{}@{:x}", m.from->table, static_cast<int>(m.from->field.width), m.from->field.at);
                for (const xm::memory::ItemFilter& f : m.from->filters)
                    out += std::format(" filter={}@{:x}{}{}", static_cast<int>(f.field), f.at, f.negated ? "!=" : "=", listOf(f.values));
            }
            out += "\n";
        }
        // A place, every part.
        const auto place = [](const xm::memory::Place& p) { return std::format("{}+{:x}>{}", p.base, p.offset, listOf(p.hops)); };
        for (const xm::memory::Hold& h : manifest->holds)
            out += std::format("hold world={} label={} place={} kind={} value={} bits={}\n", h.world, h.label, place(h.place),
                               static_cast<int>(h.kind), h.value, h.bits);
        for (const xm::memory::HoldMax& h : manifest->holdMaxes)
            out += std::format("hold label={} place={} max={:x} count={}\n", h.label, place(h.place), h.max, h.count);
        for (const xm::memory::Regen& r : manifest->regens)
            out += std::format("hold label={} regen={} place={} max={:x}\n", r.label, listOf(r.percents), place(r.place), r.max);
        if (const auto& frames = manifest->mapFrames)
            out += std::format("map frames table={} from={:x}:{:x} to={:x}:{:x}\n", frames->table, frames->from, frames->fromPosition,
                               frames->to, frames->toPosition);
        if (const auto& camera = manifest->freeCamera) {
            out += std::format("freecamera view={} move={} actions={} up={} down={} fast={}", place(camera->view), place(camera->move),
                               camera->actions ? place(*camera->actions) : "-", camera->up, camera->down, camera->fast);
            for (const auto& held : camera->holds)
                out += std::format(" hold={}:{}={}", place(held.place), static_cast<int>(held.kind), held.value);
            out += "\n";
        }
        // A summon field's every part, as read.
        const auto fields = [](const std::vector<xm::memory::SummonField>& list) {
            std::string text;
            for (const xm::memory::SummonField& f : list)
                text += std::format(" {}@{:x}:{}={}/{}/{},{},{}", static_cast<int>(f.source), f.at, static_cast<int>(f.kind), f.number, f.rowAt,
                                    f.moved[0], f.moved[1], f.moved[2]);
            return text;
        };
        for (const xm::memory::Summon& summon : manifest->summons)
            out += std::format("summoner group={} place={} fields{}\n", summon.group, place(summon.place), fields(summon.fields));
        if (const auto& remove = manifest->unsummon)
            out += std::format("summoner remove place={} fields{}\n", place(remove->place), fields(remove->fields));
        if (const auto& foes = manifest->foes)
            out += std::format("foes magic={} lists={:x} parts={} kind={:x}:{} data={:x} think={:x} npc={:x}\n", foes->magic, foes->lists,
                               foes->parts, foes->kindAt, foes->kind, foes->data, foes->think, foes->npc);
        if (const auto& f = manifest->foeSummon) {
            out += std::format("foes summon {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {}", f->bosses, f->enemies, f->buddy, f->buddyTable, f->buddyNpc,
                               f->buddyThink, f->npcTable, f->teamAt, f->ally, f->lifeAt, f->boss, f->scaleRow, f->scaleLife, f->nameCategory,
                               f->nameBase, f->modelDivisor, f->modelStep);
            for (const std::uint32_t ash : f->ashes)
                out += std::format(" ash {}", ash);
            out += "\n";
        }
        for (const auto& [model, row] : manifest->foePictures)
            out += std::format("foes picture {}={}\n", model, row);
        if (const auto& keep = manifest->summonKeep) {
            out += std::format("summonkeep function={} fields{} conditions{}\n", keep->function, fields(keep->fields), fields(keep->conditions));
        }
    } else if (engine == "redengine3") {
        const auto manifest = xm::red3::parseManifest(text, error);
        if (!manifest)
            return std::nullopt;
        for (const xm::red3::MultiplierLine& m : manifest->multipliers)
            out += std::format("choice label={} factors={} paths={}\n", m.label, listOf(m.factors), listOf(m.paths));
        out += std::format("exclude {}\n", listOf(manifest->hiddenTags));
        out += std::format("summoner {}\n", manifest->summon);
        for (const xm::red3::Creature& c : manifest->creatures)
            out += std::format("summon group={} name={} alias={} picture={}\n", c.group, c.nameKey, c.alias, c.picture);
        for (const xm::red3::FactorLine& f : manifest->factorLines)
            out += std::format("choice label={} factors={} base={} divide={} world={} command={}\n", f.label, listOf(f.factors), f.base,
                               f.divide, f.world, f.command);
    } else if (engine == "cryengine") {
        const auto manifest = xm::cry::parseManifest(text, error);
        if (!manifest)
            return std::nullopt;
        for (const xm::cry::Summon& c : manifest->summons)
            out += std::format("summon group={} title={} class={} soul={} picture={}\n", c.group, c.title, c.entityClass, c.soul, c.picture);
        for (const xm::cry::ParamMultiplier& m : manifest->paramMultipliers) {
            out += std::format("choice label={} factors={}", m.label, listOf(m.factors));
            for (const auto& [key, divided] : m.keys)
                out += std::format(" {}{}", divided ? "/" : "", key);
            out += "\n";
        }
    } else if (engine == "redengine4") {
        const auto manifest = xm::red4::parseManifest(text, error);
        if (!manifest)
            return std::nullopt;
        out += std::format("summoner vehicles={}\nsummoner characters={}\n", manifest->summon, manifest->summonCharacter);
        for (const xm::red4::Line& row : manifest->summonRows)
            out += std::format("summon group={} label={} calls={}\n", row.group, row.label, row.call);
    } else {
        error = "no canonical form for engine \"" + engine + "\" yet";
        return std::nullopt;
    }
    return out;
}

// The translations file `name` beside the manifest read as the menu reads it; "" when it reads, else why not.
std::string translationsRead(const std::filesystem::path& folder, const std::string& name)
{
    const auto lang = readFile(folder / name);
    if (!lang)
        return "no translations file " + name;
    if (lang->empty()) // the kit loads none, and the pack is sealed without it
        return "translations file " + name + " is empty";
    std::string problems;
    xm::addTranslations(*lang, &problems);
    return problems.empty() ? "" : name + ": " + problems;
}

// One manifest and its translations; false when anything is wrong (said on stdout).
bool check(const std::filesystem::path& path)
{
    const auto text = readManifest(path);
    if (!text) {
        std::printf("%s: not readable\n", path.string().c_str());
        return false;
    }
    const std::string engine = lineValue(*text, "engine");
    const std::string translations = lineValue(*text, "translations");
    bool good = true;
    for (const std::string& problem : {parsed(*text, engine), translations.empty() ? "" : translationsRead(path.parent_path(), translations)})
        if (!problem.empty()) {
            std::printf("%s: %s\n", path.string().c_str(), problem.c_str());
            good = false;
        }
    if (good)
        std::printf("%s: ok (%s)\n", path.filename().string().c_str(), engine.c_str());
    return good;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc == 3 && std::string_view(argv[1]) == "--canonical") {
        const auto text = readManifest(argv[2]);
        std::string error;
        const std::string engine = text ? lineValue(*text, "engine") : "";
        std::optional<std::string> canonical;
        if (engine == "unreal5" || engine == "unreal4") {
            if (const auto manifest = xm::parseManifest(*text, error))
                canonical = xm::toText(*manifest);
        } else if (text) {
            canonical = canonicalOther(*text, engine, error);
        }
        if (!canonical) {
            std::printf("%s: %s\n", argv[2], text ? error.c_str() : "not readable");
            return 1;
        }
        std::fputs(canonical->c_str(), stdout);
        return 0;
    }
    if (argc < 2) {
        std::printf("pwcheck <manifest>...\n");
        return 2;
    }
    bool good = true;
    for (int i = 1; i < argc; ++i)
        good = check(argv[i]) && good;
    return good ? 0 : 1;
}
