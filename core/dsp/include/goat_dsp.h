#ifndef GOAT_DSP_H
#define GOAT_DSP_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GOAT_DSP_VERSION_MAJOR 0
#define GOAT_DSP_VERSION_MINOR 3
#define GOAT_DSP_VERSION_PATCH 0

#define GOAT_EQ_MAX_BANDS 24u
#define GOAT_EQ_MAX_STAGES 4u
#define GOAT_LIMITER_MAX_LOOKAHEAD_SAMPLES 512u
#define GOAT_MAX_CHANNELS 2u
#define GOAT_NEURAL_WARMTH_UNITS 4u

typedef enum goat_profile_mode {
    GOAT_MODE_MUSIC = 0,
    GOAT_MODE_GAMING = 1
} goat_profile_mode_t;

typedef enum goat_eq_filter_type {
    GOAT_EQ_BELL = 0,
    GOAT_EQ_LOW_SHELF = 1,
    GOAT_EQ_HIGH_SHELF = 2,
    GOAT_EQ_HIGH_PASS = 3,
    GOAT_EQ_LOW_PASS = 4,
    GOAT_EQ_NOTCH = 5,
    GOAT_EQ_BAND_PASS = 6,
    GOAT_EQ_TILT_SHELF = 7
} goat_eq_filter_type_t;

typedef enum goat_limiter_mode {
    GOAT_LIMITER_ZERO_LATENCY = 0,
    GOAT_LIMITER_LOOKAHEAD = 1
} goat_limiter_mode_t;

typedef enum goat_warmth_model {
    GOAT_WARMTH_TRIODE_TUBE = 0,   /* Class-A Triode Tube: rich 2nd harmonics + cathode bias sag */
    GOAT_WARMTH_WARM_TAPE = 1,     /* 15 ips Analog Tape: smooth 3rd harmonics + silky HF air */
    GOAT_WARMTH_CONSOLE_XFORM = 2  /* Studio Transformer: LF core hysteresis + punchy mids */
} goat_warmth_model_t;

/* Fixed-layout POD structs for zero-overhead ABI compatibility across C, C++, and Rust FFI/SHM */

typedef struct goat_eq_band_config {
    uint32_t enabled;   /* 0 = bypassed, 1 = active */
    uint32_t type;      /* goat_eq_filter_type_t */
    float freq_hz;      /* 10.0 .. 22000.0 Hz */
    float gain_db;      /* -30.0 .. +30.0 dB */
    float q;            /* 0.1 .. 30.0 */
    uint32_t slope_db;  /* 6, 12, 18, 24, 36, 48 dB/oct (default 12) */
} goat_eq_band_config_t;

typedef struct goat_comp_config {
    uint32_t enabled;       /* 0 = bypassed, 1 = active */
    uint32_t auto_makeup;   /* 0 = manual makeup_db, 1 = automatic makeup */
    float threshold_db;     /* -60.0 .. 0.0 dBFS */
    float ratio;            /* 1.0 .. 20.0 (N:1) */
    float knee_db;          /* 0.0 .. 18.0 dB (0 = hard knee) */
    float attack_ms;        /* 0.1 .. 200.0 ms */
    float release_ms;       /* 5.0 .. 1500.0 ms */
    float makeup_db;        /* -12.0 .. +24.0 dB */
    float sidechain_hpf_hz; /* 0.0 = off, else 20.0 .. 300.0 Hz */
    float mix;              /* 0.0 .. 1.0 (dry/wet parallel compression) */
} goat_comp_config_t;

typedef struct goat_warmth_config {
    uint32_t enabled; /* 0 = bypassed, 1 = active */
    uint32_t model;   /* goat_warmth_model_t */
    float drive;      /* 0.0 .. 1.0 (harmonic intensity) */
    float mix;        /* 0.0 .. 1.0 (parallel dry/wet) */
} goat_warmth_config_t;

typedef struct goat_limiter_config {
    uint32_t enabled;   /* 0 = bypassed, 1 = active */
    uint32_t mode;      /* goat_limiter_mode_t */
    float ceiling_db;   /* -12.0 .. -0.05 dBFS */
    float release_ms;   /* 5.0 .. 1000.0 ms */
    float lookahead_ms; /* 0.0 .. 3.0 ms (effective in LOOKAHEAD mode) */
    float _pad;         /* explicit padding to 24 bytes */
} goat_limiter_config_t;

typedef struct goat_chain_config {
    uint32_t bypass;        /* 0 = active, 1 = global smooth bypass */
    uint32_t profile_mode;  /* goat_profile_mode_t */
    uint32_t eq_enabled;    /* 0 = EQ block bypassed, 1 = active */
    float preamp_db;        /* -24.0 .. +24.0 dB */
    int32_t solo_band;      /* -1 = normal output, 0..23 = real-time Pro-Q band audition */
    uint32_t _pad_cfg;
    goat_eq_band_config_t eq_bands[GOAT_EQ_MAX_BANDS];
    goat_warmth_config_t warmth;
    goat_comp_config_t comp;
    goat_limiter_config_t limiter;
} goat_chain_config_t;

typedef struct goat_telemetry {
    float input_peak_db[GOAT_MAX_CHANNELS];
    float input_rms_db[GOAT_MAX_CHANNELS];
    float output_peak_db[GOAT_MAX_CHANNELS];
    float output_rms_db[GOAT_MAX_CHANNELS];
    float comp_gr_db;       /* <= 0.0 dB (most negative GR in block) */
    float limiter_gr_db;    /* <= 0.0 dB (most negative GR in block) */
    uint32_t limiter_hit;   /* 1 if limiter engaged in last block */
    uint32_t sample_rate;
    float warmth_sat_pct;   /* 0.0 .. 100.0 live neural harmonic saturation meter */
    uint32_t _pad_tel;
    uint64_t frames_processed;
} goat_telemetry_t;

/* ---- Internal state structures (caller-allocated, zero heap malloc required) ---- */

typedef struct goat_svf_coeffs {
    double a1;
    double a2;
    double a3;
    double m0;
    double m1;
    double m2;
    double out_scale;   /* linear scale (1.0 normally; used for symmetrical Tilt Shelf) */
    uint32_t is_1pole;  /* 1 = 6 dB/oct 1st-order TPT stage (uses a1=g/(1+g), m0, m2) */
} goat_svf_coeffs_t;

typedef struct goat_svf_stage_state {
    double ic1eq[GOAT_MAX_CHANNELS];
    double ic2eq[GOAT_MAX_CHANNELS];
    goat_svf_coeffs_t cur;
    goat_svf_coeffs_t target;
} goat_svf_stage_state_t;

typedef struct goat_eq_band_state {
    uint32_t num_stages;
    goat_svf_stage_state_t stages[GOAT_EQ_MAX_STAGES];
    double wet;        /* smoothed 0..1 enable crossfade */
    double wet_target;
} goat_eq_band_state_t;

typedef struct goat_eq_state {
    double sample_rate;
    double smooth_coeff;
    goat_eq_band_state_t bands[GOAT_EQ_MAX_BANDS];
    goat_eq_band_config_t cfg_bands[GOAT_EQ_MAX_BANDS];
    double block_wet;
    double block_wet_target;

    /* Pro-Q real-time Band Solo / Audition resonant bandpass filter */
    int32_t solo_band;
    double solo_wet;
    double solo_wet_target;
    goat_svf_stage_state_t solo_stage;
} goat_eq_state_t;

typedef struct goat_comp_state {
    double sample_rate;
    double sc_ic1eq[GOAT_MAX_CHANNELS];
    double sc_ic2eq[GOAT_MAX_CHANNELS];
    goat_svf_coeffs_t sc_hpf;
    uint32_t sc_hpf_active;
    double gr_db;          /* smoothed gain reduction in dB (<= 0) */
    double attack_coeff;
    double release_coeff;
    double makeup_lin;
    double makeup_target;
    double wet;
    double wet_target;
    double smooth_coeff;
    goat_comp_config_t cfg;
    float last_gr_db;
} goat_comp_state_t;

typedef struct goat_limiter_state {
    double sample_rate;
    double delay_buf[GOAT_LIMITER_MAX_LOOKAHEAD_SAMPLES][GOAT_MAX_CHANNELS];
    /* O(1) amortized monotonic sliding-window maximum deque */
    uint64_t dq_idx[GOAT_LIMITER_MAX_LOOKAHEAD_SAMPLES];
    double dq_val[GOAT_LIMITER_MAX_LOOKAHEAD_SAMPLES];
    uint32_t dq_head;
    uint32_t dq_tail;
    uint64_t sample_counter;
    /* 4-point Catmull-Rom history for Inter-Sample Peak (ISP) estimation */
    double isp_hist[GOAT_MAX_CHANNELS][4];
    uint32_t write_idx;
    uint32_t delay_samples;
    double gain_fast;      /* fast transient recovery envelope <= 1.0 */
    double gain_slow;      /* slow program-dependent sustain envelope <= 1.0 */
    double gain_cur;       /* final combined linear gain <= 1.0 */
    double ceiling_lin;
    double ceiling_target;
    double rel_fast_coeff;
    double rel_slow_coeff;
    double smooth_coeff;
    double wet;
    double wet_target;
    goat_limiter_config_t cfg;
    float last_gr_db;
    uint32_t last_hit;
} goat_limiter_state_t;

typedef struct goat_warmth_state {
    double sample_rate;
    double smooth_coeff;
    double h[GOAT_MAX_CHANNELS][GOAT_NEURAL_WARMTH_UNITS]; /* 4-unit Micro-GRU recurrent state */
    double sag_env;                                        /* stereo-linked dynamic power-rail sag */
    /* 2x polyphase half-band IIR oversampling allpass states (up + down, 3 + 2 stages) */
    double up_a[GOAT_MAX_CHANNELS][3];
    double up_b[GOAT_MAX_CHANNELS][2];
    double dn_a[GOAT_MAX_CHANNELS][3];
    double dn_b[GOAT_MAX_CHANNELS][2];
    /* 5 Hz DC blocker state (eliminates even-order harmonic DC offset) */
    double dc_x1[GOAT_MAX_CHANNELS];
    double dc_y1[GOAT_MAX_CHANNELS];
    double dc_r;
    /* Subtle tape/transformer tone-shaping 1-pole state */
    double tone_z[GOAT_MAX_CHANNELS];
    double wet;
    double wet_target;
    double drive_cur;
    double drive_target;
    double mix_cur;
    double mix_target;
    double sat_env;
    goat_warmth_config_t cfg;
    float last_sat_pct;
} goat_warmth_state_t;

typedef struct goat_chain_state {
    double sample_rate;
    double preamp_lin;
    double preamp_target;
    double bypass_wet;     /* 1.0 = processed, 0.0 = bypassed */
    double bypass_target;
    double smooth_coeff;
    goat_eq_state_t eq;
    goat_warmth_state_t warmth;
    goat_comp_state_t comp;
    goat_limiter_state_t limiter;
    goat_chain_config_t cfg;
    goat_telemetry_t telemetry;
} goat_chain_state_t;

/* ---- Core DSP API ---- */

void goat_chain_config_default(goat_chain_config_t *cfg);
void goat_chain_sanitize_config(goat_chain_config_t *cfg, double sample_rate);

void goat_chain_init(goat_chain_state_t *st, double sample_rate);
void goat_chain_reset(goat_chain_state_t *st);
void goat_chain_set_config(goat_chain_state_t *st, const goat_chain_config_t *cfg);

void goat_chain_process_interleaved_f32(
    goat_chain_state_t *st,
    float *interleaved_stereo,
    size_t num_frames
);

void goat_chain_process_planar_f32(
    goat_chain_state_t *st,
    float *left,
    float *right,
    size_t num_frames
);

uint32_t goat_chain_latency_samples(const goat_chain_state_t *st);
size_t goat_chain_state_sizeof(void);
void goat_chain_get_telemetry(const goat_chain_state_t *st, goat_telemetry_t *out);

/* ---- Analytical curve evaluators (for Pro-Q UI rendering & verification) ---- */

double goat_eq_band_magnitude_db(
    const goat_eq_band_config_t *band,
    double sample_rate,
    double freq_hz
);

double goat_eq_total_magnitude_db(
    const goat_chain_config_t *cfg,
    double sample_rate,
    double freq_hz
);

double goat_comp_transfer_db(const goat_comp_config_t *cfg, double input_db);

/* ---- Built-in Presets (Music & Gaming) ---- */

void goat_preset_music_flat(goat_chain_config_t *cfg);
void goat_preset_music_warm_hifi(goat_chain_config_t *cfg);
void goat_preset_music_vocal_clarity(goat_chain_config_t *cfg);
void goat_preset_gaming_r6_footsteps(goat_chain_config_t *cfg);
void goat_preset_gaming_r6_night_mode(goat_chain_config_t *cfg);
void goat_preset_gaming_fps_competitive(goat_chain_config_t *cfg);

/* ---- Internal module entry points ---- */

void goat_eq_init(goat_eq_state_t *eq, double sample_rate);
void goat_eq_reset(goat_eq_state_t *eq);
void goat_eq_set_config(
    goat_eq_state_t *eq,
    uint32_t enabled,
    int32_t solo_band,
    const goat_eq_band_config_t bands[GOAT_EQ_MAX_BANDS]
);
void goat_eq_process_sample(goat_eq_state_t *eq, double *l, double *r);

void goat_warmth_init(goat_warmth_state_t *w, double sample_rate);
void goat_warmth_reset(goat_warmth_state_t *w);
void goat_warmth_set_config(goat_warmth_state_t *w, const goat_warmth_config_t *cfg);
void goat_warmth_process_sample(goat_warmth_state_t *w, double *l, double *r);

void goat_comp_init(goat_comp_state_t *comp, double sample_rate);
void goat_comp_reset(goat_comp_state_t *comp);
void goat_comp_set_config(goat_comp_state_t *comp, const goat_comp_config_t *cfg);
void goat_comp_process_sample(goat_comp_state_t *comp, double *l, double *r);

void goat_limiter_init(goat_limiter_state_t *lim, double sample_rate);
void goat_limiter_reset(goat_limiter_state_t *lim);
void goat_limiter_set_config(goat_limiter_state_t *lim, const goat_limiter_config_t *cfg);
void goat_limiter_process_sample(goat_limiter_state_t *lim, double *l, double *r);

#ifdef __cplusplus
}
#endif

#endif /* GOAT_DSP_H */
