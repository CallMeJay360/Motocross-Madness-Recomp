// Native renderer: small edits to translated shaders (HLSL text), shared by the
// features that add something to the game's own shaders.

#pragma once

#include <string>

namespace moto::native {

// Inserts code before the only line holding text. False, changing nothing, if
// there is no such line or more than one.
inline bool InsertBefore(std::string& hlsl, const std::string& text, const std::string& code) {
  const size_t at = hlsl.find(text);
  if (at == std::string::npos || hlsl.find(text, at + 1) != std::string::npos) return false;
  hlsl.insert(hlsl.rfind('\n', at) + 1, code);
  return true;
}

// Adds functions ahead of main and the attribute above it.
inline bool InsertFunctions(std::string& hlsl, const std::string& functions) {
  const size_t main_start = hlsl.rfind("void main(");
  if (main_start == std::string::npos) return false;
  const size_t at = hlsl.rfind("#ifndef __spirv__\n[shader(", main_start);
  if (at == std::string::npos) return false;
  hlsl.insert(at, functions);
  return true;
}

}  // namespace moto::native
