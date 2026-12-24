cbuffer View : register(b0) { float2 origin, size; }
Texture2D<float> page : register(t1);
Texture2D picture : register(t2);
SamplerState linear_ : register(s1);

struct Instance {
    float4 rect : LOC0;
    float4 radii : LOC1;
    float4 fill : LOC2;
    float4 border : LOC3;
    float4 params : LOC4;
    float4 uv : LOC5;
    float4 clip_ : LOC6;
    float4 fade : LOC7;
};
struct Pixel { float4 pos : SV_Position; nointerpolation Instance it; };

// As rune.GLYPH and its kin; anything else is a box.
#define GLYPH 1
#define SEGMENT 2
#define IMAGE 3
#define LAYER 4
#define GLOW 7

Pixel vs(Instance it, uint vertex : SV_VertexID) {
    float grow = it.params.y == GLYPH ? 0 : 1;
    float2 at = it.rect.xy - grow + float2(vertex & 1, vertex >> 1) * (it.rect.zw + 2 * grow);
    float2 ndc = (at - origin) / size * 2 - 1;
    Pixel o = { float4(ndc.x, -ndc.y, 0, 1), it };
    return o;
}

// Distance to a box of half size `h` whose corners are `r` round.
float box(float2 p, float2 h, float r) {
    r = min(r, min(h.x, h.y));
    float2 q = abs(p) - h + r;
    return min(max(q.x, q.y), 0) + length(max(q, 0)) - r;
}

float line_to(float2 p, float2 a, float2 b) {
    float2 along = b - a, from = p - a;
    return length(from - along * saturate(dot(from, along) / max(dot(along, along), 1e-6)));
}

float covered(float d) { return saturate(0.5 - d); }

// `fade` is how far the top and bottom edges fade, how much each does, and how round the clip is.
float shown(float2 p, float4 clip_, float4 fade) {
    float4 d = float4(p - clip_.xy, clip_.zw - p);
    float4 a = saturate(d + 0.5);
    float alpha = a.x * a.y * a.z * a.w;
    if (fade.x > 0) {
        float2 e = lerp(1, smoothstep(0, fade.x, d.yw), fade.yz);
        alpha *= e.x * e.y;
    }
    if (fade.w > 0) {
        float2 h = (clip_.zw - clip_.xy) * 0.5;
        alpha *= covered(box(p - clip_.xy - h, h, fade.w));
    }
    return alpha;
}

float4 framed(Instance it, float2 p, float2 h, float d) {
    float w = it.params.x, inner = d + w, r = it.radii.x;
    if (w <= 0) return it.fill * covered(d);
    // Borders of unequal sides: top, right, bottom, left.
    if (any(it.uv)) inner = box(p - (it.uv.wx - it.uv.yz) * 0.5, max(h - (it.uv.wx + it.uv.yz) * 0.5, 0), max(r - w, 0));
    float ring = max(covered(d) - covered(inner), 0);
    // A round opaque border hides the edge of the fill, which would show around it.
    float under = covered(d + (r > 0 && it.border.a > 0.999 && !any(it.uv) ? w * 0.5 : 0));
    return it.border * ring + it.fill * under * (1 - it.border.a * ring);
}

float4 fs(Pixel i) : SV_Target0 {
    Instance it = i.it;
    float2 at = i.pos.xy + origin, h = it.rect.zw * 0.5, p = at - it.rect.xy - h;
    float d = box(p, h, it.radii.x);
    float4 c = framed(it, p, h, d);
    uint kind = (uint)it.params.y;
    if (kind == GLYPH) c = it.fill * pow(abs(page.Load(int3(it.uv.xy + (at - it.rect.xy), 0))), it.params.w);
    if (kind == SEGMENT) c = it.fill * covered(line_to(at, it.radii.xy, it.radii.zw) - max(it.params.x, 0.5)) * min(it.params.x * 2, 1);
    if (kind == IMAGE) c = picture.SampleLevel(linear_, (at - it.rect.xy) / it.rect.zw, 0) * covered(d);
    if (kind == GLOW) {
        // A little grain, or so faint a light would show its steps.
        float near = saturate(1 - length(at - it.uv.xy) / it.uv.z), grain = frac(52.9829189 * frac(dot(i.pos.xy, float2(0.06711056, 0.00583715)))) - 0.5;
        c = max(it.fill * near * near * (3 - 2 * near) + (near > 0 ? grain / 255 : 0) * float4(1, 1, 1, 0), 0) * covered(d);
    }
    if (kind == LAYER) c = picture.Load(int3(at - it.rect.xy, 0)) * it.fill.a;
    return c * shown(at, it.clip_, it.fade);
}
