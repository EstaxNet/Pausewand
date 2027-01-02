// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The bug report's text: what a player joins to a ticket on Pausewand's public bug page, and the ticket itself, filled
// in through the page's address. Nothing here sends anything: the player's browser opens the page, the player reads
// and sends the ticket.

#include <cstddef>
#include <string>
#include <vector>

namespace xm::report {

// Pausewand's public bug page: a new ticket, its text given in the address (no form needed for that).
inline constexpr const char* kNewIssue = "https://github.com/EstaxNet/Pausewand/issues/new";

// `text` with the player's Windows user name (any ASCII case, 3 characters or more) written %USERNAME%: it can come
// in other forms than the profile's path (a short 8.3 path, a folder elsewhere).
std::string withoutName(std::string text, const std::string& name);

// `text` with each Steam account number in it written <account>: a game may put its player's in the names of what it makes.
std::string withoutAccounts(std::string text);

// `text`'s first `bytes` bytes at most, never cut inside a UTF-8 character.
std::string cut(const std::string& text, std::size_t bytes);

// `text` with the player's own folder (C:\Users\<name>, any case, either slash) written %USERPROFILE%: a log names it.
std::string scrubbed(std::string text, const std::string& profile);

// The last `count` sessions of Pausewand.log, each from its "Pausewand loaded" line: the one running, and the one
// before (a game that crashed is reported from the next launch). All of it when there are fewer.
std::string lastSessions(const std::string& log, int count);

// The error lines of `log` (errors, failures, what was not found or refused), each once, with how many times it came,
// the latest first, within `budget` characters; "+ N more in the whole report" when some do not fit. Empty if none.
std::string errorSummary(const std::string& log, std::size_t budget);

// The end of each session in `sessions` (lastSessions's), oldest session first: each line once (the same words with other
// numbers are the same line), with how many times it came ("22:24:28 (19x) ..."), at the time of its last one, the
// latest last; at most `lines` of them per session. What the ticket can carry of the log.
std::string logExcerpt(const std::string& sessions, std::size_t lines);

// How many different errors `log` has (as errorSummary counts them).
std::size_t errorKinds(const std::string& log);

// `text` written for an address's query (RFC 3986: letters, digits and -._~ kept, the rest %XX of its UTF-8 bytes).
std::string urlEncoded(const std::string& text);

// What the ticket says before the player pastes the report.
struct Ticket {
    std::string title;
    std::string what;     // the player's words, maybe empty
    std::string game;     // its title and versions
    std::string modules;  // one per line
    std::string errors;   // errorSummary's
    std::string log;      // logExcerpt's
    std::string report;   // the whole report's file name, kept on the player's PC
};
// The ticket's text in GitHub's Markdown: the player's words (or where to write them), the game, what the menu found,
// the log's end, then where the whole report goes if it is asked for.
std::string ticketBody(const Ticket& ticket);
// The page's address with the ticket's title and text filled in.
std::string issueUrl(const Ticket& ticket);

} // namespace xm::report
