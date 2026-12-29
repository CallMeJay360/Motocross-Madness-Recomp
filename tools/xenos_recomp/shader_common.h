// Motocross: shader_common.h from XenosRecomp (MIT, hedge-dev and
// contributors), adapted to this game. Every converted shader includes it.
// Changes are marked "Motocross:".
//
// Bindings: vertex constants b0, pixel constants b1, shared constants b2 (all
// space4); texture tables t0 (spaces 0-2), samplers s0-s8 (space3), and guest
// memory for vertex fetch at t0 (space5).

#ifndef SHADER_COMMON_H_INCLUDED
#define SHADER_COMMON_H_INCLUDED

// Motocross: compile-time options. A shader is compiled once per needed set
// (-DSPEC_CONSTANTS=...), so the options cost nothing at run time.
//   R11G11B10_NORMAL: normal/tangent/binormal arrive packed as signed
//                     10:10:10:2 in one uint (this game's FMT_2_10_10_10).
//   ALPHA_TEST:       discard below g_AlphaThreshold.
//   ALPHA_TO_MASK:    alpha to coverage without multisampling, as the
//                     emulator does it: each pixel of a 2x2 quad keeps its
//                     sample if alpha >= 1 - offset / 4, the offsets being
//                     RB_COLORCONTROL bits 24-31 (g_AlphaToMask).
#define SPEC_CONSTANT_R11G11B10_NORMAL  (1 << 0)
#define SPEC_CONSTANT_ALPHA_TEST        (1 << 1)
#define SPEC_CONSTANT_ALPHA_TO_MASK     (1 << 5)

#ifndef SPEC_CONSTANTS
#define SPEC_CONSTANTS 0
#endif

#ifdef UNLEASHED_RECOMP
    #define SPEC_CONSTANT_BICUBIC_GI_FILTER (1 << 2)
    #define SPEC_CONSTANT_ALPHA_TO_COVERAGE (1 << 3)
    #define SPEC_CONSTANT_REVERSE_Z         (1 << 4)
#endif

#if !defined(__cplusplus) || defined(__INTELLISENSE__)

#define FLT_MIN asfloat(0xff7fffff)
#define FLT_MAX asfloat(0x7f7fffff)

#ifdef __spirv__

struct PushConstants
{
    uint64_t VertexShaderConstants;
    uint64_t PixelShaderConstants;
    uint64_t SharedConstants;
};

[[vk::push_constant]] ConstantBuffer<PushConstants> g_PushConstants;

#define g_Booleans                 vk::RawBufferLoad<uint>(g_PushConstants.SharedConstants + 256)
#define g_SwappedTexcoords         vk::RawBufferLoad<uint>(g_PushConstants.SharedConstants + 260)
#define g_HalfPixelOffset          vk::RawBufferLoad<float2>(g_PushConstants.SharedConstants + 264)
#define g_AlphaThreshold           vk::RawBufferLoad<float>(g_PushConstants.SharedConstants + 272)
#define g_AlphaToMask              vk::RawBufferLoad<uint>(g_PushConstants.SharedConstants + 276)
#define g_PositionScale            vk::RawBufferLoad<float2>(g_PushConstants.SharedConstants + 280)
#define g_PixelScale               vk::RawBufferLoad<float2>(g_PushConstants.SharedConstants + 1188)
#define g_ShadowFilter             vk::RawBufferLoad<uint>(g_PushConstants.SharedConstants + 1196)

#define g_SpecConstants() (SPEC_CONSTANTS)

// Motocross: vertex texture fetch (fetch constants 16-19): uint4 per fetch at
// shared constant c18 (x: 2D, y: 3D, z: cube descriptor, w: sampler).
#define VERTEX_FETCH_TEXTURE2D(i)   vk::RawBufferLoad<uint>(g_PushConstants.SharedConstants + 288 + ((i) - 16) * 16)
#define VERTEX_FETCH_TEXTURE3D(i)   vk::RawBufferLoad<uint>(g_PushConstants.SharedConstants + 292 + ((i) - 16) * 16)
#define VERTEX_FETCH_TEXTURECube(i) vk::RawBufferLoad<uint>(g_PushConstants.SharedConstants + 296 + ((i) - 16) * 16)
#define VERTEX_FETCH_SAMPLER(i)     vk::RawBufferLoad<uint>(g_PushConstants.SharedConstants + 300 + ((i) - 16) * 16)

#else

#define DEFINE_SHARED_CONSTANTS() \
    uint g_Booleans : packoffset(c16.x); \
    uint g_SwappedTexcoords : packoffset(c16.y); \
    float2 g_HalfPixelOffset : packoffset(c16.z); \
    float g_AlphaThreshold : packoffset(c17.x); \
    uint g_AlphaToMask : packoffset(c17.y); \
    float2 g_PositionScale : packoffset(c17.z); \
    uint4 g_VertexFetch[4] : packoffset(c18); \
    uint4 g_FetchConstants[48] : packoffset(c22); \
    uint4 g_StreamStrides[4] : packoffset(c70); \
    int g_BaseVertex : packoffset(c74.x); \
    float2 g_PixelScale : packoffset(c74.y); \
    uint g_ShadowFilter : packoffset(c74.w); \
    float4 g_SunShadowMatrix[4] : packoffset(c75); \
    float4 g_ReflectionRight : packoffset(c79); \
    float4 g_ReflectionUp : packoffset(c80); \
    float4 g_ReflectionAhead : packoffset(c81); \
    float2 g_ReflectionDepthToMeters : packoffset(c82.x); \
    float2 g_ReflectionSize : packoffset(c82.z); \
    uint g_EarlierStreams : packoffset(c83.x);

// Motocross: vertex fetch constant n (2 dwords each, 96 of them), for
// XeVertexFetchAddress. n is always a literal, so the select folds away.
#define XE_FETCH_CONSTANT(n) (((n) & 1) ? g_FetchConstants[(n) >> 1].zw : g_FetchConstants[(n) >> 1].xy)

// Motocross: the stride in dwords for vertex fetch constant n. Constants
// 80-95 are Direct3D streams 15-0, whose real stride comes from the draw
// (the microcode keeps the stride it was compiled with); others use the
// shader's own.
#define XE_STREAM_STRIDE_RAW(s) g_StreamStrides[(s) >> 2][(s) & 3]
#define XE_FETCH_STRIDE(n, compiled) \
    (((n) >= 80 && XE_STREAM_STRIDE_RAW(95 - (n)) != 0) ? XE_STREAM_STRIDE_RAW(95 - (n)) : (compiled))

#define g_SpecConstants() (SPEC_CONSTANTS)

// Motocross: vertex texture fetch (fetch constants 16-19), see above.
#define VERTEX_FETCH_TEXTURE2D(i)   g_VertexFetch[(i) - 16].x
#define VERTEX_FETCH_TEXTURE3D(i)   g_VertexFetch[(i) - 16].y
#define VERTEX_FETCH_TEXTURECube(i) g_VertexFetch[(i) - 16].z
#define VERTEX_FETCH_SAMPLER(i)     g_VertexFetch[(i) - 16].w

#endif

// Motocross: fixed tables instead of bindless heaps. A "descriptor index" is
// the fetch constant slot (0-15; vertex texture fetch uses 16-19 of the 2D
// table). Samplers are a table of 15: filter * 5 + address mode (filter:
// point, linear, anisotropic; address: wrap, clamp, mirror, black border,
// white border).
Texture2D<float4> g_Texture2DDescriptorHeap[20] : register(t0, space0);
Texture3D<float4> g_Texture3DDescriptorHeap[16] : register(t0, space1);
TextureCube<float4> g_TextureCubeDescriptorHeap[16] : register(t0, space2);
SamplerState g_Samplers[15] : register(s0, space3);

uint2 getTexture2DDimensions(Texture2D<float4> texture)
{
    uint2 dimensions;
    texture.GetDimensions(dimensions.x, dimensions.y);
    return dimensions;
}

// Motocross: vertex shaders sample mip 0 (no implicit LOD outside pixel
// shaders); pixel shaders apply the fetch constant's LOD bias, as the GPU does.
#ifdef XENOS_VERTEX_SHADER
#define SAMPLE_ONE(texture, samplerState, coord, bias) (texture).SampleLevel(samplerState, coord, 0)
#else
#define SAMPLE_ONE(texture, samplerState, coord, bias) (texture).SampleBias(samplerState, coord, bias)
#endif

// Motocross: samples with sampler `samplerIndex & 15` (0-14); bits 8
// and up hold the LOD bias, signed, in 1/32 steps (fetch constant layout).
template<typename TextureType, typename CoordType>
float4 SampleWith(TextureType texture, uint samplerIndex, CoordType coord)
{
    float bias = float(int(samplerIndex) >> 8) / 32.0;
    return SAMPLE_ONE(texture, g_Samplers[samplerIndex & 15], coord, bias);
}
#define SAMPLE(texture, samplerIndex, coord) SampleWith(texture, samplerIndex, coord)

// Motocross: samples an explicit level, the fetch constant's LOD bias plus
// `lod` (fetches without computed LOD; see tfetchLod2D).
template<typename TextureType, typename CoordType>
float4 SampleLevelWith(TextureType texture, uint samplerIndex, CoordType coord, float lod)
{
    float level = float(int(samplerIndex) >> 8) / 32.0 + lod;
    return texture.SampleLevel(g_Samplers[samplerIndex & 15], coord, level);
}

float4 tfetch2D(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float2 texCoord, float2 offset)
{
    Texture2D<float4> texture = g_Texture2DDescriptorHeap[resourceDescriptorIndex];
    return SAMPLE(texture, samplerDescriptorIndex, texCoord + offset / getTexture2DDimensions(texture));
}

float4 tfetchLod2D(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float2 texCoord, float2 offset, float lod)
{
    Texture2D<float4> texture = g_Texture2DDescriptorHeap[resourceDescriptorIndex];
    return SampleLevelWith(texture, samplerDescriptorIndex, texCoord + offset / getTexture2DDimensions(texture), lod);
}

// Motocross: 1D textures (gradients) are uploaded as Nx1 2D textures,
// padded to whole blocks for compressed formats (a DXT1 gradient is Nx4
// with only row 0 real), so the fetch samples row 0's center.
float4 tfetch1D(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float texCoord)
{
    Texture2D<float4> texture = g_Texture2DDescriptorHeap[resourceDescriptorIndex];
    return SAMPLE(texture, samplerDescriptorIndex, float2(texCoord, 0.5 / getTexture2DDimensions(texture).y));
}

// Horizontal and vertical change of x, then of y (pixel shaders only).
float4 getGradients(float2 value)
{
#ifdef XENOS_VERTEX_SHADER
    return 0.0;
#else
    return float4(ddx_coarse(value.x), ddy_coarse(value.x), ddx_coarse(value.y), ddy_coarse(value.y));
#endif
}

float2 getWeights2D(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float2 texCoord, float2 offset)
{
    Texture2D<float4> texture = g_Texture2DDescriptorHeap[resourceDescriptorIndex];
    return select(isnan(texCoord), 0.0, frac(texCoord * getTexture2DDimensions(texture) + offset - 0.5));
}

float w0(float a)
{
    return (1.0f / 6.0f) * (a * (a * (-a + 3.0f) - 3.0f) + 1.0f);
}

float w1(float a)
{
    return (1.0f / 6.0f) * (a * a * (3.0f * a - 6.0f) + 4.0f);
}

float w2(float a)
{
    return (1.0f / 6.0f) * (a * (a * (-3.0f * a + 3.0f) + 3.0f) + 1.0f);
}

float w3(float a)
{
    return (1.0f / 6.0f) * (a * a * a);
}

float g0(float a)
{
    return w0(a) + w1(a);
}

float g1(float a)
{
    return w2(a) + w3(a);
}

float h0(float a)
{
    return -1.0f + w1(a) / (w0(a) + w1(a)) + 0.5f;
}

float h1(float a)
{
    return 1.0f + w3(a) / (w2(a) + w3(a)) + 0.5f;
}

float4 tfetch2DBicubic(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float2 texCoord, float2 offset)
{
    Texture2D<float4> texture = g_Texture2DDescriptorHeap[resourceDescriptorIndex];
    SamplerState samplerState = g_Samplers[6];  // Motocross: bicubic path is never enabled
    uint2 dimensions = getTexture2DDimensions(texture);
    
    float x = texCoord.x * dimensions.x + offset.x;
    float y = texCoord.y * dimensions.y + offset.y;

    x -= 0.5f;
    y -= 0.5f;
    float px = floor(x);
    float py = floor(y);
    float fx = x - px;
    float fy = y - py;

    float g0x = g0(fx);
    float g1x = g1(fx);
    float h0x = h0(fx);
    float h1x = h1(fx);
    float h0y = h0(fy);
    float h1y = h1(fy);

    float4 r =
        g0(fy) * (g0x * texture.Sample(samplerState, float2(px + h0x, py + h0y) / float2(dimensions)) +
            g1x * texture.Sample(samplerState, float2(px + h1x, py + h0y) / float2(dimensions))) +
        g1(fy) * (g0x * texture.Sample(samplerState, float2(px + h0x, py + h1y) / float2(dimensions)) +
            g1x * texture.Sample(samplerState, float2(px + h1x, py + h1y) / float2(dimensions)));

    return r;
}

float4 tfetch3D(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float3 texCoord)
{
    return SAMPLE(g_Texture3DDescriptorHeap[resourceDescriptorIndex], samplerDescriptorIndex, texCoord);
}

struct CubeMapData
{
    float3 cubeMapDirections[2];
    uint cubeMapIndex;
};

float4 tfetchCube(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float3 texCoord, inout CubeMapData cubeMapData)
{
    return SAMPLE(g_TextureCubeDescriptorHeap[resourceDescriptorIndex], samplerDescriptorIndex, cubeMapData.cubeMapDirections[texCoord.z]);
}

// Motocross: vertex fetch from guest memory.
//
// Vertex shaders read their inputs the way the Xbox 360 GPU does: a full
// vfetch computes an address from a vertex fetch constant (base address and
// endian swap), an index register and a stride; each fetch then decodes one
// format at its own offset. Guest memory is the emulated GPU's copy of the
// console's physical memory (byte offset = physical address).
// Format numbers and bit layouts follow Xenos VertexFormat as documented by
// Xenia (BSD-3-Clause), see CREDITS.md.

ByteAddressBuffer g_GuestMemory : register(t0, space5);
// Streams the game rewrites every frame, kept to draw a frame again (see
// frame_blend.h). A fetch constant of type 1 reads from here; the guest's are 3.
ByteAddressBuffer g_KeptStreams : register(t1, space5);
static const uint kKeptStream = 4u;  // added to the endian mode
// Added to addresses in there: g_EarlierStreams for the streams of the picture
// before (see motion_vectors.h).
static uint g_KeptStreamsOffset = 0;

// Returns (byte address of the vertex, endian mode).
uint2 XeVertexFetchAddress(uint2 fetchConstant, float index, uint strideDwords, bool rounded)
{
    int vertex = int(rounded ? floor(index + 0.5) : floor(index));
    uint base = fetchConstant.x & 0x1FFFFFFCu;
    uint kept = (fetchConstant.x & 3u) == 1u ? kKeptStream : 0u;
    if (kept) base += g_KeptStreamsOffset;
    return uint2(base + uint(vertex) * strideDwords * 4u, (fetchConstant.y & 3u) | kept);
}

uint XeSwap(uint value, uint endian)
{
    if (endian == 1) return ((value & 0x00FF00FFu) << 8) | ((value >> 8) & 0x00FF00FFu);
    if (endian == 2) return (value >> 24) | ((value >> 8) & 0xFF00u) | ((value << 8) & 0xFF0000u) | (value << 24);
    if (endian == 3) return (value >> 16) | (value << 16);
    return value;
}

// One fixed-point component of `width` bits at `offset`.
float XeFixed(uint word, uint offset, uint width, bool isSigned, bool isInteger, bool noZero)
{
    uint bits = width == 32 ? word : (word >> offset) & ((1u << width) - 1u);
    if (isSigned)
    {
        int value = int(bits << (32 - width)) >> (32 - width);
        if (isInteger) return float(value);
        float range = width == 32 ? 2147483647.0 : float((1u << (width - 1)) - 1u);
        return noZero ? (float(value) * 2.0 + 1.0) / (range * 2.0 + 1.0) : max(float(value) / range, -1.0);
    }
    if (isInteger) return float(bits);
    return float(bits) / (width == 32 ? 4294967295.0 : float((1u << width) - 1u));
}

float4 XeVertexFetch(uint2 state, int offsetDwords, uint format, bool isSigned, bool isInteger,
                     bool noZero, int expAdjust)
{
    uint4 w;
    if (state.y & kKeptStream)
        w = g_KeptStreams.Load4(state.x + uint(offsetDwords) * 4u);
    else
        w = g_GuestMemory.Load4(state.x + uint(offsetDwords) * 4u);
    uint endian = state.y & 3u;
    w = uint4(XeSwap(w.x, endian), XeSwap(w.y, endian), XeSwap(w.z, endian), XeSwap(w.w, endian));
    float4 result = float4(0.0, 0.0, 0.0, 1.0);
    bool isFixed = true;
    switch (format)
    {
    case 6: // 8_8_8_8
        result = float4(XeFixed(w.x, 0, 8, isSigned, isInteger, noZero), XeFixed(w.x, 8, 8, isSigned, isInteger, noZero),
                        XeFixed(w.x, 16, 8, isSigned, isInteger, noZero), XeFixed(w.x, 24, 8, isSigned, isInteger, noZero));
        break;
    case 7: // 2_10_10_10
        result = float4(XeFixed(w.x, 0, 10, isSigned, isInteger, noZero), XeFixed(w.x, 10, 10, isSigned, isInteger, noZero),
                        XeFixed(w.x, 20, 10, isSigned, isInteger, noZero), XeFixed(w.x, 30, 2, isSigned, isInteger, noZero));
        break;
    case 16: // 10_11_11
        result.xyz = float3(XeFixed(w.x, 0, 11, isSigned, isInteger, noZero), XeFixed(w.x, 11, 11, isSigned, isInteger, noZero),
                            XeFixed(w.x, 22, 10, isSigned, isInteger, noZero));
        break;
    case 17: // 11_11_10
        result.xyz = float3(XeFixed(w.x, 0, 10, isSigned, isInteger, noZero), XeFixed(w.x, 10, 11, isSigned, isInteger, noZero),
                            XeFixed(w.x, 21, 11, isSigned, isInteger, noZero));
        break;
    case 25: // 16_16
        result.xy = float2(XeFixed(w.x, 0, 16, isSigned, isInteger, noZero), XeFixed(w.x, 16, 16, isSigned, isInteger, noZero));
        break;
    case 26: // 16_16_16_16
        result = float4(XeFixed(w.x, 0, 16, isSigned, isInteger, noZero), XeFixed(w.x, 16, 16, isSigned, isInteger, noZero),
                        XeFixed(w.y, 0, 16, isSigned, isInteger, noZero), XeFixed(w.y, 16, 16, isSigned, isInteger, noZero));
        break;
    case 31: // 16_16_FLOAT
        result.xy = f16tof32(uint2(w.x, w.x >> 16));
        isFixed = false;
        break;
    case 32: // 16_16_16_16_FLOAT
        result = f16tof32(uint4(w.x, w.x >> 16, w.y, w.y >> 16));
        isFixed = false;
        break;
    case 33: // 32
        result.x = XeFixed(w.x, 0, 32, isSigned, isInteger, noZero);
        break;
    case 34: // 32_32
        result.xy = float2(XeFixed(w.x, 0, 32, isSigned, isInteger, noZero), XeFixed(w.y, 0, 32, isSigned, isInteger, noZero));
        break;
    case 35: // 32_32_32_32
        result = float4(XeFixed(w.x, 0, 32, isSigned, isInteger, noZero), XeFixed(w.y, 0, 32, isSigned, isInteger, noZero),
                        XeFixed(w.z, 0, 32, isSigned, isInteger, noZero), XeFixed(w.w, 0, 32, isSigned, isInteger, noZero));
        break;
    case 36: // 32_FLOAT
        result.x = asfloat(w.x);
        isFixed = false;
        break;
    case 37: // 32_32_FLOAT
        result.xy = asfloat(w.xy);
        isFixed = false;
        break;
    case 38: // 32_32_32_32_FLOAT
        result = asfloat(w);
        isFixed = false;
        break;
    case 57: // 32_32_32_FLOAT
        result.xyz = asfloat(w.xyz);
        isFixed = false;
        break;
    }
    if (isFixed && expAdjust != 0)
        result *= exp2(float(expAdjust));
    return result;
}

float4 tfetchR11G11B10(uint4 value)
{
    if (g_SpecConstants() & SPEC_CONSTANT_R11G11B10_NORMAL)
    {
        // Motocross: signed normalized 10:10:10:2 (x in the low bits), as
        // Xenos FMT_2_10_10_10 with Signed=true.
        int4 v = int4(int(value.x << 22) >> 22, int(value.x << 12) >> 22,
                      int(value.x << 2) >> 22, int(value.x) >> 30);
        return max(float4(v) / float4(511.0, 511.0, 511.0, 1.0), -1.0);
    }
    else
    {
        return asfloat(value);
    }
}

float4 tfetchTexcoord(uint swappedTexcoords, float4 value, uint semanticIndex)
{
    return (swappedTexcoords & (1ull << semanticIndex)) != 0 ? value.yxwz : value;
}

float4 cube(float4 value, inout CubeMapData cubeMapData)
{
    uint index = cubeMapData.cubeMapIndex;
    cubeMapData.cubeMapDirections[index] = value.xyz;
    ++cubeMapData.cubeMapIndex;
    
    return float4(0.0, 0.0, 0.0, index);
}

float4 dst(float4 src0, float4 src1)
{
    float4 dest;
    dest.x = 1.0;
    dest.y = src0.y * src1.y;
    dest.z = src0.z;
    dest.w = src1.w;
    return dest;
}

float4 max4(float4 src0)
{
    return max(max(src0.x, src0.y), max(src0.z, src0.w));
}

float2 getPixelCoord(uint resourceDescriptorIndex, float2 texCoord)
{
    return getTexture2DDimensions(g_Texture2DDescriptorHeap[resourceDescriptorIndex]) * texCoord;
}

float computeMipLevel(float2 pixelCoord)
{
    float2 dx = ddx(pixelCoord);
    float2 dy = ddy(pixelCoord);
    float deltaMaxSqr = max(dot(dx, dx), dot(dy, dy));
    return max(0.0, 0.5 * log2(deltaMaxSqr));
}

#endif

#endif
