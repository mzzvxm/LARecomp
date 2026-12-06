#include <cstdio>
#include <cstring>

int main() {
    for (uint32_t key = 0; key < 64; ++key) {
        for (uint32_t family = 0; family < 4; ++family) {
            const uint32_t flags = key | ((family & 1) ? FSR3UPSCALER_SHADER_PERMUTATION_ALLOW_FP16 : 0) |
                ((family & 2) ? FSR3UPSCALER_SHADER_PERMUTATION_FORCE_WAVE64 : 0);
            auto check = [&](FfxFsr3UpscalerPass pass, const FfxLinuxPermutationInfo& expected) {
                FfxShaderBlob blob{};
                if (fsr3UpscalerGetPermutationBlobByIndex(pass, flags, &blob) == FFX_OK &&
                    blob.size == expected.blobSize && blob.data == expected.blobData &&
                    std::strcmp(blob.entryName, expected.entryName) == 0) return true;
                std::fprintf(stderr, "FidelityFX lookup mismatch: pass %u, options %u, family %u\n", pass, key, family);
                return false;
            };
#define CHECK_FFX(pass, stem, supports_half) \
    if (!stem##_CheckKey() || &g_##stem##_wave64_IndirectionTable != &g_##stem##_IndirectionTable || \
        &g_##stem##_wave64_16bit_IndirectionTable != &g_##stem##_16bit_IndirectionTable || \
        &g_##stem##_wave64_PermutationInfo != &g_##stem##_PermutationInfo || \
        &g_##stem##_wave64_16bit_PermutationInfo != &g_##stem##_16bit_PermutationInfo || \
        !check(FFX_FSR3UPSCALER_PASS_##pass, (supports_half && (family & 1)) ? \
               g_##stem##_16bit_PermutationInfo[g_##stem##_16bit_IndirectionTable[key]] : \
               g_##stem##_PermutationInfo[g_##stem##_IndirectionTable[key]])) return 1;
#include "ffx_lookup_cases.h"
#undef CHECK_FFX
        }
    }
    std::puts("FidelityFX: 2816 shader lookups verified");
}
