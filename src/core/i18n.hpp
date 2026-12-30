// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The menu's languages: the English text is the key, and tr() gives it in the language chosen. Texts with values are
// templates ("Items: {}") formatted after translation, so word order is the language's own. No plural forms: texts
// with a number are written as a label and its value, which reads right in every language here.

#include <format>
#include <span>
#include <string>
#include <string_view>

namespace xm {

struct Language {
    const char* code; // "fr"
    const char* name; // "Français", as its speakers write it
};

// English first, then the others, the order the menu lists them in.
std::span<const Language> languages();

// The language used from now on: a code of languages(), or a longer tag starting with one ("fr-CA", "zh-CN"); anything
// else is English.
void setLanguage(std::string_view code);
const char* language();

// Where the language comes from in a module: the host's choice, asked at each call. A module's copy of this library
// has its own state, so it reads the host's instead of keeping one.
void setLanguageSource(const char* (*source)());

// Every translation keeps its English text's {} places, in number: the first problem found, or "".
std::string checkTranslations();

// `english` in the current language; itself when it has no translation.
const char* tr(const char* english);
// Said when the player's own file did not open, so that nothing they change is kept.
inline constexpr const char* kNothingSaved = "The settings file is damaged: nothing is saved";

// A game's own texts (its places, its items' kinds), from its translations file: each English text alone on a line,
// then its translations indented, a language code first ("  fr Révéler le bestiaire"); "\n" for a line break, "#"
// starts a comment. Added to the menu's: the menu's own translation of a text comes first. A translation whose {}
// places differ from its English text's is left out. The number of texts added, and in `problems` what was refused.
std::size_t addTranslations(std::string_view text, std::string* problems = nullptr);

template <class... Args>
std::string trf(const char* english, const Args&... args)
{
    return std::vformat(tr(english), std::make_format_args(args...));
}

// A text with values kept to be translated when shown, not when made, so that it follows a change of language: the
// English template, then each value, after a 0x1F separator. A value is translated too when it has a translation
// (a switch's label), shown as it is otherwise (a number, a game's name).
inline constexpr char kLaterSeparator = '\x1f';

template <class... Args>
std::string later(const char* english, const Args&... args)
{
    std::string text = english;
    ((text += kLaterSeparator, text += std::format("{}", args)), ...);
    return text;
}

// The text to draw in the current language: a later() text translated and formatted, any other translated by tr().
std::string shown(const std::string& text);

} // namespace xm
