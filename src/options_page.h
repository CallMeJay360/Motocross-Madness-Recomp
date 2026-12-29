// Pages of our own on the game's Help & Options screen: its layout, and how its Flash
// menu is given rows and a description. For recomp_settings_menu.cpp and
// profiles_menu.cpp.
//
// Layout and functions: docs/d3d_map.md, "Help & Options".
#pragma once

#include <functional>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

#include "game_flash.h"

namespace moto::options {

using rex::u32;

// The Help & Options screen.
constexpr u32 kPageOffset = 60;
constexpr u32 kMenuOffset = 96;      // the Flash menu
constexpr u32 kEntriesOffset = 100;  // vector: first, end
constexpr u32 kPageList = 0;         // the list of entries itself
constexpr u32 kPageSettings = 3;
constexpr u32 kPageUnknown = 5;      // the game uses 0-4

enum class RowType : u32 { kEntry = 0, kSlider = 1, kChoice = 5 };

// The rows of a page, in the form the Flash menu takes.
class Rows {
 public:
  explicit Rows(flash::GameCalls& game);
  ~Rows();
  Rows(const Rows&) = delete;
  Rows& operator=(const Rows&) = delete;

  void Add(std::string_view name, RowType type);
  u32 vector() const { return vector_; }

 private:
  flash::GameCalls& game_;
  u32 vector_;
  u32 row_;
};

inline u32 Menu(u32 screen) { return flash::Load(screen + kMenuOffset); }
inline u32 SelectedRow(u32 screen) { return flash::Load(Menu(screen) + flash::kSelectedRowOffset); }

// Keeps where the game has its line of text under the rows, before the first of our
// pages is shown, and puts it back as the last one closes.
void KeepGameText(flash::GameCalls& game, u32 screen);
void RestoreGameText(flash::GameCalls& game, u32 screen);

// For a page with more rows than the screen holds. All rows are built; this shows those
// around the selected one and moves them up or down, without building the page again.
class ScrollingRows {
 public:
  // After ShowRows: keeps the height of |shown| rows, out of |count|.
  void Start(flash::GameCalls& game, u32 screen, u32 count, u32 shown);
  // Brings the selected row into view.
  void Follow(flash::GameCalls& game, u32 screen);

 private:
  u32 LastShownFrom(u32 first) const;

  std::vector<double> tops_;  // of each row as built, then the last one's bottom
  double height_ = 0;
  u32 first_ = 0;
};

// Shows a page: its rows with a description under them, one row selected, and the
// button prompts. with_values: the rows can be changed with left and right, and Y
// asks to reset them; give their values to the movie first.
void ShowRows(flash::GameCalls& game, u32 screen, std::string_view title,
              std::string_view heading, const std::function<void(Rows&)>& add_rows, u32 selected,
              bool with_values);
// A button prompt at the bottom of the screen: "A", "B", "X" or "Y", and the game's
// name for what it does, or plain words.
struct Prompt {
  std::string_view button, label;
};
// Replaces the prompts.
void SetPrompts(flash::GameCalls& game, u32 screen, std::initializer_list<Prompt> prompts);
void SetDescription(flash::GameCalls& game, u32 screen, std::string_view text);
void SelectRow(flash::GameCalls& game, u32 screen, u32 row, bool arrows);
// Darkens a row's name, for one that can't be had. The movie gives every name its normal
// color again each time another row is selected.
void DimRow(flash::GameCalls& game, u32 flash_menu, u32 row, bool selected);
// The game's own sound for changing a setting.
void PlayChangeSound(flash::GameCalls& game);

}  // namespace moto::options
