use crate::{ChainConfig, EqBandConfig, EqFilterType, Preset, PresetCategory};
use crate::ffi;
use std::fs;
use std::path::Path;

pub fn builtin_presets() -> Vec<Preset> {
    let make = |id: &str,
                name: &str,
                category: PresetCategory,
                game: Option<&str>,
                description: &str,
                process_match: &[&str],
                init_fn: unsafe extern "C" fn(*mut ffi::goat_chain_config_t)|
     -> Preset {
        let mut raw = std::mem::MaybeUninit::<ffi::goat_chain_config_t>::zeroed();
        unsafe { init_fn(raw.as_mut_ptr()) };
        let config = ChainConfig::from_ffi(&unsafe { raw.assume_init() });
        Preset {
            id: id.to_string(),
            name: name.to_string(),
            category,
            game: game.map(|s| s.to_string()),
            description: description.to_string(),
            process_match: process_match.iter().map(|s| s.to_string()).collect(),
            builtin: true,
            config,
        }
    };

    vec![
        make(
            "music_flat",
            "Musica — Flat / Riferimento",
            PresetCategory::Music,
            None,
            "Risposta trasparente con limiter lookahead anti-clipping.",
            &[],
            ffi::goat_preset_music_flat,
        ),
        make(
            "music_warm_hifi",
            "Musica — Calda Hi-Fi",
            PresetCategory::Music,
            None,
            "Bassi pieni controllati, medi puliti e brillantezza naturale con limiter lookahead.",
            &[],
            ffi::goat_preset_music_warm_hifi,
        ),
        make(
            "music_vocal_clarity",
            "Musica — Chiarezza Vocale",
            PresetCategory::Music,
            None,
            "Voci e strumenti acustici in primo piano, compressione parallela leggera.",
            &[],
            ffi::goat_preset_music_vocal_clarity,
        ),
        make(
            "gaming_r6_footsteps",
            "Rainbow Six Siege — Passi & Tattico",
            PresetCategory::Gaming,
            Some("Rainbow Six Siege"),
            "Mantiene bassi naturali e distanza spaziale reale, esaltando passi, legno, ricariche e dettagli (1.8–10 kHz) con limiter 0 ms.",
            &["RainbowSix.exe", "RainbowSix_BE.exe", "RainbowSix_Vulkan.exe"],
            ffi::goat_preset_gaming_r6_footsteps,
        ),
        make(
            "gaming_r6_night_mode",
            "Rainbow Six Siege — Night Mode Max",
            PresetCategory::Gaming,
            Some("Rainbow Six Siege"),
            "Compressione dinamica aggressiva full-band: tiene a bada C4 e raffiche portando in primo piano i passi in crouch lontani.",
            &[],
            ffi::goat_preset_gaming_r6_night_mode,
        ),
        make(
            "gaming_fps_competitive",
            "FPS Competitivo — Generico",
            PresetCategory::Gaming,
            Some("CS2 / Valorant / Apex"),
            "Profilo bilanciato per sparatutto tattici: bassi asciutti, enfasi 2.4-4.5 kHz, compressore moderato e limiter 0 ms.",
            &["cs2.exe", "VALORANT-Win64-Shipping.exe", "r5apex.exe"],
            ffi::goat_preset_gaming_fps_competitive,
        ),
    ]
}

pub fn load_user_presets(dir: &Path) -> Vec<Preset> {
    let mut out = Vec::new();
    let Ok(entries) = fs::read_dir(dir) else {
        return out;
    };
    for entry in entries.flatten() {
        let p = entry.path();
        if p.extension().and_then(|e| e.to_str()) != Some("json") {
            continue;
        }
        if let Ok(raw) = fs::read_to_string(&p)
            && let Ok(mut preset) = serde_json::from_str::<Preset>(&raw)
        {
            preset.builtin = false;
            out.push(preset);
        }
    }
    out.sort_by(|a, b| a.name.cmp(&b.name));
    out
}

fn sanitize_preset_id(id: &str) -> String {
    id.chars()
        .map(|c| {
            if c.is_ascii_alphanumeric() || c == '-' || c == '_' {
                c
            } else {
                '_'
            }
        })
        .collect()
}

pub fn save_user_preset(dir: &Path, preset: &Preset) -> Result<(), String> {
    fs::create_dir_all(dir).map_err(|e| format!("Impossibile creare cartella preset: {e}"))?;
    let safe_id = sanitize_preset_id(&preset.id);
    if safe_id.is_empty() {
        return Err("ID preset non valido".into());
    }
    let path = dir.join(format!("{safe_id}.json"));
    let json = serde_json::to_string_pretty(preset)
        .map_err(|e| format!("Errore serializzazione preset: {e}"))?;
    fs::write(&path, json).map_err(|e| format!("Errore scrittura {}: {e}", path.display()))
}

pub fn delete_user_preset(dir: &Path, id: &str) -> Result<(), String> {
    let safe_id = sanitize_preset_id(id);
    if safe_id.is_empty() {
        return Ok(());
    }
    let path = dir.join(format!("{safe_id}.json"));
    if path.exists() {
        fs::remove_file(&path).map_err(|e| format!("Impossibile eliminare preset: {e}"))?;
    }
    Ok(())
}

/// Parse standard AutoEQ / Equalizer APO / Peace ParametricEQ `.txt` files into an existing `ChainConfig`,
/// preserving profile mode, warmth, compressor, limiter, and global bypass/EQ enable flags.
/// Supports lines like:
///   Preamp: -6.2 dB
///   Filter 1: ON PK Fc 145.2 Hz Gain 6.1 dB Q 1.71
///   Filter 2: ON LSC Fc 85 Hz Gain 4.0 dB Q 0.71
///   Filter 3: ON HPQ Fc 35 Hz Q 0.71
pub fn parse_eq_txt_into_config(
    base_cfg: &ChainConfig,
    text: &str,
) -> Result<(ChainConfig, usize), String> {
    let mut cfg = base_cfg.clone();
    for b in &mut cfg.eq_bands {
        b.enabled = false;
        b.gain_db = 0.0;
    }

    let parse_num = |s: &str| -> Option<f32> {
        let cleaned = s.trim().replace(',', ".");
        cleaned.parse::<f32>().ok()
    };

    let mut band_idx = 0usize;
    let mut saw_preamp = false;
    for raw_line in text.lines() {
        let line = raw_line.trim();
        if line.is_empty() || line.starts_with('#') {
            continue;
        }
        let lower = line.to_ascii_lowercase();
        if lower.starts_with("preamp:") {
            let rest = &line[7..];
            if let Some(val_tok) = rest.split_whitespace().next()
                && let Some(v) = parse_num(val_tok)
            {
                cfg.preamp_db = v.clamp(-24.0, 24.0);
                saw_preamp = true;
            }
            continue;
        }
        if lower.starts_with("filter") && band_idx < ffi::GOAT_EQ_MAX_BANDS {
            let tokens: Vec<&str> = line.split_whitespace().collect();
            let mut enabled = true;
            let mut ftype = EqFilterType::Bell;
            let mut freq = 1000.0f32;
            let mut gain = 0.0f32;
            let mut q = 1.41f32;
            let mut has_fc = false;

            let mut i = 0;
            while i < tokens.len() {
                match tokens[i].to_ascii_uppercase().as_str() {
                    "OFF" => enabled = false,
                    "ON" => enabled = true,
                    "PK" | "PEQ" => ftype = EqFilterType::Bell,
                    "LS" | "LSC" | "LSQ" => ftype = EqFilterType::LowShelf,
                    "HS" | "HSC" | "HSQ" => ftype = EqFilterType::HighShelf,
                    "HP" | "HPQ" => ftype = EqFilterType::HighPass,
                    "LP" | "LPQ" => ftype = EqFilterType::LowPass,
                    "NO" | "NOTCH" => ftype = EqFilterType::Notch,
                    "BP" => ftype = EqFilterType::BandPass,
                    "TS" | "TILT" => ftype = EqFilterType::TiltShelf,
                    "FC" if i + 1 < tokens.len() => {
                        if let Some(v) = parse_num(tokens[i + 1]) {
                            freq = v;
                            has_fc = true;
                        }
                        i += 1;
                    }
                    "GAIN" if i + 1 < tokens.len() => {
                        if let Some(v) = parse_num(tokens[i + 1]) {
                            gain = v;
                        }
                        i += 1;
                    }
                    "Q" if i + 1 < tokens.len() => {
                        if let Some(v) = parse_num(tokens[i + 1]) {
                            q = v;
                        }
                        i += 1;
                    }
                    "BW" if i + 2 < tokens.len() && tokens[i + 1].eq_ignore_ascii_case("OCT") => {
                        if let Some(bw) = parse_num(tokens[i + 2])
                            && bw > 0.02
                        {
                            // Convert bandwidth in octaves to exact Q factor
                            let two_bw = 2.0_f32.powf(bw);
                            q = two_bw.sqrt() / (two_bw - 1.0);
                        }
                        i += 2;
                    }
                    _ => {}
                }
                i += 1;
            }

            if !has_fc {
                continue;
            }

            cfg.eq_bands[band_idx] = EqBandConfig {
                enabled,
                filter_type: ftype,
                freq_hz: freq.clamp(10.0, 22000.0),
                gain_db: gain.clamp(-30.0, 30.0),
                q: q.clamp(0.1, 30.0),
                slope_db: 12,
            };
            band_idx += 1;
        }
    }

    if band_idx == 0 && !saw_preamp {
        return Err("Nessun filtro valido trovato nel file .txt".into());
    }

    cfg.eq_enabled = true;
    cfg.solo_band = -1;
    Ok((cfg, band_idx))
}

/// Export any preset / `ChainConfig` to standard Equalizer APO / Peace / AutoEQ `.txt` format.
pub fn export_eq_to_txt(preset_name: &str, cfg: &ChainConfig) -> String {
    let mut out = String::new();
    out.push_str(&format!("# GOAT Equalizer — {}\n", preset_name.trim()));
    out.push_str(&format!("Preamp: {:.1} dB\n", cfg.preamp_db));

    let mut filter_num = 1usize;
    for b in &cfg.eq_bands {
        if !b.enabled {
            continue;
        }
        let (code, has_gain) = match b.filter_type {
            EqFilterType::Bell => ("PK", true),
            EqFilterType::LowShelf => ("LSC", true),
            EqFilterType::HighShelf => ("HSC", true),
            EqFilterType::HighPass => ("HPQ", false),
            EqFilterType::LowPass => ("LPQ", false),
            EqFilterType::Notch => ("NO", false),
            EqFilterType::BandPass => ("BP", false),
            EqFilterType::TiltShelf => ("TS", true),
        };
        if has_gain {
            out.push_str(&format!(
                "Filter {filter_num}: ON {code} Fc {:.1} Hz Gain {:.1} dB Q {:.2}\n",
                b.freq_hz, b.gain_db, b.q
            ));
        } else {
            out.push_str(&format!(
                "Filter {filter_num}: ON {code} Fc {:.1} Hz Q {:.2}\n",
                b.freq_hz, b.q
            ));
        }
        filter_num += 1;
    }
    out
}

/// Parse standard AutoEQ / Equalizer APO ParametricEQ `.txt` files into a new Preset.
pub fn parse_autoeq_txt(name: &str, text: &str) -> Result<Preset, String> {
    parse_eq_txt_as_preset(name, PresetCategory::Music, text)
}

pub fn parse_eq_txt_as_preset(
    name: &str,
    category: PresetCategory,
    text: &str,
) -> Result<Preset, String> {
    let mut base = ChainConfig::default_music();
    base.profile_mode = match category {
        PresetCategory::Gaming => crate::ProfileMode::Gaming,
        PresetCategory::Music => crate::ProfileMode::Music,
    };
    let (cfg, band_count) = parse_eq_txt_into_config(&base, text)?;

    let clean_name = name.trim();
    let final_name = if clean_name.is_empty() {
        "Imported EQ"
    } else {
        clean_name
    };
    let slug: String = final_name
        .to_lowercase()
        .chars()
        .map(|c| if c.is_ascii_alphanumeric() { c } else { '_' })
        .collect();
    let slug_clean = slug.trim_matches('_');
    let id = format!(
        "user_{}",
        if slug_clean.is_empty() {
            "imported_eq"
        } else {
            slug_clean
        }
    );
    Ok(Preset {
        id,
        name: final_name.to_string(),
        category,
        game: None,
        description: format!("Importato da file .txt ({band_count} bande parametriche)."),
        process_match: Vec::new(),
        builtin: false,
        config: cfg,
    })
}
