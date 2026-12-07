#include "goat_dsp.h"
#include "goat_math.h"

#include <string.h>

static const float kDefaultBandFreqs[GOAT_EQ_MAX_BANDS] = {
    32.0f, 64.0f, 125.0f, 250.0f, 500.0f, 1000.0f, 2000.0f, 4000.0f,
    8000.0f, 16000.0f, 100.0f, 350.0f, 1500.0f, 3000.0f, 6000.0f, 12000.0f,
    45.0f, 180.0f, 750.0f, 2500.0f, 5000.0f, 9000.0f, 14000.0f, 18000.0f
};

void goat_chain_config_default(goat_chain_config_t *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->bypass = 0u;
    cfg->profile_mode = GOAT_MODE_MUSIC;
    cfg->eq_enabled = 1u;
    cfg->preamp_db = 0.0f;
    cfg->solo_band = -1;

    for (uint32_t i = 0; i < GOAT_EQ_MAX_BANDS; ++i) {
        cfg->eq_bands[i].enabled = 0u;
        cfg->eq_bands[i].type = GOAT_EQ_BELL;
        cfg->eq_bands[i].freq_hz = kDefaultBandFreqs[i];
        cfg->eq_bands[i].gain_db = 0.0f;
        cfg->eq_bands[i].q = 1.0f;
        cfg->eq_bands[i].slope_db = 12u;
    }

    cfg->warmth.enabled = 0u;
    cfg->warmth.model = GOAT_WARMTH_TRIODE_TUBE;
    cfg->warmth.drive = 0.35f;
    cfg->warmth.mix = 1.0f;

    cfg->comp.enabled = 0u;
    cfg->comp.auto_makeup = 0u;
    cfg->comp.threshold_db = -18.0f;
    cfg->comp.ratio = 3.0f;
    cfg->comp.knee_db = 6.0f;
    cfg->comp.attack_ms = 8.0f;
    cfg->comp.release_ms = 120.0f;
    cfg->comp.makeup_db = 0.0f;
    cfg->comp.sidechain_hpf_hz = 100.0f;
    cfg->comp.mix = 1.0f;

    cfg->limiter.enabled = 1u;
    cfg->limiter.mode = GOAT_LIMITER_LOOKAHEAD;
    cfg->limiter.ceiling_db = -0.3f;
    cfg->limiter.release_ms = 60.0f;
    cfg->limiter.lookahead_ms = 1.5f;
}

void goat_chain_sanitize_config(goat_chain_config_t *cfg, double sample_rate) {
    double max_f = (sample_rate >= 8000.0) ? (sample_rate * 0.48) : 22000.0;
    cfg->bypass = cfg->bypass ? 1u : 0u;
    cfg->profile_mode = (cfg->profile_mode == GOAT_MODE_GAMING) ? GOAT_MODE_GAMING : GOAT_MODE_MUSIC;
    cfg->eq_enabled = cfg->eq_enabled ? 1u : 0u;
    cfg->preamp_db = goat_clampf(cfg->preamp_db, -24.0f, 24.0f);
    if (cfg->solo_band < -1 || cfg->solo_band >= (int32_t)GOAT_EQ_MAX_BANDS) {
        cfg->solo_band = -1;
    }

    for (uint32_t i = 0; i < GOAT_EQ_MAX_BANDS; ++i) {
        goat_eq_band_config_t *b = &cfg->eq_bands[i];
        b->enabled = b->enabled ? 1u : 0u;
        if (b->type > GOAT_EQ_TILT_SHELF) b->type = GOAT_EQ_BELL;
        b->freq_hz = goat_clampf(b->freq_hz, 10.0f, (float)max_f);
        b->gain_db = goat_clampf(b->gain_db, -30.0f, 30.0f);
        b->q = goat_clampf(b->q, 0.1f, 30.0f);
        b->slope_db = (b->slope_db == 0u) ? 12u : goat_sanitize_slope_db(b->slope_db);
    }

    cfg->warmth.enabled = cfg->warmth.enabled ? 1u : 0u;
    if (cfg->warmth.model > GOAT_WARMTH_CONSOLE_XFORM) {
        cfg->warmth.model = GOAT_WARMTH_TRIODE_TUBE;
    }
    cfg->warmth.drive = goat_clampf(cfg->warmth.drive, 0.0f, 1.0f);
    cfg->warmth.mix = goat_clampf(cfg->warmth.mix, 0.0f, 1.0f);

    cfg->comp.enabled = cfg->comp.enabled ? 1u : 0u;
    cfg->comp.auto_makeup = cfg->comp.auto_makeup ? 1u : 0u;
    cfg->comp.threshold_db = goat_clampf(cfg->comp.threshold_db, -60.0f, 0.0f);
    cfg->comp.ratio = goat_clampf(cfg->comp.ratio, 1.0f, 20.0f);
    cfg->comp.knee_db = goat_clampf(cfg->comp.knee_db, 0.0f, 18.0f);
    cfg->comp.attack_ms = goat_clampf(cfg->comp.attack_ms, 0.1f, 200.0f);
    cfg->comp.release_ms = goat_clampf(cfg->comp.release_ms, 5.0f, 1500.0f);
    cfg->comp.makeup_db = goat_clampf(cfg->comp.makeup_db, -12.0f, 24.0f);
    cfg->comp.sidechain_hpf_hz = (cfg->comp.sidechain_hpf_hz < 15.0f)
        ? 0.0f
        : goat_clampf(cfg->comp.sidechain_hpf_hz, 20.0f, 300.0f);
    cfg->comp.mix = goat_clampf(cfg->comp.mix, 0.0f, 1.0f);

    cfg->limiter.enabled = cfg->limiter.enabled ? 1u : 0u;
    cfg->limiter.mode = (cfg->limiter.mode == GOAT_LIMITER_LOOKAHEAD)
        ? GOAT_LIMITER_LOOKAHEAD
        : GOAT_LIMITER_ZERO_LATENCY;
    cfg->limiter.ceiling_db = goat_clampf(cfg->limiter.ceiling_db, -12.0f, -0.05f);
    cfg->limiter.release_ms = goat_clampf(cfg->limiter.release_ms, 5.0f, 1000.0f);
    cfg->limiter.lookahead_ms = goat_clampf(cfg->limiter.lookahead_ms, 0.0f, 3.0f);
}

void goat_chain_init(goat_chain_state_t *st, double sample_rate) {
    memset(st, 0, sizeof(*st));
    st->sample_rate = (sample_rate >= 8000.0) ? sample_rate : 48000.0;
    st->smooth_coeff = goat_param_smooth_coeff(st->sample_rate);
    st->preamp_lin = 1.0;
    st->preamp_target = 1.0;
    st->bypass_wet = 1.0;
    st->bypass_target = 1.0;

    goat_eq_init(&st->eq, st->sample_rate);
    goat_warmth_init(&st->warmth, st->sample_rate);
    goat_comp_init(&st->comp, st->sample_rate);
    goat_limiter_init(&st->limiter, st->sample_rate);

    goat_chain_config_t def;
    goat_chain_config_default(&def);
    goat_chain_set_config(st, &def);
    goat_chain_reset(st);

    st->telemetry.sample_rate = (uint32_t)(st->sample_rate + 0.5);
}

void goat_chain_reset(goat_chain_state_t *st) {
    goat_eq_reset(&st->eq);
    goat_warmth_reset(&st->warmth);
    goat_comp_reset(&st->comp);
    goat_limiter_reset(&st->limiter);
    st->preamp_lin = st->preamp_target;
    st->bypass_wet = st->bypass_target;
    st->telemetry.input_peak_db[0] = (float)GOAT_FLOOR_DB;
    st->telemetry.input_peak_db[1] = (float)GOAT_FLOOR_DB;
    st->telemetry.input_rms_db[0] = (float)GOAT_FLOOR_DB;
    st->telemetry.input_rms_db[1] = (float)GOAT_FLOOR_DB;
    st->telemetry.output_peak_db[0] = (float)GOAT_FLOOR_DB;
    st->telemetry.output_peak_db[1] = (float)GOAT_FLOOR_DB;
    st->telemetry.output_rms_db[0] = (float)GOAT_FLOOR_DB;
    st->telemetry.output_rms_db[1] = (float)GOAT_FLOOR_DB;
    st->telemetry.comp_gr_db = 0.0f;
    st->telemetry.limiter_gr_db = 0.0f;
    st->telemetry.limiter_hit = 0u;
    st->telemetry.warmth_sat_pct = 0.0f;
}

void goat_chain_set_config(goat_chain_state_t *st, const goat_chain_config_t *cfg) {
    goat_chain_config_t clean = *cfg;
    goat_chain_sanitize_config(&clean, st->sample_rate);
    st->cfg = clean;
    st->preamp_target = goat_db_to_lin((double)clean.preamp_db);
    st->bypass_target = clean.bypass ? 0.0 : 1.0;

    goat_eq_set_config(&st->eq, clean.eq_enabled, clean.solo_band, clean.eq_bands);
    goat_warmth_set_config(&st->warmth, &clean.warmth);
    goat_comp_set_config(&st->comp, &clean.comp);
    goat_limiter_set_config(&st->limiter, &clean.limiter);
}

static inline void chain_process_frame(
    goat_chain_state_t *st,
    double in_l,
    double in_r,
    double *out_l,
    double *out_r,
    double *in_pk_l, double *in_pk_r,
    double *in_sq_l, double *in_sq_r,
    double *out_pk_l, double *out_pk_r,
    double *out_sq_l, double *out_sq_r,
    float *min_comp_gr,
    float *min_lim_gr,
    uint32_t *lim_hit
) {
    in_l = goat_sanitize_sample(in_l);
    in_r = goat_sanitize_sample(in_r);

    double al = fabs(in_l);
    double ar = fabs(in_r);
    if (al > *in_pk_l) *in_pk_l = al;
    if (ar > *in_pk_r) *in_pk_r = ar;
    *in_sq_l += in_l * in_l;
    *in_sq_r += in_r * in_r;

    const double s = st->smooth_coeff;
    st->preamp_lin += (st->preamp_target - st->preamp_lin) * s;
    st->bypass_wet += (st->bypass_target - st->bypass_wet) * s;

    double l = in_l * st->preamp_lin;
    double r = in_r * st->preamp_lin;

    /* 1. Parametric EQ -> 2. Neural Analog Warmth -> 3. Stereo-Linked Compressor -> 4. Brickwall Limiter */
    goat_eq_process_sample(&st->eq, &l, &r);
    goat_warmth_process_sample(&st->warmth, &l, &r);
    goat_comp_process_sample(&st->comp, &l, &r);
    goat_limiter_process_sample(&st->limiter, &l, &r);

    if (st->comp.last_gr_db < *min_comp_gr) *min_comp_gr = st->comp.last_gr_db;
    if (st->limiter.last_gr_db < *min_lim_gr) *min_lim_gr = st->limiter.last_gr_db;
    if (st->limiter.last_hit) *lim_hit = 1u;

    /* Click-free global bypass crossfade */
    if (st->bypass_wet >= 0.999999) {
        *out_l = l;
        *out_r = r;
    } else if (st->bypass_wet <= 1e-6) {
        *out_l = in_l;
        *out_r = in_r;
    } else {
        *out_l = in_l + st->bypass_wet * (l - in_l);
        *out_r = in_r + st->bypass_wet * (r - in_r);
    }

    *out_l = goat_sanitize_sample(*out_l);
    *out_r = goat_sanitize_sample(*out_r);

    double ol = fabs(*out_l);
    double or_ = fabs(*out_r);
    if (ol > *out_pk_l) *out_pk_l = ol;
    if (or_ > *out_pk_r) *out_pk_r = or_;
    *out_sq_l += (*out_l) * (*out_l);
    *out_sq_r += (*out_r) * (*out_r);
}

static void finalize_telemetry(
    goat_chain_state_t *st,
    size_t num_frames,
    double in_pk_l, double in_pk_r,
    double in_sq_l, double in_sq_r,
    double out_pk_l, double out_pk_r,
    double out_sq_l, double out_sq_r,
    float min_comp_gr,
    float min_lim_gr,
    uint32_t lim_hit
) {
    double inv_n = (num_frames > 0u) ? (1.0 / (double)num_frames) : 1.0;
    st->telemetry.input_peak_db[0] = (float)goat_lin_to_db(in_pk_l);
    st->telemetry.input_peak_db[1] = (float)goat_lin_to_db(in_pk_r);
    st->telemetry.input_rms_db[0] = (float)goat_lin_to_db(sqrt(in_sq_l * inv_n));
    st->telemetry.input_rms_db[1] = (float)goat_lin_to_db(sqrt(in_sq_r * inv_n));
    st->telemetry.output_peak_db[0] = (float)goat_lin_to_db(out_pk_l);
    st->telemetry.output_peak_db[1] = (float)goat_lin_to_db(out_pk_r);
    st->telemetry.output_rms_db[0] = (float)goat_lin_to_db(sqrt(out_sq_l * inv_n));
    st->telemetry.output_rms_db[1] = (float)goat_lin_to_db(sqrt(out_sq_r * inv_n));
    st->telemetry.comp_gr_db = min_comp_gr;
    st->telemetry.limiter_gr_db = min_lim_gr;
    st->telemetry.limiter_hit = lim_hit;
    st->telemetry.warmth_sat_pct = st->warmth.last_sat_pct;
    st->telemetry.sample_rate = (uint32_t)(st->sample_rate + 0.5);
    st->telemetry.frames_processed += (uint64_t)num_frames;
}

void goat_chain_process_interleaved_f32(
    goat_chain_state_t *st,
    float *interleaved_stereo,
    size_t num_frames
) {
    if (!st || !interleaved_stereo || num_frames == 0u) {
        return;
    }

    double in_pk_l = 0.0, in_pk_r = 0.0;
    double in_sq_l = 0.0, in_sq_r = 0.0;
    double out_pk_l = 0.0, out_pk_r = 0.0;
    double out_sq_l = 0.0, out_sq_r = 0.0;
    float min_comp_gr = 0.0f;
    float min_lim_gr = 0.0f;
    uint32_t lim_hit = 0u;

    for (size_t i = 0; i < num_frames; ++i) {
        double ol = 0.0, or_ = 0.0;
        chain_process_frame(
            st,
            (double)interleaved_stereo[2u * i],
            (double)interleaved_stereo[2u * i + 1u],
            &ol, &or_,
            &in_pk_l, &in_pk_r, &in_sq_l, &in_sq_r,
            &out_pk_l, &out_pk_r, &out_sq_l, &out_sq_r,
            &min_comp_gr, &min_lim_gr, &lim_hit
        );
        interleaved_stereo[2u * i] = (float)ol;
        interleaved_stereo[2u * i + 1u] = (float)or_;
    }

    finalize_telemetry(
        st, num_frames,
        in_pk_l, in_pk_r, in_sq_l, in_sq_r,
        out_pk_l, out_pk_r, out_sq_l, out_sq_r,
        min_comp_gr, min_lim_gr, lim_hit
    );
}

void goat_chain_process_planar_f32(
    goat_chain_state_t *st,
    float *left,
    float *right,
    size_t num_frames
) {
    if (!st || !left || !right || num_frames == 0u) {
        return;
    }

    double in_pk_l = 0.0, in_pk_r = 0.0;
    double in_sq_l = 0.0, in_sq_r = 0.0;
    double out_pk_l = 0.0, out_pk_r = 0.0;
    double out_sq_l = 0.0, out_sq_r = 0.0;
    float min_comp_gr = 0.0f;
    float min_lim_gr = 0.0f;
    uint32_t lim_hit = 0u;

    for (size_t i = 0; i < num_frames; ++i) {
        double ol = 0.0, or_ = 0.0;
        chain_process_frame(
            st,
            (double)left[i],
            (double)right[i],
            &ol, &or_,
            &in_pk_l, &in_pk_r, &in_sq_l, &in_sq_r,
            &out_pk_l, &out_pk_r, &out_sq_l, &out_sq_r,
            &min_comp_gr, &min_lim_gr, &lim_hit
        );
        left[i] = (float)ol;
        right[i] = (float)or_;
    }

    finalize_telemetry(
        st, num_frames,
        in_pk_l, in_pk_r, in_sq_l, in_sq_r,
        out_pk_l, out_pk_r, out_sq_l, out_sq_r,
        min_comp_gr, min_lim_gr, lim_hit
    );
}

uint32_t goat_chain_latency_samples(const goat_chain_state_t *st) {
    if (!st) return 0u;
    return st->limiter.delay_samples;
}

size_t goat_chain_state_sizeof(void) {
    return sizeof(goat_chain_state_t);
}

void goat_chain_get_telemetry(const goat_chain_state_t *st, goat_telemetry_t *out) {
    if (!st || !out) return;
    *out = st->telemetry;
}

/* ======================== Built-in Presets ======================== */

static void set_band(
    goat_chain_config_t *cfg,
    uint32_t idx,
    goat_eq_filter_type_t type,
    float freq,
    float gain,
    float q
) {
    if (idx >= GOAT_EQ_MAX_BANDS) return;
    cfg->eq_bands[idx].enabled = 1u;
    cfg->eq_bands[idx].type = (uint32_t)type;
    cfg->eq_bands[idx].freq_hz = freq;
    cfg->eq_bands[idx].gain_db = gain;
    cfg->eq_bands[idx].q = q;
    cfg->eq_bands[idx].slope_db = 12u;
}

void goat_preset_music_flat(goat_chain_config_t *cfg) {
    goat_chain_config_default(cfg);
    cfg->profile_mode = GOAT_MODE_MUSIC;
    cfg->preamp_db = 0.0f;
    cfg->warmth.enabled = 0u;
    cfg->warmth.model = GOAT_WARMTH_TRIODE_TUBE;
    cfg->warmth.drive = 0.35f;
    cfg->warmth.mix = 1.0f;

    cfg->comp.enabled = 0u;
    cfg->limiter.enabled = 1u;
    cfg->limiter.mode = GOAT_LIMITER_LOOKAHEAD;
    cfg->limiter.ceiling_db = -0.3f;
    cfg->limiter.lookahead_ms = 1.5f;
}

void goat_preset_music_warm_hifi(goat_chain_config_t *cfg) {
    goat_chain_config_default(cfg);
    cfg->profile_mode = GOAT_MODE_MUSIC;
    cfg->preamp_db = -3.0f; /* Headroom for bass boost */
    for (uint32_t i = 0; i < GOAT_EQ_MAX_BANDS; ++i) cfg->eq_bands[i].enabled = 0u;

    set_band(cfg, 0, GOAT_EQ_LOW_SHELF,   85.0f,  +3.2f, 0.71f);
    set_band(cfg, 1, GOAT_EQ_BELL,       220.0f,  +1.0f, 1.10f);
    set_band(cfg, 2, GOAT_EQ_BELL,       650.0f,  -0.8f, 1.20f);
    set_band(cfg, 3, GOAT_EQ_BELL,      3200.0f,  +1.4f, 1.40f);
    set_band(cfg, 4, GOAT_EQ_HIGH_SHELF, 10500.0f, +2.0f, 0.71f);

    /* Gentle musical glue compressor (optional/light) */
    cfg->warmth.enabled = 0u;
    cfg->warmth.model = GOAT_WARMTH_TRIODE_TUBE;
    cfg->warmth.drive = 0.35f;
    cfg->warmth.mix = 1.0f;

    cfg->comp.enabled = 0u;
    cfg->comp.threshold_db = -16.0f;
    cfg->comp.ratio = 1.8f;
    cfg->comp.knee_db = 8.0f;
    cfg->comp.attack_ms = 20.0f;
    cfg->comp.release_ms = 180.0f;
    cfg->comp.sidechain_hpf_hz = 120.0f;
    cfg->comp.mix = 0.5f;

    cfg->limiter.enabled = 1u;
    cfg->limiter.mode = GOAT_LIMITER_LOOKAHEAD;
    cfg->limiter.ceiling_db = -0.3f;
    cfg->limiter.release_ms = 80.0f;
    cfg->limiter.lookahead_ms = 2.0f;
}

void goat_preset_music_vocal_clarity(goat_chain_config_t *cfg) {
    goat_chain_config_default(cfg);
    cfg->profile_mode = GOAT_MODE_MUSIC;
    cfg->preamp_db = -2.5f;
    for (uint32_t i = 0; i < GOAT_EQ_MAX_BANDS; ++i) cfg->eq_bands[i].enabled = 0u;

    set_band(cfg, 0, GOAT_EQ_HIGH_PASS,   35.0f,   0.0f, 0.71f);
    set_band(cfg, 1, GOAT_EQ_BELL,       240.0f,  -2.2f, 1.30f);
    set_band(cfg, 2, GOAT_EQ_BELL,      1400.0f,  +1.5f, 1.20f);
    set_band(cfg, 3, GOAT_EQ_BELL,      3400.0f,  +2.8f, 1.50f);
    set_band(cfg, 4, GOAT_EQ_BELL,      6800.0f,  -1.2f, 2.50f);
    set_band(cfg, 5, GOAT_EQ_HIGH_SHELF, 12000.0f, +1.5f, 0.71f);

    cfg->comp.enabled = 1u;
    cfg->comp.threshold_db = -20.0f;
    cfg->comp.ratio = 2.2f;
    cfg->comp.knee_db = 8.0f;
    cfg->comp.attack_ms = 15.0f;
    cfg->comp.release_ms = 140.0f;
    cfg->comp.makeup_db = 1.5f;
    cfg->comp.sidechain_hpf_hz = 120.0f;
    cfg->comp.mix = 0.65f;

    cfg->limiter.enabled = 1u;
    cfg->limiter.mode = GOAT_LIMITER_LOOKAHEAD;
    cfg->limiter.ceiling_db = -0.3f;
    cfg->limiter.release_ms = 70.0f;
    cfg->limiter.lookahead_ms = 1.5f;
}

/*
 * Rainbow Six Siege — Passi & Tattico (Default)
 * Keeps natural full-range spatial weight (HPF 20 Hz, light low/low-mid control),
 * boosts tactical footstep/wood/glass/reload cues (1.8 - 10 kHz),
 * with +1.5 dB preamp and 0 ms brickwall limiter (-1.0 dBFS).
 */
void goat_preset_gaming_r6_footsteps(goat_chain_config_t *cfg) {
    goat_chain_config_default(cfg);
    cfg->profile_mode = GOAT_MODE_GAMING;
    cfg->preamp_db = 1.5f;
    for (uint32_t i = 0; i < GOAT_EQ_MAX_BANDS; ++i) cfg->eq_bands[i].enabled = 0u;

    set_band(cfg, 0, GOAT_EQ_HIGH_PASS,   20.0f,   0.0f, 0.71f);  /* Subsonic protection */
    set_band(cfg, 1, GOAT_EQ_LOW_SHELF,  106.0f,  -0.3f, 0.75f);  /* Natural bass weight */
    set_band(cfg, 2, GOAT_EQ_BELL,       309.0f,  -0.3f, 1.25f);  /* Clean low-mids */
    set_band(cfg, 3, GOAT_EQ_BELL,      1800.0f,  +3.2f, 1.40f);  /* Floor creaks / crouch steps */
    set_band(cfg, 4, GOAT_EQ_BELL,      3400.0f,  +4.8f, 1.60f);  /* Footsteps / barricades / reloads */
    set_band(cfg, 5, GOAT_EQ_BELL,      6200.0f,  +1.5f, 1.80f);  /* Glass / ADS / gadget cues */
    set_band(cfg, 6, GOAT_EQ_BELL,     10007.0f,  +1.3f, 2.20f);  /* Crisp directional air & details */

    /* Stereo-linked compressor pre-tuned (OFF by default for pure natural distance imaging) */
    cfg->comp.enabled = 0u;
    cfg->comp.auto_makeup = 0u;
    cfg->comp.threshold_db = -24.0f;
    cfg->comp.ratio = 4.0f;
    cfg->comp.knee_db = 6.0f;
    cfg->comp.attack_ms = 3.0f;
    cfg->comp.release_ms = 110.0f;
    cfg->comp.makeup_db = 4.5f;
    cfg->comp.sidechain_hpf_hz = 110.0f;
    cfg->comp.mix = 1.0f;

    /* 0 ms Zero-Latency brickwall limiter for instant ear protection */
    cfg->limiter.enabled = 1u;
    cfg->limiter.mode = GOAT_LIMITER_ZERO_LATENCY;
    cfg->limiter.ceiling_db = -1.0f;
    cfg->limiter.release_ms = 45.0f;
    cfg->limiter.lookahead_ms = 0.0f;
}

/*
 * Rainbow Six Siege — Aggressive Night Mode (Maximum Dynamic Range Compression)
 * Keeps explosions & C4 strictly tamed while pulling up faint crouch-walk steps.
 */
void goat_preset_gaming_r6_night_mode(goat_chain_config_t *cfg) {
    goat_preset_gaming_r6_footsteps(cfg);
    cfg->preamp_db = 0.0f;

    cfg->comp.enabled = 1u;
    cfg->comp.threshold_db = -30.0f;
    cfg->comp.ratio = 6.5f;
    cfg->comp.knee_db = 8.0f;
    cfg->comp.attack_ms = 1.5f;
    cfg->comp.release_ms = 90.0f;
    cfg->comp.makeup_db = 7.5f;
    cfg->comp.sidechain_hpf_hz = 0.0f; /* Full-band detection: explosions immediately duck peaks */
    cfg->comp.mix = 1.0f;

    cfg->limiter.enabled = 1u;
    cfg->limiter.mode = GOAT_LIMITER_ZERO_LATENCY;
    cfg->limiter.ceiling_db = -1.5f;
    cfg->limiter.release_ms = 40.0f;
}

void goat_preset_gaming_fps_competitive(goat_chain_config_t *cfg) {
    goat_chain_config_default(cfg);
    cfg->profile_mode = GOAT_MODE_GAMING;
    cfg->preamp_db = -1.0f;
    for (uint32_t i = 0; i < GOAT_EQ_MAX_BANDS; ++i) cfg->eq_bands[i].enabled = 0u;

    set_band(cfg, 0, GOAT_EQ_HIGH_PASS,   70.0f,   0.0f, 0.71f);
    set_band(cfg, 1, GOAT_EQ_LOW_SHELF,  130.0f,  -3.0f, 0.75f);
    set_band(cfg, 2, GOAT_EQ_BELL,       300.0f,  -2.5f, 1.20f);
    set_band(cfg, 3, GOAT_EQ_BELL,      2400.0f,  +3.5f, 1.40f);
    set_band(cfg, 4, GOAT_EQ_BELL,      4500.0f,  +2.8f, 1.60f);
    set_band(cfg, 5, GOAT_EQ_HIGH_SHELF, 9500.0f, -1.5f, 0.80f);

    cfg->comp.enabled = 1u;
    cfg->comp.threshold_db = -22.0f;
    cfg->comp.ratio = 3.2f;
    cfg->comp.knee_db = 6.0f;
    cfg->comp.attack_ms = 4.0f;
    cfg->comp.release_ms = 120.0f;
    cfg->comp.makeup_db = 3.0f;
    cfg->comp.sidechain_hpf_hz = 100.0f;
    cfg->comp.mix = 1.0f;

    cfg->limiter.enabled = 1u;
    cfg->limiter.mode = GOAT_LIMITER_ZERO_LATENCY;
    cfg->limiter.ceiling_db = -0.8f;
    cfg->limiter.release_ms = 50.0f;
}
