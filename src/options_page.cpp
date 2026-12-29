#include "options_page.h"

#include <format>
#include <string>

#include "generated/default/motocross_funcs.h"

namespace moto::options {

using namespace moto::flash;

namespace {

constexpr u32 kRowSize = 48;  // of a row of the Flash menu, rounded up
constexpr u32 kPromptSize = 64;  // of a button prompt, rounded up

// The game's sounds: a lock count at +812 is taken by sub_82213DD8.
constexpr u32 kSoundPointer = 0x831E575C;
constexpr u32 kSoundLockOffset = 812;

// The description of the selected row, under the rows. The movie has a line of text
// there for its event pages; ours borrow it, and give it back when they close.
constexpr const char* kDescription = "_root.NEWBLOCK.descfield";
constexpr double kDescriptionHeight = 66;  // three lines
constexpr double kDescriptionMargin = 8;

struct TextPlace {
  double x, y, width, height;
};
TextPlace g_game_text_place;

void PlaceDescription(Movie& movie, const TextPlace& place) {
  const std::string text = kDescription;
  movie.Set(text + "._x", place.x);
  movie.Set(text + "._y", place.y);
  movie.Set(text + "._width", place.width);
  movie.Set(text + "._height", place.height);
}

void KeepGameTextPlace(Movie& movie) {
  const std::string text = kDescription;
  g_game_text_place = {movie.Number(text + "._x"), movie.Number(text + "._y"),
                       movie.Number(text + "._width"), movie.Number(text + "._height")};
}

// Makes the menu's box taller, with the description in the new part. The numbers are
// those of the movie's own BuildMenuNew, which has just laid out the rows.
void MakeRoomForDescription(Movie& movie, double rows_height) {
  const double width = movie.Number("_root.NEWBLOCK.TEMP_BG._width");
  const double height = rows_height + kDescriptionHeight;
  movie.Set("_root.NEWBLOCK._y", 383 - height / 2);
  movie.Invoke("BuildTheBG", {height + 20, width});
  movie.Set(std::string(kDescription) + ".wordWrap", 1.0);
  movie.Set(std::string(kDescription) + ".multiline", 1.0);
  PlaceDescription(movie, {kDescriptionMargin, rows_height + 4, width - 10 - 2 * kDescriptionMargin,
                           kDescriptionHeight});
}

}  // namespace

Rows::Rows(GameCalls& game) : game_(game), vector_(game.Object(kVectorSize)) {
  row_ = game.Object(kRowSize);
}

Rows::~Rows() { game_.Call(sub_82211210, vector_); }

void Rows::Add(std::string_view name, RowType type) {
  const u32 text = game_.String(name);
  game_.Call(sub_82210BC8, row_, text, 1u, static_cast<u32>(type));
  game_.Call(sub_82211130, vector_, row_);
  game_.Call(sub_8224E2A0, row_);
  game_.FreeString(text);
}

void KeepGameText(GameCalls& game, u32 screen) {
  Movie movie(game, Menu(screen));
  KeepGameTextPlace(movie);
}

void RestoreGameText(GameCalls& game, u32 screen) {
  Movie movie(game, Menu(screen));
  PlaceDescription(movie, g_game_text_place);
}

void ShowRows(GameCalls& game, u32 screen, std::string_view title, std::string_view heading,
              const std::function<void(Rows&)>& add_rows, u32 selected, bool with_values) {
  const u32 menu = Menu(screen);
  {
    Rows rows(game);
    add_rows(rows);
    const u32 title_string = game.String(title);
    game.Call(sub_830F1A58, menu, 1u, rows.vector(), title_string, 0u);
    game.FreeString(title_string);
  }
  const u32 heading_string = game.String(heading);
  game.Call(sub_830EDD60, menu, heading_string);
  game.FreeString(heading_string);
  Movie movie(game, menu);
  MakeRoomForDescription(movie, movie.Number("_root.menuHeight"));
  SelectRow(game, screen, selected, with_values);

  // The button prompts go by the game's page: Select and Back on its list, Reset and
  // Back on its settings.
  Store(screen + kPageOffset, with_values ? kPageSettings : kPageList);
  game.Call(sub_82FBCA30, screen);
  if (!with_values) Store(screen + kPageOffset, kPageUnknown);
}

void ScrollingRows::Start(GameCalls& game, u32 screen, u32 count, u32 shown) {
  tops_.clear();
  first_ = 0;
  if (count <= shown || shown < 3) return;  // it all fits
  Movie movie(game, Menu(screen));
  for (u32 row = 0; row < count; ++row) {
    tops_.push_back(movie.Number(std::format("_root.NEWBLOCK.ENTRY{}._y", row)));
  }
  tops_.push_back(2 * tops_[count - 1] - tops_[count - 2]);
  height_ = tops_[shown] - tops_[0];
  MakeRoomForDescription(movie, height_);
  Follow(game, screen);
}

u32 ScrollingRows::LastShownFrom(u32 first) const {
  u32 last = first;
  while (last + 2 < tops_.size() && tops_[last + 2] - tops_[first] <= height_ + 0.5) ++last;
  return last;
}

void ScrollingRows::Follow(GameCalls& game, u32 screen) {
  if (tops_.empty()) return;
  const u32 count = static_cast<u32>(tops_.size()) - 1;
  const u32 selected = SelectedRow(screen);
  if (selected >= count) return;
  // A row stays in view above and below the selected one, but for the page's own ends.
  if (selected <= first_) first_ = selected ? selected - 1 : 0;
  while (LastShownFrom(first_) + 1 < count && selected >= LastShownFrom(first_)) ++first_;

  Movie movie(game, Menu(screen));
  const u32 last = LastShownFrom(first_);
  const double up = tops_[first_] - tops_[0];
  for (u32 row = 0; row < count; ++row) {
    const std::string entry = std::format("_root.NEWBLOCK.ENTRY{}", row);
    movie.Set(entry + "._y", tops_[row] - up);
    movie.Set(entry + "._visible", row >= first_ && row <= last ? 1.0 : 0.0);
  }
}

void DimRow(GameCalls& game, u32 flash_menu, u32 row, bool selected) {
  constexpr double kDarkName = 0x5A5A5A, kDarkSelectedName = 0x8C0012, kDarkShadow = 0x1E1E1E;
  Movie movie(game, flash_menu);
  const std::string front = std::format("_root.NEWBLOCK.ENTRY{}.BLK_FRNT", row);
  movie.Set(front + ".linefield.textColor", selected ? kDarkSelectedName : kDarkName);
  if (!selected) movie.Set(front + ".linefield0.textColor", kDarkShadow);
}

void SetPrompts(GameCalls& game, u32 screen, std::initializer_list<Prompt> prompts) {
  const u32 list = game.Object(kVectorSize);  // the menu frees what it holds
  const u32 prompt = game.Object(kPromptSize);
  for (const Prompt& each : prompts) {
    const u32 button = game.String(each.button);
    const u32 label = game.String(each.label);
    game.Call(sub_82210B58, prompt, button, label, 0u);
    game.Call(sub_822113B8, list, prompt);
    game.Call(sub_82364B70, prompt);
    game.FreeString(label);
    game.FreeString(button);
  }
  game.Call(sub_830F1628, Menu(screen), list);
}

void SetDescription(GameCalls& game, u32 screen, std::string_view text) {
  Movie(game, Menu(screen))
      .Set(std::string(kDescription) + ".htmlText",
           std::format("<p align=\"center\"><font face=\"$SPRTSJ_reg\" size=\"16\" "
                       "color=\"#CCCCCC\">{}</font></p>",
                       text));
}

void SelectRow(GameCalls& game, u32 screen, u32 row, bool arrows) {
  const u32 no_description = game.String("");
  game.Call(sub_830EDA40, Menu(screen), row, no_description, u32{arrows}, u32{arrows});
  game.FreeString(no_description);
}

// The game's own sound for changing a setting.
void PlayChangeSound(GameCalls& game) {
  game.Call(sub_82213DD8);
  const u32 bank = game.String("amx/hud");
  const u32 sound = game.String("settings_left_right");
  const u32 player = game.Call(sub_82213CB0);
  game.CallWithNumber(sub_82340908, 1.0, player, bank, sound, 0u, 0u);
  game.FreeString(sound);
  game.FreeString(bank);
  game.Call(sub_82213D08, Load(kSoundPointer) + kSoundLockOffset);
}

}  // namespace moto::options
