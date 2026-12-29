#include "native/draw_match.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <unordered_set>

#include "avatar/xe_compat.h"
#include "native/parallel.h"

namespace moto::native {
namespace {

// Bones are found by an 8-bit number in each vertex.
constexpr uint32_t kMostBones = 256;
constexpr uint32_t kBoneBytes = 3 * 4 * sizeof(float);

struct DrawRef {
  const SceneChunk* chunk;
  const SceneDraw* draw;
  EarlierConstants* result;  // current frame only
  std::array<float, 3> place = {};  // in the world, see PlaceOf
  // Frame before only: how far it should move until now, if known: on as it moved since
  // the one before that.
  std::optional<std::array<float, 3>> moved = {};
  // Current frame only: something that didn't move was at its exact place before.
  bool was_there = false;

  const float* Vertex() const {
    return &chunk->vertex_constants[size_t(draw->first_constant) * kVertexConstantCount];
  }
  const float* Pixel() const {
    return &chunk->pixel_constants[size_t(draw->first_constant) * kPixelConstantCount];
  }
};

using Groups = std::unordered_map<uint64_t, std::vector<DrawRef>>;

float Distance(const std::array<float, 3>& a, const std::array<float, 3>& b) {
  return std::hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]);
}

uint64_t Mix(uint64_t hash, uint64_t value) {
  return (hash ^ value) * 0x9E3779B97F4A7C15ull + (hash >> 29);
}

// The same shaders in the same pass.
uint64_t EffectKey(const SceneChunk& chunk, const SceneDraw& draw) {
  uint64_t key = Mix(draw.vertex_shader, draw.pixel_shader);
  key = Mix(key, chunk.resolve.destination);
  return Mix(key, chunk.layouts[draw.layout].hash);
}

// The same vertex shader in the same pass.
uint64_t ShaderKey(const SceneChunk& chunk, const SceneDraw& draw) {
  return Mix(draw.vertex_shader, chunk.resolve.destination);
}

// The same vertices and indices, any part of them.
uint64_t BufferKey(const SceneChunk& chunk, const SceneDraw& draw) {
  return Mix(Mix(EffectKey(chunk, draw), draw.vertex_address), draw.index_address);
}

// The same part of the same mesh, too.
uint64_t MeshKey(const SceneChunk& chunk, const SceneDraw& draw) {
  uint64_t key = Mix(EffectKey(chunk, draw), draw.vertex_address);
  key = Mix(key, draw.index_address);
  key = Mix(key, uint64_t(draw.start_index) << 32 | draw.index_count);
  return Mix(key, uint32_t(draw.base_vertex));
}

// Affine transforms for column vectors, as the game's shaders use them: rows of
// a 3x3 matrix, each followed by its part of the position. In double precision,
// as world positions are large.
struct Transform {
  double m[4][4];

  static Transform From(const float* registers, int rows) {
    Transform t = {{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}}};
    for (int i = 0; i < rows * 4; ++i) t.m[i / 4][i % 4] = registers[i];
    return t;
  }
  Transform operator*(const Transform& other) const {
    Transform t = {};
    for (int r = 0; r < 4; ++r) {
      for (int c = 0; c < 4; ++c) {
        for (int i = 0; i < 4; ++i) t.m[r][c] += m[r][i] * other.m[i][c];
      }
    }
    return t;
  }
  // Affine only. False for a flattened mesh.
  bool Invert(Transform& out) const {
    const auto minor = [this](int r, int c) {
      const int r1 = (r + 1) % 3, r2 = (r + 2) % 3, c1 = (c + 1) % 3, c2 = (c + 2) % 3;
      return m[r1][c1] * m[r2][c2] - m[r1][c2] * m[r2][c1];
    };
    const double determinant = m[0][0] * minor(0, 0) + m[0][1] * minor(0, 1) + m[0][2] * minor(0, 2);
    if (!(std::abs(determinant) > 1e-12)) return false;
    out = {{{0, 0, 0, 0}, {0, 0, 0, 0}, {0, 0, 0, 0}, {0, 0, 0, 1}}};
    for (int r = 0; r < 3; ++r) {
      for (int c = 0; c < 3; ++c) out.m[r][c] = minor(c, r) / determinant;
      for (int i = 0; i < 3; ++i) out.m[r][3] -= out.m[r][i] * m[i][3];
    }
    return true;
  }
  double Apply(int row, const double point[3]) const {
    return m[row][0] * point[0] + m[row][1] * point[1] + m[row][2] * point[2] + m[row][3];
  }
};

// The middle of a mesh's vertices. False if they aren't plain floats.
bool MeshCenter(const SceneChunk& chunk, const SceneDraw& draw, double center[3]) {
  constexpr uint32_t kThreeFloats = 57;  // Xenos vertex format
  constexpr uint32_t kSwap32 = 2;        // Xenos endian mode
  const auto& elements = chunk.layouts[draw.layout].elements;
  const auto position = std::find_if(elements.begin(), elements.end(), [](const VertexElement& e) {
    return e.usage == 0 && e.usage_index == 0;
  });
  if (position == elements.end() || (position->type & 0x3F) != kThreeFloats ||
      draw.vertex_endian != kSwap32 || draw.vertex_stride < position->offset + 12u) {
    return false;
  }
  const uint8_t* vertices =
      xe::guest_address_space().TranslatePhysical<const uint8_t*>(draw.vertex_address);
  const uint32_t count = draw.vertex_size / draw.vertex_stride;
  if (!vertices || !count) return false;
  for (int axis = 0; axis < 3; ++axis) {
    float low = std::numeric_limits<float>::max(), high = std::numeric_limits<float>::lowest();
    for (uint32_t i = 0; i < count; ++i) {
      const float value = xe::load_and_swap<float>(vertices + size_t(i) * draw.vertex_stride +
                                                   position->offset + axis * 4);
      low = std::min(low, value);
      high = std::max(high, value);
    }
    center[axis] = (double(low) + high) / 2;
  }
  return true;
}

// Whether a matrix takes positions in the world to this camera's screen: its
// last row is then the distance ahead of the camera.
bool FromWorld(const Transform& screen, const SceneCamera& camera) {
  const float *back = camera.world + 8, *position = camera.world + 12;
  const double* row = screen.m[3];
  const double sign = row[0] * back[0] + row[1] * back[1] + row[2] * back[2];
  double offset = 0;
  for (int i = 0; i < 3; ++i) {
    if (!(std::abs(row[i] - sign * back[i]) < 0.01)) return false;
    offset -= sign * back[i] * position[i];
  }
  return std::abs(sign) > 0.5 && std::abs(row[3] - offset) < 0.5;
}

// Most of the game's shaders place a mesh in the world with ModelMatrix, and
// their ModelViewProjectionMatrix is only the camera's. In others it's what the
// name says.
bool ScreenMatrixHasPlace(const DrawRef& draw, const ShaderContainer& shader) {
  if (shader.model_matrix < 0 || shader.screen_matrix < 0) return false;
  const Transform screen = Transform::From(draw.Vertex() + shader.screen_matrix * 4, 4);
  Transform inverse;
  if (FromWorld(screen, draw.chunk->camera) ||
      !Transform::From(draw.Vertex() + shader.model_matrix * 4, 3).Invert(inverse)) {
    return false;
  }
  return FromWorld(screen * inverse, draw.chunk->camera);
}

// Fills in how the mesh turned, if it did by enough to matter.
void FindTurn(const DrawRef& now, const ShaderContainer& shader, EarlierConstants& out) {
  if (shader.model_matrix < 0) return;
  const size_t model = size_t(shader.model_matrix) * 4;
  Transform inverse;
  if (!Transform::From(out.vertex + model, 3).Invert(inverse)) return;
  const Transform change = inverse * Transform::From(now.Vertex() + model, 3);
  const auto& r = change.m;
  // Only turned: a mesh that also changes shape is blended as it is.
  for (int a = 0; a < 3; ++a) {
    for (int b = a; b < 3; ++b) {
      const double dot = r[0][a] * r[0][b] + r[1][a] * r[1][b] + r[2][a] * r[2][b];
      if (!(std::abs(dot - (a == b ? 1.0 : 0.0)) < 0.02)) return;
    }
  }
  constexpr double kLeastTurn = 0.2;  // radians; below it a mesh shrinks by under 0.5%
  if (r[0][0] + r[1][1] + r[2][2] > 1.0 + 2.0 * std::cos(kLeastTurn)) return;
  if (!MeshCenter(*now.chunk, *now.draw, out.center)) return;

  const double size[4] = {1 + r[0][0] - r[1][1] - r[2][2], 1 - r[0][0] + r[1][1] - r[2][2],
                          1 - r[0][0] - r[1][1] + r[2][2], 1 + r[0][0] + r[1][1] + r[2][2]};
  double* q = out.turn;
  for (int i = 0; i < 4; ++i) q[i] = std::sqrt(std::max(size[i], 0.0)) / 2;
  // Signs, relative to the largest part.
  const double products[4][4] = {
      {1, r[0][1] + r[1][0], r[0][2] + r[2][0], r[2][1] - r[1][2]},
      {r[0][1] + r[1][0], 1, r[1][2] + r[2][1], r[0][2] - r[2][0]},
      {r[0][2] + r[2][0], r[1][2] + r[2][1], 1, r[1][0] - r[0][1]},
      {r[2][1] - r[1][2], r[0][2] - r[2][0], r[1][0] - r[0][1], 1}};
  const int largest = int(std::max_element(size, size + 4) - size);
  for (int i = 0; i < 4; ++i) q[i] = std::copysign(q[i], products[largest][i]);
  if (q[3] < 0) {  // the shorter way around
    for (int i = 0; i < 4; ++i) q[i] = -q[i];
  }
  out.turns = true;
  out.model_matrix = shader.model_matrix;
  out.screen_matrix = ScreenMatrixHasPlace(now, shader) ? shader.screen_matrix : -1;
}

// amount of the way through a turn.
Transform PartOfTurn(const double turn[4], double amount) {
  const double length = std::sqrt(turn[0] * turn[0] + turn[1] * turn[1] + turn[2] * turn[2]);
  const double half_angle = std::atan2(length, turn[3]) * amount;
  const double scale = std::sin(half_angle) / length;
  const double x = turn[0] * scale, y = turn[1] * scale, z = turn[2] * scale;
  const double w = std::cos(half_angle);
  return {{{1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w), 0},
           {2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w), 0},
           {2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y), 0},
           {0, 0, 0, 1}}};
}

using Shaders = std::unordered_map<uint64_t, ShaderContainer>;

const ShaderContainer& VertexShaderOf(const DrawRef& draw, const Shaders& shaders) {
  static const ShaderContainer kUnknown;
  const auto it = shaders.find(draw.draw->vertex_shader);
  return it != shaders.end() ? it->second : kUnknown;
}

// MeshCenter, looked up: there are a thousand meshes in a frame, and few of them change.
// All zero, the mesh's own origin, if it can't be told.
std::array<double, 3> KnownMeshCenter(const SceneChunk& chunk, const SceneDraw& draw) {
  struct Known {
    std::array<uint32_t, 3> sample;  // to notice when other vertices come to the same address
    std::array<double, 3> center;
  };
  thread_local std::unordered_map<uint64_t, Known> known;
  const uint8_t* vertices =
      xe::guest_address_space().TranslatePhysical<const uint8_t*>(draw.vertex_address);
  if (!vertices || draw.vertex_size < sizeof(uint32_t)) return {};
  std::array<uint32_t, 3> sample;
  const uint32_t last = (draw.vertex_size - uint32_t(sizeof(uint32_t))) & ~3u;
  const uint32_t offsets[] = {0, (last / 2) & ~3u, last};
  for (int i = 0; i < 3; ++i) std::memcpy(&sample[i], vertices + offsets[i], sizeof(uint32_t));

  constexpr size_t kMostKnown = 16384;
  if (known.size() > kMostKnown) known.clear();
  const uint64_t key = Mix(uint64_t(draw.vertex_address) << 32 | draw.vertex_size,
                           chunk.layouts[draw.layout].hash);
  const auto [it, added] = known.try_emplace(key);
  if (added || it->second.sample != sample) {
    it->second = {sample, {}};
    double center[3];
    if (MeshCenter(chunk, draw, center)) it->second.center = std::to_array(center);
  }
  return it->second.center;
}

// Where a mesh is in the world: its middle. Not its origin, which circles around the hub
// in the bikes' wheels. For a rider it's in the bones: the first one stands for all.
std::array<float, 3> PlaceOf(const SceneChunk& chunk, const SceneDraw& draw,
                             const ShaderContainer& shader) {
  if (shader.model_matrix < 0) return {};
  const float* model = &chunk.vertex_constants[size_t(draw.first_constant) * kVertexConstantCount +
                                               size_t(shader.model_matrix) * 4];
  std::array<double, 3> center;
  if (draw.bone_floats >= 12) {
    const float* bone = &chunk.bones[draw.first_bone];
    center = {bone[3], bone[7], bone[11]};
  } else {
    center = KnownMeshCenter(chunk, draw);
  }
  const Transform to_world = Transform::From(model, 3);
  std::array<float, 3> place;
  for (int axis = 0; axis < 3; ++axis) place[axis] = float(to_world.Apply(axis, center.data()));
  return place;
}

// Whether two draws can be the same object: nothing gets further from where it should be.
// Two single trees of one kind aren't, when one leaves view as another comes in.
bool Near(const DrawRef& now, const DrawRef& before, const ShaderContainer& shader) {
  if (shader.model_matrix < 0 || shader.screen_matrix < 0) return true;  // no place in the world
  constexpr float kFarthest = 5.0f;  // meters
  std::array<float, 3> expected = before.place;
  if (before.moved) {
    for (int axis = 0; axis < 3; ++axis) expected[axis] += (*before.moved)[axis];
  }
  return Distance(now.place, expected) < kFarthest;
}

// Identifies the exact place a mesh was put at, 0 if it isn't placed by a matrix
// of its own.
uint64_t PlaceKey(const DrawRef& draw, const ShaderContainer& shader) {
  if (shader.model_matrix < 0 || shader.screen_matrix < 0) return 0;
  const float* model = draw.Vertex() + shader.model_matrix * 4;
  uint64_t place = 1;
  for (const int i : {3, 7, 11}) {
    uint32_t bits;
    std::memcpy(&bits, &model[i], sizeof(bits));
    place = Mix(place, bits);
  }
  return place;
}

// Whether the two can't be one object, though they have the same mesh. When two
// rocks next to each other change their level of detail at once, one can get the
// mesh the other had. Paired, it would slide over from there. The same goes for two
// bikes riding side by side.
bool OtherCopy(const DrawRef& now, const DrawRef& before, const ShaderContainer& shader) {
  if (shader.model_matrix < 0 || now.draw->bone_floats) return false;  // riders: bones place them
  const std::array<float, 3>&from = before.place, &to = now.place;
  const float moved[3] = {to[0] - from[0], to[1] - from[1], to[2] - from[2]};
  if (std::hypot(moved[0], moved[1], moved[2]) == 0.0f) return false;
  if (now.was_there) return true;
  if (!before.moved) return false;
  constexpr float kMostChange = 1.0f;  // meters a frame, from one frame to the next
  const auto& last = *before.moved;
  return std::hypot(moved[0] - last[0], moved[1] - last[1], moved[2] - last[2]) > kMostChange;
}

// Whether a paired mesh moved or changed shape in the world.
bool Moves(const DrawRef& now, const EarlierConstants& earlier, const ShaderContainer& shader) {
  if (earlier.bones && std::memcmp(&now.chunk->bones[now.draw->first_bone], earlier.bones,
                                   now.draw->bone_floats * sizeof(float)) != 0) {
    return true;
  }
  if (shader.model_matrix < 0) {
    // Its screen matrix holds everything: if that isn't just the camera's, there's
    // no telling the mesh's part from it.
    return shader.screen_matrix >= 0 &&
           !FromWorld(Transform::From(now.Vertex() + shader.screen_matrix * 4, 4),
                      now.chunk->camera);
  }
  const auto changed = [&](int first, int floats) {
    return std::memcmp(now.Vertex() + first * 4, earlier.vertex + first * 4,
                       floats * sizeof(float)) != 0;
  };
  if (changed(shader.model_matrix, 12)) return true;
  return std::any_of(shader.bending.begin(), shader.bending.end(),
                     [&](int constant) { return changed(constant, 4); });
}

// The spectators' poses are the rows of a texture, one after the other in time. When a
// cheer starts over or another one begins, the row jumps. Blended, it would run through all
// the poses in between, and the spectator would twitch: they take the new pose at once.
void KeepNewPose(const DrawRef& now, const ShaderContainer& shader) {
  if (shader.pose_row < 0) return;
  constexpr uint32_t kPoseTexture = 16;  // slot
  constexpr float kMostRows = 4.0f;      // a game frame, when a cheer goes on
  const uint32_t rows = ((now.draw->fetch_constants[kPoseTexture][2] >> 13) & 0x1FFF) + 1;
  const size_t row = size_t(shader.pose_row) * 4 + 1;
  const float step = (now.Vertex()[row] - now.result->vertex[row]) * float(rows);
  if (step >= 0.0f && step <= kMostRows) return;
  auto constants = std::make_shared<std::vector<float>>(
      now.result->vertex, now.result->vertex + kVertexConstantCount);
  (*constants)[row] = now.Vertex()[row];
  now.result->vertex = constants->data();
  now.result->new_pose = std::move(constants);
}

void Match(const DrawRef& now, const DrawRef& before, const Shaders& shaders,
           std::vector<Motion>& motions) {
  const ShaderContainer& shader = VertexShaderOf(now, shaders);
  if (shader.ground_tile >= 0) return;  // see MatchShared
  if (!Near(now, before, shader)) return;
  if (OtherCopy(now, before, shader)) return;
  now.result->vertex = before.Vertex();
  now.result->pixel = before.Pixel();
  if (now.draw->bone_floats && now.draw->bone_floats == before.draw->bone_floats) {
    now.result->bones = &before.chunk->bones[before.draw->first_bone];
  }
  KeepNewPose(now, shader);
  FindTurn(now, shader, *now.result);
  now.result->moves = Moves(now, *now.result, shader);
  const size_t model = size_t(std::max(shader.model_matrix, 0)) * 4;
  if (shader.model_matrix < 0 || shader.screen_matrix < 0) return;
  Motion motion;
  for (int axis = 0; axis < 3; ++axis) {
    motion.place[axis] = before.place[axis];
    motion.moved[axis] = now.place[axis] - before.place[axis];
  }
  now.result->moved = std::to_array(motion.moved);
  constexpr float kStill = 0.01f;
  if (std::hypot(motion.moved[0], motion.moved[1], motion.moved[2]) > kStill) {
    motions.push_back(motion);
  }
}

// Gives constants of a draw that holds only the camera in its screen matrix the
// camera of the frame before. Without it, the mesh would jump along with the
// camera in the pictures between.
void SeeFromBefore(const DrawRef& now, const SceneChunk& before, const Shaders& shaders,
                   std::vector<float>& constants) {
  const size_t screen = size_t(VertexShaderOf(now, shaders).screen_matrix) * 4;
  if (!FromWorld(Transform::From(now.Vertex() + screen, 4), now.chunk->camera)) return;
  const int camera_draw = FindCameraDraw(before, shaders);
  if (camera_draw < 0) return;
  const DrawRef seen{&before, &before.draws[camera_draw], nullptr};
  std::copy_n(seen.Vertex() + VertexShaderOf(seen, shaders).screen_matrix * 4, 16,
              constants.begin() + screen);
}

// Clears equal[i] where the draws' constants i aren't all the same. One draw after the
// other, as each one's constants take 4 KB: the other way around, every comparison would
// wait for memory.
void KeepEqual(const std::vector<DrawRef>& draws, const float* (DrawRef::*constants)() const,
               uint32_t count, uint32_t* equal) {
  const float* first = (draws[0].*constants)();
  for (size_t d = 1; d < draws.size(); ++d) {
    const float* other = (draws[d].*constants)();
    for (uint32_t i = 0; i < count; ++i) equal[i] &= uint32_t(other[i] == first[i]);
  }
}

// For draws without an earlier self (they came into view, or are particles made
// anew): blends what all draws of an effect have in common, which is the camera
// and the light. Without it they'd be ahead of everything around them.
//
// The ground is always drawn this way. Its tiles stand still, but the game
// reuses their buffers and gives them other pieces of texture as it streams, so
// nothing else of a tile may be blended.
void MatchShared(const std::vector<DrawRef>& now, const std::vector<DrawRef>& before,
                 bool same_effect, const Shaders& shaders) {
  constexpr uint32_t kCount = kVertexConstantCount + kPixelConstantCount;
  const auto constant = [](const DrawRef& draw, uint32_t i) {
    return i < kVertexConstantCount ? draw.Vertex()[i] : draw.Pixel()[i - kVertexConstantCount];
  };
  const ShaderContainer& shader = VertexShaderOf(now[0], shaders);  // of all of them
  const auto in_matrix = [](uint32_t i, int matrix, uint32_t floats) {
    return matrix >= 0 && i - uint32_t(matrix) * 4 < floats;
  };
  std::vector<uint32_t> shared(kCount, true);
  if (shader.ground_tile >= 0) {
    for (uint32_t i = 0; i < kCount; ++i) {
      shared[i] = in_matrix(i, shader.screen_matrix, 16) || in_matrix(i, shader.shadow_matrices, 16);
    }
  } else {
    for (const std::vector<DrawRef>* draws : {&now, &before}) {
      KeepEqual(*draws, &DrawRef::Vertex, kVertexConstantCount, shared.data());
      if (same_effect) {
        KeepEqual(*draws, &DrawRef::Pixel, kPixelConstantCount, &shared[kVertexConstantCount]);
      }
    }
    if (!same_effect) {  // another pixel shader's
      std::fill(shared.begin() + kVertexConstantCount, shared.end(), 0);
    }
  }
  for (const DrawRef& draw : now) {
    if (draw.result->vertex) continue;
    const bool near = Near(draw, before[0], shader) && !OtherCopy(draw, before[0], shader);
    auto own = std::make_shared<std::vector<float>>(kCount);
    for (uint32_t i = 0; i < kCount; ++i) {
      const bool blend = shared[i] && (near || !in_matrix(i, shader.model_matrix, 12));
      (*own)[i] = constant(blend ? before[0] : draw, i);
    }
    if (ScreenMatrixHasPlace(draw, shader)) {
      // This mesh, seen by the camera of the frame before.
      const size_t model = size_t(shader.model_matrix) * 4, screen = size_t(shader.screen_matrix) * 4;
      Transform inverse;
      if (!Transform::From(before[0].Vertex() + model, 3).Invert(inverse)) continue;
      const Transform seen = Transform::From(before[0].Vertex() + screen, 4) * inverse *
                             Transform::From(draw.Vertex() + model, 3);
      for (int i = 0; i < 16; ++i) (*own)[screen + i] = float(seen.m[i / 4][i % 4]);
      std::copy_n(draw.Vertex() + model, 12, own->begin() + model);
    }
    if (shader.model_matrix >= 0 && shader.screen_matrix >= 0) {
      SeeFromBefore(draw, *before[0].chunk, shaders, *own);
    }
    draw.result->vertex = own->data();
    draw.result->pixel = own->data() + kVertexConstantCount;
    draw.result->own = std::move(own);
  }
}

// A part of a bike that changed its level of detail has no earlier self, as it's another
// mesh now. Left where it is now, it would be ahead of the rest of the bike in the pictures
// between. It moves on like whatever moved to its place.
void MoveWithSurroundings(const DrawRef& now, const std::vector<DrawRef>& moving_before,
                          const Shaders& shaders) {
  const ShaderContainer& shader = VertexShaderOf(now, shaders);
  if (shader.model_matrix < 0 || shader.screen_matrix < 0 || shader.ground_tile >= 0 ||
      now.draw->bone_floats || now.was_there) {
    return;
  }
  float nearest = 0.5f;  // meters
  const DrawRef* same = nullptr;
  for (const DrawRef& before : moving_before) {
    std::array<float, 3> expected = before.place;
    for (int axis = 0; axis < 3; ++axis) expected[axis] += (*before.moved)[axis];
    const float distance = Distance(now.place, expected);
    if (distance < nearest) nearest = distance, same = &before;
  }
  if (!same) return;

  auto own = std::make_shared<std::vector<float>>(*now.result->own);
  const size_t model = size_t(shader.model_matrix) * 4, screen = size_t(shader.screen_matrix) * 4;
  const Transform place = Transform::From(now.Vertex() + model, 3);
  Transform earlier = place;
  for (int axis = 0; axis < 3; ++axis) {
    earlier.m[axis][3] -= (*same->moved)[axis];
    (*own)[model + axis * 4 + 3] = float(earlier.m[axis][3]);
  }
  Transform inverse;
  if (ScreenMatrixHasPlace(now, shader) && place.Invert(inverse)) {
    const Transform seen = Transform::From(own->data() + screen, 4) * inverse * earlier;
    for (int i = 0; i < 16; ++i) (*own)[screen + i] = float(seen.m[i / 4][i % 4]);
  }
  now.result->vertex = own->data();
  now.result->pixel = own->data() + kVertexConstantCount;
  now.result->own = std::move(own);
  now.result->moved = same->moved;
  now.result->moves = true;
}

bool PlacedInWorld(const ShaderContainer& shader) {
  return shader.screen_matrix >= 0 && shader.model_matrix >= 0;
}

// The constants that tell the copies of a mesh in one frame apart, for MatchCopies. Of
// those that place it, only its place in the world if the shader has it: when the camera
// turns, everything on the screen can move further than from one copy to the next.
std::vector<uint32_t> TellingConstants(const std::vector<DrawRef>& copies,
                                       const ShaderContainer& shader) {
  const uint32_t model = uint32_t(shader.model_matrix) * 4;
  const uint32_t screen = uint32_t(shader.screen_matrix) * 4;
  const bool has_screen = shader.screen_matrix >= 0;
  const bool in_world = PlacedInWorld(shader);
  std::vector<uint32_t> equal(kVertexConstantCount, true), telling;
  KeepEqual(copies, &DrawRef::Vertex, kVertexConstantCount, equal.data());
  for (uint32_t i = 0; i < kVertexConstantCount; ++i) {
    if (in_world ? i - model >= 12 : has_screen && i - screen < 16) continue;
    if (!equal[i]) telling.push_back(i);
  }
  return telling;
}

// Copies of one mesh (trees, props): pairs each with the nearest one before. The draw
// order can't be trusted, as copies come into and leave view.
void MatchCopies(const std::vector<DrawRef>& now, const std::vector<DrawRef>& before,
                 const std::vector<uint32_t>& telling, const Shaders& shaders,
                 std::vector<Motion>& motions) {
  const bool in_world = PlacedInWorld(VertexShaderOf(now[0], shaders));
  if (telling.empty() && !(in_world && now[0].draw->bone_floats)) {  // several times in one place
    for (size_t i = 0; i < std::min(now.size(), before.size()); ++i) {
      Match(now[i], before[i], shaders, motions);
    }
    return;
  }
  // Things move on like in the frame before. In one game frame a fast wheel gets to where
  // the other one was. If that isn't known, how what is around the copy moved can tell: a
  // bike's frame about its wheels.
  std::vector<const Motion*> around(before.size(), nullptr);
  if (in_world) {
    for (size_t b = 0; b < before.size(); ++b) {
      if (before[b].moved) continue;
      float nearest = 2.0f;  // meters
      for (const Motion& motion : motions) {
        const float apart = Distance(std::to_array(motion.place), before[b].place);
        if (apart < nearest) nearest = apart, around[b] = &motion;
      }
    }
  }
  // needed: below this it makes a difference; further ones may come out too small.
  const auto distance = [&](size_t n, size_t b, float needed) {
    float place = 0.0f;
    if (in_world) {
      float stayed = 0.0f, followed = 0.0f;
      for (int axis = 0; axis < 3; ++axis) {
        const float d = now[n].place[axis] - before[b].place[axis];
        const float expected = before[b].moved ? (*before[b].moved)[axis]
                               : around[b]   ? around[b]->moved[axis]
                                             : 0.0f;
        const float rest = d - expected;
        stayed += d * d;
        followed += rest * rest;
      }
      constexpr float kDoubt = 0.2f * 0.2f;  // something still next to a passing bike
      const bool doubt = !before[b].moved && around[b];
      place = doubt ? std::min(stayed + kDoubt, followed) : followed;
      if (place >= needed) return place;
    }
    const float *x = now[n].Vertex(), *y = before[b].Vertex();
    float sum = 0.0f;
    for (const uint32_t i : telling) sum += (x[i] - y[i]) * (x[i] - y[i]);
    // Which way it faces only tells copies in one place apart: wheels spin.
    constexpr float kFacing = 1e-4f;
    if (in_world) sum = place + sum * kFacing;
    return std::isfinite(sum) ? sum : std::numeric_limits<float>::max();
  };
  constexpr size_t kNone = SIZE_MAX;
  std::vector<size_t> nearest_before(now.size(), kNone), nearest_now(before.size(), kNone);
  std::vector<float> best_before(now.size(), std::numeric_limits<float>::max());
  std::vector<float> best_now(before.size(), std::numeric_limits<float>::max());
  for (size_t n = 0; n < now.size(); ++n) {
    for (size_t b = 0; b < before.size(); ++b) {
      const float d = distance(n, b, std::max(best_before[n], best_now[b]));
      if (d < best_before[n]) best_before[n] = d, nearest_before[n] = b;
      if (d < best_now[b]) best_now[b] = d, nearest_now[b] = n;
    }
  }
  // Only where both agree: a copy that just appeared has no earlier self.
  for (size_t n = 0; n < now.size(); ++n) {
    const size_t b = nearest_before[n];
    if (b != kNone && nearest_now[b] == n) Match(now[n], before[b], shaders, motions);
  }
}

}  // namespace

std::vector<std::vector<EarlierConstants>> MatchDraws(
    std::span<const SceneChunk* const> previous,
    std::span<const std::vector<EarlierConstants>* const> previous_earlier,
    std::span<const SceneChunk* const> current, const Shaders& shaders, std::vector<Motion>& motions) {
  std::vector<std::vector<EarlierConstants>> result(current.size());
  for (size_t c = 0; c < current.size(); ++c) {
    for (const SceneDraw& draw : current[c]->draws) {
      const ShaderContainer& shader = VertexShaderOf({current[c], &draw, nullptr}, shaders);
      result[c].emplace_back().place = PlaceOf(*current[c], draw, shader);
    }
  }
  // After an update that took too long, the next one covers more time, and everything moves
  // further in it. Without this, all bikes would be taken for others then, and jump.
  float longer = 1.0f;
  if (!previous.empty() && !current.empty() && previous.back()->update_time > 0.0f) {
    longer = current.back()->update_time / previous.back()->update_time;
  }
  const auto ref_before = [&, longer](size_t c, size_t i) {
    const std::vector<EarlierConstants>& earlier = *previous_earlier[c];
    DrawRef ref{previous[c], &previous[c]->draws[i], nullptr};
    if (i < earlier.size()) {
      ref.place = earlier[i].place;
      ref.moved = earlier[i].moved;
      if (ref.moved) {
        for (float& axis : *ref.moved) axis *= longer;
      }
    } else {
      ref.place = PlaceOf(*ref.chunk, *ref.draw, VertexShaderOf(ref, shaders));
    }
    return ref;
  };
  using Key = uint64_t (*)(const SceneChunk&, const SceneDraw&);
  // Those of the draws that have no earlier self yet. Most have one after the first way of
  // matching, so the others need to sort only a few draws into groups.
  const auto keys_left = [&](Key key) {
    std::unordered_set<uint64_t> keys;
    for (size_t c = 0; c < current.size(); ++c) {
      for (size_t i = 0; i < result[c].size(); ++i) {
        if (!result[c][i].vertex) keys.insert(key(*current[c], current[c]->draws[i]));
      }
    }
    return keys;
  };
  // only: the groups to make, or nullptr for all.
  const auto group_before = [&](Key key, const std::unordered_set<uint64_t>* only) {
    Groups groups;
    for (size_t c = 0; c < previous.size(); ++c) {
      const SceneChunk& chunk = *previous[c];
      for (size_t i = 0; i < chunk.draws.size(); ++i) {
        const uint64_t group = key(chunk, chunk.draws[i]);
        if (!only || only->contains(group)) groups[group].push_back(ref_before(c, i));
      }
    }
    return groups;
  };
  std::unordered_set<uint64_t> places_before;
  std::unordered_map<uint32_t, std::vector<DrawRef>> moving_before;  // by the pass's result
  const auto find_places_before = [&] {
    for (size_t c = 0; c < previous.size(); ++c) {
      const SceneChunk& chunk = *previous[c];
      for (size_t i = 0; i < chunk.draws.size(); ++i) {
        const DrawRef ref = ref_before(c, i);
        if (ref.moved && *ref.moved != std::array<float, 3>{}) {
          moving_before[chunk.resolve.destination].push_back(ref);
        } else {
          places_before.insert(PlaceKey(ref, VertexShaderOf(ref, shaders)));
        }
      }
    }
    places_before.erase(0);
  };
  const auto group_now = [&](Key key, const std::unordered_set<uint64_t>* only) {
    Groups groups;
    for (size_t c = 0; c < current.size(); ++c) {
      const SceneChunk& chunk = *current[c];
      for (size_t i = 0; i < chunk.draws.size(); ++i) {
        const uint64_t group = key(chunk, chunk.draws[i]);
        if (only && !only->contains(group)) continue;
        DrawRef ref{&chunk, &chunk.draws[i], &result[c][i], result[c][i].place};
        ref.was_there = places_before.contains(PlaceKey(ref, VertexShaderOf(ref, shaders)));
        groups[group].push_back(ref);
      }
    }
    return groups;
  };

  // Meshes with few copies first: their motion helps to tell the others apart.
  Groups meshes_before, meshes_now;
  ParallelFor(2, 1, [&](size_t part, size_t) {
    if (part == 0) {
      meshes_before = group_before(&MeshKey, nullptr);
    } else {
      find_places_before();
      meshes_now = group_now(&MeshKey, nullptr);
    }
  });
  std::vector<const Groups::value_type*> by_copies;
  for (const auto& group : meshes_now) by_copies.push_back(&group);
  std::sort(by_copies.begin(), by_copies.end(),
            [](const auto* a, const auto* b) { return a->second.size() < b->second.size(); });
  // Reads all constants of all copies, which takes the longest.
  std::vector<std::vector<uint32_t>> telling(by_copies.size());
  ParallelFor(by_copies.size(), 8, [&](size_t first, size_t last) {
    for (size_t g = first; g < last; ++g) {
      const std::vector<DrawRef>& now = by_copies[g]->second;
      telling[g] = TellingConstants(now, VertexShaderOf(now[0], shaders));
    }
  });
  // One after the other, as each makes use of the motions found before it.
  for (size_t g = 0; g < by_copies.size(); ++g) {
    const std::vector<DrawRef>& now = by_copies[g]->second;
    const auto before = meshes_before.find(by_copies[g]->first);
    if (before == meshes_before.end()) continue;
    if (now.size() == 1 && before->second.size() == 1) {
      Match(now[0], before->second[0], shaders, motions);
    } else {
      MatchCopies(now, before->second, telling[g], shaders, motions);
    }
  }
  // Grass: the same buffers, with more or less of them drawn each frame.
  const std::unordered_set<uint64_t> buffers_left = keys_left(&BufferKey);
  const Groups buffers_before = group_before(&BufferKey, &buffers_left);
  for (const auto& [key, now] : group_now(&BufferKey, &buffers_left)) {
    const auto before = buffers_before.find(key);
    if (before != buffers_before.end() && now.size() == 1 && before->second.size() == 1 &&
        !now[0].result->vertex) {
      Match(now[0], before->second[0], shaders, motions);
    }
  }
  for (const bool same_effect : {true, false}) {
    const Key key_of = same_effect ? &EffectKey : &ShaderKey;
    const std::unordered_set<uint64_t> shaders_left = keys_left(key_of);
    const Groups shaders_before = group_before(key_of, &shaders_left);
    const Groups shaders_now = group_now(key_of, &shaders_left);
    std::vector<const Groups::value_type*> groups;
    for (const auto& group : shaders_now) groups.push_back(&group);
    ParallelFor(groups.size(), 1, [&](size_t g, size_t) {
      const auto before = shaders_before.find(groups[g]->first);
      if (before == shaders_before.end()) return;
      MatchShared(groups[g]->second, before->second, same_effect, shaders);
    });
  }
  // The first ones with their shader: nothing before to take anything from but
  // the camera.
  for (size_t c = 0; c < current.size(); ++c) {
    const SceneChunk& chunk = *current[c];
    const auto same_pass = std::find_if(previous.begin(), previous.end(), [&](const SceneChunk* p) {
      return p->resolve.destination == chunk.resolve.destination;
    });
    if (same_pass == previous.end()) continue;
    for (size_t i = 0; i < chunk.draws.size(); ++i) {
      const DrawRef draw{&chunk, &chunk.draws[i], &result[c][i]};
      const ShaderContainer& shader = VertexShaderOf(draw, shaders);
      if (draw.result->vertex || shader.model_matrix < 0 || shader.screen_matrix < 0) continue;
      auto own = std::make_shared<std::vector<float>>(draw.Vertex(),
                                                      draw.Vertex() + kVertexConstantCount);
      own->insert(own->end(), draw.Pixel(), draw.Pixel() + kPixelConstantCount);
      SeeFromBefore(draw, **same_pass, shaders, *own);
      draw.result->vertex = own->data();
      draw.result->pixel = own->data() + kVertexConstantCount;
      draw.result->own = std::move(own);
    }
  }
  for (size_t c = 0; c < current.size(); ++c) {
    const SceneChunk& chunk = *current[c];
    const auto moving = moving_before.find(chunk.resolve.destination);
    if (moving == moving_before.end()) continue;
    for (size_t i = 0; i < chunk.draws.size(); ++i) {
      if (!result[c][i].own) continue;  // it has an earlier self
      DrawRef draw{&chunk, &chunk.draws[i], &result[c][i], result[c][i].place};
      draw.was_there = places_before.contains(PlaceKey(draw, VertexShaderOf(draw, shaders)));
      MoveWithSurroundings(draw, moving->second, shaders);
    }
  }
  return result;
}

int FindCameraDraw(const SceneChunk& chunk, const Shaders& shaders) {
  for (size_t i = 0; i < chunk.draws.size(); ++i) {
    const DrawRef draw{&chunk, &chunk.draws[i], nullptr};
    const ShaderContainer& shader = VertexShaderOf(draw, shaders);
    if (shader.model_matrix >= 0 && shader.screen_matrix >= 0 &&
        FromWorld(Transform::From(draw.Vertex() + shader.screen_matrix * 4, 4), chunk.camera)) {
      return int(i);
    }
  }
  return -1;
}

void KeepStreams(SceneChunk& chunk) {
  constexpr uint32_t kOneFloat = 36, kFourFloats = 38;  // Xenos vertex formats
  constexpr uint32_t kSwap32 = 2;                       // Xenos endian mode
  constexpr uint32_t kMostVertexBytes = 8u << 20;       // more isn't made anew every frame
  const auto guest_memory = [](uint32_t address) {
    return xe::guest_address_space().TranslatePhysical<const uint8_t*>(address);
  };
  std::unordered_map<uint32_t, uint32_t> kept_bones;  // address to SceneChunk::bones
  std::unordered_map<uint64_t, uint32_t> kept_vertices;  // address and size to ::vertices
  struct Copy {
    const uint8_t* from;
    uint32_t to, bytes;
  };
  std::vector<Copy> copies;
  uint32_t vertex_bytes = uint32_t(chunk.vertices.size());
  for (SceneDraw& draw : chunk.draws) {
    uint32_t bone_rows = 0;
    bool heights = false;  // a tile of the ground
    for (const VertexElement& e : chunk.layouts[draw.layout].elements) {
      const uint32_t format = e.type & 0x3F;
      if (e.stream == kBoneStream && format == kFourFloats) ++bone_rows;
      // The game calls the heights a texture coordinate, so not by the usage.
      if (e.stream == 0 && format == kOneFloat && draw.vertex_stride == 4) heights = true;
    }
    if (bone_rows == 3 && draw.stream_strides[kBoneStream] == kBoneBytes) {
      const uint32_t* fetch = draw.VertexFetch(kBoneStream);
      const uint32_t address = fetch[0] & 0x1FFFFFFC;
      const uint32_t bytes = std::min(((fetch[1] >> 2) & 0xFFFFFF) * 4, kMostBones * kBoneBytes);
      const uint8_t* bones = guest_memory(address);
      if (address && bones && (fetch[1] & 3) == kSwap32) {
        const auto [it, added] = kept_bones.emplace(address, uint32_t(chunk.bones.size()));
        if (added) {
          for (uint32_t i = 0; i < bytes; i += 4) {
            chunk.bones.push_back(xe::load_and_swap<float>(bones + i));
          }
        }
        draw.first_bone = it->second;
        draw.bone_floats = bytes / 4;
      }
    }
    if (heights || draw.generated_primitive) {
      const int64_t end = int64_t(draw.start_index) + draw.base_vertex + draw.index_count;
      const uint32_t bytes =
          heights ? draw.vertex_size
                  : uint32_t(std::clamp<int64_t>(end * draw.vertex_stride, 0, draw.vertex_size));
      const uint8_t* vertices = guest_memory(draw.vertex_address);
      if (!draw.vertex_address || !vertices || !bytes || bytes > kMostVertexBytes) continue;
      const auto [it, added] = kept_vertices.emplace(uint64_t(draw.vertex_address) << 32 | bytes,
                                                     vertex_bytes);
      if (added) {
        copies.push_back({vertices, vertex_bytes, bytes});
        vertex_bytes += bytes;
      }
      draw.first_vertex_byte = it->second;
      draw.vertex_bytes = bytes;
    }
  }
  chunk.vertices.resize(vertex_bytes);
  ParallelFor(copies.size(), 4, [&](size_t first, size_t last) {
    for (size_t i = first; i < last; ++i) {
      std::memcpy(&chunk.vertices[copies[i].to], copies[i].from, copies[i].bytes);
    }
  });
}

bool SameShot(const SceneCamera& from, const SceneCamera& to) {
  if (from.projection[0] == 0.0f || to.projection[0] == 0.0f) return false;
  constexpr float kFarthestMove = 10.0f;    // meters in 1/30 s, about 1000 km/h
  constexpr float kLeastAlignment = 0.85f;  // cosine: a turn of about 30 degrees
  const float *back_before = from.world + 8, *back = to.world + 8;
  const float *position_before = from.world + 12, *position = to.world + 12;
  float alignment = 0.0f, moved = 0.0f;
  for (int i = 0; i < 3; ++i) {
    alignment += back_before[i] * back[i];
    moved += (position[i] - position_before[i]) * (position[i] - position_before[i]);
  }
  return alignment > kLeastAlignment && moved < kFarthestMove * kFarthestMove;
}

void BlendVertexConstants(const EarlierConstants& earlier, const float* now, float amount,
                          float* out, uint32_t count) {
  Blend(earlier.vertex, now, amount, out, count);
  if (!earlier.turns) return;

  // The mesh part of the way through its turn, its center on a straight line.
  const size_t model = size_t(earlier.model_matrix) * 4;
  const Transform before = Transform::From(earlier.vertex + model, 3);
  const Transform after = Transform::From(now + model, 3);
  Transform mesh = before * PartOfTurn(earlier.turn, amount);
  for (int r = 0; r < 3; ++r) {
    const double from = before.Apply(r, earlier.center), to = after.Apply(r, earlier.center);
    mesh.m[r][3] = 0;
    mesh.m[r][3] = from + (to - from) * amount - mesh.Apply(r, earlier.center);
  }
  for (int i = 0; i < 12; ++i) out[model + i] = float(mesh.m[i / 4][i % 4]);
  if (earlier.screen_matrix < 0) return;

  // Its place on the screen: the world's, blended, then the mesh's in it.
  const size_t screen = size_t(earlier.screen_matrix) * 4;
  Transform before_inverse, after_inverse;
  if (!before.Invert(before_inverse) || !after.Invert(after_inverse)) return;
  Transform world = Transform::From(earlier.vertex + screen, 4) * before_inverse;
  const Transform world_after = Transform::From(now + screen, 4) * after_inverse;
  for (int i = 0; i < 16; ++i) {
    double& value = world.m[i / 4][i % 4];
    value += (world_after.m[i / 4][i % 4] - value) * amount;
  }
  const Transform result = world * mesh;
  for (int i = 0; i < 16; ++i) out[screen + i] = float(result.m[i / 4][i % 4]);
}

void Blend(const float* from, const float* to, float amount, float* out, uint32_t count) {
  for (uint32_t i = 0; i < count; ++i) out[i] = from[i] + (to[i] - from[i]) * amount;
}

}  // namespace moto::native
