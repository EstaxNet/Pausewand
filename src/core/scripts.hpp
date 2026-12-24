// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// What the languages' writings ask of the menu: capitals, a search without case or accents, and Arabic drawn as it is
// written, joined and from right to left.

#include <string>
#include <string_view>

namespace xm {

// `text` in capitals, by the rules of a language's code ("tr": i becomes İ).
std::string upperCase(const std::string& text, std::string_view language);

// For search and order: small letters, without accents ("Écaille": "ecaille", "Řeka": "reka").
std::string folded(std::string_view text);

// The letter a long list is indexed under: the first letter of a UTF-8 title, in capitals, accents dropped ("Écaille":
// "E"); "#" for anything else (digits, punctuation, other alphabets).
std::string initialOf(std::string_view title);

// Whether `text` has Arabic letters: drawn through visualOrder(), and never letter by letter (they are joined).
bool hasArabic(std::string_view text);

// `text` as a renderer that draws one character after the other, from left to right, must be given it: Arabic letters in
// their joined forms, each line reordered (numbers and words of other writings keep their order). Lines are cut before: a
// wrapped text is given line by line. Vowel marks are left out, as interfaces do. Text without Arabic comes back as is.
std::string visualOrder(const std::string& text);

} // namespace xm
