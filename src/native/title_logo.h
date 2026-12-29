// The port's "RECOMP" on the game's own logo art: added under MADNESS on the main menu,
// and in place of "featuring Avatar FameStar" on the title screen (where the game still
// fades it in). The textures are redrawn as they are loaded; the letters are taken from
// the player's own "MOTOCROSS" texture, so no game art ships with the port.

#pragma once

#include <cstdint>
#include <vector>

namespace moto::native {

enum class LogoTexture {
  kUnchanged,  // load it as it is
  kRedrawn,    // load `rgba` instead
  kNotYet,     // the letters aren't loaded yet: don't draw it, ask again
};

// Whether a DXT4/5 texture of this size can be one of the logo's.
bool MayBeLogoTexture(uint32_t width, uint32_t height);

// `blocks` is the untiled base level, `hash` that of the texture's guest memory.
LogoTexture RedrawLogoTexture(uint64_t hash, uint32_t width, uint32_t height,
                              const uint8_t* blocks, uint32_t row_pitch,
                              std::vector<uint8_t>& rgba);

}  // namespace moto::native
