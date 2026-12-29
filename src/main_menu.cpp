// Our changes to the main menu: the entry for Profiles and Avatar, the Achievements entry
// (the game shows Xbox 360's own screen there, which the port doesn't have), and marks
// on entries.
//
// Marks the main menu's entries that need Xbox LIVE: their names are dark, and while
// one is selected a small box beside it says so. They still open when chosen, and the
// game shows its own warning; someone may add what they need one day.
//
// The main menu is a list of entries like Help & Options, drawn by the same Flash
// movie. The box is a copy of the black middle of the menu's own frame.

#include "generated/default/motocross_funcs.h"

#include <algorithm>
#include <format>
#include <string>
#include <string_view>
#include <vector>

#include <rex/logging/log_category.h>
#include <rex/ppc/hook.h>

#include "avatar/xe_compat.h"
#include "game_flash.h"
#include "options_page.h"
#include "profiles.h"
#include "profiles_menu.h"

namespace {

using namespace moto::flash;

// The game's names for the entries (before translation). Multiplayer also has local
// splitscreen, but was asked to be marked as a whole.
constexpr std::string_view kUnsupported[] = {"multiplayer", "afs_avatarfamestars", "leaderboards",
                                             "afs_download_content"};

// The main menu screen: a vector of entries (first, end) and the Flash menu.
constexpr u32 kEntriesOffset = 64;
constexpr u32 kMenuOffset = 80;
// An entry ends in a pointer to the function it calls, an object with the name at +8.
constexpr u32 kEntrySize = 32;
constexpr u32 kEntryFunction = 28;
constexpr u32 kFunctionName = 8;

// Our own entry, under Help & Options. It borrows that entry's function, which opens the
// screen our pages are shown on; the hook below tells the two apart.
constexpr const char* kProfiles = "Profiles and Avatar";
constexpr std::string_view kAfter = "help&options";
constexpr u32 kOpenOptions = 0x82FC4120;
constexpr std::string_view kAchievements = "achievements";

// The box, on the movie's 1280x720 frame.
constexpr const char* kFrame = "_root.THE_BG";
constexpr const char* kBox = "_root.UNSUPPORTED";
constexpr double kBoxDepth = 5000;  // over the menu
constexpr double kBoxWidth = 220;
constexpr double kBoxHeight = 66;
constexpr double kBoxGap = 44;  // from the menu's edge, past its chain
constexpr double kTextHeight = 32;
constexpr double kTextTop = 22;  // the letters sit in the upper part of their line

// The Flash menu while it shows the main menu, and which rows are marked.
u32 g_menu = 0;
std::vector<bool> g_marked;

std::vector<bool> FindMarkedRows(u32 screen) {
  std::vector<bool> marked;
  const u32 end = Load(screen + kEntriesOffset + 4);
  for (u32 entry = Load(screen + kEntriesOffset); entry < end; entry += kEntrySize) {
    const std::string_view name = Text(Load(entry + kEntryFunction) + kFunctionName);
    marked.push_back(std::ranges::find(kUnsupported, name) != std::end(kUnsupported));
  }
  return marked;
}

u32 EntryCount(u32 screen) {
  return (Load(screen + kEntriesOffset + 4) - Load(screen + kEntriesOffset)) / kEntrySize;
}

std::string_view EntryName(u32 screen, u32 row) {
  return Text(Load(screen + kEntriesOffset) + row * kEntrySize);
}

// The game's name for an entry, which is that of its function. The entry's own text is
// what the menu shows.
std::string_view FunctionName(u32 screen, u32 row) {
  const u32 entry = Load(screen + kEntriesOffset) + row * kEntrySize;
  return Text(Load(entry + kEntryFunction) + kFunctionName);
}

// Adds our entry at the end of the list, then moves it to its place.
void AddProfilesEntry(GameCalls& game, u32 screen) {
  const u32 name = game.String(kProfiles);
  const u32 unused = game.String("");  // freed by the game
  const u32 entry = game.Object(kEntrySize);
  game.Call(sub_8224F7C8, entry, name, screen, u64{kOpenOptions} << 32, unused);
  game.Call(sub_82210D50, screen + kEntriesOffset, entry);
  game.Call(sub_825FEF18, entry);
  game.FreeString(name);

  const u32 count = EntryCount(screen);
  u32 row = 0;
  while (row + 1 < count && FunctionName(screen, row) != kAfter) ++row;
  if (row + 1 >= count) {
    REXLOG_WARN("Main menu: no {} entry to put {} under", kAfter, kProfiles);
  } else {
    u8* const entries = xe::GuestPointer(Load(screen + kEntriesOffset));
    std::rotate(entries + (row + 1) * kEntrySize, entries + (count - 1) * kEntrySize,
                entries + count * kEntrySize);
    REXLOG_INFO("Main menu: {} is entry {} of {}", kProfiles, row + 2, count);
  }
}

// Points the Achievements entry at our own page, as with our entry above. It keeps its
// text; only the function it calls is exchanged with that of a new entry.
void TakeOverAchievements(GameCalls& game, u32 screen) {
  const u32 count = EntryCount(screen);
  u32 row = 0;
  while (row < count && FunctionName(screen, row) != kAchievements) ++row;
  if (row == count) {
    REXLOG_WARN("Main menu: no achievements entry");
    return;
  }
  const u32 name = game.String(kAchievements);
  const u32 unused = game.String("");  // freed by the game
  const u32 entry = game.Object(kEntrySize);
  game.Call(sub_8224F7C8, entry, name, screen, u64{kOpenOptions} << 32, unused);
  const u32 old = Load(screen + kEntriesOffset) + row * kEntrySize;
  u8* const function = xe::GuestPointer(old + kEntryFunction);
  std::swap_ranges(function, function + 4, xe::GuestPointer(entry + kEntryFunction));
  game.Call(sub_825FEF18, entry);  // destroys the game's function with it
  game.FreeString(name);
}

// The parts of the menu's frame the box leaves out: shadow, chains, their rings, metal
// corners, and the arms that reach to the screen's edge. Only its black middle stays.
constexpr const char* kUnusedParts[] = {
    "SHAD", "KETT_O", "KETT_U", "KETT_L", "KETT_L1", "KETT_R", "KETT_R1",
    "R0",   "R1",     "R2",     "R3",     "C0",      "C1",     "C2",
    "C3",   "E0",     "E1",     "E2",     "E3"};

void MakeBox(Movie& movie) {
  const std::string box = kBox;
  movie.Invoke(std::string(kFrame) + ".duplicateMovieClip", {"UNSUPPORTED", kBoxDepth});
  movie.Set(box + "._visible", 0.0);
  for (const char* part : kUnusedParts) movie.Set(std::format("{}.{}._visible", box, part), 0.0);
  movie.Set(box + ".TEMP_BG._width", kBoxWidth);
  movie.Set(box + ".TEMP_BG._height", kBoxHeight);
  movie.Invoke(box + ".createTextField",
               {"label", 1.0, 0.0, kTextTop, kBoxWidth, kTextHeight});
  movie.Set(box + ".label.embedFonts", 1.0);
  movie.Set(box + ".label.html", 1.0);
  movie.Set(box + ".label.htmlText",
            "<p align=\"center\"><font face=\"$SHRD_ttl\" size=\"22\" color=\"#FFFFFF\" "
            "letterSpacing=\"1\">Unsupported</font></p>");
  if (movie.Number(box + ".label._width") <= 0) {
    REXLOG_WARN("Main menu: the movie didn't make the Unsupported box");
  }
}

// Darkens the marked names and shows the box beside the selected one. The movie gives
// every name its normal color again each time another row is selected.
void ShowMarks(GameCalls& game) {
  Movie movie(game, g_menu);
  const u32 selected = Load(g_menu + kSelectedRowOffset);
  for (u32 row = 0; row < g_marked.size(); ++row) {
    if (g_marked[row]) moto::options::DimRow(game, g_menu, row, row == selected);
  }

  const bool show = selected < g_marked.size() && g_marked[selected];
  const std::string box = kBox;
  if (show) {
    const std::string row = std::format("_root.NEWBLOCK.ENTRY{}", selected);
    const double middle = movie.Number("_root.NEWBLOCK._y") + movie.Number(row + "._y") +
                          movie.Number(row + ".BLK_LFT._height") / 2;
    movie.Set(box + "._x", movie.Number(std::string(kFrame) + "._x") +
                               movie.Number("_root.NEWBLOCK.TEMP_BG._width") + kBoxGap);
    movie.Set(box + "._y", middle - kBoxHeight / 2);
  }
  movie.Set(box + "._visible", show ? 1.0 : 0.0);
}

// Another screen takes over the movie. As the game quits, the movie is already gone.
void LeaveMainMenu(const PPCContext& ctx, u8* base) {
  if (!g_menu) return;
  if (Load(g_menu + kMovieOffset)) {
    GameCalls game(ctx, base);
    Movie(game, g_menu).Set(std::string(kBox) + "._visible", 0.0);
  }
  g_menu = 0;
}

}  // namespace

// Shows the main menu's list (r3: screen), also when another screen closes over it.
REX_HOOK_RAW(sub_82FC4FF8) {
  const u32 screen = ctx.r3.u32;
  g_menu = 0;
  __imp__sub_82FC4FF8(ctx, base);
  const u32 menu = Load(screen + kMenuOffset);
  if (!menu || !Load(menu + kMovieOffset)) return;
  g_menu = menu;
  g_marked = FindMarkedRows(screen);
  GameCalls game(ctx, base);
  Movie movie(game, menu);
  MakeBox(movie);
  ShowMarks(game);
  // The first thing shown is who is playing, or the page that makes the first profile.
  static bool asked = false;
  if (!asked && moto::profiles::AskAtStart()) {
    asked = true;
    moto::profiles_menu::Want(true);
    game.Call(sub_82FC4120, screen);
  }
}

// Fills the main menu's list of entries (r3: screen).
REX_HOOK_RAW(sub_82FC65D8) {
  const u32 screen = ctx.r3.u32;
  __imp__sub_82FC65D8(ctx, base);
  GameCalls game(ctx, base);
  AddProfilesEntry(game, screen);
  TakeOverAchievements(game, screen);
}

// Opens Help & Options, or the Profiles or Achievements pages on the same screen (r3: screen).
REX_HOOK_RAW(sub_82FC4120) {
  const u32 screen = ctx.r3.u32;
  const u32 menu = Load(screen + kMenuOffset);
  const u32 row = menu ? Load(menu + kSelectedRowOffset) : 0;
  if (menu && row < EntryCount(screen) && EntryName(screen, row) == kProfiles) {
    moto::profiles_menu::Want(false);
  } else if (menu && row < EntryCount(screen) && FunctionName(screen, row) == kAchievements) {
    moto::profiles_menu::WantAchievements();
  }
  __imp__sub_82FC4120(ctx, base);
}

// Selects a row of any Flash menu (r3: Flash menu).
REX_HOOK_RAW(sub_830EDA40) {
  const u32 menu = ctx.r3.u32;
  __imp__sub_830EDA40(ctx, base);
  if (menu != g_menu || !g_menu) return;
  GameCalls game(ctx, base);
  ShowMarks(game);
}

// The pause menu's Achievements entry (r3: screen). Opens the pause menu's Help & Options
// (sub_82FB9D50) on our page, as the main menu does.
REX_HOOK_RAW(sub_82FB8AB0) {
  moto::profiles_menu::WantAchievements();
  sub_82FB9D50(ctx, base);
}

// The main menu closes, or another screen opens over it.
REX_HOOK_RAW(sub_82FC4D80) {
  LeaveMainMenu(ctx, base);
  __imp__sub_82FC4D80(ctx, base);
}
REX_HOOK_RAW(sub_82FC4C10) {
  LeaveMainMenu(ctx, base);
  __imp__sub_82FC4C10(ctx, base);
}
