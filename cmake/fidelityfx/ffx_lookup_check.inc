#include <cstdio>
#include <cstring>

int main() {
    uint32_t checked = 0;
    for (uint32_t key = 0; key < FFX_KEY_COUNT; ++key) {
        for (uint32_t family = 0; family < 4; ++family) {
            const uint32_t flags = (key << FFX_KEY_SHIFT) | ((family & 1) ? FFX_HALF_FLAG : 0) |
                ((family & 2) ? FFX_WAVE_FLAG : 0);
            auto check = [&](auto pass, const FfxLinuxPermutationInfo& expected) {
                FfxShaderBlob blob{};
                ++checked;
#define CHECK_RESOURCES(count, plural, bound, field) \
    blob.count == expected.num##plural && blob.bound##Names == expected.field##Names && \
    blob.bound##Counts == expected.field##Counts && blob.bound##Spaces == expected.field##Spaces && \
    blob.bound##s == expected.field##Bindings
                if (FFX_LOOKUP(pass, flags, &blob) == FFX_OK &&
                    blob.size == expected.blobSize && blob.data == expected.blobData &&
                    std::strcmp(blob.entryName, expected.entryName) == 0 &&
                    CHECK_RESOURCES(cbvCount, ConstantBuffers, boundConstantBuffer, constantBuffer) &&
                    CHECK_RESOURCES(srvTextureCount, SRVTextures, boundSRVTexture, srvTexture) &&
                    CHECK_RESOURCES(uavTextureCount, UAVTextures, boundUAVTexture, uavTexture) &&
                    CHECK_RESOURCES(srvBufferCount, SRVBuffers, boundSRVBuffer, srvBuffer) &&
                    CHECK_RESOURCES(uavBufferCount, UAVBuffers, boundUAVBuffer, uavBuffer) &&
                    CHECK_RESOURCES(samplerCount, Samplers, boundSampler, sampler)) return true;
#undef CHECK_RESOURCES
                std::fprintf(stderr, "FidelityFX lookup mismatch: pass %u, options %u, family %u\n", pass, key, family);
                return false;
            };
#define CHECK_FFX(pass, stem, supports_half) \
    if (!stem##_CheckKey() || &g_##stem##_wave64_IndirectionTable != &g_##stem##_IndirectionTable || \
        &g_##stem##_wave64_16bit_IndirectionTable != &g_##stem##_16bit_IndirectionTable || \
        &g_##stem##_wave64_PermutationInfo != &g_##stem##_PermutationInfo || \
        &g_##stem##_wave64_16bit_PermutationInfo != &g_##stem##_16bit_PermutationInfo || \
        !check(pass, (supports_half && (family & 1)) ? \
               g_##stem##_16bit_PermutationInfo[g_##stem##_16bit_IndirectionTable[key]] : \
               g_##stem##_PermutationInfo[g_##stem##_IndirectionTable[key]])) return 1;
#include FFX_CASES
#undef CHECK_FFX
        }
    }
    std::printf("FidelityFX: %u shader lookups verified\n", checked);
}
