use goat_bridge::presets::builtin_presets;
use goat_bridge::GoatShmBridge;
use std::env;
#[cfg(target_os = "windows")]
use std::process::Command;

fn print_help() {
    println!("GOAT Equalizer CLI (v0.1.0)");
    println!("Comandi:");
    println!("  goat-cli status             Mostra telemetria live, backend e stato bypass");
    println!("  goat-cli presets            Elenca i preset Musica e Gaming");
    println!("  goat-cli apply <id>         Applica subito un preset al motore DSP via SHM");
    println!("  goat-cli bypass <on|off>    Attiva/disattiva il bypass globale");
    println!("  goat-cli devices            Elenca i dispositivi audio di sistema");
    #[cfg(target_os = "linux")]
    println!("  goat-cli select-device <id> Seleziona l’uscita PipeWire");
}

fn main() {
    let args: Vec<String> = env::args().skip(1).collect();
    let Some(cmd) = args.first().map(|s| s.as_str()) else {
        print_help();
        return;
    };

    match cmd {
        "presets" => {
            println!("Preset disponibili:");
            for p in builtin_presets() {
                let cat = match p.category {
                    goat_bridge::PresetCategory::Music => "MUSICA",
                    goat_bridge::PresetCategory::Gaming => "GAMING",
                };
                println!("  [{cat}] {:<26} — {}", p.id, p.name);
            }
        }
        "status" => match GoatShmBridge::open_default(true) {
            Ok(mut shm) => {
                let tel = shm.read_telemetry_with_fft(16);
                let cfg = shm.read_current_config();
                println!("GOAT Equalizer — Stato Live");
                println!("  Backend:        {}", tel.backend);
                println!("  Sample rate:    {} Hz", tel.sample_rate);
                println!("  Frame trattati: {}", tel.frames_processed);
                println!(
                    "  Output Peak:    L {:.1} dBFS | R {:.1} dBFS",
                    tel.output_peak_db[0], tel.output_peak_db[1]
                );
                println!(
                    "  Compressore GR: {:.2} dB | Limiter GR: {:.2} dB",
                    tel.comp_gr_db, tel.limiter_gr_db
                );
                if let Some(c) = cfg {
                    println!(
                        "  Modalità: {:?} | Bypass: {} | Preamp: {:+.1} dB",
                        c.profile_mode, c.bypass, c.preamp_db
                    );
                }
            }
            Err(e) => eprintln!("Errore SHM: {e}"),
        },
        "apply" => {
            let Some(id) = args.get(1) else {
                eprintln!("Uso: goat-cli apply <preset_id>");
                std::process::exit(1);
            };
            let presets = builtin_presets();
            let Some(p) = presets.iter().find(|p| p.id == *id) else {
                eprintln!("Preset non trovato: {id}. Usa 'goat-cli presets'.");
                std::process::exit(1);
            };
            match GoatShmBridge::open_default(true) {
                Ok(mut shm) => {
                    shm.write_config(&p.config);
                    println!("Applicato preset '{}' ({}) al motore DSP.", p.name, p.id);
                }
                Err(e) => {
                    eprintln!("Errore SHM: {e}");
                    std::process::exit(1);
                }
            }
        }
        "bypass" => {
            let Some(val) = args.get(1) else {
                eprintln!("Uso: goat-cli bypass <on|off>");
                std::process::exit(1);
            };
            let bypass = matches!(val.as_str(), "on" | "1" | "true");
            match GoatShmBridge::open_default(true) {
                Ok(mut shm) => {
                    let mut cfg = shm
                        .read_current_config()
                        .unwrap_or_else(goat_bridge::ChainConfig::default_music);
                    cfg.bypass = bypass;
                    shm.write_config(&cfg);
                    println!("Bypass globale: {}", if bypass { "ATTIVO" } else { "DISATTIVO" });
                }
                Err(e) => {
                    eprintln!("Errore SHM: {e}");
                    std::process::exit(1);
                }
            }
        }
        "devices" => {
            #[cfg(target_os = "windows")]
            {
                let status = Command::new("goat-apo-ctl.exe")
                    .arg("list")
                    .status()
                    .or_else(|_| Command::new("./build/goat-apo-ctl.exe").arg("list").status());
                if status.is_err() {
                    eprintln!("Esegui prima la build CMake per compilare goat-apo-ctl.exe.");
                }
            }
            #[cfg(target_os = "linux")]
            {
                match goat_bridge::pipewire::output_devices() {
                    Ok(devices) => {
                        for device in devices {
                            let active = if device.active { '*' } else { ' ' };
                            println!("{active} {} — {}", device.guid, device.name);
                        }
                    }
                    Err(err) => {
                        eprintln!("{err}");
                        std::process::exit(1);
                    }
                }
            }
        }
        #[cfg(target_os = "linux")]
        "select-device" => {
            let select = || -> Result<(), String> {
                let id = args.get(1).ok_or("Uso: goat-cli select-device <id>")?;
                if !goat_bridge::pipewire::output_devices()?.iter().any(|d| d.guid == *id) {
                    return Err(format!("Uscita PipeWire non disponibile: {id}"));
                }
                let mut shm = GoatShmBridge::open_default(true).map_err(|err| err.to_string())?;
                shm.write_target_device(id);
                Ok(())
            };
            if let Err(err) = select() {
                eprintln!("{err}");
                std::process::exit(1);
            }
        }
        "ai-probe" => match GoatShmBridge::open_default(true) {
            Ok(mut shm) => {
                let mut ai_music = goat_bridge::neural::NeuralAudioAssistant::new();
                let mut ai_gaming = goat_bridge::neural::NeuralAudioAssistant::new();
                let mut scope = [0.0f32; 1024 * 2];
                let cfg = shm
                    .read_current_config()
                    .unwrap_or_else(goat_bridge::ChainConfig::default_music);
                let mut cfg_m = cfg.clone();
                cfg_m.profile_mode = goat_bridge::ProfileMode::Music;
                let mut cfg_g = cfg.clone();
                cfg_g.profile_mode = goat_bridge::ProfileMode::Gaming;
                println!("Sampling 3.0s of live SHM audio (active_mode={:?}, eq_enabled={})...", cfg.profile_mode, cfg.eq_enabled);
                for _ in 0..30 {
                    let (got, sr) = shm.read_scope_for_ai(&mut scope);
                    let _ = ai_music.process_frame(&scope[..got * 2], sr, &cfg_m);
                    let _ = ai_gaming.process_frame(&scope[..got * 2], sr, &cfg_g);
                    std::thread::sleep(std::time::Duration::from_millis(100));
                }
                for (label, snap) in [("MUSIC", ai_music.last_snapshot()), ("GAMING", ai_gaming.last_snapshot())] {
                    println!("--- [{label}] Scene: {:?} (conf={:.1}%, ready={}) ---", snap.scene, snap.confidence * 100.0, snap.ready);
                    println!("  Probs [Elec, Vocal, Rock, Acous, Cin, FPS]: [{:.2}, {:.2}, {:.2}, {:.2}, {:.2}, {:.2}]",
                        snap.scene_probs[0], snap.scene_probs[1], snap.scene_probs[2],
                        snap.scene_probs[3], snap.scene_probs[4], snap.scene_probs[5]);
                    println!("  Insight: {} | Resonance: {:?} | Preamp: {:+.1} dB", snap.insight_code, snap.resonance_hz, snap.suggested_preamp_db);
                    for b in &snap.suggested_bands {
                        println!("    Band {:?} @ {:.0} Hz: {:+.1} dB (Q={:.2})", b.filter_type, b.freq_hz, b.gain_db, b.q);
                    }
                }
            }
            Err(e) => eprintln!("Errore SHM: {e}"),
        },
        _ => print_help(),
    }
}
