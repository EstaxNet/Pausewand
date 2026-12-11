#include "core/theme.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <format>
#include <sstream>
#include <tuple>
#include <utility>

namespace xm {
namespace {

constexpr std::uint32_t rgba(std::uint32_t r, std::uint32_t g, std::uint32_t b, std::uint32_t a = 255)
{
    return r | g << 8 | b << 16 | a << 24;
}

Theme makeDefault()
{
    Theme t;
    t.panel = rgba(36, 38, 42, 250); // the game shows through a little; more made some screens hard to read
    t.frame = rgba(74, 77, 83);
    t.card = rgba(42, 45, 49);
    t.cardFocus = rgba(54, 57, 62);
    t.well = rgba(31, 33, 36);
    t.chip = rgba(61, 64, 70);
    t.tile = rgba(48, 51, 55);
    t.tileChecked = rgba(58, 61, 66);
    t.border = rgba(61, 64, 70);
    t.borderStrong = rgba(106, 109, 115);
    t.focus = rgba(242, 242, 242);
    t.checkedBorder = rgba(180, 184, 191);
    t.text = rgba(236, 236, 236);
    t.title = rgba(236, 236, 236);
    t.muted = rgba(168, 172, 179);
    t.faint = rgba(139, 143, 150);
    t.accent = rgba(226, 161, 59);
    t.onAccent = rgba(27, 28, 30);
    t.on = rgba(72, 209, 122);
    t.onText = rgba(111, 227, 155);
    t.onFill = rgba(31, 58, 42);
    t.onBorder = rgba(47, 122, 75);
    t.primary = rgba(242, 242, 242);
    t.primaryText = rgba(27, 28, 30);
    t.primaryBorder = rgba(242, 242, 242);
    t.danger = rgba(58, 36, 38);
    t.dangerText = rgba(255, 154, 160);
    t.dangerBorder = rgba(122, 58, 62);
    t.chipOn = rgba(236, 236, 236);
    t.chipOnText = rgba(27, 28, 30);
    t.chipOnBorder = rgba(242, 242, 242);
    t.badge = rgba(68, 71, 77);
    t.badgeText = rgba(236, 236, 236);
    t.warn = rgba(58, 48, 32);
    t.warnText = rgba(244, 196, 108);
    t.glow = rgba(0, 0, 0, 0);
    t.radiusFrame = 22.0f;
    t.radiusCard = 18.0f;
    t.radiusTile = 16.0f;
    t.radiusChip = 11.0f;
    t.radiusButton = 13.0f;
    return t;
}

std::optional<std::uint32_t> parseColor(std::string_view text)
{
    if (!text.starts_with('#') || (text.size() != 7 && text.size() != 9))
        return std::nullopt;
    std::uint32_t value = 0;
    const auto [end, failure] = std::from_chars(text.data() + 1, text.data() + text.size(), value, 16);
    if (failure != std::errc{} || end != text.data() + text.size())
        return std::nullopt;
    if (text.size() == 7)
        value = value << 8 | 0xFF;
    return rgba(value >> 24 & 0xFF, value >> 16 & 0xFF, value >> 8 & 0xFF, value & 0xFF);
}

// A value's first word and the rest after it (trimmed); the rest empty when there is one word.
std::pair<std::string_view, std::string_view> twoWords(std::string_view value)
{
    const auto space = value.find_first_of(" \t");
    if (space == std::string_view::npos)
        return {value, {}};
    const auto rest = value.find_first_not_of(" \t", space);
    return {value.substr(0, space), rest == std::string_view::npos ? std::string_view{} : value.substr(rest)};
}

// The value a word names in a key's table (a motif, a fit, a style); none when the word is not one of them.
template <class T, std::size_t N>
std::optional<T> named(const std::pair<const char*, T> (&table)[N], std::string_view word)
{
    const auto found = std::ranges::find(table, word, [](const auto& entry) { return std::string_view(entry.first); });
    return found == std::end(table) ? std::nullopt : std::optional<T>(found->second);
}

constexpr float kLeastOrnament = 8.0f; // a corner ornament smaller than this, in pixels at 1080 lines, is lost
constexpr float kLongestPulse = 10.0f; // seconds: a slower beat reads as no beat
constexpr float kShortestPulse = 0.4f; // seconds: a faster beat flickers (under 3 flashes a second, as WCAG asks)
constexpr float kMostOrnament = 100.0f; // pixels at 1080 lines: parseNumber's own bound

std::optional<float> parseNumber(std::string_view text)
{
    float value = 0;
    const auto [end, failure] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (failure != std::errc{} || end != text.data() + text.size() || !(value >= 0 && value <= 100)) // NaN fails both
        return std::nullopt;
    return value;
}

} // namespace

const Theme& defaultTheme()
{
    static const Theme theme = makeDefault();
    return theme;
}

namespace {

// One key of a theme file set on `theme`: nullopt, or what is wrong with its value ("takes a color...").
std::optional<std::string> setThemeKey(Theme& theme, const std::string& key, const std::string& value)
{
    static const std::pair<const char*, std::uint32_t Theme::*> colors[] = {
        {"panel", &Theme::panel}, {"frame", &Theme::frame}, {"card", &Theme::card}, {"card.focus", &Theme::cardFocus},
        {"well", &Theme::well}, {"chip", &Theme::chip}, {"tile", &Theme::tile}, {"tile.checked", &Theme::tileChecked}, {"tile.picture", &Theme::tilePicture},
        {"border", &Theme::border}, {"border.strong", &Theme::borderStrong}, {"focus", &Theme::focus},
        {"checked.border", &Theme::checkedBorder}, {"text", &Theme::text}, {"title", &Theme::title}, {"muted", &Theme::muted},
        {"faint", &Theme::faint}, {"accent", &Theme::accent}, {"on.accent", &Theme::onAccent}, {"on", &Theme::on},
        {"on.text", &Theme::onText}, {"on.fill", &Theme::onFill}, {"on.border", &Theme::onBorder}, {"primary", &Theme::primary},
        {"primary.text", &Theme::primaryText}, {"primary.border", &Theme::primaryBorder}, {"danger", &Theme::danger},
        {"danger.text", &Theme::dangerText}, {"danger.border", &Theme::dangerBorder}, {"chip.on", &Theme::chipOn},
        {"chip.on.text", &Theme::chipOnText}, {"chip.on.border", &Theme::chipOnBorder}, {"badge", &Theme::badge},
        {"badge.text", &Theme::badgeText}, {"warn", &Theme::warn}, {"warn.text", &Theme::warnText}, {"glow", &Theme::glow},
    };
    // Colors whose default follows another key (section.fill: the card's, wherever `card` is set in the file).
    static const std::pair<const char*, std::optional<std::uint32_t> Theme::*> derived[] = {
        {"section.fill", &Theme::sectionFill}, {"section.text", &Theme::sectionText},
        {"section.accent", &Theme::sectionAccent}, {"section.count", &Theme::sectionCount},
    };
    static const std::pair<const char*, float Theme::*> radii[] = {
        {"radius.frame", &Theme::radiusFrame}, {"radius.card", &Theme::radiusCard}, {"radius.tile", &Theme::radiusTile},
        {"radius.chip", &Theme::radiusChip}, {"radius.button", &Theme::radiusButton},
    };
    static const std::pair<const char*, std::string Theme::*> fonts[] = {
        {"font.display", &Theme::displayFont}, {"font.body", &Theme::bodyFont}, {"font.strong", &Theme::strongFont},
        {"artwork", &Theme::artwork}, {"logo", &Theme::logo}, {"backdrop", &Theme::backdrop}, {"ornament", &Theme::ornament}, {"brand", &Theme::brand},
    };

    bool known = false;
    // The key set from `table` when it names one of its colors; false when the value is not a color.
    const auto setColor = [&](const auto& table) {
        for (const auto& [name, member] : table)
            if (key == name) {
                const auto color = parseColor(value);
                if (!color)
                    return false;
                theme.*member = *color;
                known = true;
            }
        return true;
    };
    if (!setColor(colors) || !setColor(derived))
        return std::string("takes a color, #RRGGBB or #RRGGBBAA");
    for (const auto& [name, member] : radii)
        if (key == name) {
            const auto radius = parseNumber(value);
            if (!radius)
                return std::string("takes a number of pixels, 0 to 100");
            theme.*member = *radius;
            known = true;
        }
    for (const auto& [name, member] : fonts)
        if (key == name) {
            theme.*member = value;
            known = true;
        }
    if (known)
        return std::nullopt;
    if (key == "name") {
        theme.name = value;
    } else if (key == "display.case") {
        if (value != "upper" && value != "normal")
            return std::string("is upper or normal");
        theme.displayUpper = value == "upper";
    } else if (key == "display.tracking") {
        const auto tracking = parseNumber(value);
        if (!tracking || *tracking > 1)
            return std::string("takes ems, 0 to 1");
        theme.displayTracking = *tracking;
    } else if (key == "text.scale") {
        const auto scale = parseNumber(value);
        if (!scale || *scale < 0.8 || *scale > 1.5)
            return std::string("takes a factor, 0.8 to 1.5");
        theme.textScale = static_cast<float>(*scale);
    } else if (key == "title.gradient" || key == "panel.gradient") {
        const auto [first, second] = twoWords(value);
        const auto top = parseColor(first), bottom = parseColor(second);
        if (!top || !bottom)
            return std::string("takes two colors, top and bottom");
        (key == "title.gradient" ? theme.titleTop : theme.panelTop) = top;
        (key == "title.gradient" ? theme.titleBottom : theme.panelBottom) = bottom;
    } else if (key == "title.glow" || key == "vignette") {
        const auto color = parseColor(value);
        if (!color)
            return std::string("takes a color, #RRGGBB or #RRGGBBAA");
        (key == "title.glow" ? theme.titleGlow : theme.vignette) = *color;
    } else if (key == "scanlines" || key == "frame.inner" || key == "shadow") {
        // A color, then the effect's size in pixels at 1080 lines (its default when left out).
        static const std::tuple<const char*, std::uint32_t Theme::*, float Theme::*, float, float> sized[] = {
            {"scanlines", &Theme::scanlines, &Theme::scanlineSpacing, 2.0f, 16.0f},
            {"frame.inner", &Theme::frameInner, &Theme::frameInset, 1.0f, 40.0f},
            {"shadow", &Theme::shadow, &Theme::shadowSize, 1.0f, 80.0f},
        };
        for (const auto& [name, color, size, least, most] : sized) {
            if (key != name)
                continue;
            const auto [first, second] = twoWords(value);
            const auto parsed = parseColor(first);
            const auto pixels = second.empty() ? std::optional<float>(theme.*size) : parseNumber(second);
            if (!parsed || !pixels || *pixels < least || *pixels > most)
                return std::format("takes a color, then pixels from {} to {} (optional)", least, most);
            theme.*color = *parsed;
            theme.*size = *pixels;
        }
    } else if (key == "backdrop.opacity") {
        const auto opacity = parseNumber(value);
        if (!opacity || *opacity > 1)
            return std::string("takes a number from 0 to 1");
        theme.backdropOpacity = *opacity;
    } else if (key == "ornament.size") {
        const auto size = parseNumber(value);
        if (!size || *size < kLeastOrnament)
            return std::format("takes pixels from {} to {}", kLeastOrnament, kMostOrnament);
        theme.ornamentSize = *size;
    } else if (key == "focus.pulse") {
        const auto seconds = parseNumber(value);
        if (!seconds || *seconds > kLongestPulse || (*seconds > 0.0f && *seconds < kShortestPulse))
            return std::format("takes 0 (steady), or seconds from {} to {}", kShortestPulse, kLongestPulse);
        theme.focusPulse = *seconds;
    } else if (key == "backdrop.fit") {
        static const std::pair<const char*, BackdropFit> fits[] = {
            {"cover", BackdropFit::Cover}, {"tile", BackdropFit::Tile}, {"right", BackdropFit::Right}};
        const auto fit = named(fits, value);
        if (!fit)
            return std::string("is cover, tile or right");
        theme.backdropFit = *fit;
    } else if (key == "focus.style") {
        static const std::pair<const char*, FocusStyle> styles[] = {
            {"outline", FocusStyle::Outline}, {"bar", FocusStyle::Bar}, {"bracket", FocusStyle::Bracket}, {"fill", FocusStyle::Fill}};
        const auto style = named(styles, value);
        if (!style)
            return std::string("is outline, bar, bracket or fill");
        theme.focusStyle = *style;
    } else if (key == "section.style") {
        static const std::pair<const char*, SectionStyle> styles[] = {
            {"card", SectionStyle::Card}, {"band", SectionStyle::Band}, {"rule", SectionStyle::Rule}, {"tab", SectionStyle::Tab},
            {"plate", SectionStyle::Plate}};
        const auto style = named(styles, value);
        if (!style)
            return std::string("is card, band, rule, tab or plate");
        theme.sectionStyle = *style;
    } else if (key == "section.marker") {
        static const std::pair<const char*, SectionMarker> markers[] = {{"none", SectionMarker::None}, {"bar", SectionMarker::Bar},
            {"diamond", SectionMarker::Diamond}, {"ring", SectionMarker::Ring}, {"square", SectionMarker::Square}};
        const auto [shape, rest] = twoWords(value);
        const auto marker = named(markers, shape);
        const auto color = rest.empty() ? std::optional<std::uint32_t>() : parseColor(rest);
        if (!marker || (!rest.empty() && !color))
            return std::string("is none, bar, diamond, ring or square, then a color (optional)");
        theme.sectionMarker = *marker;
        theme.sectionMarkerColor = color;
    } else if (key == "motif") {
        static const std::pair<const char*, Motif> motifs[] = {
            {"plain", Motif::Plain}, {"diamond", Motif::Diamond}, {"ring", Motif::Ring}, {"notch", Motif::Notch}};
        const auto motif = named(motifs, value);
        if (!motif)
            return std::string("is plain, diamond, ring or notch");
        theme.motif = *motif;
    } else {
        return std::string("is not a theme key");
    }
    return std::nullopt;
}

} // namespace

std::optional<Theme> parseTheme(std::string_view text, std::string& error)
{
    if (text.starts_with("\xEF\xBB\xBF")) // a UTF-8 byte order mark (Notepad, PowerShell 5): not the first key
        text.remove_prefix(3);
    Theme theme = defaultTheme();
    std::istringstream lines{std::string(text)};
    int number = 0;
    for (std::string line; std::getline(lines, line);) {
        ++number;
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        const auto start = line.find_first_not_of(" \t");
        if (start == std::string::npos || line[start] == '#')
            continue;
        const auto space = line.find_first_of(" \t", start);
        const std::string key = line.substr(start, space == std::string::npos ? std::string::npos : space - start);
        const auto valueStart = space == std::string::npos ? std::string::npos : line.find_first_not_of(" \t", space);
        std::string value = valueStart == std::string::npos ? "" : line.substr(valueStart); // "accent   ": no value
        while (!value.empty() && (value.back() == ' ' || value.back() == '\t'))
            value.pop_back();
        const auto fail = [&](std::string_view what) {
            error = std::format("line {}: {} {}", number, key, what);
            return std::nullopt;
        };
        if (value.empty())
            return fail("needs a value");

        if (const auto wrong = setThemeKey(theme, key, value))
            return fail(*wrong);
    }
    return theme;
}

} // namespace xm
