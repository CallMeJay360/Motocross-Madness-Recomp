// Native renderer: each draw's counterpart in the frame before.
//
// The motion vectors (motion_vectors.h) need every draw's shader constants as they
// were one frame earlier. They hold all movement but the riders' bones, which are a
// vertex stream of their own and found the same way. What the game rewrites for the
// next frame (bones, grass, particles, the ground's heights) is kept with the frame.

#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

#include "native/scene_capture.h"

namespace moto::native {

// A draw's constants one game frame earlier, or nullptr if it had none (it
// just came into view): it's then drawn where it is now.
struct EarlierConstants {
  const float* vertex = nullptr;
  const float* pixel = nullptr;
  const float* bones = nullptr;  // SceneDraw::bone_floats of them, or nullptr
  // Holds the constants above for a draw that has only the camera's movement
  // from the frame before.
  std::shared_ptr<const std::vector<float>> own;
  // Holds the vertex constants above for a spectator with a new pose, see KeepNewPose.
  std::shared_ptr<const std::vector<float>> new_pose;
  // Whether the mesh itself moved or changed shape, not just the camera.
  bool moves = false;
  // Where the middle of the mesh is in the world.
  std::array<float, 3> place = {};
  // How far it moved, in meters. Not set for a mesh that just came into view or that no
  // matrix of its own places.
  std::optional<std::array<float, 3>> moved;

  // Set for a mesh that turned a lot since (a wheel). Halfway between two
  // directions a blended matrix is shorter than either, so it would shrink.
  bool turns = false;
  double turn[4] = {};    // quaternion (x, y, z, w), in the mesh's own space
  double center[3] = {};  // of the mesh, what it turns around
  int model_matrix = -1;  // registers, see ShaderContainer
  int screen_matrix = -1;  // -1 if it doesn't contain the mesh's place
};

// The vertex stream that holds bones, three rows of a matrix for each.
constexpr uint32_t kBoneStream = 1;

// GPU thread, while the chunk's data is in guest memory: keeps the vertex
// streams that the game rewrites.
void KeepStreams(SceneChunk& chunk);

// How a mesh of the frame before moved, by where it was. In meters.
struct Motion {
  float place[3];
  float moved[3];
};

// For each chunk of the current frame, one entry per draw. The pointers are
// into the previous frame's chunks. previous_earlier: what this returned for
// each of those. motions: gets those of all meshes that moved.
std::vector<std::vector<EarlierConstants>> MatchDraws(
    std::span<const SceneChunk* const> previous,
    std::span<const std::vector<EarlierConstants>* const> previous_earlier,
    std::span<const SceneChunk* const> current,
    const std::unordered_map<uint64_t, ShaderContainer>& shaders,
    std::vector<Motion>& motions);

// A draw of a mesh that is placed in the world by a matrix of its own, which
// leaves only the camera's in its screen matrix (ShaderContainer), or -1.
int FindCameraDraw(const SceneChunk& chunk,
                   const std::unordered_map<uint64_t, ShaderContainer>& shaders);

// Whether the camera moved on from one frame to the next, instead of cutting
// to another place or direction.
bool SameShot(const SceneCamera& from, const SceneCamera& to);

// The first count of a matched draw's vertex constants, amount of the way from earlier to
// now. out has room for all of them.
void BlendVertexConstants(const EarlierConstants& earlier, const float* now, float amount,
                          float* out, uint32_t count);

// out = from + (to - from) * amount.
void Blend(const float* from, const float* to, float amount, float* out, uint32_t count);

}  // namespace moto::native
