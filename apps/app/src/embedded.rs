//! Self-contained runtime extractor for Windows APO (DLL + ctl) and Linux PipeWire daemon.
//! Allows distributing GOAT Equalizer as a single standalone executable.

use std::fs;
use std::path::{Path, PathBuf};
#[cfg(target_os = "windows")]
use std::sync::OnceLock;

#[cfg(all(target_os = "windows", goat_has_embedded_win_apo))]
const EMBED_APO_DLL: &[u8] = include_bytes!(env!("GOAT_EMBED_APO_DLL"));

#[cfg(all(target_os = "windows", goat_has_embedded_win_apo))]
const EMBED_APO_CTL: &[u8] = include_bytes!(env!("GOAT_EMBED_APO_CTL"));

#[cfg(all(target_os = "linux", goat_has_embedded_pw))]
const EMBED_PW_DAEMON: &[u8] = include_bytes!(env!("GOAT_EMBED_PW_DAEMON"));

fn write_if_changed(path: &Path, bytes: &[u8]) -> std::io::Result<bool> {
    if let Ok(meta) = fs::metadata(path)
        && meta.len() == bytes.len() as u64
        && let Ok(existing) = fs::read(path)
        && existing == bytes
    {
        return Ok(false);
    }
    if let Some(parent) = path.parent() {
        fs::create_dir_all(parent)?;
    }
    #[cfg(target_os = "linux")]
    {
        let temp = path.with_extension(format!("{}.tmp", std::process::id()));
        if let Err(err) = fs::write(&temp, bytes).and_then(|()| fs::rename(&temp, path)) {
            let _ = fs::remove_file(&temp);
            return Err(err);
        }
    }
    #[cfg(not(target_os = "linux"))]
    fs::write(path, bytes)?;
    Ok(true)
}

/// On Windows: extracts embedded `GoatEqualizerAPO.dll` and `goat-apo-ctl.exe` into `data_dir/runtime/`
/// ONCE per process launch (cached via `OnceLock`), avoiding repeated disk I/O during device polls.
#[cfg(target_os = "windows")]
pub fn ensure_windows_runtime(data_dir: &Path) -> Option<PathBuf> {
    static CACHED_CTL: OnceLock<Option<PathBuf>> = OnceLock::new();
    CACHED_CTL
        .get_or_init(|| {
            #[cfg(goat_has_embedded_win_apo)]
            {
                let rt_dir = data_dir.join("runtime");
                let dll_path = rt_dir.join("GoatEqualizerAPO.dll");
                let ctl_path = rt_dir.join("goat-apo-ctl.exe");
                let _ = write_if_changed(&dll_path, EMBED_APO_DLL);
                let _ = write_if_changed(&ctl_path, EMBED_APO_CTL);
                if ctl_path.is_file() && dll_path.is_file() {
                    return Some(ctl_path);
                }
            }
            let _ = data_dir;
            None
        })
        .clone()
}

/// Returns true if the installed `C:\ProgramData\GoatEqualizer\GoatEqualizerAPO.dll` is missing
/// or outdated compared to the optimized DLL embedded inside this executable.
#[cfg(target_os = "windows")]
pub fn windows_apo_dll_needs_upgrade() -> bool {
    #[cfg(goat_has_embedded_win_apo)]
    {
        let prog_data = std::env::var("ProgramData").unwrap_or_else(|_| "C:\\ProgramData".into());
        let installed = PathBuf::from(prog_data)
            .join("GoatEqualizer")
            .join("GoatEqualizerAPO.dll");
        let Ok(meta) = fs::metadata(&installed) else {
            return true;
        };
        if meta.len() != EMBED_APO_DLL.len() as u64 {
            return true;
        }
        match fs::read(&installed) {
            Ok(bytes) => bytes != EMBED_APO_DLL,
            Err(_) => true,
        }
    }
    #[cfg(not(goat_has_embedded_win_apo))]
    {
        false
    }
}

/// Register the standalone executable with desktop shells before creating any windows.
#[cfg(target_os = "linux")]
pub fn install_linux_desktop_entry(app_id: &str) -> std::io::Result<()> {
    use std::env;
    use std::process::{Command, Stdio};

    let data_home = env::var_os("XDG_DATA_HOME")
        .map(PathBuf::from)
        .filter(|path| path.is_absolute())
        .or_else(|| env::var_os("HOME").map(|home| PathBuf::from(home).join(".local/share")))
        .ok_or_else(|| std::io::Error::other("User data directory not found"))?;
    let executable = env::current_exe()?;
    let executable = executable.to_str().filter(|path| !path.contains(['\n', '\r']))
        .ok_or_else(|| std::io::Error::other("Executable path cannot be represented in a desktop entry"))?;
    // Exec quoting has a second level of backslash escaping in the desktop file itself.
    let mut exec = String::new();
    for ch in executable.chars() {
        match ch {
            '%' => exec.push_str("%%"),
            '\\' => exec.push_str(r"\\\\"),
            '"' | '$' | '`' => {
                exec.push_str(r"\\");
                exec.push(ch);
            }
            _ => exec.push(ch),
        }
    }
    let hicolor = data_home.join("icons/hicolor");
    let icon_128 = write_if_changed(
        &hicolor.join(format!("128x128/apps/{app_id}.png")),
        include_bytes!("../icons/128x128.png"),
    )?;
    let icon_256 = write_if_changed(
        &hicolor.join(format!("256x256/apps/{app_id}.png")),
        include_bytes!("../icons/icon.png"),
    )?;
    let entry = format!(
        "[Desktop Entry]\nType=Application\nName=GOAT Equalizer\nExec=\"{exec}\"\nIcon={app_id}\nStartupWMClass={app_id}\nTerminal=false\nCategories=AudioVideo;Audio;Mixer;\n"
    );
    let entry_changed = write_if_changed(
        &data_home.join(format!("applications/{app_id}.desktop")),
        entry.as_bytes(),
    )?;
    if icon_128 || icon_256 || entry_changed {
        std::thread::spawn(move || {
            if icon_128 || icon_256 {
                let _ = Command::new("gtk-update-icon-cache")
                    .args(["--ignore-theme-index", "--force"])
                    .arg(hicolor)
                    .stdout(Stdio::null())
                    .stderr(Stdio::null())
                    .status();
            }
            let _ = Command::new("kbuildsycoca6")
                .stdout(Stdio::null())
                .stderr(Stdio::null())
                .status();
        });
    }
    Ok(())
}

/// On Linux: extracts embedded `goat-pipewire-daemon` (or locates a local build/PATH binary)
/// and spawns it automatically without root privileges.
#[cfg(target_os = "linux")]
pub fn ensure_linux_pipewire_daemon_running(data_dir: &Path) -> Option<std::process::Child> {
    use std::os::unix::fs::PermissionsExt;
    use std::process::{Command, Stdio};

    let mut daemon_path: Option<PathBuf> = None;

    #[cfg(goat_has_embedded_pw)]
    {
        let rt = data_dir.join("runtime").join("goat-pipewire-daemon");
        if write_if_changed(&rt, EMBED_PW_DAEMON).is_ok() {
            let _ = fs::set_permissions(&rt, fs::Permissions::from_mode(0o755));
            daemon_path = Some(rt);
        }
    }

    if daemon_path.is_none() {
        let mut candidates = Vec::new();
        if let Ok(exe) = std::env::current_exe()
            && let Some(dir) = exe.parent()
        {
            candidates.push(dir.join("goat-pipewire-daemon"));
            if let Some(root) = dir.parent().and_then(|p| p.parent()) {
                candidates.push(root.join("build").join("goat-pipewire-daemon"));
            }
        }
        if let Ok(cwd) = std::env::current_dir() {
            candidates.push(cwd.join("build").join("goat-pipewire-daemon"));
        }
        daemon_path = candidates.into_iter().find(|p| p.is_file());
    }

    let bin = daemon_path?;
    Command::new(bin)
        .arg("--watch-parent")
        .stdin(Stdio::piped())
        .stdout(Stdio::null())
        .spawn()
        .inspect_err(|err| eprintln!("Failed to launch GOAT PipeWire daemon: {err}"))
        .ok()
}
