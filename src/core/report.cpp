// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "core/report.hpp"

#include "core/lower_case.hpp"
#include "core/utf8_text.hpp"

#include <algorithm>
#include <cctype>
#include <format>
#include <sstream>
#include <string_view>
#include <unordered_map>

namespace xm::report {
namespace {

// The line dllmain writes as Pausewand starts, a session's first: "... [process] Pausewand loaded in Game.exe".
constexpr const char* kSessionStart = "] Pausewand loaded in ";

// A log line without its "date time [process] " start: what it says.
std::string said(const std::string& line)
{
    const auto close = line.find("] ");
    return close != std::string::npos && line.find('[') < close ? line.substr(close + 2) : line;
}

bool isError(const std::string& text)
{
    const std::string low = lowered(text);
    for (const char* word : {"error", "fail", "could not", "not found", "refused", "exception", "did not"})
        if (low.find(word) != std::string::npos)
            return true;
    return false;
}

// Whether a name's code (core/log_codes.hpp's, as the modules write them: "#1a2b3c") starts at `at`.
constexpr std::size_t kCodeLength = 7; // "#" and 6 digits
bool codeAt(const std::string& text, std::size_t at)
{
    const std::size_t end = at + kCodeLength;
    return text[at] == '#' && text.size() >= end && text.find_first_not_of("0123456789abcdef", at + 1) >= end &&
           (text.size() == end || !std::isalnum(static_cast<unsigned char>(text[end])));
}

// The same error with other numbers (an address, a time) is the same error; with another name's code, another one.
std::string shape(const std::string& text)
{
    std::string out;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (codeAt(text, i)) {
            out += text.substr(i, kCodeLength);
            i += kCodeLength - 1;
        } else if (std::isdigit(static_cast<unsigned char>(text[i]))) {
            while (i + 1 < text.size() && std::isalnum(static_cast<unsigned char>(text[i + 1])))
                ++i;
            out += '#';
        } else {
            out += text[i];
        }
    }
    return out;
}

struct Seen {
    std::string text; // the latest of its kind
    int count = 0;
    std::size_t last = 0; // its line's place
};

// What a "<what> not found" line looks for ("unreal_values.dll: Invincible"); "" for another line.
std::string lookedFor(const std::string& text)
{
    const std::size_t at = text.find(" not found");
    return at == std::string::npos ? std::string() : text.substr(0, at);
}

// The log's errors, each kind once, the latest first. A "<what> not found" that a later "<what> found" answers is no
// error: an option looked for at the title screen, before the character it belongs to exists, is found once a save is.
std::vector<Seen> errorsOf(const std::string& log)
{
    std::vector<std::string> texts;
    std::unordered_map<std::string, std::size_t> foundAt; // "<what>" -> the last line saying it was found
    std::istringstream lines(log);
    for (std::string line; std::getline(lines, line);) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        std::string text = said(line);
        // Every " found" not after "not": a label may hold the word itself.
        for (std::size_t at = text.find(" found"); at != std::string::npos; at = text.find(" found", at + 1))
            if (!text.substr(0, at).ends_with(" not"))
                foundAt[text.substr(0, at)] = texts.size();
        texts.push_back(std::move(text));
    }
    std::unordered_map<std::string, Seen> byShape;
    for (std::size_t number = 0; number < texts.size(); ++number) {
        if (!isError(texts[number]))
            continue;
        // Each missing name on its own, before kinds gather them: one found later answers only itself.
        const std::string what = lookedFor(texts[number]);
        if (const auto answered = what.empty() ? foundAt.end() : foundAt.find(what); answered != foundAt.end() && answered->second > number)
            continue;
        Seen& seen = byShape[shape(texts[number])];
        seen.text = texts[number];
        ++seen.count;
        seen.last = number;
    }
    std::vector<Seen> order;
    for (auto& [key, seen] : byShape)
        order.push_back(std::move(seen));
    std::ranges::sort(order, [](const Seen& a, const Seen& b) { return a.last > b.last; });
    return order;
}

} // namespace

std::string withoutName(std::string text, const std::string& name)
{
    if (name.size() < 3)
        return text;
    // Only the name as a word of its own (a path's folder, "- Name"): "Max" leaves "maximum" alone, "user" leaves
    // %USERPROFILE% alone.
    const auto letter = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; };
    const std::string folded = lowered(name);
    std::string low = lowered(text);
    for (std::size_t at = low.find(folded); at != std::string::npos; at = low.find(folded, at + 1)) {
        const std::size_t end = at + folded.size();
        if ((at > 0 && (letter(text[at - 1]) || text[at - 1] == '%')) || (end < text.size() && (letter(text[end]) || text[end] == '%')))
            continue;
        text.replace(at, folded.size(), "%USERNAME%");
        low.replace(at, folded.size(), "%USERNAME%");
    }
    return text;
}

std::string withoutAccounts(std::string text)
{
    constexpr std::string_view kIndividual = "7656119"; // how every player's account number starts
    constexpr std::size_t kDigits = 17;
    const auto digit = [](char c) { return '0' <= c && c <= '9'; };
    for (std::size_t at = 0; (at = text.find(kIndividual, at)) != std::string::npos;) {
        const auto end = std::ranges::find_if_not(text.begin() + static_cast<std::ptrdiff_t>(at), text.end(), digit);
        const auto length = static_cast<std::size_t>(end - text.begin()) - at;
        if (length == kDigits && (at == 0 || !digit(text[at - 1])))
            text.replace(at, kDigits, "<account>");
        else
            at += length;
    }
    return text;
}

std::string cut(const std::string& text, std::size_t bytes)
{
    return text.substr(0, wholeCharacters(text, bytes));
}

std::string scrubbed(std::string text, const std::string& profile)
{
    if (profile.size() < 4)
        return text;
    std::string other = profile; // the same folder with the other slash
    std::ranges::replace(other, '\\', '/');
    for (const std::string& folder : {lowered(profile), lowered(other)}) {
        std::string low = lowered(text);
        for (std::size_t at = low.find(folder); at != std::string::npos; at = low.find(folder, at + 1)) {
            // The folder itself, not another one its name begins (C:\Users\Max is not C:\Users\Maxine).
            const std::size_t end = at + folder.size();
            if (end < text.size() && std::string_view("\\/\"' \t\r\n,;:)]}>").find(text[end]) == std::string_view::npos)
                continue;
            text.replace(at, folder.size(), "%USERPROFILE%");
            low.replace(at, folder.size(), "%USERPROFILE%");
        }
    }
    return text;
}

std::string lastSessions(const std::string& log, int count)
{
    std::size_t start = log.size();
    for (int found = 0; found < count;) {
        const std::size_t at = start == 0 ? std::string::npos : log.rfind(kSessionStart, start - 1);
        if (at == std::string::npos)
            return log;
        start = log.rfind('\n', at);
        start = start == std::string::npos ? 0 : start + 1;
        ++found;
    }
    return log.substr(start);
}

std::string logExcerpt(const std::string& sessions, std::size_t lines)
{
    // Each session's lines, split where Pausewand loaded again; a line said again (other numbers, same words) is one
    // entry, with its count, at the place of its last time: the latest events stay last.
    struct Entry {
        std::string text; // its last time, "22:16:55 what it said"
        int count = 0;
        std::size_t last = 0;
    };
    std::vector<std::vector<Entry>> parts;
    std::vector<std::unordered_map<std::string, std::size_t>> byShape; // per session: shape -> entry
    std::vector<bool> started; // per part: begun by Pausewand's own first line, or text from before it
    std::istringstream stream(sessions);
    std::size_t number = 0;
    for (std::string line; std::getline(stream, line); ++number) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (const bool starts = line.find(kSessionStart) != std::string::npos; parts.empty() || starts) {
            parts.emplace_back();
            byShape.emplace_back();
            started.push_back(starts);
        }
        std::string time;
        std::string text = line;
        // "2026-12-04 22:16:55.542 [67552] text" -> "22:16:55", "text"
        if (line.size() > 25 && line[4] == '-' && line[10] == ' ' && line[13] == ':') {
            if (const auto close = line.find("] "); close != std::string::npos) {
                time = line.substr(11, 8) + " ";
                text = line.substr(close + 2);
            }
        }
        const auto [at, added] = byShape.back().try_emplace(shape(text), parts.back().size());
        if (added)
            parts.back().emplace_back();
        Entry& entry = parts.back()[at->second];
        entry.text = time + text;
        ++entry.count;
        entry.last = number;
    }
    std::string out;
    for (std::size_t s = 0; s < parts.size(); ++s) {
        std::vector<Entry>& part = parts[s];
        std::ranges::sort(part, {}, &Entry::last);
        // Text before the first session's start (a log begun by an older version) is not a session of its own.
        out += s + 1 == parts.size() ? "This session:\n" : !started[s] && s == 0 ? "Earlier:\n" : "The session before:\n";
        const std::size_t from = part.size() > lines ? part.size() - lines : 0;
        if (from > 0)
            out += "...\n";
        for (std::size_t i = from; i < part.size(); ++i) {
            const Entry& entry = part[i];
            if (entry.count > 1) // the count after the time: "22:24:28 (19x) swapchain #1: ..."
                out += entry.text.size() > 9 && entry.text[2] == ':' && entry.text[8] == ' '
                           ? std::format("{}({}x) {}\n", entry.text.substr(0, 9), entry.count, entry.text.substr(9))
                           : std::format("({}x) {}\n", entry.count, entry.text);
            else
                out += entry.text + "\n";
        }
    }
    return out;
}

std::size_t errorKinds(const std::string& log)
{
    return errorsOf(log).size();
}

std::string errorSummary(const std::string& log, std::size_t budget)
{
    const std::vector<Seen> order = errorsOf(log);
    std::string out;
    std::size_t left = order.size();
    for (const Seen& seen : order) {
        std::string text = seen.text.size() > 200 ? cut(seen.text, 200) + "..." : seen.text;
        std::string line = seen.count > 1 ? std::format("({}x) {}\n", seen.count, text) : text + "\n";
        if (out.size() + line.size() > budget)
            break;
        out += line;
        --left;
    }
    if (left > 0)
        out += std::format("+ {} more in the whole report\n", left);
    return out;
}

std::string urlEncoded(const std::string& text)
{
    std::string out;
    for (const unsigned char c : text) {
        if (std::isalnum(c) || c == '-' || c == '.' || c == '_' || c == '~')
            out += static_cast<char>(c);
        else
            out += std::format("%{:02X}", c);
    }
    return out;
}

std::string ticketBody(const Ticket& ticket)
{
    std::string body = "### What happened\n";
    body += ticket.what.empty() ? "<!-- Write here what you did and what went wrong. -->\n\n" : ticket.what + "\n\n";
    body += "### Game\n" + ticket.game + "\n\n";
    std::string modules = ticket.modules; // one line: a, b, c
    while (!modules.empty() && modules.back() == '\n')
        modules.pop_back();
    for (std::size_t at = modules.find('\n'); at != std::string::npos; at = modules.find('\n', at))
        modules.replace(at, 1, ", ");
    body += "### Found by the menu\nModules: " + (modules.empty() ? std::string("none") : modules) + "\n";
    // In a code block, a ``` of the log's own would end it: written ''' there.
    const auto fenced = [](std::string text) {
        for (std::size_t at = text.find("```"); at != std::string::npos; at = text.find("```", at))
            text.replace(at, 3, "'''");
        return "```text\n" + text + "```\n\n";
    };
    body += ticket.errors.empty() ? std::string("Errors in the log: none.\n\n") : "Errors in the log:\n" + fenced(ticket.errors);
    if (!ticket.log.empty())
        body += "### Log (its end)\n" + fenced(ticket.log);
    if (!ticket.report.empty()) // where the rest is, to ask for it
        body += "Whole report on the player's PC: `" + ticket.report + "`, in the game's folder, `Pausewand\\diagnostics`.\n";
    return body;
}

std::string issueUrl(const Ticket& ticket)
{
    return std::format("{}?title={}&body={}", kNewIssue, urlEncoded(ticket.title), urlEncoded(ticketBody(ticket)));
}

} // namespace xm::report
