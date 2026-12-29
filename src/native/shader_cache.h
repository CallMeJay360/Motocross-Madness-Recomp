// Native renderer: compiled shaders kept on disk.
//
// Compiling one of the game's shaders takes up to 250 ms and the frame waits
// for it, a stutter whenever something new comes into view. Each is compiled
// once and read back from then on. Files are named by a hash of everything that
// went into the shader, so a changed one is compiled anew and old files are
// just not used. The folder can be deleted at any time.
//
// All of them are read into memory in the background when the game starts: opening the
// files one by one at the start of a race took 150 ms when Windows had them on disk only.

#pragma once

#include <cstdint>
#include <string_view>
#include <vector>

namespace moto::native {

// Before the first shader is made. Starts reading the files, and turns on the SDK's own cache, for the
// shaders the renderer compiles through it.
void StartShaderCache();

// source: the shader's code; options: whatever else decides the result.
uint64_t CachedShaderKey(std::string_view source, std::string_view options);
bool LoadCachedShader(uint64_t key, std::vector<uint8_t>& bytecode);
void StoreCachedShader(uint64_t key, const std::vector<uint8_t>& bytecode);

}  // namespace moto::native
