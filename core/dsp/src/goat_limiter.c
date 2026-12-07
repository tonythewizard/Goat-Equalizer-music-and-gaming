#include "goat_dsp.h"
#include "goat_math.h"

#include <string.h>

/*
 * 4-point Lagrange / Catmull-Rom midpoint estimator for Inter-Sample Peaks (ISP).
 * Estimates the exact halfway reconstructed analog peak between x[n-2] and x[n-1]
 * so mastered music tracks never clip the DAC reconstruction filter.
 */
static inline double estimate_isp_channel(double hist[4], double x) {
    double x0 = hist[0];
    double x1 = hist[1];
    double x2 = hist[2];
    double x3 = x;
    hist[0] = x1;
    hist[1] = x2;
    hist[2] = x3;
    hist[3] = x3;

    double mid = 0.5625 * (x1 + x2) - 0.0625 * (x0 + x3);
    double a_cur = fabs(x3);
    double a_mid = fabs(mid);
    return (a_mid > a_cur) ? a_mid : a_cur;
}

void goat_limiter_init(goat_limiter_state_t *lim, double sample_rate) {
    memset(lim, 0, sizeof(*lim));
    lim->sample_rate = (sample_rate >= 8000.0) ? sample_rate : 48000.0;
    lim->smooth_coeff = goat_param_smooth_coeff(lim->sample_rate);
    lim->gain_fast = 1.0;
    lim->gain_slow = 1.0;
    lim->gain_cur = 1.0;

    goat_limiter_config_t def;
    memset(&def, 0, sizeof(def));
    def.enabled = 1u;
    def.mode = GOAT_LIMITER_ZERO_LATENCY;
    def.ceiling_db = -0.3f;
    def.release_ms = 50.0f;
    def.lookahead_ms = 1.5f;
    goat_limiter_set_config(lim, &def);
    goat_limiter_reset(lim);
}

void goat_limiter_reset(goat_limiter_state_t *lim) {
    memset(lim->delay_buf, 0, sizeof(lim->delay_buf));
    memset(lim->dq_idx, 0, sizeof(lim->dq_idx));
    memset(lim->dq_val, 0, sizeof(lim->dq_val));
    memset(lim->isp_hist, 0, sizeof(lim->isp_hist));
    lim->dq_head = 0u;
    lim->dq_tail = 0u;
    lim->sample_counter = 0u;
    lim->write_idx = 0u;
    lim->gain_fast = 1.0;
    lim->gain_slow = 1.0;
    lim->gain_cur = 1.0;
    lim->ceiling_lin = lim->ceiling_target;
    lim->wet = lim->wet_target;
    lim->last_gr_db = 0.0f;
    lim->last_hit = 0u;
}

void goat_limiter_set_config(goat_limiter_state_t *lim, const goat_limiter_config_t *cfg) {
    goat_limiter_config_t c = *cfg;
    c.ceiling_db = goat_clampf(c.ceiling_db, -12.0f, -0.05f);
    c.release_ms = goat_clampf(c.release_ms, 5.0f, 1000.0f);
    c.lookahead_ms = goat_clampf(c.lookahead_ms, 0.0f, 3.0f);
    c.mode = (c.mode == GOAT_LIMITER_LOOKAHEAD) ? GOAT_LIMITER_LOOKAHEAD : GOAT_LIMITER_ZERO_LATENCY;

    uint32_t new_delay = 0u;
    if (c.enabled && c.mode == GOAT_LIMITER_LOOKAHEAD && c.lookahead_ms > 0.05f) {
        double d = (double)c.lookahead_ms * 0.001 * lim->sample_rate;
        if (d < 1.0) d = 1.0;
        if (d > (double)(GOAT_LIMITER_MAX_LOOKAHEAD_SAMPLES - 2u)) {
            d = (double)(GOAT_LIMITER_MAX_LOOKAHEAD_SAMPLES - 2u);
        }
        new_delay = (uint32_t)(d + 0.5);
    }

    if (new_delay != lim->delay_samples) {
        memset(lim->delay_buf, 0, sizeof(lim->delay_buf));
        memset(lim->dq_idx, 0, sizeof(lim->dq_idx));
        memset(lim->dq_val, 0, sizeof(lim->dq_val));
        lim->dq_head = 0u;
        lim->dq_tail = 0u;
        lim->sample_counter = 0u;
        lim->write_idx = 0u;
        lim->delay_samples = new_delay;
    }

    lim->cfg = c;
    lim->ceiling_target = goat_db_to_lin((double)c.ceiling_db);
    /* Dual-stage program-dependent release (fast transient + smooth musical sustain) */
    double fast_ms = goat_clampd((double)c.release_ms * 0.30, 4.0, 120.0);
    double slow_ms = goat_clampd((double)c.release_ms * 1.45, 25.0, 1500.0);
    lim->rel_fast_coeff = goat_time_coeff(fast_ms, lim->sample_rate);
    lim->rel_slow_coeff = goat_time_coeff(slow_ms, lim->sample_rate);
    lim->wet_target = c.enabled ? 1.0 : 0.0;
}

static inline double update_dual_release(goat_limiter_state_t *lim, double target_gain, double atk_alpha) {
    /* Fast envelope catches & recovers short isolated transients cleanly */
    if (target_gain < lim->gain_fast) {
        lim->gain_fast = (atk_alpha <= 0.0)
            ? target_gain
            : (atk_alpha * lim->gain_fast + (1.0 - atk_alpha) * target_gain);
    } else {
        lim->gain_fast = lim->rel_fast_coeff * lim->gain_fast + (1.0 - lim->rel_fast_coeff) * target_gain;
    }

    /* Slow envelope tracks sustained loudness to eliminate pumping on dense music */
    if (target_gain < lim->gain_slow) {
        /* Slow envelope engages gradually only on sustained overs */
        double slow_atk = goat_time_coeff(12.0, lim->sample_rate);
        lim->gain_slow = slow_atk * lim->gain_slow + (1.0 - slow_atk) * target_gain;
    } else {
        lim->gain_slow = lim->rel_slow_coeff * lim->gain_slow + (1.0 - lim->rel_slow_coeff) * target_gain;
    }

    /* Final gain is the minimum (more protective) of fast & slow envelopes */
    return (lim->gain_fast < lim->gain_slow) ? lim->gain_fast : lim->gain_slow;
}

void goat_limiter_process_sample(goat_limiter_state_t *lim, double *l, double *r) {
    const double s = lim->smooth_coeff;
    lim->wet += (lim->wet_target - lim->wet) * s;
    lim->ceiling_lin += (lim->ceiling_target - lim->ceiling_lin) * s;

    if (lim->wet < 1e-6 && lim->wet_target < 1e-6) {
        lim->gain_fast = 1.0;
        lim->gain_slow = 1.0;
        lim->gain_cur = 1.0;
        lim->last_gr_db = 0.0f;
        lim->last_hit = 0u;
        return;
    }

    double in_l = *l;
    double in_r = *r;
    double abs_l = fabs(in_l);
    double abs_r = fabs(in_r);
    double sample_peak = (abs_l > abs_r) ? abs_l : abs_r;
    double ceil_lin = lim->ceiling_lin;

    double proc_l = in_l;
    double proc_r = in_r;
    double target_gain = 1.0;

    if (lim->delay_samples == 0u) {
        /*
         * ZERO-LATENCY MODE (Gaming — 0.0 ms added):
         * Instantaneous stereo-linked brickwall catch + dual-stage anti-pumping release.
         */
        if (sample_peak > ceil_lin) {
            target_gain = ceil_lin / sample_peak;
        }
        lim->gain_cur = update_dual_release(lim, target_gain, 0.0);
        if (sample_peak * lim->gain_cur > ceil_lin && sample_peak > 1e-12) {
            lim->gain_cur = ceil_lin / sample_peak;
            lim->gain_fast = lim->gain_cur;
        }
    } else {
        /*
         * LOOKAHEAD MODE (Music Hi-Fi — O(1) Monotonic Deque + Inter-Sample Peak Estimation):
         * Zero O(N) loops: constant time regardless of sample rate (44.1..192 kHz).
         */
        const uint32_t mask = GOAT_LIMITER_MAX_LOOKAHEAD_SAMPLES - 1u;
        const uint32_t widx = lim->write_idx;
        const uint32_t ridx = (widx + GOAT_LIMITER_MAX_LOOKAHEAD_SAMPLES - lim->delay_samples) & mask;

        lim->delay_buf[widx][0] = in_l;
        lim->delay_buf[widx][1] = in_r;
        lim->write_idx = (widx + 1u) & mask;

        proc_l = lim->delay_buf[ridx][0];
        proc_r = lim->delay_buf[ridx][1];

        /* True-Peak / Inter-Sample Peak estimation on incoming signal */
        double isp_l = estimate_isp_channel(lim->isp_hist[0], in_l);
        double isp_r = estimate_isp_channel(lim->isp_hist[1], in_r);
        double in_true_peak = (isp_l > isp_r) ? isp_l : isp_r;

        /* O(1) amortized monotonic deque push */
        const uint64_t cur_n = lim->sample_counter++;
        while (lim->dq_tail != lim->dq_head) {
            uint32_t back = (lim->dq_tail - 1u) & mask;
            if (lim->dq_val[back] <= in_true_peak) {
                lim->dq_tail = back;
            } else {
                break;
            }
        }
        lim->dq_idx[lim->dq_tail] = cur_n;
        lim->dq_val[lim->dq_tail] = in_true_peak;
        lim->dq_tail = (lim->dq_tail + 1u) & mask;

        /* Pop expired elements outside lookahead window [cur_n - delay_samples .. cur_n] */
        const uint64_t min_valid = (cur_n > (uint64_t)lim->delay_samples)
            ? (cur_n - (uint64_t)lim->delay_samples)
            : 0u;
        while (lim->dq_head != lim->dq_tail && lim->dq_idx[lim->dq_head] < min_valid) {
            lim->dq_head = (lim->dq_head + 1u) & mask;
        }

        double win_peak = (lim->dq_head != lim->dq_tail) ? lim->dq_val[lim->dq_head] : in_true_peak;
        if (win_peak > ceil_lin) {
            target_gain = ceil_lin / win_peak;
        }

        double atk_alpha = exp(-4.0 / (double)lim->delay_samples);
        lim->gain_cur = update_dual_release(lim, target_gain, atk_alpha);

        /* Strict brickwall safety guarantee on the sample exiting the delay line */
        double cur_peak = fabs(proc_l);
        double cur_peak_r = fabs(proc_r);
        if (cur_peak_r > cur_peak) cur_peak = cur_peak_r;
        if (cur_peak * lim->gain_cur > ceil_lin && cur_peak > 1e-12) {
            lim->gain_cur = ceil_lin / cur_peak;
            lim->gain_fast = lim->gain_cur;
        }
    }

    if (lim->gain_cur > 1.0) lim->gain_cur = 1.0;
    if (lim->gain_cur < 1e-6) lim->gain_cur = 1e-6;

    double wet_l = proc_l * lim->gain_cur;
    double wet_r = proc_r * lim->gain_cur;
    wet_l = goat_clampd(wet_l, -ceil_lin, ceil_lin);
    wet_r = goat_clampd(wet_r, -ceil_lin, ceil_lin);

    if (lim->gain_cur < 0.9999) {
        lim->last_gr_db = (float)goat_lin_to_db(lim->gain_cur);
        lim->last_hit = 1u;
    } else {
        lim->last_gr_db = 0.0f;
        lim->last_hit = 0u;
    }

    if (lim->wet >= 0.999999) {
        *l = wet_l;
        *r = wet_r;
    } else {
        *l = proc_l + lim->wet * (wet_l - proc_l);
        *r = proc_r + lim->wet * (wet_r - proc_r);
    }
}
