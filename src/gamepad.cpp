#include "gamepad.hpp"
#include "game.hpp"

#include <cmath>

namespace pusu {
namespace {
// Modern input defaults. Deltas feed the same sensitivity and filter as the mouse.
constexpr int move_threshold = 12000;
constexpr int look_deadzone = 8192;
constexpr double look_units_per_second = 600;

double look(int axis) {
    if (axis > look_deadzone) return double(axis - look_deadzone) / (32767 - look_deadzone);
    if (axis < -look_deadzone) return double(axis + look_deadzone) / (32768 - look_deadzone);
    return 0;
}
} // namespace

Gamepad::Gamepad() : initialized_(SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER) == 0) {
    if (initialized_) refresh();
    else SDL_LogWarn(SDL_LOG_CATEGORY_INPUT, "Gamepad unavailable: %s", SDL_GetError());
}

Gamepad::~Gamepad() {
    if (controller_) SDL_GameControllerClose(controller_);
    if (initialized_) SDL_QuitSubSystem(SDL_INIT_GAMECONTROLLER);
}

bool Gamepad::connected() const {
    return controller_ && SDL_GameControllerGetAttached(controller_);
}

void Gamepad::refresh() {
    if (connected()) return;
    if (controller_) SDL_GameControllerClose(controller_);
    controller_ = nullptr;
    instance_ = -1;
    const int count = SDL_NumJoysticks();
    for (int index = 0; index < count; ++index) {
        if (!SDL_IsGameController(index)) continue;
        auto* candidate = SDL_GameControllerOpen(index);
        if (!candidate) continue;
        const auto id = SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(candidate));
        if (id >= 0) {
            controller_ = candidate;
            instance_ = id;
            return;
        }
        SDL_GameControllerClose(candidate);
    }
}

void Gamepad::event(const SDL_Event& event) {
    // Added carries a device index. Removed carries a stable instance ID.
    if (initialized_ && (event.type == SDL_CONTROLLERDEVICEADDED ||
        (event.type == SDL_CONTROLLERDEVICEREMOVED && event.cdevice.which == instance_)))
        refresh();
}

bool Gamepad::accepts(const SDL_Event& event) const {
    if (!connected()) return false;
    switch (event.type) {
    case SDL_CONTROLLERBUTTONDOWN:
    case SDL_CONTROLLERBUTTONUP: return event.cbutton.which == instance_;
    case SDL_CONTROLLERAXISMOTION: return event.caxis.which == instance_;
    default: return false;
    }
}

void Gamepad::poll(GameInput& input, double elapsed) {
    if (!connected()) return;
    const auto axis = [&](SDL_GameControllerAxis a) { return SDL_GameControllerGetAxis(controller_, a); };
    const auto held = [&](SDL_GameControllerButton b) { return SDL_GameControllerGetButton(controller_, b) != 0; };
    const auto x = axis(SDL_CONTROLLER_AXIS_LEFTX);
    const auto y = axis(SDL_CONTROLLER_AXIS_LEFTY);
    input.forward_down |= y < -move_threshold || held(SDL_CONTROLLER_BUTTON_DPAD_UP);
    input.backward_down |= y > move_threshold || held(SDL_CONTROLLER_BUTTON_DPAD_DOWN);
    input.left_down |= x < -move_threshold || held(SDL_CONTROLLER_BUTTON_DPAD_LEFT);
    input.right_down |= x > move_threshold || held(SDL_CONTROLLER_BUTTON_DPAD_RIGHT);
    input.jump |= held(SDL_CONTROLLER_BUTTON_A);
    input.crouch |= held(SDL_CONTROLLER_BUTTON_B);
    input.use |= held(SDL_CONTROLLER_BUTTON_X);
    input.reload |= held(SDL_CONTROLLER_BUTTON_Y);
    input.walk |= held(SDL_CONTROLLER_BUTTON_LEFTSHOULDER);
    input.change_weapon |= held(SDL_CONTROLLER_BUTTON_RIGHTSHOULDER);
    // Kabus 22 uses half travel. The actor handles held actions and release edges.
    input.aim |= axis(SDL_CONTROLLER_AXIS_TRIGGERLEFT) >= 16384;
    input.fire |= axis(SDL_CONTROLLER_AXIS_TRIGGERRIGHT) >= 16384;
    if (std::isfinite(elapsed) && elapsed > 0) {
        const double scale = elapsed * look_units_per_second;
        input.mouse_x += static_cast<float>(look(axis(SDL_CONTROLLER_AXIS_RIGHTX)) * scale);
        input.mouse_y += static_cast<float>(look(axis(SDL_CONTROLLER_AXIS_RIGHTY)) * scale);
    }
}
} // namespace pusu
