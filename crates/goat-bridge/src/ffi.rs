#![allow(dead_code, non_camel_case_types)]

use std::ffi::{c_char, c_int, c_void};

pub const GOAT_EQ_MAX_BANDS: usize = 24;
pub const GOAT_MAX_CHANNELS: usize = 2;
pub const GOAT_IPC_SCOPE_FRAMES: usize = 2048;

pub const GOAT_MODE_MUSIC: u32 = 0;
pub const GOAT_MODE_GAMING: u32 = 1;

pub const GOAT_EQ_BELL: u32 = 0;
pub const GOAT_EQ_LOW_SHELF: u32 = 1;
pub const GOAT_EQ_HIGH_SHELF: u32 = 2;
pub const GOAT_EQ_HIGH_PASS: u32 = 3;
pub const GOAT_EQ_LOW_PASS: u32 = 4;
pub const GOAT_EQ_NOTCH: u32 = 5;
pub const GOAT_EQ_BAND_PASS: u32 = 6;
pub const GOAT_EQ_TILT_SHELF: u32 = 7;

pub const GOAT_LIMITER_ZERO_LATENCY: u32 = 0;
pub const GOAT_LIMITER_LOOKAHEAD: u32 = 1;

pub const GOAT_WARMTH_TRIODE_TUBE: u32 = 0;
pub const GOAT_WARMTH_WARM_TAPE: u32 = 1;
pub const GOAT_WARMTH_CONSOLE_XFORM: u32 = 2;

pub const GOAT_BACKEND_NONE: u32 = 0;
pub const GOAT_BACKEND_WINDOWS_APO: u32 = 1;
pub const GOAT_BACKEND_LINUX_PIPEWIRE: u32 = 2;
pub const GOAT_BACKEND_WAV_OFFLINE: u32 = 3;

#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct goat_eq_band_config_t {
    pub enabled: u32,
    pub filter_type: u32,
    pub freq_hz: f32,
    pub gain_db: f32,
    pub q: f32,
    pub slope_db: u32,
}

#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct goat_comp_config_t {
    pub enabled: u32,
    pub auto_makeup: u32,
    pub threshold_db: f32,
    pub ratio: f32,
    pub knee_db: f32,
    pub attack_ms: f32,
    pub release_ms: f32,
    pub makeup_db: f32,
    pub sidechain_hpf_hz: f32,
    pub mix: f32,
}

#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct goat_warmth_config_t {
    pub enabled: u32,
    pub model: u32,
    pub drive: f32,
    pub mix: f32,
}

#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct goat_limiter_config_t {
    pub enabled: u32,
    pub mode: u32,
    pub ceiling_db: f32,
    pub release_ms: f32,
    pub lookahead_ms: f32,
    pub _pad: f32,
}

#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct goat_chain_config_t {
    pub bypass: u32,
    pub profile_mode: u32,
    pub eq_enabled: u32,
    pub preamp_db: f32,
    pub solo_band: i32,
    pub _pad_cfg: u32,
    pub eq_bands: [goat_eq_band_config_t; GOAT_EQ_MAX_BANDS],
    pub warmth: goat_warmth_config_t,
    pub comp: goat_comp_config_t,
    pub limiter: goat_limiter_config_t,
}

#[repr(C)]
#[derive(Debug, Clone, Copy, Default)]
pub struct goat_telemetry_t {
    pub input_peak_db: [f32; GOAT_MAX_CHANNELS],
    pub input_rms_db: [f32; GOAT_MAX_CHANNELS],
    pub output_peak_db: [f32; GOAT_MAX_CHANNELS],
    pub output_rms_db: [f32; GOAT_MAX_CHANNELS],
    pub comp_gr_db: f32,
    pub limiter_gr_db: f32,
    pub limiter_hit: u32,
    pub sample_rate: u32,
    pub warmth_sat_pct: f32,
    pub _pad_tel: u32,
    pub frames_processed: u64,
}

#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct goat_ipc_handle_t {
    pub block: *mut c_void,
    pub os_handle: *mut c_void,
    pub is_owner: c_int,
}

impl Default for goat_ipc_handle_t {
    fn default() -> Self {
        Self {
            block: std::ptr::null_mut(),
            os_handle: std::ptr::null_mut(),
            is_owner: 0,
        }
    }
}

/* Opaque heap-sized buffer for goat_chain_state_t when running built-in preview DSP */
#[repr(C, align(8))]
pub struct GoatChainOpaque {
    pub _storage: [u8; 32768],
}

unsafe extern "C" {
    pub fn goat_chain_config_default(cfg: *mut goat_chain_config_t);
    pub fn goat_chain_sanitize_config(cfg: *mut goat_chain_config_t, sample_rate: f64);

    pub fn goat_chain_init(st: *mut c_void, sample_rate: f64);
    pub fn goat_chain_reset(st: *mut c_void);
    pub fn goat_chain_set_config(st: *mut c_void, cfg: *const goat_chain_config_t);
    pub fn goat_chain_process_interleaved_f32(
        st: *mut c_void,
        interleaved_stereo: *mut f32,
        num_frames: usize,
    );
    pub fn goat_chain_latency_samples(st: *const c_void) -> u32;
    pub fn goat_chain_state_sizeof() -> usize;
    pub fn goat_chain_get_telemetry(st: *const c_void, out: *mut goat_telemetry_t);

    pub fn goat_eq_band_magnitude_db(
        band: *const goat_eq_band_config_t,
        sample_rate: f64,
        freq_hz: f64,
    ) -> f64;
    pub fn goat_eq_total_magnitude_db(
        cfg: *const goat_chain_config_t,
        sample_rate: f64,
        freq_hz: f64,
    ) -> f64;
    pub fn goat_comp_transfer_db(cfg: *const goat_comp_config_t, input_db: f64) -> f64;

    pub fn goat_preset_music_flat(cfg: *mut goat_chain_config_t);
    pub fn goat_preset_music_warm_hifi(cfg: *mut goat_chain_config_t);
    pub fn goat_preset_music_vocal_clarity(cfg: *mut goat_chain_config_t);
    pub fn goat_preset_gaming_r6_footsteps(cfg: *mut goat_chain_config_t);
    pub fn goat_preset_gaming_r6_night_mode(cfg: *mut goat_chain_config_t);
    pub fn goat_preset_gaming_fps_competitive(cfg: *mut goat_chain_config_t);

    pub fn goat_ipc_open(
        h: *mut goat_ipc_handle_t,
        name_override: *const c_char,
        create_if_missing: c_int,
    ) -> c_int;
    pub fn goat_ipc_close(h: *mut goat_ipc_handle_t);
    pub fn goat_ipc_write_config(h: *mut goat_ipc_handle_t, cfg: *const goat_chain_config_t);
    pub fn goat_ipc_write_target_device(h: *mut goat_ipc_handle_t, device_guid: *const c_char);
    pub fn goat_ipc_read_config_if_changed(
        h: *mut goat_ipc_handle_t,
        last_seq: *mut u32,
        out_cfg: *mut goat_chain_config_t,
    ) -> c_int;
    pub fn goat_ipc_write_telemetry(
        h: *mut goat_ipc_handle_t,
        tel: *const goat_telemetry_t,
        backend_kind: u32,
    );
    pub fn goat_ipc_read_telemetry(
        h: *mut goat_ipc_handle_t,
        out_tel: *mut goat_telemetry_t,
        out_backend_kind: *mut u32,
    ) -> c_int;
    pub fn goat_ipc_push_scope_interleaved(
        h: *mut goat_ipc_handle_t,
        interleaved_stereo: *const f32,
        num_frames: usize,
    );
    pub fn goat_ipc_read_scope_latest(
        h: *mut goat_ipc_handle_t,
        out_interleaved_stereo: *mut f32,
        num_frames: usize,
    ) -> usize;
}
