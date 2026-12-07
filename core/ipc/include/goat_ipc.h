#ifndef GOAT_IPC_H
#define GOAT_IPC_H

#include "goat_dsp.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GOAT_IPC_MAGIC 0x474F4154u /* "GOAT" */
#define GOAT_IPC_VERSION 4u
#define GOAT_IPC_SCOPE_FRAMES 2048u /* Power of 2 for fast masking */
#define GOAT_IPC_DEVICE_ID_MAX 64u

typedef enum goat_backend_kind {
    GOAT_BACKEND_NONE = 0,
    GOAT_BACKEND_WINDOWS_APO = 1,
    GOAT_BACKEND_LINUX_PIPEWIRE = 2,
    GOAT_BACKEND_WAV_OFFLINE = 3
} goat_backend_kind_t;

typedef struct goat_shm_block {
    uint32_t magic;
    uint32_t version;
    volatile uint32_t config_seq;    /* Seqlock: odd = writing, even = stable */
    volatile uint32_t telemetry_seq; /* Seqlock: odd = writing, even = stable */

    goat_chain_config_t config;
    char target_device_guid[GOAT_IPC_DEVICE_ID_MAX]; /* "" = all/default, else "{GUID}" */
    goat_telemetry_t telemetry;

    volatile uint32_t backend_kind;
    volatile uint32_t scope_write_pos;
    float scope_ring[GOAT_IPC_SCOPE_FRAMES * 2u];
} goat_shm_block_t;

typedef struct goat_ipc_handle {
    goat_shm_block_t *block;
    void *os_handle; /* HANDLE on Windows, int fd cast on Linux */
    int is_owner;
} goat_ipc_handle_t;

/*
 * Open (or create) the shared memory region.
 * Pass name_override = NULL to use the default system-wide name.
 * Returns 0 on success, negative error code on failure.
 */
int goat_ipc_open(goat_ipc_handle_t *h, const char *name_override, int create_if_missing);
void goat_ipc_close(goat_ipc_handle_t *h);
void goat_ipc_unlink(const char *name_override);

/* UI/CLI -> DSP (writer) */
void goat_ipc_write_config(goat_ipc_handle_t *h, const goat_chain_config_t *cfg);
void goat_ipc_write_target_device(goat_ipc_handle_t *h, const char *device_guid);
int goat_ipc_read_target_device(goat_ipc_handle_t *h, char *out_guid, size_t out_cap);

/*
 * DSP RT thread (wait-free reader):
 * Returns 1 if a new consistent config was copied into out_cfg and *last_seq updated.
 * Returns 0 if unchanged or writer is currently mid-update (never blocks!).
 */
int goat_ipc_read_config_if_changed(
    goat_ipc_handle_t *h,
    uint32_t *last_seq,
    goat_chain_config_t *out_cfg
);

/* DSP -> UI/CLI (telemetry writer & reader) */
void goat_ipc_write_telemetry(
    goat_ipc_handle_t *h,
    const goat_telemetry_t *tel,
    uint32_t backend_kind
);

int goat_ipc_read_telemetry(
    goat_ipc_handle_t *h,
    goat_telemetry_t *out_tel,
    uint32_t *out_backend_kind
);

/* DSP -> UI live audio scope ring buffer (for UI FFT spectrum analyzer) */
void goat_ipc_push_scope_interleaved(
    goat_ipc_handle_t *h,
    const float *interleaved_stereo,
    size_t num_frames
);

size_t goat_ipc_read_scope_latest(
    goat_ipc_handle_t *h,
    float *out_interleaved_stereo,
    size_t num_frames
);

#ifdef __cplusplus
}
#endif

#endif /* GOAT_IPC_H */
