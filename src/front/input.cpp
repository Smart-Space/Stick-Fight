#include <raylib.h>

#if defined(_WIN32)
// Keep Windows headers out of the front-end unity build to avoid raylib name collisions.
using SfImeContext = void*;
using SfImeBool = int;

extern "C" {
__declspec(dllimport) SfImeContext __stdcall ImmGetContext(void* window);
__declspec(dllimport) SfImeBool __stdcall ImmReleaseContext(void* window, SfImeContext context);
__declspec(dllimport) SfImeBool __stdcall ImmGetOpenStatus(SfImeContext context);
__declspec(dllimport) SfImeBool __stdcall ImmSetOpenStatus(SfImeContext context, SfImeBool open);
}
#endif

#include "front/input.h"

namespace sf::front {

namespace {

InputCmd gHeld{};
InputCmd gLatched{};

#if defined(_WIN32)
bool gImeSuppressed = false;
bool gImeWasOpen = false;
bool gImeContextWarningShown = false;
bool gImeDisableWarningShown = false;
bool gImeRestoreWarningShown = false;
#endif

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

void SetImeSuppressed(bool suppressed) {
#if defined(_WIN32)
    if (!suppressed && !gImeSuppressed) {
        return;
    }

    void* window = GetWindowHandle();
    if (window == nullptr) {
        return;
    }

    SfImeContext context = ImmGetContext(window);
    if (context == nullptr) {
        if (!gImeContextWarningShown) {
            TraceLog(LOG_WARNING, "StickFight: unable to access the window IME context");
            gImeContextWarningShown = true;
        }
        return;
    }

    if (suppressed) {
        if (!gImeSuppressed) {
            gImeWasOpen = ImmGetOpenStatus(context) != 0;
            gImeSuppressed = true;
        }
        if (ImmGetOpenStatus(context) != 0) {
            if (ImmSetOpenStatus(context, 0) == 0) {
                if (!gImeDisableWarningShown) {
                    TraceLog(LOG_WARNING, "StickFight: failed to disable the IME for gameplay");
                    gImeDisableWarningShown = true;
                }
            } else {
                gImeDisableWarningShown = false;
            }
        } else {
            gImeDisableWarningShown = false;
        }
    } else {
        const SfImeBool desiredOpen = gImeWasOpen ? 1 : 0;
        if (ImmGetOpenStatus(context) != desiredOpen &&
            ImmSetOpenStatus(context, desiredOpen) == 0) {
            if (!gImeRestoreWarningShown) {
                TraceLog(LOG_WARNING, "StickFight: failed to restore the previous IME state");
                gImeRestoreWarningShown = true;
            }
        } else {
            gImeSuppressed = false;
            gImeRestoreWarningShown = false;
        }
    }
    ImmReleaseContext(window, context);
#else
    (void)suppressed;
#endif
}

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
