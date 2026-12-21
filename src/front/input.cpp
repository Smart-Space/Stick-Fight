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

#include <cmath>

#include "front/input.h"

namespace sf::front {

namespace {

InputCmd gHeld{};
InputCmd gLatched{};
InputBindings gBindings{};
AimInput gAim{};
float gMouseAimDx = 0.0f;
float gMouseAimDy = 0.0f;

struct InputSnapshot {
    InputCmd cmd{};
    AimInput aim{};
};

bool IsBindingDown(int binding) {
    if (binding < 0) {
        const int button = MouseButtonFromBinding(binding);
        return button >= 0 && button <= MOUSE_BUTTON_BACK && IsMouseButtonDown(button);
    }
    return binding > 0 && IsKeyDown(binding);
}

#if defined(_WIN32)
bool gImeSuppressed = false;
bool gImeWasOpen = false;
bool gImeContextWarningShown = false;
bool gImeDisableWarningShown = false;
bool gImeRestoreWarningShown = false;
#endif

InputSnapshot ReadInput() {
    InputSnapshot snapshot{};
    InputCmd& cmd = snapshot.cmd;

    const bool left = IsKeyDown(KEY_A) || IsKeyDown(KEY_LEFT);
    const bool right = IsKeyDown(KEY_D) || IsKeyDown(KEY_RIGHT);
    const bool up = IsKeyDown(KEY_W) || IsKeyDown(KEY_UP);
    const bool down = IsKeyDown(KEY_S) || IsKeyDown(KEY_DOWN);

    if (gBindings.mouseAim) {
        // 鼠标代替 WASD：按角色到鼠标的 8 向方向同时决定指向与行动
        // （左右移动 / S 的下坠收腿；跳跃仍由独立按键触发）。
        constexpr float kDeadzone = 6.0f;
        const float len2 = gMouseAimDx * gMouseAimDx + gMouseAimDy * gMouseAimDy;
        if (len2 > kDeadzone * kDeadzone) {
            const float rawAngle = std::atan2(gMouseAimDy, gMouseAimDx);
            int oct = static_cast<int>(std::lround(rawAngle / (kPi * 0.25f)));
            oct = ((oct % 8) + 8) % 8;
            static constexpr int kDirX[8] = {1, 1, 0, -1, -1, -1, 0, 1};
            static constexpr int kDirY[8] = {0, 1, 1, 1, 0, -1, -1, -1};
            const int dirX = kDirX[oct];
            const int dirY = kDirY[oct];
            snapshot.aim.active = 1;
            snapshot.aim.angle = static_cast<float>(oct) * (kPi * 0.25f);
            if (dirX < 0) {
                cmd.buttons |= BTN_LEFT;
            } else if (dirX > 0) {
                cmd.buttons |= BTN_RIGHT;
            }
            if (dirY < 0) {
                cmd.buttons |= BTN_DOWN;
            }
        }
    } else {
        if (left) {
            cmd.buttons |= BTN_LEFT;
        }
        if (right) {
            cmd.buttons |= BTN_RIGHT;
        }
        if (down) {
            cmd.buttons |= BTN_DOWN;
        }
        // 键盘八向指向通过独立 AimInput 传入，这样跳跃键可与 W 分离。
        const int aimX = (right ? 1 : 0) - (left ? 1 : 0);
        const int aimY = (up ? 1 : 0) - (down ? 1 : 0);
        if (aimX != 0 || aimY != 0) {
            snapshot.aim.active = 1;
            snapshot.aim.angle =
                std::atan2(static_cast<float>(aimY), static_cast<float>(aimX));
        }
    }
    // 本地玩家输入始终由 AimInput 决定指向，避免独立跳跃键写入的 BTN_UP 被模拟层
    // 当成“向上瞄准”（Bot / Debug 直开路径不传 AimInput，仍按按钮位八向指向）。
    snapshot.aim.ignoreButtons = 1;

    bool jumpDown = IsBindingDown(gBindings.jump);
    // 保留旧默认键位下“上方向键也可蓄力跳跃”的习惯；改键后上方向键只负责瞄准。
    if (!gBindings.mouseAim && gBindings.jump == KEY_W && IsKeyDown(KEY_UP)) {
        jumpDown = true;
    }
    if (jumpDown) {
        cmd.buttons |= BTN_UP;
    }
    if (IsBindingDown(gBindings.skill)) {
        cmd.buttons |= BTN_DASH;
    }
    if (IsBindingDown(gBindings.ult)) {
        cmd.buttons |= BTN_ULT;
    }

    return snapshot;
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

void SetInputBindings(const InputBindings& bindings) {
    gBindings = bindings;
}

void SetMouseAimDirection(float dx, float dy) {
    gMouseAimDx = dx;
    gMouseAimDy = dy;
}

InputCmd SampleInput() {
    return ReadInput().cmd;
}

void PollInput() {
    const InputSnapshot snapshot = ReadInput();
    gHeld = snapshot.cmd;
    gLatched.buttons = static_cast<uint8_t>(gLatched.buttons | gHeld.buttons);
    gAim = snapshot.aim;
}

InputCmd ConsumeInput() {
    InputCmd cmd{};
    cmd.buttons = static_cast<uint8_t>(gLatched.buttons | gHeld.buttons);
    gLatched.buttons = 0;
    return cmd;
}

AimInput ConsumeAimInput() {
    return gAim;
}

void ResetInputState() {
    gHeld = InputCmd{};
    gLatched = InputCmd{};
    gAim = AimInput{};
}

} // namespace sf::front
