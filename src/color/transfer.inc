// SPDX-License-Identifier: GPL-3.0-only
R"hlsl(
// Working space: linear Rec.709, 1.0 = 80 cd/m2 (scRGB).
float srgbDecode(float v) { return v <= .04045 ? v / 12.92 : pow((v+.055)/1.055,2.4); }
float srgbEncode(float v) { return v <= .0031308 ? 12.92*v : 1.055*pow(v,1/2.4)-.055; }
float3 decodeColor(float3 v, uint space) {
    if (space == 0) return float3(srgbDecode(v.r),srgbDecode(v.g),srgbDecode(v.b))*(203./80.);
    if (space == 12) {
        float3 p = pow(saturate(v),32./2523.);
        float3 light = 125.*pow(max(p-3424./4096.,0)/(2413./128.-2392./128.*p),16384./2610.);
        return mul(float3x3(1.660491,-.587641,-.072850,-.124550,1.132900,-.008349,-.018151,-.100579,1.118730),light);
    }
    return v;
}
float3 encodeColor(float3 light, uint space) {
    if (space == 0) {
        float3 v = saturate(light*(80./203.));
        return float3(srgbEncode(v.r),srgbEncode(v.g),srgbEncode(v.b));
    }
    if (space == 12) {
        float3 rec2020 = mul(float3x3(.627404,.329283,.043313,.069097,.919540,.011362,.016391,.088013,.895595),light);
        float3 p = pow(saturate(rec2020/125.),2610./16384.);
        return pow((3424./4096.+2413./128.*p)/(1+2392./128.*p),2523./32.);
    }
    return light;
}
)hlsl"
