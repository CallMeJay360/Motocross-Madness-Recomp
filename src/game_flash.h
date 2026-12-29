// Calls the game's own functions from a hook, and reads and changes its Flash menu
// (hud/scene_main_menu_hud.swf). For the files that add to the game's menus.
//
// Functions and layouts: docs/d3d_map.md, "Help & Options".
#pragma once

#include "generated/default/motocross_funcs.h"

#include <cstring>
#include <initializer_list>
#include <iterator>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <rex/ppc/hook.h>

#include "avatar/xe_compat.h"

namespace moto::flash {

using rex::u32;
using rex::u64;
using rex::u8;

// The Flash menu, an object of the game.
constexpr u32 kMovieOffset = 20;
constexpr u32 kSelectedRowOffset = 36;

// Sizes of the game's objects, rounded up.
constexpr u32 kStringSize = 32;
constexpr u32 kVectorSize = 16;

// A value given to the Flash movie: a type at +4 and the value itself at +8.
constexpr u32 kFlashValueSize = 16;
constexpr u32 kFlashNumber = 3;
constexpr u32 kFlashText = 4;

inline u32 Load(u32 address) { return xe::load_and_swap<u32>(xe::GuestPointer(address)); }
inline void Store(u32 address, u32 value) { xe::store_and_swap(xe::GuestPointer(address), value); }

// The text of one of the game's strings: up to 15 letters inside it, or a pointer.
inline std::string_view Text(u32 string) {
  const u32 length = Load(string + 16);
  const u32 text = Load(string + 20) < 16 ? string : Load(string);
  return {reinterpret_cast<const char*>(xe::GuestPointer(text)), length};
}

// Calls the game's functions from a hook, with room on the game's stack for the
// objects they need. The hook's own registers stay as they were.
class GameCalls {
 public:
  GameCalls(const PPCContext& ctx, u8* base) : ctx_(ctx), base_(base) {
    end_ = ctx.r1.u32;
    ctx_.r1.u32 = (end_ - kRoom) & ~15u;
    next_ = ctx_.r1.u32 + kLinkArea;
    Store(ctx_.r1.u32, end_);
  }

  using Function = void (*)(PPCContext&, u8*);

  // Returns what the function leaves in r3.
  template <typename... Args>
  u32 Call(Function function, Args... args) {
    return CallWithNumber(function, 0.0, args...);
  }

  // For functions that also take a number (f1).
  template <typename... Args>
  u32 CallWithNumber(Function function, double number, Args... args) {
    PPCContext call = ctx_;
    call.f1.f64 = number;
    PPCRegister* const registers[] = {&call.r3, &call.r4, &call.r5, &call.r6, &call.r7};
    static_assert(sizeof...(args) <= std::size(registers));
    size_t i = 0;
    ((registers[i++]->u64 = args), ...);
    function(call, base_);
    return call.r3.u32;
  }

  // Cleared memory for one of the game's objects.
  u32 Object(u32 size) {
    const u32 object = next_;
    next_ += xe::align(size, 16u);
    assert_true(next_ <= end_);
    std::memset(xe::GuestPointer(object), 0, size);
    return object;
  }

  // Gives back the memory of the objects made during its life.
  class Scope {
   public:
    explicit Scope(GameCalls& game) : game_(game), start_(game.next_) {}
    ~Scope() { game_.next_ = start_; }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;

   private:
    GameCalls& game_;
    u32 start_;
  };

  // One of the game's strings. Free it with FreeString unless the game does.
  u32 String(std::string_view text) {
    const u32 string = Object(kStringSize);
    Call(sub_82214730, string, Letters(text));
    return string;
  }
  void FreeString(u32 string) { Call(sub_82239938, string); }

  // Plain text, ended by a zero.
  u32 Letters(std::string_view text) {
    const u32 letters = Object(static_cast<u32>(text.size()) + 1);
    std::memcpy(xe::GuestPointer(letters), text.data(), text.size());
    return letters;
  }

 private:
  static constexpr u32 kRoom = 4096;
  static constexpr u32 kLinkArea = 128;  // where the called functions save registers

  PPCContext ctx_;
  u8* base_;
  u32 end_;
  u32 next_;
};

// Reads and changes the menu's Flash movie. Names are paths inside it.
class Movie {
 public:
  Movie(GameCalls& game, u32 menu) : game_(game), menu_(menu), movie_(Load(menu + kMovieOffset)) {}

  double Number(std::string_view name) {
    const GameCalls::Scope scope(game_);
    const u32 value = game_.Object(kFlashValueSize);
    WithName(name, [&](u32 string) { game_.Call(sub_8233D2B8, movie_, string, value); });
    return Load(value + 4) == kFlashNumber
               ? xe::load_and_swap<double>(xe::GuestPointer(value + 8))
               : 0.0;
  }
  void Set(std::string_view name, double value) {
    const GameCalls::Scope scope(game_);
    WithName(name, [&](u32 string) { game_.CallWithNumber(sub_8233CF90, value, movie_, string); });
  }
  void Set(std::string_view name, std::string_view text) {
    const GameCalls::Scope scope(game_);
    const u32 value = game_.String(text);
    WithName(name, [&](u32 string) { game_.Call(sub_8233D038, movie_, string, value); });
    game_.FreeString(value);
  }
  void Set(std::string_view name, const std::vector<double>& numbers) {
    SetArray(name, kFlashNumber, numbers.size(), [&](u32 value, size_t i) {
      xe::store_and_swap(xe::GuestPointer(value), numbers[i]);
    });
  }
  void Set(std::string_view name, const std::vector<std::string>& texts) {
    SetArray(name, kFlashText, texts.size(),
             [&](u32 value, size_t i) { Store(value, game_.Letters(texts[i])); });
  }
  // Calls a function of the movie, or of a clip in it, with numbers and texts.
  using Argument = std::variant<double, std::string_view>;
  void Invoke(std::string_view name, std::initializer_list<Argument> arguments) {
    const GameCalls::Scope scope(game_);
    const u32 count = static_cast<u32>(arguments.size());
    const u32 values = game_.Object(count * kFlashValueSize);
    u32 value = values;
    for (const Argument& argument : arguments) {
      if (const double* number = std::get_if<double>(&argument)) {
        Store(value + 4, kFlashNumber);
        xe::store_and_swap(xe::GuestPointer(value + 8), *number);
      } else {
        Store(value + 4, kFlashText);
        Store(value + 8, game_.Letters(std::get<std::string_view>(argument)));
      }
      value += kFlashValueSize;
    }
    WithName(name, [&](u32 string) { game_.Call(sub_8233E470, movie_, string, values, count); });
  }

 private:
  template <typename Use>
  void WithName(std::string_view name, Use use) {
    const u32 string = game_.String(name);
    use(string);
    game_.FreeString(string);
  }

  // The game takes the array as a vector, and only reads it.
  template <typename Fill>
  void SetArray(std::string_view name, u32 type, size_t count, Fill fill) {
    const GameCalls::Scope scope(game_);
    const u32 size = static_cast<u32>(count) * kFlashValueSize;
    const u32 values = game_.Object(size);
    for (u32 i = 0; i < count; ++i) {
      Store(values + i * kFlashValueSize + 4, type);
      fill(values + i * kFlashValueSize + 8, i);
    }
    const u32 vector = game_.Object(kVectorSize);
    Store(vector, values);
    Store(vector + 4, values + size);
    WithName(name, [&](u32 string) { game_.Call(sub_826ACBD8, menu_, string, vector); });
  }

  GameCalls& game_;
  u32 menu_;
  u32 movie_;
};

}  // namespace moto::flash
