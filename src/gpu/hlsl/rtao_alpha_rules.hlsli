#ifndef MCLA_GPU_RTAO_ALPHA_RULES_HLSLI
#define MCLA_GPU_RTAO_ALPHA_RULES_HLSLI

bool AcceptCandidate(uint mode, bool known, float alpha, float reference, float hash) {
  if (mode == 3u && known)
    return CityHitAlphaBlocks(alpha, reference);
  if (mode == 0u)
    return false;
  if (mode == 1u)
    return true;
  return hash < 0.5;
}

#endif
