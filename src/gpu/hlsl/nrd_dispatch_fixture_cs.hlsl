Texture2D<float4> sourcePlane : register(t0);
RWTexture2D<float4> destinationPlane : register(u1);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    uint width, height;
    destinationPlane.GetDimensions(width, height);
    if (id.x < width && id.y < height)
        destinationPlane[id.xy] = sourcePlane.Load(int3(id.xy, 0));
}
