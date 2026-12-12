#ifndef LARECOMP_AO_CONTACT_FLAGS_HLSLI
#define LARECOMP_AO_CONTACT_FLAGS_HLSLI

#ifdef __cplusplus
namespace mcla::gpu::contact_trace {
#endif

// The car map replaces the guest world caster. light.w carries the march strength in this case.
static const unsigned int kCarMapWorldFlag = 1u << 23;
// In slots.y, above the cabin mode and below the normal texture slot.
static const unsigned int kBendFlag = 1u << 15;
static const unsigned int kBendDebugFlag = 1u << 14;

#ifdef __cplusplus
}  // namespace mcla::gpu::contact_trace
#endif

#endif
