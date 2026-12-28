// Host check for custom music mid-chunk seek (src/mc_engine/music/passthrough_seek.h).
//
// Models two 31-packet chunks laid out like wave_bank.cpp (0x800 header,
// 31 packets of wave[0], 31 packets of wave[1], 0x800 zero footer), reproduces
// the exact 553603-bit and 581173-bit overflows from the guest XMA2 frame
// walker on wave[0] while wave[1] aborts to packet 0 on the zero footer, and
// verifies that TrySeekPassthroughWave keeps both sides in lockstep across two
// 31-packet buffers while leaving stock XMA2 alone.
//
//   cmake --build <build dir> --target larecomp_passthrough_seek_test
//   <build dir>/larecomp_passthrough_seek_test   exit 0 = passed

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "mc_engine/music/passthrough_seek.h"

namespace {

using namespace mc::music;

constexpr uint32_t kChunkSize = 0x20000;
constexpr uint32_t kChunkHeader = 0x800;
constexpr uint32_t kPacketsPerWave = 31;
constexpr uint32_t kWaveBytes = kPacketsPerWave * kPassthroughPacketBytes;  // 63488
constexpr uint32_t kWaveBits = kWaveBytes * 8;                              // 507904

int g_failed = 0;

void Check(bool ok, const std::string& what) {
    if (ok) return;
    std::printf("FAILED: %s\n", what.c_str());
    ++g_failed;
}

void StoreBE16(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>(v >> 8);
    p[1] = static_cast<uint8_t>(v);
}

void StoreBE32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v >> 24);
    p[1] = static_cast<uint8_t>(v >> 16);
    p[2] = static_cast<uint8_t>(v >> 8);
    p[3] = static_cast<uint8_t>(v);
}

// Faithful copy of the unpatched guest XMA2 walker (sub_82140670) on a chunk
// buffer in guest memory, showing how walking passthrough bytes produces
// out-of-range offsets on wave[0] (reading into wave[1]) and aborts on wave[1]
// (reading into the zero chunk footer).
void UnpatchedGuestXma2Seek(const uint8_t* chunk_mem, size_t mem_size, size_t wave_off,
                            uint32_t total_samples, const uint8_t* first_sample_be,
                            uint32_t packet_count, uint32_t target_sample, uint32_t& out_bit,
                            int32_t& out_subframe) {
    out_bit = 0;
    out_subframe = -1;
    if (target_sample >= total_samples) return;
    const uint32_t first0 = LoadPassthroughBE32(first_sample_be);
    if (target_sample < first0) {
        out_bit = kPassthroughBitsPerHeader;
        out_subframe = 0;
        return;
    }
    const uint32_t r10 = FindWavePacket(first_sample_be, packet_count, target_sample);
    const uint32_t r29 = r10 * kPassthroughPacketBytes;
    const size_t r26 = wave_off + r29;
    const uint32_t header = LoadPassthroughBE32(chunk_mem + r26);
    uint32_t r31 = ((header >> 11) & 0x7FFFu) + kPassthroughBitsPerHeader;
    uint32_t r28 = LoadPassthroughBE32(first_sample_be + size_t{r10} * 4);
    int32_t r30 = static_cast<int32_t>(target_sample - r28);
    for (;;) {
        const size_t byte_off = r31 >> 3;
        const uint32_t bit_shift = r31 & 7u;
        if (r26 + byte_off + 4 > mem_size) return;
        const uint32_t word = LoadPassthroughBE32(chunk_mem + r26 + byte_off);
        const uint32_t flen = (word >> (17u - bit_shift)) & 0x7FFFu;
        if (flen == 0) return;
        if (target_sample >= r28 && target_sample < r28 + 512u) {
            out_bit = r29 * 8u + r31;
            out_subframe = r30;
            return;
        }
        r31 += flen;
        r28 += 512u;
        r30 -= 512;
    }
}

// Writes a 15-bit value at bit offset `bit_pos` relative to `base` (big-endian bit order).
void PutBits15(uint8_t* base, uint32_t bit_pos, uint32_t value15) {
    for (uint32_t i = 0; i < 15; ++i) {
        const uint32_t b = bit_pos + i;
        const uint8_t mask = static_cast<uint8_t>(1u << (7u - (b & 7u)));
        if (value15 & (1u << (14u - i))) {
            base[b >> 3] |= mask;
        } else {
            base[b >> 3] &= static_cast<uint8_t>(~mask);
        }
    }
}

// Minimal two-buffer XMA passthrough playback model matching XMAContext::Decode:
// an initial bit offset >= kWaveBits drops buffer 0 via SwapInputBuffer and
// jumps straight to buffer 1 packet 0, leaving that side one buffer short.
struct SimDecoder {
    uint32_t cur_buf = 0;
    bool valid[2] = {true, true};
    uint32_t read_offset = kPassthroughBitsPerHeader;
    bool overflow_logged = false;
    std::vector<uint32_t> played_packet_ids;

    void ApplySeek(uint32_t bit_offset, int32_t subframe) {
        if (subframe >= 0) read_offset = bit_offset;
    }

    void DrainBothBuffers(uint32_t buf0_base_id, uint32_t buf1_base_id) {
        while (valid[0] || valid[1]) {
            if (!valid[cur_buf]) {
                cur_buf ^= 1;
                read_offset = kPassthroughBitsPerHeader;
                continue;
            }
            if (read_offset < kPassthroughBitsPerHeader) read_offset = kPassthroughBitsPerHeader;
            if (read_offset >= kWaveBits) {
                overflow_logged = true;
                valid[cur_buf] = false;
                cur_buf ^= 1;
                read_offset = kPassthroughBitsPerHeader;
                continue;
            }
            const uint32_t pkt = read_offset / kPassthroughBitsPerPacket;
            const uint32_t base_id = (cur_buf == 0) ? buf0_base_id : buf1_base_id;
            played_packet_ids.push_back(base_id + pkt);
            if (pkt + 1 < kPacketsPerWave) {
                read_offset = (pkt + 1) * kPassthroughBitsPerPacket + kPassthroughBitsPerHeader;
            } else {
                valid[cur_buf] = false;
                cur_buf ^= 1;
                read_offset = kPassthroughBitsPerHeader;
            }
        }
    }
};

// Builds a chunk with two 31-packet passthrough waves whose payload encodes
// the exact step chain that drove the guest walker to `expected_overflow_bits`
// on wave[0] while wave[1] aborts on the zero footer.
void TestRealOverflowCase(const char* label, uint32_t start_packet, uint32_t steps_to_target,
                          uint32_t expected_overflow_bits, uint32_t expected_subframe) {
    // Two chunks back to back: chunk 0 + chunk 1 (each 0x20000 bytes).
    std::vector<uint8_t> chunk0(kChunkSize, 0);
    const size_t w0_off = kChunkHeader;
    const size_t w1_off = kChunkHeader + kWaveBytes;

    // Populate 31 'LPCM' MP3 packets in wave[0] (ch 0) and wave[1] (ch 1).
    std::vector<uint8_t> first_sample(kPacketsPerWave * 4, 0);
    const uint32_t chunk_first = 5112576u;
    const uint32_t samples_per_pkt = 6912u;
    for (uint32_t p = 0; p < kPacketsPerWave; ++p) {
        StoreBE32(first_sample.data() + size_t{p} * 4, chunk_first + p * samples_per_pkt);
        for (int side = 0; side < 2; ++side) {
            uint8_t* pkt = chunk0.data() + (side == 0 ? w0_off : w1_off) +
                           size_t{p} * kPassthroughPacketBytes;
            StoreBE32(pkt, kPassthroughMagic);
            StoreBE16(pkt + 4, static_cast<uint16_t>(samples_per_pkt));
            pkt[6] = 2;
            pkt[7] = static_cast<uint8_t>(side);
            StoreBE16(pkt + 8, 2036);
        }
    }
    const uint32_t total_samples = chunk_first + kPacketsPerWave * samples_per_pkt;
    const uint32_t target_sample =
        chunk_first + start_packet * samples_per_pkt + steps_to_target * 512u + expected_subframe;

    // Plant the exact 15-bit frame lengths starting at bit 2600 of `start_packet`
    // in both waves: the first (steps_to_target - 2) steps land at `footer_mid`
    // (inside wave[1]'s 0x800 zero footer for wave[1], and inside wave[1] packet 0
    // for wave[0]), so wave[1] reads flen == 0 and aborts while wave[0] takes two
    // final steps inside wave[1] to land on `expected_overflow_bits` (553603/581173).
    const uint32_t packet_base_bit = start_packet * kPassthroughBitsPerPacket;
    const uint32_t footer_mid_abs = kWaveBits + 8000u;  // byte 1000 past wave end (inside 0x800 footer)
    const uint32_t first_leg_steps = steps_to_target - 2u;
    uint32_t cur_abs = packet_base_bit + 2600u;
    for (uint32_t step = 0; step < first_leg_steps; ++step) {
        const uint32_t rem_steps = first_leg_steps - step;
        const uint32_t rem_bits = footer_mid_abs - cur_abs;
        const uint32_t flen = (step + 1 == first_leg_steps) ? rem_bits : (rem_bits / rem_steps);
        Check(flen > 0 && flen <= 0x7FFFu, std::string(label) + ": first-leg 15-bit step fits");
        Check(cur_abs < kWaveBits, std::string(label) + ": first-leg step stays inside wave");
        PutBits15(chunk0.data() + w0_off, cur_abs, flen);
        PutBits15(chunk0.data() + w1_off, cur_abs, flen);
        cur_abs += flen;
    }
    Check(cur_abs == footer_mid_abs, std::string(label) + ": first leg reaches zero-footer window");

    // Two final steps past kWaveBits: only wave[0] has non-zero wave[1] bytes there;
    // chunk0's 0x800 zero footer after wave[1] stays all zero.
    for (uint32_t step = 0; step < 2; ++step) {
        const uint32_t rem_steps = 2u - step;
        const uint32_t rem_bits = expected_overflow_bits - cur_abs;
        const uint32_t flen = (step == 1) ? rem_bits : (rem_bits / rem_steps);
        Check(flen > 0 && flen <= 0x7FFFu, std::string(label) + ": overflow-leg 15-bit step fits");
        PutBits15(chunk0.data() + w0_off, cur_abs, flen);
        cur_abs += flen;
    }
    Check(cur_abs == expected_overflow_bits, std::string(label) + ": step chain reaches target");
    // Ensure wave[0]'s read at expected_overflow_bits (inside wave[1]) is non-zero
    // so the loop checks target_sample and returns expected_overflow_bits.
    const uint32_t w0_final_word =
        LoadPassthroughBE32(chunk0.data() + w0_off + (cur_abs >> 3));
    if (((w0_final_word >> (17u - (cur_abs & 7u))) & 0x7FFFu) == 0) {
        PutBits15(chunk0.data() + w0_off, cur_abs, 0x1234u);
    }

    // 1. Confirm the unpatched guest walker reproduces the exact observed failure:
    //    wave[0] returns expected_overflow_bits (553603 or 581173), wave[1] aborts (-1).
    uint32_t bad_bit0 = 0, bad_bit1 = 0;
    int32_t bad_sf0 = -1, bad_sf1 = -1;
    UnpatchedGuestXma2Seek(chunk0.data(), chunk0.size(), w0_off, total_samples,
                           first_sample.data(), kPacketsPerWave, target_sample, bad_bit0, bad_sf0);
    UnpatchedGuestXma2Seek(chunk0.data(), chunk0.size(), w1_off, total_samples,
                           first_sample.data(), kPacketsPerWave, target_sample, bad_bit1, bad_sf1);
    Check(bad_sf0 == static_cast<int32_t>(expected_subframe),
          std::string(label) + ": unpatched wave[0] returns subframe");
    Check(bad_bit0 == expected_overflow_bits,
          std::string(label) + ": unpatched wave[0] reproduces exact overflow bit offset");
    Check(bad_sf1 == -1, std::string(label) + ": unpatched wave[1] aborts on zero footer");

    // In the two-buffer model, the unpatched seek makes wave[0] drop buffer 0
    // and run dry one chunk early while wave[1] plays both buffers.
    SimDecoder bad_dec0, bad_dec1;
    bad_dec0.ApplySeek(bad_bit0, bad_sf0);
    bad_dec1.ApplySeek(bad_bit1, bad_sf1);
    bad_dec0.DrainBothBuffers(0, kPacketsPerWave);
    bad_dec1.DrainBothBuffers(0, kPacketsPerWave);
    Check(bad_dec0.overflow_logged, std::string(label) + ": unpatched wave[0] hits buffer-end overflow");
    Check(!bad_dec1.overflow_logged, std::string(label) + ": unpatched wave[1] has no overflow");
    Check(bad_dec0.played_packet_ids.size() == kPacketsPerWave &&
              bad_dec1.played_packet_ids.size() == 2 * kPacketsPerWave,
          std::string(label) + ": unpatched wave[0] skips buffer 0 and runs dry early");

    // 2. Confirm TrySeekPassthroughWave repairs both sides identically.
    uint32_t fix_bit0 = 0, fix_bit1 = 0;
    int32_t fix_sf0 = -1, fix_sf1 = -1;
    const bool ok0 = TrySeekPassthroughWave(chunk0.data() + w0_off, kWaveBytes, total_samples,
                                            first_sample.data(), kPacketsPerWave, target_sample,
                                            fix_bit0, fix_sf0);
    const bool ok1 = TrySeekPassthroughWave(chunk0.data() + w1_off, kWaveBytes, total_samples,
                                            first_sample.data(), kPacketsPerWave, target_sample,
                                            fix_bit1, fix_sf1);
    const uint32_t expected_fix_bit =
        start_packet * kPassthroughBitsPerPacket + kPassthroughBitsPerHeader;
    Check(ok0 && ok1, std::string(label) + ": repaired seek handles both passthrough sides");
    Check(fix_bit0 == expected_fix_bit && fix_bit1 == expected_fix_bit,
          std::string(label) + ": repaired seek lands both sides on the target packet");
    Check(fix_sf0 == 0 && fix_sf1 == 0, std::string(label) + ": repaired seek sets subframe 0");
    Check(fix_bit0 < kWaveBits && fix_bit1 < kWaveBits,
          std::string(label) + ": repaired bit offset stays inside 31-packet buffer");

    SimDecoder fix_dec0, fix_dec1;
    fix_dec0.ApplySeek(fix_bit0, fix_sf0);
    fix_dec1.ApplySeek(fix_bit1, fix_sf1);
    fix_dec0.DrainBothBuffers(0, kPacketsPerWave);
    fix_dec1.DrainBothBuffers(0, kPacketsPerWave);
    Check(!fix_dec0.overflow_logged && !fix_dec1.overflow_logged,
          std::string(label) + ": repaired seek logs no overflow on either side");
    Check(fix_dec0.played_packet_ids == fix_dec1.played_packet_ids,
          std::string(label) + ": repaired sides play the exact same packet sequence");
    Check(fix_dec0.played_packet_ids.size() == (kPacketsPerWave - start_packet) + kPacketsPerWave,
          std::string(label) + ": repaired sides play rest of buffer 0 plus all of buffer 1");
}

void TestStockXma2UntouchedAndBoundaries() {
    std::vector<uint8_t> buf(kWaveBytes, 0);
    std::vector<uint8_t> fs(kPacketsPerWave * 4, 0);
    for (uint32_t p = 0; p < kPacketsPerWave; ++p) {
        StoreBE32(fs.data() + size_t{p} * 4, 1000u + p * 4096u);
    }

    // Stock XMA2 packet (non-'LPCM' magic): must return false without modifying outputs,
    // including for target_sample < first_sample[0] and target_sample >= total_samples.
    StoreBE32(buf.data(), 0x18000000u);
    uint32_t bit = 0xDEADBEEFu;
    int32_t sf = 77;
    Check(!TrySeekPassthroughWave(buf.data(), kWaveBytes, 200000u, fs.data(), kPacketsPerWave,
                                  5000u, bit, sf),
          "stock XMA2 wave falls through to guest seek");
    Check(bit == 0xDEADBEEFu && sf == 77, "stock XMA2 fallthrough leaves outputs untouched");
    Check(!TrySeekPassthroughWave(buf.data(), kWaveBytes, 200000u, fs.data(), kPacketsPerWave,
                                  500u, bit, sf),
          "stock XMA2 wave before first_sample[0] falls through");
    Check(!TrySeekPassthroughWave(buf.data(), kWaveBytes, 200000u, fs.data(), kPacketsPerWave,
                                  200000u, bit, sf),
          "stock XMA2 wave past total_samples falls through");
    Check(bit == 0xDEADBEEFu && sf == 77, "stock XMA2 boundary fallthrough leaves outputs untouched");

    // Rejected 'LPCM' headers (bad codec / bad channel / zero samples / too many samples).
    const uint8_t bad_cases[4][4] = {
        {0x04, 0x80, 3, 0},  // codec 3
        {0x04, 0x80, 2, 2},  // channel 2
        {0x00, 0x00, 2, 0},  // 0 samples
        {0x80, 0x01, 2, 0},  // 32769 samples
    };
    for (const auto& c : bad_cases) {
        StoreBE32(buf.data(), kPassthroughMagic);
        std::memcpy(buf.data() + 4, c, 4);
        Check(!TrySeekPassthroughWave(buf.data(), kWaveBytes, 200000u, fs.data(), kPacketsPerWave,
                                      5000u, bit, sf),
              "invalid passthrough header falls through");
    }

    // Valid passthrough boundaries: before first_sample[0], at packet 30, and >= total_samples.
    for (uint32_t p = 0; p < kPacketsPerWave; ++p) {
        uint8_t* pkt = buf.data() + size_t{p} * kPassthroughPacketBytes;
        StoreBE32(pkt, kPassthroughMagic);
        StoreBE16(pkt + 4, 4096);
        pkt[6] = 2;
        pkt[7] = 0;
    }
    Check(TrySeekPassthroughWave(buf.data(), kWaveBytes, 200000u, fs.data(), kPacketsPerWave, 500u,
                                 bit, sf) &&
              bit == kPassthroughBitsPerHeader && sf == 0,
          "target before first_sample[0] returns (32, 0)");
    Check(TrySeekPassthroughWave(buf.data(), kWaveBytes, 200000u, fs.data(), kPacketsPerWave,
                                 1000u + 30u * 4096u + 512u, bit, sf) &&
              bit == 30u * kPassthroughBitsPerPacket + kPassthroughBitsPerHeader && sf == 0,
          "target in final packet 30 returns (491552, 0)");
    Check(TrySeekPassthroughWave(buf.data(), kWaveBytes, 200000u, fs.data(), kPacketsPerWave,
                                 200000u, bit, sf) &&
              bit == 0 && sf == -1,
          "target at or past total_samples returns (0, -1)");
    Check(!TrySeekPassthroughWave(nullptr, kWaveBytes, 200000u, fs.data(), kPacketsPerWave, 5000u,
                                  bit, sf),
          "null wave pointer rejected");
    Check(!TrySeekPassthroughWave(buf.data(), 1024u, 200000u, fs.data(), kPacketsPerWave, 5000u,
                                  bit, sf),
          "short wave buffer rejected");
}

}  // namespace

int main() {
    // Exact numbers observed in the two reproduced runs:
    //   553603 bits (packet 24 of 31, 9 x 512-sample steps, subframe 0)
    //   581173 bits (packet 29 of 31, 5 x 512-sample steps, subframe 256)
    TestRealOverflowCase("553603-bit ROAR overflow", 24, 9, 553603u, 0);
    TestRealOverflowCase("581173-bit EMP overflow", 29, 5, 581173u, 256);
    TestStockXma2UntouchedAndBoundaries();

    if (g_failed) {
        std::printf("%d check(s) failed\n", g_failed);
        return 1;
    }
    std::printf("passthrough_seek_test: all checks passed\n");
    return 0;
}
