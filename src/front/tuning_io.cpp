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

bool LoadTuningFiles(Tuning& tuning, const std::string& defaultPath, const std::string& userPath,
                     std::string* outErr) {
    if (!LoadOneTuningFile(defaultPath, tuning, outErr)) {
        return false;
    }
    if (!LoadOneTuningFile(userPath, tuning, outErr)) {
        return false;
    }
    return true;
}

bool SaveTuningFile(const Tuning& tuning, const std::string& path, std::string* outErr) {
    try {
        const std::filesystem::path p(path);
        if (p.has_parent_path()) {
            std::error_code ec;
            std::filesystem::create_directories(p.parent_path(), ec);
        }

        Json j;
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
