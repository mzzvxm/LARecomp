#ifndef MCLA_NRD_SIGMA_PAIR_HLSLI
#define MCLA_NRD_SIGMA_PAIR_HLSLI

// Both lamps contribute equally to the shared visibility channel.
float SigmaPairVisibility(float first, float second) { return 0.5f * (first + second); }

// Every eligible receiver uses SIGMA, including a penumbra wider than its kernel.
bool SigmaUseFiltered(float eligible) { return eligible > 0.0f; }

#endif
