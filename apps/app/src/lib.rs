mod embedded;
mod platform;
mod updater;

use goat_bridge::neural::{AiAssistantSnapshot, NeuralAudioAssistant};
use goat_bridge::presets::{
    builtin_presets, delete_user_preset, export_eq_to_txt, load_user_presets,
    parse_eq_txt_as_preset, parse_eq_txt_into_config, save_user_preset,
};
use goat_bridge::watcher::ProcessWatcher;
use goat_bridge::{
    BandCurveDto, ChainConfig, GoatShmBridge, Preset, PresetCategory, PreviewSimulator,
    ProfileMode, TelemetrySnapshot,
};
use serde::{Deserialize, Serialize};
use std::collections::{HashMap, HashSet};
use std::env;
use std::fs;
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::{Duration, Instant};
use tauri::image::Image;
use tauri::menu::{Menu, MenuItem, PredefinedMenuItem};
use tauri::tray::{MouseButton, MouseButtonState, TrayIconBuilder, TrayIconEvent};
use tauri::{Emitter, Manager, State, WindowEvent};
use updater::UpdateInfo;

fn default_true() -> bool {
    true
}
fn default_language() -> String {
    "auto".to_string()
}
fn default_gaming_fallback() -> String {
    "gaming_r6_footsteps".to_string()
}
fn default_update_repo() -> String {
    env::var("GOAT_UPDATE_REPO")
        .unwrap_or_else(|_| "tonythewizard/Goat-Equalizer-music-and-gaming".to_string())
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct AppSettings {
    pub theme: String,
    #[serde(default = "default_language")]
    pub language: String,
    #[serde(default = "default_true")]
    pub auto_switch_games: bool,
    #[serde(default = "default_true")]
    pub minimize_to_tray: bool,
    #[serde(default)]
    pub autostart: bool,
    #[serde(default = "default_true")]
    pub auto_check_updates: bool,
    #[serde(default = "default_update_repo")]
    pub update_repo: String,
    #[serde(default)]
    pub selected_device_guid: String,
    pub active_preset_id: String,
    pub music_fallback_preset_id: String,
    #[serde(default = "default_gaming_fallback")]
    pub gaming_fallback_preset_id: String,
    #[serde(default)]
    pub ai_assist_enabled: bool,
    #[serde(default)]
    pub ai_auto_scene: bool,
    pub config: ChainConfig,
}

impl Default for AppSettings {
    fn default() -> Self {
        let builtins = builtin_presets();
        let warm = builtins
            .into_iter()
            .find(|p| p.id == "music_warm_hifi")
            .map(|p| p.config)
            .unwrap_or_else(ChainConfig::default_music);
        Self {
            theme: "graphite".to_string(),
            language: "auto".to_string(),
            auto_switch_games: true,
            minimize_to_tray: true,
            autostart: false,
            auto_check_updates: true,
            update_repo: default_update_repo(),
            selected_device_guid: String::new(),
            active_preset_id: "music_warm_hifi".to_string(),
            music_fallback_preset_id: "music_warm_hifi".to_string(),
            gaming_fallback_preset_id: default_gaming_fallback(),
            ai_assist_enabled: false,
            ai_auto_scene: false,
            config: warm,
        }
    }
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct AudioDeviceDto {
    pub guid: String,
    pub name: String,
    pub is_default: bool,
    pub apo_installed: bool,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub is_active: Option<bool>,
}

#[derive(Debug, Clone, Serialize)]
pub struct BootstrapPayload {
    pub settings: AppSettings,
    pub resolved_language: String,
    pub system_language: String,
    pub app_version: String,
    pub latest_update: Option<UpdateInfo>,
    pub presets: Vec<Preset>,
    pub eq_curve: Vec<[f32; 2]>,
    pub eq_band_curves: Vec<BandCurveDto>,
    pub comp_curve: Vec<[f32; 2]>,
    pub auto_switched_process: Option<String>,
    pub preview_running: bool,
    pub platform: String,
}

struct InnerState {
    data_dir: PathBuf,
    settings: AppSettings,
    shm: Option<GoatShmBridge>,
    auto_switched_process: Option<String>,
    latest_update: Option<UpdateInfo>,
    cached_devices: Vec<AudioDeviceDto>,
    last_device_scan: Option<Instant>,
    neural_ai: NeuralAudioAssistant,
    ai_last_auto_switch: Option<Instant>,
}

struct SharedAppState {
    inner: Arc<Mutex<InnerState>>,
    preview: PreviewSimulator,
}

fn resolve_data_dir() -> PathBuf {
    if let Some(dir) = env::var_os("GOAT_EQ_DATA_DIR") {
        let p = PathBuf::from(dir);
        let _ = fs::create_dir_all(&p);
        return p;
    }
    let base = env::var_os("APPDATA")
        .or_else(|| env::var_os("XDG_CONFIG_HOME"))
        .map(PathBuf::from)
        .or_else(|| env::var_os("HOME").map(|h| PathBuf::from(h).join(".config")))
        .unwrap_or_else(|| env::current_dir().unwrap_or_else(|_| PathBuf::from(".")));
    let dir = base.join("GoatEqualizer");
    let _ = fs::create_dir_all(&dir);
    dir
}

fn load_settings(data_dir: &Path) -> AppSettings {
    let path = data_dir.join("settings.json");
    let mut s = if let Ok(raw) = fs::read_to_string(path) {
        serde_json::from_str::<AppSettings>(&raw).unwrap_or_default()
    } else {
        AppSettings::default()
    };
    s.autostart = platform::is_autostart_enabled();
    // Never launch stuck in Band Solo audition mode
    s.config.solo_band = -1;
    s
}

fn persist_settings(data_dir: &Path, settings: &AppSettings) {
    let path = data_dir.join("settings.json");
    if let Ok(json) = serde_json::to_string_pretty(settings) {
        let _ = fs::write(path, json);
    }
}

/// Merge built-in presets with user presets (allowing user saves to override built-in presets cleanly by ID).
fn all_presets(data_dir: &Path) -> Vec<Preset> {
    let builtins = builtin_presets();
    let users = load_user_presets(&data_dir.join("presets"));
    let mut user_map: HashMap<String, Preset> = users
        .into_iter()
        .map(|p| (p.id.clone(), p))
        .collect();

    let mut out = Vec::new();
    for b in builtins {
        if let Some(mut custom_override) = user_map.remove(&b.id) {
            custom_override.builtin = true;
            out.push(custom_override);
        } else {
            out.push(b);
        }
    }
    let mut extras: Vec<Preset> = user_map.into_values().collect();
    extras.sort_by(|a, b| a.name.cmp(&b.name));
    out.extend(extras);
    out
}

fn push_config_to_shm(st: &mut InnerState, persist: bool) {
    if st.shm.is_none() {
        st.shm = GoatShmBridge::open_default(true).ok();
    }
    if let Some(shm) = st.shm.as_mut() {
        #[cfg(target_os = "windows")]
        shm.write_target_device(&st.settings.selected_device_guid);
        shm.write_config(&st.settings.config);
    }
    if persist {
        persist_settings(&st.data_dir, &st.settings);
    }
}

/// Apply a preset while ALWAYS preserving global Power ON/OFF (`bypass`) and EQ ON/OFF (`eq_enabled`)
/// so turning off the EQ/Power stays linked across Music and Gaming tabs.
fn apply_preset_linked(g: &mut InnerState, preset: &Preset) {
    let keep_bypass = g.settings.config.bypass;
    let keep_eq_enabled = g.settings.config.eq_enabled;

    g.settings.active_preset_id = preset.id.clone();
    match preset.category {
        PresetCategory::Music => g.settings.music_fallback_preset_id = preset.id.clone(),
        PresetCategory::Gaming => g.settings.gaming_fallback_preset_id = preset.id.clone(),
    }

    g.settings.config = preset.config.clone();
    g.settings.config.bypass = keep_bypass;
    g.settings.config.eq_enabled = keep_eq_enabled;
    g.settings.config.solo_band = -1;
    push_config_to_shm(g, true);
}

fn build_bootstrap(g: &InnerState, preview_running: bool) -> BootstrapPayload {
    let presets = all_presets(&g.data_dir);
    let curves = g.settings.config.eval_all_curves(48000.0, 180, 140);
    let sys_lang = platform::detect_system_language().to_string();
    let resolved = platform::resolve_language(&g.settings.language).to_string();
    BootstrapPayload {
        settings: g.settings.clone(),
        resolved_language: resolved,
        system_language: sys_lang,
        app_version: updater::CURRENT_VERSION.to_string(),
        latest_update: g.latest_update.clone(),
        presets,
        eq_curve: curves.eq_curve,
        eq_band_curves: curves.eq_band_curves,
        comp_curve: curves.comp_curve,
        auto_switched_process: g.auto_switched_process.clone(),
        preview_running,
        platform: std::env::consts::OS.to_string(),
    }
}

#[cfg(target_os = "windows")]
fn find_apo_ctl_path(data_dir: &Path) -> Option<PathBuf> {
    if let Some(embedded_ctl) = embedded::ensure_windows_runtime(data_dir) {
        return Some(embedded_ctl);
    }

    let mut candidates = Vec::new();
    if let Ok(exe) = env::current_exe()
        && let Some(dir) = exe.parent()
    {
        candidates.push(dir.join("goat-apo-ctl.exe"));
        if let Some(root) = dir.parent().and_then(|p| p.parent()) {
            candidates.push(root.join("build").join("goat-apo-ctl.exe"));
        }
    }
    if let Ok(cwd) = env::current_dir() {
        candidates.push(cwd.join("build").join("goat-apo-ctl.exe"));
        candidates.push(cwd.join("goat-apo-ctl.exe"));
    }
    candidates.into_iter().find(|p| p.is_file())
}

fn query_audio_devices(data_dir: &Path) -> Result<Vec<AudioDeviceDto>, String> {
    #[cfg(target_os = "windows")]
    {
        let Some(ctl) = find_apo_ctl_path(data_dir) else {
            return Ok(Vec::new());
        };
        let out = platform::hidden_command(ctl)
            .args(["list", "--json"])
            .output()
            .map_err(|e| format!("Failed launching goat-apo-ctl: {e}"))?;
        if !out.status.success() {
            return Err("goat-apo-ctl returned an error".into());
        }
        let parsed: Vec<AudioDeviceDto> = serde_json::from_slice(&out.stdout)
            .map_err(|e| format!("Device JSON parse error: {e}"))?;
        Ok(parsed)
    }
    #[cfg(target_os = "linux")]
    {
        let _ = data_dir;
        Ok(goat_bridge::pipewire::output_devices()?
            .into_iter()
            .map(|device| AudioDeviceDto {
                guid: device.guid,
                name: device.name,
                is_default: device.active,
                apo_installed: true,
                is_active: Some(device.active),
            })
            .collect())
    }
    #[cfg(not(any(target_os = "linux", target_os = "windows")))]
    {
        let _ = data_dir;
        Ok(Vec::new())
    }
}

/// Automatically ensures Windows APO is installed & up-to-date on all active playback devices.
/// Uses Win32 `ShellExecuteExW` (`runas` + `SW_HIDE`) — zero PowerShell, zero console window flash.
fn run_auto_ensure_apo_all(data_dir: &Path) -> Result<(), String> {
    #[cfg(target_os = "windows")]
    {
        let Some(ctl) = find_apo_ctl_path(data_dir) else {
            return Ok(());
        };
        platform::run_elevated_hidden(&ctl, "ensure-all")
    }
    #[cfg(not(target_os = "windows"))]
    {
        let _ = data_dir;
        Ok(())
    }
}

#[tauri::command]
fn get_bootstrap(state: State<'_, SharedAppState>) -> Result<BootstrapPayload, String> {
    let guard = state.inner.lock().map_err(|_| "Lock error")?;
    Ok(build_bootstrap(&guard, state.preview.is_running()))
}

#[derive(Serialize)]
struct UpdateResponse {
    eq_curve: Vec<[f32; 2]>,
    eq_band_curves: Vec<BandCurveDto>,
    comp_curve: Vec<[f32; 2]>,
    recommended_preamp_db: f32,
}

#[tauri::command]
fn update_config(
    mut config: ChainConfig,
    persist: Option<bool>,
    state: State<'_, SharedAppState>,
) -> Result<UpdateResponse, String> {
    if config.bypass {
        config.solo_band = -1;
    }
    let mut guard = state.inner.lock().map_err(|_| "Lock error")?;
    guard.settings.config = config;
    push_config_to_shm(&mut guard, persist.unwrap_or(true));
    let curves = guard.settings.config.eval_all_curves(48000.0, 180, 140);
    Ok(UpdateResponse {
        eq_curve: curves.eq_curve,
        eq_band_curves: curves.eq_band_curves,
        comp_curve: curves.comp_curve,
        recommended_preamp_db: curves.recommended_preamp_db,
    })
}

#[tauri::command]
fn apply_preset(
    preset_id: String,
    state: State<'_, SharedAppState>,
) -> Result<BootstrapPayload, String> {
    let mut guard = state.inner.lock().map_err(|_| "Lock error")?;
    let presets = all_presets(&guard.data_dir);
    let preset = presets
        .iter()
        .find(|p| p.id == preset_id)
        .ok_or_else(|| format!("Preset not found: {preset_id}"))?
        .clone();

    guard.auto_switched_process = None;
    apply_preset_linked(&mut guard, &preset);

    Ok(build_bootstrap(&guard, state.preview.is_running()))
}

/// Quick-save current DSP settings directly onto the active preset (works for both custom and built-in presets!).
#[tauri::command]
fn save_active_preset(state: State<'_, SharedAppState>) -> Result<BootstrapPayload, String> {
    let mut guard = state.inner.lock().map_err(|_| "Lock error")?;
    let presets = all_presets(&guard.data_dir);
    let active_id = guard.settings.active_preset_id.clone();

    let mut clean_cfg = guard.settings.config.clone();
    clean_cfg.solo_band = -1;

    let mut updated = presets
        .into_iter()
        .find(|p| p.id == active_id)
        .unwrap_or_else(|| {
            guard.settings.active_preset_id = "user_custom".to_string();
            Preset {
                id: "user_custom".to_string(),
                name: "Custom".to_string(),
                category: match clean_cfg.profile_mode {
                    ProfileMode::Gaming => PresetCategory::Gaming,
                    ProfileMode::Music => PresetCategory::Music,
                },
                game: None,
                description: "Custom preset".to_string(),
                process_match: Vec::new(),
                builtin: false,
                config: clean_cfg.clone(),
            }
        });

    updated.config = clean_cfg;
    save_user_preset(&guard.data_dir.join("presets"), &updated)?;
    persist_settings(&guard.data_dir, &guard.settings);

    Ok(build_bootstrap(&guard, state.preview.is_running()))
}

/// Reset active preset to factory default (for built-in presets, deletes any saved override
/// and restores built-in curve) or reloads the last saved custom preset, preserving linked Power/EQ state.
#[tauri::command]
fn reset_active_preset(state: State<'_, SharedAppState>) -> Result<BootstrapPayload, String> {
    let mut guard = state.inner.lock().map_err(|_| "Lock error")?;
    let active_id = guard.settings.active_preset_id.clone();

    let builtins = builtin_presets();
    if let Some(factory) = builtins.into_iter().find(|p| p.id == active_id) {
        let _ = delete_user_preset(&guard.data_dir.join("presets"), &active_id);
        apply_preset_linked(&mut guard, &factory);
    } else {
        let presets = all_presets(&guard.data_dir);
        if let Some(saved) = presets.into_iter().find(|p| p.id == active_id) {
            apply_preset_linked(&mut guard, &saved);
        } else {
            let keep_bypass = guard.settings.config.bypass;
            let keep_eq = guard.settings.config.eq_enabled;
            let mut flat = ChainConfig::default_music();
            flat.profile_mode = guard.settings.config.profile_mode;
            flat.bypass = keep_bypass;
            flat.eq_enabled = keep_eq;
            flat.solo_band = -1;
            guard.settings.config = flat;
            push_config_to_shm(&mut guard, true);
        }
    }

    Ok(build_bootstrap(&guard, state.preview.is_running()))
}

#[tauri::command]
fn save_custom_preset(
    name: String,
    category: PresetCategory,
    game: Option<String>,
    description: String,
    process_match: Vec<String>,
    state: State<'_, SharedAppState>,
) -> Result<BootstrapPayload, String> {
    let mut guard = state.inner.lock().map_err(|_| "Lock error")?;
    let slug: String = name
        .to_lowercase()
        .chars()
        .map(|c| if c.is_ascii_alphanumeric() { c } else { '_' })
        .collect();
    if slug.trim_matches('_').is_empty() {
        return Err("Invalid preset name".into());
    }
    let id = format!("user_{slug}");
    let mut cfg = guard.settings.config.clone();
    cfg.solo_band = -1;
    cfg.profile_mode = match category {
        PresetCategory::Gaming => ProfileMode::Gaming,
        PresetCategory::Music => ProfileMode::Music,
    };
    let preset = Preset {
        id: id.clone(),
        name,
        category,
        game,
        description,
        process_match,
        builtin: false,
        config: cfg.clone(),
    };
    save_user_preset(&guard.data_dir.join("presets"), &preset)?;
    guard.settings.config = cfg;
    guard.settings.active_preset_id = id.clone();
    match category {
        PresetCategory::Music => guard.settings.music_fallback_preset_id = id,
        PresetCategory::Gaming => guard.settings.gaming_fallback_preset_id = id,
    }
    push_config_to_shm(&mut guard, true);
    Ok(build_bootstrap(&guard, state.preview.is_running()))
}

#[tauri::command]
fn remove_custom_preset(
    preset_id: String,
    state: State<'_, SharedAppState>,
) -> Result<BootstrapPayload, String> {
    let mut guard = state.inner.lock().map_err(|_| "Lock error")?;
    delete_user_preset(&guard.data_dir.join("presets"), &preset_id)?;

    if guard.settings.music_fallback_preset_id == preset_id {
        guard.settings.music_fallback_preset_id = "music_warm_hifi".to_string();
    }
    if guard.settings.gaming_fallback_preset_id == preset_id {
        guard.settings.gaming_fallback_preset_id = default_gaming_fallback();
    }
    if guard.settings.active_preset_id == preset_id {
        let presets = all_presets(&guard.data_dir);
        let fallback_id = match guard.settings.config.profile_mode {
            ProfileMode::Gaming => guard.settings.gaming_fallback_preset_id.clone(),
            ProfileMode::Music => guard.settings.music_fallback_preset_id.clone(),
        };
        if let Some(fb) = presets
            .iter()
            .find(|p| p.id == fallback_id)
            .or_else(|| presets.first())
            .cloned()
        {
            apply_preset_linked(&mut guard, &fb);
        }
    } else {
        persist_settings(&guard.data_dir, &guard.settings);
    }

    Ok(build_bootstrap(&guard, state.preview.is_running()))
}

#[tauri::command]
fn import_autoeq(
    name: String,
    text: String,
    category: Option<PresetCategory>,
    state: State<'_, SharedAppState>,
) -> Result<BootstrapPayload, String> {
    let mut guard = state.inner.lock().map_err(|_| "Lock error")?;
    let preset = parse_eq_txt_as_preset(&name, category.unwrap_or(PresetCategory::Music), &text)?;
    save_user_preset(&guard.data_dir.join("presets"), &preset)?;
    apply_preset_linked(&mut guard, &preset);

    Ok(build_bootstrap(&guard, state.preview.is_running()))
}

#[tauri::command]
fn import_txt_into_preset(
    preset_id: String,
    text: String,
    state: State<'_, SharedAppState>,
) -> Result<BootstrapPayload, String> {
    let mut guard = state.inner.lock().map_err(|_| "Lock error")?;
    let presets = all_presets(&guard.data_dir);
    let mut target = presets
        .into_iter()
        .find(|p| p.id == preset_id)
        .ok_or_else(|| format!("Preset not found: {preset_id}"))?;

    let base_cfg = if guard.settings.active_preset_id == preset_id {
        guard.settings.config.clone()
    } else {
        target.config.clone()
    };
    let (new_cfg, _bands) = parse_eq_txt_into_config(&base_cfg, &text)?;
    target.config = new_cfg;
    save_user_preset(&guard.data_dir.join("presets"), &target)?;

    guard.auto_switched_process = None;
    apply_preset_linked(&mut guard, &target);

    Ok(build_bootstrap(&guard, state.preview.is_running()))
}

#[tauri::command]
async fn export_preset_txt(
    preset_id: String,
    state: State<'_, SharedAppState>,
) -> Result<Option<String>, String> {
    let (preset_name, content) = {
        let guard = state.inner.lock().map_err(|_| "Lock error")?;
        let presets = all_presets(&guard.data_dir);
        let preset = presets
            .into_iter()
            .find(|p| p.id == preset_id)
            .ok_or_else(|| format!("Preset not found: {preset_id}"))?;
        let cfg = if guard.settings.active_preset_id == preset_id {
            &guard.settings.config
        } else {
            &preset.config
        };
        let txt = export_eq_to_txt(&preset.name, cfg);
        (preset.name, txt)
    };

    tauri::async_runtime::spawn_blocking(move || platform::save_txt_with_dialog(&preset_name, &content))
        .await
        .map_err(|e| format!("Export task error: {e}"))?
}

#[tauri::command]
fn rename_preset(
    preset_id: String,
    new_name: String,
    state: State<'_, SharedAppState>,
) -> Result<BootstrapPayload, String> {
    let clean = new_name.trim();
    if clean.is_empty() {
        return Err("Invalid preset name".into());
    }
    let guard = state.inner.lock().map_err(|_| "Lock error")?;
    let presets = all_presets(&guard.data_dir);
    let mut target = presets
        .into_iter()
        .find(|p| p.id == preset_id)
        .ok_or_else(|| format!("Preset not found: {preset_id}"))?;

    target.name = clean.to_string();
    if guard.settings.active_preset_id == preset_id {
        let mut cfg = guard.settings.config.clone();
        cfg.solo_band = -1;
        target.config = cfg;
    }
    save_user_preset(&guard.data_dir.join("presets"), &target)?;

    Ok(build_bootstrap(&guard, state.preview.is_running()))
}

#[derive(Debug, Deserialize)]
struct PreferencesInput {
    theme: String,
    language: String,
    auto_switch_games: bool,
    minimize_to_tray: bool,
    auto_check_updates: bool,
    update_repo: Option<String>,
}

#[derive(Debug, Serialize)]
struct PreferencesResult {
    resolved_language: String,
    autostart: bool,
}

#[tauri::command]
fn update_preferences(
    prefs: PreferencesInput,
    state: State<'_, SharedAppState>,
) -> Result<PreferencesResult, String> {
    let mut guard = state.inner.lock().map_err(|_| "Lock error")?;
    guard.settings.theme = prefs.theme;
    guard.settings.language = prefs.language;
    guard.settings.auto_switch_games = prefs.auto_switch_games;
    guard.settings.minimize_to_tray = prefs.minimize_to_tray;
    guard.settings.auto_check_updates = prefs.auto_check_updates;
    if let Some(repo) = prefs.update_repo
        && !repo.trim().is_empty()
    {
        guard.settings.update_repo = repo.trim().to_string();
    }
    persist_settings(&guard.data_dir, &guard.settings);

    Ok(PreferencesResult {
        resolved_language: platform::resolve_language(&guard.settings.language).to_string(),
        autostart: guard.settings.autostart,
    })
}

#[tauri::command]
fn set_autostart(enabled: bool, state: State<'_, SharedAppState>) -> Result<bool, String> {
    let actual = platform::set_autostart_enabled(enabled)?;
    let mut guard = state.inner.lock().map_err(|_| "Lock error")?;
    guard.settings.autostart = actual;
    persist_settings(&guard.data_dir, &guard.settings);
    Ok(actual)
}

#[tauri::command]
fn check_updates(state: State<'_, SharedAppState>) -> Result<UpdateInfo, String> {
    let repo = {
        let g = state.inner.lock().map_err(|_| "Lock error")?;
        g.settings.update_repo.clone()
    };
    let info = updater::check_for_updates(&repo)?;
    if let Ok(mut g) = state.inner.lock() {
        g.latest_update = Some(info.clone());
    }
    Ok(info)
}

#[tauri::command]
fn install_update(
    app: tauri::AppHandle,
    state: State<'_, SharedAppState>,
) -> Result<String, String> {
    let info = {
        let g = state.inner.lock().map_err(|_| "Lock error")?;
        g.latest_update.clone()
    };
    let Some(upd) = info else {
        return Err("Check for updates first".into());
    };
    let (Some(url), Some(name)) = (upd.download_url, upd.asset_name) else {
        return Err("No compatible installer asset found in latest release".into());
    };

    let app_for_progress = app.clone();
    let app_for_exit = app.clone();
    thread::spawn(move || {
        let res = updater::download_and_launch_installer(&url, &name, |pct| {
            let _ = app_for_progress.emit("goat-update-progress", pct);
        });
        match res {
            Ok(_) => {
                let _ = app_for_progress.emit("goat-update-status", "launching");
                thread::sleep(Duration::from_millis(600));
                app_for_exit.exit(0);
            }
            Err(err) => {
                let _ = app_for_progress.emit("goat-update-error", err);
            }
        }
    });

    Ok("downloading".to_string())
}

#[tauri::command]
fn set_ai_assist(
    enabled: bool,
    auto_scene: Option<bool>,
    state: State<'_, SharedAppState>,
) -> Result<AiAssistantSnapshot, String> {
    let mut guard = state.inner.lock().map_err(|_| "Lock error")?;
    guard.settings.ai_assist_enabled = enabled;
    if let Some(a) = auto_scene {
        guard.settings.ai_auto_scene = a;
    }
    if !enabled {
        guard.neural_ai.reset();
        // Keep the user's current active preset & DSP chain completely intact!
        persist_settings(&guard.data_dir, &guard.settings);
        return Ok(AiAssistantSnapshot::inactive());
    }
    persist_settings(&guard.data_dir, &guard.settings);
    Ok(guard.neural_ai.last_snapshot())
}

#[tauri::command]
fn poll_ai_assist(
    app: tauri::AppHandle,
    state: State<'_, SharedAppState>,
) -> Result<AiAssistantSnapshot, String> {
    let mut guard = state.inner.lock().map_err(|_| "Lock error")?;
    if !guard.settings.ai_assist_enabled {
        return Ok(AiAssistantSnapshot::inactive());
    }
    if guard.shm.is_none() {
        guard.shm = GoatShmBridge::open_default(true).ok();
    }
    let mut scope = [0.0f32; 1024 * 2];
    let (got, sr) = if let Some(shm) = guard.shm.as_mut() {
        shm.read_scope_for_ai(&mut scope)
    } else {
        (0, 48000.0)
    };
    let cfg_clone = guard.settings.config.clone();
    let snap = guard
        .neural_ai
        .process_frame(&scope[..got * 2], sr, &cfg_clone);

    // Optional Auto-Scene: only switches on sustained high confidence (>= 62%) and respects 15s cooldown
    if guard.settings.ai_auto_scene
        && snap.ready
        && snap.confidence >= 0.62
        && guard.auto_switched_process.is_none()
        && guard
            .ai_last_auto_switch
            .is_none_or(|t| t.elapsed() >= Duration::from_secs(15))
    {
        let rec_id = snap.recommended_preset_id.clone();
        if guard.settings.active_preset_id != rec_id {
            let presets = all_presets(&guard.data_dir);
            if let Some(p) = presets.into_iter().find(|p| p.id == rec_id) {
                guard.ai_last_auto_switch = Some(Instant::now());
                apply_preset_linked(&mut guard, &p);
                let _ = app.emit("goat-state-changed", ());
            }
        }
    }

    Ok(snap)
}

#[tauri::command]
fn apply_ai_eq(state: State<'_, SharedAppState>) -> Result<BootstrapPayload, String> {
    let mut guard = state.inner.lock().map_err(|_| "Lock error")?;
    let snap = guard.neural_ai.last_snapshot();
    if snap.suggested_bands.is_empty() {
        return Err("AI is still listening to audio — play sound for 2 seconds first.".into());
    }
    for b in &mut guard.settings.config.eq_bands {
        b.enabled = false;
        b.gain_db = 0.0;
    }
    for (i, sb) in snap.suggested_bands.iter().enumerate() {
        if i < guard.settings.config.eq_bands.len() {
            guard.settings.config.eq_bands[i] = sb.clone();
        }
    }
    guard.settings.config.eq_enabled = true;
    guard.settings.config.preamp_db = snap.suggested_preamp_db;
    guard.settings.config.solo_band = -1;
    push_config_to_shm(&mut guard, true);
    Ok(build_bootstrap(&guard, state.preview.is_running()))
}

#[tauri::command]
fn get_telemetry(
    include_fft: Option<bool>,
    state: State<'_, SharedAppState>,
) -> Result<TelemetrySnapshot, String> {
    let mut guard = state.inner.lock().map_err(|_| "Lock error")?;
    if guard.shm.is_none() {
        guard.shm = GoatShmBridge::open_default(true).ok();
    }
    let bins = if include_fft.unwrap_or(true) { 64 } else { 0 };
    if let Some(shm) = guard.shm.as_mut() {
        Ok(shm.read_telemetry_with_fft(bins))
    } else {
        Err("Shared memory unavailable".into())
    }
}

#[tauri::command]
fn set_preview_simulator(
    enabled: bool,
    mode: u32,
    state: State<'_, SharedAppState>,
) -> Result<bool, String> {
    if enabled {
        state.preview.start(mode);
    } else {
        state.preview.stop();
    }
    Ok(state.preview.is_running())
}

#[tauri::command]
fn list_audio_devices(
    force: Option<bool>,
    state: State<'_, SharedAppState>,
) -> Result<Vec<AudioDeviceDto>, String> {
    let (data_dir, cached) = {
        let g = state.inner.lock().map_err(|_| "Lock error")?;
        let fresh = !force.unwrap_or(false)
            && g.last_device_scan
                .is_some_and(|t| t.elapsed() < Duration::from_secs(4))
            && !g.cached_devices.is_empty();
        (g.data_dir.clone(), if fresh { Some(g.cached_devices.clone()) } else { None })
    };
    if let Some(devs) = cached {
        return Ok(devs);
    }

    let devices = query_audio_devices(&data_dir)?;
    if let Ok(mut g) = state.inner.lock() {
        g.cached_devices = devices.clone();
        g.last_device_scan = Some(Instant::now());
        #[cfg(target_os = "windows")]
        let cur = g.settings.selected_device_guid.clone();
        #[cfg(target_os = "windows")]
        let still_exists =
            !cur.is_empty() && devices.iter().any(|d| d.guid.eq_ignore_ascii_case(&cur));
        #[cfg(target_os = "windows")]
        if !still_exists
            && let Some(def) = devices
                .iter()
                .find(|d| d.is_default)
                .or_else(|| devices.first())
        {
            g.settings.selected_device_guid = def.guid.clone();
            push_config_to_shm(&mut g, true);
        }
    }
    Ok(devices)
}

#[tauri::command]
fn select_audio_device(
    device_guid: String,
    app: tauri::AppHandle,
    state: State<'_, SharedAppState>,
) -> Result<Vec<AudioDeviceDto>, String> {
    let data_dir = state.inner.lock().map_err(|_| "Lock error")?.data_dir.clone();
    #[cfg(target_os = "linux")]
    let devices = query_audio_devices(&data_dir)?;
    #[cfg(target_os = "linux")]
    if !devices.iter().any(|device| device.guid == device_guid) {
        return Err("The selected PipeWire output is unavailable".into());
    }
    {
        let mut guard = state.inner.lock().map_err(|_| "Lock error")?;
        if guard.shm.is_none() {
            guard.shm = GoatShmBridge::open_default(true).ok();
        }
        let shm = guard.shm.as_mut().ok_or("Audio shared memory is unavailable")?;
        shm.write_target_device(&device_guid);
        guard.settings.selected_device_guid = device_guid.clone();
        #[cfg(target_os = "windows")]
        push_config_to_shm(&mut guard, true);
        #[cfg(not(target_os = "windows"))]
        persist_settings(&guard.data_dir, &guard.settings);
    }

    #[cfg(not(target_os = "linux"))]
    let devices = query_audio_devices(&data_dir)?;
    if let Ok(mut g) = state.inner.lock() {
        g.cached_devices = devices.clone();
        g.last_device_scan = Some(Instant::now());
    }
    let needs_apo = devices
        .iter()
        .any(|d| d.guid.eq_ignore_ascii_case(&device_guid) && !d.apo_installed);

    if needs_apo {
        let app_h = app.clone();
        let dd = data_dir.clone();
        thread::spawn(move || {
            let _ = run_auto_ensure_apo_all(&dd);
            let _ = app_h.emit("goat-devices-changed", ());
        });
    }

    Ok(devices)
}

pub fn run() {
    let context = tauri::generate_context!();
    #[cfg(target_os = "linux")]
    {
        let app_id = &context.config().identifier;
        gtk::glib::set_prgname(Some(app_id.as_str()));
        if let Err(err) = embedded::install_linux_desktop_entry(app_id) {
            eprintln!("Failed to install GOAT Equalizer desktop entry: {err}");
        }
    }

    #[cfg(target_os = "windows")]
    let _single_instance = match platform::acquire_single_instance() {
        Some(guard) => guard,
        None => return,
    };

    let start_minimized = env::args().any(|a| a == "--minimized");

    let data_dir = resolve_data_dir();

    let mut settings = load_settings(&data_dir);
    let mut initial_devices = Vec::new();
    let mut initial_scan = None;
    if cfg!(target_os = "windows") && settings.selected_device_guid.is_empty()
        && let Ok(devs) = query_audio_devices(&data_dir)
    {
        if let Some(def) = devs.iter().find(|d| d.is_default).or_else(|| devs.first()) {
            settings.selected_device_guid = def.guid.clone();
        }
        initial_devices = devs;
        initial_scan = Some(Instant::now());
    }

    let lang = platform::resolve_language(&settings.language);
    let mut shm = GoatShmBridge::open_default(true).ok();
    if let Some(s) = shm.as_mut() {
        s.write_target_device(&settings.selected_device_guid);
        s.write_config(&settings.config);
    }

    let inner = Arc::new(Mutex::new(InnerState {
        data_dir: data_dir.clone(),
        settings,
        shm,
        auto_switched_process: None,
        latest_update: None,
        cached_devices: initial_devices,
        last_device_scan: initial_scan,
        neural_ai: NeuralAudioAssistant::new(),
        ai_last_auto_switch: None,
    }));

    let shared = SharedAppState {
        inner: inner.clone(),
        preview: PreviewSimulator::new(),
    };

    let close_state = inner.clone();

    let app = tauri::Builder::default()
        .manage(shared)
        .on_window_event(move |window, event| {
            if let WindowEvent::CloseRequested { api, .. } = event
                && window.label() == "main"
            {
                let stay_in_tray = if let Ok(mut g) = close_state.lock() {
                    if g.settings.config.solo_band >= 0 {
                        g.settings.config.solo_band = -1;
                        push_config_to_shm(&mut g, true);
                    } else {
                        persist_settings(&g.data_dir, &g.settings);
                    }
                    g.settings.minimize_to_tray
                } else {
                    true
                };
                if stay_in_tray {
                    api.prevent_close();
                    let _ = window.hide();
                }
            }
        })
        .setup(move |app| {
            #[cfg(target_os = "linux")]
            if let Some(window) = app.get_webview_window("main") {
                window.set_icon(Image::from_bytes(include_bytes!("../icons/icon.png"))?)?;
            }

            if start_minimized
                && let Some(w) = app.get_webview_window("main")
            {
                let _ = w.hide();
            }

            /* ---- System Tray Icon with crisp new eMule-style cartoon goat! ---- */
            let (lbl_open, lbl_music, lbl_r6, lbl_power, lbl_quit) = match lang {
                "it" => (
                    "Apri GOAT Equalizer",
                    "Modalità Musica",
                    "Gaming: R6 Siege Passi",
                    "Accendi / Spegni (Power)",
                    "Esci",
                ),
                "es" => (
                    "Abrir GOAT Equalizer",
                    "Modo Música",
                    "Gaming: R6 Siege Pasos",
                    "Encender / Apagar (Power)",
                    "Salir",
                ),
                "fr" => (
                    "Ouvrir GOAT Equalizer",
                    "Mode Musique",
                    "Gaming : R6 Siege Pas",
                    "Allumer / Éteindre (Power)",
                    "Quitter",
                ),
                "de" => (
                    "GOAT Equalizer öffnen",
                    "Musik-Modus",
                    "Gaming: R6 Siege Schritte",
                    "Ein / Aus (Power)",
                    "Beenden",
                ),
                "zh" => (
                    "打开 GOAT Equalizer",
                    "音乐模式",
                    "游戏：彩虹六号脚步声",
                    "总开关 ON / OFF",
                    "退出",
                ),
                _ => (
                    "Open GOAT Equalizer",
                    "Music Mode",
                    "Gaming: R6 Siege Footsteps",
                    "Power ON / OFF",
                    "Quit",
                ),
            };
            let show_i = MenuItem::with_id(app, "show", lbl_open, true, None::<&str>)?;
            let music_i = MenuItem::with_id(app, "mode_music", lbl_music, true, None::<&str>)?;
            let r6_i = MenuItem::with_id(app, "preset_r6", lbl_r6, true, None::<&str>)?;
            let power_i = MenuItem::with_id(app, "toggle_power", lbl_power, true, None::<&str>)?;
            let quit_i = MenuItem::with_id(app, "quit", lbl_quit, true, None::<&str>)?;

            let menu = Menu::with_items(
                app,
                &[
                    &show_i,
                    &PredefinedMenuItem::separator(app)?,
                    &music_i,
                    &r6_i,
                    &power_i,
                    &PredefinedMenuItem::separator(app)?,
                    &quit_i,
                ],
            )?;

            let tray_state = inner.clone();
            let mut tray_builder = TrayIconBuilder::new()
                .menu(&menu)
                .tooltip("GOAT Equalizer")
                .on_menu_event(move |app, event| match event.id.as_ref() {
                    "show" => {
                        if let Some(w) = app.get_webview_window("main") {
                            let _ = w.show();
                            let _ = w.unminimize();
                            let _ = w.set_focus();
                        }
                    }
                    "mode_music" => {
                        if let Ok(mut g) = tray_state.lock() {
                            let presets = all_presets(&g.data_dir);
                            let fallback_id = g.settings.music_fallback_preset_id.clone();
                            if let Some(p) = presets.into_iter().find(|p| p.id == fallback_id) {
                                g.auto_switched_process = None;
                                apply_preset_linked(&mut g, &p);
                            }
                        }
                        let _ = app.emit("goat-state-changed", ());
                    }
                    "preset_r6" => {
                        if let Ok(mut g) = tray_state.lock() {
                            let presets = all_presets(&g.data_dir);
                            if let Some(p) = presets.into_iter().find(|p| p.id == "gaming_r6_footsteps") {
                                g.auto_switched_process = None;
                                apply_preset_linked(&mut g, &p);
                            }
                        }
                        let _ = app.emit("goat-state-changed", ());
                    }
                    "toggle_power" => {
                        if let Ok(mut g) = tray_state.lock() {
                            g.settings.config.bypass = !g.settings.config.bypass;
                            if g.settings.config.bypass {
                                g.settings.config.solo_band = -1;
                            }
                            push_config_to_shm(&mut g, true);
                        }
                        let _ = app.emit("goat-state-changed", ());
                    }
                    "quit" => {
                        app.exit(0);
                    }
                    _ => {}
                })
                .on_tray_icon_event(|tray, event| {
                    if let TrayIconEvent::Click {
                        button: MouseButton::Left,
                        button_state: MouseButtonState::Up,
                        ..
                    } = event
                        && let Some(w) = tray.app_handle().get_webview_window("main")
                    {
                        let _ = w.show();
                        let _ = w.unminimize();
                        let _ = w.set_focus();
                    }
                });

            if let Ok(tray_img) = Image::from_bytes(include_bytes!("../icons/tray-icon.png")) {
                tray_builder = tray_builder.icon(tray_img);
            } else if let Some(icon) = app.default_window_icon() {
                tray_builder = tray_builder.icon(icon.clone());
            }
            let _ = tray_builder.build(app)?;

            /* ---- Background Game Process Auto-Watcher + Audio Device Hot-Plug Auto-APO Monitor ---- */
            let watch_state = inner.clone();
            let app_handle = app.handle().clone();
            thread::spawn(move || {
                let mut watcher = ProcessWatcher::new();
                let mut attempted_apo_guids: HashSet<String> = HashSet::new();
                #[cfg(target_os = "windows")]
                let mut attempted_dll_upgrade = false;
                let mut known_devices = Vec::new();
                let mut tick: u32 = 0;
                let data_dir = watch_state
                    .lock()
                    .map(|g| g.data_dir.clone())
                    .unwrap_or_else(|_| resolve_data_dir());

                loop {
                    // Check audio device hot-plug & APO status on startup (tick 0) then every 15s (zero console flash)
                    if (cfg!(target_os = "linux") || tick.is_multiple_of(5))
                        && let Ok(devices) = query_audio_devices(&data_dir)
                    {
                        if let Ok(mut g) = watch_state.lock() {
                            g.cached_devices = devices.clone();
                            g.last_device_scan = Some(Instant::now());
                        }
                        let current_devices: Vec<_> = devices
                            .iter()
                            .map(|d| (d.guid.clone(), d.is_active))
                            .collect();
                        if current_devices != known_devices {
                            known_devices = current_devices;
                            let _ = app_handle.emit("goat-devices-changed", ());
                        }

                        let mut new_missing: Vec<String> = Vec::new();
                        for d in &devices {
                            if !d.apo_installed && !attempted_apo_guids.contains(&d.guid) {
                                new_missing.push(d.guid.clone());
                            }
                        }

                        #[cfg(target_os = "windows")]
                        let dll_outdated = !attempted_dll_upgrade
                            && embedded::windows_apo_dll_needs_upgrade();
                        #[cfg(not(target_os = "windows"))]
                        let dll_outdated = false;

                        if !new_missing.is_empty() || dll_outdated {
                            for g in &new_missing {
                                attempted_apo_guids.insert(g.clone());
                            }
                            #[cfg(target_os = "windows")]
                            if dll_outdated {
                                attempted_dll_upgrade = true;
                            }
                            if run_auto_ensure_apo_all(&data_dir).is_ok() {
                                if let Ok(mut g) = watch_state.lock() {
                                    g.last_device_scan = None;
                                }
                                let _ = app_handle.emit("goat-devices-changed", ());
                            }
                        }
                    }

                    thread::sleep(Duration::from_secs(3));
                    tick = tick.wrapping_add(1);

                    // Check game auto-switch completely OUTSIDE the app mutex so UI telemetry never stalls!
                    let auto_enabled = watch_state
                        .lock()
                        .map(|g| g.settings.auto_switch_games)
                        .unwrap_or(false);
                    if !auto_enabled {
                        continue;
                    }

                    let presets = all_presets(&data_dir);
                    let rules: Vec<(String, Vec<String>)> = presets
                        .iter()
                        .filter(|p| p.process_match.iter().any(|m| !m.is_empty()))
                        .map(|p| (p.id.clone(), p.process_match.clone()))
                        .collect();
                    let detected = watcher.detect_matching_rules(&rules);

                    let mut changed = false;
                    if let Ok(mut g) = watch_state.lock() {
                        if !g.settings.auto_switch_games {
                            continue;
                        }
                        match detected {
                            Some((matched_id, proc_name)) => {
                                if g.settings.active_preset_id != matched_id
                                    && let Some(p) = presets.iter().find(|p| p.id == matched_id)
                                {
                                    g.auto_switched_process = Some(proc_name);
                                    apply_preset_linked(&mut g, p);
                                    changed = true;
                                }
                            }
                            None => {
                                if g.auto_switched_process.is_some()
                                    && g.settings.config.profile_mode == ProfileMode::Gaming
                                {
                                    let fb = g.settings.music_fallback_preset_id.clone();
                                    if let Some(p) = presets.iter().find(|p| p.id == fb) {
                                        g.auto_switched_process = None;
                                        apply_preset_linked(&mut g, p);
                                        changed = true;
                                    }
                                }
                            }
                        }
                    }
                    if changed {
                        let _ = app_handle.emit("goat-state-changed", ());
                    }
                }
            });

            /* ---- Background Auto-Update Check (non-blocking, 4s after launch) ---- */
            let upd_state = inner.clone();
            let upd_app = app.handle().clone();
            thread::spawn(move || {
                thread::sleep(Duration::from_secs(4));
                let (enabled, repo) = {
                    let Ok(g) = upd_state.lock() else { return };
                    (
                        g.settings.auto_check_updates,
                        g.settings.update_repo.clone(),
                    )
                };
                if !enabled {
                    return;
                }
                if let Ok(info) = updater::check_for_updates(&repo) {
                    let has_update = info.update_available;
                    if let Ok(mut g) = upd_state.lock() {
                        g.latest_update = Some(info.clone());
                    }
                    if has_update {
                        let _ = upd_app.emit("goat-update-available", info);
                    }
                }
            });

            Ok(())
        })
        .invoke_handler(tauri::generate_handler![
            get_bootstrap,
            update_config,
            apply_preset,
            save_active_preset,
            reset_active_preset,
            save_custom_preset,
            remove_custom_preset,
            import_autoeq,
            import_txt_into_preset,
            export_preset_txt,
            rename_preset,
            update_preferences,
            set_autostart,
            check_updates,
            install_update,
            set_ai_assist,
            poll_ai_assist,
            apply_ai_eq,
            get_telemetry,
            set_preview_simulator,
            list_audio_devices,
            select_audio_device,
        ])
        .build(context)
        .expect("Failed to start GOAT Equalizer");

    #[cfg(target_os = "linux")]
    let mut pipewire_child = embedded::ensure_linux_pipewire_daemon_running(&data_dir);
    app.run(move |_, _event| {
        #[cfg(target_os = "linux")]
        if matches!(_event, tauri::RunEvent::Exit)
            && let Some(mut child) = pipewire_child.take()
        {
            // wait() closes the parent-lifetime pipe before waiting for the daemon.
            let _ = child.wait();
        }
    });
}
