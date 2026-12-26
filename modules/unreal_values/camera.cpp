// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "camera.hpp"
#include "positions.hpp"

#include "core/i18n.hpp"
#include "core/game_window.hpp"
#include "unreal/reader.hpp"
#include "unreal/calls.hpp"
#include "../common/free_camera.hpp"
#include "core/lower_case.hpp"
#include "unreal/attachment.hpp"

#include <windows.h>
#include <timeapi.h>

#include <algorithm>
#include <cctype>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

namespace camera {
namespace {

using xm::unreal::Reader;
namespace freecam = xm::modules::freecam;

bool readMemory(std::uintptr_t address, void* out, std::size_t size)
{
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address), out, size, nullptr) != 0;
}

// The pointer at `offset` of `object`; 0 when the offset is not known or it cannot be read.
std::uintptr_t pointerAt(std::uintptr_t object, std::int32_t offset)
{
    std::uintptr_t pointer = 0;
    if (offset > 0)
        readMemory(object + static_cast<std::uintptr_t>(offset), &pointer, sizeof(pointer));
    return pointer;
}

bool keyHeld(int code)
{
    return (GetAsyncKeyState(code) & 0x8000) != 0;
}

// A game function's parameter block, filled and read by parameter name.
struct Call {
    std::uintptr_t function = 0;
    std::vector<xm::unreal::Field> fields;
    std::vector<std::uint8_t> bytes;

    const xm::unreal::Field* field(const char* name) const
    {
        for (const auto& f : fields)
            if (f.name == name)
                return &f;
        return nullptr;
    }
    bool set(const char* name, const void* data, std::size_t size)
    {
        const auto* f = field(name);
        if (!f || static_cast<std::size_t>(f->size) < size)
            return false;
        std::memcpy(bytes.data() + f->offset, data, size);
        return true;
    }
    template <class T>
    bool set(const char* name, T value) { return set(name, &value, sizeof(T)); }
    template <class T>
    T get(const char* name) const
    {
        T value{};
        if (const auto* f = field(name); f && static_cast<std::size_t>(f->size) >= sizeof(T))
            std::memcpy(&value, bytes.data() + f->offset, sizeof(T));
        return value;
    }
    std::size_t size(const char* name) const
    {
        const auto* f = field(name);
        return f ? static_cast<std::size_t>(f->size) : 0;
    }
};

std::optional<Call> prepare(const Reader& ue, std::uintptr_t object, const char* name)
{
    Call call;
    call.function = object ? calls::findFunction(ue, ue.classOf(object), name) : 0;
    if (!call.function)
        return std::nullopt;
    call.fields = ue.fields(call.function);
    std::size_t size = 16;
    for (const auto& f : call.fields) {
        if (f.offset < 0 || f.size < 0 || f.offset + f.size > 4096)
            return std::nullopt;
        size = std::max(size, static_cast<std::size_t>(f.offset + f.size));
    }
    call.bytes.assign(size, 0);
    return call;
}

// Vectors and rotators: three doubles on Unreal 5, three floats on Unreal 4; the parameter's size tells.
struct Vec {
    double x = 0, y = 0, z = 0;
};

Vec readVec(const Call& call, const char* name)
{
    Vec v;
    if (call.size(name) >= sizeof v) {
        const auto* f = call.field(name);
        std::memcpy(&v, call.bytes.data() + f->offset, sizeof v);
    } else if (call.size(name) >= 12) {
        float raw[3] = {};
        std::memcpy(raw, call.bytes.data() + call.field(name)->offset, sizeof raw);
        v = {raw[0], raw[1], raw[2]};
    }
    return v;
}

void writeVec(Call& call, const char* name, Vec v)
{
    if (call.size(name) >= sizeof v) {
        call.set(name, &v, sizeof v);
    } else {
        const float raw[3] = {static_cast<float>(v.x), static_cast<float>(v.y), static_cast<float>(v.z)};
        call.set(name, raw, sizeof raw);
    }
}

// The keys the player has given the game's own actions: moving, jumping (up), crouching (down) and sprinting (faster).
// Enhanced Input's applied mappings (Unreal 5: a 2D move action, an axis swizzle making a key forward or backward, a
// negate the other way), else the input settings' axis and action mappings (Unreal 4: an axis "Move..." whose scale
// says the way). Both hold the player's own keys. Empty when the game has no such actions.
//
// A letter: Enhanced Input in a game tried (an open-world RPG) names it by its place on a QWERTY keyboard ("A" is the key at
// that place, labelled Q on an AZERTY keyboard, and shown so by the game), kept as that place (its scan code) and read
// through the keyboard's layout. Unreal 4's mappings name it by the letter it types ("Q" is the key labelled Q on an
// AZERTY keyboard: a player's jump on Q, tried), read as that letter's virtual key. Other keys (Space, Shift,
// arrows...) are the same on every layout.
struct Key {
    int vk = 0;     // a key the same on every layout
    UINT scan = 0;  // or a letter's place
    std::string name{}; // the engine's, for the log
};

struct Bindings {
    std::vector<Key> forward, back, left, right, up, down, fast;
    // The four directions: one on a key not read here (punctuation, a mouse button) would be dead.
    bool found() const { return !forward.empty() && !back.empty() && !left.empty() && !right.empty(); }
};

// A letter's scan code on a QWERTY keyboard, A to Z.
constexpr UINT kLetterScan[26] = {0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32,
                                  0x31, 0x18, 0x19, 0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C};

int virtualKey(const std::string& name);

// An Unreal key name as a key to read; nothing for keys that are not on the keyboard (mouse, gamepad). A letter by its
// place (Enhanced Input) or by what it types (Unreal 4's mappings), see above.
Key keyOf(const std::string& name, bool letterByPlace)
{
    if (name.size() == 1 && std::isalpha(static_cast<unsigned char>(name[0]))) {
        const int letter = std::toupper(static_cast<unsigned char>(name[0]));
        return letterByPlace ? Key{0, kLetterScan[letter - 'A'], name} : Key{letter, 0, name};
    }
    return {virtualKey(name), 0, name};
}

// The other keys: the same virtual-key code on every layout; 0 when not on the keyboard.
int virtualKey(const std::string& name)
{
    if (name.size() == 1 && std::isdigit(static_cast<unsigned char>(name[0])))
        return name[0];
    static const std::pair<const char*, int> kKeys[] = {
        {"SpaceBar", VK_SPACE},    {"LeftShift", VK_LSHIFT}, {"RightShift", VK_RSHIFT},  {"LeftControl", VK_LCONTROL},
        {"RightControl", VK_RCONTROL}, {"LeftAlt", VK_LMENU}, {"RightAlt", VK_RMENU},   {"Tab", VK_TAB},
        {"Enter", VK_RETURN},      {"BackSpace", VK_BACK},   {"CapsLock", VK_CAPITAL},   {"Up", VK_UP},
        {"Down", VK_DOWN},         {"Left", VK_LEFT},        {"Right", VK_RIGHT},        {"Zero", '0'},
        {"One", '1'},              {"Two", '2'},             {"Three", '3'},             {"Four", '4'},
        {"Five", '5'},             {"Six", '6'},             {"Seven", '7'},             {"Eight", '8'},
        {"Nine", '9'},
    };
    for (const auto& [key, code] : kKeys)
        if (name == key)
            return code;
    if (name.size() >= 2 && name[0] == 'F' && std::isdigit(static_cast<unsigned char>(name[1])))
        if (const int n = std::atoi(name.c_str() + 1); n >= 1 && n <= 12)
            return VK_F1 + n - 1;
    return 0;
}

// What an action's name says it does: up (jump), down (crouch; with `stance`, an input settings' "stance" too, not a
// combat stance: a locomotion system's crouch), faster (sprint).
std::vector<Key>* actionKeys(Bindings& out, const std::string& original, bool stance = false)
{
    const std::string name = xm::lowered(original);
    if (name.contains("jump"))
        return &out.up;
    if (name.contains("crouch") || (stance && name.contains("stance") && !name.contains("combat") && !name.contains("distance")))
        return &out.down;
    if (name.contains("sprint"))
        return &out.fast;
    return nullptr;
}

constexpr std::uint8_t kModifierBits = 0x0F; // bShift, bCtrl, bAlt, bCmd; the byte's other bits are never set by the engine

// Unreal 4: the input settings' axis and action mappings (the default object holds the player's own, a key settings
// page changing them there). Moving: an axis whose name starts with "Move" (not a drone's or a camera's "..._MoveForward")
// and says "forward" or "right", or ends in "_Y" or "_X"; its scale's sign the way.
Bindings readLegacyBindings(const Reader& ue, bool lettersByPlace)
{
    Bindings out;
    // Found once (two walks of the object table), kept while it lives: the camera asks again at each controller.
    static std::uintptr_t settingsClass = 0, settings = 0;
    if (!settings || !ue.itemOf(settings) || ue.classOf(settings) != settingsClass) {
        settingsClass = ue.findClass("InputSettings");
        settings = settingsClass ? ue.firstObject([&](std::uintptr_t object) { return ue.classOf(object) == settingsClass; }) : 0;
    }
    const auto list = [&](const char* field, const char* structName, auto&& each) {
        const std::int32_t at = settings ? ue.offsetOf(settingsClass, field) : -1;
        const std::uintptr_t structure = ue.findStruct(structName);
        const std::int32_t size = structure ? ue.structSize(structure) : 0;
        std::uintptr_t data = 0;
        std::int32_t count = 0;
        if (at < 0 || size <= 0 || !readMemory(settings + static_cast<std::uintptr_t>(at), &data, 8) ||
            !readMemory(settings + static_cast<std::uintptr_t>(at) + 8, &count, 4) || count <= 0 || count > 4096)
            return;
        std::int32_t nameAt = -1, keyAt = -1, scaleAt = -1, flagsAt = -1;
        for (const auto& f : ue.fields(structure)) {
            if (f.name == "AxisName" || f.name == "ActionName")
                nameAt = f.offset;
            else if (f.name == "Key")
                keyAt = f.offset;
            else if (f.name == "Scale")
                scaleAt = f.offset;
            else if (f.name == "bShift")
                flagsAt = f.offset; // bShift, bCtrl, bAlt, bCmd: bits of one byte
        }
        if (nameAt < 0 || keyAt < 0)
            return;
        for (std::int32_t i = 0; i < count; ++i) {
            const std::uintptr_t entry = data + static_cast<std::uintptr_t>(i) * static_cast<std::uintptr_t>(size);
            std::uint32_t name = 0, keyName = 0;
            float scale = 0;
            std::uint8_t flags = 0;
            readMemory(entry + static_cast<std::uintptr_t>(nameAt), &name, 4);
            readMemory(entry + static_cast<std::uintptr_t>(keyAt), &keyName, 4); // FKey: its FName first
            if (scaleAt >= 0)
                readMemory(entry + static_cast<std::uintptr_t>(scaleAt), &scale, 4);
            if (flagsAt >= 0)
                readMemory(entry + static_cast<std::uintptr_t>(flagsAt), &flags, 1);
            const Key key = keyOf(ue.name(keyName), lettersByPlace);
            if ((key.vk || key.scan) && !(flags & kModifierBits)) // a key with Shift or Ctrl held is another action
                each(ue.name(name), scale, key);
        }
    };
    list("AxisMappings", "InputAxisKeyMapping", [&](const std::string& axis, float scale, const Key& key) {
        const std::string name = xm::lowered(axis);
        if (!name.starts_with("move") || scale == 0)
            return;
        if (name.contains("forward") || name.ends_with("_y"))
            (scale > 0 ? out.forward : out.back).push_back(key);
        else if (name.contains("right") || name.ends_with("_x"))
            (scale > 0 ? out.right : out.left).push_back(key);
    });
    list("ActionMappings", "InputActionKeyMapping", [&](const std::string& name, float, const Key& key) {
        if (std::vector<Key>* keys = actionKeys(out, name, true))
            keys->push_back(key);
    });
    return out;
}

// One game's single movement action (lowered; not its lean, walk... siblings): forward is its first axis, sideways the
// swizzled one, the other way round from the other games' (read in its mappings, 2026-12-24).
constexpr std::string_view kLocomotionAction = "ia_locomotionforward";

bool g_lettersByPlace = false;    // and a letter there is a place on the keyboard (its `+byplace`)
bool g_enhancedLettersTyped = false; // movekeys typed: an Enhanced Input letter is the key that types it
bool g_inputSettingsKeys = false; // the manifest asks for the input settings' mappings (set once, before the thread)

// What a mapping's modifiers (an array of objects) do to its key: an axis swizzle (forward or back, not sideways), a negate
// (the other way).
struct Modifiers {
    bool swizzle = false, negate = false;
};
Modifiers modifiersOf(const Reader& ue, std::uintptr_t array)
{
    constexpr std::int32_t kMost = 16;
    std::uintptr_t data = 0;
    std::int32_t count = 0;
    readMemory(array, &data, 8);
    readMemory(array + 8, &count, 4);
    Modifiers found;
    for (std::int32_t i = 0; i < std::min(count, kMost); ++i) {
        std::uintptr_t modifier = 0;
        readMemory(data + 8 * static_cast<std::uintptr_t>(i), &modifier, 8);
        const std::string kind = ue.nameOf(ue.classOf(modifier));
        found.swizzle |= kind.contains("Swizzle");
        found.negate |= kind.contains("Negate");
    }
    return found;
}

// Enhanced Input's mappings, else the input settings' when the manifest asks for them, else none (keys by position).
Bindings readBindings(const Reader& ue, std::uintptr_t controller)
{
    const auto fallback = [&ue] { return g_inputSettingsKeys ? readLegacyBindings(ue, g_lettersByPlace) : Bindings{}; };
    Bindings out;
    const std::uintptr_t input = pointerAt(controller, ue.offsetOf(ue.classOf(controller), "PlayerInput"));
    if (!input)
        return fallback();
    const std::int32_t listAt = ue.offsetOf(ue.classOf(input), "EnhancedActionMappings");
    const std::uintptr_t mapping = ue.findStruct("EnhancedActionKeyMapping");
    const std::int32_t size = mapping ? ue.structSize(mapping) : 0;
    std::int32_t actionAt = -1, keyAt = -1, modifiersAt = -1;
    for (const auto& field : mapping ? ue.fields(mapping) : std::vector<xm::unreal::Field>{}) {
        if (field.name == "Action")
            actionAt = field.offset;
        else if (field.name == "Key")
            keyAt = field.offset;
        else if (field.name == "Modifiers")
            modifiersAt = field.offset;
    }
    std::uintptr_t data = 0;
    std::int32_t count = 0;
    if (listAt < 0 || size <= 0 || actionAt < 0 || keyAt < 0 || modifiersAt < 0 ||
        !readMemory(input + static_cast<std::uintptr_t>(listAt), &data, 8) ||
        !readMemory(input + static_cast<std::uintptr_t>(listAt) + 8, &count, 4) || count <= 0 || count > 1024)
        return fallback();
    for (std::int32_t i = 0; i < count; ++i) {
        const std::uintptr_t entry = data + static_cast<std::uintptr_t>(i) * static_cast<std::uintptr_t>(size);
        std::uintptr_t action = 0;
        std::uint32_t keyName = 0;
        readMemory(entry + static_cast<std::uintptr_t>(actionAt), &action, 8);
        readMemory(entry + static_cast<std::uintptr_t>(keyAt), &keyName, 4); // FKey: its FName first
        const Key key = keyOf(ue.name(keyName), !g_enhancedLettersTyped);
        if (!action || (!key.vk && !key.scan))
            continue;
        const std::string name = xm::lowered(ue.nameOf(action));
        if (std::vector<Key>* keys = actionKeys(out, name)) {
            keys->push_back(key);
        } else if (name.ends_with("_move") || name == "move" || name == kLocomotionAction) {
            const auto [swizzle, negate] = modifiersOf(ue, entry + static_cast<std::uintptr_t>(modifiersAt));
            switch (xm::unreal::wayOf(swizzle, negate, name == kLocomotionAction)) {
            case xm::unreal::Way::Forward: out.forward.push_back(key); break;
            case xm::unreal::Way::Back: out.back.push_back(key); break;
            case xm::unreal::Way::Left: out.left.push_back(key); break;
            case xm::unreal::Way::Right: out.right.push_back(key); break;
            }
        }
    }
    return out;
}

// The keys said in the log, way by way ("forward E, back D..."; "-": none read).
std::string textOf(const Bindings& keys)
{
    std::string text;
    for (const auto& [way, list] : {std::pair{"forward", &keys.forward}, {"back", &keys.back}, {"left", &keys.left}, {"right", &keys.right},
                                    {"up", &keys.up}, {"down", &keys.down}, {"faster", &keys.fast}}) {
        text += (text.empty() ? "" : ", ") + std::string(way);
        for (const Key& key : *list)
            text += " " + key.name;
        if (list->empty())
            text += " -";
    }
    return text;
}

class FreeCamera {
public:
    FreeCamera(Switches switches, int slot, Host host)
        : switches_(switches), slot_(slot), host_(std::move(host)), window_(static_cast<HWND>(host_.window)), log_(host_.log),
          notify_(host_.notify)
    {
    }

    void run()
    {
        // While the camera is free, a 1 ms timer: it moves at the game's own pace (each update waits for the game thread).
        for (auto last = std::chrono::steady_clock::now();; Sleep(camera_ || flying_ ? 1 : 15)) {
            const auto now = std::chrono::steady_clock::now();
            const double seconds = std::min(0.1, std::chrono::duration<double>(now - last).count());
            last = now;
            bool wantCamera = isOn(switches_.freeCamera);
            const bool wantHidden = isOn(switches_.hideInterface);
            bool wantFly = isOn(switches_.fly);
            keepOne(wantCamera, wantFly);
            if (!wantCamera && !camera_ && !wantHidden && hidden_.empty() && !wantFly && !flying_) {
                controller_ = 0; // a load meanwhile would leave it freed: found again at the next use
                continue;
            }
            if (!ready())
                continue;
            if (controller_ && !ue_->stillPlays(controller_, pawn_) && !leaveCharacter())
                continue; // the game too busy: asked again
            if (!controller_ && !findCharacter()) {
                Sleep(500);
                continue;
            }
            if (camera_ && (closing_ || !wantCamera)) { // once begun, ended first: the view may be the game's already
                closing_ = !close();
                if (!closing_)
                    giveInputBack();
            } else if (wantCamera && !camera_) {
                readKeys();
                open();
                if (camera_) {
                    freecam::takeInput(host_);
                    inputTaken_ = true;
                } else {
                    turnOff(switches_.freeCamera); // said once: not tried again at every pass
                }
            }
            if (camera_ && wantCamera && !closing_)
                move(seconds);
            if (wantFly && !flying_)
                startFlying();
            else if (!wantFly && flying_)
                stopFlying();
            if (flying_ && wantFly)
                fly(seconds);
            if (wantHidden)
                hideInterface(now);
            else if (!hidden_.empty())
                showInterface();
        }
    }

private:
    // The menu's switches, written by its thread; one the manifest leaves out (null) is off.
    static bool isOn(const bool* option)
    {
        return option && std::atomic_ref(*const_cast<bool*>(option)).load(std::memory_order_relaxed);
    }
    static void turnOff(const bool* option)
    {
        std::atomic_ref(*const_cast<bool*>(option)).store(false, std::memory_order_relaxed);
    }

    // The free camera and flying exclude each other: the one just turned on turns the other off (both keep the movement
    // keys), and a banner says so.
    void keepOne(bool& wantCamera, bool& wantFly)
    {
        if (wantCamera && wantFly) {
            const bool cameraWins = !hadCamera_;
            turnOff(cameraWins ? switches_.fly : switches_.freeCamera);
            (cameraWins ? wantFly : wantCamera) = false;
            notify_(xm::tr(cameraWins ? freecam::kFlyOff : freecam::kOffToFly));
        }
        hadCamera_ = wantCamera;
    }

    // Another character: a load replaces the world, the camera with it; a living controller that took another character (a
    // party member) is given its view and the interface back first, then all starts over. False while the game takes none of
    // that: to be called again, all as it was.
    bool leaveCharacter()
    {
        const bool living = ue_->itemOf(controller_) != 0;
        if (camera_) {
            giveInputBack(); // whatever becomes of the controller, and before close's calls, which wait for a busy game
            closing_ = living && !close();
            if (closing_)
                return false;
        }
        if (living && !hidden_.empty()) {
            showInterface();
            if (!hidden_.empty())
                return false;
        }
        camera_ = 0;
        hidden_.clear();
        if (flying_)
            stopFlying(true); // the one left lands; the new character is flown again if the switch is on
        controller_ = 0;
        return true;
    }

    // The keyboard and mouse back to the game, once for each time they were taken.
    void giveInputBack()
    {
        if (std::exchange(inputTaken_, false))
            freecam::giveInputBack(host_);
    }

    // The player's keys, read at each new character and each time the camera or the flight starts: they may have been
    // changed since. Those known are kept when the game has none applied at that moment.
    void readKeys()
    {
        Bindings now = readBindings(*ue_, controller_);
        if (!now.found())
            return;
        bindings_ = std::move(now);
        if (std::string keys = textOf(bindings_); keys != keysTold_)
            log_("camera: the game's movement keys used: " + (keysTold_ = std::move(keys)));
    }

    // The player's controller, its character and its keys; false while there is no character.
    bool findCharacter()
    {
        controller_ = ue_->playerController();
        readKeys();
        pawn_ = ue_->pawnOf(controller_);
        if (!pawn_)
            controller_ = 0;
        return pawn_ != 0;
    }

    bool ready()
    {
        if (ue_)
            return hooked_;
        ue_ = xm::unreal::attach(readMemory, reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr)));
        if (!ue_) {
            log_("camera: no Unreal object table found");
            Sleep(5000);
            return false;
        }
        const std::string result = calls::install(*ue_, slot_);
        hooked_ = !result.starts_with("error");
        if (!hooked_)
            log_("camera: " + result);
        if (!hooked_ && calls::retryable(result)) { // a matter of timing: tried again 2 s later
            ue_.reset();
            Sleep(2000);
        }
        return hooked_;
    }

    bool call(std::uintptr_t object, Call& what, const char* name)
    {
        if (const std::string failed = calls::call(object, what.function, what.bytes.data()); !failed.empty()) {
            log_(std::format("camera: {}: {}", name, failed));
            notTaken_ = notTaken_ || calls::notTaken(failed);
            return false;
        }
        return true;
    }

    // An FTransform of `size` bytes at that place, not turned, its scale 1: rotation (quaternion), translation, scale, each
    // padded to four components, doubles on Unreal 5, floats on Unreal 4. Empty when the size is neither's.
    static std::vector<std::uint8_t> transformAt(const Vec& place, std::size_t size)
    {
        constexpr std::size_t kDoubles = 96, kFloats = 48;
        if (size < kFloats)
            return {};
        std::vector<std::uint8_t> transform(size, 0);
        const double values[] = {0, 0, 0, 1, place.x, place.y, place.z, 0, 1, 1, 1};
        for (std::size_t i = 0; i < std::size(values); ++i) {
            const float narrow = static_cast<float>(values[i]);
            if (size >= kDoubles)
                std::memcpy(transform.data() + i * sizeof(double), &values[i], sizeof(double));
            else
                std::memcpy(transform.data() + i * sizeof(float), &narrow, sizeof(float));
        }
        return transform;
    }

    void open()
    {
        if (!statics_)
            statics_ = ue_->defaultObject("GameplayStatics");
        const std::uintptr_t manager = pointerAt(controller_, ue_->offsetOf(ue_->classOf(controller_), "PlayerCameraManager"));
        auto where = prepare(*ue_, manager, "GetCameraLocation");
        auto look = prepare(*ue_, manager, "GetCameraRotation");
        auto fov = prepare(*ue_, manager, "GetFOVAngle");
        auto spawn = prepare(*ue_, statics_, "BeginDeferredActorSpawnFromClass");
        auto finish = prepare(*ue_, statics_, "FinishSpawningActor");
        const std::uintptr_t cameraClass = ue_->findClass("CameraActor");
        if (!where || !look || !spawn || !finish || !cameraClass || !call(manager, *where, "GetCameraLocation") ||
            !call(manager, *look, "GetCameraRotation")) {
            log_("camera: the engine functions of the free camera are not all there");
            notify_(xm::tr(freecam::kNotAvailable));
            return;
        }
        location_ = readVec(*where, "ReturnValue");
        rotation_ = readVec(*look, "ReturnValue"); // pitch, yaw, roll
        fov_ = fov && call(manager, *fov, "GetFOVAngle") ? fov->get<float>("ReturnValue") : 90.0f;

        const std::vector<std::uint8_t> transform = transformAt(location_, spawn->size("SpawnTransform"));
        if (transform.empty())
            return;
        spawn->set("WorldContextObject", controller_);
        spawn->set("ActorClass", cameraClass);
        spawn->set("SpawnTransform", transform.data(), transform.size());
        spawn->set<std::uint8_t>("CollisionHandlingOverride", 1); // always spawn
        spawn->set<std::uint8_t>("TransformScaleMethod", 1);
        if (!call(statics_, *spawn, "BeginDeferredActorSpawnFromClass"))
            return;
        const std::uintptr_t actor = spawn->get<std::uintptr_t>("ReturnValue");
        finish->set("Actor", actor);
        finish->set("SpawnTransform", transform.data(), transform.size());
        finish->set<std::uint8_t>("TransformScaleMethod", 1);
        if (!actor || !call(statics_, *finish, "FinishSpawningActor")) {
            if (auto destroy = actor ? prepare(*ue_, actor, "K2_DestroyActor") : std::nullopt) // not left half made
                call(actor, *destroy, "K2_DestroyActor");
            return;
        }
        camera_ = actor;
        moveCall_ = prepare(*ue_, camera_, "K2_SetActorLocationAndRotation");
        component_ = pointerAt(camera_, ue_->offsetOf(ue_->classOf(camera_), "CameraComponent"));
        fovCall_ = prepare(*ue_, component_, "SetFieldOfView");
        // The engine's camera actors keep 16:9, with black bars on a wider screen: this one fills it, as the game's does.
        if (auto fill = prepare(*ue_, component_, "SetConstraintAspectRatio")) // its one parameter left at zero: false
            call(component_, *fill, "SetConstraintAspectRatio");

        // What the game was looking through, given back when the camera is closed: the character in most games, a camera
        // of its own in others (a turn-based RPG's top-down BP_TacticalCamera).
        if (auto target = prepare(*ue_, controller_, "GetViewTarget"); target && call(controller_, *target, "GetViewTarget"))
            previousView_ = target->get<std::uintptr_t>("ReturnValue");
        if (auto view = prepare(*ue_, controller_, "SetViewTargetWithBlend")) {
            view->set("NewViewTarget", camera_);
            call(controller_, *view, "SetViewTargetWithBlend");
        }
        for (const auto& [name, parameter] : {std::pair{"SetIgnoreMoveInput", "bNewMoveInput"}, std::pair{"SetIgnoreLookInput", "bNewLookInput"}})
            if (auto ignore = prepare(*ue_, controller_, name)) {
                ignore->set<std::uint8_t>(parameter, 1);
                call(controller_, *ignore, name);
            }
        changed_ = true;
        log_("camera: free camera on");
    }

    // An actor still there: a load or a death may have freed it, and another object taken its address.
    bool livingActor(std::uintptr_t object) const
    {
        return ue_->itemOf(object) && calls::findFunction(*ue_, ue_->classOf(object), "K2_DestroyActor");
    }

    // What the controller looks through once the free camera is closed: what it did before, unless that was a character it
    // no longer has or is gone; then the one it has now. 0: none, the engine's own choice.
    std::uintptr_t viewToGiveBack() const
    {
        const std::uintptr_t now = ue_->pawnOf(controller_);
        if (now != pawn_ && now && (previousView_ == pawn_ || !livingActor(previousView_)))
            return now;
        for (const std::uintptr_t view : {previousView_, pawn_})
            if (livingActor(view))
                return view;
        return 0;
    }

    // The game's view, keys and mouse given back, then the camera's actor removed. False when the game took none of a call:
    // all is asked again at the next pass, or the character would stay without its keys.
    bool close()
    {
        notTaken_ = false;
        if (auto view = prepare(*ue_, controller_, "SetViewTargetWithBlend")) {
            view->set("NewViewTarget", viewToGiveBack());
            call(controller_, *view, "SetViewTargetWithBlend");
        }
        for (const char* name : {"ResetIgnoreMoveInput", "ResetIgnoreLookInput"})
            if (auto reset = prepare(*ue_, controller_, name))
                call(controller_, *reset, name);
        if (notTaken_)
            return false;
        previousView_ = 0;
        if (auto destroy = prepare(*ue_, camera_, "K2_DestroyActor"))
            call(camera_, *destroy, "K2_DestroyActor");
        camera_ = 0;
        log_("camera: free camera off");
        return true;
    }

    // Where the keys held point: the game's own bindings (the player's), else keys by position: WASD (ZQSD on AZERTY),
    // E up, Q down, Shift faster.
    struct Axes {
        double forward = 0, side = 0, up = 0;
        bool fast = false;
    };
    Axes axes() const
    {
        const HKL layout = GetKeyboardLayout(GetWindowThreadProcessId(window_, nullptr));
        const auto at = [&](UINT scan) { return keyHeld(static_cast<int>(MapVirtualKeyExW(scan, MAPVK_VSC_TO_VK, layout))); };
        const auto held = [&](const std::vector<Key>& keys) {
            return std::ranges::any_of(keys, [&](const Key& k) { return k.scan ? at(k.scan) : keyHeld(k.vk); });
        };
        const auto pull = [](bool one, bool other) { return (one ? 1.0 : 0.0) - (other ? 1.0 : 0.0); };
        if (!bindings_.found())
            return {pull(at(freecam::kForwardScan), at(freecam::kBackScan)), pull(at(freecam::kRightScan), at(freecam::kLeftScan)),
                    pull(at(freecam::kUpScan), at(freecam::kDownScan)), keyHeld(VK_SHIFT)};
        // A game without jump or crouch (an action game's Space dodges): E up and Q down, by position, as without bindings.
        const bool up = bindings_.up.empty() ? at(freecam::kUpScan) : held(bindings_.up);
        const bool down = bindings_.down.empty() ? at(freecam::kDownScan) : held(bindings_.down);
        return {pull(held(bindings_.forward), held(bindings_.back)), pull(held(bindings_.right), held(bindings_.left)), pull(up, down),
                bindings_.fast.empty() ? keyHeld(VK_SHIFT) : held(bindings_.fast)};
    }

    // `place` moved `distance` as the keys ask: along `look` (its pitch and yaw, in degrees), to the side, straight up.
    static void moveAlong(Vec& place, const Vec& look, const Axes& axes, double distance)
    {
        using xm::unreal::kRadiansPerDegree;
        const double p = look.x * kRadiansPerDegree, y = look.y * kRadiansPerDegree;
        place.x += (axes.forward * std::cos(p) * std::cos(y) - axes.side * std::sin(y)) * distance;
        place.y += (axes.forward * std::cos(p) * std::sin(y) + axes.side * std::cos(y)) * distance;
        place.z += (axes.forward * std::sin(p) + axes.up) * distance;
    }

    // Flying: the character's movement component in its flying mode (held in the air, no gravity), the character moved
    // from the keyboard, the game keeping its camera and the mouse. Its own walking ignores the keys meanwhile (tried on
    // an open-world RPG: neither the movement input nor the velocity move a flying character there).
    // A character that cannot fly now (the main menu's has no movement component) is tried again 3 s later; the
    // switch stays on, so that the character of the save flies once loaded.
    void startFlying()
    {
        const auto now = std::chrono::steady_clock::now();
        constexpr auto kTryFlying = std::chrono::seconds(3);
        if (now - lastFlyTry_ < kTryFlying)
            return;
        lastFlyTry_ = now;
        readKeys();
        movement_ = pointerAt(pawn_, ue_->offsetOf(ue_->classOf(pawn_), "CharacterMovement"));
        modeCall_ = prepare(*ue_, movement_, "SetMovementMode");
        placeCall_ = prepare(*ue_, pawn_, "K2_SetActorLocation");
        whereCall_ = prepare(*ue_, pawn_, "K2_GetActorLocation");
        if (!modeCall_ || !placeCall_ || !whereCall_ || !call(pawn_, *whereCall_, "K2_GetActorLocation")) {
            if (std::exchange(flyRefused_, pawn_) != pawn_) // said once per character
                log_(std::format("fly: {} cannot fly (no movement component, or the engine functions are missing)",
                                 ue_->nameOf(ue_->classOf(pawn_))));
            return;
        }
        flyAt_ = readVec(*whereCall_, "ReturnValue");
        setMode(positions::kFlying);
        flying_ = true;
        timeBeginPeriod(1);
        log_("fly: on");
    }

    // The character falling again; asked again at the next pass when the game took none of the call, unless it is `left`
    // for another.
    void stopFlying(bool left = false)
    {
        notTaken_ = false;
        // Its class asked again: a load may have made another object at its address.
        if (ue_->itemOf(movement_) && calls::findFunction(*ue_, ue_->classOf(movement_), "SetMovementMode") == modeCall_->function)
            setMode(positions::kFalling); // gravity takes it back to the ground
        if (notTaken_ && !left)
            return;
        flying_ = false;
        timeEndPeriod(1);
        log_("fly: off");
    }

    void setMode(std::uint8_t mode)
    {
        Call set = *modeCall_;
        set.set<std::uint8_t>("NewMovementMode", mode);
        call(movement_, set, "SetMovementMode");
    }

    // The view's direction: the controller's ControlRotation (pitch, yaw), doubles on Unreal 5, floats on Unreal 4.
    Vec controlRotation() const
    {
        const std::int32_t at = ue_->offsetOf(ue_->classOf(controller_), "ControlRotation");
        if (at <= 0)
            return {};
        const std::uintptr_t rotation = controller_ + static_cast<std::uintptr_t>(at);
        if (placeCall_->size("NewLocation") >= sizeof(Vec)) {
            Vec look;
            readMemory(rotation, &look, sizeof look);
            return look;
        }
        float raw[3] = {};
        readMemory(rotation, raw, sizeof raw);
        return {raw[0], raw[1], raw[2]};
    }

    // The movement keys (the game's own, else by position: WASD on QWERTY, ZQSD on AZERTY) along the view, while the
    // game is in front and the menu closed. Still: held where it is, its flying mode set again twice a second (a hit
    // or a landing may change it).
    void fly(double seconds)
    {
        if (host_.menuOpen() || !xm::gameInFront(window_))
            return;
        const Axes axes = this->axes();
        const bool still = !axes.forward && !axes.side && !axes.up;
        const auto now = std::chrono::steady_clock::now();
        constexpr auto kCheckMode = std::chrono::milliseconds(500);
        if (now - lastMode_ > kCheckMode) {
            lastMode_ = now;
            const std::int32_t modeAt = ue_->offsetOf(ue_->classOf(movement_), "MovementMode");
            std::uint8_t mode = 0;
            if (modeAt > 0 && readMemory(movement_ + static_cast<std::uintptr_t>(modeAt), &mode, 1) && mode != positions::kFlying)
                setMode(positions::kFlying);
            if (still && call(pawn_, *whereCall_, "K2_GetActorLocation"))
                flyAt_ = readVec(*whereCall_, "ReturnValue"); // where the game put it (pushed, carried)
        }
        if (still)
            return;
        const std::lock_guard moving(positions::moving());
        if (teleports_ != positions::teleports()) { // teleported: from there, else this step would take it back
            if (!call(pawn_, *whereCall_, "K2_GetActorLocation"))
                return; // the game busy: read again before any step
            flyAt_ = readVec(*whereCall_, "ReturnValue");
            teleports_ = positions::teleports();
        }
        const Vec look = controlRotation();
        constexpr double kFlySpeed = 1000, kFastFlySpeed = 3000; // centimetres a second
        moveAlong(flyAt_, look, axes, (axes.fast ? kFastFlySpeed : kFlySpeed) * seconds);
        Call place = *placeCall_;
        writeVec(place, "NewLocation", flyAt_);
        place.set<std::uint8_t>("bSweep", 1); // walls and the ground stop it
        call(pawn_, place, "K2_SetActorLocation");
        if (!place.get<std::uint8_t>("ReturnValue") && call(pawn_, *whereCall_, "K2_GetActorLocation"))
            flyAt_ = readVec(*whereCall_, "ReturnValue"); // stopped by something: from where it stands
    }

    // The keyboard, while the game is in front and the menu closed: the movement keys (the game's own, else by position:
    // WASD on QWERTY, ZQSD on AZERTY), arrows to turn, Page Up and Down the field of view.
    void move(double seconds)
    {
        long dx = 0, dy = 0;
        host_.motion(dx, dy); // taken even when unused: no jump when the menu closes
        if (host_.menuOpen() || !xm::gameInFront(window_))
            return;
        const Axes axes = this->axes();
        const double turn = freecam::kTurn * seconds; // degrees
        const double yaw = int(keyHeld(VK_RIGHT)) - int(keyHeld(VK_LEFT));
        const double pitch = int(keyHeld(VK_UP)) - int(keyHeld(VK_DOWN));
        constexpr double kMouseDegrees = freecam::kMouseDegrees, kMostPitch = freecam::kMostPitch, kCmPerMetre = 100;
        constexpr double kZoom = 45;                          // the view's degrees a second
        constexpr float kNarrowest = 10, kWidest = 150;
        const double zoom = int(keyHeld(VK_NEXT)) - int(keyHeld(VK_PRIOR));
        if (axes.forward || axes.side || axes.up || yaw || pitch || dx || dy)
            changed_ = true;
        rotation_.y += yaw * turn + dx * kMouseDegrees;
        rotation_.x = std::clamp(rotation_.x + pitch * turn - dy * kMouseDegrees, -kMostPitch, kMostPitch);
        moveAlong(location_, rotation_, axes, (axes.fast ? freecam::kFastSpeed : freecam::kSpeed) * kCmPerMetre * seconds);
        if (changed_ && moveCall_) {
            changed_ = false;
            Call move = *moveCall_;
            writeVec(move, "NewLocation", location_);
            writeVec(move, "NewRotation", rotation_);
            move.set<std::uint8_t>("bTeleport", 1);
            call(camera_, move, "K2_SetActorLocationAndRotation");
        }
        if (zoom && fovCall_ && component_) {
            fov_ = std::clamp(fov_ + static_cast<float>(zoom * kZoom * seconds), kNarrowest, kWidest);
            Call set = *fovCall_;
            set.set("InFieldOfView", fov_);
            call(component_, set, "SetFieldOfView");
        }
    }

    // The game's top-level widgets (its HUD) hidden, their own visibility kept to give back; checked every 2 s, for
    // the widgets the game adds later.
    void hideInterface(std::chrono::steady_clock::time_point now)
    {
        constexpr auto kHideAgain = std::chrono::seconds(2);
        if (now - lastHide_ < kHideAgain)
            return;
        lastHide_ = now;
        if (!widgets_)
            widgets_ = ue_->defaultObject("WidgetBlueprintLibrary");
        auto all = prepare(*ue_, widgets_, "GetAllWidgetsOfClass");
        const std::uintptr_t userWidget = ue_->findClass("UserWidget");
        if (!all || !userWidget)
            return;
        all->set("WorldContextObject", controller_);
        all->set("WidgetClass", userWidget);
        all->set<std::uint8_t>("TopLevelOnly", 1);
        // shortcut: the FoundWidgets array the engine fills is its allocation and is never freed (a few bytes per widget,
        // every 2 s while the interface is hidden); free it through the engine's allocator if long photo sessions show it.
        if (!call(widgets_, *all, "GetAllWidgetsOfClass"))
            return;
        const auto array = all->get<std::uintptr_t>("FoundWidgets");
        std::int32_t count = 0;
        if (const auto* f = all->field("FoundWidgets"))
            std::memcpy(&count, all->bytes.data() + f->offset + 8, 4);
        for (std::int32_t i = 0; i < std::min(count, 64); ++i) {
            std::uintptr_t widget = 0;
            readMemory(array + 8 * static_cast<std::uintptr_t>(i), &widget, 8);
            auto get = prepare(*ue_, widget, "GetVisibility");
            auto set = prepare(*ue_, widget, "SetVisibility");
            if (!get || !set || !call(widget, *get, "GetVisibility"))
                continue;
            const auto visibility = get->get<std::uint8_t>("ReturnValue");
            if (visibility == 1 || visibility == 2) // collapsed or hidden already
                continue;
            hidden_.emplace_back(widget, visibility);
            set->set<std::uint8_t>("InVisibility", 1); // collapsed
            call(widget, *set, "SetVisibility");
        }
    }

    // Each widget's own visibility given back; one the game took no call for stays, for the next pass.
    void showInterface()
    {
        std::erase_if(hidden_, [this](const auto& hidden) {
            const auto& [widget, visibility] = hidden;
            auto set = ue_->itemOf(widget) ? prepare(*ue_, widget, "SetVisibility") : std::nullopt;
            if (!set)
                return true; // freed meanwhile
            set->set<std::uint8_t>("InVisibility", visibility);
            notTaken_ = false;
            call(widget, *set, "SetVisibility");
            return !notTaken_;
        });
    }

    Switches switches_;
    int slot_;
    Host host_;
    HWND window_;
    std::function<void(const std::string&)> log_, notify_;
    std::optional<Reader> ue_;
    bool hooked_ = false;
    bool inputTaken_ = false; // freecam::takeInput's, to be given back
    bool closing_ = false;    // close() begun, the game too busy to end it
    bool notTaken_ = false; // the game took none of a call since this was last cleared (calls::notTaken)
    std::uintptr_t statics_ = 0, widgets_ = 0, controller_ = 0, pawn_ = 0, camera_ = 0, component_ = 0;
    std::uintptr_t previousView_ = 0; // the game's view target before the free camera
    std::optional<Call> moveCall_, fovCall_;
    Vec location_, rotation_;
    bool flying_ = false;
    bool hadCamera_ = false; // the free camera's switch at the last pass: tells which of the two was just turned on
    Bindings bindings_;
    std::string keysTold_; // said again only when they change
    std::uintptr_t movement_ = 0;
    std::optional<Call> modeCall_, placeCall_, whereCall_;
    Vec flyAt_;
    std::chrono::steady_clock::time_point lastMode_, lastFlyTry_;
    unsigned teleports_ = 0; // positions::teleports when flyAt_ was last read
    std::uintptr_t flyRefused_ = 0;
    float fov_ = 90.0f;
    bool changed_ = false;
    std::vector<std::pair<std::uintptr_t, std::uint8_t>> hidden_;
    std::chrono::steady_clock::time_point lastHide_;
};

} // namespace

void start(Switches switches, int processEventSlot, Host host, bool inputSettingsKeys, bool lettersByPlace, bool enhancedLettersTyped)
{
    g_inputSettingsKeys = inputSettingsKeys;
    g_lettersByPlace = lettersByPlace;
    g_enhancedLettersTyped = enhancedLettersTyped;
    std::thread([switches, processEventSlot, host = std::move(host)] {
        FreeCamera camera(switches, processEventSlot, host);
        camera.run();
    }).detach();
}

} // namespace camera
