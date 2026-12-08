#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "goat_dsp.h"
#include "goat_ipc.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#endif

#define PI 3.14159265358979323846

static int g_failures = 0;

#define CHECK(cond, ...)                                                         \
    do {                                                                         \
        if (!(cond)) {                                                           \
            fprintf(stderr, "  [FAIL] %s:%d: ", __FILE__, __LINE__);            \
            fprintf(stderr, __VA_ARGS__);                                        \
            fputc('\n', stderr);                                                 \
            g_failures++;                                                        \
        }                                                                        \
    } while (0)

static double db_to_lin(double db) { return pow(10.0, db * 0.05); }
static double lin_to_db(double lin) { return (lin > 1e-12) ? 20.0 * log10(lin) : -120.0; }

/* Measure steady-state gain (dB) of chain at a single sine frequency (input amplitude 0.1) */
static double measure_eq_sine_gain_db(
    const goat_chain_config_t *cfg,
    double fs,
    double freq_hz
) {
    goat_chain_state_t st;
    goat_chain_init(&st, fs);
    goat_chain_set_config(&st, cfg);
    goat_chain_reset(&st);

    const size_t total = 24000;
    const size_t warmup = 16000;
    const double amp = 0.05; /* -26 dBFS, safely below limiter */
    float buf[256 * 2];

    double in_sq = 0.0;
    double out_sq = 0.0;
    size_t idx = 0;

    while (idx < total) {
        size_t chunk = total - idx;
        if (chunk > 256) chunk = 256;
        for (size_t i = 0; i < chunk; ++i) {
            double s = amp * sin(2.0 * PI * freq_hz * (double)(idx + i) / fs);
            buf[2 * i] = (float)s;
            buf[2 * i + 1] = (float)s;
            if (idx + i >= warmup) {
                in_sq += s * s;
            }
        }
        goat_chain_process_interleaved_f32(&st, buf, chunk);
        for (size_t i = 0; i < chunk; ++i) {
            if (idx + i >= warmup) {
                double o = (double)buf[2 * i];
                out_sq += o * o;
            }
        }
        idx += chunk;
    }

    return lin_to_db(sqrt(out_sq / (double)(total - warmup)) / sqrt(in_sq / (double)(total - warmup)));
}

static void test_eq_filters(void) {
    printf("[TEST] EQ Parametric Filters (Bell, LowShelf, HighShelf, HPF, Notch)...\n");
    const double fs = 48000.0;

    /* 1. Bell +6 dB @ 1000 Hz */
    goat_chain_config_t cfg;
    goat_chain_config_default(&cfg);
    for (uint32_t i = 0; i < GOAT_EQ_MAX_BANDS; ++i) cfg.eq_bands[i].enabled = 0u;
    cfg.limiter.enabled = 0u;
    cfg.comp.enabled = 0u;

    cfg.eq_bands[0].enabled = 1u;
    cfg.eq_bands[0].type = GOAT_EQ_BELL;
    cfg.eq_bands[0].freq_hz = 1000.0f;
    cfg.eq_bands[0].gain_db = 6.0f;
    cfg.eq_bands[0].q = 1.41f;

    double m_1k = measure_eq_sine_gain_db(&cfg, fs, 1000.0);
    double a_1k = goat_eq_total_magnitude_db(&cfg, fs, 1000.0);
    double m_80 = measure_eq_sine_gain_db(&cfg, fs, 80.0);
    CHECK(fabs(m_1k - 6.0) < 0.05, "Bell +6dB @1kHz measured=%.3f dB", m_1k);
    CHECK(fabs(m_1k - a_1k) < 0.05, "Bell measured=%.3f vs analytical=%.3f", m_1k, a_1k);
    CHECK(fabs(m_80) < 0.15, "Bell @80Hz should be near 0dB, got %.3f dB", m_80);

    /* 2. Low-Shelf +6 dB @ 120 Hz */
    cfg.eq_bands[0].type = GOAT_EQ_LOW_SHELF;
    cfg.eq_bands[0].freq_hz = 120.0f;
    cfg.eq_bands[0].gain_db = 6.0f;
    cfg.eq_bands[0].q = 0.70710678f;

    double m_ls_low = measure_eq_sine_gain_db(&cfg, fs, 25.0);
    double m_ls_fc  = measure_eq_sine_gain_db(&cfg, fs, 120.0);
    double m_ls_hi  = measure_eq_sine_gain_db(&cfg, fs, 4000.0);
    double a_ls_fc  = goat_eq_total_magnitude_db(&cfg, fs, 120.0);
    CHECK(fabs(m_ls_low - 6.0) < 0.15, "LowShelf @25Hz expected ~6.0dB, got %.3f", m_ls_low);
    CHECK(fabs(m_ls_fc - 3.0) < 0.10, "LowShelf @fc expected ~3.0dB, got %.3f", m_ls_fc);
    CHECK(fabs(m_ls_fc - a_ls_fc) < 0.05, "LowShelf measured=%.3f vs analytical=%.3f", m_ls_fc, a_ls_fc);
    CHECK(fabs(m_ls_hi) < 0.05, "LowShelf @4kHz expected ~0dB, got %.3f", m_ls_hi);

    /* 3. High-Shelf -6 dB @ 4000 Hz */
    cfg.eq_bands[0].type = GOAT_EQ_HIGH_SHELF;
    cfg.eq_bands[0].freq_hz = 4000.0f;
    cfg.eq_bands[0].gain_db = -6.0f;
    cfg.eq_bands[0].q = 0.70710678f;
    double m_hs_fc = measure_eq_sine_gain_db(&cfg, fs, 4000.0);
    double m_hs_lo = measure_eq_sine_gain_db(&cfg, fs, 100.0);
    CHECK(fabs(m_hs_fc - (-3.0)) < 0.10, "HighShelf @fc expected ~-3.0dB, got %.3f", m_hs_fc);
    CHECK(fabs(m_hs_lo) < 0.05, "HighShelf @100Hz expected ~0dB, got %.3f", m_hs_lo);

    /* 4. High-Pass 12 dB/oct @ 200 Hz */
    cfg.eq_bands[0].type = GOAT_EQ_HIGH_PASS;
    cfg.eq_bands[0].freq_hz = 200.0f;
    cfg.eq_bands[0].q = 0.70710678f;
    cfg.eq_bands[0].slope_db = 12u;
    double m_hpf_50 = measure_eq_sine_gain_db(&cfg, fs, 50.0);
    double m_hpf_200 = measure_eq_sine_gain_db(&cfg, fs, 200.0);
    double m_hpf_4k = measure_eq_sine_gain_db(&cfg, fs, 4000.0);
    CHECK(fabs(m_hpf_200 - (-3.01)) < 0.10, "HPF @fc expected -3.01dB, got %.3f", m_hpf_200);
    CHECK(m_hpf_50 < -23.0 && m_hpf_50 > -25.5, "HPF @50Hz expected ~-24dB, got %.3f", m_hpf_50);
    CHECK(fabs(m_hpf_4k) < 0.05, "HPF @4kHz expected ~0dB, got %.3f", m_hpf_4k);

    /* 5. Steep 24 dB/oct High-Pass @ 200 Hz -> 50 Hz (2 octaves) should drop ~48 dB! */
    cfg.eq_bands[0].slope_db = 24u;
    double m_hpf24_50 = measure_eq_sine_gain_db(&cfg, fs, 50.0);
    double a_hpf24_50 = goat_eq_total_magnitude_db(&cfg, fs, 50.0);
    CHECK(m_hpf24_50 < -45.0, "HPF 24dB/oct @50Hz expected ~-48dB, got %.2f", m_hpf24_50);
    CHECK(fabs(m_hpf24_50 - a_hpf24_50) < 0.3, "HPF 24dB measured=%.2f vs analytical=%.2f", m_hpf24_50, a_hpf24_50);

    /* 6. Pro-Q Tilt Shelf +6 dB @ 1000 Hz -> 0 dB at pivot, ~+3 dB high, ~-3 dB low */
    cfg.eq_bands[0].type = GOAT_EQ_TILT_SHELF;
    cfg.eq_bands[0].freq_hz = 1000.0f;
    cfg.eq_bands[0].gain_db = 6.0f;
    cfg.eq_bands[0].q = 0.70710678f;
    cfg.eq_bands[0].slope_db = 12u;
    double m_tilt_pivot = measure_eq_sine_gain_db(&cfg, fs, 1000.0);
    double m_tilt_hi = measure_eq_sine_gain_db(&cfg, fs, 10000.0);
    double m_tilt_lo = measure_eq_sine_gain_db(&cfg, fs, 60.0);
    CHECK(fabs(m_tilt_pivot) < 0.10, "Tilt pivot @1kHz expected 0dB, got %.3f", m_tilt_pivot);
    CHECK(m_tilt_hi > 2.5 && m_tilt_lo < -2.5, "Tilt expected +3/-3dB, got hi=%.2f lo=%.2f", m_tilt_hi, m_tilt_lo);

    /* 7. Pro-Q Band Solo Audition @ 3400 Hz isolates 3400 Hz and rejects 120 Hz */
    cfg.eq_bands[0].type = GOAT_EQ_BELL;
    cfg.eq_bands[0].freq_hz = 3400.0f;
    cfg.eq_bands[0].gain_db = 0.0f;
    cfg.eq_bands[0].q = 4.0f;
    cfg.solo_band = 0;
    double solo_3400 = measure_eq_sine_gain_db(&cfg, fs, 3400.0);
    double solo_120 = measure_eq_sine_gain_db(&cfg, fs, 120.0);
    CHECK(solo_3400 - solo_120 > 24.0, "Solo audition isolation too weak: 3.4k=%.2f vs 120Hz=%.2f", solo_3400, solo_120);
}

static void test_eq_click_free_smoothing(void) {
    printf("[TEST] EQ Click-Free Parameter Smoothing...\n");
    const double fs = 48000.0;
    goat_chain_state_t st;
    goat_chain_config_t cfg;
    goat_chain_init(&st, fs);
    goat_chain_config_default(&cfg);
    for (uint32_t i = 0; i < GOAT_EQ_MAX_BANDS; ++i) cfg.eq_bands[i].enabled = 0u;
    cfg.limiter.enabled = 0u;
    cfg.eq_bands[0].enabled = 1u;
    cfg.eq_bands[0].type = GOAT_EQ_BELL;
    cfg.eq_bands[0].freq_hz = 1000.0f;
    cfg.eq_bands[0].gain_db = -12.0f;
    cfg.eq_bands[0].q = 1.0f;
    goat_chain_set_config(&st, &cfg);
    goat_chain_reset(&st);

    float buf[512 * 2];
    for (size_t i = 0; i < 512; ++i) {
        float v = 0.25f * sinf((float)(2.0 * PI * 1000.0 * (double)i / fs));
        buf[2 * i] = v;
        buf[2 * i + 1] = v;
    }
    goat_chain_process_interleaved_f32(&st, buf, 512);
    float last_before = buf[511 * 2];

    /* Sudden +24 dB swing mid-stream */
    cfg.eq_bands[0].gain_db = +12.0f;
    goat_chain_set_config(&st, &cfg);

    for (size_t i = 0; i < 512; ++i) {
        float v = 0.25f * sinf((float)(2.0 * PI * 1000.0 * (double)(512 + i) / fs));
        buf[2 * i] = v;
        buf[2 * i + 1] = v;
    }
    goat_chain_process_interleaved_f32(&st, buf, 512);

    float max_jump = fabsf(buf[0] - last_before);
    int any_nan = 0;
    for (size_t i = 1; i < 512; ++i) {
        if (!isfinite(buf[2 * i])) any_nan = 1;
        float d = fabsf(buf[2 * i] - buf[2 * (i - 1)]);
        if (d > max_jump) max_jump = d;
    }
    CHECK(!any_nan, "Found NaN/Inf during rapid EQ sweep");
    CHECK(max_jump < 0.25f, "Smoothing jump too large (click detected): %.4f", max_jump);
}

static void test_compressor_and_stereo_link(void) {
    printf("[TEST] Compressor Transfer Curve, Stereo Linking & Sidechain HPF...\n");
    const double fs = 48000.0;
    goat_chain_state_t st;
    goat_chain_config_t cfg;
    goat_chain_init(&st, fs);
    goat_chain_config_default(&cfg);
    cfg.eq_enabled = 0u;
    cfg.limiter.enabled = 0u;
    cfg.comp.enabled = 1u;
    cfg.comp.threshold_db = -18.0f;
    cfg.comp.ratio = 4.0f;
    cfg.comp.knee_db = 0.0f; /* Hard knee for exact analytical check */
    cfg.comp.attack_ms = 0.5f;
    cfg.comp.release_ms = 80.0f;
    cfg.comp.makeup_db = 0.0f;
    cfg.comp.sidechain_hpf_hz = 0.0f;
    cfg.comp.mix = 1.0f;
    goat_chain_set_config(&st, &cfg);
    goat_chain_reset(&st);

    /* Constant DC/peak test at -6 dBFS -> expected output = -18 + 12/4 = -15 dBFS (GR = -9.0 dB) */
    const double in_amp = db_to_lin(-6.0);
    float buf[256 * 2];
    for (int blk = 0; blk < 40; ++blk) {
        for (size_t i = 0; i < 256; ++i) {
            buf[2 * i] = (float)in_amp;
            buf[2 * i + 1] = (float)in_amp;
        }
        goat_chain_process_interleaved_f32(&st, buf, 256);
    }
    double out_db = lin_to_db(fabs((double)buf[510]));
    double expected_db = goat_comp_transfer_db(&cfg.comp, -6.0);
    CHECK(fabs(out_db - (-15.0)) < 0.15, "Comp -6dBFS @4:1 expected -15.0dBFS, got %.3f", out_db);
    CHECK(fabs(expected_db - (-15.0)) < 0.01, "Comp analytical curve expected -15.0, got %.3f", expected_db);
    CHECK(fabs(st.telemetry.comp_gr_db - (-9.0f)) < 0.15f, "Comp GR expected -9.0dB, got %.3f", st.telemetry.comp_gr_db);

    /* Stereo-Linking Imaging Preservation: L = -6 dBFS (gunshot), R = -24 dBFS (footstep) -> 18 dB L/R ratio MUST stay 18.0 dB */
    goat_chain_reset(&st);
    const double l_amp = db_to_lin(-6.0);
    const double r_amp = db_to_lin(-24.0);
    for (int blk = 0; blk < 40; ++blk) {
        for (size_t i = 0; i < 256; ++i) {
            buf[2 * i] = (float)l_amp;
            buf[2 * i + 1] = (float)r_amp;
        }
        goat_chain_process_interleaved_f32(&st, buf, 256);
    }
    double ratio_lr_db = lin_to_db(fabs((double)buf[510]) / fabs((double)buf[511]));
    CHECK(fabs(ratio_lr_db - 18.0) < 0.05, "Stereo imaging shifted! L/R delta=%.3f dB (expected 18.0)", ratio_lr_db);

    /* Sidechain HPF test: loud 40 Hz sub-bass should NOT heavily pump when SC-HPF = 180 Hz */
    cfg.comp.sidechain_hpf_hz = 180.0f;
    goat_chain_set_config(&st, &cfg);
    goat_chain_reset(&st);
    for (int blk = 0; blk < 40; ++blk) {
        for (size_t i = 0; i < 256; ++i) {
            double t = (double)(blk * 256 + (int)i) / fs;
            float s = (float)(db_to_lin(-6.0) * sin(2.0 * PI * 40.0 * t));
            buf[2 * i] = s;
            buf[2 * i + 1] = s;
        }
        goat_chain_process_interleaved_f32(&st, buf, 256);
    }
    CHECK(st.telemetry.comp_gr_db > -0.2f, "SC-HPF 180Hz failed to ignore 40Hz sub-bass: GR=%.3f dB", st.telemetry.comp_gr_db);
}

static void test_limiter_brickwall(void) {
    printf("[TEST] Limiter Brickwall (Zero-Latency Gaming & Lookahead Music)...\n");
    const double fs = 48000.0;
    goat_chain_state_t st;
    goat_chain_config_t cfg;
    goat_chain_init(&st, fs);
    goat_chain_config_default(&cfg);
    cfg.eq_enabled = 0u;
    cfg.comp.enabled = 0u;

    /* Mode 1: Zero-Latency Gaming */
    cfg.limiter.enabled = 1u;
    cfg.limiter.mode = GOAT_LIMITER_ZERO_LATENCY;
    cfg.limiter.ceiling_db = -1.0f;
    cfg.limiter.release_ms = 40.0f;
    goat_chain_set_config(&st, &cfg);
    goat_chain_reset(&st);

    CHECK(goat_chain_latency_samples(&st) == 0u, "Zero-latency mode reported non-zero latency");

    float buf[1024 * 2];
    double ceil_lin = db_to_lin(-1.0);
    for (size_t i = 0; i < 1024; ++i) {
        /* Huge +12 dBFS (4.0x) explosion burst in the middle */
        float v = (i >= 100 && i < 300)
            ? (4.0f * sinf((float)(2.0 * PI * 500.0 * (double)i / fs)))
            : (0.1f * sinf((float)(2.0 * PI * 500.0 * (double)i / fs)));
        buf[2 * i] = v;
        buf[2 * i + 1] = v;
    }
    goat_chain_process_interleaved_f32(&st, buf, 1024);

    double max_abs = 0.0;
    for (size_t i = 0; i < 1024 * 2; ++i) {
        double a = fabs((double)buf[i]);
        if (a > max_abs) max_abs = a;
    }
    CHECK(max_abs <= ceil_lin + 1e-5, "Zero-Latency Limiter overshot ceiling: max=%.6f > ceil=%.6f", max_abs, ceil_lin);
    CHECK(st.telemetry.limiter_hit == 1u, "Zero-Latency Limiter did not flag limiter_hit");

    /* Mode 2: Lookahead Music (1.5 ms) */
    cfg.limiter.mode = GOAT_LIMITER_LOOKAHEAD;
    cfg.limiter.ceiling_db = -0.3f;
    cfg.limiter.lookahead_ms = 1.5f;
    goat_chain_set_config(&st, &cfg);
    goat_chain_reset(&st);

    CHECK(goat_chain_latency_samples(&st) == 72u, "Lookahead 1.5ms @48kHz expected 72 samples, got %u", goat_chain_latency_samples(&st));
    ceil_lin = db_to_lin(-0.3);
    for (size_t i = 0; i < 1024; ++i) {
        float v = (i >= 200 && i < 400)
            ? (3.5f * sinf((float)(2.0 * PI * 1200.0 * (double)i / fs)))
            : (0.1f * sinf((float)(2.0 * PI * 1200.0 * (double)i / fs)));
        buf[2 * i] = v;
        buf[2 * i + 1] = v;
    }
    goat_chain_process_interleaved_f32(&st, buf, 1024);

    max_abs = 0.0;
    for (size_t i = 0; i < 1024 * 2; ++i) {
        double a = fabs((double)buf[i]);
        if (a > max_abs) max_abs = a;
    }
    CHECK(max_abs <= ceil_lin + 1e-5, "Lookahead Limiter overshot ceiling: max=%.6f > ceil=%.6f", max_abs, ceil_lin);
    CHECK(st.telemetry.limiter_gr_db < -6.0f, "Lookahead Limiter GR expected < -6dB, got %.2f", st.telemetry.limiter_gr_db);
}

static void test_r6_footsteps_preset(void) {
    printf("[TEST] Rainbow Six Siege Footsteps Preset (EQ + Comp + Limiter chain)...\n");
    const double fs = 48000.0;
    goat_chain_config_t cfg;
    goat_preset_gaming_r6_footsteps(&cfg);

    /* Verify analytical EQ emphasizes 3.4 kHz footsteps over 60 Hz rumble */
    double eq_60 = goat_eq_total_magnitude_db(&cfg, fs, 60.0);
    double eq_3400 = goat_eq_total_magnitude_db(&cfg, fs, 3400.0);
    double separation = eq_3400 - eq_60;
    printf("  R6 EQ @60Hz = %+.2f dB, @3.4kHz = %+.2f dB (footstep/rumble separation = %+.2f dB)\n",
           eq_60, eq_3400, separation);
    CHECK(separation > 4.5, "R6 preset separation too weak: %.2f dB", separation);

    /* Run combined explosion + footstep signal and confirm zero latency + strict ceiling */
    goat_chain_state_t st;
    goat_chain_init(&st, fs);
    goat_chain_set_config(&st, &cfg);
    goat_chain_reset(&st);
    CHECK(goat_chain_latency_samples(&st) == 0u, "R6 Gaming preset must have 0 samples latency!");

    float buf[1024 * 2];
    double ceil_lin = db_to_lin((double)cfg.limiter.ceiling_db);
    double peak = 0.0;
    for (int blk = 0; blk < 10; ++blk) {
        for (size_t i = 0; i < 1024; ++i) {
            double t = (double)(blk * 1024 + (int)i) / fs;
            double explosion = 1.2 * sin(2.0 * PI * 65.0 * t);
            double footstep = 0.04 * sin(2.0 * PI * 3400.0 * t);
            buf[2 * i] = (float)(explosion + footstep);
            buf[2 * i + 1] = (float)(explosion + footstep * 0.5);
        }
        goat_chain_process_interleaved_f32(&st, buf, 1024);
        for (size_t i = 0; i < 2048; ++i) {
            double a = fabs((double)buf[i]);
            if (a > peak) peak = a;
        }
    }
    CHECK(peak <= ceil_lin + 1e-5, "R6 chain exceeded ceiling: %.5f > %.5f", peak, ceil_lin);
}

static void test_ipc_shm(void) {
    printf("[TEST] Lock-Free Shared Memory IPC...\n");
#if defined(_WIN32)
    const char *shm_name = "Local\\GoatEqUnitTestShm_1";
#else
    const char *shm_name = "/goat_eq_unit_test_shm_1";
    goat_ipc_unlink(shm_name);
#endif

    goat_ipc_handle_t ui_h, dsp_h;
#if !defined(_WIN32)
    /* An interrupted creator may leave a zero-length object behind. */
    int empty_fd = shm_open(shm_name, O_RDWR | O_CREAT | O_EXCL, 0600);
    CHECK(empty_fd >= 0, "Failed to create empty SHM fixture");
    if (empty_fd >= 0) close(empty_fd);
    int open_result = goat_ipc_open(&dsp_h, shm_name, 0);
    CHECK(open_result < 0, "Open without creation must reject an incomplete SHM block");
    if (open_result == 0) goat_ipc_close(&dsp_h);
#endif
    CHECK(goat_ipc_open(&ui_h, shm_name, 1) == 0, "Failed to initialize SHM");
    CHECK(goat_ipc_open(&dsp_h, shm_name, 0) == 0, "Failed to open existing SHM");

    goat_chain_config_t tx_cfg, rx_cfg;
    goat_preset_gaming_r6_night_mode(&tx_cfg);
    goat_ipc_write_config(&ui_h, &tx_cfg);

    uint32_t seq = 0;
    CHECK(goat_ipc_read_config_if_changed(&dsp_h, &seq, &rx_cfg) == 1, "Expected new config read");
    CHECK(goat_ipc_read_config_if_changed(&dsp_h, &seq, &rx_cfg) == 0, "Expected unchanged config");
    CHECK(fabsf(rx_cfg.comp.threshold_db - tx_cfg.comp.threshold_db) < 1e-5f, "Config mismatch over SHM");

    goat_telemetry_t tx_tel, rx_tel;
    memset(&tx_tel, 0, sizeof(tx_tel));
    tx_tel.comp_gr_db = -7.25f;
    tx_tel.limiter_gr_db = -1.5f;
    tx_tel.sample_rate = 48000u;
    tx_tel.frames_processed = 96000ull;
    goat_ipc_write_telemetry(&dsp_h, &tx_tel, GOAT_BACKEND_WINDOWS_APO);

    uint32_t bkind = 0;
    CHECK(goat_ipc_read_telemetry(&ui_h, &rx_tel, &bkind) == 1, "Telemetry read failed");
    CHECK(bkind == GOAT_BACKEND_WINDOWS_APO, "Backend kind mismatch");
    CHECK(fabsf(rx_tel.comp_gr_db - (-7.25f)) < 1e-5f, "Telemetry comp_gr_db mismatch");

    float tx_scope[64 * 2], rx_scope[64 * 2];
    for (int i = 0; i < 64; ++i) {
        tx_scope[2 * i] = (float)i * 0.01f;
        tx_scope[2 * i + 1] = -(float)i * 0.01f;
    }
    goat_ipc_push_scope_interleaved(&dsp_h, tx_scope, 64);
    CHECK(goat_ipc_read_scope_latest(&ui_h, rx_scope, 64) == 64u, "Scope read count mismatch");
    CHECK(fabsf(rx_scope[126] - 0.63f) < 1e-5f, "Scope ring last frame mismatch: %.4f", rx_scope[126]);

    goat_ipc_close(&dsp_h);
    goat_ipc_close(&ui_h);
    goat_ipc_unlink(shm_name);
}

static void test_thdn_and_transparency(void) {
    printf("[TEST] Hi-Fi Transparency & THD+N @ 44.1 kHz (Spotify) & 48 kHz...\n");
    const double rates[2] = { 44100.0, 48000.0 };
    for (int r = 0; r < 2; ++r) {
        double fs = rates[r];
        goat_chain_state_t st;
        goat_chain_config_t cfg;
        goat_chain_init(&st, fs);
        goat_preset_music_flat(&cfg); /* Flat EQ + Lookahead Limiter (-0.3 dBFS) */
        goat_chain_set_config(&st, &cfg);
        goat_chain_reset(&st);

        uint32_t delay = goat_chain_latency_samples(&st);
        const size_t total = 16384;
        const size_t warmup = 4096;
        const double amp = db_to_lin(-1.5); /* Below -0.3 dBFS ceiling -> must be bit-transparent! */
        const double freq = 997.0;

        float *buf = (float *)calloc(total * 2u, sizeof(float));
        for (size_t i = 0; i < total; ++i) {
            float s = (float)(amp * sin(2.0 * PI * freq * (double)i / fs));
            buf[2 * i] = s;
            buf[2 * i + 1] = s;
        }
        goat_chain_process_interleaved_f32(&st, buf, total);

        double sig_sq = 0.0;
        double err_sq = 0.0;
        for (size_t i = warmup; i < total; ++i) {
            double expected = amp * sin(2.0 * PI * freq * (double)(i - delay) / fs);
            double actual = (double)buf[2 * i];
            double err = actual - expected;
            sig_sq += expected * expected;
            err_sq += err * err;
        }
        free(buf);

        double thdn_db = lin_to_db(sqrt(err_sq / sig_sq));
        printf("  @%.0f Hz: THD+N = %.1f dB (latency = %u samples)\n", fs, thdn_db, delay);
        CHECK(thdn_db < -115.0, "THD+N too high @%.0fHz: %.2f dB", fs, thdn_db);
    }
}

static void test_isp_true_peak_suppression(void) {
    printf("[TEST] Lookahead Limiter Inter-Sample Peak (ISP) Suppression @ 44.1 kHz...\n");
    const double fs = 44100.0;
    goat_chain_state_t st;
    goat_chain_config_t cfg;
    goat_chain_init(&st, fs);
    goat_preset_music_flat(&cfg);
    cfg.limiter.ceiling_db = -0.3f;
    cfg.limiter.lookahead_ms = 2.0f;
    goat_chain_set_config(&st, &cfg);
    goat_chain_reset(&st);

    /*
     * Worst-case fs/4 sine at 45 deg phase:
     * Sample peaks are 0.90 (-0.91 dBFS, BELOW -0.3 dBFS ceiling!),
     * but true analog inter-sample peak is 0.90 * sqrt(2) = 1.273 (+2.09 dBFS)!
     */
    const size_t n = 4096;
    float *buf = (float *)calloc(n * 2u, sizeof(float));
    for (size_t i = 0; i < n; ++i) {
        float s = (float)(0.90 * sqrt(2.0) * sin(2.0 * PI * (fs * 0.25) * (double)i / fs + PI * 0.25));
        buf[2 * i] = s;
        buf[2 * i + 1] = s;
    }
    goat_chain_process_interleaved_f32(&st, buf, n);
    free(buf);

    printf("  ISP fs/4 test -> Limiter GR = %.2f dB (hit=%u)\n", st.telemetry.limiter_gr_db, st.telemetry.limiter_hit);
    CHECK(st.telemetry.limiter_hit == 1u && st.telemetry.limiter_gr_db < -1.0f,
          "ISP estimator failed to catch inter-sample peak! GR=%.2f dB", st.telemetry.limiter_gr_db);
}

static void test_multi_sample_rates_and_preset_switches(void) {
    printf("[TEST] Multi-Sample-Rate Matrix (44.1 / 48 / 96 / 192 kHz) & Click-Free Switching...\n");
    const double rates[4] = { 44100.0, 48000.0, 96000.0, 192000.0 };
    for (int r = 0; r < 4; ++r) {
        double fs = rates[r];
        goat_chain_state_t st;
        goat_chain_config_t warm, r6;
        goat_chain_init(&st, fs);
        goat_preset_music_warm_hifi(&warm);
        goat_preset_gaming_r6_footsteps(&r6);
        goat_chain_set_config(&st, &warm);
        goat_chain_reset(&st);

        float buf[512 * 2];
        int any_nan = 0;
        for (int blk = 0; blk < 12; ++blk) {
            if (blk == 4) goat_chain_set_config(&st, &r6);
            if (blk == 8) {
                r6.bypass = 1u;
                goat_chain_set_config(&st, &r6);
            }
            for (size_t i = 0; i < 512; ++i) {
                double t = (double)(blk * 512 + (int)i) / fs;
                float s = (float)(0.25 * sin(2.0 * PI * 440.0 * t) + 0.12 * sin(2.0 * PI * 3400.0 * t));
                buf[2 * i] = s;
                buf[2 * i + 1] = s;
            }
            goat_chain_process_interleaved_f32(&st, buf, 512);
            for (size_t i = 0; i < 1024; ++i) {
                if (!isfinite(buf[i]) || fabsf(buf[i]) > 2.0f) any_nan = 1;
            }
        }
        CHECK(!any_nan, "Instability or NaN detected @ %.0f Hz during live preset/bypass switches", fs);
    }
}

static void benchmark_realtime(void) {
    printf("[BENCH] Real-Time CPU Load (Gaming Zero-Latency & Music O(1) Lookahead)...\n");
    const double rates[3] = { 44100.0, 48000.0, 192000.0 };
    for (int r = 0; r < 3; ++r) {
        double fs = rates[r];
        goat_chain_state_t st;
        goat_chain_config_t cfg;
        goat_chain_init(&st, fs);
        if (r == 1) goat_preset_gaming_r6_footsteps(&cfg);
        else goat_preset_music_warm_hifi(&cfg); /* Music Lookahead O(1) */
        goat_chain_set_config(&st, &cfg);
        goat_chain_reset(&st);

        const size_t block_frames = 256;
        const size_t total_frames = (size_t)(fs * 5.0); /* 5.0 seconds of real-time stereo */
        const size_t blocks = total_frames / block_frames;
        float buf[256 * 2];
        for (size_t i = 0; i < block_frames; ++i) {
            buf[2 * i] = 0.25f * sinf((float)i * 0.1f);
            buf[2 * i + 1] = 0.25f * cosf((float)i * 0.1f);
        }

        clock_t t0 = clock();
        for (size_t b = 0; b < blocks; ++b) {
            goat_chain_process_interleaved_f32(&st, buf, block_frames);
        }
        clock_t t1 = clock();
        double elapsed_sec = (double)(t1 - t0) / (double)CLOCKS_PER_SEC;
        double cpu_pct = (elapsed_sec / 5.0) * 100.0;
        printf("  @%.0f Hz (%s): 5.0 s processed in %.3f s (%.2f%% single-core CPU)\n",
               fs, (r == 1) ? "R6 Gaming 0ms" : "Music O(1) Lookahead", elapsed_sec, cpu_pct);
        CHECK(cpu_pct < 15.0, "CPU usage unexpectedly high @%.0fHz: %.2f%%", fs, cpu_pct);
    }
}

static void test_neural_warmth(void) {
    printf("[TEST] Neural Analog / Tube Warmth (2x OS 4-Unit Micro-GRU)...\n");
    const double fs = 48000.0;
    const size_t N = 8192;
    const size_t warmup = 2048;

    /* 1. Verify bit-exact transparent bypass & 0 latency when disabled */
    goat_chain_state_t st;
    goat_chain_config_t cfg;
    goat_chain_init(&st, fs);
    goat_chain_config_default(&cfg);
    cfg.eq_enabled = 0u;
    cfg.comp.enabled = 0u;
    cfg.limiter.enabled = 0u;
    cfg.warmth.enabled = 0u;
    goat_chain_set_config(&st, &cfg);
    goat_chain_reset(&st);
    CHECK(goat_chain_latency_samples(&st) == 0u, "Neural Warmth must add 0 latency!");

    float *buf = (float *)calloc(N * 2u, sizeof(float));
    double max_err = 0.0;
    for (size_t i = 0; i < N; ++i) {
        float s = 0.45f * sinf((float)(2.0 * PI * 440.0 * (double)i / fs));
        buf[2 * i] = s;
        buf[2 * i + 1] = s;
    }
    goat_chain_process_interleaved_f32(&st, buf, N);
    for (size_t i = warmup; i < N; ++i) {
        double exp_s = 0.45 * sin(2.0 * PI * 440.0 * (double)i / fs);
        double err = fabs((double)buf[2 * i] - exp_s);
        if (err > max_err) max_err = err;
    }
    CHECK(max_err < 1e-5, "Disabled Neural Warmth altered signal: max_err=%.7f", max_err);

    /* 2. Verify all 3 Micro-GRU models generate musical harmonics with near-zero DC offset */
    const char *names[3] = { "Triode Tube", "Warm Tape", "Console Transformer" };
    for (uint32_t m = 0; m < 3u; ++m) {
        cfg.warmth.enabled = 1u;
        cfg.warmth.model = m;
        cfg.warmth.drive = 0.65f;
        cfg.warmth.mix = 1.0f;
        goat_chain_set_config(&st, &cfg);
        goat_chain_reset(&st);

        for (size_t i = 0; i < N; ++i) {
            float s = 0.45f * sinf((float)(2.0 * PI * 440.0 * (double)i / fs));
            buf[2 * i] = s;
            buf[2 * i + 1] = s;
        }
        goat_chain_process_interleaved_f32(&st, buf, N);

        double dc_sum = 0.0;
        double diff_sq = 0.0;
        double sig_sq = 0.0;
        int any_nan = 0;
        for (size_t i = warmup; i < N; ++i) {
            double v = (double)buf[2 * i];
            double orig = 0.45 * sin(2.0 * PI * 440.0 * (double)i / fs);
            if (!isfinite(v) || fabs(v) > 2.0) any_nan = 1;
            dc_sum += v;
            diff_sq += (v - orig) * (v - orig);
            sig_sq += orig * orig;
        }
        double dc_mean = fabs(dc_sum / (double)(N - warmup));
        double harm_pct = sqrt(diff_sq / sig_sq) * 100.0;
        printf("  Model %u (%s): harmonic richness=%.2f%%, DC=%.6f, sat_meter=%.1f%%\n",
               m, names[m], harm_pct, dc_mean, st.telemetry.warmth_sat_pct);
        CHECK(!any_nan, "NaN or blowup in Neural Warmth model %u", m);
        CHECK(dc_mean < 0.005, "DC offset too high in model %u: %.6f", m, dc_mean);
        CHECK(harm_pct > 1.0 && harm_pct < 65.0, "Harmonic coloration out of musical range in model %u: %.2f%%", m, harm_pct);
    }
    free(buf);
}

int main(void) {
    printf("=== GOAT Equalizer — Core C11 DSP & Audio Quality Suite ===\n");
    test_eq_filters();
    test_eq_click_free_smoothing();
    test_neural_warmth();
    test_compressor_and_stereo_link();
    test_limiter_brickwall();
    test_r6_footsteps_preset();
    test_thdn_and_transparency();
    test_isp_true_peak_suppression();
    test_multi_sample_rates_and_preset_switches();
    test_ipc_shm();
    benchmark_realtime();

    if (g_failures == 0) {
        printf("\nALL TESTS PASSED! (0 failures)\n");
        return 0;
    }
    fprintf(stderr, "\nFAILED: %d check(s) failed.\n", g_failures);
    return 1;
}
