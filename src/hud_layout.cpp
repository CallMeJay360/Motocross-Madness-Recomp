// HUD layout and opacity. See hud_layout.h.

#include "hud_layout.h"

#include "generated/default/motocross_funcs.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>

#include <rex/ppc/hook.h>

#include "avatar/xe_compat.h"
#include "game_frame.h"

namespace moto {
namespace {

// Where a part goes in Fit to Screen. Clips inside it move along.
struct Part {
  const char* path;
  HudOffset offset;
  bool leads = false;  // the unnamed pieces drawn right after it follow it
};
constexpr HudOffset kTopLeft = {-1, -1}, kTopRight = {1, -1};
constexpr HudOffset kLeft = {-1, 0}, kRight = {1, 0};
constexpr HudOffset kBottomLeft = {-1, 1}, kBottom = {0, 1}, kBottomRight = {1, 1};
constexpr Part kParts[] = {
    {"_level0.INFO.EVENT_HUD.EV_TITLE", kTopLeft},
    {"_level0.INFO.EVENT_HUD.POS_ANIM", kTopLeft},
    {"_level0.INFO.EVENT_HUD.SCORE_ANIM", kTopLeft},
    {"_level0.INFO.EVENT_HUD.CASH_ANIMA", kTopLeft},
    {"_level0.INFO.EVENT_HUD.XP_ANIM", kTopLeft},
    {"_level0.INFO.EVENT_HUD.TIME_ANIM", kTopRight},
    {"_level0.INFO.EVENT_HUD.LAP_ANIM", kTopRight},
    {"_level0.INFO.EVENT_HUD.EXPLO_STATS", kTopRight},  // free roam: skulls and coins
    {"_level0.INFO.PLAYERLIST", kRight},
    {"_level0.INFO.MMP", kBottomLeft},          // minimap
    {"_level0.INFO.BOOSTBAR", kBottom},         // the chain
    {"_level0.INFO.BCHAIN", kBottom},           // its blue flames
    {"_level0.INFO.WARNING", kBottom},          // button hint above the chain
    {"_level0.INFO.SPEED_HUD", kBottomRight},
    {"_level0.INFO.CON_REWARD", kBottomRight},  // slides in from the right
    // Menus. The rest of a menu moves with its panel (see MenuPanel).
    {"_level0.BC_HUD", kRight},               // XP, skill, cash and vehicle class
    {"_level0.BC_HUD.UPCOMING_BOX", kLeft},
    {"_level0.NEWSTICKER", kRight},
    {"_level0.DLC_LINE", kRight},
    // The screens after an event. The boxes in the middle stay there.
    {"_level0.RESULT_TITLE", kLeft},          // the medal
    {"_level0.XP_BAR_BG", kRight},
    {"_level0.BC_STATS", kRight, true},       // skill, cash, vehicle; then the club's logo
    {"_level0.SKILL_TITLE", kRight},          // these drop in over the stats
    {"_level0.CASH_TITLE", kRight},
    {"_level0.BIKE_TITLE", kRight},
    {"_level0.REWARD_TITLE", kRight},
};

// The red edges around the screen after a crash. The crash's texts and scores
// are clips of their own and keep their shape.
constexpr const char* kCrashOverlay = "_level0.BAIL_BG";

// The box behind a menu page's entries. Its frame is made of clips; the top
// corners give its width, which changes from page to page.
constexpr const char* kPanelTopLeft = "_level0.THE_BG.C0";
constexpr const char* kPanelTopRight = "_level0.THE_BG.C1";

// The HUD shown while playing, which opacity applies to: these clips, and those
// whose path goes on from one (a clip inside it, or a numbered one).
constexpr const char* kPlayingHud[] = {
    "_level0.INFO",       // position, time, minimap, speed, boost chain
    "_level0.OBJ_LABEL",  // labels over riders and objects
    "_level0.BAIL_",      // the red edges, texts and scores of a crash
};

constexpr int kFullOpacity = 100;  // percent

std::atomic<int>& Opacity() {
  static std::atomic<int> opacity = kFullOpacity;
  return opacity;
}

bool IsPlayingHud(const char* path) {
  for (const char* part : kPlayingHud) {
    if (std::strncmp(path, part, std::strlen(part)) == 0) return true;
  }
  return false;
}

std::atomic<bool>& FitToScreen() {
  static std::atomic<bool> fit = false;
  return fit;
}

// The clip being drawn on this thread; the HUD and loading screens draw on
// different ones.
thread_local u32 t_clip = 0;
thread_local HudOffset t_offset;
thread_local bool t_fills_screen = false;
thread_local bool t_playing_hud = false;
// The movie being drawn: its outermost clip, and where unlisted parts go.
thread_local u32 t_movie = 0;
thread_local HudOffset t_movie_offset;

// Flash names clips the artist left unnamed instance1, instance2, ...
bool IsUnnamed(const char* path) {
  constexpr char kPrefix[] = "_level0.instance";
  return std::strncmp(path, kPrefix, sizeof(kPrefix) - 1) == 0;
}

// Menu pages move as a whole: narrow panels at the left (main and pause menu)
// go to the screen's left edge, wide ones stay centered. Pages slide from one
// width to the next, so the offset follows the panel's center. The panel draws
// after the art behind it; each frame uses the place found in the last one.
struct MenuPanel {
  u32 movie = 0;  // the outermost clip of the movie with the panel
  HudOffset offset;
  float left = 0.0f, right = 0.0f;  // this frame's, in 1280x720 pixels
  bool seen = false;
};
thread_local MenuPanel t_menu;

float LoadFloat(u32 address) { return xe::load_and_swap<float>(xe::GuestPointer(address)); }

// The x of a clip's origin on the 1280x720 frame, for a child of a top-level
// clip. Places are 2D matrices in twips.
float PanelCornerX(u32 parent, u32 corner) {
  constexpr u32 kScaleX = 68, kX = 76;
  constexpr float kTwipsPerPixel = 20.0f;
  return (LoadFloat(parent + kX) + LoadFloat(parent + kScaleX) * LoadFloat(corner + kX)) /
         kTwipsPerPixel;
}

HudOffset OffsetForPanel(float left, float right) {
  constexpr float kNarrowCenter = 350.0f;  // the pause menu's is at 293
  constexpr float kScreenCenter = kGameFrameWidth / 2.0f;
  const float center = (left + right) / 2;
  return {-std::clamp((kScreenCenter - center) / (kScreenCenter - kNarrowCenter), 0.0f, 1.0f), 0};
}

// The outermost clip of a movie has been drawn.
void FinishMovie(u32 movie) {
  if (t_menu.seen) {
    t_menu.movie = movie;
    t_menu.offset = OffsetForPanel(t_menu.left, t_menu.right);
  } else if (t_menu.movie == movie) {
    t_menu.movie = 0;
  }
  t_menu.seen = false;
}

u32 Load(u32 address) { return address ? xe::load_and_swap<u32>(xe::GuestPointer(address)) : 0; }

// The clip's full path, or null. Clip +148 is its handle, whose +12 is the
// path: a string node that starts with a pointer to the characters.
const char* ClipPath(u32 clip) {
  constexpr u32 kClipHandle = 148;
  constexpr u32 kHandlePath = 12;
  const u32 handle = clip ? Load(clip + kClipHandle) : 0;
  const u32 text = Load(handle ? Load(handle + kHandlePath) : 0);
  return text ? reinterpret_cast<const char*>(xe::GuestPointer(text)) : nullptr;
}

// The dark edges around the screen before an event starts.
constexpr const char* kStartVignette = "_level0.VIG";

std::atomic<bool>& StartVignette() {
  static std::atomic<bool> shown = true;
  return shown;
}

}  // namespace

bool HudFitsScreen() { return FitToScreen().load(std::memory_order_relaxed); }

void SetHudFitsScreen(bool fits) { FitToScreen().store(fits, std::memory_order_relaxed); }

HudOffset CurrentHudOffset() {
  return HudFitsScreen() ? t_offset : HudOffset{};
}

bool CurrentHudClipFillsScreen() { return t_fills_screen; }

int HudOpacity() { return Opacity().load(std::memory_order_relaxed); }

void SetHudOpacity(int percent) { Opacity().store(percent, std::memory_order_relaxed); }

bool StartVignetteShown() { return StartVignette().load(std::memory_order_relaxed); }

void SetStartVignetteShown(bool shown) {
  StartVignette().store(shown, std::memory_order_relaxed);
}

float CurrentHudClipOpacity() {
  return t_playing_hud ? float(HudOpacity()) / kFullOpacity : 1.0f;
}

}  // namespace moto

// Draws one Flash clip (r3) and the clips inside it, which come back here.
REX_HOOK_RAW(sub_824AD170) {
  using namespace moto;
  const char* path = ClipPath(ctx.r3.u32);
  const bool playing_hud = path && IsPlayingHud(path);
  if (playing_hud && HudOpacity() == 0) return;
  if (path && !StartVignetteShown() && std::strcmp(path, kStartVignette) == 0) return;
  const u32 outer_clip = t_clip;
  t_clip = ctx.r3.u32;
  if (!outer_clip) {
    t_movie = t_clip;
    t_movie_offset = t_clip == t_menu.movie ? t_menu.offset : HudOffset{};
    t_offset = t_movie_offset;
  }
  HudOffset outer_offset = t_offset;
  const bool outer_fills_screen = t_fills_screen;
  const bool outer_playing_hud = t_playing_hud;
  if (playing_hud) t_playing_hud = true;
  if (path) {
    // A movie's named parts don't follow the part before them.
    if (outer_clip == t_movie && !IsUnnamed(path)) outer_offset = t_offset = t_movie_offset;
    for (const Part& part : kParts) {
      if (std::strcmp(path, part.path) != 0) continue;
      t_offset = part.offset;
      if (part.leads) outer_offset = part.offset;
    }
    if (std::strcmp(path, kCrashOverlay) == 0) t_fills_screen = true;
    if (std::strcmp(path, kPanelTopLeft) == 0) t_menu.left = PanelCornerX(outer_clip, t_clip);
    if (std::strcmp(path, kPanelTopRight) == 0) {
      t_menu.right = PanelCornerX(outer_clip, t_clip);
      t_menu.seen = true;
    }
  }
  __imp__sub_824AD170(ctx, base);
  if (!outer_clip) FinishMovie(t_clip);
  t_clip = outer_clip;
  t_offset = outer_offset;
  t_fills_screen = outer_fills_screen;
  t_playing_hud = outer_playing_hud;
}
