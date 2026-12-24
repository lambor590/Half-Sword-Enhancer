// The torch's fire as a gas on a grid: it burns, rises, swirls and cools. Lengths are in the
// torch's own units, y grows down and the coals sit at the origin.
#include "torch_block.hlsli"
cbuffer Step : register(b1) { float h, time, fade_tint, mote_from; float born, born_speed; float2 idle; };

Texture2D<float2> flow : register(t0);
Texture2D<float4> gas : register(t1);
Texture2D<float> force : register(t2);
Texture2D<float> source : register(t3);
Texture2D<float> noise_tex : register(t4);
SamplerState repeat_samp : register(s0);
SamplerState edge_samp : register(s1);
RWTexture2D<float2> flow_out : register(u0);
RWTexture2D<float4> gas_out : register(u1);
RWTexture2D<float> force_out : register(u2);
RWStructuredBuffer<Mote> motes : register(u3);

float2 place(uint2 i) { return (i + 0.5) * CELL + CORNER; }
float noise(float2 p) { return noise_tex.SampleLevel(repeat_samp, p / 64, 0) * 2 - 1; }
float2 swirl(float2 p) {
    const float e = 0.35;
    return float2(noise(p + float2(0, e)) - noise(p - float2(0, e)), noise(p - float2(e, 0)) - noise(p + float2(e, 0))) / (2 * e);
}
// The cup the coals lie in; no gas goes through it.
bool iron(float2 q) { return q.y > -3 && abs(q.x) < 14 - max(q.y, 0) * 0.35; }

// Catmull-Rom keeps what plain blending smears; held to its neighbours so it never rings.
float4 gas_at(float2 uv) {
    float2 p = uv * CELLS - 0.5, f = frac(p);
    int2 i = int2(floor(p));
    float4 wx = float4(((-0.5 * f.x + 1) * f.x - 0.5) * f.x, (1.5 * f.x - 2.5) * f.x * f.x + 1, ((-1.5 * f.x + 2) * f.x + 0.5) * f.x, (0.5 * f.x - 0.5) * f.x * f.x);
    float4 wy = float4(((-0.5 * f.y + 1) * f.y - 0.5) * f.y, (1.5 * f.y - 2.5) * f.y * f.y + 1, ((-1.5 * f.y + 2) * f.y + 0.5) * f.y, (0.5 * f.y - 0.5) * f.y * f.y);
    float4 sum = 0, low = 1e9, high = -1e9;
    for (int y = 0; y < 4; y++) for (int x = 0; x < 4; x++) {
        float4 g = gas.Load(int3(i + int2(x - 1, y - 1), 0));
        sum += g * wx[x] * wy[y];
        if (x > 0 && x < 3 && y > 0 && y < 3) { low = min(low, g); high = max(high, g); }
    }
    return clamp(sum, low, high);
}

[numthreads(8, 8, 1)]
void carry(uint2 i : SV_DispatchThreadID) {
    float2 q = place(i), uv = (i + 0.5) / CELLS, k = h / (CELL * CELLS);
    float2 half_way = uv - 0.5 * k * flow.SampleLevel(edge_samp, uv, 0);
    float2 from = uv - k * flow.SampleLevel(edge_samp, half_way, 0);
    float2 v = flow.SampleLevel(edge_samp, from, 0);
    float4 g = gas_at(from);

    // Coals breathe in patches, so the flame never leaves them evenly.
    float2 c = (q - float2(0, -8)) / float2(14, 7);
    float bed = exp(-dot(c, c) * 1.4);
    float breath = 0.80 + 0.55 * noise(float2(q.x * 0.22, time * 5.5)) + 0.35 * noise(float2(q.x * 0.6 + 9, time * 13));
    float feed = saturate(bed * breath) * fuel;
    g.x = max(g.x, feed);
    g.y = max(g.y, feed * 0.75);
    g.w = lerp(g.w * (1 - fade_tint), 1, saturate(bed * 3));

    float burnt = g.x * (1 - exp(-h * 4.0 * smoothstep(0.02, 0.35, g.y)));
    g.x -= burnt;
    g.y += burnt * 1.9;
    g.y -= h * (1.75 + abs(wind) * 0.022 + 3.0 * g.y * g.y * g.y) * step(0, g.y);
    g.z += burnt * 0.035 + pow(saturate(bed * breath), 3) * coals * h * 9;
    g.z *= exp(-h * 0.8);
    g.x *= exp(-h * 1.2);

    v.y -= h * (820 * max(g.y, 0) + (60 + 420 * coals) * min(g.z, 0.6));
    v += h * swirl(float2(q.x * 0.075, q.y * 0.075 + time * 2.2)) * 330 * saturate(g.y * 1.5 + g.z);
    // The hall draws air up along the torch.
    float draw = exp(-q.x * q.x / 900) * smoothstep(12, -30, q.y) * max(fuel, coals * 0.5);
    v.y += (-150 - v.y) * (1 - exp(-h * 2.5 * draw));
    v.x += (wind - v.x) * (1 - exp(-h * abs(wind) * 0.03));
    float2 s = (q - stir.xy) / 20;
    v += (stir.zw - v) * (1 - exp(-h * 14 * exp(-dot(s, s)) * saturate(length(stir.zw) * 0.02)));
    v *= exp(-h * 0.9);

    float rim = smoothstep(0, 10, 96 - abs(q.x)) * smoothstep(0, 26, q.y + 272);
    if (iron(q)) { v = 0; g.xyz = 0; }
    flow_out[i] = clamp(v, -900, 900);
    gas_out[i] = float4(clamp(g.xyz, 0, 2) * lerp(1, rim, saturate(h * 30)), saturate(g.w));
}

float2 flow_at(int2 i) { return flow.Load(int3(clamp(i, 0, int2(CELLS) - 1), 0)); }
float curl(int2 i) { return flow_at(i + int2(1, 0)).y - flow_at(i - int2(1, 0)).y - flow_at(i + int2(0, 1)).x + flow_at(i - int2(0, 1)).x; }

// Puts back the small eddies the grid wears away.
[numthreads(8, 8, 1)]
void twist(int2 i : SV_DispatchThreadID) {
    float w = curl(i);
    float2 n = float2(abs(curl(i + int2(1, 0))) - abs(curl(i - int2(1, 0))), abs(curl(i + int2(0, 1))) - abs(curl(i - int2(0, 1))));
    n /= length(n) + 0.5;
    float4 g = gas.Load(int3(i, 0));
    flow_out[i] = flow.Load(int3(i, 0)) + h * 9.0 * float2(n.y, -n.x) * w * saturate(0.15 + g.y + g.z * 2);
}

[numthreads(8, 8, 1)]
void spread(int2 i : SV_DispatchThreadID) {
    float4 g = gas.Load(int3(i, 0));
    float swell = 20.0 * g.x * saturate(g.y);
    force_out[i] = 0.5 * (flow_at(i + int2(1, 0)).x - flow_at(i - int2(1, 0)).x + flow_at(i + int2(0, 1)).y - flow_at(i - int2(0, 1)).y) - swell * CELL;
}

// Outside the grid there is no pressure: air comes and goes.
float beside(int2 i) { return force.Load(int3(i, 0)); }

// One half of a chequered grid from the other, in place, stepping past what plain averaging gives.
void press(int2 i) {
    float around = force_out[i + int2(1, 0)] + force_out[i - int2(1, 0)] + force_out[i + int2(0, 1)] + force_out[i - int2(0, 1)];
    force_out[i] = lerp(force_out[i], (around - source.Load(int3(i, 0))) * 0.25, 1.6);
}

[numthreads(8, 8, 1)]
void press_even(uint2 i : SV_DispatchThreadID) { press(int2(i.x * 2 + (i.y & 1), i.y)); }

[numthreads(8, 8, 1)]
void press_odd(uint2 i : SV_DispatchThreadID) { press(int2(i.x * 2 + (~i.y & 1), i.y)); }

[numthreads(8, 8, 1)]
void ease(int2 i : SV_DispatchThreadID) {
    float2 v = flow.Load(int3(i, 0)) - 0.5 * float2(beside(i + int2(1, 0)) - beside(i - int2(1, 0)), beside(i + int2(0, 1)) - beside(i - int2(0, 1)));
    flow_out[i] = iron(place(i)) ? 0 : v;
}

float3 hue(float4 ramp[5], float heat) {
    float3 c = lerp(ramp[0].rgb, ramp[1].rgb, smoothstep(0.06, 0.30, heat));
    c = lerp(c, ramp[2].rgb, smoothstep(0.28, 0.56, heat));
    c = lerp(c, ramp[3].rgb, smoothstep(0.54, 0.80, heat));
    return lerp(c, ramp[4].rgb, smoothstep(0.78, 0.98, heat));
}

// What the gas looks like: its light, and how thick its smoke is.
[numthreads(8, 8, 1)]
void glow(int2 i : SV_DispatchThreadID) {
    float4 g = gas.Load(int3(i, 0));
    float heat = g.y * 0.98 + g.x * 0.12;
    float seen = smoothstep(0.05, 0.42, heat);
    float3 c = lerp(hue(ramp_prev, heat), hue(ramp_next, heat), lerp(1, g.w, trans_active));
    gas_out[i] = float4(c * (0.80 + 0.50 * heat) * seen, 1 - exp(-g.z * 1.6));
}

float dice(float n) { return frac(sin(n * 12.9898 + time * 3.17) * 43758.5453); }

[numthreads(64, 1, 1)]
void drift(uint n : SV_DispatchThreadID) {
    Mote m = motes[n];
    m.age += h;
    float since = fmod(n - mote_from + 256, 256);
    if (since < born) {
        float a = dice(n), b = dice(n + 57.3), c = dice(n + 113.7), d = dice(n + 171.1);
        float turn = lerp(-2.75, -0.39, a);
        float quick = born_speed > 0 ? born_speed * (0.30 + 0.95 * b * b) : 0;
        m.at = float2((c - 0.5) * 17, -7 - 5 * d);
        m.speed = float2(cos(turn), sin(turn)) * quick;
        m.age = -0.13 * dice(n + 211.9);
        m.life = quick > 0 ? 0.35 + 0.95 * c : 0.9 + 1.7 * d;
        m.size = quick > 0 ? 0.45 + 0.50 * d : 0.35 + 0.55 * b * b;
        m.heat = quick > 0 ? 2 : 1;
    }
    if (m.age >= 0 && m.age < m.life) {
        float2 uv = (m.at - CORNER) / (CELL * CELLS);
        float2 air = flow.SampleLevel(edge_samp, uv, 0);
        air += swirl(m.at * 0.05 + float2(n * 0.7, time * 1.7)) * 55;
        float grip = 1 - exp(-h * (m.heat > 1 ? 1.5 : 3.2) / m.size);
        m.speed += (air - m.speed) * grip + float2(0, 62 * m.size) * h;
        m.at += m.speed * h;
        if (iron(m.at)) m.age = m.life;
    }
    motes[n] = m;
}
