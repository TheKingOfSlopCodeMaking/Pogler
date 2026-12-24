#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "Core/Error.h"
#include "Core/Types.h"

namespace nova {

// What the person at the keyboard wants the character (or the boat, or the car) to do this frame.
struct PlayerInput {
    f32 forward = 0.0f, right = 0.0f; // -1..1
    bool sprint = false;
    bool jump = false;   // held
    bool strike = false; // held
    bool use = false;    // pressed this frame: into or out of the boat or the car, picks things up
    bool newCar = false; // pressed this frame
    u8 weapon = 0;       // pressed this frame: 1 = hammer, 2 = rocket launcher
    f32 yaw = 0.0f, pitch = 0.0f; // camera turn, radians
    f32 zoom = 0.0f;     // wheel steps
};

// Plays the game by itself, for checks (--play): steps separated by commas, each a list of keys
// joined with + and a duration in seconds, or a command.
//   "W 2, W+Shift 1.5, look 90 -10, LMB 0.5, E, wait 1, Space+W 0.4, 2, shot"
// `look` turns the camera by degrees; `shot` takes a picture; `say <text>` sends a line to the chat, where
// it can be a command ("say -put highway/lamp 5 2.5 8"); `T` opens the chat, or closes it.
class PlayScript {
public:
    static Result<PlayScript> Parse(std::string_view text);

    struct Frame {
        PlayerInput input;
        bool shot = false;
        bool chat = false;
        std::string say;
    };
    [[nodiscard]] Frame Next(f64 deltaSeconds);
    [[nodiscard]] bool Done() const { return m_step >= m_steps.size(); }

private:
    struct Step {
        PlayerInput input;
        f64 seconds = 0.0;
        bool shot = false;
        bool chat = false;
        std::string say;
    };
    std::vector<Step> m_steps;
    size_t m_step = 0;
    f64 m_elapsed = 0.0;
};

} // namespace nova
