#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <system_error>

#include <nlohmann/json.hpp>

#include "front/tuning_io.h"

namespace sf::front {

namespace {

using Json = nlohmann::json;

bool ApplyTuningJson(const Json& j, Tuning& t) {
    if (!j.is_object()) {
        return false;
    }
    t.worldSpeed = j.value("worldSpeed", t.worldSpeed);
    t.moveSpeed = j.value("moveSpeed", t.moveSpeed);
    t.groundAccel = j.value("groundAccel", t.groundAccel);
    t.airAccel = j.value("airAccel", t.airAccel);
    t.groundFriction = j.value("groundFriction", t.groundFriction);
    t.gravity = j.value("gravity", t.gravity);
    t.jumpVel = j.value("jumpVel", t.jumpVel);
    t.jumpHoldGravityMul = j.value("jumpHoldGravityMul", t.jumpHoldGravityMul);
    t.maxFallSpeed = j.value("maxFallSpeed", t.maxFallSpeed);
    t.coyoteTicks = j.value("coyoteTicks", t.coyoteTicks);
    t.jumpBufferTicks = j.value("jumpBufferTicks", t.jumpBufferTicks);
    t.legLen = j.value("legLen", t.legLen);
    t.hipHeightRatio = j.value("hipHeightRatio", t.hipHeightRatio);
    t.hipSpringK = j.value("hipSpringK", t.hipSpringK);
    t.hipSpringDamping = j.value("hipSpringDamping", t.hipSpringDamping);
    t.landSquashImpulse = j.value("landSquashImpulse", t.landSquashImpulse);
    t.torsoLen = j.value("torsoLen", t.torsoLen);
    t.torsoLeanGain = j.value("torsoLeanGain", t.torsoLeanGain);
    t.maxTorsoLean = j.value("maxTorsoLean", t.maxTorsoLean);
    t.footSpread = j.value("footSpread", t.footSpread);
    t.armLen = j.value("armLen", t.armLen);
    t.headRadius = j.value("headRadius", t.headRadius);
    t.walkStepThreshold = j.value("walkStepThreshold", t.walkStepThreshold);
    t.idleStepThreshold = j.value("idleStepThreshold", t.idleStepThreshold);
    t.stepDurationTicks = j.value("stepDurationTicks", t.stepDurationTicks);
    t.stepLift = j.value("stepLift", t.stepLift);
    t.walkHipHeightRatio = j.value("walkHipHeightRatio", t.walkHipHeightRatio);
    t.airFootSpringK = j.value("airFootSpringK", t.airFootSpringK);
    t.airFootSpringDamping = j.value("airFootSpringDamping", t.airFootSpringDamping);
    t.armAimStiffness = j.value("armAimStiffness", t.armAimStiffness);
    t.armAimTremor = j.value("armAimTremor", t.armAimTremor);
    t.armAimTremorHz = j.value("armAimTremorHz", t.armAimTremorHz);
    t.armDamping = j.value("armDamping", t.armDamping);
    t.armIdleDamping = j.value("armIdleDamping", t.armIdleDamping);
    t.armMass = j.value("armMass", t.armMass);
    t.armRestStiffness = j.value("armRestStiffness", t.armRestStiffness);
    t.armAimReach = j.value("armAimReach", t.armAimReach);
    t.armOffhandBend = j.value("armOffhandBend", t.armOffhandBend);
    t.twoHandReach = j.value("twoHandReach", t.twoHandReach);
    t.twoHandSpan = j.value("twoHandSpan", t.twoHandSpan);
    t.limbRestitution = j.value("limbRestitution", t.limbRestitution);
    t.torsoMassRatio = j.value("torsoMassRatio", t.torsoMassRatio);
    t.torsoLeanStiffness = j.value("torsoLeanStiffness", t.torsoLeanStiffness);
    t.torsoLeanDamping = j.value("torsoLeanDamping", t.torsoLeanDamping);
    t.torsoCollisionGain = j.value("torsoCollisionGain", t.torsoCollisionGain);
    t.bodyBalanceMargin = j.value("bodyBalanceMargin", t.bodyBalanceMargin);
    t.bodyTippingStrength = j.value("bodyTippingStrength", t.bodyTippingStrength);
    t.bodyRecoverStiffness = j.value("bodyRecoverStiffness", t.bodyRecoverStiffness);
    t.bodyRecoverDamping = j.value("bodyRecoverDamping", t.bodyRecoverDamping);
    t.bodyAirDamping = j.value("bodyAirDamping", t.bodyAirDamping);
    t.bodyCollisionSpin = j.value("bodyCollisionSpin", t.bodyCollisionSpin);
    t.jumpRollDuration = j.value("jumpRollDuration", t.jumpRollDuration);
    t.slopeWalkMaxAngle = j.value("slopeWalkMaxAngle", t.slopeWalkMaxAngle);
    return true;
}

bool LoadOneTuningFile(const std::string& path, Tuning& tuning, std::string* outErr) {
    std::error_code ec;
    if (!std::filesystem::exists(path, ec) || ec) {
        return true; // optional
    }
    try {
        std::ifstream file(path);
        if (!file) {
            throw std::runtime_error("cannot open " + path);
        }
        Json j = Json::parse(file);
        if (!ApplyTuningJson(j, tuning)) {
            throw std::runtime_error("tuning json must be an object: " + path);
        }
        return true;
    } catch (const std::exception& e) {
        if (outErr != nullptr) {
            *outErr = e.what();
        }
        return false;
    }
}

} // namespace

bool LoadTuningFile(Tuning& tuning, const std::string& path, std::string* outErr) {
    return LoadOneTuningFile(path, tuning, outErr);
}

bool SaveTuningFile(const Tuning& tuning, const std::string& path, std::string* outErr) {
    try {
        const std::filesystem::path p(path);
        if (p.has_parent_path()) {
            std::error_code ec;
            std::filesystem::create_directories(p.parent_path(), ec);
        }

        Json j;
        j["worldSpeed"] = tuning.worldSpeed;
    j["moveSpeed"] = tuning.moveSpeed;
        j["groundAccel"] = tuning.groundAccel;
        j["airAccel"] = tuning.airAccel;
        j["groundFriction"] = tuning.groundFriction;
        j["gravity"] = tuning.gravity;
        j["jumpVel"] = tuning.jumpVel;
        j["jumpHoldGravityMul"] = tuning.jumpHoldGravityMul;
        j["maxFallSpeed"] = tuning.maxFallSpeed;
        j["coyoteTicks"] = tuning.coyoteTicks;
        j["jumpBufferTicks"] = tuning.jumpBufferTicks;
        j["legLen"] = tuning.legLen;
        j["hipHeightRatio"] = tuning.hipHeightRatio;
        j["hipSpringK"] = tuning.hipSpringK;
        j["hipSpringDamping"] = tuning.hipSpringDamping;
        j["landSquashImpulse"] = tuning.landSquashImpulse;
        j["torsoLen"] = tuning.torsoLen;
        j["torsoLeanGain"] = tuning.torsoLeanGain;
        j["maxTorsoLean"] = tuning.maxTorsoLean;
        j["footSpread"] = tuning.footSpread;
        j["armLen"] = tuning.armLen;
        j["headRadius"] = tuning.headRadius;
        j["walkStepThreshold"] = tuning.walkStepThreshold;
        j["idleStepThreshold"] = tuning.idleStepThreshold;
        j["stepDurationTicks"] = tuning.stepDurationTicks;
        j["stepLift"] = tuning.stepLift;
        j["walkHipHeightRatio"] = tuning.walkHipHeightRatio;
        j["airFootSpringK"] = tuning.airFootSpringK;
        j["airFootSpringDamping"] = tuning.airFootSpringDamping;
        j["armAimStiffness"] = tuning.armAimStiffness;
        j["armAimTremor"] = tuning.armAimTremor;
        j["armAimTremorHz"] = tuning.armAimTremorHz;
        j["armDamping"] = tuning.armDamping;
        j["armIdleDamping"] = tuning.armIdleDamping;
        j["armMass"] = tuning.armMass;
        j["armRestStiffness"] = tuning.armRestStiffness;
        j["armAimReach"] = tuning.armAimReach;
        j["armOffhandBend"] = tuning.armOffhandBend;
        j["twoHandReach"] = tuning.twoHandReach;
        j["twoHandSpan"] = tuning.twoHandSpan;
        j["limbRestitution"] = tuning.limbRestitution;
        j["torsoMassRatio"] = tuning.torsoMassRatio;
        j["torsoLeanStiffness"] = tuning.torsoLeanStiffness;
        j["torsoLeanDamping"] = tuning.torsoLeanDamping;
        j["torsoCollisionGain"] = tuning.torsoCollisionGain;
        j["bodyBalanceMargin"] = tuning.bodyBalanceMargin;
        j["bodyTippingStrength"] = tuning.bodyTippingStrength;
        j["bodyRecoverStiffness"] = tuning.bodyRecoverStiffness;
        j["bodyRecoverDamping"] = tuning.bodyRecoverDamping;
        j["bodyAirDamping"] = tuning.bodyAirDamping;
        j["bodyCollisionSpin"] = tuning.bodyCollisionSpin;
        j["jumpRollDuration"] = tuning.jumpRollDuration;
        j["slopeWalkMaxAngle"] = tuning.slopeWalkMaxAngle;

        std::ofstream file(path, std::ios::trunc);
        if (!file) {
            throw std::runtime_error("cannot write " + path);
        }
        file << j.dump(2) << '\n';
        if (!file.good()) {
            throw std::runtime_error("failed writing " + path);
        }
        return true;
    } catch (const std::exception& e) {
        if (outErr != nullptr) {
            *outErr = e.what();
        }
        return false;
    }
}

} // namespace sf::front
