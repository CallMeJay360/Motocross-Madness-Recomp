// The "Recomp Settings" entry and its pages, inside the game's own Help & Options.
//
// Help & Options is one screen (the game's OptionsState) for both the main and the
// pause menu. It keeps a list of entries, each with a name and the function to call
// when it is chosen, and the number of the page it shows. The pages are drawn by the
// game's Flash menu (hud/scene_main_menu_hud.swf) from a list of rows.
//
// This file adds an entry to that list, and pages of its own behind it: some list
// other pages, the rest show settings (recomp_settings.h),
// and one can do both: its settings first. To the game ours look like
// two pages: its own Settings page while settings are shown, so left, right and Y
// (reset) work, and one it doesn't know otherwise. The hooks below step in where it
// would act on its own entries or settings. Moving up and down, the sounds and the
// reset question are the game's. Names the game has no translation for are shown as
// they are, so ours are plain text.
//
// Layout and functions: docs/d3d_map.md, "Help & Options".

#include "generated/default/motocross_funcs.h"

#include <algorithm>
#include <cctype>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <rex/logging/log_category.h>
#include <rex/ppc/hook.h>

#include "avatar/xe_compat.h"
#include "game_flash.h"
#include "options_page.h"
#include "profiles_menu.h"
#include "recomp_settings.h"

namespace {

using namespace moto::flash;
using namespace moto::options;
namespace profiles_menu = moto::profiles_menu;
using moto::Setting;
using moto::SettingGroup;
using moto::SettingKind;

constexpr const char* kTitle = "Recomp Settings";

// One of our pages: a group of settings, links to other pages, or both, in that order.
struct Page {
  struct Link {
    const char* name;
    const char* description;
    const Page* page;
  };
  const char* title;
  const Page* parent;
  std::span<const Link> links;
  SettingGroup group = SettingGroup::kNone;
};

extern const Page kRootPage, kGraphicsPage;
constexpr Page kDisplayPage = {"Display", &kRootPage, {}, SettingGroup::kDisplay};
constexpr Page kHudPage = {"HUD", &kRootPage, {}, SettingGroup::kHud};
constexpr Page kAdvancedPage = {"Advanced", &kRootPage, {}, SettingGroup::kAdvanced};
constexpr Page kImagePage = {"Image", &kGraphicsPage, {}, SettingGroup::kImage};
constexpr Page kLightingPage = {"Lighting", &kGraphicsPage, {}, SettingGroup::kLighting};
constexpr Page kShadowsPage = {"Shadows", &kGraphicsPage, {}, SettingGroup::kShadows};
constexpr Page kDrawDistancePage = {
    "Draw Distance", &kGraphicsPage, {}, SettingGroup::kDrawDistance};
constexpr Page::Link kGraphicsLinks[] = {
    {"Image", "Anti-aliasing, upscaling and sharpening.", &kImagePage},
    {"Lighting", "Ambient occlusion and reflections.", &kLightingPage},
    {"Shadows", "How sharp, soft and far shadows are.", &kShadowsPage},
    {"Draw Distance", "How far away props, crowds and grass are drawn.", &kDrawDistancePage},
};
constexpr Page::Link kRootLinks[] = {
    {"Display", "Window, aspect ratio, resolution and frame rate.", &kDisplayPage},
    {"Graphics", "Everything about how the game looks.", &kGraphicsPage},
    {"HUD", "Where the HUD sits and how visible it is.", &kHudPage},
    {"Advanced", "Other changes to the game.", &kAdvancedPage},
};
constexpr Page kGraphicsPage = {"Graphics", &kRootPage, kGraphicsLinks};
constexpr Page kRootPage = {kTitle, nullptr, kRootLinks, SettingGroup::kPreset};

// The button handler gets the screen from here on.
constexpr u32 kHandlerOffset = 56;
// An entry of the screen: name, then the function to call.
constexpr u32 kEntrySize = 32;
constexpr u32 kEntryPlace = 0;  // above How to Play

// The function the game's own Settings entry calls. Ours uses it too, as the game can
// only call its own functions; the hook below tells the two apart.
constexpr u32 kOpenSettings = 0x82FBE450;

// The A and B buttons going down, as the button handler's message names them.
constexpr u32 kPressedA = 0x831DE084;
constexpr u32 kPressedB = 0x831DE0B0;
// Our page that is open, on which screen. Only the game's own thread comes here.
const Page* g_page = nullptr;
u32 g_screen = 0;
// While the game handles an A press on one of our lists: the row it was pressed on.
constexpr u32 kNoRow = ~0u;
bool g_choosing = false;
u32 g_chosen_row = kNoRow;
// While the game is handed an A press as B, to leave the screen.
bool g_pressing_back = false;

bool OursIsOpen(u32 screen) { return g_page && g_screen == screen; }

std::vector<const Setting*> SettingsOn(const Page& page) {
  std::vector<const Setting*> settings;
  for (const Setting& setting : moto::AllSettings()) {
    if (setting.group == page.group) settings.push_back(&setting);
  }
  return settings;
}

// What a row says. The chain has no room for its percentage, so the name has it.
std::string RowName(const Setting& setting) {
  if (setting.kind != SettingKind::kSlider) return setting.name;
  return std::format("{} {}", setting.name, moto::SettingValueName(setting));
}

u32 EntryCount(u32 screen) {
  return (Load(screen + kEntriesOffset + 4) - Load(screen + kEntriesOffset)) / kEntrySize;
}

// Adds our entry at the end of the list, then moves it to its place.
void AddEntry(GameCalls& game, u32 screen) {
  const u32 name = game.String(kTitle);
  const u32 unused = game.String("");  // freed by the game
  const u32 entry = game.Object(kEntrySize);
  game.Call(sub_8224F7C8, entry, name, screen, u64{kOpenSettings} << 32, unused);
  game.Call(sub_82210D50, screen + kEntriesOffset, entry);
  game.Call(sub_825FEF18, entry);
  game.FreeString(name);

  const u32 count = EntryCount(screen);
  if (count <= kEntryPlace) return;
  u8* const entries = xe::GuestPointer(Load(screen + kEntriesOffset));
  std::rotate(entries + kEntryPlace * kEntrySize, entries + (count - 1) * kEntrySize,
              entries + count * kEntrySize);
}

bool OurEntryIsSelected(u32 screen) {
  const u32 row = SelectedRow(screen);
  return row < EntryCount(screen) &&
         Text(Load(screen + kEntriesOffset) + row * kEntrySize) == kTitle;
}

void ShowDescription(GameCalls& game, u32 screen) {
  const u32 row = SelectedRow(screen);
  std::string description;
  if (const auto settings = SettingsOn(*g_page); row < settings.size()) {
    description = moto::SettingDescription(*settings[row]);
  } else if (row - settings.size() < g_page->links.size()) {
    description = g_page->links[row - settings.size()].description;
  }
  SetDescription(game, screen, description);
}

// Gives the movie the values of the page's settings, by row. Rows below them are links,
// which have none.
void SendValues(Movie& movie, const std::vector<const Setting*>& settings, size_t rows) {
  std::vector<double> links;
  std::vector<std::string> names;
  for (const Setting* setting : settings) {
    const bool slider = setting->kind == SettingKind::kSlider;
    links.push_back(slider ? double(setting->get() / setting->link_percent) : 0.0);
    names.push_back(slider ? "" : moto::SettingValueName(*setting));
  }
  links.resize(rows, 0.0);
  names.resize(rows);
  movie.Set("MainMenuSliderArray", links);
  movie.Set("MainMenuBoxes", names);
}

// Puts a slider's new percentage in its name, the way the movie writes names.
void UpdateSliderName(Movie& movie, u32 row, bool selected, const Setting& setting) {
  std::string name = RowName(setting);
  std::ranges::transform(name, name.begin(), [](unsigned char c) { return std::toupper(c); });
  movie.Set(std::format("_root.NEWBLOCK.ENTRY{}.BLK_FRNT.linefield.htmlText", row),
            std::format("<p align=\"center\"><font face=\"$SHRD_ttl\" size=\"16\" "
                        "color=\"{}\" letterSpacing=\"1\">{}</font></p>",
                        selected ? "#FF0022" : "#FFFFFF", name));
}

// Shows the open page's current values after one of them changed.
void RefreshValues(GameCalls& game, u32 screen) {
  const std::vector<const Setting*> settings = SettingsOn(*g_page);
  Movie movie(game, Menu(screen));
  SendValues(movie, settings, settings.size() + g_page->links.size());
  game.Call(sub_830ECED8, Menu(screen));
  for (u32 row = 0; row < settings.size(); ++row) {
    if (settings[row]->kind != SettingKind::kSlider) continue;
    UpdateSliderName(movie, row, row == SelectedRow(screen), *settings[row]);
  }
  ShowDescription(game, screen);
}

void ShowPage(GameCalls& game, u32 screen, const Page& page, u32 row) {
  g_page = &page;
  g_screen = screen;
  const std::vector<const Setting*> settings = SettingsOn(page);
  const bool has_settings = !settings.empty();
  Movie movie(game, Menu(screen));
  if (has_settings) SendValues(movie, settings, settings.size() + page.links.size());
  const auto add_rows = [&](Rows& rows) {
    for (const Setting* setting : settings) {
      rows.Add(RowName(*setting),
               setting->kind == SettingKind::kSlider ? RowType::kSlider : RowType::kChoice);
    }
    for (const Page::Link& link : page.links) rows.Add(link.name, RowType::kEntry);
  };
  ShowRows(game, screen, page.title, "help&options", add_rows, row, has_settings);
  ShowDescription(game, screen);
}

// The row that leads to a page, on the page it belongs to.
u32 RowOf(const Page& page) {
  const auto links = page.parent->links;
  const auto link = std::ranges::find(links, &page, &Page::Link::page);
  return static_cast<u32>(SettingsOn(*page.parent).size() + (link - links.begin()));
}

bool IsPress(GameCalls& game, u32 button, u32 message) {
  return (game.Call(sub_82A85108, button, game.Call(sub_82A85520, message)) & 0xFF) != 0;
}

// Leaves a profile page for the menu behind the screen, the way B does on the list.
void LeaveProfiles(GameCalls& game, PPCContext& ctx, u8* base, u32 screen) {
  profiles_menu::Close();
  RestoreGameText(game, screen);
  Store(screen + kPageOffset, kPageList);
  __imp__sub_82FBEA88(ctx, base);
}

// A press while a profile page is shown. Like our lists, they pass for the game's
// list during A, and also during B on the first of them, which leaves the screen.
void HandleProfileButtons(PPCContext& ctx, u8* base, u32 screen) {
  GameCalls game(ctx, base);
  if (profiles_menu::AtTop() && IsPress(game, kPressedB, ctx.r4.u32)) {
    LeaveProfiles(game, ctx, base, screen);
    return;
  }
  const PPCContext pressed = ctx;
  const u32 row = SelectedRow(screen);
  g_choosing = IsPress(game, kPressedA, ctx.r4.u32);
  g_chosen_row = kNoRow;
  const u32 shown_as = Load(screen + kPageOffset);
  if (g_choosing) Store(screen + kPageOffset, kPageList);
  __imp__sub_82FBEA88(ctx, base);
  if (g_choosing) Store(screen + kPageOffset, shown_as);
  g_choosing = false;
  if (g_chosen_row != kNoRow) {
    profiles_menu::Choose(game, screen, g_chosen_row);
    if (profiles_menu::IsDone()) {
      ctx = pressed;
      g_pressing_back = true;
      LeaveProfiles(game, ctx, base, screen);
      g_pressing_back = false;
    }
  } else if (profiles_menu::IsOpen(screen) && SelectedRow(screen) != row) {
    profiles_menu::Moved(game, screen);
  }
}

}  // namespace

// Fills Help & Options' list of entries as the screen opens (r3: screen).
REX_HOOK_RAW(sub_82FBE7A8) {
  const u32 screen = ctx.r3.u32;
  g_page = nullptr;
  profiles_menu::Close();
  __imp__sub_82FBE7A8(ctx, base);
  GameCalls game(ctx, base);
  AddEntry(game, screen);
}

// Opens the page of the Settings entry, or ours (r3: screen).
REX_HOOK_RAW(sub_82FBE450) {
  const u32 screen = ctx.r3.u32;
  if (!OurEntryIsSelected(screen)) {
    __imp__sub_82FBE450(ctx, base);
    return;
  }
  GameCalls game(ctx, base);
  KeepGameText(game, screen);
  ShowPage(game, screen, kRootPage, 0);
}

// Handles the buttons (r3: screen + 56, r4: message).
REX_HOOK_RAW(sub_82FBEA88) {
  const u32 screen = ctx.r3.u32 - kHandlerOffset;
  if (profiles_menu::IsOpen(screen)) {
    HandleProfileButtons(ctx, base, screen);
    return;
  }
  if (!OursIsOpen(screen)) {
    __imp__sub_82FBEA88(ctx, base);
    return;
  }
  GameCalls game(ctx, base);
  const Page* const page = g_page;
  const u32 row = SelectedRow(screen);
  // The game takes A on its list only, so our lists pass for it during the press. It
  // still checks whose controller it was and whether a question is on screen.
  g_choosing = !page->links.empty() && IsPress(game, kPressedA, ctx.r4.u32);
  g_chosen_row = kNoRow;
  const u32 shown_as = Load(screen + kPageOffset);
  if (g_choosing) Store(screen + kPageOffset, kPageList);
  __imp__sub_82FBEA88(ctx, base);
  if (g_choosing) Store(screen + kPageOffset, shown_as);
  g_choosing = false;
  const u32 link = g_chosen_row - static_cast<u32>(SettingsOn(*page).size());
  if (g_chosen_row != kNoRow && link < page->links.size()) {
    ShowPage(game, screen, *page->links[link].page, 0);
  } else if (g_page == page && SelectedRow(screen) != row) {
    ShowDescription(game, screen);
  }
}

// Whether a message (r4) is a button going down (r3: the button).
REX_HOOK_RAW(sub_82A85108) {
  if (g_pressing_back) {
    ctx.r3.u64 = ctx.r3.u32 == kPressedB;
    return;
  }
  __imp__sub_82A85108(ctx, base);
}

// Sets the button prompts for the page the screen shows (r3: screen).
REX_HOOK_RAW(sub_82FBCA30) {
  const u32 screen = ctx.r3.u32;
  if (!profiles_menu::HasOwnPrompts(screen)) {
    __imp__sub_82FBCA30(ctx, base);
    return;
  }
  GameCalls game(ctx, base);
  profiles_menu::ShowPrompts(game, screen);
}

// Plays the sound of choosing a row and returns it (r3: Flash menu). The game then
// calls the function of its entry in that row; for ours there is none.
REX_HOOK_RAW(sub_830EDDD8) {
  __imp__sub_830EDDD8(ctx, base);
  if (!g_choosing) return;
  g_chosen_row = ctx.r3.u32;
  ctx.r3.u64 = kNoRow;
}

// Changes the selected setting (r3: screen, r4: 1 right, 0 left).
REX_HOOK_RAW(sub_82FBC030) {
  const u32 screen = ctx.r3.u32;
  if (profiles_menu::IsOpen(screen)) {
    GameCalls game(ctx, base);
    profiles_menu::Step(game, screen, (ctx.r4.u32 & 0xFF) ? 1 : -1);
    return;
  }
  if (!OursIsOpen(screen)) {
    __imp__sub_82FBC030(ctx, base);
    return;
  }
  const std::vector<const Setting*> settings = SettingsOn(*g_page);
  const u32 row = SelectedRow(screen);
  if (row >= settings.size()) return;
  if (!moto::StepSetting(*settings[row], (ctx.r4.u32 & 0xFF) ? 1 : -1)) return;
  REXLOG_INFO("Recomp Settings: {} is now {}", settings[row]->name,
              moto::SettingValueName(*settings[row]));
  moto::SaveSettings();
  GameCalls game(ctx, base);
  RefreshValues(game, screen);
  PlayChangeSound(game);
}

// Resets the settings (r3: screen, r4: 1 to ask first, 0 to do it).
REX_HOOK_RAW(sub_82FBDD80) {
  const u32 screen = ctx.r3.u32;
  const bool ask = (ctx.r4.u32 & 0xFF) != 0;
  if (!ask && profiles_menu::IsOpen(screen)) {
    GameCalls game(ctx, base);
    profiles_menu::Reset(game, screen);
    return;
  }
  if (ask || !OursIsOpen(screen)) {
    __imp__sub_82FBDD80(ctx, base);
    return;
  }
  for (const Setting* setting : SettingsOn(*g_page)) setting->set(setting->default_value);
  REXLOG_INFO("Recomp Settings: {} reset", g_page->title);
  moto::SaveSettings();
  GameCalls game(ctx, base);
  RefreshValues(game, screen);
}

// Keeps the values of the game's Settings page as it closes (r3: screen).
REX_HOOK_RAW(sub_82FBBED8) {
  if (!OursIsOpen(ctx.r3.u32) && !profiles_menu::IsOpen(ctx.r3.u32)) {
    __imp__sub_82FBBED8(ctx, base);
  }
}

// Shows the page whose number the screen has (r3: screen). B leads here with the
// number of the list; from ours it goes one page back.
REX_HOOK_RAW(sub_82FBE060) {
  const u32 screen = ctx.r3.u32;
  if (profiles_menu::IsOpen(screen)) {
    GameCalls game(ctx, base);
    profiles_menu::Back(game, screen);
    return;
  }
  if (profiles_menu::IsWanted()) {
    // Chosen in the main menu: the screen opens on the profile pages.
    __imp__sub_82FBE060(ctx, base);
    GameCalls game(ctx, base);
    KeepGameText(game, screen);
    profiles_menu::Open(game, screen);
    return;
  }
  if (!OursIsOpen(screen)) {
    __imp__sub_82FBE060(ctx, base);
    return;
  }
  GameCalls game(ctx, base);
  if (g_page->parent) {
    ShowPage(game, screen, *g_page->parent, RowOf(*g_page));
    return;
  }
  g_page = nullptr;
  RestoreGameText(game, screen);
  __imp__sub_82FBE060(ctx, base);
  SelectRow(game, screen, kEntryPlace, false);
}
