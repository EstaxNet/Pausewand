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

template <class... Args>
std::string trf(const char* english, const Args&... args)
{
    return std::vformat(tr(english), std::make_format_args(args...));
}

} // namespace xm
