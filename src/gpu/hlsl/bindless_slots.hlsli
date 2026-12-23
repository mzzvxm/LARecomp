#ifndef MCLA_GPU_BINDLESS_SLOTS_HLSLI
#define MCLA_GPU_BINDLESS_SLOTS_HLSLI

// See descriptors.h. Guard whether the shader uses the result separately:
// a driver may load the descriptor before it evaluates that guard.
#define MCLA_BINDLESS_TEXTURE_COUNT 32768u
#define MCLA_BINDLESS_SAMPLER_COUNT 512u
#define MCLA_NULL_TEXTURE_2D_SLOT 0u
#define MCLA_NULL_TEXTURE_3D_SLOT 1u
#define MCLA_NULL_UINT_TEXTURE_2D_SLOT 3u
#define MCLA_NULL_TEXTURE_MS_SLOT 4u
#define MCLA_NULL_UINT_TEXTURE_MS_SLOT 5u
#define MCLA_LINEAR_CLAMP_SAMPLER_SLOT 0u

// The pack builder embeds the common functions in translated guest shaders.
// C++ can also compile both blocks directly to test the index rules.
#ifndef MCLA_BINDLESS_COMMON_CODE
#ifdef __cplusplus
#define MCLA_BINDLESS_COMMON_CODE(...)
#else
#define MCLA_BINDLESS_COMMON_CODE(...) __VA_ARGS__
#endif
#endif
#ifndef MCLA_BINDLESS_HOST_CODE
#ifdef __cplusplus
#define MCLA_BINDLESS_HOST_CODE(...)
#else
#define MCLA_BINDLESS_HOST_CODE(...) __VA_ARGS__
#endif
#endif

MCLA_BINDLESS_COMMON_CODE(
inline uint BindlessTexture2DIndex(uint slot) {
  return slot < MCLA_BINDLESS_TEXTURE_COUNT ? slot : MCLA_NULL_TEXTURE_2D_SLOT;
}
inline uint BindlessSamplerIndex(uint slot) {
  return slot < MCLA_BINDLESS_SAMPLER_COUNT ? slot : MCLA_LINEAR_CLAMP_SAMPLER_SLOT;
}
)

MCLA_BINDLESS_HOST_CODE(
inline uint BindlessUintTexture2DIndex(uint slot) {
  return slot < MCLA_BINDLESS_TEXTURE_COUNT ? slot : MCLA_NULL_UINT_TEXTURE_2D_SLOT;
}
inline uint BindlessTextureMSIndex(uint slot) {
  return slot < MCLA_BINDLESS_TEXTURE_COUNT ? slot : MCLA_NULL_TEXTURE_MS_SLOT;
}
inline uint BindlessUintTextureMSIndex(uint slot) {
  return slot < MCLA_BINDLESS_TEXTURE_COUNT ? slot : MCLA_NULL_UINT_TEXTURE_MS_SLOT;
}
inline uint BindlessTexture3DIndex(uint slot) {
  return slot < MCLA_BINDLESS_TEXTURE_COUNT ? slot : MCLA_NULL_TEXTURE_3D_SLOT;
}
)

#undef MCLA_BINDLESS_HOST_CODE
#undef MCLA_BINDLESS_COMMON_CODE
#endif  // MCLA_GPU_BINDLESS_SLOTS_HLSLI
