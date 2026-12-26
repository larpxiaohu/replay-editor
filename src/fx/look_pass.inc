// SPDX-License-Identifier: GPL-3.0-only
R"hlsl(
cbuffer Parameters : register(b0) {
    float2 size, halfSize;
    float4 picture;                 // the title's picture, or the film's, in pixels of the window
    float2 depthSize; float nearM, farM;
    float2 tangent; float focus, sharp;
    float aperture, limit; uint inverted, space;
    uint srgbView, look; float intensity, saturation;
    float contrast, brightness, vignette, bar;
    uint grain, seed; float outside; uint colour;
};
Texture2D<float4> source : register(t0);
Texture2D<float> depth : register(t1);
Texture2D<float4> blurred : register(t2);
SamplerState linearClamp : register(s0);

float4 vs(uint id : SV_VertexID) : SV_Position {
    return float4(id == 2 ? 3 : -1, id == 1 ? 3 : -1, 0, 1);
}
float top3(float3 v) { return max(v.r, max(v.g, v.b)); }
// Light with 1 at SDR white.
float3 toLight(float3 code) { return max(decodeColor(code, space) * (80./203.), 0); }
float3 toCode(float3 light) { return srgbView ? saturate(light) : encodeColor(light * (203./80.), space); }
// A lamp in an SDR picture is no brighter than paper. Averaged as it is, its disk would be
// grey: light above .7 is spread apart first (1 becomes 3.25) and pressed together again
// afterwards. Everything below, and every even area, keeps its value.
float3 spread(float3 c) {
    float m = min(top3(c), 1), over = m - .7;
    return space || over <= 0 ? c : c * ((.7 + over * .34 / (.34 - over)) / m);
}
float3 unspread(float3 c) {
    float m = top3(c), over = m - .7;
    return space || over <= 0 ? c : c * ((.7 + over * .34 / (.34 + over)) / m);
}

// Metres from the eye. The nearest of four: a blurred background keeps off the edge of a sharp subject.
float distanceAt(float2 position) {
    float2 uv = (position - picture.xy) / (picture.zw - picture.xy);
    if (any(uv < 0) || any(uv > 1)) return focus;
    int2 corner = int2(floor(uv * depthSize - .5)), last = int2(depthSize) - 1;
    float d = inverted ? 0 : 1;
    [unroll] for (int i = 0; i < 4; ++i) {
        float v = depth.Load(int3(clamp(corner + int2(i & 1, i >> 1), 0, last), 0));
        d = inverted ? max(d, v) : min(d, v);
    }
    float z = nearM * farM / (inverted ? nearM + d * (farM - nearM) : farM - d * (farM - nearM));
    float2 ray = (uv * 2 - 1) * tangent;
    return z * sqrt(1 + dot(ray, ray));
}
// Radius of the blur in pixels: above 0 behind the focus, below 0 before it.
float circle(float metres) {
    float away = metres - focus;
    away = sign(away) * max(abs(away) - sharp, 0);
    return clamp(aperture * away / max(metres, .05), -limit, limit);
}
float4 half_ps(float4 position : SV_Position) : SV_Target {
    int2 corner = int2(position.xy) * 2, last = int2(size) - 1;
    float3 sum = 0;
    float weight = 0, most = 0;
    [unroll] for (int i = 0; i < 4; ++i) {
        int2 at = min(corner + int2(i & 1, i >> 1), last);
        float r = circle(distanceAt(at + .5));
        float w = saturate(abs(r) * .5) + .01;
        sum += spread(toLight(source.Load(int3(at, 0)).rgb)) * w;
        weight += w;
        if (abs(r) > abs(most)) most = r;
    }
    return float4(sum / weight, most / limit);
}
static const uint TAPS = 64;
float4 gather_ps(float4 position : SV_Position) : SV_Target {
    float reach = limit * .5;
    float4 centre = source.Load(int3(position.xy, 0));
    float own = centre.a * reach;
    float4 back = 0, front = 0;
    for (uint i = 0; i < TAPS; ++i) {
        float r = sqrt((i + .5) / TAPS) * reach, angle = i * 2.39996323;
        float4 tap = source.SampleLevel(linearClamp, (position.xy + r * float2(cos(angle), sin(angle))) / halfSize, 0);
        float k = tap.a * reach;
        // Behind the focus a point reaches no further than the pixel's own circle: a sharp
        // subject takes nothing from a blurred background. Before it, a point covers what it reaches.
        back += float4(tap.rgb, 1) * saturate(min(k, own) - r + 1);
        front += float4(tap.rgb, 1) * (-k >= .5 ? saturate(-k - r + 1) : 0);
    }
    float3 behind = back.a > 0 ? back.rgb / back.a : centre.rgb;
    float3 before = front.a > 0 ? front.rgb / front.a : centre.rgb;
    float cover = front.a > 0 ? max(saturate(front.a * 3.14159265 / TAPS), saturate(-own)) : 0;
    return float4(lerp(behind, before, cover), cover);
}
float4 focus_ps(float4 position : SV_Position) : SV_Target {
    float4 soft = 0;
    [unroll] for (int i = 0; i < 4; ++i)
        soft += blurred.SampleLevel(linearClamp, (position.xy * .5 + float2(i & 1, i >> 1) - .5) / halfSize, 0) * .25;
    float behind = smoothstep(.5, 2, circle(distanceAt(position.xy)));
    float amount = behind + soft.a - behind * soft.a;
    if (amount <= 0 || any(position.xy < picture.xy) || any(position.xy > picture.zw)) discard;
    float4 pixel = source.Load(int3(position.xy, 0));
    return float4(toCode(lerp(toLight(pixel.rgb), unspread(soft.rgb), amount)), pixel.a);
}

// The same numbers as in replay/look.hpp. The test look_pass compares the two.
float3 contrastCurve(float3 x, float power) {
    x = saturate(x);
    return x < .5 ? .5*pow(abs(2*x), power) : 1 - .5*pow(abs(2 - 2*x), power);
}
float3 gradeColor(float3 rgb) {
    float y = dot(rgb, float3(.2126, .7152, .0722));
    float lit = saturate(y*4);
    float3 t = rgb;
    if (look == 1) t = float3(rgb.r*1.06 + lit*.02, rgb.g, rgb.b*.90);
    else if (look == 2) t = float3(rgb.r*.90, rgb.g, rgb.b*1.06 + lit*.02);
    else if (look == 3) t = contrastCurve(y, 1.2);
    else if (look == 4) t = rgb*float3(.64, .62, .58) + .22*y + float3(.12, .09, .08);
    else if (look == 5) t = contrastCurve(rgb, 1.4);
    else if (look == 6) t = float3(dot(rgb, float3(.393, .769, .189)), dot(rgb, float3(.349, .686, .168)),
                                   dot(rgb, float3(.272, .534, .131)));
    else if (look == 7) t = rgb*.45 + contrastCurve(y, 1.35)*.55;
    else if (look == 8) {
        float shadow = saturate(1 - y*1.4)*lit, hi = saturate(y*1.3 - .2);
        t = rgb + hi*float3(.14, .03, -.10) + shadow*float3(-.08, .04, .14);
    }
    else if (look == 9) t = contrastCurve(y + (rgb - y)*1.35, 1.12);
    else if (look == 10) t = rgb*float3(.84, .84, .82) + float3(.08, .08, .09);
    else if (look == 11) t = rgb*float3(.76, .68, .52) + y*float3(.28, .26, .20) + lit*float3(.06, .03, 0);
    if (look) rgb = lerp(rgb, saturate(t), intensity);
    if (abs(saturation - 1) > 1e-4 || abs(contrast - 1) > 1e-4 || abs(brightness) > 1e-4) {
        y = dot(rgb, float3(.2126, .7152, .0722));
        rgb = saturate((y + (rgb - y)*saturation - .5)*contrast + .5 + brightness);
    }
    return rgb;
}
uint hash(uint v) {
    v ^= v >> 16; v *= 0x7feb352du; v ^= v >> 15; v *= 0x846ca68bu; v ^= v >> 16;
    return v;
}
float4 look_ps(float4 position : SV_Position) : SV_Target {
    int2 at = int2(position.xy);
    float4 pixel = source.Load(int3(at, 0));
    bool beside = any(position.xy < picture.xy) || any(position.xy > picture.zw);
    if (beside) return float4(toCode(toLight(pixel.rgb) * outside), pixel.a);
    if (position.y - picture.y < bar || picture.w - position.y < bar) return float4(toCode(0), pixel.a);
    if (!colour) discard;
    float3 code = pixel.rgb;
    if (space) {
        // As the film: what an HDR picture holds is brought into the SDR range first.
        float3 light = toLight(code);
        float peak = top3(light);
        if (peak > .6) light *= (.6 + .4*(1 - exp(-(peak - .6)/.4))) / peak;
        code = encodeColor(light * (203./80.), 0);
    }
    code = gradeColor(saturate(code));
    if (vignette > 0) {
        float2 middle = (picture.zw - picture.xy) * .5;
        float c = cos(vignette * length(position.xy - picture.xy - middle) / length(middle));
        code *= c*c*c*c;
    }
    if (grain) {
        uint n = hash(uint(at.x) + hash(uint(at.y) + hash(seed)));
        float3 r = float3(hash(n) % grain, hash(n + 1) % grain, hash(n + 2) % grain);
        code = saturate(code + (r - float(grain / 2)) / 255);
    }
    if (space || srgbView)
        return float4(toCode(float3(srgbDecode(code.r), srgbDecode(code.g), srgbDecode(code.b))), pixel.a);
    return float4(code, pixel.a);
}
)hlsl"
