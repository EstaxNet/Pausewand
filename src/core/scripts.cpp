// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "core/scripts.hpp"

#include "core/lower_case.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <iterator>
#include <utility>
#include <vector>

namespace xm {
namespace {

bool plainAscii(std::string_view text)
{
    return std::ranges::all_of(text, [](char c) { return static_cast<unsigned char>(c) < 0x80; });
}

std::wstring wide(std::string_view text)
{
    std::wstring out(text.size(), L'\0'); // never more units than UTF-8 bytes
    out.resize(static_cast<std::size_t>(
        MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), static_cast<int>(out.size()))));
    return out;
}

std::string narrow(std::wstring_view text)
{
    std::string out(text.size() * 3, '\0'); // three bytes at most for a unit
    out.resize(static_cast<std::size_t>(WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(),
                                                            static_cast<int>(out.size()), nullptr, nullptr)));
    return out;
}

// The text in another case, as Windows knows it; as it was when Windows refuses.
std::wstring recased(const std::wstring& text, const wchar_t* locale, DWORD flags)
{
    std::wstring out(text.size(), L'\0'); // a change of case keeps the length
    const int written = LCMapStringEx(locale, flags, text.data(), static_cast<int>(text.size()), out.data(), static_cast<int>(out.size()),
                                      nullptr, nullptr, 0);
    return written > 0 ? out : text;
}

// Letters Windows does not take apart into a plain one and its mark.
constexpr std::pair<wchar_t, wchar_t> kPlain[] = {
    {L'\u0131', L'i'}, {L'\u0111', L'd'}, {L'\u00F0', L'd'}, {L'\u0142', L'l'}, {L'\u00F8', L'o'}, {L'\u00E6', L'a'}, {L'\u00DF', L's'}, {L'\u00FE', L'p'}};

// ---- Arabic

constexpr wchar_t kFirstLetter = 0x0621, kLastLetter = 0x064A;
constexpr wchar_t kTatweel = 0x0640, kLam = 0x0644;

// A letter's forms, one after the other from `alone`: alone, at a word's end, then, for one that joins the next letter, at
// its start and in its middle. 0: no such letter.
struct Forms {
    wchar_t alone;
    int count;
};
constexpr std::array<Forms, kLastLetter - kFirstLetter + 1> kForms = {{
    {0xFE80, 1}, {0xFE81, 2}, {0xFE83, 2}, {0xFE85, 2}, {0xFE87, 2}, {0xFE89, 4}, {0xFE8D, 2}, {0xFE8F, 4}, {0xFE93, 2}, {0xFE95, 4}, {0xFE99, 4}, // 0621-062B
    {0xFE9D, 4}, {0xFEA1, 4}, {0xFEA5, 4}, {0xFEA9, 2}, {0xFEAB, 2}, {0xFEAD, 2}, {0xFEAF, 2}, {0xFEB1, 4}, {0xFEB5, 4}, {0xFEB9, 4}, {0xFEBD, 4}, // 062C-0636
    {0xFEC1, 4}, {0xFEC5, 4}, {0xFEC9, 4}, {0xFECD, 4}, {0, 0}, {0, 0}, {0, 0}, {0, 0}, {0, 0},                                                 // 0637-063F
    {kTatweel, 1}, {0xFED1, 4}, {0xFED5, 4}, {0xFED9, 4}, {0xFEDD, 4}, {0xFEE1, 4}, {0xFEE5, 4}, {0xFEE9, 4}, {0xFEED, 2}, {0xFEEF, 2}, {0xFEF1, 4}, // 0640-064A
}};

// Lam followed by an alef is one sign: the alef, the sign alone (the joined one follows it).
constexpr std::pair<wchar_t, wchar_t> kLamAlef[] = {{L'\u0622', L'\uFEF5'}, {L'\u0623', L'\uFEF7'}, {L'\u0625', L'\uFEF9'}, {L'\u0627', L'\uFEFB'}};

Forms formsOf(wchar_t c)
{
    return c >= kFirstLetter && c <= kLastLetter ? kForms[static_cast<std::size_t>(c - kFirstLetter)] : Forms{};
}

bool joinsNext(wchar_t c)
{
    return c == kTatweel || formsOf(c).count == 4;
}

bool joinsPrevious(wchar_t c)
{
    return c == kTatweel || formsOf(c).count >= 2;
}

bool vowelMark(wchar_t c) // left out of what is drawn and searched
{
    return (c >= 0x064B && c <= 0x065F) || c == 0x0670;
}

bool arabicDigit(wchar_t c)
{
    return c >= 0x0660 && c <= 0x0669;
}

bool arabicLetter(wchar_t c)
{
    return (c >= 0x0600 && c <= 0x06FF && !arabicDigit(c) && c != L'\u060C' && c != L'\u061B' && c != L'\u061F') || (c >= 0xFB50 && c <= 0xFDFF) ||
           (c >= 0xFE70 && c <= 0xFEFC);
}

// Each letter in the form its neighbours give it.
std::wstring joined(std::wstring text)
{
    std::erase_if(text, vowelMark);
    std::wstring out;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const wchar_t c = text[i];
        const Forms forms = formsOf(c);
        if (!forms.alone || c == kTatweel) {
            out += c;
            continue;
        }
        const bool before = i > 0 && joinsNext(text[i - 1]) && joinsPrevious(c);
        if (c == kLam && i + 1 < text.size())
            if (const auto sign = std::ranges::find(kLamAlef, text[i + 1], &std::pair<wchar_t, wchar_t>::first); sign != std::end(kLamAlef)) {
                out += static_cast<wchar_t>(sign->second + before);
                ++i;
                continue;
            }
        const bool after = i + 1 < text.size() && joinsNext(c) && joinsPrevious(text[i + 1]);
        out += static_cast<wchar_t>(forms.alone + (after ? 2 : 0) + before);
    }
    return out;
}

wchar_t mirrored(wchar_t c)
{
    static constexpr std::wstring_view kPairs = L"()[]{}<>\u00AB\u00BB";
    const std::size_t at = kPairs.find(c);
    return at == std::wstring_view::npos ? c : kPairs[at ^ 1];
}

// Which way a character goes: from left to right, from right to left, a number's, or as what is around it.
enum class Way { Left, Right, Number, Around };

using Ways = std::vector<Way>; // one for each character of a line

Way wayOf(wchar_t c)
{
    if (arabicLetter(c))
        return Way::Right;
    if ((c >= L'0' && c <= L'9') || arabicDigit(c))
        return Way::Number;
    if (IsCharAlphaW(c) || IS_HIGH_SURROGATE(c) || IS_LOW_SURROGATE(c)) // the two units of a pair keep their order
        return Way::Left;
    return Way::Around;
}

// The side a letter or a number counts for with what is beside it: a number, right to left.
Way sideOf(Way way)
{
    return way == Way::Left ? Way::Left : Way::Right;
}

// What a number takes with it: a point or a comma inside, a sign or a percent beside. After a word of a left-to-right
// writing it goes with that word ("F8", "RTX 4080").
void settleNumbers(std::wstring_view line, Ways& ways, Way base)
{
    for (std::size_t i = 0; i < line.size(); ++i) {
        const bool before = i > 0 && ways[i - 1] == Way::Number, after = i + 1 < line.size() && ways[i + 1] == Way::Number;
        if (ways[i] == Way::Around && ((before && after && std::wstring_view(L".,:/").contains(line[i])) ||
                                       ((before || after) && std::wstring_view(L"%+-\u2212\u00D7").contains(line[i]))))
            ways[i] = Way::Number;
    }
    for (Way last = base; Way& way : ways)
        if (way == Way::Number && last == Way::Left)
            way = Way::Left;
        else if (way == Way::Left || way == Way::Right)
            last = way;
}

// Brackets go together: the line's way when something inside does, else the way of what is before them when that is also
// the way inside ("F8 (50%)" stays whole in an Arabic line).
void settleBrackets(std::wstring_view line, Ways& ways, Way base)
{
    for (std::size_t open = 0; open < line.size(); ++open) {
        const std::size_t close = line[open] == L'(' ? line.find(L')', open) : line[open] == L'[' ? line.find(L']', open) : line.npos;
        if (close == line.npos)
            continue;
        bool any = false, asLine = false;
        for (std::size_t i = open + 1; i < close; ++i)
            if (ways[i] != Way::Around)
                any = true, asLine |= sideOf(ways[i]) == base;
        if (!any)
            continue;
        Way before = base;
        for (std::size_t i = 0; i < open; ++i)
            if (ways[i] != Way::Around)
                before = sideOf(ways[i]);
        ways[open] = ways[close] = asLine ? base : before;
    }
}

// What is between two characters of one way goes that way, else the line's.
void settleRest(Ways& ways, Way base)
{
    for (std::size_t i = 0; i < ways.size();) {
        std::size_t end = i;
        while (end < ways.size() && ways[end] == Way::Around)
            ++end;
        const Way left = i > 0 ? sideOf(ways[i - 1]) : base, right = end < ways.size() ? sideOf(ways[end]) : base;
        std::fill_n(ways.begin() + static_cast<std::ptrdiff_t>(i), end - i, left == right ? left : base);
        i = end + 1; // past the letter or number that ended it
    }
}

// One line, from the order it is read in to the order it is drawn in (the Unicode bidirectional algorithm, without the
// marks that nest directions: no text of a game or of the menu has any).
std::wstring reordered(std::wstring_view line)
{
    Ways ways;
    std::ranges::transform(line, std::back_inserter(ways), wayOf);
    // A line with Arabic reads from right to left whatever its first word: a wrapped one may start with a key's name.
    const Way base = std::ranges::contains(ways, Way::Right) ? Way::Right : Way::Left;
    settleNumbers(line, ways, base);
    settleBrackets(line, ways, base);
    settleRest(ways, base);

    std::wstring out(line);
    std::vector<int> levels; // how many times a character is turned round: numbers and words twice, back in their own order
    for (std::size_t i = 0; i < line.size(); ++i) {
        levels.push_back(ways[i] == Way::Right ? 1 : ways[i] == Way::Number || base == Way::Right ? 2 : 0);
        if (ways[i] == Way::Right)
            out[i] = mirrored(out[i]);
    }
    for (int level = 2; level > 0; --level)
        for (std::size_t i = 0; i < line.size();) {
            std::size_t end = i;
            while (end < line.size() && levels[end] >= level)
                ++end;
            std::reverse(out.begin() + static_cast<std::ptrdiff_t>(i), out.begin() + static_cast<std::ptrdiff_t>(end));
            std::reverse(levels.begin() + static_cast<std::ptrdiff_t>(i), levels.begin() + static_cast<std::ptrdiff_t>(end));
            i = std::max(end, i + 1);
        }
    return out;
}

} // namespace

std::string upperCase(const std::string& text, std::string_view language)
{
    return narrow(recased(wide(text), wide(language).c_str(), LCMAP_UPPERCASE | LCMAP_LINGUISTIC_CASING));
}

std::string folded(std::string_view text)
{
    if (plainAscii(text))
        return lowered(text);
    const std::wstring whole = wide(text);
    std::wstring apart(whole.size() * 4, L'\0'); // a letter and three marks at most
    // Joined Arabic forms, as some games write their texts, become the letters typed (MAP_FOLDCZONE).
    const int size = FoldStringW(MAP_COMPOSITE | MAP_FOLDCZONE, whole.data(), static_cast<int>(whole.size()), apart.data(), static_cast<int>(apart.size()));
    apart = size > 0 ? apart.substr(0, static_cast<std::size_t>(size)) : whole;
    std::erase_if(apart, [](wchar_t c) { return (c >= 0x0300 && c <= 0x036F) || vowelMark(c); });
    apart = recased(apart, LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE); // once apart: Windows leaves a whole U+0130 as it is
    for (wchar_t& c : apart)
        if (const auto plain = std::ranges::find(kPlain, c, &std::pair<wchar_t, wchar_t>::first); plain != std::end(kPlain))
            c = plain->second;
    return narrow(apart);
}

std::string initialOf(std::string_view title)
{
    const std::string first = folded(title.substr(0, 4)); // a character's bytes at most
    const auto c = first.empty() ? '\0' : first[0];
    return c >= 'a' && c <= 'z' ? std::string(1, static_cast<char>(std::toupper(c))) : "#";
}

bool hasArabic(std::string_view text)
{
    // In UTF-8: a first byte D8 to DB (U+0600 to U+06FF), or EF and two more (U+F000 to U+FFFF), the joined forms among them.
    const auto bits = [&](std::size_t at) { return static_cast<unsigned char>(text[at]) & 0x3F; };
    for (std::size_t i = 0; i < text.size(); ++i) {
        const auto c = static_cast<unsigned char>(text[i]);
        if ((c >= 0xD8 && c <= 0xDB) || (c == 0xEF && i + 2 < text.size() && arabicLetter(static_cast<wchar_t>(0xF000 | bits(i + 1) << 6 | bits(i + 2)))))
            return true;
    }
    return false;
}

std::string visualOrder(const std::string& text)
{
    if (!hasArabic(text))
        return text;
    std::wstring out;
    const std::wstring whole = joined(wide(text));
    for (std::size_t at = 0; at <= whole.size();) {
        const std::size_t end = std::min(whole.find(L'\n', at), whole.size());
        out += (at ? L"\n" : L"") + reordered(std::wstring_view(whole).substr(at, end - at));
        at = end + 1;
    }
    return narrow(out);
}

} // namespace xm
