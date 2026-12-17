#include "front/ui.h"

#if defined(SF_DEBUG_UI) && SF_DEBUG_UI

#include <cmath>

#include <imgui.h>

#include "sim/math.h"
#include "sim/types.h"

namespace sf::front {

namespace {

const char* WeaponClassName(WeaponClass cls) {
    switch (cls) {
    case WeaponClass::MeleeSwing:
        return "swing";
    case WeaponClass::Projectile:
        return "projectile";
    case WeaponClass::Hitscan:
        return "hitscan";
    }
    return "?";
}

} // namespace

void DrawUi(const World& world, Tuning& liveTune, const WeaponDB& weapons, const AbilityDB& abilities,
            UiState& state, UiActions& actions, float uiScale) {
    if (!state.showDebug) {
        return;
    }

    const float s = (uiScale > 0.1f) ? uiScale : 1.0f;
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    const float panelW = 460.0f * s;
    const float panelH = (display.y > 240.0f * s) ? (display.y - 180.0f * s) : (300.0f * s);

    // Keep the panel inside the window when the window is resized or the
    // host DPI changes; otherwise remember the user's placement.
    static ImVec2 lastDisplay(-1.0f, -1.0f);
    static float lastScale = -1.0f;
    const bool layoutChanged = std::fabs(lastDisplay.x - display.x) > 0.5f ||
                               std::fabs(lastDisplay.y - display.y) > 0.5f ||
                               std::fabs(lastScale - s) > 0.001f;
    if (layoutChanged) {
        ImGui::SetNextWindowPos(ImVec2(display.x - panelW - 18.0f * s, 140.0f * s), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(panelW, panelH), ImGuiCond_Always);
        lastDisplay = display;
        lastScale = s;
    } else {
        ImGui::SetNextWindowSize(ImVec2(panelW, panelH), ImGuiCond_FirstUseEver);
    }

    if (!ImGui::Begin("StickFight Debug", &state.showDebug)) {
        ImGui::End();
        return;
    }

    ImGui::Text("FPS %d | tick %d | alpha %.2f", state.fps, state.tick, state.alpha);
    if (ImGui::Button("Reset")) {
        actions.reset = true;
    }

    ImGui::Separator();

    // --- Live tuning panel (foundation for D5 drag sliders) ---
    ImGui::TextUnformatted("Tuning (live, applied every tick)");
    ImGui::PushItemWidth(240.0f * s);

    ImGui::DragFloat("Move speed", &liveTune.moveSpeed, 2.0f, 40.0f, 900.0f, "%.0f");
    ImGui::DragFloat("Ground accel", &liveTune.groundAccel, 20.0f, 100.0f, 12000.0f, "%.0f");
    ImGui::DragFloat("Air accel", &liveTune.airAccel, 20.0f, 100.0f, 12000.0f, "%.0f");
    ImGui::DragFloat("Ground friction", &liveTune.groundFriction, 20.0f, 100.0f, 12000.0f, "%.0f");
    ImGui::DragFloat("Gravity", &liveTune.gravity, 10.0f, 100.0f, 5000.0f, "%.0f");
    ImGui::DragFloat("Jump velocity", &liveTune.jumpVel, 5.0f, 100.0f, 1500.0f, "%.0f");
    ImGui::SliderFloat("Jump hold gravity x", &liveTune.jumpHoldGravityMul, 0.1f, 1.0f, "%.2f");
    ImGui::DragFloat("Max fall speed", &liveTune.maxFallSpeed, 10.0f, 100.0f, 3000.0f, "%.0f");
    ImGui::SliderInt("Coyote ticks", &liveTune.coyoteTicks, 0, 12);
    ImGui::SliderInt("Jump buffer ticks", &liveTune.jumpBufferTicks, 0, 16);

    ImGui::Separator();
    ImGui::TextUnformatted("Stickman pose (D3)");
    ImGui::DragFloat("Leg length", &liveTune.legLen, 0.2f, 10.0f, 60.0f, "%.1f");
    ImGui::SliderFloat("Hip height ratio", &liveTune.hipHeightRatio, 0.3f, 0.95f, "%.2f");
    ImGui::DragFloat("Hip spring k", &liveTune.hipSpringK, 10.0f, 0.0f, 4000.0f, "%.0f");
    ImGui::DragFloat("Hip spring damping", &liveTune.hipSpringDamping, 1.0f, 0.0f, 200.0f, "%.0f");
    ImGui::DragFloat("Land squash impulse", &liveTune.landSquashImpulse, 0.01f, 0.0f, 1.5f, "%.2f");
    ImGui::DragFloat("Torso length", &liveTune.torsoLen, 0.2f, 6.0f, 40.0f, "%.1f");
    ImGui::DragFloat("Torso lean gain", &liveTune.torsoLeanGain, 0.00002f, 0.0f, 0.004f, "%.5f");
    ImGui::SliderFloat("Max torso lean", &liveTune.maxTorsoLean, 0.0f, 1.0f, "%.2f");
    ImGui::DragFloat("Foot spread", &liveTune.footSpread, 0.1f, 0.0f, 24.0f, "%.1f");
    ImGui::DragFloat("Arm length", &liveTune.armLen, 0.2f, 6.0f, 40.0f, "%.1f");
    ImGui::DragFloat("Head radius", &liveTune.headRadius, 0.1f, 2.0f, 12.0f, "%.1f");

    ImGui::Separator();
    ImGui::TextUnformatted("Procedural walk / air legs (D4)");
    ImGui::DragFloat("Walk step threshold", &liveTune.walkStepThreshold, 0.2f, 1.0f, 40.0f, "%.1f");
    ImGui::DragFloat("Idle step threshold", &liveTune.idleStepThreshold, 0.1f, 0.2f, 10.0f, "%.1f");
    ImGui::SliderInt("Step duration ticks", &liveTune.stepDurationTicks, 2, 30);
    ImGui::DragFloat("Step lift", &liveTune.stepLift, 0.2f, 0.0f, 30.0f, "%.1f");
    ImGui::SliderFloat("Walk hip height ratio", &liveTune.walkHipHeightRatio, 0.3f, 0.95f, "%.2f");
    ImGui::DragFloat("Air foot spring k", &liveTune.airFootSpringK, 5.0f, 0.0f, 1500.0f, "%.0f");
    ImGui::DragFloat("Air foot damping", &liveTune.airFootSpringDamping, 0.5f, 0.0f, 120.0f, "%.0f");

    ImGui::PopItemWidth();
    if (ImGui::Button("Save tuning")) {
        actions.saveTuning = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("Reload tuning")) {
        actions.reloadTuning = true;
    }

    ImGui::Separator();

    if (ImGui::CollapsingHeader("Actor 0 state", ImGuiTreeNodeFlags_DefaultOpen)) {
        const Actor& a = world.actors[0];
        ImGui::Text("pos   %.1f, %.1f", a.pos.x, a.pos.y);
        ImGui::Text("vel   %.1f, %.1f", a.vel.x, a.vel.y);
        ImGui::Text("ground %d  facing %d  charge %d/%d", static_cast<int>(a.onGround),
                    static_cast<int>(a.facing), a.jumpCharge, JUMP_CHARGE_TICKS);
        ImGui::Text("coyote %d  jumpBuf %d  dashCd %d", a.coyoteTicks, a.jumpBufferTicks, a.dashCooldown);
        ImGui::Text("buttons 0x%02X", static_cast<unsigned>(a.prevButtons));
        ImGui::Text("hip   %.1f, %.1f  vel %.1f, %.1f", a.pose.hip.x, a.pose.hip.y, a.pose.hipVel.x,
                    a.pose.hipVel.y);
        ImGui::Text("feet  L(%.1f, %.1f)  R(%.1f, %.1f)  lean %.2f", a.pose.footL.x, a.pose.footL.y,
                    a.pose.footR.x, a.pose.footR.y, a.pose.torsoLean);
        ImGui::Text("freezeTicks %d", world.freezeTicks);
    }

    if (ImGui::CollapsingHeader("Content DB (JSON)")) {
        ImGui::Text("weapons: %zu", weapons.weapons.size());
        for (const WeaponDef& w : weapons.weapons) {
            ImGui::BulletText("%s  [%s]  dmg %d  windup/active/rec %d/%d/%d", w.id.c_str(), WeaponClassName(w.cls),
                              w.dmg, w.windup, w.active, w.recovery);
        }
        ImGui::Text("abilities: %zu", abilities.abilities.size());
        for (const AbilityDef& ab : abilities.abilities) {
            ImGui::BulletText("%s  [%s]  cost %d  cooldown %d", ab.id.c_str(), ab.slot.c_str(), ab.cost, ab.cooldown);
        }
    }

    if (!state.statusMessage.empty()) {
        ImGui::Separator();
        ImGui::TextWrapped("%s", state.statusMessage.c_str());
    }

    ImGui::End();
}

} // namespace sf::front

#else

namespace sf::front {

void DrawUi(const World&, Tuning&, const WeaponDB&, const AbilityDB&, UiState&, UiActions&, float) {}

} // namespace sf::front

#endif
