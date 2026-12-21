#pragma once

#include <string>
#include <vector>

#include "front/bot_host.h"
#include "sim/types.h"
#include "sim/weapon/weapons.h"

namespace sf::front {

// D13 Release-only game shell: title/customization menu, bot match flow,
// pause dialog, round countdown / crown / map queue and session stats.
// Debug builds keep the direct tuning harness in app.cpp.
int RunReleaseApp(const std::string& root, WeaponDB& weapons, const Tuning& tune,
                  BotHost& botHost, const std::vector<std::string>& args);

} // namespace sf::front
