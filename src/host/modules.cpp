// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "host/modules.hpp"
#include "host/d3d12_overlay.hpp"
#include "host/files.hpp"
#include "host/input_guard.hpp"
#include "host/log.hpp"
#include "host/tone.hpp"

#include "core/i18n.hpp"
#include "core/pattern.hpp"
#include "core/utf8_text.hpp"
#include "view/menu_view.hpp"

#include <pausewand.h>

#include <cstring>
#include <intrin.h>
#include <windows.h>

#include <algorithm>
#include <fstream>
#include <iterator>
#include <string>

namespace xm {
namespace {

// One PwHost per module: `api` first, to find the module name from log().
struct ModuleHost {
    PwHost api;
    std::string name;
};

// A module's string, "" for null: a module passing null must not bring the game down.
std::string text(const char* value)
{
    return value ? value : "";
}

Page& page(PwPage* handle)
{
    return *reinterpret_cast<Page*>(handle);
}

PwPage* addPage(PwPage* parent, const char* title)
{
    return reinterpret_cast<PwPage*>(&page(parent).page(text(title)));
}

PwPage* addDynamic(PwPage* parent, const char* title, void (*fill)(PwPage*, void*), void* user)
{
    return reinterpret_cast<PwPage*>(&page(parent).dynamic(text(title), [fill, user](Page& built) {
        if (fill)
            fill(reinterpret_cast<PwPage*>(&built), user);
    }));
}

void addToggle(PwPage* handle, const char* label, bool* value)
{
    page(handle).toggle(text(label), value);
}

void addSlider(PwPage* handle, const char* label, float* value, float min, float max, float step)
{
    page(handle).slider(text(label), value, min, max, step);
}

void addChoice(PwPage* handle, const char* label, int* index, const char* const* options, int count)
{
    std::vector<std::string> names;
    for (int i = 0; options && i < count; ++i)
        names.push_back(text(options[i]));
    page(handle).choice(text(label), index, std::move(names));
}

void addFactor(PwPage* handle, const char* label, float* value, const float* steps, int count)
{
    page(handle).factor(text(label), value, steps && count > 0 ? std::vector<float>(steps, steps + count) : std::vector<float>());
}

void addText(PwPage* handle, const char* label, char* buffer, size_t size, void (*changed)(void*), void* user)
{
    if (!buffer || size == 0)
        return;
    page(handle).text(text(label), [buffer] { return std::string(buffer); },
                      [buffer, size, changed, user](std::string value) {
                          const std::size_t length = wholeCharacters(value, size - 1);
                          std::memcpy(buffer, value.data(), length);
                          buffer[length] = '\0';
                          if (changed)
                              changed(user);
                      },
                      size - 1);
}

std::size_t fileRead(const char* name, void* buffer, std::size_t capacity)
{
    const auto content = name ? files().read(name) : std::nullopt;
    if (!content)
        return static_cast<std::size_t>(-1);
    if (buffer)
        std::memcpy(buffer, content->data(), std::min(capacity, content->size()));
    return content->size();
}

bool fileWrite(const char* name, const void* data, std::size_t size)
{
    if (!name || !*name || std::strlen(name) > 0xFFFF || (!data && size > 0)) // the pak keeps names in 16 bits
        return false;
    if (!filesUsable()) // the player's store damaged: nothing will be saved, the module is told so
        return false;
    files().write(name, {static_cast<const char*>(data), size});
    return true;
}

void fileList(const char* prefix, void (*each)(const char* name, void* user), void* user)
{
    if (each)
        for (const std::string& name : files().list(prefix ? prefix : ""))
            each(name.c_str(), user);
}

void addInfo(PwPage* handle, const char* label, void (*value)(void*, char*, size_t), void* user)
{
    if (value)
        page(handle).info(text(label), [value, user] {
            char buffer[256] = {};
            value(user, buffer, sizeof(buffer));
            buffer[sizeof(buffer) - 1] = '\0';
            return std::string(buffer);
        });
}

void addAction(PwPage* handle, const char* label, void (*run)(void*), void* user)
{
    page(handle).action(text(label), [run, user] {
        if (run)
            run(user);
    });
}

void describeRow(PwPage* handle, const char* line)
{
    page(handle).describe(text(line));
}

void addToSection(PwPage* handle, const char* title, const char* label)
{
    if (title && *title && label && *label)
        page(handle).section(text(title), text(label));
}

void decoratePage(PwPage* handle, const char* icon, const char* subtitle)
{
    page(handle).decorate(text(icon), text(subtitle));
}

// What a module does with the tiles chosen, as the menu calls it.
auto tilesRun(void (*run)(void*, const size_t*, size_t, int), void* user)
{
    return [run, user](const std::vector<std::size_t>& tiles, int quantity) {
        if (run)
            run(user, tiles.data(), tiles.size(), quantity);
    };
}

PwPage* addGrid(PwPage* parent, const char* title, const char* verb, void (*fill)(PwPage*, void*),
                void (*run)(void*, const size_t*, size_t, int), void* user)
{
    return reinterpret_cast<PwPage*>(&page(parent).grid(text(title), text(verb),
        [fill, user](Page& built) {
            if (fill)
                fill(reinterpret_cast<PwPage*>(&built), user);
        },
        tilesRun(run, user)));
}

// The menu's keys as the SDK names them for a drawing page; -1 for those it does not get.
int sdkNav(xm::Nav nav)
{
    switch (nav) {
    case xm::Nav::Up: return PW_NAV_UP;
    case xm::Nav::Down: return PW_NAV_DOWN;
    case xm::Nav::Left: return PW_NAV_LEFT;
    case xm::Nav::Right: return PW_NAV_RIGHT;
    case xm::Nav::Select: return PW_NAV_SELECT;
    case xm::Nav::Check: return PW_NAV_CHECK;
    case xm::Nav::NextGroup: return PW_NAV_NEXT;
    case xm::Nav::PrevGroup: return PW_NAV_PREVIOUS;
    case xm::Nav::More: return PW_NAV_MORE;
    case xm::Nav::Less: return PW_NAV_LESS;
    case xm::Nav::Erase: return PW_NAV_ERASE;
    default: return -1;
    }
}

PwPage* addCanvasPage(PwPage* parent, const char* title, void (*draw)(PwCanvas*, void*), void (*nav)(int, void*), void* user)
{
    if (!draw)
        return nullptr;
    return reinterpret_cast<PwPage*>(&page(parent).canvas(text(title),
        [draw, user](void* list, float x0, float y0, float x1, float y1, float scale) { drawCanvasPage(list, x0, y0, x1, y1, scale, draw, user); },
        [nav, user](xm::Nav key) {
            if (const int code = sdkNav(key); nav && code >= 0)
                nav(code, user);
        }));
}

void* makePicture(const char* key, const void* rgba, int width, int height)
{
    return key ? const_cast<void*>(modulePicture(key, rgba, width, height)) : nullptr;
}

void addAlternate(PwPage* handle, const char* verb, void (*run)(void*, const size_t*, size_t, int), void* user)
{
    page(handle).alternate(text(verb), tilesRun(run, user));
}

bool applyTheme(const char* textValue, const char* folder)
{
    std::string error;
    if (setTheme(text(textValue), text(folder), error))
        return true;
    log("theme refused: {}", error);
    return false;
}

void setLoading(PwPage* handle, const char* line)
{
    page(handle).loading(text(line));
}

void keepImage(void* texture)
{
    if (texture)
        keepTexture(texture);
}

void setImage(PwPage* handle, void* texture)
{
    page(handle).image(texture);
}

size_t tilesShown(PwPage* handle, size_t* tiles, size_t capacity)
{
    const auto shown = page(handle).shown();
    const std::size_t count = tiles ? std::min(shown.size(), capacity) : 0;
    std::copy_n(shown.begin(), count, tiles);
    return count;
}

void setPixels(PwPage* handle, const char* key, const void* rgba, int width, int height)
{
    if (const void* picture = key ? modulePicture(key, rgba, width, height) : nullptr)
        page(handle).image(const_cast<void*>(picture));
}

void addTile(PwPage* handle, const char* title, const char* group, const char* note, const char* badge, bool locked)
{
    page(handle).tile({text(title), text(group), text(note), text(badge), locked});
}

void logFrom(const PwHost* host, const char* text)
{
    log("{}: {}", reinterpret_cast<const ModuleHost*>(host)->name, xm::text(text));
}

void notifyText(const char* text)
{
    notify(text ? text : "");
}

void markUnavailable(const char* label, const char* reason)
{
    if (label)
        setUnavailable(label, reason ? reason : "");
}

// ReadProcessMemory and WriteProcessMemory on our own process fail cleanly on
// an invalid address, and WriteProcessMemory makes code pages writable for the duration of the write.
bool readMemory(uintptr_t address, void* out, size_t size)
{
    SIZE_T done = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address), out, size, &done) && done == size;
}

bool writeMemory(uintptr_t address, const void* data, size_t size)
{
    SIZE_T done = 0;
    const bool ok = WriteProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(address), data, size, &done) && done == size;
    if (ok)
        FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(address), size);
    return ok;
}

// Walks the executable's code sections region by region: an unreadable region
// (game protection, guard page) would crash the read.
// shortcut: a signature straddling two regions is not found, fine while sections stay in one block.
uintptr_t findSignature(const char* text)
{
    const std::vector<int> pattern = parsePattern(text ? text : "");
    if (pattern.empty())
        return 0;
    auto* base = reinterpret_cast<const std::uint8_t*>(GetModuleHandleW(nullptr));
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
    const IMAGE_SECTION_HEADER* section = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section) {
        if (!(section->Characteristics & IMAGE_SCN_MEM_EXECUTE))
            continue;
        const std::uint8_t* end = base + section->VirtualAddress + section->Misc.VirtualSize;
        MEMORY_BASIC_INFORMATION info{};
        for (const std::uint8_t* at = base + section->VirtualAddress; at < end;
             at = static_cast<const std::uint8_t*>(info.BaseAddress) + info.RegionSize) {
            if (!VirtualQuery(at, &info, sizeof(info)))
                break;
            const std::uint8_t* regionEnd = std::min(end, static_cast<const std::uint8_t*>(info.BaseAddress) + info.RegionSize);
            // Execute-only pages cannot be read either.
            const bool readable = info.State == MEM_COMMIT && !(info.Protect & (PAGE_GUARD | PAGE_NOACCESS)) && info.Protect &&
                                  (info.Protect & 0xFF) != PAGE_EXECUTE;
            if (!readable)
                continue;
            if (const std::uint8_t* found = findPattern({at, regionEnd}, pattern))
                return reinterpret_cast<uintptr_t>(found);
        }
    }
    return 0;
}

void playLetters(const char* letters)
{
    playMenu(letters ? letters : "");
}

void* window()
{
    return gameWindow();
}

bool capture(const char* path, int step)
{
    if (!path)
        return false;
    return captureFrame(std::filesystem::path(reinterpret_cast<const char8_t*>(path)).wstring(), step);
}

// No C++ object to destroy: __try does not allow it in the same function.
bool startGuarded(PwModuleStart start, const PwHost* host, DWORD* code)
{
    __try {
        return start(host);
    } __except (*code = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The module stored in Pausewand.pak as `stored`, copied to `file` unless it is already there unchanged (Windows loads
// DLLs from files). "" on success, else why not.
std::string copyToCache(const std::string& stored, const std::filesystem::path& file)
{
    const auto content = files().read(stored);
    if (!content)
        return "cannot be read from Pausewand.pak";
    std::string current;
    if (std::ifstream existing(file, std::ios::binary); existing)
        current.assign(std::istreambuf_iterator<char>(existing), {});
    if (current != *content &&
        !std::ofstream(file, std::ios::binary | std::ios::trunc).write(content->data(), static_cast<std::streamsize>(content->size())))
        return "cannot be copied to " + utf8(file.parent_path());
    return {};
}

// The overlay of the module calling, so that each has one, replaced or taken away: told by the DLL `draw` lives in, else
// (taken away) by the one the call comes from. A module's tail call returns into its caller (the menu, for an action),
// which only `draw` survives.
__declspec(noinline) void setModuleOverlay(void (*draw)(PwCanvas*, void*), void* user)
{
    HMODULE owner = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       draw ? reinterpret_cast<LPCWSTR>(draw) : static_cast<LPCWSTR>(_ReturnAddress()), &owner);
    setOverlay(owner, draw, user);
}

// What a module gets from the menu (the SDK's PwHost): pages and rows in `menu`, game memory, files, input, the log.
PwHost hostApi(Menu& menu)
{
    return PwHost{
        .size = sizeof(PwHost),
        .version = PW_SDK_VERSION,
        .root = reinterpret_cast<PwPage*>(&menu.root()),
        .page = addPage,
        .toggle = addToggle,
        .slider = addSlider,
        .choice = addChoice,
        .action = addAction,
        .log = logFrom,
        .find = findSignature,
        .read = readMemory,
        .write = writeMemory,
        .notify = notifyText,
        .window = window,
        .capture = capture,
        .activate = setGameActive,
        .pointer = setVirtualCursor,
        .dynamic = addDynamic,
        .play = playLetters,
        .describe = describeRow,
        .decorate = decoratePage,
        .grid = addGrid,
        .tile = addTile,
        .alternate = addAlternate,
        .image = setImage,
        .keep = keepImage,
        .loading = setLoading,
        .theme = applyTheme,
        .language = language,
        .translate = tr,
        .unavailable = markUnavailable,
        .text = addText,
        .fileRead = fileRead,
        .fileWrite = fileWrite,
        .fileList = fileList,
        .menuOpen = menuIsOpen,
        .holdInput = holdInput,
        .pointerMotion = heldPointerMotion,
        .info = addInfo,
        .artwork = setArtwork,
        .gameVersion = [](const char* text) { setGameVersion(text ? text : ""); },
        .overlay = setModuleOverlay,
        .canvasInfo = canvasInfo,
        .drawLine = canvasLine,
        .drawCircle = canvasCircle,
        .drawRect = canvasRect,
        .drawText = canvasText,
        .tone = playTone,
        .supportVersion = [](const char* text) { setSupportVersion(text ? text : ""); },
        .addTranslations = [](const char* text) {
            std::string problems;
            const std::size_t added = xm::addTranslations(text ? text : "", &problems);
            log("translations: {} texts added{}{}", added, problems.empty() ? "" : ", refused: ", problems);
        },
        .pixels = setPixels,
        .atTitle = setAtTitle,
        .holdDrawing = holdDrawing,
        .section = addToSection,
        .canvasPage = addCanvasPage,
        .drawImage = canvasImage,
        .picture = makePicture,
        .canvasPointer = canvasPointer,
        .drawLoading = canvasLoading,
        .forgetPicture = [](const char* key) {
            if (key)
                forgetModulePicture(key);
        },
        .canvasText = canvasText,
        .tilesShown = tilesShown,
        .factor = addFactor,
    };
}

} // namespace

int loadModules(Menu& menu, const std::filesystem::path& cache)
{
    int started = 0;
    std::error_code error;
    std::filesystem::create_directories(cache, error);
    for (const std::string& stored : files().list("modules/")) {
        const std::string name = stored.substr(8);
        // A plain file name: "..\\x.dll" or "C:\\x.dll" from a pak made by someone else would be written outside the cache.
        if (name.find_first_of("/\\:") != std::string::npos || name.starts_with('.') || name.size() < 5 ||
            _stricmp(name.c_str() + name.size() - 4, ".dll") != 0)
            continue;
        const std::filesystem::path file = cache / std::u8string(name.begin(), name.end());
        if (const std::string failed = copyToCache(stored, file); !failed.empty()) {
            log("module skipped: {} ({})", name, failed);
            continue;
        }
        // The module's dependencies are looked up in its own folder first.
        HMODULE module = LoadLibraryExW(file.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        const auto start = module ? reinterpret_cast<PwModuleStart>(GetProcAddress(module, "pw_module_start")) : nullptr;
        if (!start) {
            // A module built for the SDK 0.x exports xm_module_start, and would refuse a 1.x runtime anyway: told plainly.
            const bool old = module && GetProcAddress(module, "xm_module_start");
            log("module skipped: {} ({})", name,
                !module ? "cannot load" : old ? "built for the SDK 0.x: rebuild it with the SDK 1.0" : "no pw_module_start");
            if (module)
                FreeLibrary(module);
            continue;
        }

        // Never freed: the menu keeps pointers into the module, which stays loaded.
        auto* host = new ModuleHost{hostApi(menu), name};
        DWORD code = 0;
        if (startGuarded(start, &host->api, &code)) {
            log("module started: {}", name);
            ++started;
        } else if (code) {
            log("module failed: {} (exception 0x{:08X} at start)", name, static_cast<unsigned>(code));
        } else {
            log("module failed: {} (pw_module_start returned false)", name);
        }
    }
    return started;
}

} // namespace xm
