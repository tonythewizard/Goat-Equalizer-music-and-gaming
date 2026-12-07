<p align="center">
  <img src="apps/app/icons/icon.png" alt="GOAT Equalizer Logo" width="116" />
</p>

<h1 align="center">GOAT Equalizer (<code>goat-equalizer</code>) — v0.1.0</h1>

<p align="center">
  <strong>System-Wide Parametric Equalizer, Neural Analog Warmth, Stereo-Linked Dynamic Compressor &amp; Brickwall Limiter — Pure ISO C11 DSP + Rust/Tauri (Windows 10/11 &amp; Linux PipeWire).</strong>
</p>

<p align="center">
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-Apache--2.0%20Non--Commercial-blue.svg" alt="Apache-2.0 Non-Commercial License" /></a>
  <img src="https://img.shields.io/badge/DSP%20Core-Pure%20ISO%20C11-00599C.svg" alt="Pure ISO C11 DSP Core" />
  <img src="https://img.shields.io/badge/platform-Windows%2010%2F11%20%7C%20Linux%20PipeWire-2ea44f.svg" alt="Windows and Linux" />
  <img src="https://img.shields.io/badge/Anti--Cheat%20Safe-Zero%20Hooks-brightgreen.svg" alt="Anti-Cheat Safe" />
  <img src="https://img.shields.io/badge/UI-6%20Languages%20(EN%20%7C%20IT%20%7C%20ES%20%7C%20FR%20%7C%20DE%20%7C%20ZH)-informational.svg" alt="6-Language UI" />
</p>

<p align="center">
  <img src="assets/screenshots/eq-music-ai.png" alt="GOAT Equalizer — Parametric EQ, Live FFT Spectrum, AI Assist &amp; Neural Warmth" width="920" />
</p>

---

### Why GOAT Equalizer?

Most system-wide equalizers either rely on dated text-file frontends, inject fragile hooks, introduce audible phase/aliasing artifacts, or bloat memory with heavy Electron runtimes. **GOAT Equalizer** is engineered around a **zero-dependency ISO C11 real-time DSP core** communicating via a **wait-free atomic seqlock Shared Memory bridge** directly with native OS audio engines (**Windows 10/11 MFX APO** inside `audiodg.exe`, and **Linux PipeWire C11 filter daemon**), paired with a lightweight **Rust + Tauri v2 + Vanilla HTML/CSS/JS** desktop shell.

#### 1. Studio-Grade 24-Band Parametric EQ & Live FFT Analyzer
- **64-Bit Cytomic TPT SVF Filter Engine:** Zero-click parameter smoothing across all 24 bands, supporting **8 filter shapes** (*Bell, Low Shelf, High Shelf, Low Cut/HPF, High Cut/LPF, Notch, Band Pass, Tilt Shelf*) and true multi-stage Butterworth slopes (**`6 / 12 / 18 / 24 / 36 / 48 dB/oct`**).
- **Pro-Q Interactive Workflow:** Double-click to add a point, drag Freq/Gain (`Shift` for fine precision), mouse wheel for Q, **`Alt+Drag`** or **`🎧 Solo`** for real-time resonant band audition, and **right-click any point** for an instant floating filter menu (8 SVG filter shapes, 5 quick width/Q presets *Wide → Cone* + smooth logarithmic Q slider, slope, Solo, 0 dB reset, and Delete).
- **Toggleable Live FFT Spectrum & Peak Finder:** Real-time 1024-pt Radix-2 FFT with smooth spline fill, Peak Hold envelope, **Freeze** capture, and clickable **Peak Finder** resonance tags — automatically paused (0% UI CPU) when minimized to system tray or toggled off.

#### 2. Neural Analog Warmth (C11 Micro-GRU) & Out-of-Band AI Audio Assistant
- **Real-Time Neural Analog / Tube Warmth (`0.0 ms` Latency):** A pure ISO C11 **4-unit residual Micro-GRU recurrent neural cell** wrapped in **2× polyphase half-band IIR oversampling** (HIIR allpass pair, >70 dB alias rejection) applied strictly to the nonlinear harmonic residual (`delta = nonlinear - dry`) — guaranteeing **zero comb-filtering** at any Dry/Wet mix, 5 Hz DC blocking, stereo-linked power-rail sag, automatic loudness matching, and **3 studio-calibrated analog models** (*Triode Tube, 15 ips Analog Tape, Studio Transformer*).
- **Zero-Latency Out-of-Band AI Audio Assistant (`0% audiodg.exe` Load):** Runs outside the audio thread reading the lock-free SHM scope ring:
  - **Constant-Q Pink-Normalized Fractional-Octave Spectrum** + **Mathematical Pre-EQ Deconvolution** (subtracts the active C11 EQ curve so the analyzer always observes raw unmodified audio with zero feedback loop).
  - **2-Layer Neural MLP Scene Classifier (`16 → 24 GELU → 6 Softmax`)** with temporal hysteresis across 6 scenes (*Electronic/Bass, Vocal/Podcast, Rock/Metal, Acoustic/Jazz, Cinema/Action, Gaming FPS*) and optional Auto-Scene switching.
  - **Mastering Corridor Auto-EQ & Sibilance Detector:** Overlays a non-destructive violet dashed suggestion curve directly on the EQ canvas with 1-click Apply (`Ctrl+Z` undoable).
- **100% Toggleable & Non-Destructive:** Turning either **Neural Warmth** or **AI Assist** OFF drops their CPU load to **0%** and leaves your active preset untouched.

#### 3. Competitive Gaming & Hi-Fi Music Modes (0 ms Gaming / Lookahead Music)
- **Dual-Mode Brickwall Peak Limiter:**
  - **Zero-Latency (`0.00 ms`):** Instant transient catch for competitive FPS (*Rainbow Six Siege, CS2, Valorant, Apex Legends*).
  - **O(1) Monotonic-Deque Lookahead (`1.5–3.0 ms`):** 4-point Catmull-Rom **Inter-Sample Peak (ISP)** true-peak detection + dual-stage program-dependent release for transparent Hi-Fi music mastering.
- **Stereo-Linked Dynamic Compressor:** Preserves **100% directional spatial imaging** for FPS footsteps, with soft knee, sidechain HPF (`0` or `20–300 Hz`), manual/auto makeup gain, and parallel Dry/Wet mix.
- **Game Process Auto-Switch & Equalizer APO `.txt` Compatibility:** Automatically switches to your gaming profile when a bound game launches (using lightweight name-only `ProcessRefreshKind::nothing()` outside the app mutex) and restores Music on exit. Full **Import & Export `.txt`** (Equalizer APO / Peace / AutoEQ format), **Rename**, **Save / Save As New**, and **Reset to Factory Default** across all presets.

#### 4. Native OS Audio Backends & Anti-Cheat Safety
- **Windows 10/11 Native MFX APO (`GoatEqualizerAPO.dll`):** Pure Win32 COM DLL (zero ATL/MFC, static `/MT` CRT) running directly inside Windows Audio Engine (`audiodg.exe`) with COM aggregation + Free-Threaded Marshaler and automatic `FxProperties` backup (`C:\ProgramData\GoatEqualizer\backups\`). **Zero process injection, zero game hooks — safe with BattlEye, EAC, and Vanguard.**
- **Linux Native PipeWire C11 Daemon (`goat-pipewire-daemon`):** Runs in userspace with zero root privileges and integrates directly with PipeWire filter graphs.
- **Standalone Self-Contained Executable:** Embeds the Windows APO DLL & helper (or Linux PipeWire daemon) directly inside `goat-equalizer.exe`, uses `CREATE_NO_WINDOW` + native Win32 `ShellExecuteExW` (`SW_HIDE`) for zero console window flashes, single-instance tray focus, 4 themes (*Graphite, Ocean Dark, Emerald, Light*), 6 auto-detected languages, and GitHub Releases auto-updater.

---

### Screenshots

| Competitive Gaming Mode &amp; Pro-Q Right-Click Filter Menu | Presets, Auto-Switch &amp; Equalizer APO `.txt` Import/Export |
| :---: | :---: |
| <img src="assets/screenshots/eq-gaming-context-menu.png" alt="Gaming Mode with Footstep Zone and Right-Click Filter Shape/Q Menu" width="460" /> | <img src="assets/screenshots/presets-and-txt.png" alt="Music &amp; Gaming Presets, Rename and .txt Import/Export" width="460" /> |
| *Rainbow Six Siege Footsteps profile (`0.00 ms` latency), Footstep Zone (`1.5–4.5 kHz`), and floating right-click node menu (8 filter shapes, Wide ↔ Cone Q).* | *Music &amp; Gaming preset columns with per-preset Rename, `.txt` Import/Export, game process Auto-Switch chips, and AutoEQ `.txt` importer.* |

---

### Verified DSP Benchmarks & Audio Quality (`ctest`)

Measured directly by `core/tests/test_dsp.c` (`MSVC /O2 /fp:precise`, single-core CPU load):

| Test / Benchmark | Measured Result |
| :--- | :--- |
| **Hi-Fi Transparency / THD+N (`44.1 kHz`, Music Flat)** | **`-152.7 dB`** (bit-transparent below ceiling) |
| **Hi-Fi Transparency / THD+N (`48.0 kHz`, Music Flat)** | **`-152.6 dB`** |
| **Inter-Sample Peak (ISP) Catch (`fs/4` True-Peak Test)** | **`-1.32 dB` GR** (strictly bounded within ceiling) |
| **Gaming Latency (`R6 Siege — Passi & Tattico`)** | **`0 samples` (`0.00 ms`)** |
| **Neural Warmth Micro-GRU (All 3 Analog Banks)** | **`0 samples` latency**, DC offset `< 0.0012`, `0%` CPU in bypass |
| **Real-Time CPU Load — `44.1 kHz` (Music O(1) Lookahead)** | **`0.38%`** single-core CPU (`5.0 s` in `19 ms`) |
| **Real-Time CPU Load — `48.0 kHz` (R6 Gaming 0 ms)** | **`0.54%`** single-core CPU (`5.0 s` in `27 ms`) |
| **Real-Time CPU Load — `192.0 kHz` (Music O(1) Lookahead)** | **`1.78%`** single-core CPU (`5.0 s` in `89 ms`) |

---

### Architecture & Core Components

```text
  [ Tauri Desktop UI / CLI ]  ──(Wait-Free Seqlock SHM v4)──►  [ Native OS Audio Engine ]
     • 24-Band Pro-Q Canvas        • Config + Target GUID         • Windows: GoatEqualizerAPO.dll (audiodg.exe)
     • Out-of-Band Neural AI  ◄──(Live Telemetry + Scope)───      • Linux:   goat-pipewire-daemon (PipeWire)
     • Auto-Switch & Presets                                      • Signal Chain: EQ → Neural Warmth → Comp → Limiter
```

| Component | Path | Purpose |
| :--- | :--- | :--- |
| **C11 DSP Core** | [`core/dsp/`](core/dsp/) | Pure ISO C11 Parametric EQ, 2× OS Micro-GRU Neural Warmth, Stereo-Linked Compressor, Dual-Mode Brickwall Limiter, and factory presets. |
| **Lock-Free IPC** | [`core/ipc/`](core/ipc/) | Cross-session wait-free seqlock Shared Memory (`shm_v4.bin` on Windows Session 0↔1, POSIX `shm_open` on Linux) + 2048-frame scope ring. |
| **Windows APO** | [`backends/windows-apo/`](backends/windows-apo/) | Pure Win32 COM `GoatEqualizerAPO.dll` + `goat-apo-ctl.exe` device enumerator & safe `FxProperties` installer with automatic backup/restore. |
| **Linux PipeWire** | [`backends/linux-pipewire/`](backends/linux-pipewire/) | Native C11 `goat-pipewire-daemon` + `systemd` user unit (zero root required). |
| **Rust DSP Bridge** | [`crates/goat-bridge/`](crates/goat-bridge/) | Safe C11 FFI bindings, Constant-Q Pre-EQ Neural AI Assistant, Radix-2 FFT + Peak Finder, Equalizer APO `.txt` parser/exporter, and `ProcessWatcher`. |
| **Desktop App** | [`apps/app/`](apps/app/) & [`apps/ui-web/`](apps/ui-web/) | Lightweight Tauri v2 shell (~40 MB RAM) + zero-bundler Vanilla HTML/CSS/JS UI with embedded OS audio runtimes. |
| **CLI & Offline WAV** | [`apps/cli/`](apps/cli/) & [`core/tests/goat_wav.c`](core/tests/goat_wav.c) | `goat-cli` live SHM control (`status`, `presets`, `apply`, `bypass`, `devices`, `ai-probe`) and `goat-wav` offline DSP processor. |

---

### Building from Source

#### Prerequisites
- **Windows 10/11:** Visual Studio 2022 Build Tools (C/C++ + Windows 10/11 SDK), CMake ≥ 3.16, Ninja, Rust toolchain (`cargo`).
- **Linux:** GCC or Clang, CMake ≥ 3.16, `libpipewire-0.3-dev`, Tauri v2 Linux system deps (`libwebkit2gtk-4.1-dev`, `libayatana-appindicator3-dev`), Rust toolchain.

#### 1. Build Pure C11 DSP Core, Native Backend & Run DSP Tests

```bash
# Configure & build C11 core + OS audio backend (run from MSVC x64 prompt on Windows)
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build

# Run full C11 audio quality, THD+N, ISP, Neural Warmth & CPU benchmark suite
ctest --test-dir build --output-on-failure --verbose
```

#### 2. Build Standalone Desktop App & CLI (Rust + Tauri v2)

```bash
# Lint & run Rust unit tests (AutoEQ/.txt roundtrip, C11 FFI, Neural AI classifier, updater)
cargo clippy --workspace --all-targets -- -D warnings
cargo test --workspace

# Build optimized standalone Release executables (auto-embeds Windows APO / Linux PipeWire daemon)
cargo build --release --workspace
```

Compiled standalone binaries are written to:
- `target/release/goat-equalizer.exe` (or `target/release/goat-equalizer` on Linux)
- `target/release/goat-cli.exe` (or `target/release/goat-cli` on Linux)

---

### CLI & Equalizer APO `.txt` Workflow

```bash
goat-cli status                 # Live backend, sample rate, peaks, GR & bypass state
goat-cli presets                # List built-in Music & Gaming presets
goat-cli apply gaming_r6_footsteps
goat-cli bypass on|off          # Toggle global smooth bypass
goat-cli devices                # List system audio endpoints
goat-cli ai-probe               # Sample 3s of live SHM audio through the Neural AI analyzer
```

Any preset (built-in or custom) can import and export standard **Equalizer APO / Peace / AutoEQ `.txt`** files directly from its card or topbar:

```text
# GOAT Equalizer — Rainbow Six Siege — Passi & Tattico
Preamp: 1.5 dB
Filter 1: ON HPQ Fc 20.0 Hz Q 0.71
Filter 2: ON LSC Fc 106.0 Hz Gain -0.3 dB Q 0.75
Filter 3: ON PK Fc 309.0 Hz Gain -0.3 dB Q 1.25
Filter 4: ON PK Fc 1800.0 Hz Gain 3.2 dB Q 1.40
Filter 5: ON PK Fc 3400.0 Hz Gain 4.8 dB Q 1.60
```

---

### License

**GOAT Equalizer** is licensed under the **Apache License, Version 2.0 with Non-Commercial Use Restriction** — see [`LICENSE`](LICENSE) for full terms.

- **Allowed (Free):** Personal listening, personal gaming, study, modification, and non-commercial redistribution with attribution.
- **Not Allowed without Written Permission:** Commercial use, resale, OEM/hardware/software bundling, SaaS/cloud deployment, or monetized commercial distribution.

For commercial licensing inquiries, contact **`tonyswagcard@gmail.com`**.
