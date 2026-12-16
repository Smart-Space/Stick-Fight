#include <raylib.h>

#include "front/input.h"

namespace sf::front {

InputCmd SampleInput() {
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
    if (IsKeyDown(KEY_E)) {
        cmd.buttons |= BTN_DASH;
    }
    if (IsKeyDown(KEY_SPACE)) {
        cmd.buttons |= BTN_ULT;
    }
    if (IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_L)) {
        cmd.buttons |= BTN_DODGE;
    }

    return cmd;
}

} // namespace sf::front
