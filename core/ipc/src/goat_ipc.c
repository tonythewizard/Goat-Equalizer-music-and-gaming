#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "goat_ipc.h"

#include <stdio.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <intrin.h>

#define GOAT_DEFAULT_SHM_NAME "Local\\GoatEqualizerShm_v1"

typedef struct goat_win_ipc_handles {
    HANDLE file;
    HANDLE map;
} goat_win_ipc_handles_t;

static inline uint32_t atomic_load_u32(volatile uint32_t *p) {
    uint32_t v = *p;
    _ReadWriteBarrier();
    MemoryBarrier();
    return v;
}

static inline void atomic_store_u32(volatile uint32_t *p, uint32_t v) {
    MemoryBarrier();
    *p = v;
    MemoryBarrier();
}

static inline void full_fence(void) {
    MemoryBarrier();
}

static int open_file_backed_shm(const char *path, int create_if_missing, HANDLE *out_file, HANDLE *out_map, int *out_created) {
    DWORD disp = create_if_missing ? OPEN_ALWAYS : OPEN_EXISTING;
    HANDLE f = CreateFileA(
        path,
        GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        NULL,
        disp,
        FILE_ATTRIBUTE_NORMAL,
        NULL
    );
    if (f == INVALID_HANDLE_VALUE) {
        return -1;
    }

    int created = (GetLastError() != ERROR_ALREADY_EXISTS);
    LARGE_INTEGER sz;
    sz.QuadPart = 0;
    if (!GetFileSizeEx(f, &sz) || (size_t)sz.QuadPart < sizeof(goat_shm_block_t)) {
        if (!create_if_missing) {
            CloseHandle(f);
            return -2;
        }
        LARGE_INTEGER target;
        target.QuadPart = (LONGLONG)sizeof(goat_shm_block_t);
        if (!SetFilePointerEx(f, target, NULL, FILE_BEGIN) || !SetEndOfFile(f)) {
            CloseHandle(f);
            return -3;
        }
        created = 1;
    }

    HANDLE m = CreateFileMappingA(
        f,
        NULL,
        PAGE_READWRITE,
        0,
        (DWORD)sizeof(goat_shm_block_t),
        NULL
    );
    if (!m) {
        CloseHandle(f);
        return -4;
    }

    *out_file = f;
    *out_map = m;
    *out_created = created;
    return 0;
}

#else /* POSIX / Linux */
#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define GOAT_DEFAULT_SHM_NAME "/goat_equalizer_shm_v1"

static inline uint32_t atomic_load_u32(volatile uint32_t *p) {
    return atomic_load_explicit((_Atomic uint32_t *)p, memory_order_acquire);
}

static inline void atomic_store_u32(volatile uint32_t *p, uint32_t v) {
    atomic_store_explicit((_Atomic uint32_t *)p, v, memory_order_release);
}

static inline void full_fence(void) {
    atomic_thread_fence(memory_order_seq_cst);
}
#endif

static void init_fresh_block(goat_shm_block_t *blk) {
    memset(blk, 0, sizeof(*blk));
    goat_chain_config_default(&blk->config);
    blk->telemetry.input_peak_db[0] = -120.0f;
    blk->telemetry.input_peak_db[1] = -120.0f;
    blk->telemetry.input_rms_db[0] = -120.0f;
    blk->telemetry.input_rms_db[1] = -120.0f;
    blk->telemetry.output_peak_db[0] = -120.0f;
    blk->telemetry.output_peak_db[1] = -120.0f;
    blk->telemetry.output_rms_db[0] = -120.0f;
    blk->telemetry.output_rms_db[1] = -120.0f;
    blk->config_seq = 2u;
    blk->telemetry_seq = 2u;
    blk->version = GOAT_IPC_VERSION;
    full_fence();
    blk->magic = GOAT_IPC_MAGIC;
    full_fence();
}

int goat_ipc_open(goat_ipc_handle_t *h, const char *name_override, int create_if_missing) {
    if (!h) return -1;
    memset(h, 0, sizeof(*h));

#if defined(_WIN32)
    HANDLE file = INVALID_HANDLE_VALUE;
    HANDLE map = NULL;
    int created = 0;

    if (name_override && name_override[0] != '\0') {
        /* Explicit named mapping (isolated unit tests or custom channel) */
        if (create_if_missing) {
            map = CreateFileMappingA(
                INVALID_HANDLE_VALUE,
                NULL,
                PAGE_READWRITE,
                0,
                (DWORD)sizeof(goat_shm_block_t),
                name_override
            );
            if (!map) return -2;
            created = (GetLastError() != ERROR_ALREADY_EXISTS);
        } else {
            map = OpenFileMappingA(FILE_MAP_ALL_ACCESS, FALSE, name_override);
            if (!map) return -3;
        }
    } else {
        /*
         * Default system-wide SHM:
         * File-backed mapping in %ProgramData%\GoatEqualizer\shm_v1.bin so Session 0
         * (audiodg.exe / LOCAL SERVICE running Windows APO) and Session 1 (desktop UI/CLI)
         * share the exact same physical RAM pages without needing SeCreateGlobalPrivilege.
         */
        char progdata[MAX_PATH];
        char dir_path[MAX_PATH];
        char file_path[MAX_PATH];
        int ok = -1;

        DWORD n = GetEnvironmentVariableA("ProgramData", progdata, MAX_PATH);
        if (n == 0 || n >= MAX_PATH) {
            strcpy_s(progdata, sizeof(progdata), "C:\\ProgramData");
        }
        snprintf(dir_path, sizeof(dir_path), "%s\\GoatEqualizer", progdata);
        snprintf(file_path, sizeof(file_path), "%s\\shm_v%u.bin", dir_path, (unsigned)GOAT_IPC_VERSION);

        CreateDirectoryA(dir_path, NULL);
        ok = open_file_backed_shm(file_path, create_if_missing, &file, &map, &created);

        if (ok != 0) {
            /* Fallback to Local\ pagefile mapping if ProgramData is not yet writable */
            if (create_if_missing) {
                map = CreateFileMappingA(
                    INVALID_HANDLE_VALUE,
                    NULL,
                    PAGE_READWRITE,
                    0,
                    (DWORD)sizeof(goat_shm_block_t),
                    GOAT_DEFAULT_SHM_NAME
                );
                if (!map) return -2;
                created = (GetLastError() != ERROR_ALREADY_EXISTS);
            } else {
                map = OpenFileMappingA(FILE_MAP_ALL_ACCESS, FALSE, GOAT_DEFAULT_SHM_NAME);
                if (!map) return -3;
            }
        }
    }

    void *view = MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(goat_shm_block_t));
    if (!view) {
        CloseHandle(map);
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
        return -4;
    }

    goat_win_ipc_handles_t *wh = (goat_win_ipc_handles_t *)HeapAlloc(
        GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(goat_win_ipc_handles_t)
    );
    if (!wh) {
        UnmapViewOfFile(view);
        CloseHandle(map);
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
        return -6;
    }
    wh->file = file;
    wh->map = map;

    h->os_handle = (void *)wh;
    h->block = (goat_shm_block_t *)view;
    h->is_owner = created;

    if (created || h->block->magic != GOAT_IPC_MAGIC || h->block->version != GOAT_IPC_VERSION) {
        if (create_if_missing) {
            init_fresh_block(h->block);
        } else {
            goat_ipc_close(h);
            return -5;
        }
    }
    return 0;
#else
    const char *name = (name_override && name_override[0] != '\0')
        ? name_override
        : GOAT_DEFAULT_SHM_NAME;

    int flags = O_RDWR | (create_if_missing ? O_CREAT : 0);
    int fd = shm_open(name, flags, 0600);
    if (fd < 0) return -3;

    /* Serialize sizing and initialization before any process inspects the mapping. */
    int result;
    do {
        result = flock(fd, LOCK_EX);
    } while (result < 0 && errno == EINTR);
    struct stat status;
    if (result < 0 || fstat(fd, &status) < 0) {
        close(fd);
        return -2;
    }

    int created = status.st_size < (off_t)sizeof(goat_shm_block_t);
    if (created && (!create_if_missing || ftruncate(fd, (off_t)sizeof(goat_shm_block_t)) < 0)) {
        close(fd);
        return -2;
    }

    void *view = mmap(NULL, sizeof(goat_shm_block_t), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (view == MAP_FAILED) {
        close(fd);
        return -4;
    }

    h->os_handle = (void *)(intptr_t)(fd + 1);
    h->block = (goat_shm_block_t *)view;
    h->is_owner = created;

    if (created || h->block->magic != GOAT_IPC_MAGIC || h->block->version != GOAT_IPC_VERSION) {
        if (create_if_missing) {
            init_fresh_block(h->block);
        } else {
            goat_ipc_close(h);
            return -5;
        }
    }
    flock(fd, LOCK_UN);
    return 0;
#endif
}

void goat_ipc_close(goat_ipc_handle_t *h) {
    if (!h) return;
#if defined(_WIN32)
    if (h->block) {
        UnmapViewOfFile(h->block);
        h->block = NULL;
    }
    if (h->os_handle) {
        goat_win_ipc_handles_t *wh = (goat_win_ipc_handles_t *)h->os_handle;
        if (wh->map) CloseHandle(wh->map);
        if (wh->file != INVALID_HANDLE_VALUE && wh->file != NULL) CloseHandle(wh->file);
        HeapFree(GetProcessHeap(), 0, wh);
        h->os_handle = NULL;
    }
#else
    if (h->block) {
        munmap(h->block, sizeof(goat_shm_block_t));
        h->block = NULL;
    }
    if (h->os_handle) {
        int fd = (int)((intptr_t)h->os_handle - 1);
        close(fd);
        h->os_handle = NULL;
    }
#endif
    h->is_owner = 0;
}

void goat_ipc_unlink(const char *name_override) {
#if defined(_WIN32)
    (void)name_override;
#else
    const char *name = (name_override && name_override[0] != '\0')
        ? name_override
        : GOAT_DEFAULT_SHM_NAME;
    shm_unlink(name);
#endif
}

void goat_ipc_write_config(goat_ipc_handle_t *h, const goat_chain_config_t *cfg) {
    if (!h || !h->block || !cfg) return;
    goat_shm_block_t *blk = h->block;

    uint32_t seq = atomic_load_u32(&blk->config_seq);
    if (seq & 1u) seq += 1u;

    atomic_store_u32(&blk->config_seq, seq + 1u);
    blk->config = *cfg;
    full_fence();
    atomic_store_u32(&blk->config_seq, seq + 2u);
}

void goat_ipc_write_target_device(goat_ipc_handle_t *h, const char *device_guid) {
    if (!h || !h->block) return;
    goat_shm_block_t *blk = h->block;

    uint32_t seq = atomic_load_u32(&blk->config_seq);
    if (seq & 1u) seq += 1u;

    atomic_store_u32(&blk->config_seq, seq + 1u);
    memset(blk->target_device_guid, 0, sizeof(blk->target_device_guid));
    if (device_guid && device_guid[0] != '\0') {
        size_t n = strlen(device_guid);
        if (n >= GOAT_IPC_DEVICE_ID_MAX) n = GOAT_IPC_DEVICE_ID_MAX - 1u;
        memcpy(blk->target_device_guid, device_guid, n);
    }
    full_fence();
    atomic_store_u32(&blk->config_seq, seq + 2u);
}

int goat_ipc_read_target_device(goat_ipc_handle_t *h, char *out_guid, size_t out_cap) {
    if (!h || !h->block || !out_guid || out_cap == 0u) return 0;
    goat_shm_block_t *blk = h->block;

    uint32_t seq1 = atomic_load_u32(&blk->config_seq);
    if (seq1 & 1u) return 0;

    char tmp[GOAT_IPC_DEVICE_ID_MAX];
    memcpy(tmp, blk->target_device_guid, sizeof(tmp));
    tmp[GOAT_IPC_DEVICE_ID_MAX - 1u] = '\0';
    full_fence();
    uint32_t seq2 = atomic_load_u32(&blk->config_seq);
    if (seq1 != seq2) return 0;

    size_t n = strlen(tmp);
    if (n >= out_cap) n = out_cap - 1u;
    memcpy(out_guid, tmp, n);
    out_guid[n] = '\0';
    return 1;
}

int goat_ipc_read_config_if_changed(
    goat_ipc_handle_t *h,
    uint32_t *last_seq,
    goat_chain_config_t *out_cfg
) {
    if (!h || !h->block || !last_seq || !out_cfg) return 0;
    goat_shm_block_t *blk = h->block;

    uint32_t seq1 = atomic_load_u32(&blk->config_seq);
    if ((seq1 & 1u) || seq1 == *last_seq) {
        return 0;
    }

    goat_chain_config_t tmp = blk->config;
    full_fence();
    uint32_t seq2 = atomic_load_u32(&blk->config_seq);
    if (seq1 != seq2) {
        return 0;
    }

    *out_cfg = tmp;
    *last_seq = seq2;
    return 1;
}

void goat_ipc_write_telemetry(
    goat_ipc_handle_t *h,
    const goat_telemetry_t *tel,
    uint32_t backend_kind
) {
    if (!h || !h->block || !tel) return;
    goat_shm_block_t *blk = h->block;

    uint32_t seq = atomic_load_u32(&blk->telemetry_seq);
    if (seq & 1u) seq += 1u;

    atomic_store_u32(&blk->telemetry_seq, seq + 1u);
    blk->telemetry = *tel;
    blk->backend_kind = backend_kind;
    full_fence();
    atomic_store_u32(&blk->telemetry_seq, seq + 2u);
}

int goat_ipc_read_telemetry(
    goat_ipc_handle_t *h,
    goat_telemetry_t *out_tel,
    uint32_t *out_backend_kind
) {
    if (!h || !h->block || !out_tel) return 0;
    goat_shm_block_t *blk = h->block;

    for (int attempt = 0; attempt < 4; ++attempt) {
        uint32_t seq1 = atomic_load_u32(&blk->telemetry_seq);
        if (seq1 & 1u) continue;
        goat_telemetry_t tmp = blk->telemetry;
        uint32_t kind = blk->backend_kind;
        full_fence();
        uint32_t seq2 = atomic_load_u32(&blk->telemetry_seq);
        if (seq1 == seq2) {
            *out_tel = tmp;
            if (out_backend_kind) *out_backend_kind = kind;
            return 1;
        }
    }
    return 0;
}

void goat_ipc_push_scope_interleaved(
    goat_ipc_handle_t *h,
    const float *interleaved_stereo,
    size_t num_frames
) {
    if (!h || !h->block || !interleaved_stereo || num_frames == 0u) return;
    goat_shm_block_t *blk = h->block;
    const uint32_t mask = GOAT_IPC_SCOPE_FRAMES - 1u;

    uint32_t wp = atomic_load_u32(&blk->scope_write_pos);
    for (size_t i = 0; i < num_frames; ++i) {
        uint32_t slot = (wp + (uint32_t)i) & mask;
        blk->scope_ring[2u * slot] = interleaved_stereo[2u * i];
        blk->scope_ring[2u * slot + 1u] = interleaved_stereo[2u * i + 1u];
    }
    atomic_store_u32(&blk->scope_write_pos, wp + (uint32_t)num_frames);
}

size_t goat_ipc_read_scope_latest(
    goat_ipc_handle_t *h,
    float *out_interleaved_stereo,
    size_t num_frames
) {
    if (!h || !h->block || !out_interleaved_stereo || num_frames == 0u) return 0u;
    goat_shm_block_t *blk = h->block;
    if (num_frames > GOAT_IPC_SCOPE_FRAMES) {
        num_frames = GOAT_IPC_SCOPE_FRAMES;
    }

    const uint32_t mask = GOAT_IPC_SCOPE_FRAMES - 1u;
    uint32_t wp = atomic_load_u32(&blk->scope_write_pos);
    uint32_t start = wp - (uint32_t)num_frames;

    for (size_t i = 0; i < num_frames; ++i) {
        uint32_t slot = (start + (uint32_t)i) & mask;
        out_interleaved_stereo[2u * i] = blk->scope_ring[2u * slot];
        out_interleaved_stereo[2u * i + 1u] = blk->scope_ring[2u * slot + 1u];
    }
    return num_frames;
}
