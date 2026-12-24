cbuffer Block : register(b0) {
    float2 win; float2 torch_pos;
    float stage_top, flame_dim, t, ign;
    float inv_dpi, sc, inv_sc, window_radius;
    float f_blend, sp_t, elapsed, warm;
    float fuel, coals, wind, pose;
    float4 stir;
    float mote_count, mote_speed, sconce_vis, ember_breath;
    float flame_power, ambient_power, hall_dark, inv_light_r;
    float r_front, settled_solid, outer_soft, inner_soft;
    float noise_amp, settle, sweep_active, bg_scale;
    float spark_env, behind_w, pulse_r, pulse_amp;
    float trans_active, is_snuffing, is_relighting, inv_wave_r;
    float trans_env, coal_style_mix, gust_coal, coal_power;
    float inv_halo_tight, inv_halo_wide, nearest_edge, inv_max_r;
    float melt, fade_out, flick, sway_n;
    float breach_r, back_heat, rim_active, heat_scale;
    float4 col_candle, col_spec, col_prev_candle, col_prev_spec, col_ramp28, col_rim_ramp, col_ramp46, col_prev_ramp46, col_spark_tint;
    float4 ramp_next[5], ramp_prev[5];
};

struct Mote { float2 at, speed; float age, life, size, heat; };

static const float2 CELLS = { 256, 384 };
static const float CELL = 0.75;
static const float2 CORNER = { -96, -272 };
