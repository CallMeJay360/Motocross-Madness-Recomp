// The achievements of the rider who is playing, for the Achievements page. On its own
// because the SDK's headers for them don't go together with the generated ones.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace moto::achievements {

struct Achievement {
  std::string name;
  std::string description;  // how to get it, until it is had
  uint32_t gamerscore = 0;
  bool unlocked = false;
};

// In the game's order.
std::vector<Achievement> List();

}  // namespace moto::achievements
