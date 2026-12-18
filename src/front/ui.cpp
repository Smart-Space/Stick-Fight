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

void DrawUi(World& world, Tuning& liveTune, WeaponDB& weapons, const AbilityDB& abilities,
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
    ImGui::TextUnformatted("Map switching (Debug)");
    if (!state.maps.empty()) {
        const int mapCount = static_cast<int>(state.maps.size());
        int mapIndex = state.selectedMap;
        if (mapIndex < 0) {
            mapIndex = 0;
        } else if (mapIndex >= mapCount) {
            mapIndex = mapCount - 1;
        }
        if (ImGui::BeginCombo("Map", state.maps[static_cast<size_t>(mapIndex)].name.c_str())) {
            for (int i = 0; i < mapCount; ++i) {
                const bool isSelected = (i == mapIndex);
                if (ImGui::Selectable(state.maps[static_cast<size_t>(i)].name.c_str(), isSelected)) {
                    state.selectedMap = i;
                }
                if (isSelected) {
                    ImGui::SetItemDefaultFocus();
                }
            }
            ImGui::EndCombo();
        }
        if (ImGui::Button("Load map")) {
            actions.loadMap = true;
            actions.mapPath = state.maps[static_cast<size_t>(mapIndex)].path;
        }
        ImGui::SameLine();
        ImGui::TextDisabled("respawns actors on the selected map");
        ImGui::Text("Current: %s", state.currentMapName.empty() ? "-" : state.currentMapName.c_str());
    } else {
        ImGui::TextDisabled("No maps found in assets/maps");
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

    ImGui::Separator();
    ImGui::TextUnformatted("Arm pendulum (D5)");
    ImGui::DragFloat("Arm aim stiffness", &liveTune.armAimStiffness, 1000.0f, 0.0f, 600000.0f, "%.0f");
    ImGui::DragFloat("Arm aim tremor (rad)", &liveTune.armAimTremor, 0.005f, 0.0f, 0.5f, "%.3f");
    ImGui::DragFloat("Arm aim tremor Hz", &liveTune.armAimTremorHz, 0.5f, 1.0f, 20.0f, "%.1f");
    ImGui::DragFloat("Arm aim damping", &liveTune.armDamping, 100.0f, 0.0f, 60000.0f, "%.0f");
    ImGui::DragFloat("Arm idle damping", &liveTune.armIdleDamping, 10.0f, 0.0f, 5000.0f, "%.0f");
    ImGui::DragFloat("Arm mass", &liveTune.armMass, 0.05f, 0.05f, 5.0f, "%.2f");
    ImGui::DragFloat("Arm rest stiffness", &liveTune.armRestStiffness, 100.0f, 0.0f, 200000.0f, "%.0f");
    ImGui::SliderFloat("One-hand aim reach", &liveTune.armAimReach, 0.50f, 0.999f, "%.3f");
    ImGui::SliderFloat("Off-hand forearm bend", &liveTune.armOffhandBend, 0.0f, 2.2f, "%.2f");
    ImGui::SliderFloat("Two-hand reach", &liveTune.twoHandReach, 0.20f, 0.90f, "%.2f");
    ImGui::SliderFloat("Two-hand span", &liveTune.twoHandSpan, 0.05f, 0.60f, "%.2f");
    ImGui::SliderFloat("Limb restitution", &liveTune.limbRestitution, 0.0f, 1.0f, "%.2f");

    ImGui::Separator();
    ImGui::TextUnformatted("Weapon secondary pendulum (D5)");
    if (!weapons.weapons.empty()) {
        const int count = static_cast<int>(weapons.weapons.size());
        if (state.selectedWeapon < 0) {
            state.selectedWeapon = 0;
        } else if (state.selectedWeapon >= count) {
            state.selectedWeapon = count - 1;
        }
        const WeaponDef& selected = weapons.weapons[static_cast<size_t>(state.selectedWeapon)];
        if (ImGui::BeginCombo("Preview weapon", selected.id.c_str())) {
            for (int i = 0; i < count; ++i) {
                const WeaponDef& w = weapons.weapons[static_cast<size_t>(i)];
                const bool isSelected = (i == state.selectedWeapon);
                if (ImGui::Selectable(w.id.c_str(), isSelected)) {
                    state.selectedWeapon = i;
                }
                if (isSelected) {
                    ImGui::SetItemDefaultFocus();
                }
            }
            ImGui::EndCombo();
        }
        WeaponDef& editable = weapons.weapons[static_cast<size_t>(state.selectedWeapon)];
        WeaponTuning& wt = editable.pendulum;
        ImGui::DragFloat("Weapon length", &wt.length, 0.2f, 8.0f, 120.0f, "%.1f");
        ImGui::SliderFloat("Weapon weight", &wt.weight, 0.2f, 4.0f, "%.2f");
        ImGui::SliderFloat("Weapon force", &wt.force, 0.0f, 5.0f, "%.2f");
        ImGui::DragFloat("Weapon follow stiffness", &wt.followStiffness, 2000.0f, 0.0f, 1500000.0f, "%.0f");
        ImGui::DragFloat("Weapon follow damping", &wt.followDamping, 100.0f, 0.0f, 150000.0f, "%.0f");
        ImGui::SliderFloat("Weapon aim follow x", &wt.aimFollowMul, 1.0f, 10.0f, "%.2f");
        ImGui::SliderFloat("Weapon gravity x", &wt.gravityScale, 0.0f, 3.0f, "%.2f");
        ImGui::SliderFloat("Weapon accel coupling", &wt.accelCoupling, 0.0f, 3.0f, "%.2f");
        ImGui::SliderFloat("Weapon collision radius", &wt.collisionRadius, 0.0f, 16.0f, "%.1f");
        ImGui::SliderFloat("Weapon restitution", &wt.restitution, 0.0f, 1.0f, "%.2f");
    } else {
        ImGui::TextDisabled("No weapons loaded");
    }

    ImGui::Separator();
    ImGui::TextUnformatted("Torso physics (D5)");
    ImGui::SliderFloat("Torso mass ratio", &liveTune.torsoMassRatio, 0.05f, 0.8f, "%.2f");
    ImGui::DragFloat("Torso lean stiffness", &liveTune.torsoLeanStiffness, 5.0f, 0.0f, 2000.0f, "%.0f");
    ImGui::DragFloat("Torso lean damping", &liveTune.torsoLeanDamping, 1.0f, 0.0f, 500.0f, "%.0f");
    ImGui::SliderFloat("Torso collision gain", &liveTune.torsoCollisionGain, 0.0f, 0.95f, "%.2f");

    ImGui::Separator();
    ImGui::TextUnformatted("Balance / tumble (D6)");
    ImGui::DragFloat("Balance margin (px)", &liveTune.bodyBalanceMargin, 0.1f, 0.0f, 12.0f, "%.1f");
    ImGui::DragFloat("Tipping strength", &liveTune.bodyTippingStrength, 0.05f, 0.0f, 5.0f, "%.2f");
    ImGui::DragFloat("Recover stiffness", &liveTune.bodyRecoverStiffness, 5.0f, 0.0f, 600.0f, "%.0f");
    ImGui::DragFloat("Recover damping", &liveTune.bodyRecoverDamping, 0.5f, 0.0f, 80.0f, "%.1f");
    ImGui::DragFloat("Air tumble damping", &liveTune.bodyAirDamping, 0.05f, 0.0f, 5.0f, "%.2f");
    ImGui::SliderFloat("Collision spin", &liveTune.bodyCollisionSpin, 0.0f, 2.0f, "%.2f");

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
        Actor& a = world.actors[0];
        bool twoHand = (a.weaponGrip == WEAPON_GRIP_TWO_HAND);
        if (ImGui::Checkbox("Two-handed weapon (preview)", &twoHand)) {
            a.weaponGrip = twoHand ? WEAPON_GRIP_TWO_HAND : WEAPON_GRIP_ONE_HAND;
        }
        bool rightHand = (a.weaponHand != 0);
        if (ImGui::Checkbox("Weapon in right hand", &rightHand)) {
            a.weaponHand = rightHand ? 1 : 0;
        }
        ImGui::Text("pos   %.1f, %.1f", a.pos.x, a.pos.y);
        ImGui::Text("vel   %.1f, %.1f", a.vel.x, a.vel.y);
        ImGui::Text("ground %d  facing %d  charge %d/%d", static_cast<int>(a.onGround),
                    static_cast<int>(a.facing), a.jumpCharge, JUMP_CHARGE_TICKS);
        ImGui::Text("coyote %d  jumpBuf %d  dashCd %d  skillCd %d  ultCd %d", a.coyoteTicks,
                    a.jumpBufferTicks, a.dashCooldown, a.skillCooldown, a.ultimateCooldown);
        ImGui::Text("buttons 0x%02X", static_cast<unsigned>(a.prevButtons));
        ImGui::Text("hip   %.1f, %.1f  vel %.1f, %.1f", a.pose.hip.x, a.pose.hip.y, a.pose.hipVel.x,
                    a.pose.hipVel.y);
        ImGui::Text("feet  L(%.1f, %.1f)  R(%.1f, %.1f)  lean %.2f", a.pose.footL.x, a.pose.footL.y,
                    a.pose.footR.x, a.pose.footR.y, a.pose.torsoLean);
        ImGui::Text("arm   upper %.2f/%.2f  fore %.2f/%.2f  hold %.2f  tremor %.3f",
                    a.pose.armUpperAngle[0], a.pose.armUpperAngle[1], a.pose.armForeAngle[0],
                    a.pose.armForeAngle[1], a.pose.armHold, a.pose.aimTremor);
        ImGui::Text("weapon grip (%.1f, %.1f)  angle %.2f  vel %.2f", a.weaponPose.grip.x,
                    a.weaponPose.grip.y, a.weaponPose.angle, a.weaponPose.angularVel);
        ImGui::Text("torso lean %.2f rad  vel %.2f", a.pose.torsoLean, a.pose.torsoLeanVel);
        ImGui::Text("body angle %.2f rad  vel %.2f  tipping %d dir %d", a.pose.bodyAngle, a.pose.bodyAngVel,
                    static_cast<int>(a.pose.bodyTipping), static_cast<int>(a.pose.bodyTipDir));
        ImGui::Text("hp %d/%d  dead %d  lastHurt %d  deathTick %d  weaponDmg %d", a.hp, a.maxHp,
                    static_cast<int>(a.dead), a.lastHurtTick, a.deathTick, a.weaponDmg);
        ImGui::Text("ragdoll active %d  grounded %d  constraints %d", static_cast<int>(a.ragdoll.active),
                    static_cast<int>(a.ragdoll.grounded), a.ragdoll.constraintCount);
        ImGui::Text("weapon contact 0x%02X  hitMask 0x%02X  freezeTicks %d",
                    static_cast<unsigned>(a.weaponContactMask), static_cast<unsigned>(a.weaponHitMask),
                    world.freezeTicks);
        ImGui::Text("hitSerial %u", static_cast<unsigned>(world.hitSerial));
    }

    if (ImGui::CollapsingHeader("Content DB (JSON)")) {
        ImGui::Text("weapons: %zu", weapons.weapons.size());
        for (const WeaponDef& w : weapons.weapons) {
            ImGui::BulletText("%s  [%s]  dmg %d  knock %.0f  windup/active/rec %d/%d/%d", w.id.c_str(),
                              WeaponClassName(w.cls), w.dmg, w.knock, w.windup, w.active, w.recovery);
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

void DrawUi(World&, Tuning&, WeaponDB&, const AbilityDB&, UiState&, UiActions&, float) {}

} // namespace sf::front

#endif
