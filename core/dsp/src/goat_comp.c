#include "goat_dsp.h"
#include "goat_math.h"

#include <string.h>

static double compute_static_gr_db(
    double input_db,
    double threshold_db,
    double ratio,
    double knee_db
) {
    if (ratio <= 1.0001) {
        return 0.0;
    }
    double slope = 1.0 - (1.0 / ratio);
    double x_over = input_db - threshold_db;
    double half_knee = 0.5 * knee_db;

    if (knee_db <= 0.001) {
        return (x_over > 0.0) ? (-slope * x_over) : 0.0;
    }
    if (x_over <= -half_knee) {
        return 0.0;
    }
    if (x_over >= half_knee) {
        return -slope * x_over;
    }
    double diff = x_over + half_knee;
    return -slope * (diff * diff) / (2.0 * knee_db);
}

static double compute_effective_makeup_db(const goat_comp_config_t *cfg) {
    if (!cfg->auto_makeup) {
        return goat_clampd((double)cfg->makeup_db, -12.0, 24.0);
    }
    /* Conservative auto-makeup estimating typical ~-14 dBFS program level */
    double ratio = goat_clampd((double)cfg->ratio, 1.0, 20.0);
    double thresh = goat_clampd((double)cfg->threshold_db, -60.0, 0.0);
    double gr_at_ref = compute_static_gr_db(-14.0, thresh, ratio, (double)cfg->knee_db);
    double auto_gain = -0.65 * gr_at_ref;
    return goat_clampd(auto_gain, 0.0, 18.0);
}

void goat_comp_init(goat_comp_state_t *comp, double sample_rate) {
    memset(comp, 0, sizeof(*comp));
    comp->sample_rate = (sample_rate >= 8000.0) ? sample_rate : 48000.0;
    comp->smooth_coeff = goat_param_smooth_coeff(comp->sample_rate);
    comp->makeup_lin = 1.0;
    comp->makeup_target = 1.0;
    comp->wet = 0.0;
    comp->wet_target = 0.0;

    goat_comp_config_t def;
    memset(&def, 0, sizeof(def));
    def.enabled = 0u;
    def.auto_makeup = 0u;
    def.threshold_db = -18.0f;
    def.ratio = 3.0f;
    def.knee_db = 6.0f;
    def.attack_ms = 5.0f;
    def.release_ms = 120.0f;
    def.makeup_db = 0.0f;
    def.sidechain_hpf_hz = 0.0f;
    def.mix = 1.0f;
    goat_comp_set_config(comp, &def);
    goat_comp_reset(comp);
}

void goat_comp_reset(goat_comp_state_t *comp) {
    comp->sc_ic1eq[0] = 0.0;
    comp->sc_ic1eq[1] = 0.0;
    comp->sc_ic2eq[0] = 0.0;
    comp->sc_ic2eq[1] = 0.0;
    comp->gr_db = 0.0;
    comp->last_gr_db = 0.0f;
    comp->makeup_lin = comp->makeup_target;
    comp->wet = comp->wet_target;
}

void goat_comp_set_config(goat_comp_state_t *comp, const goat_comp_config_t *cfg) {
    goat_comp_config_t c = *cfg;
    c.threshold_db = goat_clampf(c.threshold_db, -60.0f, 0.0f);
    c.ratio = goat_clampf(c.ratio, 1.0f, 20.0f);
    c.knee_db = goat_clampf(c.knee_db, 0.0f, 18.0f);
    c.attack_ms = goat_clampf(c.attack_ms, 0.1f, 200.0f);
    c.release_ms = goat_clampf(c.release_ms, 5.0f, 1500.0f);
    c.makeup_db = goat_clampf(c.makeup_db, -12.0f, 24.0f);
    c.sidechain_hpf_hz = (c.sidechain_hpf_hz < 15.0f)
        ? 0.0f
        : goat_clampf(c.sidechain_hpf_hz, 20.0f, 300.0f);
    c.mix = goat_clampf(c.mix, 0.0f, 1.0f);

    comp->cfg = c;
    comp->attack_coeff = goat_time_coeff((double)c.attack_ms, comp->sample_rate);
    comp->release_coeff = goat_time_coeff((double)c.release_ms, comp->sample_rate);
    comp->makeup_target = goat_db_to_lin(compute_effective_makeup_db(&c));
    comp->wet_target = c.enabled ? (double)c.mix : 0.0;

    if (c.sidechain_hpf_hz >= 20.0f) {
        goat_compute_svf_coeffs(
            GOAT_EQ_HIGH_PASS,
            (double)c.sidechain_hpf_hz,
            0.0,
            0.7071067811865476,
            comp->sample_rate,
            &comp->sc_hpf.a1, &comp->sc_hpf.a2, &comp->sc_hpf.a3,
            &comp->sc_hpf.m0, &comp->sc_hpf.m1, &comp->sc_hpf.m2
        );
        comp->sc_hpf_active = 1u;
    } else {
        comp->sc_hpf_active = 0u;
    }
}

void goat_comp_process_sample(goat_comp_state_t *comp, double *l, double *r) {
    const double s = comp->smooth_coeff;
    comp->wet += (comp->wet_target - comp->wet) * s;
    comp->makeup_lin += (comp->makeup_target - comp->makeup_lin) * s;

    if (comp->wet < 1e-6 && comp->wet_target < 1e-6) {
        comp->gr_db *= comp->release_coeff;
        if (fabs(comp->gr_db) < 1e-4) {
            comp->gr_db = 0.0;
        }
        comp->last_gr_db = (float)comp->gr_db;
        return;
    }

    double dry_l = *l;
    double dry_r = *r;
    double sc_l = dry_l;
    double sc_r = dry_r;

    /* Optional 12 dB/oct Sidechain HPF (detector path only — audio stays untouched) */
    if (comp->sc_hpf_active) {
        const double a1 = comp->sc_hpf.a1;
        const double a2 = comp->sc_hpf.a2;
        const double a3 = comp->sc_hpf.a3;
        const double m0 = comp->sc_hpf.m0;
        const double m1 = comp->sc_hpf.m1;
        const double m2 = comp->sc_hpf.m2;

        double v3_l = sc_l - comp->sc_ic2eq[0];
        double v1_l = a1 * comp->sc_ic1eq[0] + a2 * v3_l;
        double v2_l = comp->sc_ic2eq[0] + a2 * comp->sc_ic1eq[0] + a3 * v3_l;
        comp->sc_ic1eq[0] = goat_sanitize_sample(2.0 * v1_l - comp->sc_ic1eq[0]);
        comp->sc_ic2eq[0] = goat_sanitize_sample(2.0 * v2_l - comp->sc_ic2eq[0]);
        sc_l = m0 * sc_l + m1 * v1_l + m2 * v2_l;

        double v3_r = sc_r - comp->sc_ic2eq[1];
        double v1_r = a1 * comp->sc_ic1eq[1] + a2 * v3_r;
        double v2_r = comp->sc_ic2eq[1] + a2 * comp->sc_ic1eq[1] + a3 * v3_r;
        comp->sc_ic1eq[1] = goat_sanitize_sample(2.0 * v1_r - comp->sc_ic1eq[1]);
        comp->sc_ic2eq[1] = goat_sanitize_sample(2.0 * v2_r - comp->sc_ic2eq[1]);
        sc_r = m0 * sc_r + m1 * v1_r + m2 * v2_r;
    }

    /* Stereo-linked peak detector: preserves 100% of directional spatial imaging (crucial for FPS) */
    double abs_l = fabs(sc_l);
    double abs_r = fabs(sc_r);
    double linked = (abs_l > abs_r) ? abs_l : abs_r;
    double level_db = goat_lin_to_db(linked);

    double target_gr_db = compute_static_gr_db(
        level_db,
        (double)comp->cfg.threshold_db,
        (double)comp->cfg.ratio,
        (double)comp->cfg.knee_db
    );

    /* Smooth branched gain-reduction envelope (AES 2012 standard topology) */
    if (target_gr_db < comp->gr_db) {
        comp->gr_db = comp->attack_coeff * comp->gr_db + (1.0 - comp->attack_coeff) * target_gr_db;
    } else {
        comp->gr_db = comp->release_coeff * comp->gr_db + (1.0 - comp->release_coeff) * target_gr_db;
    }
    comp->gr_db = goat_sanitize_sample(comp->gr_db);
    if (comp->gr_db > 0.0) {
        comp->gr_db = 0.0;
    }
    comp->last_gr_db = (float)comp->gr_db;

    double gain_lin = goat_db_to_lin(comp->gr_db) * comp->makeup_lin;
    double wet_l = dry_l * gain_lin;
    double wet_r = dry_r * gain_lin;

    if (comp->wet >= 0.999999) {
        *l = wet_l;
        *r = wet_r;
    } else {
        *l = dry_l + comp->wet * (wet_l - dry_l);
        *r = dry_r + comp->wet * (wet_r - dry_r);
    }
}

double goat_comp_transfer_db(const goat_comp_config_t *cfg, double input_db) {
    if (!cfg || !cfg->enabled) {
        return input_db;
    }
    double gr = compute_static_gr_db(
        input_db,
        goat_clampd((double)cfg->threshold_db, -60.0, 0.0),
        goat_clampd((double)cfg->ratio, 1.0, 20.0),
        goat_clampd((double)cfg->knee_db, 0.0, 18.0)
    );
    double makeup = compute_effective_makeup_db(cfg);
    return input_db + gr + makeup;
}
