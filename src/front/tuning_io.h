#pragma once

#include <string>

#include "sim/types.h"

namespace sf::front {

// Loads config/default/tuning.json (optional) then config/user/tuning.json
// (optional override). Missing files are not an error; malformed JSON is.
bool LoadTuningFiles(Tuning& tuning, const std::string& defaultPath, const std::string& userPath,
                     std::string* outErr = nullptr);

bool SaveTuningFile(const Tuning& tuning, const std::string& path, std::string* outErr = nullptr);

} // namespace sf::front
