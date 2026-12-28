#pragma once
//
// Packet-table seek for custom passthrough music waves.
//
// RAGE's XMA voice seek (sub_82140670) locates the packet containing the target
// sample from the wave's first_sample table, then walks 15-bit XMA2 frame
// lengths inside the packet payload starting at ((header >> 11) & 0x7FFF) + 32.
// Custom music banks (wave_bank.cpp) store 'LPCM' passthrough packets carrying
// MP3 or IMA ADPCM payloads rather than XMA2 frames. Walking MP3 or IMA bytes
// as 15-bit XMA2 frame lengths sums arbitrary offsets with no buffer check:
// wave[0] walks into wave[1] past the 31-packet buffer limit (507904 bits),
// while wave[1] walks into the chunk's zero footer, hits a zero length and
// aborts to packet 0. XMAContext then discards wave[0]'s first buffer while
// wave[1] plays it, leaving one channel dry a chunk later; in-range walks can
// also diverge between left and right.
//
// For passthrough packets, seeking directly to the start of the packet named by
// first_sample keeps both sides on the exact same packet inside the buffer, and
// real XMA2 waves fall through to the game's original code untouched.
//

#include <cstddef>
#include <cstdint>

namespace mc::music {

inline constexpr uint32_t kPassthroughPacketBytes = 2048;
inline constexpr uint32_t kPassthroughBitsPerPacket = kPassthroughPacketBytes * 8;
inline constexpr uint32_t kPassthroughBitsPerHeader = 32;
inline constexpr uint32_t kPassthroughMagic = 0x4C50434Du;  // 'LPCM'
inline constexpr uint8_t kPassthroughMaxCodec = 2;          // 0 raw, 1 IMA, 2 MP3
inline constexpr uint8_t kPassthroughMaxChannel = 1;
inline constexpr uint32_t kPassthroughMaxSamplesPerPacket = 32768;

inline uint32_t LoadPassthroughBE32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | p[3];
}

// Mirrors XMAContext::IsPcmPassthroughPacket so stock XMA2 packets are never
// misclassified as custom passthrough audio.
inline bool IsPassthroughPacket(const uint8_t* packet) {
    if (!packet) return false;
    if (LoadPassthroughBE32(packet) != kPassthroughMagic) return false;
    const uint32_t sample_count = (static_cast<uint32_t>(packet[4]) << 8) | packet[5];
    const uint8_t codec = packet[6];
    const uint8_t channel = packet[7];
    return codec <= kPassthroughMaxCodec && channel <= kPassthroughMaxChannel &&
           sample_count != 0 && sample_count <= kPassthroughMaxSamplesPerPacket;
}

// Same search as sub_82140670: first packet i with first_sample[i] <= target < first_sample[i+1],
// or the final packet when target lies at or past its start.
inline uint32_t FindWavePacket(const uint8_t* first_sample_be, uint32_t packet_count,
                               uint32_t target_sample) {
    if (packet_count <= 1) return 0;
    for (uint32_t i = 0; i + 1 < packet_count; ++i) {
        const uint32_t lo = LoadPassthroughBE32(first_sample_be + size_t{i} * 4);
        const uint32_t hi = LoadPassthroughBE32(first_sample_be + size_t{i + 1} * 4);
        if (target_sample >= lo && target_sample < hi) return i;
    }
    return packet_count - 1;
}

// Computes the XMA context bit offset and subframe for a custom passthrough
// wave without parsing its payload as XMA2 frames. Returns false for real XMA2
// waves or malformed inputs so the caller runs the original guest seek.
inline bool TrySeekPassthroughWave(const uint8_t* wave_data, uint32_t wave_data_bytes,
                                   uint32_t total_samples, const uint8_t* first_sample_be,
                                   uint32_t packet_count, uint32_t target_sample,
                                   uint32_t& out_bit_offset, int32_t& out_subframe) {
    if (!wave_data || !first_sample_be || packet_count == 0 ||
        wave_data_bytes < kPassthroughPacketBytes) {
        return false;
    }
    if (!IsPassthroughPacket(wave_data)) {
        return false;
    }
    if (target_sample >= total_samples) {
        out_bit_offset = 0;
        out_subframe = -1;
        return true;
    }
    const uint32_t first0 = LoadPassthroughBE32(first_sample_be);
    if (target_sample < first0) {
        out_bit_offset = kPassthroughBitsPerHeader;
        out_subframe = 0;
        return true;
    }
    const uint32_t packet_index = FindWavePacket(first_sample_be, packet_count, target_sample);
    const uint32_t available_packets = wave_data_bytes / kPassthroughPacketBytes;
    if (packet_index >= available_packets) {
        return false;
    }
    if (!IsPassthroughPacket(wave_data + size_t{packet_index} * kPassthroughPacketBytes)) {
        return false;
    }
    out_bit_offset = packet_index * kPassthroughBitsPerPacket + kPassthroughBitsPerHeader;
    out_subframe = 0;
    return true;
}

}  // namespace mc::music
