#include <fstream>
#include <stdexcept>
#include <string>
#include <utility>

#include <nlohmann/json.hpp>

#include "sim/ability.h"

namespace sf {

namespace {

using JsonA = nlohmann::json;

} // namespace

const AbilityDef* AbilityDB::Find(std::string_view id) const {
    for (const AbilityDef& a : abilities) {
        if (std::string_view(a.id) == id) {
            return &a;
        }
    }
    return nullptr;
}

bool LoadAbilitiesJson(const char* path, AbilityDB& outDb, std::string* outErr) {
    try {
        std::ifstream file(path);
        if (!file) {
            throw std::runtime_error(std::string("cannot open ") + (path != nullptr ? path : "<null>"));
        }

        JsonA root = JsonA::parse(file);
        const auto& list = root.at("abilities");
        if (!list.is_array()) {
            throw std::runtime_error("'abilities' must be an array");
        }

        AbilityDB db;
        db.abilities.reserve(list.size());

        for (const auto& item : list) {
            AbilityDef def;
            def.id = item.at("id").get<std::string>();
            if (def.id.empty()) {
                throw std::runtime_error("ability with empty id");
            }
            def.name = item.value("name", def.id);
            def.slot = item.value("slot", std::string("E"));
            def.cost = item.value("cost", 0);
            def.cooldown = item.value("cooldown", 0);
            def.power = item.value("power", 0.0f);
            def.range = item.value("range", 0.0f);
            def.knock = item.value("knock", 0.0f);
            def.hitstop = item.value("hitstop", 0);

            if (item.contains("tags")) {
                def.tags = item.at("tags").get<std::vector<std::string>>();
            }
            if (item.contains("phases")) {
                for (const auto& phaseJson : item.at("phases")) {
                    AbilityPhase phase;
                    phase.tag = phaseJson.at("tag").get<std::string>();
                    phase.ticks = phaseJson.at("ticks").get<int>();
                    if (phase.ticks <= 0) {
                        throw std::runtime_error("ability phase ticks must be positive: " + def.id);
                    }
                    def.phases.push_back(std::move(phase));
                }
            }

            if (def.slot != "E" && def.slot != "Space") {
                throw std::runtime_error("unknown ability slot '" + def.slot + "' for " + def.id);
            }

            db.abilities.push_back(std::move(def));
        }

        outDb = std::move(db);
        return true;
    } catch (const std::exception& e) {
        if (outErr != nullptr) {
            *outErr = e.what();
        }
        return false;
    }
}

} // namespace sf
