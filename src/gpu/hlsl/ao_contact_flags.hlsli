#ifndef LARECOMP_AO_CONTACT_FLAGS_HLSLI
#define LARECOMP_AO_CONTACT_FLAGS_HLSLI

#ifdef __cplusplus
namespace mcla::gpu::contact_trace {
#endif

// The car map replaces the guest world caster. light.w carries the march strength in this case.
static const unsigned int kCarMapWorldFlag = 1u << 23;

#ifdef __cplusplus
}  // namespace mcla::gpu::contact_trace
#endif

#endif
