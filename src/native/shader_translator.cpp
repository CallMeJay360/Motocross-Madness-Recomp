// Native renderer: Xbox 360 shader translation. See shader_translator.h.

// XenosRecomp's sources expect its prelude (byte-swapped `be<T>`, fmt) first.
#include "prelude.h"
#include "shader_recompiler.h"

#include "native/shader_translator.h"
#include "native/motion_vectors.h"
#include "native/reflections.h"
#include "native/shader_cache.h"
#include "native/shadow_filter.h"

#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <span>
#include <string>
#include <string_view>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
// COM interfaces dxcapi.h needs (left out by WIN32_LEAN_AND_MEAN).
#include <objidl.h>
#include <dxcapi.h>

#include <rex/hash.h>
#include <rex/logging/log_category.h>

#include "avatar/xe_compat.h"

// tools/xenos_recomp/shader_common.h, embedded by CMake.
extern const char kShaderCommonHlsl[];

namespace moto::native {
namespace {

using rex::u32;

// Shader objects (Direct3D, see docs/d3d_map.md): type at +0, microcode base
// (GPU virtual address) at +24 for pixel and +32 for vertex shaders. The
// container's virtual part sits somewhere in the first few KB of the object.
constexpr u32 kVertexShaderType = 0x00100006;
constexpr u32 kPixelShaderType = 0x00100007;
constexpr u32 kPixelShaderPhysical = 24;
constexpr u32 kVertexShaderPhysical = 32;
constexpr u32 kContainerSearchBytes = 0x1400;
constexpr u32 kContainerMagic = 0x102A1100;  // low byte: flags (bit 0 = vertex)

u32 Load32(u32 address) { return xe::load_and_swap<u32>(xe::GuestPointer(address)); }

// GPU virtual address to physical (the 0xE0000000 range is offset by 4 KB).
u32 ToPhysical(u32 address) {
  return (address & 0x1FFFFFFF) + ((((address >> 20) & 0xFFF) + 0x200) & 0x1000);
}

// dxcompiler.dll, loaded once on first use.
class Dxc {
 public:
  IDxcCompiler3* compiler() {
    std::call_once(once_, [this] { Load(); });
    return compiler_;
  }

 private:
  void Load() {
    HMODULE module = LoadLibraryW(L"dxcompiler.dll");
    auto create = module ? reinterpret_cast<DxcCreateInstanceProc>(
                               GetProcAddress(module, "DxcCreateInstance"))
                         : nullptr;
    if (!create || FAILED(create(CLSID_DxcCompiler, IID_PPV_ARGS(&compiler_)))) {
      REXLOG_ERROR("Native renderer: dxcompiler.dll not found, 3D shaders can't be built");
      compiler_ = nullptr;
    }
  }

  std::once_flag once_;
  IDxcCompiler3* compiler_ = nullptr;
};

Dxc g_dxc;

}  // namespace

// Whether the tables the translator reads lie inside the container.
static bool IsWellFormed(const std::vector<uint8_t>& bytes) {
  const auto fits = [&](uint64_t offset, uint64_t size) { return offset + size <= bytes.size(); };
  if (!fits(0, sizeof(::ShaderContainer))) return false;
  const auto& header = *reinterpret_cast<const ::ShaderContainer*>(bytes.data());
  const uint32_t offset = header.shaderOffset;
  if (!fits(header.constantTableOffset, sizeof(ConstantTableContainer)) ||
      !fits(header.definitionTableOffset, sizeof(DefinitionTable)) ||
      !fits(offset, sizeof(::VertexShader))) {
    return false;
  }
  const auto& shader = *reinterpret_cast<const ::Shader*>(bytes.data() + offset);
  const uint64_t interpolators = (shader.interpolatorInfo >> 5) & 0x1F;
  constexpr uint32_t kVertexShaderFlag = 1;
  if (!(header.flags & kVertexShaderFlag)) {
    return fits(offset, sizeof(::PixelShader) + interpolators * 4);
  }
  const auto& vertex = static_cast<const ::VertexShader&>(shader);
  const uint64_t entries =
      uint64_t(vertex.field18) + uint64_t(vertex.vertexElementCount) + interpolators;
  return fits(offset, sizeof(::VertexShader) + entries * 4);
}

bool RebuildShaderContainer(u32 shader_object, ShaderContainer& out) {
  const u32 type = Load32(shader_object);
  if (type != kVertexShaderType && type != kPixelShaderType) return false;
  out.is_pixel = type == kPixelShaderType;

  u32 header = 0;
  for (u32 offset = 0; offset < kContainerSearchBytes; offset += 4) {
    if ((Load32(shader_object + offset) & 0xFFFFFF00) == kContainerMagic) {
      header = shader_object + offset;
      break;
    }
  }
  if (!header) return false;

  const u32 virtual_size = Load32(header + 4);
  const u32 physical_size = Load32(header + 8);
  const u32 physical = Load32(shader_object + (out.is_pixel ? kPixelShaderPhysical
                                                              : kVertexShaderPhysical));
  const auto* physical_bytes =
      xe::guest_address_space().TranslatePhysical<const uint8_t*>(ToPhysical(physical));
  if (!physical_bytes || virtual_size > 0x10000 || physical_size > 0x10000) return false;

  out.bytes.resize(virtual_size + physical_size);
  std::memcpy(out.bytes.data(), xe::GuestPointer(header), virtual_size);
  std::memcpy(out.bytes.data() + virtual_size, physical_bytes, physical_size);
  out.hash = rex::HashXXH3(std::span<const uint8_t>(out.bytes));
  if (!IsWellFormed(out.bytes)) {
    // Keep it for diagnosis; its draws are left out.
    REXLOG_ERROR("Native renderer: shader {:016X} at {:08X}+{:X} is damaged ({} + {} bytes)",
                 out.hash, shader_object, header - shader_object, virtual_size, physical_size);
    std::filesystem::create_directories("launcher_logs/shaders");
    std::ofstream(fmt::format("launcher_logs/shaders/{:016X}_damaged.bin", out.hash),
                  std::ios::binary)
        .write(reinterpret_cast<const char*>(out.bytes.data()), std::streamsize(out.bytes.size()));
    return false;
  }
  return true;
}

size_t MicrocodeBytes(const ShaderContainer& container) {
  return reinterpret_cast<const ::ShaderContainer*>(container.bytes.data())->physicalSize;
}

// Compiles HLSL (entry point main) to DXIL, or takes it from the shader cache.
// define: an optional -D argument.
// On failure returns false and the compiler's message in errors.
static bool CompileHlsl(const std::string& hlsl, const wchar_t* target,
                        const std::wstring& define, std::vector<uint8_t>& dxil,
                        std::string& errors) {
  std::vector<const wchar_t*> args = {target,
                                      L"-Emain",
                                      L"-HV",
                                      L"2021",
                                      L"-all-resources-bound",
                                      L"-Wno-ignored-attributes",
                                      L"-Qstrip_reflect",
                                      L"-Qstrip_debug",
                                      L"-O3"};
  if (!define.empty()) args.push_back(define.c_str());
  std::string options;
  for (const wchar_t* arg : args) {
    for (; *arg; ++arg) options += char(*arg);  // all plain ASCII
    options += ' ';
  }
  const uint64_t key = CachedShaderKey(hlsl, options);
  if (LoadCachedShader(key, dxil)) return true;

  IDxcCompiler3* compiler = g_dxc.compiler();
  if (!compiler) return false;
  DxcBuffer source{hlsl.data(), hlsl.size(), DXC_CP_UTF8};
  IDxcResult* result = nullptr;
  if (FAILED(compiler->Compile(&source, args.data(), UINT32(args.size()), nullptr,
                               IID_PPV_ARGS(&result)))) {
    return false;
  }
  HRESULT status = E_FAIL;
  result->GetStatus(&status);
  IDxcBlob* object = nullptr;
  if (SUCCEEDED(status)) result->GetOutput(DXC_OUT_OBJECT, IID_PPV_ARGS(&object), nullptr);
  if (object) {
    const auto* begin = static_cast<const uint8_t*>(object->GetBufferPointer());
    dxil.assign(begin, begin + object->GetBufferSize());
    object->Release();
  } else {
    IDxcBlobUtf8* messages = nullptr;
    result->GetOutput(DXC_OUT_ERRORS, IID_PPV_ARGS(&messages), nullptr);
    errors = messages ? messages->GetStringPointer() : "no message";
    if (messages) messages->Release();
  }
  result->Release();
  if (dxil.empty()) return false;
  StoreCachedShader(key, dxil);
  return true;
}

// The smoke and dust shader. It fades where it meets the scene, so it reads the depth
// behind each of its pixels.
constexpr uint64_t kSmokePixelShader = 0x0551EC4F18880542;

// The smoke shader finds its place in the depth picture from its pixel position plus a
// fixed part, three quarters of a pixel across at the console's size. With more pixels
// that part grows to several, and the smoke's edge around riders moves to the left. Here
// every pixel reads the depth at its own center instead.
static bool AlignSmokeDepth(std::string& hlsl) {
  constexpr std::string_view kGamePlace = "r0.zw = abs(r3.xy) * c255.zw + c255.yx;";
  const size_t at = hlsl.find(kGamePlace);
  if (at == std::string::npos) return false;
  hlsl.replace(at, kGamePlace.size(), "r0.zw = iPos.xy * g_PixelScale * c255.zw;");
  return true;
}

// Xenos rectangle lists give three corners per rectangle; the fourth is
// implied. Every translated vertex shader writes the same outputs (XenosRecomp's
// fixed INTERPOLATORS list, all float4), so one geometry shader can complete
// any rectangle: the longest edge is the diagonal, and the missing corner is
// the sum of its ends minus the third corner, for position and every output.
constexpr char kRectangleGsHlsl[] = R"(
struct Vertex {
  float4 position : SV_Position;
  float4 texcoord[16] : TEXCOORD0;
  float4 color[2] : COLOR0;
  float4 normal : NORMAL0;
  float4 tangent : TANGENT0;
  float4 binormal : BINORMAL0;
};

Vertex Fourth(Vertex a, Vertex b, Vertex c) {  // a + b - c
  Vertex d;
  d.position = a.position + b.position - c.position;
  [unroll] for (int i = 0; i < 16; ++i) d.texcoord[i] = a.texcoord[i] + b.texcoord[i] - c.texcoord[i];
  [unroll] for (int j = 0; j < 2; ++j) d.color[j] = a.color[j] + b.color[j] - c.color[j];
  d.normal = a.normal + b.normal - c.normal;
  d.tangent = a.tangent + b.tangent - c.tangent;
  d.binormal = a.binormal + b.binormal - c.binormal;
  return d;
}

[maxvertexcount(4)]
void main(triangle Vertex v[3], inout TriangleStream<Vertex> out_stream) {
  float2 p0 = v[0].position.xy / v[0].position.w;
  float2 p1 = v[1].position.xy / v[1].position.w;
  float2 p2 = v[2].position.xy / v[2].position.w;
  float3 lengths = float3(dot(p1 - p2, p1 - p2), dot(p0 - p2, p0 - p2), dot(p0 - p1, p0 - p1));
  // corner = the vertex opposite the longest edge.
  uint corner = lengths.x >= lengths.y && lengths.x >= lengths.z ? 0 : lengths.y >= lengths.z ? 1 : 2;
  Vertex c = v[corner], a = v[(corner + 1) % 3], b = v[(corner + 2) % 3];
  out_stream.Append(c);
  out_stream.Append(a);
  out_stream.Append(b);
  out_stream.Append(Fourth(a, b, c));
}
)";

bool CompileRectangleShader(std::vector<uint8_t>& dxil) {
  std::string errors;
  if (CompileHlsl(kRectangleGsHlsl, L"-Tgs_6_0", L"", dxil, errors)) return true;
  REXLOG_ERROR("Native renderer: rectangle shader failed to compile: {}", errors);
  return false;
}

bool CompilePixelShader(const char* name, const char* hlsl, std::vector<uint8_t>& dxil) {
  std::string errors;
  if (CompileHlsl(hlsl, L"-Tps_6_0", L"", dxil, errors)) return true;
  REXLOG_ERROR("Native renderer: {} shader failed to compile: {}", name, errors);
  return false;
}

// Calls visit(name, info) for each constant of a kind in the shader's constant table.
template <typename Visit>
static void ForEachConstant(const ShaderContainer& container, RegisterSet kind, Visit visit) {
  const uint8_t* bytes = container.bytes.data();
  const auto* header = reinterpret_cast<const ::ShaderContainer*>(bytes);
  if (container.bytes.size() < sizeof(*header) || !header->constantTableOffset) return;
  const auto& table = reinterpret_cast<const ConstantTableContainer*>(
                          bytes + header->constantTableOffset)->constantTable;
  const auto* table_bytes = reinterpret_cast<const uint8_t*>(&table);
  const auto* constants = reinterpret_cast<const ConstantInfo*>(table_bytes + table.constantInfo);
  for (uint32_t i = 0; i < table.constants; ++i) {
    if (constants[i].registerSet != kind) continue;
    visit(reinterpret_cast<const char*>(table_bytes + constants[i].name), constants[i]);
  }
}

int FindConstant(const ShaderContainer& container, const char* name) {
  int found = -1;
  ForEachConstant(container, RegisterSet::Float4, [&](const char* constant, const ConstantInfo& info) {
    if (found < 0 && std::strcmp(constant, name) == 0) found = info.registerIndex;
  });
  return found;
}

uint32_t CountConstantRegisters(const ShaderContainer& container) {
  uint32_t registers = 0;
  ForEachConstant(container, RegisterSet::Float4, [&](const char*, const ConstantInfo& info) {
    registers = std::max<uint32_t>(registers, info.registerIndex + info.registerCount);
  });
  return registers;
}

uint32_t FindTextureSlots(const ShaderContainer& container) {
  uint32_t slots = 0;
  ForEachConstant(container, RegisterSet::Sampler, [&](const char*, const ConstantInfo& info) {
    for (uint32_t i = 0; i < info.registerCount; ++i) slots |= 1u << (info.registerIndex + i);
  });
  return slots;
}

bool TranslateShader(const ShaderContainer& container, uint32_t spec_constants,
                     std::vector<uint8_t>& dxil) {
  ShaderRecompiler recompiler;
  recompiler.recompile(container.bytes.data(), kShaderCommonHlsl);
  if (container.is_pixel) AddShadowFilter(container.hash, recompiler.out);
  if (container.hash == kSmokePixelShader && !AlignSmokeDepth(recompiler.out)) {
    REXLOG_WARN("Native renderer: the smoke can't be lined up with the scene");
  }
  const auto add_reflections = [&](uint32_t spec, ReflectionStep step) {
    if ((spec_constants & spec) && !AddReflections(container.hash, step, recompiler.out)) {
      REXLOG_WARN("Native renderer: shader {:016X} can't show reflections", container.hash);
    }
  };
  add_reflections(kSpecReflections, ReflectionStep::kAll);
  add_reflections(kSpecFindReflections, ReflectionStep::kFind);
  add_reflections(kSpecFoundReflections, ReflectionStep::kShowFound);
  if ((spec_constants & kSpecEarlierPlace) && !AddEarlierPlace(recompiler.out)) {
    REXLOG_WARN("Native renderer: shader {:016X} can't tell its earlier place", container.hash);
    return false;
  }
  if (recompiler.out.find("// unsupported fetch") != std::string::npos) {
    REXLOG_WARN("Native renderer: shader {:016X} uses a texture instruction that isn't translated",
                container.hash);
  }
  const std::wstring spec = L"-DSPEC_CONSTANTS=" + std::to_wstring(spec_constants);
  std::string errors;
  const bool ok = CompileHlsl(recompiler.out, container.is_pixel ? L"-Tps_6_0" : L"-Tvs_6_0",
                              spec, dxil, errors);
  if (!ok) {
    REXLOG_ERROR("Native renderer: shader {:016X} failed to compile: {}", container.hash, errors);
    // Keep the HLSL for diagnosis.
    std::filesystem::create_directories("launcher_logs/shaders");
    std::ofstream(fmt::format("launcher_logs/shaders/{:016X}_failed.hlsl", container.hash))
        << recompiler.out;
  }
  return ok;
}

}  // namespace moto::native
