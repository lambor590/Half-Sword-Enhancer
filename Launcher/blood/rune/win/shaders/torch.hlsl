#include "torch_block.hlsli"
Texture2D<float4> noise_tex : register(t1);
Texture2D<float4> wood_tex : register(t2);
Texture2D<float4> ui_tex : register(t3);
Texture2D<float4> seal_tex : register(t4);
Texture2D<float4> look : register(t5);
StructuredBuffer<Mote> motes : register(t6);
SamplerState repeat_samp : register(s0);
SamplerState edge_samp : register(s1);
static const float FULL_FIRE = 2.2;
static const float2x2 ROT = { 1.632, 1.224, -1.224, 1.632 };

struct Sight { float4 pos : SV_Position; nointerpolation float3 fire : FIRE; };

// Where the light comes from, and how much of it, is what the flame is at that moment.
Sight vs_main(uint vid : SV_VertexID) {
    float3 sum = 0.0;
    for (int y = 0; y < 12; y++) for (int x = 0; x < 8; x++) {
        float e = dot(look.Load(int3(x, y, 5)).rgb, float3(0.35, 0.45, 0.20));
        sum += float3((float2(x, y) + 0.5) * CELL * 32.0 + CORNER, 1.0) * e;
    }
    Sight o;
    o.pos = float4(float((vid << 1) & 2) * 2.0 - 1.0, 1.0 - float(vid & 2) * 2.0, 0.0, 1.0);
    o.fire = float3(sum.z > 0.02 ? sum.xy / sum.z : float2(0.0, -24.0), lerp(0.42 + 0.58 * min(sum.z / FULL_FIRE, 1.7), 1.0, flame_dim));
    return o;
}

// Cubic, so the cells never show.
float4 soft(float2 uv, float mip) {
    float2 n = CELLS / exp2(mip), p = uv * n - 0.5, i = floor(p), f = p - i;
    float2 w0 = (1.0 - f) * (1.0 - f) * (1.0 - f) / 6.0, w1 = (4.0 - 6.0 * f * f + 3.0 * f * f * f) / 6.0, w3 = f * f * f / 6.0;
    float2 a = w0 + w1, b = 1.0 - a, lo = (i + w1 / a - 0.5) / n, hi = (i + 1.5 + w3 / b) / n;
    return (look.SampleLevel(edge_samp, lo, mip) * a.x + look.SampleLevel(edge_samp, float2(hi.x, lo.y), mip) * b.x) * a.y
         + (look.SampleLevel(edge_samp, float2(lo.x, hi.y), mip) * a.x + look.SampleLevel(edge_samp, hi, mip) * b.x) * b.y;
}

float2 look_uv(float2 q) { return (q - CORNER) / (CELL * CELLS); }
float brim(float2 q) { return smoothstep(0.0, 34.0, 96.0 - abs(q.x)) * smoothstep(0.0, 40.0, q.y + 272.0) * smoothstep(16.0, 6.0, q.y); }

float hash21(float2 p) {
    float3 p3 = frac(float3(p.x, p.y, p.x) * 0.1031);
    p3 += dot(p3, p3.yzx + (33.33).xxx);
    return frac((p3.x + p3.y) * p3.z);
}

float vnoise(float2 p) {
    return noise_tex.SampleLevel(repeat_samp, p * (1.0 / 64.0), 0.0).r;
}

float fbm2(float2 p_in) {
    float v0 = vnoise(p_in) * 0.66;
    float v1 = vnoise(mul(p_in, ROT) + float2(13.7, 7.3)) * 0.34;
    return v0 + v1;
}

float fbm3(float2 p_in) {
    float2 p1 = mul(p_in, ROT) + float2(13.7, 7.3);
    float2 p2 = mul(p1, ROT) + float2(13.7, 7.3);
    return vnoise(p_in) * 0.56 + vnoise(p1) * 0.29 + vnoise(p2) * 0.15;
}

float sd_rounded_box(float2 p, float2 half_ext, float r) {
    float2 q = abs(p) - half_ext + float2(r, r);
    return min(max(q.x, q.y), 0.0) + length(max(q, float2(0.0, 0.0))) - r;
}

float sd_segment(float2 p, float2 a, float2 b) {
    float2 pa = p - a;
    float2 ba = b - a;
    float h = clamp(dot(pa, ba) / max(dot(ba, ba), 1e-5), 0.0, 1.0);
    return length(pa - ba * h);
}

float smin(float a, float b, float k) {
    float h = clamp(0.5 + 0.5 * (b - a) / max(k, 1e-4), 0.0, 1.0);
    return lerp(b, a, h) - k * h * (1.0 - h);
}

float4 sample_wood(float2 p) {
    return wood_tex.SampleLevel(repeat_samp, p * float2(1.0 / 512.0, 1.0 / 256.0), 0.0);
}

float4 eval_reveal_frontier(float2 d, float dist, float2 dir, float ign, float t) {
    float detail_warp = 0.0;
    float fine_warp = 0.0;
    float front_dist = -1000.0;
    float bg_alpha = 1.0;
    if (ign < 0.995) {
        if (abs(dist - r_front) < 75.0) {
            float ang_warp = fbm2(float2(dir.x * 3.0 + t * 0.16, dir.y * 3.0 - t * 0.22)) - 0.5;
            detail_warp = fbm2(d * 0.017 + float2(t * 0.22, -t * 0.38)) - 0.5;
            fine_warp = vnoise(d * 0.048 + float2(-t * 0.14, -t * 0.52)) - 0.5;
            float wave_warp = (ang_warp * 32.0 + detail_warp * 24.0 + fine_warp * 9.0) * noise_amp;
            front_dist = (dist + wave_warp) - r_front;
            float raw_bg = smoothstep(outer_soft, inner_soft, front_dist);
            bg_alpha = lerp(raw_bg * bg_scale, 1.0, settled_solid);
        } else {
            front_dist = dist - r_front;
            float raw_bg = (dist < r_front ? 1.0 : 0.0);
            bg_alpha = lerp(raw_bg * bg_scale, 1.0, settled_solid);
        }
    }
    return float4(bg_alpha, front_dist, detail_warp, fine_warp);
}

float3 eval_ramp_next(float temp) {
    float3 c = lerp(ramp_next[0].rgb, ramp_next[1].rgb, smoothstep(0.06, 0.30, temp));
    c = lerp(c, ramp_next[2].rgb, smoothstep(0.28, 0.56, temp));
    c = lerp(c, ramp_next[3].rgb, smoothstep(0.54, 0.80, temp));
    c = lerp(c, ramp_next[4].rgb, smoothstep(0.78, 0.98, temp));
    return c;
}

float3 eval_ramp_prev(float temp) {
    float3 c = lerp(ramp_prev[0].rgb, ramp_prev[1].rgb, smoothstep(0.06, 0.30, temp));
    c = lerp(c, ramp_prev[2].rgb, smoothstep(0.28, 0.56, temp));
    c = lerp(c, ramp_prev[3].rgb, smoothstep(0.54, 0.80, temp));
    c = lerp(c, ramp_prev[4].rgb, smoothstep(0.78, 0.98, temp));
    return c;
}

float3 linear_to_srgb(float3 c) {
    float3 lo = c * 12.92;
    float3 hi = 1.055 * pow(max(c, (0.0).xxx), (1.0 / 2.4).xxx) - 0.055;
    return (c <= (0.0031308).xxx ? lo : hi);
}

float3 srgb_to_linear(float3 c) {
    float3 lo = c / 12.92;
    float3 hi = pow(max((c + (0.055).xxx) / 1.055, (0.0).xxx), (2.4).xxx);
    return (c <= (0.04045).xxx ? lo : hi);
}

float4 encode_output(float3 rgb_in, float a_in) {
    float final_a = clamp(a_in, 0.0, 1.0);
    float3 final_rgb = max(rgb_in, (0.0).xxx);
    float3 straight = (final_a > 1e-4 ? final_rgb / max(final_a, 1e-4) : (0.0).xxx);
    final_rgb = linear_to_srgb(clamp(straight, (0.0).xxx, (1.0).xxx)) * final_a;
    return float4(final_rgb, final_a);
}

float4 eval_flash(float2 q, float t) {
    float3 spark_rgb = (0.0).xxx;
    float spark_a = 0.0;

    if (spark_env > 0.005) {
        float2 sp = q - float2(0.0, -6.0);
        float sr = length(sp);
        float ang = atan2(sp.y, sp.x);
        float c4 = abs(cos(ang * 4.0 + t * 5.0));
        float c4_2 = c4 * c4;
        float c4_4 = c4_2 * c4_2;
        float c3 = abs(cos(ang * 3.0 - 1.1));
        float c3_2 = c3 * c3;
        float c3_4 = c3_2 * c3_2;
        float rays = (c4_4 * c4_4) * exp(-sr * (1.0 / 20.0))
                 + (c3_4 * c3_4 * c3_4) * exp(-sr * (1.0 / 28.0));
        float anamorphic = exp(-abs(sp.y) * (1.0 / 2.2) - abs(sp.x) * (1.0 / 46.0)) * 0.65;
        float flash = exp(-sr * sr * (1.0 / 44.0)) * 1.9 + rays * 0.38 + anamorphic * 0.5;
        spark_a = clamp(flash * spark_env, 0.0, 1.0);
        spark_rgb = col_spark_tint.rgb * flash * spark_env;
    }

    if (pulse_amp > 0.001) {
        float pulse_warp = (fbm2(q * 0.045 + float2(t * 1.4, -t * 1.8)) - 0.5) * 16.0;
        float pulse_d = abs(length(q - float2(0.0, -10.0)) + pulse_warp - pulse_r);
        float pulse_ring = exp(-(pulse_d * pulse_d) * (1.0 / 88.0)) * pulse_amp;
        spark_rgb += float3(1.05, 0.54, 0.12) * pulse_ring * 0.24;
        spark_a = clamp(spark_a + pulse_ring * 0.18, 0.0, 1.0);
    }

    return float4(spark_rgb, spark_a);
}

float4 eval_melting_wax_seal(float2 pt, float ign) {
    float seal_r = 86.0 * sc;
    float2 center = torch_pos + float2(0.0, -6.0 * sc);
    float2 sp = (pt - center) / seal_r;
    if (abs(sp.x) > 1.72 || sp.y < -1.72 || sp.y > 2.45) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }

    float melt_sq = melt * melt;

    float2 breach_p = (sp - float2(sway_n * 0.55, -0.08)) * float2(1.06, 0.84);
    float breach_n = (fbm3(sp * 3.4 + float2(-sway_n * 2.0, -t * 0.85)) - 0.5) * 0.38
                 + (vnoise(sp * 9.5 + float2(0.0, -t * 1.4)) - 0.5) * 0.07;
    float breach_d = length(breach_p) + breach_n - breach_r;
    float breach_mask = smoothstep(-0.045, 0.095, breach_d);

    float riv = 0.56 * fbm2(float2(sp.x * 3.8 + 1.9, 0.5))
            + 0.44 * vnoise(float2(sp.x * 10.5 - 0.7, 2.4));
    float y_grav = smoothstep(-0.85, 0.88, sp.y);
    float drip_drop = melt_sq * (0.42 + 1.55 * riv * riv) * (0.26 + 1.04 * y_grav);
    float lat_pull = (vnoise(float2(sp.x * 6.2, sp.y * 2.4 - melt * 3.4)) - 0.5) * 0.15 * melt;
    float cb = (breach_d - 0.08) * 10.0;
    float curl_band = exp(-(cb * cb)) * smoothstep(0.03, 0.22, melt);
    float2 radial_dir = normalize(sp - float2(0.0, -0.08) + float2(1e-4, 0.0));
    float2 lip_curl = radial_dir * (-0.065 * curl_band);

    float2 uv = float2(sp.x + lat_pull + lip_curl.x, sp.y - drip_drop + lip_curl.y) * 0.5 + float2(0.5, 0.5);
    float in_bounds = step(0.005, uv.x) * step(uv.x, 0.995) * step(0.005, uv.y) * step(uv.y, 0.995);
    float4 tex = seal_tex.SampleLevel(edge_samp, clamp(uv, (0.0).xx, (1.0).xx), 0.0);
    float wax_a = tex.a * in_bounds * breach_mask * fade_out;
    float3 wax_col = pow(abs(tex.rgb / max(tex.a, 0.001)), 2.2);

    float sp_r = length(sp);
    float env_cut = smoothstep(1.66, 0.98, sp_r);

    float sh_d = length(sp - float2(0.0, 0.07)) - 0.92;
    float sh_a = exp(-max(sh_d, 0.0) * 6.2) * 0.30 * (1.0 - melt) * env_cut * breach_mask;

    float up_bias = 0.74 + 0.42 * smoothstep(0.65, -0.95, sp.y);
    float back_glow = 0.0;
    float3 back_col = float3(0.78, 0.20, 0.022);
    if (back_heat > 0.001 && env_cut > 0.001) {
        float2 corona_p = (sp - float2(sway_n, -0.14)) * float2(1.04, 0.90);
        float corona_r = length(corona_p);
        float corona_warp = (fbm2(float2(sp.x * 2.8 - sway_n * 3.0, sp.y * 2.4 + t * 1.9)) - 0.5) * 0.24;
        float rim_d = max(corona_r + corona_warp - 0.86, 0.0);
        float rim_d2 = rim_d * rim_d;
        float back_glow_tight = exp(-rim_d2 * 15.0) * 0.76;
        float back_glow_wide = exp(-rim_d2 * 4.2) * 0.30;
        back_glow = (back_glow_tight + back_glow_wide) * up_bias * back_heat * flick * env_cut * breach_mask;
        back_col = lerp(float3(0.78, 0.20, 0.022), float3(1.18, 0.50, 0.085), clamp(back_glow_tight * 1.15, 0.0, 1.0));
    }

    float d_sss = (breach_d - 0.020) * (1.0 / 0.075);
    float d_bead = (breach_d - 0.120) * (1.0 / 0.075);
    float d_spec = (breach_d - 0.075) * (1.0 / 0.028);
    float sss_thin = exp(-(d_sss * d_sss)) * rim_active;
    float bead_ridge = exp(-(d_bead * d_bead)) * rim_active;
    float wet_spec = exp(-(d_spec * d_spec)) * rim_active * (0.72 + 0.32 * sin(atan2(sp.y, sp.x) * 5.0 + t * 2.0));
    float center_heat = exp(-dot(breach_p, breach_p) * 3.0) * heat_scale;
    float outer_rim_catch = smoothstep(0.78, 0.98, sp_r) * back_heat * up_bias * 0.18;

    wax_col *= (1.0 - bead_ridge * 0.26);
    wax_col += float3(1.15, 0.17, 0.015) * (sss_thin * 0.78 + center_heat * 0.44)
             + float3(0.96, 0.34, 0.05) * outer_rim_catch
             + float3(1.32, 0.80, 0.36) * wet_spec * 0.50;

    float3 drop_rgb = (0.0).xxx;
    float drop_a = 0.0;
    if (ign > 0.24 && ign < 0.63 && sp.y > 0.42) {
        float neck_ign_fade = smoothstep(0.54, 0.42, ign);
        for (int di = 0; di < 7; di++) {
            float fi = float(di);
            float dh1 = hash21(float2(fi * 13.7, 3.1));
            float dt = clamp((melt - dh1 * 0.30) * (1.0 / 0.66), 0.0, 1.0);
            if (dt > 0.03 && dt < 0.98) {
                float dh2 = hash21(float2(fi * 7.9, 17.3));
                float dh3 = hash21(float2(fi * 23.1, 5.7));
                float dx = lerp(-0.72, 0.72, dh3) + (dh2 - 0.5) * 0.14;
                if (abs(sp.x - dx) < 0.22) {
                    float y_anchor = 0.72 + 0.20 * sqrt(max(0.0, 1.0 - dx * dx));
                    float stretch = dt * dt * (1.08 + 0.52 * dh2);
                    float dy = y_anchor + stretch;
                    float rad = lerp(0.070 + 0.020 * dh1, 0.034, dt);

                    float2 rel = sp - float2(dx, dy);
                    float y_taper = clamp(-rel.y / max(rad * 1.9, 0.02), -0.45, 0.85);
                    float2 bulb_p = float2(rel.x * (1.22 + 0.46 * max(y_taper, 0.0)), rel.y * 0.74);
                    float bulb_len = length(bulb_p);
                    float d_bulb = bulb_len - rad;

                    float neck_life = (1.0 - smoothstep(0.44, 0.70, dt)) * neck_ign_fade;
                    float d_shape = d_bulb;
                    if (neck_life > 0.01) {
                        float2 neck_top = float2(dx, y_anchor - 0.04);
                        float2 neck_bot = float2(dx, dy - rad * 0.25);
                        float seg_t = clamp((sp.y - neck_top.y) / max(neck_bot.y - neck_top.y, 0.02), 0.0, 1.0);
                        float pinch = 1.0 - 0.58 * sin(seg_t * 3.14159265) * smoothstep(0.15, 0.65, dt);
                        float neck_w = lerp(0.038, 0.011, dt) * pinch * neck_life;
                        float d_neck = sd_segment(sp, neck_top, neck_bot) - neck_w;
                        d_shape = smin(d_bulb, d_neck, 0.048 * neck_life);
                    }

                    float dm = smoothstep(0.016, -0.010, d_shape) * smoothstep(0.0, 0.14, dt) * (1.0 - smoothstep(0.76, 1.0, dt)) * fade_out;
                    if (dm > 0.005) {
                        float norm_r = clamp(bulb_len / max(rad, 0.01), 0.0, 1.0);
                        float dome = sqrt(max(0.0, 1.0 - norm_r * norm_r));
                        float shade_y = clamp(rel.y / max(rad * 1.4, 0.02), -1.0, 1.0);
                        float bottom_ao = 0.62 + 0.38 * smoothstep(0.95, -0.40, shade_y);
                        float spec_dot = exp(-length(bulb_p - float2(-rad * 0.30, -rad * 0.26)) * 68.0);
                        float fire_top = exp(-max(rel.y + rad * 0.8, 0.0) * 14.0) * (1.0 - dt * 0.65) * 0.34;
                        float3 d_col = float3(0.36, 0.015, 0.010) * (0.36 + 0.84 * dome) * bottom_ao
                                  + float3(0.92, 0.14, 0.016) * fire_top
                                  + float3(1.30, 0.88, 0.66) * spec_dot * 0.72;
                        drop_rgb = d_col * dm + drop_rgb * (1.0 - dm);
                        drop_a = clamp(dm + drop_a * (1.0 - dm), 0.0, 1.0);
                    }
                }
            }
        }
    }

    float3 out_rgb = back_col * back_glow * (1.0 - wax_a);
    float out_a = clamp(sh_a + back_glow * 0.56 * (1.0 - wax_a), 0.0, 1.0);
    out_rgb = wax_col * wax_a + out_rgb * (1.0 - wax_a);
    out_a = clamp(wax_a + out_a * (1.0 - wax_a), 0.0, 1.0);
    out_rgb = drop_rgb + out_rgb * (1.0 - drop_a);
    out_a = clamp(drop_a + out_a * (1.0 - drop_a), 0.0, 1.0);
    return float4(out_rgb, out_a);
}

float4 fs_main(Sight sight) : SV_Target {
    float4 pos = sight.pos;
    float flicker = sight.fire.z;
    float2 pt = pos.xy * inv_dpi;

    float win_d = sd_rounded_box(pt - win * 0.5, win * 0.5, window_radius);
    float win_clip = smoothstep(0.75, -0.75, win_d);
    if (win_clip <= 0.001) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }

    float2 d = pt - torch_pos;
    float dist = length(d);
    float2 dir = d / max(dist, 1e-4);
    float2 q = d * inv_sc;

    float4 reveal_v = eval_reveal_frontier(d, dist, dir, ign, t);
    float bg_alpha = reveal_v.x;
    float front_dist = reveal_v.y;

    float2 heat_disp = float2(0.0, 0.0);
    float in_grid = q.y < 16.0 && q.y > -272.0 && abs(q.x) < 96.0 ? 1.0 : 0.0;
    if (in_grid > 0.0) {
        // The air above the flame is hot too, and bends what is seen through it.
        float2 below = look_uv(q + float2(0.0, 16.0)), e = float2(0.03, 0.02);
        float4 dx = look.SampleLevel(edge_samp, below + float2(e.x, 0.0), 3) - look.SampleLevel(edge_samp, below - float2(e.x, 0.0), 3);
        float4 dy = look.SampleLevel(edge_samp, below + float2(0.0, e.y), 3) - look.SampleLevel(edge_samp, below - float2(0.0, e.y), 3);
        heat_disp = float2(dx.r + dx.g + dx.a * 3.0, dy.r + dy.g + dy.a * 3.0) * brim(q) * 2.2 * sc;
    }
    float2 pt_ref = pt + heat_disp;

    float4 wt = sample_wood(pt_ref);
    float h0 = wt.r;
    float3 wood_n = float3(wt.g * 2.0 - 1.0, wt.b * 2.0 - 1.0, wt.a);
    float3 base_wood = float3(0.0100, 0.0070, 0.0045) * (0.85 + 0.28 * h0) * hall_dark;

    float nd = dist * inv_light_r;
    float d_near = dist * (inv_sc * (1.0 / 92.0));
    float pool_near = (1.0 / (1.0 + d_near * d_near)) * 0.125;
    float pool_mid  = (nd < 1.0 ? pow(max(1.0 - nd, 0.0), 2.25) * 0.095 : 0.0);
    float pool_far  = (nd < 1.3888889 ? pow(max(1.0 - nd * 0.72, 0.0), 3.1) * 0.042 : 0.0);
    float pool_total = pool_near + pool_mid + pool_far;

    float caustic = 0.96;
    float caustic_w = smoothstep(0.002, 0.014, pool_total * ambient_power);
    if (caustic_w > 0.0) {
        caustic = lerp(0.96, 0.92 + 0.08 * fbm2(d * 0.019 - float2(0.0, t * 1.20)), caustic_w);
    }

    float wood_style_mix = 1.0;
    float relight_wave = 1.0;
    float3 candle_lin = col_candle.rgb;
    float3 spec_lin = col_spec.rgb;
    float wave_pulse = 0.0;
    if (trans_active || is_relighting) {
        float r_norm = clamp(dist * inv_wave_r, 0.0, 1.25);
        float wave_warp_r = (fbm2(d * 0.014 - float2(0.0, t * 1.6)) - 0.5) * 0.18;
        if (trans_active) {
            wood_style_mix = smoothstep(r_norm + wave_warp_r - 0.30, r_norm + wave_warp_r + 0.16, f_blend * 1.50 - 0.08);
            candle_lin = lerp(col_prev_candle.rgb, candle_lin, wood_style_mix);
            spec_lin = lerp(col_prev_spec.rgb, spec_lin, wood_style_mix);
            wave_pulse = 4.0 * wood_style_mix * (1.0 - wood_style_mix) * trans_env * 0.28;
        }
        if (is_relighting) {
            relight_wave = smoothstep(r_norm + wave_warp_r - 0.22, r_norm + wave_warp_r + 0.14, sp_t * 1.55 - 0.06);
        }
    }
    float light_energy = pool_total * ambient_power * relight_wave * (flicker + wave_pulse) * caustic;

    float3 l_pos = float3(torch_pos + sight.fire.xy * float2(1.0, 0.6) * sc, 78.0 * sc);
    float3 l_dir = normalize(l_pos - float3(pt_ref, 0.0));
    float ndotl = max(dot(wood_n, l_dir), 0.0);
    float wood_spec = 0.0;
    if (light_energy > 0.0005) {
        float3 half_v = normalize(l_dir + float3(0.0, 0.0, 1.0));
        float ndoth = max(dot(wood_n, half_v), 0.0);
        if (ndoth > 0.65) {
            wood_spec = pow(ndoth, lerp(24.0, 48.0, h0)) * (0.28 + 0.52 * h0);
        }
    }

    float3 ember_pool_col = (0.0).xxx;
    if (flame_dim > 0.001 && dot(q, q) < 62500.0) {
        float2 ep = (q - float2(0.0, -6.0)) * float2(1.0, 1.05);
        ember_pool_col = col_ramp28.rgb * exp(-dot(ep, ep) * (1.0 / 4624.0)) * (flame_dim * ember_breath * 0.16);
    }

    float3 front_contrib = (0.0).xxx;
    if (sweep_active > 0.001 && abs(front_dist) < 36.0) {
        float ember_vein = pow(smoothstep(0.42, 0.80, h0), 1.8);
        float fd_f = front_dist * (1.0 / 11.0);
        float front_band = exp(-(fd_f * fd_f)) * sweep_active;
        float3 front_col = lerp(float3(0.78, 0.18, 0.020), float3(1.35, 0.66, 0.12), ember_vein);
        front_contrib = front_col * front_band * (0.20 + 0.28 * ember_vein);
    }

    float3 diffuse_lit = candle_lin * light_energy * (0.34 + 0.74 * ndotl);
    float3 specular_lit = spec_lin * wood_spec * light_energy * 0.45;
    float3 wood_col = base_wood
        + diffuse_lit
        + specular_lit
        + ember_pool_col * (0.55 + 0.65 * ndotl)
        + front_contrib;

    float sconce_alpha = 0.0;
    float3 sconce_col = (0.0).xxx;
    if (sconce_vis > 0.001 && abs(q.x) < 18.5 && q.y > -16.5 && q.y < 103.0) {
        float shaft_t = clamp((q.y - 12.0) * (1.0 / 84.0), 0.0, 1.0);
        float shaft_half_w = lerp(5.4, 3.1, shaft_t);
        float shaft_d = max(abs(q.x) - shaft_half_w, max(12.0 - q.y, q.y - 96.0));
        float shaft_m = smoothstep(1.1, -0.7, shaft_d);

        float pommel_d = length((q - float2(0.0, 95.0)) * float2(1.0, 1.35)) - 4.8;
        float pommel_m = smoothstep(1.0, -0.7, pommel_d);

        float collar_d = sd_rounded_box(q - float2(0.0, 15.5), float2(9.0, 3.6), 1.8);
        float collar_m = smoothstep(1.0, -0.7, collar_d);

        float cup_t = clamp((q.y + 4.0) * (1.0 / 17.0), 0.0, 1.0);
        float cup_half_w = lerp(14.5, 8.2, cup_t * cup_t);
        float cup_d = max(abs(q.x) - cup_half_w, max(-4.0 - q.y, q.y - 13.0));
        float cup_m = smoothstep(1.1, -0.7, cup_d);

        float rim_d = sd_rounded_box(q - float2(0.0, -3.5), float2(15.8, 2.2), 1.2);
        float rim_m = smoothstep(1.0, -0.7, rim_d);

        float p_l = sd_segment(q, float2(-13.5, -2.0), float2(-11.2, -13.5)) - 1.35;
        float p_c = sd_segment(q, float2(0.0, -2.0), float2(0.0, -11.0)) - 1.25;
        float p_r = sd_segment(q, float2(13.5, -2.0), float2(11.2, -13.5)) - 1.35;
        float prong_m = smoothstep(0.9, -0.6, min(min(p_l, p_c), p_r));

        float iron_mask = clamp(max(max(shaft_m, pommel_m), max(max(collar_m, cup_m), max(rim_m, prong_m))), 0.0, 1.0);
        if (iron_mask > 0.001) {
            float nx = clamp(q.x / max(lerp(shaft_half_w, cup_half_w, step(q.y, 14.0)), 3.0), -1.0, 1.0);
            float cyl = sqrt(max(0.0, 1.0 - nx * nx * 0.82));
            float forge_tex = 0.82 + 0.36 * fbm2(q * 0.25);
            float wrap_band = 0.88 + 0.12 * sin(q.y * 0.9 + q.x * 0.45);
            float top_lit = exp(-max(q.y + 8.0, 0.0) * (1.0 / 28.0)) * ambient_power * flicker;
            float rim_spec = pow(1.0 - cyl, 1.8) * top_lit * 0.85;
            float center_spec = cyl * cyl * cyl * top_lit * 0.48;

            float3 iron_base = float3(0.022, 0.017, 0.014) * (0.45 + 0.55 * cyl) * forge_tex * wrap_band;
            float3 heated_rim = col_rim_ramp.rgb * smoothstep(4.0, -7.0, q.y) * max(flame_power, (0.22 + gust_coal * 0.45) * flame_dim) * 0.50;
            sconce_col = iron_base + candle_lin * (rim_spec + center_spec) + heated_rim;
            sconce_alpha = iron_mask * sconce_vis;
        }
    }

    float coal_glow = 0.0;
    float3 coal_rgb = (0.0).xxx;
    if (sconce_vis > 0.001 && abs(q.x) < 15.0 && q.y > -16.0 && q.y < 5.0) {
        float coal_d = length((q - float2(0.0, -5.5)) * float2(0.85, 1.25)) - 9.2;
        float coal_m = smoothstep(2.5, -2.0, coal_d) * sconce_vis;
        if (coal_m > 0.001) {
            float coal_n = fbm2(q * 0.35 + float2(0.0, t * 0.9));
            coal_glow = coal_m * coal_power * (0.55 + 0.65 * coal_n) * flicker;
            float coal_temp = lerp(0.75, clamp(0.18 + 0.28 * coal_n * ember_breath, 0.14, 0.46), flame_dim);
            float3 c_ramp = eval_ramp_next(coal_temp);
            if (trans_active) {
                c_ramp = lerp(eval_ramp_prev(coal_temp), c_ramp, coal_style_mix);
            }
            coal_rgb = c_ramp * coal_glow * lerp(0.85, 1.45, flame_dim);
        }
    }

    float3 fire_rgb = (0.0).xxx;
    float smoke_a = 0.0;
    float3 smoke_rgb = (0.0).xxx;
    if (in_grid > 0.0) {
        float2 uv = look_uv(q);
        float4 seen = soft(uv, 0);
        float3 bloom = (soft(uv, 2).rgb * 0.12 + soft(uv, 3).rgb * 0.10 + soft(uv, 4).rgb * 0.09) * brim(q);
        fire_rgb = seen.rgb + bloom;
        smoke_a = seen.a;
        smoke_rgb = float3(0.130, 0.125, 0.122) * lerp(0.35, 1.0, flame_dim) + candle_lin * light_energy * 0.8 + bloom * 0.7
                  + col_ramp28.rgb * exp(q.y * 0.03) * ember_breath * 0.45 * flame_dim;
    }
    float fire_alpha = clamp(max(fire_rgb.r, max(fire_rgb.g, fire_rgb.b)) * 1.1, 0.0, 1.0);

    float4 spk = eval_flash(q, t);

    float halo_energy = 0.0;
    float3 halo_rgb = (0.0).xxx;
    if (flame_power > 0.005) {
        float2 halo_v = (q - float2(sight.fire.x * 0.8, lerp(-22.0, sight.fire.y, 0.5))) * float2(1.0, 0.82);
        float halo_r2 = dot(halo_v, halo_v);
        if (halo_r2 < 608400.0) {
            float halo_r = sqrt(halo_r2);
            float halo_bound = lerp(smoothstep(nearest_edge, nearest_edge * 0.38, halo_r), 1.0, settle);
            float halo_outer = smoothstep(780.0, 340.0, halo_r);
            float fp_fl = flame_power * flicker;
            float halo_tight = exp(-halo_r * inv_halo_tight) * (0.34 * fp_fl);
            float halo_wide  = exp(-halo_r * inv_halo_wide) * (0.14 * fp_fl);
            halo_energy = (halo_tight + halo_wide) * halo_bound * halo_outer;
            float3 halo_ramp = col_ramp46.rgb;
            if (trans_active) {
                halo_ramp = lerp(col_prev_ramp46.rgb, halo_ramp, wood_style_mix);
            }
            halo_rgb = lerp(halo_ramp, candle_lin, clamp(halo_tight * 1.4, 0.0, 1.0));
        }
    }

    float3 bg_rgb = smoke_rgb * smoke_a + wood_col * (1.0 - smoke_a);
    float3 sc_rgb = sconce_col * sconce_alpha + coal_rgb;
    float sc_a = clamp(sconce_alpha + coal_glow * 0.55 * (1.0 - sconce_alpha), 0.0, 1.0);
    float halo_a = clamp(halo_energy * 0.72, 0.0, 0.78);
    float3 fire_out_rgb = fire_rgb + halo_rgb * halo_energy * 0.82 * (1.0 - fire_alpha * 0.45) * (1.0 - sconce_alpha * 0.72);
    float fire_out_a = clamp(fire_alpha + halo_a * (1.0 - fire_alpha) * (1.0 - sconce_alpha * 0.72), 0.0, 1.0);

    float3 acc_rgb = sc_rgb + bg_rgb * (1.0 - sc_a);
    acc_rgb = fire_out_rgb + acc_rgb * (1.0 - fire_out_a * 0.65);
    acc_rgb += spk.rgb;

    float3 toned = acc_rgb / ((1.0).xxx + max(acc_rgb, (0.0).xxx) * 0.34);
    return encode_output(toned * win_clip, win_clip);
}

float4 fs_ignite(Sight sight) : SV_Target {
    float4 pos = sight.pos;
    float2 pt = pos.xy * inv_dpi;

    if (ign >= 0.999) {
        float2 pt_full = pos.xy * inv_dpi;
        float4 ui_raw = ui_tex.Load(int3(pos.xy, 0));
        if (ui_raw.a <= 0.001) {
            return float4(0.0, 0.0, 0.0, 0.0);
        }
        float dim = flame_dim;
        if (dim <= 0.001 && !is_relighting) {
            return ui_raw;
        }

        float2 d = pt_full - torch_pos;
        float2 q = d * inv_sc;
        float dist2 = dot(d, d);
        float dist = sqrt(dist2);
        float r_norm = clamp(dist * inv_max_r, 0.0, 1.25);

        float local_dim = dim;
        if (is_snuffing || is_relighting) {
            float wave_w = (fbm2(d * 0.012 - float2(0.0, t * 1.2)) - 0.5) * 0.16;
            if (is_snuffing) {
                float ramp_in = smoothstep(0.0, 0.14, sp_t);
                float inward = smoothstep((1.05 - r_norm) + wave_w - 0.22, (1.05 - r_norm) + wave_w + 0.18, sp_t * 1.55 - 0.16);
                local_dim = clamp(lerp(dim, max(dim, inward), ramp_in), 0.0, 1.0);
            } else {
                float outward_clear = smoothstep(
                    r_norm + wave_w - 0.20,
                    r_norm + wave_w + 0.16,
                    (sp_t - 0.06) * 1.62 - 0.14
                ) * smoothstep(0.06, 0.18, sp_t);
                local_dim = clamp(min(dim, 1.0 - outward_clear) * (1.0 - smoothstep(0.88, 1.0, sp_t)), 0.0, 1.0);
            }
        }

        float3 lin_rgb = ui_raw.rgb;
        float3 straight = (ui_raw.a > 1e-4 ? ui_raw.rgb / max(ui_raw.a, 1e-4) : (0.0).xxx);
        lin_rgb = srgb_to_linear(clamp(straight, (0.0).xxx, (1.0).xxx)) * ui_raw.a;

        float breath = col_candle.w;
        float3 ember_col = col_candle.rgb;

        float2 coal_v = (q - float2(0.0, -6.0)) * float2(1.0, 1.05);
        float core_keep = exp(-dot(coal_v, coal_v) * (1.0 / 2116.0));
        float smoke = q.y < 16.0 && q.y > -272.0 && abs(q.x) < 96.0 ? soft(look_uv(q), 0).a : 0.0;
        float smoke_col_keep = min(smoke * 2.4, 0.74);
        float torch_protect = clamp(max(core_keep, smoke_col_keep), 0.0, 1.0);

        float er_rad = 175.0 * sc;
        float ember_reach = exp(-dist2 / (er_rad * er_rad)) * breath;
        float topbar_lift = smoothstep(stage_top + 18.0, stage_top - 6.0, pt_full.y) * 0.09;
        float corner_vig = clamp(1.0 - r_norm * 0.38, 0.60, 1.0);
        float dark_gain = clamp((0.145 + 0.44 * ember_reach + topbar_lift) * corner_vig, 0.09, 0.92);
        float gain = lerp(1.0, lerp(dark_gain, 1.0, torch_protect), local_dim);

        float lum = dot(lin_rgb, float3(0.2126, 0.7152, 0.0722));
        float3 shadow_desat = lerp(
            lin_rgb,
            float3(lum * 0.88, lum * 0.93, lum * 1.06),
            local_dim * (1.0 - ember_reach) * (1.0 - torch_protect) * 0.42
        );
        float3 ember_tint = lerp(
            (1.0).xxx,
            lerp(float3(0.86, 0.90, 1.02), ember_col * 1.15 + float3(0.45, 0.36, 0.28), ember_reach),
            local_dim * (1.0 - torch_protect)
        );
        float3 out_lin = shadow_desat * gain * ember_tint;

        float veil = smoke * local_dim * 0.45;
        out_lin = lerp(out_lin, lerp(ember_col * 0.18 + 0.082, float3(0.080, 0.081, 0.088), saturate(-q.y / 240.0)), veil);

        return encode_output(out_lin, ui_raw.a);
    }

    float win_d = sd_rounded_box(pt - win * 0.5, win * 0.5, window_radius);
    float win_clip = smoothstep(0.75, -0.75, win_d);
    if (win_clip <= 0.001) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }

    float2 d = pt - torch_pos;
    float dist = length(d);
    float2 dir = d / max(dist, 1e-4);

    float4 reveal_v = eval_reveal_frontier(d, dist, dir, ign, t);
    float reveal = reveal_v.x;
    float front_dist = reveal_v.y;
    float detail_warp = reveal_v.z;
    float fine_warp = reveal_v.w;

    float4 ui_raw = ui_tex.Load(int3(pos.xy, 0));

    float3 comp_rgb = ui_raw.rgb * reveal;
    float comp_a = ui_raw.a * reveal;

    if (sweep_active > 0.001 && abs(front_dist) < 36.0) {
        float h0 = sample_wood(pt).r;
        float ember_vein = pow(smoothstep(0.42, 0.80, h0), 1.8);

        float fd_c = (front_dist - 2.0) * (1.0 / 8.5);
        float char_band = exp(-(fd_c * fd_c)) * sweep_active;
        float char_tex = 0.60 + 0.40 * clamp(detail_warp + 0.5, 0.0, 1.0);
        float3 smoke_fringe_rgb = float3(0.022, 0.012, 0.007) * char_band * char_tex;
        float smoke_fringe_a = clamp(char_band * char_tex * 0.68, 0.0, 0.72);
        if (smoke_fringe_a > 0.001) {
            float4 fringe_enc = encode_output(smoke_fringe_rgb * win_clip, smoke_fringe_a * win_clip);
            comp_rgb = comp_rgb + fringe_enc.rgb * (1.0 - comp_a);
            comp_a = clamp(comp_a + fringe_enc.a * (1.0 - comp_a), 0.0, 1.0);
        }

        float ember_flick = 0.68 + 0.52 * clamp(fine_warp + 0.55, 0.0, 1.0);
        float fd_e = (front_dist + 2.5) * (1.0 / 4.2);
        float ember_line = exp(-(fd_e * fd_e)) * sweep_active * ember_flick * (0.45 + 0.85 * ember_vein);
        float3 edge_ember_rgb = lerp(float3(0.95, 0.24, 0.025), float3(1.45, 0.84, 0.22), clamp(ember_vein + 0.25, 0.0, 1.0)) * ember_line * 0.82;
        float edge_ember_a = clamp(ember_line * 0.72, 0.0, 0.80);
        if (edge_ember_a > 0.001) {
            float3 ember_toned = edge_ember_rgb / ((1.0).xxx + max(edge_ember_rgb, (0.0).xxx) * 0.34);
            float4 ember_enc = encode_output(ember_toned * win_clip, edge_ember_a * win_clip);
            comp_rgb = ember_enc.rgb + comp_rgb * (1.0 - ember_enc.a * 0.45);
            comp_a = clamp(ember_enc.a + comp_a * (1.0 - ember_enc.a), 0.0, 1.0);
        }
    }

    if (ign < 0.64) {
        if (behind_w > 0.001) {
            float4 spk = eval_flash(d * inv_sc, t);
            float3 b_rgb = spk.rgb * behind_w;
            float b_a = clamp(spk.a * behind_w, 0.0, 1.0);
            if (b_a > 0.001 || dot(b_rgb, (1.0).xxx) > 0.001) {
                float3 b_toned = b_rgb / ((1.0).xxx + max(b_rgb, (0.0).xxx) * 0.34);
                float4 b_enc = encode_output(b_toned * win_clip, b_a * win_clip);
                comp_rgb = b_enc.rgb + comp_rgb * (1.0 - b_enc.a);
                comp_a = clamp(b_enc.a + comp_a * (1.0 - b_enc.a), 0.0, 1.0);
            }
        }

        float4 seal = eval_melting_wax_seal(pt, ign);
        if (seal.a > 0.001) {
            float3 seal_toned = seal.rgb / ((1.0).xxx + max(seal.rgb, (0.0).xxx) * 0.28);
            float4 seal_enc = encode_output(seal_toned * win_clip, seal.a * win_clip);
            comp_rgb = seal_enc.rgb + comp_rgb * (1.0 - seal_enc.a);
            comp_a = clamp(seal_enc.a + comp_a * (1.0 - seal_enc.a), 0.0, 1.0);
        }
    }

    return float4(
        clamp(comp_rgb, (0.0).xxx, (1.0).xxx),
        clamp(comp_a, 0.0, 1.0)
    );
}

struct Speck { float4 pos : SV_Position; float2 q : Q; nointerpolation float4 line_ : LINE; nointerpolation float4 ink : INK; };

Speck vs_mote(uint v : SV_VertexID, uint n : SV_InstanceID) {
    Mote m = motes[n];
    Speck o = (Speck)0;
    if (m.age < 0.0 || m.age >= m.life) return o;
    float left = 1.0 - m.age / m.life;
    float2 tail = -m.speed * 0.022;
    float len = length(tail);
    float2 along = len > 0.01 ? tail / len : float2(0.0, 1.0), across = float2(-along.y, along.x);
    float size = m.size * (0.55 + 0.45 * left), wide = size * 2.6;
    o.q = m.at + (v & 1 ? tail + along * wide : -along * wide) + across * (v & 2 ? wide : -wide);
    o.line_ = float4(m.at, tail);
    float shine = (0.72 + 0.28 * sin(t * 21.0 + n * 4.7)) * smoothstep(0.0, 0.25, left) * 1.5;
    o.ink = float4(lerp(ramp_next[1].rgb, ramp_next[4].rgb, left * left) * shine, 1.0 / (size * size));
    float2 at = (torch_pos + o.q * sc) / win;
    o.pos = float4(at.x * 2.0 - 1.0, 1.0 - at.y * 2.0, 0.0, 1.0);
    return o;
}

float4 fs_mote(Speck s) : SV_Target {
    float2 pa = s.q - s.line_.xy, ba = s.line_.zw;
    float h = saturate(dot(pa, ba) / max(dot(ba, ba), 1e-4));
    float2 d = pa - ba * h;
    float3 c = s.ink.rgb * exp(-dot(d, d) * s.ink.w) * (1.0 - h * 0.7);
    c = linear_to_srgb(c / (1.0 + c * 0.34));
    return float4(c, max(c.r, max(c.g, c.b)) * 0.7);
}
