#pragma once

#include <string>

#include "sim/types.h"

namespace sf::front {

// Loads config/default/tuning.json (optional). Missing files are not an error;
// malformed JSON is. config/user is reserved for later user persistence data,
// not tuning overrides.
bool LoadTuningFile(Tuning& tuning, const std::string& path, std::string* outErr = nullptr);

// Writes the developer tuning values back to config/default/tuning.json.
bool SaveTuningFile(const Tuning& tuning, const std::string& path, std::string* outErr = nullptr);

} // namespace sf::front
