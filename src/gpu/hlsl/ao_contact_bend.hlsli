#ifndef LARECOMP_AO_CONTACT_BEND_HLSLI
#define LARECOMP_AO_CONTACT_BEND_HLSLI

// The atomic minimum stores non-negative float visibility as ordered uint bits.
float ContactBendVisibility(uint bits) { return asfloat(bits); }

#endif
