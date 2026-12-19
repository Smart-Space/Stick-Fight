#include <raylib.h>

#include "front/input.h"

namespace sf::front {

namespace {

InputCmd gHeld{};
InputCmd gLatched{};

InputCmd ReadKeyboard() {
    InputCmd cmd{};

    if (IsKeyDown(KEY_A) || IsKeyDown(KEY_LEFT)) {
        cmd.buttons |= BTN_LEFT;
    }
    if (IsKeyDown(KEY_D) || IsKeyDown(KEY_RIGHT)) {
        cmd.buttons |= BTN_RIGHT;
    }
    if (IsKeyDown(KEY_W) || IsKeyDown(KEY_UP)) {
        cmd.buttons |= BTN_UP;
    }
    if (IsKeyDown(KEY_S) || IsKeyDown(KEY_DOWN)) {
        cmd.buttons |= BTN_DOWN;
    }
    if (IsKeyDown(KEY_M)) {
        cmd.buttons |= BTN_DASH;
    }
    if (IsKeyDown(KEY_SPACE)) {
        cmd.buttons |= BTN_ULT;
    }

    return cmd;
}

} // namespace

InputCmd SampleInput() {
    return ReadKeyboard();
}

void PollInput() {
    gHeld = ReadKeyboard();
    gLatched.buttons = static_cast<uint8_t>(gLatched.buttons | gHeld.buttons);
}

InputCmd ConsumeInput() {
    InputCmd cmd{};
    cmd.buttons = static_cast<uint8_t>(gLatched.buttons | gHeld.buttons);
    gLatched.buttons = 0;
    return cmd;
}

void ResetInputState() {
    gHeld = InputCmd{};
    gLatched = InputCmd{};
}

} // namespace sf::front
