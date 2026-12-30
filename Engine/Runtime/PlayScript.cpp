#include "Runtime/PlayScript.h"

#include <charconv>
#include <cmath>
#include <numbers>

namespace nova {
namespace {

std::string_view Trim(std::string_view s) {
    const size_t a = s.find_first_not_of(' ');
    return a == std::string_view::npos ? std::string_view{} : s.substr(a, s.find_last_not_of(' ') - a + 1);
}

std::string_view Word(std::string_view& s) {
    s = Trim(s);
    const size_t end = std::min(s.find(' '), s.size());
    const std::string_view word = s.substr(0, end);
    s.remove_prefix(end);
    return word;
}

bool Number(std::string_view text, f32& value) {
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    return error == std::errc{} && end == text.data() + text.size() && std::isfinite(value);
}

} // namespace

Result<PlayScript> PlayScript::Parse(std::string_view text) {
    PlayScript script;
    while (!text.empty()) {
        const size_t comma = std::min(text.find(','), text.size());
        std::string_view rest = Trim(text.substr(0, comma));
        const std::string whole(rest);
        text.remove_prefix(std::min(comma + 1, text.size()));
        if (rest.empty()) {
            continue;
        }
        Step step;
        std::string_view keys = Word(rest);
        f32 a = 0.0f, b = 0.0f;
        if (keys == "look") {
            const bool good = Number(Word(rest), a) && Number(Word(rest), b) && Trim(rest).empty();
            if (!good) {
                return MakeError("--play: '{}': look needs two angles in degrees", whole);
            }
            step.input.yaw = a * std::numbers::pi_v<f32> / 180.0f;
            step.input.pitch = b * std::numbers::pi_v<f32> / 180.0f;
        } else if (keys == "say") {
            step.say = std::string(Trim(rest));
            if (step.say.empty()) {
                return MakeError("--play: say needs a text");
            }
        } else {
            while (!keys.empty()) {
                const size_t plus = std::min(keys.find('+'), keys.size());
                const std::string_view key = keys.substr(0, plus);
                keys.remove_prefix(std::min(plus + 1, keys.size()));
                if (key == "W" || key == "S") {
                    step.input.forward += key == "W" ? 1.0f : -1.0f;
                } else if (key == "D" || key == "A") {
                    step.input.right += key == "D" ? 1.0f : -1.0f;
                } else if (key == "Shift") {
                    step.input.sprint = true;
                } else if (key == "Space") {
                    step.input.jump = true;
                } else if (key == "LMB") {
                    step.input.strike = true;
                } else if (key == "E") {
                    step.input.use = true;
                } else if (key == "R") {
                    step.input.newCar = true;
                } else if (key == "1" || key == "2") {
                    step.input.weapon = key == "1" ? u8{1} : u8{2};
                } else if (key == "Esc") {
                    step.menu.escape = true;
                } else if (key == "Enter") {
                    step.menu.enter = true;
                } else if (key == "Up") {
                    step.menu.up = true;
                } else if (key == "Down") {
                    step.menu.down = true;
                } else if (key == "Left") {
                    step.menu.left = true;
                } else if (key == "Right") {
                    step.menu.right = true;
                } else if (key == "shot") {
                    step.shot = true;
                } else if (key == "T") {
                    step.chat = true;
                } else if (key != "wait") {
                    return MakeError("--play: '{}': unknown key '{}'", whole, key);
                }
            }
            if (const std::string_view seconds = Word(rest); !seconds.empty()) {
                if (!Number(seconds, a) || a < 0.0f || !Trim(rest).empty()) {
                    return MakeError("--play: '{}' needs a duration in seconds", whole);
                }
                step.seconds = static_cast<f64>(a);
            }
        }
        script.m_steps.push_back(step);
    }
    return script;
}

PlayScript::Frame PlayScript::Next(f64 deltaSeconds) {
    if (Done()) {
        return {};
    }
    const Step& step = m_steps[m_step];
    Frame frame{step.input, step.menu, step.shot && m_elapsed == 0.0, step.chat && m_elapsed == 0.0, m_elapsed == 0.0 ? step.say : std::string{}};
    if (m_elapsed > 0.0) { // turning and pressing happen once
        frame.menu = {};
        frame.input.use = frame.input.newCar = false;
        frame.input.weapon = 0;
        frame.input.yaw = frame.input.pitch = 0.0f;
    }
    m_elapsed += deltaSeconds;
    if (m_elapsed >= step.seconds - 1e-6) {
        m_elapsed = 0.0;
        ++m_step;
    }
    return frame;
}

} // namespace nova
