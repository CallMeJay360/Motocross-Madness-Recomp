// Motocross Madness port: hook for title-awarded avatar items (content type
// 0x9000). None are installed yet, so lookups always miss and the stock pack
// is used. Kept as a seam for the game's own unlockable outfits later.
#pragma once

#include <cstdint>
#include <optional>
#include <span>

namespace dcc::avatar_awards {

inline std::optional<std::span<const uint8_t>> FindAsset(const uint8_t* /*id*/) {
  return std::nullopt;
}

}  // namespace dcc::avatar_awards
