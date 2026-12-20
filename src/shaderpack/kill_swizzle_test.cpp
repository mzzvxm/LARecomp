// A vector KILL compares all four source components, whatever lanes the
// compiler's relative swizzle puts them in.  Build a minimal pixel shader
// container in memory whose kill compares c255.yyyy with r0.wzww (the lane
// holding the result is z, the second component), translate it, and check the
// generated clip compares the whole vector rather than only lane x.

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "XenosRecomp/xenos_recomp.h"

namespace
{

int g_checks = 0;
int g_failed = 0;

void check(bool ok, const char* what, int line)
{
    ++g_checks;
    if (!ok)
    {
        ++g_failed;
        std::printf("FAIL line %d: %s\n", line, what);
    }
}

#define CHECK(cond) check((cond), #cond, __LINE__)

void put32(std::vector<uint8_t>& bytes, size_t at, uint32_t value)
{
    bytes[at + 0] = uint8_t(value >> 24);
    bytes[at + 1] = uint8_t(value >> 16);
    bytes[at + 2] = uint8_t(value >> 8);
    bytes[at + 3] = uint8_t(value);
}

// Two 48-bit control-flow instructions packed into one 3-dword group.
void putControlFlow(std::vector<uint8_t>& bytes, size_t at, uint64_t first, uint64_t second)
{
    put32(bytes, at + 0, uint32_t(first));
    put32(bytes, at + 4, uint32_t((first >> 32) & 0xFFFFu) | (uint32_t(second & 0xFFFFu) << 16));
    put32(bytes, at + 8, uint32_t((second >> 16) & 0xFFFFFFFFu));
}

uint64_t execInstruction(uint32_t address, uint32_t count, uint32_t sequence, uint32_t opcode)
{
    return uint64_t(address) | (uint64_t(count) << 12) | (uint64_t(sequence) << 16) |
           (uint64_t(opcode) << 44);
}

std::vector<uint8_t> makeKillShader()
{
    constexpr uint32_t kVirtualSize = 256;
    constexpr uint32_t kPhysicalSize = 64;
    constexpr uint32_t kConstantTableOffset = 36;
    constexpr uint32_t kShaderOffset = 72;
    constexpr uint32_t kCodeOffset = kVirtualSize;  // physicalOffset 0

    std::vector<uint8_t> bytes(kVirtualSize + kPhysicalSize, 0);

    // ShaderContainer: pixel shader (flags bit 0 clear), no definition table.
    put32(bytes, 0, 0x102A1100);
    put32(bytes, 4, kVirtualSize);
    put32(bytes, 8, kPhysicalSize);
    put32(bytes, 16, kConstantTableOffset);
    put32(bytes, 24, kShaderOffset);

    // ConstantTableContainer with zero constants.
    put32(bytes, kConstantTableOffset, 32);
    put32(bytes, kConstantTableOffset + 4, 28);

    // PixelShader: physicalOffset 0, size 36 bytes (two CF groups and one ALU
    // instruction), no interpolators, colour output 0.
    put32(bytes, kShaderOffset + 0, 0);
    put32(bytes, kShaderOffset + 4, 36);
    put32(bytes, kShaderOffset + 28, 1);

    // Control flow: one Exec block starting at group 2 with one ALU instruction,
    // then ExecEnd.
    putControlFlow(bytes, kCodeOffset + 0, 0, execInstruction(2, 1, 0, 1));
    putControlFlow(bytes, kCodeOffset + 12, execInstruction(0, 0, 0, 2), 0);

    // ALU: KillGt, no write mask.  src1 = c255 swizzle 0xB1 (relative: yyyy),
    // src2 = r0 swizzle 0x17 (relative: wzww).  The tested component z is in
    // lane 1; lane 0 is w.
    const uint32_t word0 = 2u | (2u << 8) | (50u << 26);  // RetainPrev, no write masks
    const uint32_t word1 = (0x17u << 8) | (0xB1u << 16);
    const uint32_t word2 = (0xFFu << 16) | (25u << 24) | (1u << 30);  // KillGt
    put32(bytes, kCodeOffset + 24, word0);
    put32(bytes, kCodeOffset + 28, word1);
    put32(bytes, kCodeOffset + 32, word2);

    return bytes;
}

}  // namespace

int main()
{
    const std::vector<uint8_t> container = makeKillShader();
    xenos_recomp::RecompiledShader shader;
    const bool ok = xenos_recomp::RecompileContainer(container.data(), container.size(), "// test\n", shader);
    CHECK(ok);
    CHECK(shader.isPixelShader);
    const std::string expected = "clip(any(c255.yyyy > r0.wzww) ? -1 : 1);";
    CHECK(shader.hlsl.find(expected) != std::string::npos);
    if (shader.hlsl.find(expected) == std::string::npos)
    {
        const size_t at = shader.hlsl.find("clip(any(");
        std::printf("kill clip was: %s\n", at == std::string::npos ? "<absent>"
                                                                   : shader.hlsl.substr(at, 64).c_str());
    }

    std::printf("kill_swizzle_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
