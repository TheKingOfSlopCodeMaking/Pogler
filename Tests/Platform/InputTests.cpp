#include <catch2/catch_test_macros.hpp>

#include "Platform/Input.h"

using nova::Input;
using nova::Key;
using nova::MouseButton;

TEST_CASE("Key press and release produce one-frame edges", "[platform][input]") {
    Input input;

    input.BeginFrame();
    input.SetKeyState(Key::W, true);
    CHECK(input.IsKeyDown(Key::W));
    CHECK(input.WasKeyPressed(Key::W));
    CHECK_FALSE(input.WasKeyReleased(Key::W));

    input.BeginFrame(); // still held next frame: no new edge
    CHECK(input.IsKeyDown(Key::W));
    CHECK_FALSE(input.WasKeyPressed(Key::W));

    input.SetKeyState(Key::W, true); // repeated "down" must not re-trigger
    CHECK_FALSE(input.WasKeyPressed(Key::W));

    input.BeginFrame();
    input.SetKeyState(Key::W, false);
    CHECK_FALSE(input.IsKeyDown(Key::W));
    CHECK(input.WasKeyReleased(Key::W));
}

TEST_CASE("Mouse deltas accumulate within a frame and reset", "[platform][input]") {
    Input input;
    input.BeginFrame();
    input.AddMouseDelta(3.0f, -2.0f);
    input.AddMouseDelta(1.5f, 4.0f);
    input.AddWheelDelta(1.0f);
    CHECK(input.MouseDeltaX() == 4.5f);
    CHECK(input.MouseDeltaY() == 2.0f);
    CHECK(input.WheelDelta() == 1.0f);

    input.BeginFrame();
    CHECK(input.MouseDeltaX() == 0.0f);
    CHECK(input.MouseDeltaY() == 0.0f);
    CHECK(input.WheelDelta() == 0.0f);
}

TEST_CASE("ResetAll releases held keys and buttons", "[platform][input]") {
    Input input;
    input.BeginFrame();
    input.SetKeyState(Key::LeftShift, true);
    input.SetMouseButtonState(MouseButton::Right, true);

    input.BeginFrame();
    input.ResetAll();
    CHECK_FALSE(input.IsKeyDown(Key::LeftShift));
    CHECK(input.WasKeyReleased(Key::LeftShift));
    CHECK_FALSE(input.IsMouseDown(MouseButton::Right));
    CHECK(input.WasMouseReleased(MouseButton::Right));
}

TEST_CASE("Unknown keys are ignored", "[platform][input]") {
    Input input;
    input.BeginFrame();
    input.SetKeyState(Key::Unknown, true);
    CHECK_FALSE(input.IsKeyDown(Key::Unknown));
    CHECK_FALSE(input.WasKeyPressed(Key::Unknown));
}

TEST_CASE("Scancodes map to engine keys", "[platform][input]") {
    // Values are USB HID usage IDs, which SDL scancodes follow.
    CHECK(Input::TranslateScancode(4) == Key::A);
    CHECK(Input::TranslateScancode(29) == Key::Z);
    CHECK(Input::TranslateScancode(30) == Key::Num1);
    CHECK(Input::TranslateScancode(39) == Key::Num0);
    CHECK(Input::TranslateScancode(41) == Key::Escape);
    CHECK(Input::TranslateScancode(44) == Key::Space);
    CHECK(Input::TranslateScancode(58) == Key::F1);
    CHECK(Input::TranslateScancode(69) == Key::F12);
    CHECK(Input::TranslateScancode(225) == Key::LeftShift);
    CHECK(Input::TranslateScancode(0) == Key::Unknown);
}
