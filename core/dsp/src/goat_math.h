#ifndef GOAT_MATH_H
#define GOAT_MATH_H

#include <math.h>
#include <stdint.h>

#ifndef GOAT_PI
#define GOAT_PI 3.14159265358979323846
#endif

#define GOAT_DENORMAL_EPS 1e-24
#define GOAT_FLOOR_DB -120.0

static inline double goat_clampd(double v, double lo, double hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static inline float goat_clampf(float v, float lo, float hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static inline double goat_db_to_lin(double db) {
    return pow(10.0, db * 0.05);
}

static inline double goat_lin_to_db(double lin) {
    if (lin <= 1e-6) {
        return GOAT_FLOOR_DB;
    }
    return 20.0 * log10(lin);
}

static inline double goat_sanitize_sample(double x) {
    if (!isfinite(x)) {
        return 0.0;
    }
    if (fabs(x) < GOAT_DENORMAL_EPS) {
        return 0.0;
    }
    return x;
}

static inline double goat_time_coeff(double time_ms, double sample_rate) {
    if (time_ms <= 0.0 || sample_rate <= 0.0) {
        return 0.0;
    }
    return exp(-1.0 / (time_ms * 0.001 * sample_rate));
}

static inline double goat_param_smooth_coeff(double sample_rate) {
    double tau = 0.005 * sample_rate;
    if (tau < 1.0) {
        return 1.0;
    }
    return 1.0 - exp(-1.0 / tau);
}

static inline uint32_t goat_sanitize_slope_db(uint32_t slope_db) {
    if (slope_db <= 6u) return 6u;
    if (slope_db <= 12u) return 12u;
    if (slope_db <= 18u) return 18u;
    if (slope_db <= 24u) return 24u;
    if (slope_db <= 36u) return 36u;
    return 48u;
}

/* Compute Cytomic TPT SVF coefficients for any 2nd-order filter type */
static inline void goat_compute_svf_coeffs(
    uint32_t type,
    double freq_hz,
    double gain_db,
    double q,
    double sample_rate,
    double *a1,
    double *a2,
    double *a3,
    double *m0,
    double *m1,
    double *m2
) {
    double max_f = sample_rate * 0.48;
    if (max_f < 20.0) max_f = 20.0;
    double fc = goat_clampd(freq_hz, 10.0, max_f);
    double qq = goat_clampd(q, 0.1, 30.0);
    double g = tan(GOAT_PI * fc / sample_rate);
    double k = 1.0 / qq;

    switch (type) {
        case 0u: { /* GOAT_EQ_BELL */
            double A = pow(10.0, goat_clampd(gain_db, -30.0, 30.0) / 40.0);
            k = 1.0 / (qq * A);
            *a1 = 1.0 / (1.0 + g * (g + k));
            *a2 = g * (*a1);
            *a3 = g * (*a2);
            *m0 = 1.0;
            *m1 = k * (A * A - 1.0);
            *m2 = 0.0;
            break;
        }
        case 1u: { /* GOAT_EQ_LOW_SHELF */
            double A = pow(10.0, goat_clampd(gain_db, -30.0, 30.0) / 40.0);
            double g_ls = g / sqrt(A);
            *a1 = 1.0 / (1.0 + g_ls * (g_ls + k));
            *a2 = g_ls * (*a1);
            *a3 = g_ls * (*a2);
            *m0 = 1.0;
            *m1 = k * (A - 1.0);
            *m2 = A * A - 1.0;
            break;
        }
        case 2u: /* GOAT_EQ_HIGH_SHELF */
        case 7u: { /* GOAT_EQ_TILT_SHELF (High-Shelf + caller applies 10^(-gain/40) pivot scale) */
            double A = pow(10.0, goat_clampd(gain_db, -30.0, 30.0) / 40.0);
            double g_hs = g * sqrt(A);
            *a1 = 1.0 / (1.0 + g_hs * (g_hs + k));
            *a2 = g_hs * (*a1);
            *a3 = g_hs * (*a2);
            *m0 = A * A;
            *m1 = k * (1.0 - A) * A;
            *m2 = 1.0 - A * A;
            break;
        }
        case 3u: { /* GOAT_EQ_HIGH_PASS */
            *a1 = 1.0 / (1.0 + g * (g + k));
            *a2 = g * (*a1);
            *a3 = g * (*a2);
            *m0 = 1.0;
            *m1 = -k;
            *m2 = -1.0;
            break;
        }
        case 4u: { /* GOAT_EQ_LOW_PASS */
            *a1 = 1.0 / (1.0 + g * (g + k));
            *a2 = g * (*a1);
            *a3 = g * (*a2);
            *m0 = 0.0;
            *m1 = 0.0;
            *m2 = 1.0;
            break;
        }
        case 5u: { /* GOAT_EQ_NOTCH */
            *a1 = 1.0 / (1.0 + g * (g + k));
            *a2 = g * (*a1);
            *a3 = g * (*a2);
            *m0 = 1.0;
            *m1 = -k;
            *m2 = 0.0;
            break;
        }
        case 6u: { /* GOAT_EQ_BAND_PASS (0 dB unity peak at fc) */
            *a1 = 1.0 / (1.0 + g * (g + k));
            *a2 = g * (*a1);
            *a3 = g * (*a2);
            *m0 = 0.0;
            *m1 = k;
            *m2 = 0.0;
            break;
        }
        default: {
            *a1 = 1.0;
            *a2 = 0.0;
            *a3 = 0.0;
            *m0 = 1.0;
            *m1 = 0.0;
            *m2 = 0.0;
            break;
        }
    }
}

#endif /* GOAT_MATH_H */
