#include "goat_dsp.h"
#include "goat_math.h"

#include <string.h>

static void svf_set_identity(goat_svf_coeffs_t *c) {
    c->a1 = 1.0;
    c->a2 = 0.0;
    c->a3 = 0.0;
    c->m0 = 1.0;
    c->m1 = 0.0;
    c->m2 = 0.0;
    c->out_scale = 1.0;
    c->is_1pole = 0u;
}

static uint32_t band_uses_slope(uint32_t type) {
    return (type == GOAT_EQ_LOW_SHELF ||
            type == GOAT_EQ_HIGH_SHELF ||
            type == GOAT_EQ_HIGH_PASS ||
            type == GOAT_EQ_LOW_PASS ||
            type == GOAT_EQ_TILT_SHELF);
}

/* Compute exact stage plan (1..4 stages) for a band with configurable slope (6..48 dB/oct) */
static uint32_t compute_band_stages(
    const goat_eq_band_config_t *cfg,
    double sample_rate,
    goat_svf_coeffs_t out[GOAT_EQ_MAX_STAGES]
) {
    for (uint32_t s = 0; s < GOAT_EQ_MAX_STAGES; ++s) {
        svf_set_identity(&out[s]);
    }

    double max_f = sample_rate * 0.48;
    if (max_f < 20.0) max_f = 20.0;
    double fc = goat_clampd((double)cfg->freq_hz, 10.0, max_f);
    double qq = goat_clampd((double)cfg->q, 0.1, 30.0);
    double gain = goat_clampd((double)cfg->gain_db, -30.0, 30.0);
    uint32_t slope = band_uses_slope(cfg->type) ? goat_sanitize_slope_db(cfg->slope_db) : 12u;

    /* 1-pole helper (6 dB/oct stage) */
    uint32_t idx = 0u;
    int has_1pole = (slope == 6u || slope == 18u);
    uint32_t n_biquads = 1u;
    if (slope == 6u) n_biquads = 0u;
    else if (slope == 12u || slope == 18u) n_biquads = 1u;
    else if (slope == 24u) n_biquads = 2u;
    else if (slope == 36u) n_biquads = 3u;
    else if (slope == 48u) n_biquads = 4u;

    double total_weight = (has_1pole ? 0.5 : 0.0) + (double)n_biquads;
    if (total_weight < 0.5) total_weight = 1.0;

    if (has_1pole) {
        double g = tan(GOAT_PI * fc / sample_rate);
        goat_svf_coeffs_t *c = &out[idx++];
        c->is_1pole = 1u;
        c->out_scale = 1.0;
        double g_part = gain * (0.5 / total_weight);

        if (cfg->type == GOAT_EQ_HIGH_PASS) {
            c->a1 = g / (1.0 + g);
            c->m0 = 1.0;
            c->m2 = -1.0; /* hp = x - lp */
        } else if (cfg->type == GOAT_EQ_LOW_PASS) {
            c->a1 = g / (1.0 + g);
            c->m0 = 0.0;
            c->m2 = 1.0;  /* lp */
        } else if (cfg->type == GOAT_EQ_LOW_SHELF) {
            double A = pow(10.0, g_part / 20.0);
            double g_ls = g / sqrt(A);
            c->a1 = g_ls / (1.0 + g_ls);
            c->m0 = 1.0;
            c->m2 = A - 1.0;
        } else { /* HIGH_SHELF or TILT_SHELF */
            double A = pow(10.0, g_part / 20.0);
            double g_hs = g * sqrt(A);
            c->a1 = g_hs / (1.0 + g_hs);
            c->m0 = A;
            c->m2 = 1.0 - A;
            if (cfg->type == GOAT_EQ_TILT_SHELF) {
                c->out_scale = 1.0 / sqrt(A); /* Pivot exact 0 dB at fc */
            }
        }
    }

    /* Butterworth Q tables for clean multi-stage 24/36/48 dB/oct responses */
    static const double kButterQ2[2] = { 0.54119610, 1.30656296 };
    static const double kButterQ3[3] = { 0.51763809, 0.70710678, 1.93185165 };
    static const double kButterQ4[4] = { 0.50979558, 0.60134489, 0.89997622, 2.56291545 };

    double stage_gain = gain / total_weight;
    double q_ratio = qq / 0.7071067811865476;

    for (uint32_t s = 0; s < n_biquads && idx < GOAT_EQ_MAX_STAGES; ++s) {
        double sq = qq;
        if (n_biquads == 2u) {
            sq = (s == 1u) ? (kButterQ2[s] * q_ratio) : kButterQ2[s];
        } else if (n_biquads == 3u) {
            sq = (s == 2u) ? (kButterQ3[s] * q_ratio) : kButterQ3[s];
        } else if (n_biquads == 4u) {
            sq = (s == 3u) ? (kButterQ4[s] * q_ratio) : kButterQ4[s];
        }
        sq = goat_clampd(sq, 0.15, 30.0);

        goat_svf_coeffs_t *c = &out[idx++];
        c->is_1pole = 0u;
        goat_compute_svf_coeffs(
            cfg->type, fc, stage_gain, sq, sample_rate,
            &c->a1, &c->a2, &c->a3, &c->m0, &c->m1, &c->m2
        );
        if (cfg->type == GOAT_EQ_TILT_SHELF) {
            c->out_scale = pow(10.0, -stage_gain / 40.0);
        } else {
            c->out_scale = 1.0;
        }
    }

    return idx;
}

static void compute_solo_target(
    const goat_eq_band_config_t *band,
    double sample_rate,
    goat_svf_coeffs_t *out
) {
    svf_set_identity(out);
    double solo_q = goat_clampd((double)band->q * 1.35, 0.8, 18.0);
    goat_compute_svf_coeffs(
        GOAT_EQ_BAND_PASS,
        (double)band->freq_hz,
        0.0,
        solo_q,
        sample_rate,
        &out->a1, &out->a2, &out->a3,
        &out->m0, &out->m1, &out->m2
    );
    /* Slight loudness compensation for narrow Q auditioning (Pro-Q feel) */
    out->out_scale = goat_clampd(sqrt(solo_q * 0.7), 1.0, 2.4);
    out->is_1pole = 0u;
}

void goat_eq_init(goat_eq_state_t *eq, double sample_rate) {
    memset(eq, 0, sizeof(*eq));
    eq->sample_rate = (sample_rate >= 8000.0) ? sample_rate : 48000.0;
    eq->smooth_coeff = goat_param_smooth_coeff(eq->sample_rate);
    eq->block_wet = 1.0;
    eq->block_wet_target = 1.0;
    eq->solo_band = -1;
    eq->solo_wet = 0.0;
    eq->solo_wet_target = 0.0;
    svf_set_identity(&eq->solo_stage.cur);
    svf_set_identity(&eq->solo_stage.target);

    for (uint32_t i = 0; i < GOAT_EQ_MAX_BANDS; ++i) {
        eq->bands[i].num_stages = 1u;
        for (uint32_t s = 0; s < GOAT_EQ_MAX_STAGES; ++s) {
            svf_set_identity(&eq->bands[i].stages[s].cur);
            svf_set_identity(&eq->bands[i].stages[s].target);
        }
        eq->bands[i].wet = 0.0;
        eq->bands[i].wet_target = 0.0;
        eq->cfg_bands[i].enabled = 0u;
        eq->cfg_bands[i].type = GOAT_EQ_BELL;
        eq->cfg_bands[i].freq_hz = 1000.0f;
        eq->cfg_bands[i].gain_db = 0.0f;
        eq->cfg_bands[i].q = 1.0f;
        eq->cfg_bands[i].slope_db = 12u;
    }
}

void goat_eq_reset(goat_eq_state_t *eq) {
    for (uint32_t i = 0; i < GOAT_EQ_MAX_BANDS; ++i) {
        for (uint32_t s = 0; s < GOAT_EQ_MAX_STAGES; ++s) {
            eq->bands[i].stages[s].ic1eq[0] = 0.0;
            eq->bands[i].stages[s].ic1eq[1] = 0.0;
            eq->bands[i].stages[s].ic2eq[0] = 0.0;
            eq->bands[i].stages[s].ic2eq[1] = 0.0;
            eq->bands[i].stages[s].cur = eq->bands[i].stages[s].target;
        }
        eq->bands[i].wet = eq->bands[i].wet_target;
    }
    eq->block_wet = eq->block_wet_target;
    eq->solo_wet = eq->solo_wet_target;
    eq->solo_stage.ic1eq[0] = 0.0;
    eq->solo_stage.ic1eq[1] = 0.0;
    eq->solo_stage.ic2eq[0] = 0.0;
    eq->solo_stage.ic2eq[1] = 0.0;
    eq->solo_stage.cur = eq->solo_stage.target;
}

void goat_eq_set_config(
    goat_eq_state_t *eq,
    uint32_t enabled,
    int32_t solo_band,
    const goat_eq_band_config_t bands[GOAT_EQ_MAX_BANDS]
) {
    eq->block_wet_target = enabled ? 1.0 : 0.0;
    for (uint32_t i = 0; i < GOAT_EQ_MAX_BANDS; ++i) {
        goat_eq_band_state_t *b = &eq->bands[i];
        uint32_t was_off = (b->wet < 1e-6 && b->wet_target < 1e-6);
        uint32_t prev_stages = b->num_stages;

        eq->cfg_bands[i] = bands[i];
        goat_svf_coeffs_t targets[GOAT_EQ_MAX_STAGES];
        uint32_t n_stages = compute_band_stages(&bands[i], eq->sample_rate, targets);
        b->num_stages = n_stages;
        b->wet_target = bands[i].enabled ? 1.0 : 0.0;

        for (uint32_t s = 0; s < GOAT_EQ_MAX_STAGES; ++s) {
            int topology_changed = (b->stages[s].cur.is_1pole != targets[s].is_1pole) ||
                                   (s >= prev_stages && s < n_stages);
            b->stages[s].target = targets[s];
            if ((was_off && bands[i].enabled) || topology_changed) {
                b->stages[s].cur = targets[s];
                b->stages[s].ic1eq[0] = 0.0;
                b->stages[s].ic1eq[1] = 0.0;
                b->stages[s].ic2eq[0] = 0.0;
                b->stages[s].ic2eq[1] = 0.0;
            }
        }
    }

    /* Update Pro-Q real-time Band Solo audition filter */
    if (solo_band >= 0 && solo_band < (int32_t)GOAT_EQ_MAX_BANDS) {
        int was_solo_off = (eq->solo_wet < 1e-6 && eq->solo_wet_target < 1e-6);
        eq->solo_band = solo_band;
        eq->solo_wet_target = 1.0;
        compute_solo_target(&bands[solo_band], eq->sample_rate, &eq->solo_stage.target);
        if (was_solo_off) {
            eq->solo_stage.cur = eq->solo_stage.target;
            eq->solo_stage.ic1eq[0] = 0.0;
            eq->solo_stage.ic1eq[1] = 0.0;
            eq->solo_stage.ic2eq[0] = 0.0;
            eq->solo_stage.ic2eq[1] = 0.0;
        }
    } else {
        eq->solo_band = -1;
        eq->solo_wet_target = 0.0;
    }
}

static inline void process_svf_stage(
    goat_svf_stage_state_t *st,
    double smooth,
    double *x_l,
    double *x_r
) {
    st->cur.a1 += (st->target.a1 - st->cur.a1) * smooth;
    st->cur.a2 += (st->target.a2 - st->cur.a2) * smooth;
    st->cur.a3 += (st->target.a3 - st->cur.a3) * smooth;
    st->cur.m0 += (st->target.m0 - st->cur.m0) * smooth;
    st->cur.m1 += (st->target.m1 - st->cur.m1) * smooth;
    st->cur.m2 += (st->target.m2 - st->cur.m2) * smooth;
    st->cur.out_scale += (st->target.out_scale - st->cur.out_scale) * smooth;

    if (st->cur.is_1pole) {
        const double G = st->cur.a1;
        const double m0 = st->cur.m0;
        const double m2 = st->cur.m2;
        const double sc = st->cur.out_scale;

        double vl = (*x_l - st->ic1eq[0]) * G;
        double lpl = vl + st->ic1eq[0];
        st->ic1eq[0] = goat_sanitize_sample(lpl + vl);
        *x_l = (m0 * (*x_l) + m2 * lpl) * sc;

        double vr = (*x_r - st->ic1eq[1]) * G;
        double lpr = vr + st->ic1eq[1];
        st->ic1eq[1] = goat_sanitize_sample(lpr + vr);
        *x_r = (m0 * (*x_r) + m2 * lpr) * sc;
        return;
    }

    const double a1 = st->cur.a1;
    const double a2 = st->cur.a2;
    const double a3 = st->cur.a3;
    const double m0 = st->cur.m0;
    const double m1 = st->cur.m1;
    const double m2 = st->cur.m2;
    const double sc = st->cur.out_scale;

    double v3_l = *x_l - st->ic2eq[0];
    double v1_l = a1 * st->ic1eq[0] + a2 * v3_l;
    double v2_l = st->ic2eq[0] + a2 * st->ic1eq[0] + a3 * v3_l;
    st->ic1eq[0] = goat_sanitize_sample(2.0 * v1_l - st->ic1eq[0]);
    st->ic2eq[0] = goat_sanitize_sample(2.0 * v2_l - st->ic2eq[0]);
    *x_l = (m0 * (*x_l) + m1 * v1_l + m2 * v2_l) * sc;

    double v3_r = *x_r - st->ic2eq[1];
    double v1_r = a1 * st->ic1eq[1] + a2 * v3_r;
    double v2_r = st->ic2eq[1] + a2 * st->ic1eq[1] + a3 * v3_r;
    st->ic1eq[1] = goat_sanitize_sample(2.0 * v1_r - st->ic1eq[1]);
    st->ic2eq[1] = goat_sanitize_sample(2.0 * v2_r - st->ic2eq[1]);
    *x_r = (m0 * (*x_r) + m1 * v1_r + m2 * v2_r) * sc;
}

void goat_eq_process_sample(goat_eq_state_t *eq, double *l, double *r) {
    const double s = eq->smooth_coeff;
    eq->block_wet += (eq->block_wet_target - eq->block_wet) * s;
    eq->solo_wet += (eq->solo_wet_target - eq->solo_wet) * s;

    double dry_l = *l;
    double dry_r = *r;

    /* Run Solo / Audition resonant bandpass on input if active or fading */
    double solo_l = dry_l;
    double solo_r = dry_r;
    if (eq->solo_wet > 1e-6 || eq->solo_wet_target > 1e-6) {
        process_svf_stage(&eq->solo_stage, s, &solo_l, &solo_r);
    }

    double eq_l = dry_l;
    double eq_r = dry_r;
    if (eq->block_wet > 1e-6 || eq->block_wet_target > 1e-6) {
        double x_l = dry_l;
        double x_r = dry_r;

        for (uint32_t i = 0; i < GOAT_EQ_MAX_BANDS; ++i) {
            goat_eq_band_state_t *b = &eq->bands[i];
            b->wet += (b->wet_target - b->wet) * s;
            if (b->wet < 1e-6 && b->wet_target < 1e-6) {
                continue;
            }

            double y_l = x_l;
            double y_r = x_r;
            for (uint32_t st = 0; st < b->num_stages; ++st) {
                process_svf_stage(&b->stages[st], s, &y_l, &y_r);
            }

            if (b->wet >= 0.999999) {
                x_l = y_l;
                x_r = y_r;
            } else {
                x_l = x_l + b->wet * (y_l - x_l);
                x_r = x_r + b->wet * (y_r - x_r);
            }
        }

        if (eq->block_wet >= 0.999999) {
            eq_l = x_l;
            eq_r = x_r;
        } else {
            eq_l = dry_l + eq->block_wet * (x_l - dry_l);
            eq_r = dry_r + eq->block_wet * (x_r - dry_r);
        }
    }

    if (eq->solo_wet <= 1e-6) {
        *l = eq_l;
        *r = eq_r;
    } else if (eq->solo_wet >= 0.999999) {
        *l = solo_l;
        *r = solo_r;
    } else {
        *l = eq_l + eq->solo_wet * (solo_l - eq_l);
        *r = eq_r + eq->solo_wet * (solo_r - eq_r);
    }
}

/* Exact bilinear-domain analytical magnitude (dB) of a single stage */
static double eval_stage_mag_db(
    const goat_svf_coeffs_t *c,
    double w
) {
    if (c->is_1pole) {
        /* 1-pole TPT: G = g / (1 + g) => g = G / (1 - G). H_lp(ju) = 1 / (1 + j*(w/g)) */
        double denom = 1.0 - c->a1;
        if (denom <= 1e-12) return 0.0;
        double g = c->a1 / denom;
        if (g <= 1e-12) return 0.0;
        double u = w / g;
        /* H(ju) = [ (m0 + m2) + j*(m0*u) ] / [ 1 + j*u ] * out_scale */
        double num_re = c->m0 + c->m2;
        double num_im = c->m0 * u;
        double mag = sqrt((num_re * num_re + num_im * num_im) / (1.0 + u * u)) * c->out_scale;
        return goat_lin_to_db(mag);
    }

    /*
     * Recover g and k directly from a1, a2, a3:
     * a2 = g * a1 => g = a2 / a1
     * a1 = 1 / (1 + g*(g + k)) => k = (1/a1 - 1)/g - g
     */
    if (c->a1 <= 1e-12 || c->a2 <= 1e-15) {
        return goat_lin_to_db(fabs(c->m0 * c->out_scale));
    }
    double g = c->a2 / c->a1;
    double k = ((1.0 / c->a1) - 1.0) / g - g;
    double u = w / g;
    double one_minus_u2 = 1.0 - u * u;
    double den_re = one_minus_u2;
    double den_im = k * u;
    double num_re = c->m0 * one_minus_u2 + c->m2;
    double num_im = u * (c->m0 * k + c->m1);

    double den_mag2 = den_re * den_re + den_im * den_im;
    if (den_mag2 <= 1e-30) return 0.0;
    double mag = sqrt((num_re * num_re + num_im * num_im) / den_mag2) * c->out_scale;
    return goat_lin_to_db(mag);
}

double goat_eq_band_magnitude_db(
    const goat_eq_band_config_t *band,
    double sample_rate,
    double freq_hz
) {
    if (!band || !band->enabled || sample_rate < 8000.0 || freq_hz <= 0.0) {
        return 0.0;
    }
    if (freq_hz >= sample_rate * 0.4999) {
        freq_hz = sample_rate * 0.4999;
    }

    goat_svf_coeffs_t stages[GOAT_EQ_MAX_STAGES];
    uint32_t n = compute_band_stages(band, sample_rate, stages);
    double w = tan(GOAT_PI * freq_hz / sample_rate);
    double total = 0.0;
    for (uint32_t s = 0; s < n; ++s) {
        total += eval_stage_mag_db(&stages[s], w);
    }
    return total;
}

double goat_eq_total_magnitude_db(
    const goat_chain_config_t *cfg,
    double sample_rate,
    double freq_hz
) {
    if (!cfg || !cfg->eq_enabled) {
        return 0.0;
    }
    double total = 0.0;
    for (uint32_t i = 0; i < GOAT_EQ_MAX_BANDS; ++i) {
        if (cfg->eq_bands[i].enabled) {
            total += goat_eq_band_magnitude_db(&cfg->eq_bands[i], sample_rate, freq_hz);
        }
    }
    return total;
}
