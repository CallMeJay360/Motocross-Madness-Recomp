#include "profiles_menu.h"

#include <algorithm>
#include <format>
#include <string>
#include <vector>

#include "achievements.h"
#include "avatar_refresh.h"
#include "options_page.h"
#include "player_avatar.h"
#include "profiles.h"

namespace moto::profiles_menu {
namespace {

using namespace moto::flash;
using namespace moto::options;
using AvatarPart = xe::kernel::xam::avatar::AvatarPart;

// The list page has no room for more.
constexpr size_t kMostRiders = 5;
// Rows that fit on the screen when each shows a value.
constexpr u32 kShownRows = 5;

enum class Page { kCreateFirst, kList, kRider, kConfirmReset, kConfirmDelete, kConfirmAdd, kAvatar, kAchievements };

// What a row does when chosen.
enum class Action {
  kNone,
  kCreateFirst,
  kOpenRider,
  kAskAdd,
  kAdd,
  kCancelAdd,
  kSwitch,
  kCustomize,
  kAskReset,
  kReset,
  kAskDelete,
  kDelete,
  kKeep,  // the "No" of a question
  kSave,
};

struct Row {
  std::string name;
  std::string description;
  Action action = Action::kNone;
  int rider = 0;             // of kOpenRider
  std::string value;         // of an avatar part
  AvatarPart part{};
  bool dimmed = false;       // an achievement not yet had
};

bool g_wanted = false;
bool g_at_start = false;  // asking who is playing
bool g_done = false;
bool g_achievements = false;  // the list of achievements was asked for
u32 g_screen = 0;  // where the pages are open; 0: closed
Page g_page = Page::kList;
int g_rider = 0;  // whose page, or question, is shown
std::vector<Row> g_rows;
ScrollingRows g_scrolling;
// The avatar as changed on its page, and as saved.
AvatarManifest g_avatar, g_saved_avatar;

struct PartName {
  AvatarPart part;
  const char* name;
};
constexpr PartName kParts[] = {
    {AvatarPart::kHair, "Hair"},
    {AvatarPart::kFace, "Face"},
    {AvatarPart::kFaceShape, "Face Shape"},
    {AvatarPart::kBody, "Body"},
    {AvatarPart::kTop, "Top"},
    {AvatarPart::kPants, "Pants"},
    {AvatarPart::kShoes, "Shoes"},
};

std::string PartValue(AvatarPart part) {
  const auto choice = xe::kernel::xam::avatar::GetAvatarPart(g_avatar.data(), part);
  if (!choice.count) return "-";
  if (part == AvatarPart::kBody) return choice.index ? "Female" : "Male";
  return std::format("{} / {}", choice.index + 1, choice.count);
}

std::vector<Row> Achievements() {
  std::vector<Row> rows;
  for (const achievements::Achievement& each : achievements::List()) {
    Row row{each.name, std::format("{}G, {}. {}", each.gamerscore,
                                   each.unlocked ? "unlocked" : "locked", each.description)};
    row.dimmed = !each.unlocked;
    rows.push_back(row);
  }
  return rows;
}

std::string UnlockedCount() {
  const auto had = std::ranges::count(g_rows, false, &Row::dimmed);
  return std::format("{} of {} unlocked", had, g_rows.size());
}

// Darkens the achievements not yet had.
void ShowDimmed(GameCalls& game, u32 screen) {
  for (u32 row = 0; row < g_rows.size(); ++row) {
    if (g_rows[row].dimmed) DimRow(game, Menu(screen), row, row == SelectedRow(screen));
  }
}

std::vector<Row> RowsOf(Page page) {
  const std::string rider = std::format("Rider {}", g_rider);
  switch (page) {
    case Page::kCreateFirst:
      return {{"Create Profile", "Creates Rider 1. Your progress is saved to it.",
               Action::kCreateFirst}};
    case Page::kList: {
      std::vector<Row> rows;
      for (const int number : profiles::Riders()) {
        const bool playing = number == profiles::Active();
        std::string description = playing ? "Playing now." : "";
        if (g_at_start) {
          description = playing ? "Play as this rider."
                                : "Play as this rider. The game restarts to load it.";
        }
        rows.push_back({std::format("Rider {}", number), description, Action::kOpenRider,
                        number});
      }
      if (rows.size() < kMostRiders) {
        rows.push_back({"Add New Profile", "A new rider with a fresh start. The game restarts.",
                        Action::kAskAdd});
      }
      return rows;
    }
    case Page::kRider: {
      const Row remove = {"Delete Profile", "Removes this rider.", Action::kAskDelete};
      if (g_rider != profiles::Active()) {
        return {{"Play As This Rider", "The game restarts with this rider.", Action::kSwitch},
                remove};
      }
      return {{"Customize Avatar", "Choose how your rider looks.", Action::kCustomize},
              {"Reset Progress", "Starts this rider over.", Action::kAskReset},
              remove};
    }
    case Page::kConfirmReset:
      return {{"No", "Keeps your progress.", Action::kKeep},
              {"Yes, Reset",
               rider + " starts over and the game restarts. The old save is moved to the "
                       "\"deleted\" folder.",
               Action::kReset}};
    case Page::kConfirmDelete: {
      // The warning is on both rows, so it is there as the question opens.
      const bool playing = g_rider == profiles::Active();
      const std::string warning =
          playing ? "This will restart your game. Are you sure?" : "Are you sure?";
      return {{"No", warning, Action::kKeep},
              {playing ? "Yes, Delete and Restart" : "Yes, Delete",
               warning + " " + rider + "'s save is moved to the \"deleted\" folder.",
               Action::kDelete}};
    }
    case Page::kConfirmAdd: {
      const std::string warning = "This will restart your game. Are you sure?";
      return {{"No", warning, Action::kCancelAdd},
              {"Yes, Add and Restart", warning + " The new rider starts fresh.", Action::kAdd}};
    }
    case Page::kAvatar: {
      std::vector<Row> rows;
      for (const PartName& part : kParts) {
        rows.push_back({part.name, "Left and right to change. A saves your rider.", Action::kSave, 0,
                        PartValue(part.part), part.part});
      }
      return rows;
    }
    case Page::kAchievements: return Achievements();
  }
  return {};
}

std::string TitleOf(Page page) {
  switch (page) {
    case Page::kRider: return std::format("Rider {}", g_rider);
    case Page::kConfirmReset: return std::format("Reset Rider {}?", g_rider);
    case Page::kConfirmDelete: return std::format("Delete Rider {}?", g_rider);
    case Page::kConfirmAdd: return "Add a Profile?";
    case Page::kAvatar: return "Avatar";
    case Page::kAchievements: return "Achievements";
    default: return g_at_start ? "Choose a Profile" : "Profiles";
  }
}

void SendValues(Movie& movie) {
  std::vector<std::string> values;
  for (const Row& row : g_rows) values.push_back(row.value);
  movie.Set("MainMenuSliderArray", std::vector<double>(g_rows.size(), 0.0));
  movie.Set("MainMenuBoxes", values);
}

void Show(GameCalls& game, u32 screen, Page page, u32 selected) {
  g_page = page;
  g_screen = screen;
  g_rows = RowsOf(page);
  const bool with_values = page == Page::kAvatar;
  if (with_values) {
    Movie movie(game, Menu(screen));
    SendValues(movie);
  }
  const auto add_rows = [](Rows& rows) {
    for (const Row& row : g_rows) {
      rows.Add(row.name, row.value.empty() ? RowType::kEntry : RowType::kChoice);
    }
  };
  const bool achievements = page == Page::kAchievements;
  ShowRows(game, screen, TitleOf(page), achievements ? UnlockedCount() : "Profiles", add_rows,
           selected, with_values);
  // Only the avatar and achievement pages are too long for the screen.
  g_scrolling.Start(game, screen, static_cast<u32>(g_rows.size()),
                    with_values || achievements
                        ? std::min(kShownRows, static_cast<u32>(g_rows.size()))
                        : static_cast<u32>(g_rows.size()));
  ShowDimmed(game, screen);
  Describe(game, screen);
}

// Puts the avatar as it now is on the rider in the game.
void Wear(GameCalls& game) {
  PreviewPlayerAvatar(g_avatar);
  RefreshRider(game);
}

// Shows the avatar page's values after they changed.
void Refresh(GameCalls& game, u32 screen) {
  for (Row& row : g_rows) {
    if (!row.value.empty()) row.value = PartValue(row.part);
  }
  Movie movie(game, Menu(screen));
  SendValues(movie);
  game.Call(sub_830ECED8, Menu(screen));
  g_scrolling.Follow(game, screen);  // in case the movie laid the rows out again
  Describe(game, screen);
}

}  // namespace

void Want(bool at_start) {
  g_wanted = true;
  g_at_start = at_start;
}
void WantAchievements() {
  Want(false);
  g_achievements = true;
}
bool IsDone() { return g_done; }
bool IsWanted() { return g_wanted; }

void Open(GameCalls& game, u32 screen) {
  g_wanted = false;
  g_done = false;
  const bool achievements = g_achievements;
  g_achievements = false;
  const Page first = profiles::Riders().empty() ? Page::kCreateFirst : Page::kList;
  Show(game, screen, achievements ? Page::kAchievements : first, 0);
}

bool IsOpen(u32 screen) { return g_screen && g_screen == screen; }
bool HasOwnPrompts(u32 screen) { return IsOpen(screen) && g_page == Page::kAvatar; }

void ShowPrompts(GameCalls& game, u32 screen) {
  SetPrompts(game, screen, {{"B", "back"}, {"Y", "resettodefault"}, {"A", "Save"}});
}
void Close() {
  // A look that wasn't saved is not kept.
  if (g_screen && g_page == Page::kAvatar) PreviewPlayerAvatar(g_saved_avatar);
  g_screen = 0;
}
bool AtTop() { return g_page == Page::kList || g_page == Page::kCreateFirst ||
         g_page == Page::kAchievements; }

void Describe(GameCalls& game, u32 screen) {
  const u32 row = SelectedRow(screen);
  if (row < g_rows.size()) SetDescription(game, screen, g_rows[row].description);
}

void Moved(GameCalls& game, u32 screen) {
  g_scrolling.Follow(game, screen);
  ShowDimmed(game, screen);
  Describe(game, screen);
}

void Choose(GameCalls& game, u32 screen, u32 row) {
  if (row >= g_rows.size()) return;
  const Row chosen = g_rows[row];  // a copy: showing a page replaces the rows
  switch (chosen.action) {
    case Action::kNone:
      break;
    case Action::kCreateFirst:
      profiles::CreateFirst();
      Show(game, screen, Page::kList, 0);
      break;
    case Action::kOpenRider:
      g_rider = chosen.rider;
      if (!g_at_start) {
        Show(game, screen, Page::kRider, 0);
      } else if (g_rider == profiles::Active()) {
        g_done = true;
      } else {
        profiles::SwitchTo(g_rider);
      }
      break;
    case Action::kAskAdd:
      Show(game, screen, Page::kConfirmAdd, 0);
      break;
    case Action::kCancelAdd:
      Show(game, screen, Page::kList, 0);
      break;
    case Action::kAdd:
      profiles::AddAndSwitch();
      break;
    case Action::kSwitch:
      profiles::SwitchTo(g_rider);
      break;
    case Action::kCustomize:
      if (!PlayerAvatar(g_avatar)) {
        SetDescription(game, screen, "The avatar parts from the system update are missing.");
        break;
      }
      g_saved_avatar = g_avatar;
      Show(game, screen, Page::kAvatar, 0);
      break;
    case Action::kAskReset:
      Show(game, screen, Page::kConfirmReset, 0);
      break;
    case Action::kReset:
      profiles::Reset(g_rider);
      break;
    case Action::kAskDelete:
      Show(game, screen, Page::kConfirmDelete, 0);
      break;
    case Action::kDelete: {
      // Deleting another rider is done at once; the one playing restarts the game.
      const bool playing = g_rider == profiles::Active();
      profiles::Delete(g_rider);
      if (!playing) Show(game, screen, Page::kList, 0);
      break;
    }
    case Action::kKeep:
      Show(game, screen, Page::kRider, 0);
      break;
    case Action::kSave:
      SavePlayerAvatar(g_avatar);
      g_saved_avatar = g_avatar;
      PlayChangeSound(game);
      SetDescription(game, screen, "Saved.");
      break;
  }
}

void Step(GameCalls& game, u32 screen, int direction) {
  if (g_page != Page::kAvatar) return;
  const u32 row = SelectedRow(screen);
  if (row >= g_rows.size() || g_rows[row].value.empty()) return;
  if (!xe::kernel::xam::avatar::StepAvatarPart(g_avatar.data(), g_rows[row].part, direction)) {
    return;
  }
  Refresh(game, screen);
  Wear(game);
  PlayChangeSound(game);
}

// Y, "Reset to default": the first of each part, for the same body. Not saved until A.
void Reset(GameCalls& game, u32 screen) {
  if (g_page != Page::kAvatar) return;
  // Clothes first: a top or trousers can take each other off.
  for (const AvatarPart part : {AvatarPart::kTop, AvatarPart::kPants, AvatarPart::kShoes,
                                AvatarPart::kHair, AvatarPart::kFace, AvatarPart::kFaceShape}) {
    const auto now = xe::kernel::xam::avatar::GetAvatarPart(g_avatar.data(), part);
    xe::kernel::xam::avatar::StepAvatarPart(g_avatar.data(), part, -static_cast<int>(now.index));
  }
  Refresh(game, screen);
  Wear(game);
  PlayChangeSound(game);
}

void Back(GameCalls& game, u32 screen) {
  switch (g_page) {
    case Page::kAvatar:
      if (g_avatar != g_saved_avatar) {
        g_avatar = g_saved_avatar;
        Wear(game);
      }
      Show(game, screen, Page::kRider, 0);
      break;
    case Page::kConfirmReset:
    case Page::kConfirmDelete:
      Show(game, screen, Page::kRider, 0);
      break;
    default:
      Show(game, screen, Page::kList, 0);
      break;
  }
}

}  // namespace moto::profiles_menu
