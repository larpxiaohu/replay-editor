// SPDX-License-Identifier: GPL-3.0-only
R"hlsl(
cbuffer Parameters : register(b0) {
    uint width, height;
    float shutter, focus;
    float aperture, lutMix, shakeX, shakeY;
    float3 lutMin; uint sampleNumber;
    float3 lutMax; uint conversion;
};
Texture2D<float4> source : register(t0);
Texture2D<float2> velocity : register(t1);
Texture2D<float4> depthOrHistory : register(t2);
Texture3D<float4> grade : register(t3);
RWTexture2D<float4> target : register(u0);
SamplerState linearClamp : register(s0);

[numthreads(8,8,1)]
void main(uint3 thread : SV_DispatchThreadID) {
    if (thread.x >= width || thread.y >= height) return;
    if (conversion) {
        float4 pixel = source.Load(int3(thread.xy,0));
        uint space = conversion & 255;
        pixel.rgb = (conversion & 512) ? encodeColor(pixel.rgb,space) : decodeColor(pixel.rgb,space);
        target[thread.xy] = pixel;
        return;
    }
    if (sampleNumber > 0) {
        float4 sampleColor = source.Load(int3(thread.xy,0));
        if (sampleNumber > 1) {
            float4 history = depthOrHistory.Load(int3(thread.xy,0));
            sampleColor = lerp(history,sampleColor,rcp((float)sampleNumber));
        }
        target[thread.xy] = sampleColor;
        return;
    }
    float2 extent = float2(width, height);
    float2 uv = (thread.xy + 0.5 + float2(shakeX,shakeY)) / extent;
    float4 center = source.SampleLevel(linearClamp,uv,0);
    float2 trail = 0;
    if (shutter > 0) {
        trail = velocity.SampleLevel(linearClamp,uv,0) * shutter;
        trail *= min(1.0, 96.0 / max(length(trail),0.001));
    }
    float radius = 0;
    if (aperture > 0) {
        float z = depthOrHistory.SampleLevel(linearClamp,uv,0).r;
        if (z > 0) radius = min(24.0, aperture * abs(1.0 - focus / z));
    }
    float3 color = center.rgb;
    if (radius > 0.01 || dot(trail,trail) > 0.0001) {
        [unroll] for (uint i=1; i<=16; ++i) {
            float angle = i * 2.39996323;
            float2 disk = float2(cos(angle),sin(angle)) * sqrt(i / 16.0);
            float2 offset = disk * radius - trail * (i / 16.0);
            color += source.SampleLevel(linearClamp, uv + offset / extent, 0).rgb;
        }
        color /= 17.0;
    }
    if (lutMix > 0) {
        uint nx,ny,nz;
        grade.GetDimensions(nx,ny,nz);
        float3 n = float3(nx,ny,nz);
        float3 coord = saturate((color-lutMin)/(lutMax-lutMin));
        color = lerp(color,grade.SampleLevel(linearClamp,(coord*(n-1)+0.5)/n,0).rgb,lutMix);
    }
    target[thread.xy] = float4(color,center.a);
}
)hlsl"
