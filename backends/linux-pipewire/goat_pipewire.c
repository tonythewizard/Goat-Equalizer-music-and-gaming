/*
 * GOAT Equalizer — Native Linux PipeWire Filter Daemon (ISO C11)
 *
 * Exposes a virtual stereo PipeWire audio sink ("GOAT Equalizer") wired through
 * the pure C11 DSP chain (EQ -> Compressor -> Limiter) with ~2-4 ms latency and
 * zero root privileges required.
 *
 * Communicates lock-free with the Desktop UI & CLI via POSIX Shared Memory
 * (/goat_equalizer_shm_v1).
 */

#include <errno.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <spa/param/audio/format-utils.h>
#include <spa/param/latency-utils.h>
#include <spa/pod/builder.h>
#include <pipewire/pipewire.h>
#include <pipewire/filter.h>

#include "goat_dsp.h"
#include "goat_ipc.h"

struct port_data {
    struct goat_pw_app *app;
};

struct goat_pw_app {
    struct pw_main_loop *loop;
    struct pw_filter *filter;
    struct port_data *in_l;
    struct port_data *in_r;
    struct port_data *out_l;
    struct port_data *out_r;

    goat_chain_state_t dsp;
    goat_ipc_handle_t shm;
    uint32_t last_seq;
    double sample_rate;
};

static void on_process(void *userdata, struct spa_io_position *position) {
    struct goat_pw_app *app = (struct goat_pw_app *)userdata;
    uint32_t n_samples = position->clock.duration;
    if (n_samples == 0u) return;

    if (position->clock.rate.denom > 0) {
        double sr = (double)position->clock.rate.denom;
        if (fabs(sr - app->sample_rate) > 1.0 && sr >= 8000.0) {
            app->sample_rate = sr;
            goat_chain_init(&app->dsp, sr);
            app->last_seq = 0u;
        }
    }

    /* Wait-free config update from UI/CLI via POSIX Shared Memory */
    goat_chain_config_t cfg;
    if (goat_ipc_read_config_if_changed(&app->shm, &app->last_seq, &cfg)) {
        goat_chain_set_config(&app->dsp, &cfg);
    }

    float *in_l = (float *)pw_filter_get_dsp_buffer(app->in_l, n_samples);
    float *in_r = (float *)pw_filter_get_dsp_buffer(app->in_r, n_samples);
    float *out_l = (float *)pw_filter_get_dsp_buffer(app->out_l, n_samples);
    float *out_r = (float *)pw_filter_get_dsp_buffer(app->out_r, n_samples);

    if (!out_l || !out_r) return;

    if (!in_l || !in_r) {
        memset(out_l, 0, n_samples * sizeof(float));
        memset(out_r, 0, n_samples * sizeof(float));
        return;
    }

    memcpy(out_l, in_l, n_samples * sizeof(float));
    memcpy(out_r, in_r, n_samples * sizeof(float));

    goat_chain_process_planar_f32(&app->dsp, out_l, out_r, n_samples);

    /* Push interleaved scope chunk for UI FFT analyzer (stack buffer, zero malloc) */
    float scope_tmp[256 * 2];
    uint32_t pos = 0u;
    while (pos < n_samples) {
        uint32_t chunk = n_samples - pos;
        if (chunk > 256u) chunk = 256u;
        for (uint32_t i = 0; i < chunk; ++i) {
            scope_tmp[2u * i] = out_l[pos + i];
            scope_tmp[2u * i + 1u] = out_r[pos + i];
        }
        goat_ipc_push_scope_interleaved(&app->shm, scope_tmp, chunk);
        pos += chunk;
    }

    goat_ipc_write_telemetry(&app->shm, &app->dsp.telemetry, GOAT_BACKEND_LINUX_PIPEWIRE);
}

static const struct pw_filter_events filter_events = {
    PW_VERSION_FILTER_EVENTS,
    .process = on_process,
};

static void do_quit(void *userdata, int signal_number) {
    (void)signal_number;
    struct goat_pw_app *app = (struct goat_pw_app *)userdata;
    pw_main_loop_quit(app->loop);
}

int main(int argc, char *argv[]) {
    struct goat_pw_app app;
    memset(&app, 0, sizeof(app));
    app.sample_rate = 48000.0;

    pw_init(&argc, &argv);

    if (goat_ipc_open(&app.shm, NULL, 1) != 0) {
        fprintf(stderr, "GOAT Equalizer PipeWire: impossibile aprire Shared Memory IPC\n");
        pw_deinit();
        return 1;
    }

    goat_chain_init(&app.dsp, app.sample_rate);
    goat_chain_config_t cfg;
    if (goat_ipc_read_config_if_changed(&app.shm, &app.last_seq, &cfg)) {
        goat_chain_set_config(&app.dsp, &cfg);
        goat_chain_reset(&app.dsp);
    }

    app.loop = pw_main_loop_new(NULL);
    pw_loop_add_signal(pw_main_loop_get_loop(app.loop), SIGINT, do_quit, &app);
    pw_loop_add_signal(pw_main_loop_get_loop(app.loop), SIGTERM, do_quit, &app);

    app.filter = pw_filter_new_simple(
        pw_main_loop_get_loop(app.loop),
        "goat-equalizer",
        pw_properties_new(
            PW_KEY_MEDIA_TYPE, "Audio",
            PW_KEY_MEDIA_CATEGORY, "Filter",
            PW_KEY_MEDIA_ROLE, "DSP",
            PW_KEY_NODE_DESCRIPTION, "GOAT Equalizer (EQ + Comp + Limiter)",
            NULL
        ),
        &filter_events,
        &app
    );

    app.in_l = (struct port_data *)pw_filter_add_port(
        app.filter, PW_DIRECTION_INPUT, PW_FILTER_PORT_FLAG_MAP_BUFFERS,
        sizeof(struct port_data),
        pw_properties_new(PW_KEY_FORMAT_DSP, "32 bit float mono audio",
                          PW_KEY_PORT_NAME, "in_FL", PW_KEY_AUDIO_CHANNEL, "FL", NULL),
        NULL, 0
    );
    app.in_r = (struct port_data *)pw_filter_add_port(
        app.filter, PW_DIRECTION_INPUT, PW_FILTER_PORT_FLAG_MAP_BUFFERS,
        sizeof(struct port_data),
        pw_properties_new(PW_KEY_FORMAT_DSP, "32 bit float mono audio",
                          PW_KEY_PORT_NAME, "in_FR", PW_KEY_AUDIO_CHANNEL, "FR", NULL),
        NULL, 0
    );
    app.out_l = (struct port_data *)pw_filter_add_port(
        app.filter, PW_DIRECTION_OUTPUT, PW_FILTER_PORT_FLAG_MAP_BUFFERS,
        sizeof(struct port_data),
        pw_properties_new(PW_KEY_FORMAT_DSP, "32 bit float mono audio",
                          PW_KEY_PORT_NAME, "out_FL", PW_KEY_AUDIO_CHANNEL, "FL", NULL),
        NULL, 0
    );
    app.out_r = (struct port_data *)pw_filter_add_port(
        app.filter, PW_DIRECTION_OUTPUT, PW_FILTER_PORT_FLAG_MAP_BUFFERS,
        sizeof(struct port_data),
        pw_properties_new(PW_KEY_FORMAT_DSP, "32 bit float mono audio",
                          PW_KEY_PORT_NAME, "out_FR", PW_KEY_AUDIO_CHANNEL, "FR", NULL),
        NULL, 0
    );

    uint8_t buffer[1024];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));
    const struct spa_pod *params[1];
    params[0] = spa_process_latency_build(
        &b, SPA_PARAM_ProcessLatency,
        &SPA_PROCESS_LATENCY_INFO_INIT(.ns = 0)
    );

    if (pw_filter_connect(app.filter, PW_FILTER_FLAG_RT_PROCESS, params, 1) < 0) {
        fprintf(stderr, "GOAT Equalizer PipeWire: impossibile connettere il filtro\n");
        pw_filter_destroy(app.filter);
        pw_main_loop_destroy(app.loop);
        goat_ipc_close(&app.shm);
        pw_deinit();
        return 1;
    }

    printf("GOAT Equalizer PipeWire daemon attivo (SHM: /goat_equalizer_shm_v1)\n");
    pw_main_loop_run(app.loop);

    pw_filter_destroy(app.filter);
    pw_main_loop_destroy(app.loop);
    goat_ipc_close(&app.shm);
    pw_deinit();
    return 0;
}
