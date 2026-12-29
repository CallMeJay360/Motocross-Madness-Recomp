// xenos_recomp: converts the game's Xbox 360 shader containers to HLSL with
// XenosRecomp's recompiler (thirdparty/XenosRecomp, MIT).
//
// Usage: xenos_recomp <container dir> <output dir> <shader_common.h>
// Every *.bin in <container dir> becomes <output dir>/<name>.hlsl.

#include <cstdio>
#include <fstream>
#include <iterator>
#include <vector>

#include "shader_recompiler.h"

namespace {

std::vector<uint8_t> ReadFile(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(file), {}};
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 4) {
    std::printf("Usage: xenos_recomp <container dir> <output dir> <shader_common.h>\n");
    return 1;
  }
  const std::filesystem::path input = argv[1];
  const std::filesystem::path output = argv[2];
  const std::vector<uint8_t> include_data = ReadFile(argv[3]);
  const std::string include(include_data.begin(), include_data.end());
  std::filesystem::create_directories(output);

  int converted = 0;
  for (const auto& entry : std::filesystem::directory_iterator(input)) {
    if (entry.path().extension() != ".bin") continue;
    const std::vector<uint8_t> container = ReadFile(entry.path());
    ShaderRecompiler recompiler;
    recompiler.recompile(container.data(), include);
    std::ofstream(output / entry.path().filename().replace_extension(".hlsl"), std::ios::binary)
        << recompiler.out;
    ++converted;
  }
  std::printf("Converted %d shaders.\n", converted);
  return 0;
}
