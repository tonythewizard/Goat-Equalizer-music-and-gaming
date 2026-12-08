/* System-wide PipeWire sink and playback stream for the C11 DSP chain. */
#define _POSIX_C_SOURCE 200809L

#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/file.h>

#include <pipewire/pipewire.h>
#include <pipewire/extensions/metadata.h>
#include <spa/param/audio/format-utils.h>
#include <spa/utils/json.h>

#include "goat_dsp.h"
#include "goat_ipc.h"

#define SINK_NAME "goat_equalizer_sink"
#define OUTPUT_NAME "goat_equalizer_output"
#define DEFAULT_SINK "default.audio.sink"
#define CONFIGURED_SINK "default.configured.audio.sink"
#define SAMPLE_RATE 48000
#define FRAME_BYTES (2 * sizeof(float))

struct graph_object {
    struct spa_list link;
    uint32_t id;
    uint32_t from, to;
    bool hardware, playback, moved;
    char *name;
    char *serial;
    char *target;
    char *saved_target;
};

struct goat_pw_app {
    struct pw_main_loop *loop;
    struct pw_stream *sink, *output;
    struct pw_metadata *metadata;
    struct pw_core *core;
    struct pw_registry *registry;
    struct spa_hook registry_listener, metadata_listener, core_listener;
    struct spa_hook sink_listener, output_listener;
    struct spa_list objects;
    struct spa_source *timer;
    char *default_sink, *configured_sink, *original_sink, *original_config, *output_target;
    bool routing, stopping;
    int exit_code;
    unsigned startup_ticks;

    goat_chain_state_t dsp;
    goat_ipc_handle_t shm;
    uint32_t last_seq;
};

static void capture_process(void *data) {
    struct goat_pw_app *app = data;
    if (pw_stream_trigger_process(app->output) < 0) {
        struct pw_buffer *in;
        while ((in = pw_stream_dequeue_buffer(app->sink)))
            pw_stream_queue_buffer(app->sink, in);
    }
}

static void playback_process(void *data) {
    struct goat_pw_app *app = data;
    struct pw_buffer *in = NULL, *next;
    while ((next = pw_stream_dequeue_buffer(app->sink))) {
        if (in) pw_stream_queue_buffer(app->sink, in);
        in = next;
    }

    struct pw_buffer *out = pw_stream_dequeue_buffer(app->output);
    if (out) {
        struct spa_data *dst = &out->buffer->datas[0];
        uint32_t frames = SPA_MIN(out->requested, dst->maxsize / FRAME_BYTES);
        if (!out->requested) frames = dst->maxsize / FRAME_BYTES;
        uint32_t copied = 0;
        if (in) {
            const struct spa_data *src = &in->buffer->datas[0];
            uint32_t offset = SPA_MIN(src->chunk->offset, src->maxsize);
            copied = SPA_MIN(frames, SPA_MIN(src->chunk->size, src->maxsize - offset) / FRAME_BYTES);
            if (!out->requested) frames = copied;
            memcpy(dst->data, SPA_PTROFF(src->data, offset, const void), copied * FRAME_BYTES);
        } else if (!out->requested) {
            frames = 0;
        }
        memset(SPA_PTROFF(dst->data, copied * FRAME_BYTES, void), 0,
               (frames - copied) * FRAME_BYTES);

        goat_chain_config_t cfg;
        if (goat_ipc_read_config_if_changed(&app->shm, &app->last_seq, &cfg))
            goat_chain_set_config(&app->dsp, &cfg);
        if (frames) {
            goat_chain_process_interleaved_f32(&app->dsp, dst->data, frames);
            goat_ipc_push_scope_interleaved(&app->shm, dst->data, frames);
            goat_ipc_write_telemetry(&app->shm, &app->dsp.telemetry, GOAT_BACKEND_LINUX_PIPEWIRE);
        }

        dst->chunk->offset = 0;
        dst->chunk->size = frames * FRAME_BYTES;
        dst->chunk->stride = FRAME_BYTES;
        out->size = frames;
        pw_stream_queue_buffer(app->output, out);
    }
    if (in) pw_stream_queue_buffer(app->sink, in);
}

static struct graph_object *find_object(struct goat_pw_app *app, uint32_t id) {
    struct graph_object *obj;
    spa_list_for_each(obj, &app->objects, link)
        if (obj->id == id) return obj;
    return NULL;
}

static void replace_string(char **dest, const char *value) {
    char *copy = value ? strdup(value) : NULL;
    free(*dest);
    *dest = copy;
}

static bool equal(const char *a, const char *b) {
    return a && b && strcmp(a, b) == 0;
}

static void set_default(struct goat_pw_app *app, const char *name) {
    if (!name) {
        pw_metadata_set_property(app->metadata, PW_ID_CORE, CONFIGURED_SINK, NULL, NULL);
        return;
    }
    char encoded[4096], json[4120];
    spa_json_encode_string(encoded, sizeof(encoded), name);
    snprintf(json, sizeof(json), "{\"name\":%s}", encoded);
    pw_metadata_set_property(app->metadata, PW_ID_CORE, CONFIGURED_SINK, "Spa:String:JSON", json);
}

static void set_target(struct goat_pw_app *app, uint32_t stream, const char *serial) {
    pw_metadata_set_property(app->metadata, stream, PW_KEY_TARGET_OBJECT,
                             serial ? "Spa:Id" : NULL, serial);
}

static int metadata_property(void *data, uint32_t subject, const char *key,
                             const char *type, const char *value) {
    (void)type;
    struct goat_pw_app *app = data;
    if (subject == PW_ID_CORE && (equal(key, DEFAULT_SINK) || equal(key, CONFIGURED_SINK))) {
        char name[4096];
        struct spa_json json, object;
        const char *parsed = NULL;
        if (value) {
            spa_json_init(&json, value, strlen(value));
            if (spa_json_enter_object(&json, &object) > 0) {
                char field[64];
                const char *token;
                int len;
                while ((len = spa_json_object_next(&object, field, sizeof(field), &token)) > 0) {
                    if (equal(field, "name") && spa_json_parse_stringn(token, len, name, sizeof(name)) > 0)
                        parsed = name;
                }
            }
        }
        replace_string(equal(key, DEFAULT_SINK) ? &app->default_sink : &app->configured_sink, parsed);
    } else if (equal(key, PW_KEY_TARGET_OBJECT)) {
        struct graph_object *obj = find_object(app, subject);
        if (obj) replace_string(&obj->target, value);
    }
    return 0;
}

static const struct pw_metadata_events metadata_events = {
    PW_VERSION_METADATA_EVENTS,
    .property = metadata_property,
};

static uint32_t get_id(const struct spa_dict *props, const char *key) {
    const char *value = spa_dict_lookup(props, key);
    return value ? (uint32_t)strtoul(value, NULL, 10) : PW_ID_ANY;
}

static void registry_global(void *data, uint32_t id, uint32_t permissions, const char *type,
                            uint32_t version, const struct spa_dict *props) {
    (void)permissions;
    (void)version;
    struct goat_pw_app *app = data;
    if (!props) return;
    if (equal(type, PW_TYPE_INTERFACE_Metadata) &&
        equal(spa_dict_lookup(props, PW_KEY_METADATA_NAME), "default")) {
        app->metadata = pw_registry_bind(app->registry, id, type, PW_VERSION_METADATA, 0);
        if (app->metadata)
            pw_metadata_add_listener(app->metadata, &app->metadata_listener, &metadata_events, app);
        return;
    }

    bool node = equal(type, PW_TYPE_INTERFACE_Node);
    if (!node && !equal(type, PW_TYPE_INTERFACE_Link)) return;
    struct graph_object *obj = calloc(1, sizeof(*obj));
    if (!obj) return;
    obj->id = id;
    obj->from = obj->to = PW_ID_ANY;
    if (node) {
        const char *media_class = spa_dict_lookup(props, PW_KEY_MEDIA_CLASS);
        replace_string(&obj->name, spa_dict_lookup(props, PW_KEY_NODE_NAME));
        replace_string(&obj->serial, spa_dict_lookup(props, PW_KEY_OBJECT_SERIAL));
        obj->hardware = equal(media_class, "Audio/Sink") && obj->name && obj->serial &&
                        !equal(obj->name, SINK_NAME) &&
                        !equal(spa_dict_lookup(props, PW_KEY_NODE_VIRTUAL), "true") &&
                        spa_dict_lookup(props, PW_KEY_DEVICE_ID);
        obj->playback = equal(media_class, "Stream/Output/Audio") && !equal(obj->name, OUTPUT_NAME);
    } else {
        obj->from = get_id(props, PW_KEY_LINK_OUTPUT_NODE);
        obj->to = get_id(props, PW_KEY_LINK_INPUT_NODE);
    }
    spa_list_append(&app->objects, &obj->link);
}

static void registry_remove(void *data, uint32_t id) {
    struct graph_object *obj = find_object(data, id);
    if (!obj) return;
    spa_list_remove(&obj->link);
    free(obj->name);
    free(obj->serial);
    free(obj->target);
    free(obj->saved_target);
    free(obj);
}

static const struct pw_registry_events registry_events = {
    PW_VERSION_REGISTRY_EVENTS,
    .global = registry_global,
    .global_remove = registry_remove,
};

/* Keep existing node-name IDs and fit longer node names into the SHM ABI. */
static bool matches_request(const char *name, const char *request) {
    if (strlen(name) < GOAT_IPC_DEVICE_ID_MAX) return equal(name, request);
    uint64_t hash = UINT64_C(14695981039346656037);
    for (const unsigned char *p = (const unsigned char *)name; *p; ++p)
        hash = (hash ^ *p) * UINT64_C(1099511628211);
    char id[32];
    snprintf(id, sizeof(id), "pipewire:%016llx", (unsigned long long)hash);
    return equal(id, request);
}

static struct graph_object *hardware_target(struct goat_pw_app *app, const char *request) {
    struct graph_object *obj, *fallback = NULL;
    spa_list_for_each(obj, &app->objects, link) {
        if (!obj->hardware) continue;
        if (matches_request(obj->name, request)) return obj;
        if (!fallback || equal(obj->name, app->original_sink)) fallback = obj;
    }
    return fallback;
}

static bool connect_stream(struct goat_pw_app *app, bool output, const char *target);

static void route_audio(void *data, uint64_t expirations) {
    (void)expirations;
    struct goat_pw_app *app = data;
    if (app->stopping) {
        pw_main_loop_quit(app->loop);
        return;
    }
    if (!app->routing && ++app->startup_ticks == 50) {
        fprintf(stderr, "GOAT Equalizer: no usable PipeWire output or WirePlumber routing\n");
        app->exit_code = 1;
        pw_main_loop_quit(app->loop);
        return;
    }
    if (!app->metadata || (!app->default_sink && app->startup_ticks < 10)) return;
    if (!app->original_sink && !equal(app->default_sink, SINK_NAME) && app->default_sink) {
        replace_string(&app->original_sink, app->default_sink);
        if (!equal(app->configured_sink, SINK_NAME))
            replace_string(&app->original_config, app->configured_sink);
    }

    char request[GOAT_IPC_DEVICE_ID_MAX] = "";
    if (!goat_ipc_read_target_device(&app->shm, request, sizeof(request))) return;
    struct graph_object *target = hardware_target(app, request);
    if (!target) return;
    if (!app->output) {
        if (!connect_stream(app, true, target->name) || !connect_stream(app, false, NULL)) {
            app->exit_code = 1;
            pw_main_loop_quit(app->loop);
            return;
        }
        replace_string(&app->output_target, target->serial);
        return;
    }

    uint32_t output_id = pw_stream_get_node_id(app->output);
    uint32_t sink_id = pw_stream_get_node_id(app->sink);
    if (output_id == PW_ID_ANY || sink_id == PW_ID_ANY) return;

    if (!equal(app->output_target, target->serial)) {
        set_target(app, output_id, target->serial);
        replace_string(&app->output_target, target->serial);
    }

    if (app->routing) return;
    struct graph_object *obj;
    bool linked = false;
    spa_list_for_each(obj, &app->objects, link)
        if (obj->from == output_id && obj->to == target->id) linked = true;
    struct graph_object *sink = find_object(app, sink_id);
    if (!linked || !sink || !sink->serial) return;

    if (!app->original_sink) replace_string(&app->original_sink, target->name);
    app->routing = true;
    set_default(app, SINK_NAME);
    replace_string(&app->configured_sink, SINK_NAME);
    spa_list_for_each(obj, &app->objects, link) {
        if (obj->from == PW_ID_ANY || obj->to == PW_ID_ANY) continue;
        struct graph_object *stream = find_object(app, obj->from);
        struct graph_object *dest = find_object(app, obj->to);
        if (!stream || !stream->playback || stream->moved || !dest || !dest->hardware) continue;
        replace_string(&stream->saved_target, stream->target);
        stream->moved = true;
        set_target(app, stream->id, sink->serial);
    }
}

static void request_stop(struct goat_pw_app *app) {
    if (app->stopping) return;
    app->stopping = true;
    if (!app->routing || !app->metadata) {
        pw_main_loop_quit(app->loop);
        return;
    }
    if (equal(app->configured_sink, SINK_NAME))
        set_default(app, app->original_config);
    struct graph_object *obj;
    struct graph_object *sink = find_object(app, pw_stream_get_node_id(app->sink));
    spa_list_for_each(obj, &app->objects, link)
        if (obj->playback && sink && equal(obj->target, sink->serial))
            set_target(app, obj->id, obj->saved_target);
    /* Leave the sink present briefly so WirePlumber can process the moves. */
    struct timespec delay = { .tv_nsec = 500000000 };
    pw_loop_update_timer(pw_main_loop_get_loop(app->loop), app->timer, &delay, NULL, false);
}

static void on_core_error(void *data, uint32_t id, int seq, int res, const char *message) {
    (void)seq;
    struct goat_pw_app *app = data;
    if (id == PW_ID_CORE && res == -EPIPE) {
        fprintf(stderr, "GOAT Equalizer: PipeWire disconnected: %s\n", message);
        app->exit_code = 1;
        pw_main_loop_quit(app->loop);
    }
}

static const struct pw_core_events core_events = {
    PW_VERSION_CORE_EVENTS,
    .error = on_core_error,
};

static void stream_state(void *data, enum pw_stream_state old, enum pw_stream_state state,
                         const char *error) {
    (void)old;
    struct goat_pw_app *app = data;
    if (state == PW_STREAM_STATE_ERROR) {
        fprintf(stderr, "GOAT Equalizer PipeWire stream: %s\n", error);
        app->exit_code = 1;
        request_stop(app);
    }
}

static const struct pw_stream_events sink_events = {
    PW_VERSION_STREAM_EVENTS, .state_changed = stream_state, .process = capture_process,
};
static const struct pw_stream_events output_events = {
    PW_VERSION_STREAM_EVENTS, .state_changed = stream_state, .process = playback_process,
};

static bool connect_stream(struct goat_pw_app *app, bool output, const char *target) {
    struct pw_properties *props = pw_properties_new(
        PW_KEY_NODE_NAME, output ? OUTPUT_NAME : SINK_NAME,
        PW_KEY_NODE_DESCRIPTION, output ? "GOAT Equalizer Playback" : "GOAT Equalizer",
        PW_KEY_MEDIA_CLASS, output ? "Stream/Output/Audio" : "Audio/Sink",
        PW_KEY_NODE_GROUP, SINK_NAME,
        PW_KEY_NODE_LINK_GROUP, SINK_NAME,
        PW_KEY_NODE_VIRTUAL, "true",
        PW_KEY_AUDIO_CHANNELS, "2",
        SPA_KEY_AUDIO_POSITION, "[ FL FR ]",
        NULL);
    if (!props) return false;
    if (output) {
        pw_properties_set(props, PW_KEY_TARGET_OBJECT, target);
        pw_properties_set(props, "node.dont-fallback", "true");
        pw_properties_set(props, PW_KEY_NODE_PASSIVE, "true");
    }
    struct pw_stream **stream = output ? &app->output : &app->sink;
    *stream = pw_stream_new(app->core, output ? OUTPUT_NAME : SINK_NAME, props);
    if (!*stream) return false;
    pw_stream_add_listener(*stream, output ? &app->output_listener : &app->sink_listener,
                           output ? &output_events : &sink_events, app);

    uint8_t buffer[256];
    struct spa_pod_builder builder = SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));
    const struct spa_pod *format = spa_format_audio_raw_build(&builder, SPA_PARAM_EnumFormat,
        &SPA_AUDIO_INFO_RAW_INIT(.format = SPA_AUDIO_FORMAT_F32, .rate = SAMPLE_RATE,
                                .channels = 2, .position = { SPA_AUDIO_CHANNEL_FL, SPA_AUDIO_CHANNEL_FR }));
    return pw_stream_connect(*stream, output ? PW_DIRECTION_OUTPUT : PW_DIRECTION_INPUT, PW_ID_ANY,
        PW_STREAM_FLAG_MAP_BUFFERS | PW_STREAM_FLAG_RT_PROCESS |
        (output ? PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_TRIGGER : PW_STREAM_FLAG_ASYNC),
        &format, 1) >= 0;
}

static void on_parent_closed(void *data, int fd, uint32_t mask) {
    (void)fd;
    (void)mask;
    request_stop(data);
}

static void on_signal(void *data, int signal_number) {
    (void)signal_number;
    request_stop(data);
}

int main(int argc, char **argv) {
    struct goat_pw_app app = {0};
    spa_list_init(&app.objects);
    bool watch_parent = argc == 2 && equal(argv[1], "--watch-parent");
    const char *runtime = getenv("XDG_RUNTIME_DIR");
    int lock = -1;
    if (runtime && *runtime) {
        int dir = open(runtime, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (dir >= 0) {
            lock = openat(dir, "goat-pipewire.lock", O_CREAT | O_NOFOLLOW | O_CLOEXEC | O_RDWR, 0600);
            close(dir);
        }
        if (lock < 0 || flock(lock, LOCK_EX | LOCK_NB) < 0) {
            fprintf(stderr, "GOAT Equalizer: cannot acquire the PipeWire daemon lock\n");
            if (lock >= 0) close(lock);
            return 1;
        }
    }
    pw_init(&argc, &argv);
    if (goat_ipc_open(&app.shm, NULL, 1) != 0) {
        fprintf(stderr, "GOAT Equalizer: cannot open shared memory\n");
        return 1;
    }

    goat_chain_init(&app.dsp, SAMPLE_RATE);
    goat_chain_config_t cfg;
    if (goat_ipc_read_config_if_changed(&app.shm, &app.last_seq, &cfg)) {
        goat_chain_set_config(&app.dsp, &cfg);
        goat_chain_reset(&app.dsp);
    }

    struct pw_context *context = NULL;
    app.exit_code = 1;
    app.loop = pw_main_loop_new(NULL);
    if (!app.loop) goto cleanup;
    struct pw_loop *loop = pw_main_loop_get_loop(app.loop);
    if (watch_parent && !pw_loop_add_io(loop, STDIN_FILENO, SPA_IO_HUP | SPA_IO_ERR, false,
                                       on_parent_closed, &app)) goto cleanup;
    pw_loop_add_signal(loop, SIGINT, on_signal, &app);
    pw_loop_add_signal(loop, SIGTERM, on_signal, &app);
    context = pw_context_new(loop, NULL, 0);
    if (!context || !(app.core = pw_context_connect(context, NULL, 0))) goto cleanup;
    pw_core_add_listener(app.core, &app.core_listener, &core_events, &app);
    app.registry = pw_core_get_registry(app.core, PW_VERSION_REGISTRY, 0);
    if (!app.registry) goto cleanup;
    pw_registry_add_listener(app.registry, &app.registry_listener, &registry_events, &app);
    app.timer = pw_loop_add_timer(loop, route_audio, &app);
    if (!app.timer) goto cleanup;
    struct timespec interval = { .tv_nsec = 100000000 };
    pw_loop_update_timer(loop, app.timer, &interval, &interval, false);
    app.exit_code = 0;
    pw_main_loop_run(app.loop);

cleanup:
    if (app.sink) pw_stream_disconnect(app.sink);
    if (app.output) pw_stream_destroy(app.output);
    if (app.sink) pw_stream_destroy(app.sink);
    if (app.metadata) pw_proxy_destroy((struct pw_proxy *)app.metadata);
    if (app.registry) pw_proxy_destroy((struct pw_proxy *)app.registry);
    if (app.core) pw_core_disconnect(app.core);
    if (context) pw_context_destroy(context);
    if (app.loop) pw_main_loop_destroy(app.loop);
    while (!spa_list_is_empty(&app.objects)) {
        struct graph_object *obj = spa_list_first(&app.objects, struct graph_object, link);
        registry_remove(&app, obj->id);
    }
    free(app.default_sink);
    free(app.configured_sink);
    free(app.original_sink);
    free(app.original_config);
    free(app.output_target);
    goat_ipc_close(&app.shm);
    pw_deinit();
    if (lock >= 0) close(lock);
    return app.exit_code;
}
