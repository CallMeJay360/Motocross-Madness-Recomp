#include "achievements.h"

#include <rex/kernel/title_runtime.h>
#include <rex/xam/achievement_manager.h>

namespace moto::achievements {

std::vector<Achievement> List() {
  auto& manager = rex::kernel::GetProcessRuntime()->GetAchievementManager();
  std::vector<Achievement> list;
  for (const rex::Achievement& each : manager.ListAchievements()) {
    const bool unlocked = manager.IsUnlocked(each.id);
    const bool hint = !unlocked && !each.unachieved_description.empty();
    list.push_back({each.label, hint ? each.unachieved_description : each.description,
                    each.gamerscore, unlocked});
  }
  return list;
}

}  // namespace moto::achievements
