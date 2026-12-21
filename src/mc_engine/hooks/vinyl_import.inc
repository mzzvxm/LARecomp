// Shared by the guest hook and its host test, which supplies guest memory
// and a layer decoder. The reader exits the surface loop with r31 equal to
// the live capacity (16 or 31 for bumpers). Both use five count bits.
static thread_local uint32_t g_droppedBumperLayers = 0;

void Hook_FinishVinylSurface(PPCRegister& count, PPCRegister& stream, PPCRegister& surfaceOffset,
                             PPCRegister& success, PPCRegister& block, PPCRegister& capacity) {
    if (!success.u8 || surfaceOffset.u32 < 12 || count.u32 <= capacity.u32) return;

    // Consume surplus records before the next field. Slot 287 is unused
    // in both layouts. Restore it even if a truncated record fails.
    const uint32_t scratch = block.u32 + 2244 + 287 * 20;
    auto* bytes = larecomp::guest::Membase() + scratch;
    uint8_t saved[20];
    std::memcpy(saved, bytes, sizeof(saved));
    for (uint32_t i = capacity.u32; i < count.u32; ++i) {
        if (!ReadExtraLayer(block.u32, stream.u32, scratch)) {
            success.u64 = 0;
            break;
        }
        ++g_droppedBumperLayers;
    }
    std::memcpy(bytes, saved, sizeof(saved));
}
