#pragma once

#include "sim/types.h"

namespace sf::front {

// Sample keyboard into the single-byte InputCmd.
// WASD is movement and 8-way aim; W is also jump.
// Normal attacks come from actor/weapon collision, not a button.
InputCmd SampleInput();

} // namespace sf::front
