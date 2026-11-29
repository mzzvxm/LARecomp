#pragma once
// ===========================================================================
// Include the shared light description and conversions from light_convert.h.
// ===========================================================================
// The shared light description is in light_frame.h. Light describes position, range, direction, cone, colour, source and kind.
//
// Positions are in world space, y up. Colour includes strength, fade and night factor. A point light uses -1 for both cone cosines.
// Additional fields identify the attenuation law, role mask, light ID, velocity, fade state and shadow reference. The 64-byte GpuLight is its GPU counterpart.
//
// What a caller of this file gets: the whole of light_frame.h (Light, LightKind, LightSource, kLightFlag*, kMaxLights, LightFrame, GpuLight ...), light_laws.h, light_id.h and the
// conversions of light_convert.h, among them `LightFromHeadlight(h)` (the same call as before, now also setting the law, the id and the role mask). `LightSet` and
// `LightSetFromHeadlights` are gone: a set is a LightFrame, made by the LightManager; and `shadow_view` is `Light::shadow` (a ShadowRef into the frame's ShadowFrame).
// ===========================================================================

#include "light_convert.h"
