// The live trace's receiver and raw radiance are read through its normal bindings.
// The reference-only bindings hold the frozen probe table and per-stream float sums.
ByteAddressBuffer g_frozen_rows : register(t5, space3);
ByteAddressBuffer g_source_receiver : register(t6, space3);
RWByteAddressBuffer g_reference : register(u7, space3);
RWByteAddressBuffer g_sums : register(u8, space3);
#define GIP_RECEIVER_BYTES 48u
// Match the output layout in denoiser_reference.cpp.
#define GIP_STATUS_BYTES 28u
#define GIP_LIVE_BUCKETS 16u
#define GIP_LIVE_SCALE 16384u
