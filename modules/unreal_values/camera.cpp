#include "camera.hpp"

#include "core/i18n.hpp"
#include "core/unreal.hpp"
#include "unreal/calls.hpp"

#include <windows.h>
#include <timeapi.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

namespace camera {
namespace {

using xm::unreal::Reader;

bool readMemory(std::uintptr_t address, void* out, std::size_t size)
{
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address), out, size, nullptr) != 0;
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
    if (call.size(name) >= 24) {
        const auto* f = call.field(name);
        std::memcpy(&v, call.bytes.data() + f->offset, 24);
    } else if (call.size(name) >= 12) {
        float raw[3] = {};
        std::memcpy(raw, call.bytes.data() + call.field(name)->offset, 12);
        v = {raw[0], raw[1], raw[2]};
    }
    return v;
}

void writeVec(Call& call, const char* name, Vec v)
{
    if (call.size(name) >= 24) {
        call.set(name, &v, 24);
    } else {
        const float raw[3] = {static_cast<float>(v.x), static_cast<float>(v.y), static_cast<float>(v.z)};
        call.set(name, raw, 12);
    }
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
        for (auto last = std::chrono::steady_clock::now();; Sleep(camera_ ? 1 : 15)) {
            const auto now = std::chrono::steady_clock::now();
            const double seconds = std::min(0.1, std::chrono::duration<double>(now - last).count());
            last = now;
            const bool wantCamera = std::atomic_ref(const_cast<bool&>(*switches_.freeCamera)).load(std::memory_order_relaxed);
            const bool wantHidden = std::atomic_ref(const_cast<bool&>(*switches_.hideInterface)).load(std::memory_order_relaxed);
            if (!wantCamera && !camera_ && !wantHidden && hidden_.empty()) {
                controller_ = 0; // a load meanwhile would leave it freed: found again at the next use
                continue;
            }
            if (!ready())
                continue;
            // Another character: a load replaces the world, the camera with it; a living controller that took another
            // character (a party member) is given its view and the interface back first, then all starts over.
            if (controller_ && ue_->pawnOf(controller_) != pawn_) {
                if (ue_->itemOf(controller_)) {
                    if (camera_)
                        close();
                    if (!hidden_.empty())
                        showInterface();
                }
                if (camera_) {
                    host_.holdInput(false);
                    timeEndPeriod(1);
                }
                camera_ = 0;
                hidden_.clear();
                controller_ = 0;
            }
            if (!controller_) {
                controller_ = ue_->playerController();
                pawn_ = ue_->pawnOf(controller_);
                if (!pawn_) {
                    controller_ = 0;
                    Sleep(500);
                    continue;
                }
            }
            if (wantCamera && !camera_) {
                open();
                if (camera_) {
                    timeBeginPeriod(1);
                    host_.holdInput(true);
                } else { // said once: not tried again at every pass
                    std::atomic_ref(*const_cast<bool*>(switches_.freeCamera)).store(false, std::memory_order_relaxed);
                }
            } else if (!wantCamera && camera_) {
                close();
                host_.holdInput(false);
                timeEndPeriod(1);
            }
            if (camera_)
                move(seconds);
            if (wantHidden)
                hideInterface(now);
            else if (!hidden_.empty())
                showInterface();
        }
    }

private:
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
        const std::string result = calls::install(ue_->object(0), slot_);
        hooked_ = !result.starts_with("error");
        if (!hooked_)
            log_("camera: " + result);
        if (!hooked_ && calls::retryable(result)) { // a matter of timing: tried again 2 s later
            ue_.reset();
            Sleep(2000);
        }
        return hooked_;
    }

    // The class default object static functions are called on ("Default__GameplayStatics").
    std::uintptr_t defaults(const std::string& className)
    {
        const std::string wanted = "Default__" + className;
        for (std::size_t i = 0, count = ue_->objectCount(); i < count; ++i)
            if (const std::uintptr_t object = ue_->object(i); object && ue_->nameOf(object) == wanted)
                return object;
        return 0;
    }

    bool call(std::uintptr_t object, Call& what, const char* name)
    {
        if (const std::string failed = calls::call(object, what.function, what.bytes.data()); !failed.empty()) {
            log_(std::format("camera: {}: {}", name, failed));
            return false;
        }
        return true;
    }

    void open()
    {
        if (!statics_)
            statics_ = defaults("GameplayStatics");
        const std::int32_t managerOffset = ue_->offsetOf(ue_->classOf(controller_), "PlayerCameraManager");
        std::uintptr_t manager = 0;
        if (managerOffset > 0)
            readMemory(controller_ + static_cast<std::uintptr_t>(managerOffset), &manager, 8);
        auto where = prepare(*ue_, manager, "GetCameraLocation");
        auto look = prepare(*ue_, manager, "GetCameraRotation");
        auto fov = prepare(*ue_, manager, "GetFOVAngle");
        auto spawn = prepare(*ue_, statics_, "BeginDeferredActorSpawnFromClass");
        auto finish = prepare(*ue_, statics_, "FinishSpawningActor");
        const std::uintptr_t cameraClass = ue_->findClass("CameraActor");
        if (!where || !look || !spawn || !finish || !cameraClass || !call(manager, *where, "GetCameraLocation") ||
            !call(manager, *look, "GetCameraRotation")) {
            log_("camera: the engine functions of the free camera are not all there");
            notify_(xm::tr("Free camera not available in this game"));
            return;
        }
        location_ = readVec(*where, "ReturnValue");
        rotation_ = readVec(*look, "ReturnValue"); // pitch, yaw, roll
        fov_ = fov && call(manager, *fov, "GetFOVAngle") ? fov->get<float>("ReturnValue") : 90.0f;

        // FTransform: rotation (quaternion), translation, scale, each padded to four components.
        std::vector<std::uint8_t> transform(spawn->size("SpawnTransform"), 0);
        const bool wide = transform.size() >= 96;
        const auto put = [&](std::size_t index, double value) {
            if (wide)
                std::memcpy(transform.data() + index * 8, &value, 8);
            else {
                const float narrow = static_cast<float>(value);
                std::memcpy(transform.data() + index * 4, &narrow, 4);
            }
        };
        if (transform.size() < 48)
            return;
        put(3, 1.0); // identity rotation
        put(4, location_.x), put(5, location_.y), put(6, location_.z);
        put(8, 1.0), put(9, 1.0), put(10, 1.0);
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
        const std::int32_t componentOffset = ue_->offsetOf(ue_->classOf(camera_), "CameraComponent");
        std::uintptr_t component = 0;
        if (componentOffset > 0)
            readMemory(camera_ + static_cast<std::uintptr_t>(componentOffset), &component, 8);
        fovCall_ = prepare(*ue_, component, "SetFieldOfView");
        component_ = component;

        // What the game was looking through, given back when the camera is closed: the character in most games, a camera
        // of its own in others (Solasta II's top-down BP_BrimstoneCamera).
        if (auto target = prepare(*ue_, controller_, "GetViewTarget"); target && call(controller_, *target, "GetViewTarget"))
            previousView_ = target->get<std::uintptr_t>("ReturnValue");
        if (auto view = prepare(*ue_, controller_, "SetViewTargetWithBlend")) {
            view->set("NewViewTarget", camera_);
            call(controller_, *view, "SetViewTargetWithBlend");
        }
        for (const char* name : {"SetIgnoreMoveInput", "SetIgnoreLookInput"})
            if (auto ignore = prepare(*ue_, controller_, name)) {
                ignore->set<std::uint8_t>(name[9] == 'M' ? "bNewMoveInput" : "bNewLookInput", 1);
                call(controller_, *ignore, name);
            }
        changed_ = true;
        log_("camera: free camera on");
    }

    void close()
    {
        if (auto view = prepare(*ue_, controller_, "SetViewTargetWithBlend")) {
            view->set("NewViewTarget", previousView_ ? previousView_ : pawn_);
            call(controller_, *view, "SetViewTargetWithBlend");
        }
        previousView_ = 0;
        for (const char* name : {"ResetIgnoreMoveInput", "ResetIgnoreLookInput"})
            if (auto reset = prepare(*ue_, controller_, name))
                call(controller_, *reset, name);
        if (auto destroy = prepare(*ue_, camera_, "K2_DestroyActor"))
            call(camera_, *destroy, "K2_DestroyActor");
        camera_ = 0;
        log_("camera: free camera off");
    }

    // The keyboard, while the game is in front and the menu closed: movement keys by position (WASD on QWERTY, ZQSD on
    // AZERTY), Q and E down and up, arrows to turn, Shift faster, Page Up and Down the field of view.
    void move(double seconds)
    {
        long dx = 0, dy = 0;
        host_.motion(dx, dy); // taken even when unused: no jump when the menu closes
        if (host_.menuOpen() || GetForegroundWindow() != window_)
            return;
        const HKL layout = GetKeyboardLayout(GetWindowThreadProcessId(window_, nullptr));
        const auto at = [&](UINT scan) { return (GetAsyncKeyState(static_cast<int>(MapVirtualKeyExW(scan, MAPVK_VSC_TO_VK, layout))) & 0x8000) != 0; };
        const auto key = [](int code) { return (GetAsyncKeyState(code) & 0x8000) != 0; };
        const double speed = (key(VK_SHIFT) ? 2400.0 : 600.0) * seconds; // centimetres
        const double turn = 90.0 * seconds;                                // degrees
        const double forward = (at(0x11) ? 1 : 0) - (at(0x1F) ? 1 : 0);
        const double side = (at(0x20) ? 1 : 0) - (at(0x1E) ? 1 : 0);
        const double up = (at(0x12) ? 1 : 0) - (at(0x10) ? 1 : 0);
        const double yaw = (key(VK_RIGHT) ? 1 : 0) - (key(VK_LEFT) ? 1 : 0);
        const double pitch = (key(VK_UP) ? 1 : 0) - (key(VK_DOWN) ? 1 : 0);
        const double zoom = (key(VK_NEXT) ? 1 : 0) - (key(VK_PRIOR) ? 1 : 0);
        if (forward || side || up || yaw || pitch || dx || dy)
            changed_ = true;
        constexpr double kMouse = 0.07; // degrees per Raw Input count
        rotation_.y += yaw * turn + dx * kMouse;
        rotation_.x = std::clamp(rotation_.x + pitch * turn - dy * kMouse, -89.0, 89.0);
        const double p = rotation_.x * 3.14159265358979 / 180.0, y = rotation_.y * 3.14159265358979 / 180.0;
        location_.x += (forward * std::cos(p) * std::cos(y) - side * std::sin(y)) * speed;
        location_.y += (forward * std::cos(p) * std::sin(y) + side * std::cos(y)) * speed;
        location_.z += (forward * std::sin(p) + up) * speed;
        if (changed_ && moveCall_) {
            changed_ = false;
            Call move = *moveCall_;
            writeVec(move, "NewLocation", location_);
            writeVec(move, "NewRotation", rotation_);
            move.set<std::uint8_t>("bTeleport", 1);
            call(camera_, move, "K2_SetActorLocationAndRotation");
        }
        if (zoom && fovCall_ && component_) {
            fov_ = std::clamp(fov_ + static_cast<float>(zoom * 45.0 * seconds), 10.0f, 150.0f);
            Call set = *fovCall_;
            set.set("InFieldOfView", fov_);
            call(component_, set, "SetFieldOfView");
        }
    }

    // The game's top-level widgets (its HUD) hidden, their own visibility kept to give back; checked every 2 s, for
    // the widgets the game adds later.
    void hideInterface(std::chrono::steady_clock::time_point now)
    {
        if (now - lastHide_ < std::chrono::seconds(2))
            return;
        lastHide_ = now;
        if (!widgets_)
            widgets_ = defaults("WidgetBlueprintLibrary");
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

    void showInterface()
    {
        for (const auto& [widget, visibility] : hidden_)
            if (auto set = ue_->itemOf(widget) ? prepare(*ue_, widget, "SetVisibility") : std::nullopt) { // freed meanwhile: skipped
                set->set<std::uint8_t>("InVisibility", visibility);
                call(widget, *set, "SetVisibility");
            }
        hidden_.clear();
    }

    Switches switches_;
    int slot_;
    Host host_;
    HWND window_;
    std::function<void(const std::string&)> log_, notify_;
    std::optional<Reader> ue_;
    bool hooked_ = false;
    std::uintptr_t statics_ = 0, widgets_ = 0, controller_ = 0, pawn_ = 0, camera_ = 0, component_ = 0;
    std::uintptr_t previousView_ = 0; // the game's view target before the free camera
    std::optional<Call> moveCall_, fovCall_;
    Vec location_, rotation_;
    float fov_ = 90.0f;
    bool changed_ = false;
    std::vector<std::pair<std::uintptr_t, std::uint8_t>> hidden_;
    std::chrono::steady_clock::time_point lastHide_;
};

} // namespace

void start(Switches switches, int processEventSlot, Host host)
{
    std::thread([switches, processEventSlot, host = std::move(host)] {
        FreeCamera camera(switches, processEventSlot, host);
        camera.run();
    }).detach();
}

} // namespace camera
