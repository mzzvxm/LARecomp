FFX_GROUPSHARED FfxUInt32 reduction[ThreadCount];

FfxUInt32 ReduceOpticalFlow(FfxUInt32 value, FfxUInt32 lane, bool takeMin)
{
    reduction[lane] = value;
    FFX_GROUP_MEMORY_BARRIER;
    for (FfxUInt32 stride = ThreadCount / 2; stride > 0; stride >>= 1)
    {
        if (lane < stride)
        {
            const FfxUInt32 other = reduction[lane + stride];
            reduction[lane] = takeMin ? min(reduction[lane], other) : reduction[lane] + other;
        }
        FFX_GROUP_MEMORY_BARRIER;
    }
    const FfxUInt32 result = reduction[0];
    FFX_GROUP_MEMORY_BARRIER;
    return result;
}

FfxUInt32 BlockSad64(FfxUInt32 sad, FfxInt32 lane, FfxInt32 laneBlock, FfxInt32 block)
{
    return ReduceOpticalFlow(laneBlock == block ? sad : 0u, lane, false);
}

FfxUInt32 SadMapMinReduction256(FfxInt32x2 pos, FfxInt32 lane)
{
    const FfxUInt32 a = min(sadMapBuffer[0][pos.y][pos.x], sadMapBuffer[1][pos.y][pos.x]);
    const FfxUInt32 b = min(sadMapBuffer[2][pos.y][pos.x], sadMapBuffer[3][pos.y][pos.x]);
    return ReduceOpticalFlow(min(a, b), lane, true);
}
