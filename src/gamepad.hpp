#pragma once

#include <SDL.h>

namespace pusu {
struct GameInput;

// The first mapped controller owns input until it disconnects.
class Gamepad {
public:
    Gamepad();
    ~Gamepad();
    Gamepad(const Gamepad&) = delete;
    Gamepad& operator=(const Gamepad&) = delete;

    void event(const SDL_Event& event);
    bool accepts(const SDL_Event& event) const;
    bool connected() const;
    void poll(GameInput& input, double elapsed);

private:
    void refresh();
    bool initialized_{};
    SDL_GameController* controller_{};
    SDL_JoystickID instance_{-1};
};
} // namespace pusu
