pub mod ffi;
pub mod neural;
#[cfg(target_os = "linux")]
pub mod pipewire;
pub mod presets;
pub mod watcher;

use serde::{Deserialize, Serialize};
use std::f32::consts::PI;
use std::ffi::c_void;
use std::sync::atomic::{AtomicBool, AtomicU32, Ordering};
use std::sync::Arc;
use std::thread;
use std::time::Duration;

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum ProfileMode {
    Music,
    Gaming,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum PresetCategory {
    Music,
    Gaming,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum EqFilterType {
    Bell,
    LowShelf,
    HighShelf,
    HighPass,
    LowPass,
    Notch,
    BandPass,
    TiltShelf,
}

impl EqFilterType {
    pub fn to_u32(self) -> u32 {
        match self {
            Self::Bell => ffi::GOAT_EQ_BELL,
            Self::LowShelf => ffi::GOAT_EQ_LOW_SHELF,
            Self::HighShelf => ffi::GOAT_EQ_HIGH_SHELF,
            Self::HighPass => ffi::GOAT_EQ_HIGH_PASS,
            Self::LowPass => ffi::GOAT_EQ_LOW_PASS,
            Self::Notch => ffi::GOAT_EQ_NOTCH,
            Self::BandPass => ffi::GOAT_EQ_BAND_PASS,
            Self::TiltShelf => ffi::GOAT_EQ_TILT_SHELF,
        }
    }

    pub fn from_u32(v: u32) -> Self {
        match v {
            ffi::GOAT_EQ_LOW_SHELF => Self::LowShelf,
            ffi::GOAT_EQ_HIGH_SHELF => Self::HighShelf,
            ffi::GOAT_EQ_HIGH_PASS => Self::HighPass,
            ffi::GOAT_EQ_LOW_PASS => Self::LowPass,
            ffi::GOAT_EQ_NOTCH => Self::Notch,
            ffi::GOAT_EQ_BAND_PASS => Self::BandPass,
            ffi::GOAT_EQ_TILT_SHELF => Self::TiltShelf,
            _ => Self::Bell,
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum LimiterMode {
    ZeroLatency,
    Lookahead,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize, Default)]
#[serde(rename_all = "snake_case")]
pub enum WarmthModel {
    #[default]
    TriodeTube,
    WarmTape,
    ConsoleXform,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct WarmthConfig {
    pub enabled: bool,
    pub model: WarmthModel,
    pub drive: f32,
    pub mix: f32,
}

impl Default for WarmthConfig {
    fn default() -> Self {
        Self {
            enabled: false,
            model: WarmthModel::TriodeTube,
            drive: 0.35,
            mix: 1.0,
        }
    }
}

fn default_slope_db() -> u32 {
    12
}
fn default_solo_band() -> i32 {
    -1
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct EqBandConfig {
    pub enabled: bool,
    pub filter_type: EqFilterType,
    pub freq_hz: f32,
    pub gain_db: f32,
    pub q: f32,
    #[serde(default = "default_slope_db")]
    pub slope_db: u32,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct CompConfig {
    pub enabled: bool,
    pub auto_makeup: bool,
    pub threshold_db: f32,
    pub ratio: f32,
    pub knee_db: f32,
    pub attack_ms: f32,
    pub release_ms: f32,
    pub makeup_db: f32,
    pub sidechain_hpf_hz: f32,
    pub mix: f32,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct LimiterConfig {
    pub enabled: bool,
    pub mode: LimiterMode,
    pub ceiling_db: f32,
    pub release_ms: f32,
    pub lookahead_ms: f32,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct ChainConfig {
    pub bypass: bool,
    pub profile_mode: ProfileMode,
    pub eq_enabled: bool,
    pub preamp_db: f32,
    #[serde(default = "default_solo_band")]
    pub solo_band: i32,
    pub eq_bands: Vec<EqBandConfig>,
    #[serde(default)]
    pub warmth: WarmthConfig,
    pub comp: CompConfig,
    pub limiter: LimiterConfig,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct BandCurveDto {
    pub band_index: usize,
    pub points: Vec<[f32; 2]>,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct EvaluatedCurves {
    pub eq_curve: Vec<[f32; 2]>,
    pub eq_band_curves: Vec<BandCurveDto>,
    pub comp_curve: Vec<[f32; 2]>,
    pub recommended_preamp_db: f32,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct SpectralPeak {
    pub freq_hz: f32,
    pub db: f32,
}

impl ChainConfig {
    pub fn default_music() -> Self {
        let mut raw = std::mem::MaybeUninit::<ffi::goat_chain_config_t>::zeroed();
        unsafe { ffi::goat_chain_config_default(raw.as_mut_ptr()) };
        Self::from_ffi(&unsafe { raw.assume_init() })
    }

    pub fn from_ffi(raw: &ffi::goat_chain_config_t) -> Self {
        let bands = raw
            .eq_bands
            .iter()
            .map(|b| EqBandConfig {
                enabled: b.enabled != 0,
                filter_type: EqFilterType::from_u32(b.filter_type),
                freq_hz: b.freq_hz,
                gain_db: b.gain_db,
                q: b.q,
                slope_db: if b.slope_db == 0 { 12 } else { b.slope_db },
            })
            .collect();

        Self {
            bypass: raw.bypass != 0,
            profile_mode: if raw.profile_mode == ffi::GOAT_MODE_GAMING {
                ProfileMode::Gaming
            } else {
                ProfileMode::Music
            },
            eq_enabled: raw.eq_enabled != 0,
            preamp_db: raw.preamp_db,
            solo_band: raw.solo_band,
            eq_bands: bands,
            warmth: WarmthConfig {
                enabled: raw.warmth.enabled != 0,
                model: match raw.warmth.model {
                    ffi::GOAT_WARMTH_WARM_TAPE => WarmthModel::WarmTape,
                    ffi::GOAT_WARMTH_CONSOLE_XFORM => WarmthModel::ConsoleXform,
                    _ => WarmthModel::TriodeTube,
                },
                drive: raw.warmth.drive,
                mix: raw.warmth.mix,
            },
            comp: CompConfig {
                enabled: raw.comp.enabled != 0,
                auto_makeup: raw.comp.auto_makeup != 0,
                threshold_db: raw.comp.threshold_db,
                ratio: raw.comp.ratio,
                knee_db: raw.comp.knee_db,
                attack_ms: raw.comp.attack_ms,
                release_ms: raw.comp.release_ms,
                makeup_db: raw.comp.makeup_db,
                sidechain_hpf_hz: raw.comp.sidechain_hpf_hz,
                mix: raw.comp.mix,
            },
            limiter: LimiterConfig {
                enabled: raw.limiter.enabled != 0,
                mode: if raw.limiter.mode == ffi::GOAT_LIMITER_LOOKAHEAD {
                    LimiterMode::Lookahead
                } else {
                    LimiterMode::ZeroLatency
                },
                ceiling_db: raw.limiter.ceiling_db,
                release_ms: raw.limiter.release_ms,
                lookahead_ms: raw.limiter.lookahead_ms,
            },
        }
    }

    pub fn to_ffi(&self) -> ffi::goat_chain_config_t {
        let mut raw = std::mem::MaybeUninit::<ffi::goat_chain_config_t>::zeroed();
        unsafe { ffi::goat_chain_config_default(raw.as_mut_ptr()) };
        let mut out = unsafe { raw.assume_init() };

        out.bypass = u32::from(self.bypass);
        out.profile_mode = match self.profile_mode {
            ProfileMode::Music => ffi::GOAT_MODE_MUSIC,
            ProfileMode::Gaming => ffi::GOAT_MODE_GAMING,
        };
        out.eq_enabled = u32::from(self.eq_enabled);
        out.preamp_db = self.preamp_db;
        out.solo_band = self.solo_band;

        for (i, slot) in out.eq_bands.iter_mut().enumerate() {
            if let Some(b) = self.eq_bands.get(i) {
                slot.enabled = u32::from(b.enabled);
                slot.filter_type = b.filter_type.to_u32();
                slot.freq_hz = b.freq_hz;
                slot.gain_db = b.gain_db;
                slot.q = b.q;
                slot.slope_db = if b.slope_db == 0 { 12 } else { b.slope_db };
            } else {
                slot.enabled = 0;
            }
        }

        out.warmth = ffi::goat_warmth_config_t {
            enabled: u32::from(self.warmth.enabled),
            model: match self.warmth.model {
                WarmthModel::TriodeTube => ffi::GOAT_WARMTH_TRIODE_TUBE,
                WarmthModel::WarmTape => ffi::GOAT_WARMTH_WARM_TAPE,
                WarmthModel::ConsoleXform => ffi::GOAT_WARMTH_CONSOLE_XFORM,
            },
            drive: self.warmth.drive,
            mix: self.warmth.mix,
        };

        out.comp = ffi::goat_comp_config_t {
            enabled: u32::from(self.comp.enabled),
            auto_makeup: u32::from(self.comp.auto_makeup),
            threshold_db: self.comp.threshold_db,
            ratio: self.comp.ratio,
            knee_db: self.comp.knee_db,
            attack_ms: self.comp.attack_ms,
            release_ms: self.comp.release_ms,
            makeup_db: self.comp.makeup_db,
            sidechain_hpf_hz: self.comp.sidechain_hpf_hz,
            mix: self.comp.mix,
        };

        out.limiter = ffi::goat_limiter_config_t {
            enabled: u32::from(self.limiter.enabled),
            mode: match self.limiter.mode {
                LimiterMode::ZeroLatency => ffi::GOAT_LIMITER_ZERO_LATENCY,
                LimiterMode::Lookahead => ffi::GOAT_LIMITER_LOOKAHEAD,
            },
            ceiling_db: self.limiter.ceiling_db,
            release_ms: self.limiter.release_ms,
            lookahead_ms: self.limiter.lookahead_ms,
            _pad: 0.0,
        };

        unsafe { ffi::goat_chain_sanitize_config(&mut out, 48000.0) };
        out
    }

    /// Evaluate the exact C11 EQ frequency response curve at `num_points` log-spaced frequencies (20 Hz..20 kHz).
    pub fn eq_curve(&self, sample_rate: f64, num_points: usize) -> Vec<[f32; 2]> {
        let raw = self.to_ffi();
        let n = num_points.max(16);
        let log_min = 20.0_f64.ln();
        let log_max = 20000.0_f64.ln();
        (0..n)
            .map(|i| {
                let t = i as f64 / (n - 1) as f64;
                let freq = (log_min + t * (log_max - log_min)).exp();
                let mag = unsafe { ffi::goat_eq_total_magnitude_db(&raw, sample_rate, freq) };
                [freq as f32, mag as f32]
            })
            .collect()
    }

    /// Evaluate individual C11 curves for each active EQ band (Pro-Q 3/4 per-band shaded fills).
    pub fn eq_band_curves(&self, sample_rate: f64, num_points: usize) -> Vec<BandCurveDto> {
        let raw = self.to_ffi();
        let n = num_points.max(16);
        let log_min = 20.0_f64.ln();
        let log_max = 20000.0_f64.ln();
        let freqs: Vec<f64> = (0..n)
            .map(|i| {
                let t = i as f64 / (n - 1) as f64;
                (log_min + t * (log_max - log_min)).exp()
            })
            .collect();

        let mut out = Vec::new();
        for (idx, b) in raw.eq_bands.iter().enumerate() {
            if b.enabled == 0 {
                continue;
            }
            let points = freqs
                .iter()
                .map(|&f| {
                    let mag = unsafe { ffi::goat_eq_band_magnitude_db(b, sample_rate, f) };
                    [f as f32, mag as f32]
                })
                .collect();
            out.push(BandCurveDto {
                band_index: idx,
                points,
            });
        }
        out
    }

    /// Evaluate the exact C11 Compressor static transfer curve from -60 dBFS to 0 dBFS.
    pub fn comp_curve(&self) -> Vec<[f32; 2]> {
        let raw = self.to_ffi();
        (0..=60)
            .map(|i| {
                let x = -60.0 + i as f64;
                let y = unsafe { ffi::goat_comp_transfer_db(&raw.comp, x) };
                [x as f32, y as f32]
            })
            .collect()
    }

    /// Evaluate total EQ curve, active per-band curves, compressor transfer curve, and
    /// recommended auto-preamp in a single FFI conversion pass (eliminates redundant work on drag).
    pub fn eval_all_curves(
        &self,
        sample_rate: f64,
        total_points: usize,
        band_points: usize,
    ) -> EvaluatedCurves {
        let raw = self.to_ffi();
        let log_min = 20.0_f64.ln();
        let log_max = 20000.0_f64.ln();

        let n_tot = total_points.max(16);
        let mut peak_boost = 0.0_f32;
        let eq_curve: Vec<[f32; 2]> = (0..n_tot)
            .map(|i| {
                let t = i as f64 / (n_tot - 1) as f64;
                let freq = (log_min + t * (log_max - log_min)).exp();
                let mag = unsafe { ffi::goat_eq_total_magnitude_db(&raw, sample_rate, freq) } as f32;
                if mag > peak_boost {
                    peak_boost = mag;
                }
                [freq as f32, mag]
            })
            .collect();

        let n_band = band_points.max(16);
        let band_freqs: Vec<f64> = (0..n_band)
            .map(|i| {
                let t = i as f64 / (n_band - 1) as f64;
                (log_min + t * (log_max - log_min)).exp()
            })
            .collect();
        let mut eq_band_curves = Vec::new();
        for (idx, b) in raw.eq_bands.iter().enumerate() {
            if b.enabled == 0 {
                continue;
            }
            let points = band_freqs
                .iter()
                .map(|&f| {
                    let mag = unsafe { ffi::goat_eq_band_magnitude_db(b, sample_rate, f) };
                    [f as f32, mag as f32]
                })
                .collect();
            eq_band_curves.push(BandCurveDto {
                band_index: idx,
                points,
            });
        }

        let comp_curve: Vec<[f32; 2]> = (0..=60)
            .map(|i| {
                let x = -60.0 + i as f64;
                let y = unsafe { ffi::goat_comp_transfer_db(&raw.comp, x) };
                [x as f32, y as f32]
            })
            .collect();

        let recommended_preamp_db = (-peak_boost).clamp(-18.0, 0.0);
        EvaluatedCurves {
            eq_curve,
            eq_band_curves,
            comp_curve,
            recommended_preamp_db,
        }
    }

    /// Estimate recommended negative preamp so positive EQ boosts don't drive the limiter unnecessarily.
    pub fn recommended_auto_preamp(&self, sample_rate: f64) -> f32 {
        let curve = self.eq_curve(sample_rate, 160);
        let peak_boost = curve
            .iter()
            .map(|pt| pt[1])
            .fold(0.0_f32, f32::max);
        (-peak_boost).clamp(-18.0, 0.0)
    }
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct Preset {
    pub id: String,
    pub name: String,
    pub category: PresetCategory,
    pub game: Option<String>,
    pub description: String,
    pub process_match: Vec<String>,
    #[serde(default)]
    pub builtin: bool,
    pub config: ChainConfig,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct TelemetrySnapshot {
    pub input_peak_db: [f32; 2],
    pub input_rms_db: [f32; 2],
    pub output_peak_db: [f32; 2],
    pub output_rms_db: [f32; 2],
    pub comp_gr_db: f32,
    pub limiter_gr_db: f32,
    pub limiter_hit: bool,
    pub warmth_sat_pct: f32,
    pub sample_rate: u32,
    pub frames_processed: u64,
    pub backend: String,
    pub spectrum_db: Vec<f32>,
    pub spectral_peaks: Vec<SpectralPeak>,
}

/// Safe Rust wrapper around the lock-free C11 Shared Memory IPC handle.
pub struct GoatShmBridge {
    handle: ffi::goat_ipc_handle_t,
}

// SAFETY: Access to GoatShmBridge is synchronized via Mutex at the caller level,
// and the underlying SHM protocol is explicitly lock-free atomic seqlock.
unsafe impl Send for GoatShmBridge {}

impl GoatShmBridge {
    pub fn open_default(create_if_missing: bool) -> Result<Self, String> {
        let mut h = ffi::goat_ipc_handle_t::default();
        let rc = unsafe { ffi::goat_ipc_open(&mut h, std::ptr::null(), i32::from(create_if_missing)) };
        if rc != 0 {
            return Err(format!("Impossibile aprire Shared Memory GOAT (codice {rc})"));
        }
        Ok(Self { handle: h })
    }

    pub fn write_config(&mut self, cfg: &ChainConfig) {
        let raw = cfg.to_ffi();
        unsafe { ffi::goat_ipc_write_config(&mut self.handle, &raw) };
    }

    pub fn write_target_device(&mut self, device_guid: &str) {
        if let Ok(cstr) = std::ffi::CString::new(device_guid) {
            unsafe { ffi::goat_ipc_write_target_device(&mut self.handle, cstr.as_ptr()) };
        }
    }

    pub fn read_current_config(&mut self) -> Option<ChainConfig> {
        let mut seq = 0u32;
        let mut raw = std::mem::MaybeUninit::<ffi::goat_chain_config_t>::zeroed();
        let ok = unsafe {
            ffi::goat_ipc_read_config_if_changed(&mut self.handle, &mut seq, raw.as_mut_ptr())
        };
        if ok != 0 {
            Some(ChainConfig::from_ffi(&unsafe { raw.assume_init() }))
        } else {
            None
        }
    }

    pub fn read_telemetry_with_fft(&mut self, spectrum_bins: usize) -> TelemetrySnapshot {
        let mut tel = ffi::goat_telemetry_t::default();
        let mut bkind = 0u32;
        let ok = unsafe { ffi::goat_ipc_read_telemetry(&mut self.handle, &mut tel, &mut bkind) };

        let backend = match bkind {
            ffi::GOAT_BACKEND_WINDOWS_APO => "windows_apo",
            ffi::GOAT_BACKEND_LINUX_PIPEWIRE => "linux_pipewire",
            ffi::GOAT_BACKEND_WAV_OFFLINE => "preview_simulator",
            _ => "standby",
        }
        .to_string();

        if ok == 0 {
            return TelemetrySnapshot {
                input_peak_db: [-120.0, -120.0],
                input_rms_db: [-120.0, -120.0],
                output_peak_db: [-120.0, -120.0],
                output_rms_db: [-120.0, -120.0],
                comp_gr_db: 0.0,
                limiter_gr_db: 0.0,
                limiter_hit: false,
                warmth_sat_pct: 0.0,
                sample_rate: 48000,
                frames_processed: 0,
                backend,
                spectrum_db: vec![-96.0; spectrum_bins],
                spectral_peaks: Vec::new(),
            };
        }

        let (spectrum_db, spectral_peaks) = if spectrum_bins == 0 {
            (Vec::new(), Vec::new())
        } else {
            let mut scope = [0.0f32; 1024 * 2];
            let got = unsafe {
                ffi::goat_ipc_read_scope_latest(&mut self.handle, scope.as_mut_ptr(), 1024)
            };
            let sr = if tel.sample_rate >= 8000 {
                tel.sample_rate as f32
            } else {
                48000.0
            };
            compute_log_spectrum_and_peaks(&scope[..got * 2], sr, spectrum_bins)
        };

        TelemetrySnapshot {
            input_peak_db: tel.input_peak_db,
            input_rms_db: tel.input_rms_db,
            output_peak_db: tel.output_peak_db,
            output_rms_db: tel.output_rms_db,
            comp_gr_db: tel.comp_gr_db,
            limiter_gr_db: tel.limiter_gr_db,
            limiter_hit: tel.limiter_hit != 0,
            warmth_sat_pct: tel.warmth_sat_pct,
            sample_rate: tel.sample_rate,
            frames_processed: tel.frames_processed,
            backend,
            spectrum_db,
            spectral_peaks,
        }
    }

    /// Reads the latest interleaved stereo frames + sample rate from the lock-free scope ring.
    pub fn read_scope_for_ai(&mut self, out_interleaved: &mut [f32]) -> (usize, f32) {
        let mut tel = ffi::goat_telemetry_t::default();
        let mut bkind = 0u32;
        let _ = unsafe { ffi::goat_ipc_read_telemetry(&mut self.handle, &mut tel, &mut bkind) };
        let sr = if tel.sample_rate >= 8000 {
            tel.sample_rate as f32
        } else {
            48000.0
        };
        let max_frames = out_interleaved.len() / 2;
        let got = unsafe {
            ffi::goat_ipc_read_scope_latest(&mut self.handle, out_interleaved.as_mut_ptr(), max_frames)
        };
        (got, sr)
    }
}

impl Drop for GoatShmBridge {
    fn drop(&mut self) {
        unsafe { ffi::goat_ipc_close(&mut self.handle) };
    }
}

/// Built-in live DSP preview simulator using the real C11 DSP engine so you can visually
/// test EQ, Compressor GR, Limiter GR, and FFT spectrum even before registering the system APO!
pub struct PreviewSimulator {
    running: Arc<AtomicBool>,
    signal_mode: Arc<AtomicU32>, // 0 = Music rich spectrum, 1 = R6 Siege (explosions + footsteps)
}

impl Default for PreviewSimulator {
    fn default() -> Self {
        Self::new()
    }
}

impl PreviewSimulator {
    pub fn new() -> Self {
        Self {
            running: Arc::new(AtomicBool::new(false)),
            signal_mode: Arc::new(AtomicU32::new(1)),
        }
    }

    pub fn is_running(&self) -> bool {
        self.running.load(Ordering::Relaxed)
    }

    pub fn start(&self, mode: u32) {
        self.signal_mode.store(mode, Ordering::Relaxed);
        if self.running.swap(true, Ordering::SeqCst) {
            return;
        }
        let running = self.running.clone();
        let signal_mode = self.signal_mode.clone();

        thread::spawn(move || {
            let mut shm = match GoatShmBridge::open_default(true) {
                Ok(s) => s,
                Err(_) => {
                    running.store(false, Ordering::SeqCst);
                    return;
                }
            };

            let state_size = unsafe { ffi::goat_chain_state_sizeof() };
            let mut state_mem = vec![0u64; state_size.div_ceil(8)];
            let st_ptr = state_mem.as_mut_ptr() as *mut c_void;
            let sr = 48000.0;
            unsafe { ffi::goat_chain_init(st_ptr, sr) };

            let mut last_seq = 0u32;
            let mut sample_idx: u64 = 0;
            let mut rng: u32 = 0x5EED_60A7;
            let mut pink_b0 = 0.0f32;
            let mut pink_b1 = 0.0f32;
            let mut pink_b2 = 0.0f32;
            let mut buf = [0.0f32; 512 * 2];

            while running.load(Ordering::Relaxed) {
                let mut new_cfg = std::mem::MaybeUninit::<ffi::goat_chain_config_t>::zeroed();
                let changed = unsafe {
                    ffi::goat_ipc_read_config_if_changed(
                        &mut shm.handle,
                        &mut last_seq,
                        new_cfg.as_mut_ptr(),
                    )
                };
                if changed != 0 {
                    let c = unsafe { new_cfg.assume_init() };
                    unsafe { ffi::goat_chain_set_config(st_ptr, &c) };
                }

                let smode = signal_mode.load(Ordering::Relaxed);
                for i in 0..512 {
                    let t = sample_idx as f32 / sr as f32;
                    // Fast xorshift32 white noise
                    rng ^= rng << 13;
                    rng ^= rng >> 17;
                    rng ^= rng << 5;
                    let white = ((rng as f32) / (u32::MAX as f32)) * 2.0 - 1.0;
                    pink_b0 = 0.997 * pink_b0 + white * 0.029;
                    pink_b1 = 0.985 * pink_b1 + white * 0.032;
                    pink_b2 = 0.950 * pink_b2 + white * 0.048;
                    let pink = (pink_b0 + pink_b1 + pink_b2 + white * 0.025) * 1.3;

                    let (l, r) = if smode == 1 {
                        // Rainbow Six Siege test scene: periodic low explosion + directional 3.4kHz footsteps
                        let cycle = t % 2.4;
                        let explosion = if cycle < 0.35 {
                            let env = (-cycle * 9.0).exp();
                            env * (0.95 * (2.0 * PI * 62.0 * t).sin() + 0.35 * pink)
                        } else {
                            0.04 * pink
                        };
                        let step_phase = t % 0.42;
                        let footstep = if step_phase < 0.045 {
                            let env = (-step_phase * 55.0).exp();
                            env * 0.14
                                * ((2.0 * PI * 3200.0 * t).sin()
                                    + 0.6 * (2.0 * PI * 1900.0 * t).sin()
                                    + 0.3 * white)
                        } else {
                            0.0
                        };
                        (explosion + footstep * 1.0, explosion + footstep * 0.45)
                    } else {
                        // Rich music harmonic + pink noise test signal
                        let beat = 0.5 + 0.5 * (2.0 * PI * 2.0 * t).sin().max(0.0);
                        let bass = 0.32 * beat * (2.0 * PI * 72.0 * t).sin();
                        let mid = 0.14 * (2.0 * PI * 440.0 * t).sin()
                            + 0.09 * (2.0 * PI * 1320.0 * t).sin();
                        let air = 0.06 * (2.0 * PI * 6800.0 * t).sin();
                        (
                            bass + mid + air + pink * 0.18,
                            bass + mid * 0.92 + air * 1.08 + pink * 0.18,
                        )
                    };

                    buf[2 * i] = l;
                    buf[2 * i + 1] = r;
                    sample_idx += 1;
                }

                unsafe {
                    ffi::goat_chain_process_interleaved_f32(st_ptr, buf.as_mut_ptr(), 512);
                    let mut tel = ffi::goat_telemetry_t::default();
                    ffi::goat_chain_get_telemetry(st_ptr, &mut tel);
                    ffi::goat_ipc_push_scope_interleaved(&mut shm.handle, buf.as_ptr(), 512);
                    ffi::goat_ipc_write_telemetry(&mut shm.handle, &tel, ffi::GOAT_BACKEND_WAV_OFFLINE);
                }

                thread::sleep(Duration::from_millis(10));
            }
        });
    }

    pub fn stop(&self) {
        self.running.store(false, Ordering::SeqCst);
    }
}

/// Pure-Rust Radix-2 Cooley-Tukey FFT -> log-spaced dBFS spectrum bins + top resonance peaks (Pro-Q Peak Finder)
fn compute_log_spectrum_and_peaks(
    interleaved_stereo: &[f32],
    sample_rate: f32,
    out_bins: usize,
) -> (Vec<f32>, Vec<SpectralPeak>) {
    const N: usize = 1024;
    if interleaved_stereo.len() < N * 2 || out_bins == 0 {
        return (vec![-96.0; out_bins], Vec::new());
    }

    let mut re = [0.0f32; N];
    let mut im = [0.0f32; N];

    // Hann window on mono sum
    for i in 0..N {
        let w = 0.5 * (1.0 - (2.0 * PI * i as f32 / (N - 1) as f32).cos());
        let mono = 0.5 * (interleaved_stereo[2 * i] + interleaved_stereo[2 * i + 1]);
        re[i] = mono * w;
    }

    // Bit-reversal permutation
    let mut j = 0usize;
    for i in 1..N {
        let mut bit = N >> 1;
        while (j & bit) != 0 {
            j ^= bit;
            bit >>= 1;
        }
        j ^= bit;
        if i < j {
            re.swap(i, j);
            im.swap(i, j);
        }
    }

    // Butterfly stages
    let mut len = 2usize;
    while len <= N {
        let half = len >> 1;
        let ang = -2.0 * PI / len as f32;
        let wlen_re = ang.cos();
        let wlen_im = ang.sin();
        let mut i = 0;
        while i < N {
            let mut w_re = 1.0f32;
            let mut w_im = 0.0f32;
            for k in 0..half {
                let u_re = re[i + k];
                let u_im = im[i + k];
                let v_re = re[i + k + half] * w_re - im[i + k + half] * w_im;
                let v_im = re[i + k + half] * w_im + im[i + k + half] * w_re;
                re[i + k] = u_re + v_re;
                im[i + k] = u_im + v_im;
                re[i + k + half] = u_re - v_re;
                im[i + k + half] = u_im - v_im;
                let nw_re = w_re * wlen_re - w_im * wlen_im;
                w_im = w_re * wlen_im + w_im * wlen_re;
                w_re = nw_re;
            }
            i += len;
        }
        len <<= 1;
    }

    let half_n = N / 2;
    let scale = 2.0 / (N as f32 * 0.5); // compensate Hann window coherent gain
    let mut mag_db = [0.0f32; N / 2];
    for k in 0..half_n {
        let m = (re[k] * re[k] + im[k] * im[k]).sqrt() * scale;
        mag_db[k] = if m > 1e-6 {
            (20.0 * m.log10()).clamp(-96.0, 6.0)
        } else {
            -96.0
        };
    }

    let log_min = 20.0_f32.ln();
    let log_max = (sample_rate * 0.45).min(20000.0).ln();
    let bin_hz = sample_rate / N as f32;

    let spectrum: Vec<f32> = (0..out_bins)
        .map(|i| {
            let t0 = i as f32 / out_bins as f32;
            let t1 = (i + 1) as f32 / out_bins as f32;
            let f0 = (log_min + t0 * (log_max - log_min)).exp();
            let f1 = (log_min + t1 * (log_max - log_min)).exp();
            let b0 = ((f0 / bin_hz).floor() as usize).clamp(1, half_n - 1);
            let b1 = ((f1 / bin_hz).ceil() as usize).clamp(b0, half_n - 1);
            let mut peak = -96.0f32;
            for v in &mag_db[b0..=b1] {
                if *v > peak {
                    peak = *v;
                }
            }
            peak
        })
        .collect();

    // Detect prominent local spectral peaks (Pro-Q Spectrum Grab / Peak Finder)
    let mut candidates: Vec<SpectralPeak> = Vec::new();
    for k in 2..(half_n - 2) {
        let v = mag_db[k];
        if v < -58.0 {
            continue;
        }
        let local_max = v > mag_db[k - 1]
            && v >= mag_db[k + 1]
            && v > mag_db[k - 2] + 1.5
            && v > mag_db[k + 2] + 1.5;
        if local_max {
            // Parabolic interpolation for accurate peak frequency
            let a = mag_db[k - 1];
            let b = v;
            let c = mag_db[k + 1];
            let denom = a - 2.0 * b + c;
            let delta = if denom.abs() > 1e-6 {
                (0.5 * (a - c) / denom).clamp(-0.5, 0.5)
            } else {
                0.0
            };
            let freq = (k as f32 + delta) * bin_hz;
            if (25.0..=18500.0).contains(&freq) {
                candidates.push(SpectralPeak {
                    freq_hz: freq,
                    db: v,
                });
            }
        }
    }
    candidates.sort_by(|a, b| b.db.partial_cmp(&a.db).unwrap_or(std::cmp::Ordering::Equal));
    let mut peaks: Vec<SpectralPeak> = Vec::new();
    for cand in candidates {
        // Keep peaks separated by at least ~0.35 octaves so labels don't overlap
        let too_close = peaks.iter().any(|p| {
            let ratio = (cand.freq_hz / p.freq_hz).max(p.freq_hz / cand.freq_hz);
            ratio < 1.32
        });
        if !too_close {
            peaks.push(cand);
            if peaks.len() >= 5 {
                break;
            }
        }
    }

    (spectrum, peaks)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn autoeq_parser_extracts_preamp_and_bands() {
        let sample = "\
Preamp: -5.4 dB
Filter 1: ON LSC Fc 105 Hz Gain 4.5 dB Q 0.71
Filter 2: ON PK Fc 2400 Hz Gain 3.2 dB Q 1.80
Filter 3: OFF PK Fc 500 Hz Gain -2.0 dB Q 1.00
";
        let p = presets::parse_autoeq_txt("HD600", sample).unwrap();
        assert!((p.config.preamp_db - (-5.4)).abs() < 0.01);
        assert!(p.config.eq_bands[0].enabled);
        assert_eq!(p.config.eq_bands[0].filter_type, EqFilterType::LowShelf);
        assert!(p.config.eq_bands[1].enabled);
        assert!(!p.config.eq_bands[2].enabled);
    }

    #[test]
    fn c11_curve_matches_r6_footsteps() {
        let list = presets::builtin_presets();
        let r6 = list.iter().find(|p| p.id == "gaming_r6_footsteps").unwrap();
        let curve = r6.config.eq_curve(48000.0, 128);
        assert_eq!(curve.len(), 128);
        let at_3k = curve
            .iter()
            .min_by(|a, b| (a[0] - 3400.0).abs().partial_cmp(&(b[0] - 3400.0).abs()).unwrap())
            .unwrap();
        assert!(at_3k[1] > 4.0, "expected footstep boost at ~3.4kHz, got {}", at_3k[1]);
    }

    #[test]
    fn txt_export_and_import_roundtrip() {
        let list = presets::builtin_presets();
        let r6 = list.iter().find(|p| p.id == "gaming_r6_footsteps").unwrap();
        let exported = presets::export_eq_to_txt(&r6.name, &r6.config);
        assert!(exported.contains("Preamp: 1.5 dB"));
        assert!(exported.contains("Filter 1: ON HPQ Fc 20.0 Hz Q 0.71"));
        assert!(exported.contains("Filter 5: ON PK Fc 3400.0 Hz Gain 4.8 dB Q 1.60"));

        let (reimported, count) =
            presets::parse_eq_txt_into_config(&ChainConfig::default_music(), &exported).unwrap();
        assert_eq!(count, 7);
        assert!((reimported.preamp_db - 1.5).abs() < 0.05);
        assert_eq!(reimported.eq_bands[0].filter_type, EqFilterType::HighPass);
        assert_eq!(reimported.eq_bands[1].filter_type, EqFilterType::LowShelf);
        assert!((reimported.eq_bands[4].freq_hz - 3400.0).abs() < 0.5);
        assert!((reimported.eq_bands[4].gain_db - 4.8).abs() < 0.05);
        assert!((reimported.eq_bands[4].q - 1.60).abs() < 0.02);

        // Also test Equalizer APO format with comment lines and fractional Hz
        let apo_sample = "\
Preamp: 0.0 dB
# default
# Nodes
Filter 1: ON PK Fc 145.2 Hz Gain 6.1 dB Q 1.71
Filter 2: ON PK Fc 3595.4 Hz Gain 1.4 dB Q 6.00
";
        let (parsed, n) =
            presets::parse_eq_txt_into_config(&ChainConfig::default_music(), apo_sample).unwrap();
        assert_eq!(n, 2);
        assert!((parsed.eq_bands[0].freq_hz - 145.2).abs() < 0.05);
        assert!((parsed.eq_bands[0].gain_db - 6.1).abs() < 0.05);
        assert!((parsed.eq_bands[1].q - 6.0).abs() < 0.05);
    }
}
