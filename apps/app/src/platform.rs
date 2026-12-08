//! Cross-platform OS utilities (system language detection, autostart at boot, hidden process launch, single-instance).

#[cfg(not(target_os = "windows"))]
use std::env;
use std::ffi::OsStr;
use std::process::Command;

/// Creates a `Command` that NEVER flashes a console/terminal window on Windows.
pub fn hidden_command<S: AsRef<OsStr>>(program: S) -> Command {
    let cmd = Command::new(program);
    #[cfg(target_os = "windows")]
    {
        use std::os::windows::process::CommandExt;
        let mut cmd = cmd;
        const CREATE_NO_WINDOW: u32 = 0x0800_0000;
        cmd.creation_flags(CREATE_NO_WINDOW);
        cmd
    }
    #[cfg(not(target_os = "windows"))]
    cmd
}

/// Runs an executable elevated (UAC `runas`) completely hidden on Windows via Win32 `ShellExecuteExW`
/// — zero PowerShell, zero console window flash!
#[cfg(target_os = "windows")]
pub fn run_elevated_hidden(exe: &std::path::Path, args: &str) -> Result<(), String> {
    use std::ffi::c_void;
    use std::os::windows::ffi::OsStrExt;

    const SEE_MASK_NOCLOSEPROCESS: u32 = 0x0000_0040;
    const SEE_MASK_NOASYNC: u32 = 0x0000_0100;
    const SW_HIDE: i32 = 0;
    const WAIT_OBJECT_0: u32 = 0;

    #[repr(C)]
    struct ShellExecuteInfoW {
        cb_size: u32,
        f_mask: u32,
        hwnd: isize,
        lp_verb: *const u16,
        lp_file: *const u16,
        lp_parameters: *const u16,
        lp_directory: *const u16,
        n_show: i32,
        h_inst_app: isize,
        lp_id_list: *mut c_void,
        lp_class: *const u16,
        hkey_class: isize,
        dw_hot_key: u32,
        h_icon_or_monitor: isize,
        h_process: isize,
    }

    #[link(name = "shell32")]
    unsafe extern "system" {
        fn ShellExecuteExW(p_exec_info: *mut ShellExecuteInfoW) -> i32;
    }
    unsafe extern "system" {
        fn WaitForSingleObject(h_handle: isize, dw_milliseconds: u32) -> u32;
        fn GetExitCodeProcess(h_process: isize, lp_exit_code: *mut u32) -> i32;
        fn CloseHandle(h_object: isize) -> i32;
    }

    fn to_wide(s: &OsStr) -> Vec<u16> {
        s.encode_wide().chain(std::iter::once(0)).collect()
    }

    let verb = to_wide(OsStr::new("runas"));
    let file = to_wide(exe.as_os_str());
    let params = to_wide(OsStr::new(args));

    let mut sei = ShellExecuteInfoW {
        cb_size: std::mem::size_of::<ShellExecuteInfoW>() as u32,
        f_mask: SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC,
        hwnd: 0,
        lp_verb: verb.as_ptr(),
        lp_file: file.as_ptr(),
        lp_parameters: params.as_ptr(),
        lp_directory: std::ptr::null(),
        n_show: SW_HIDE,
        h_inst_app: 0,
        lp_id_list: std::ptr::null_mut(),
        lp_class: std::ptr::null(),
        hkey_class: 0,
        dw_hot_key: 0,
        h_icon_or_monitor: 0,
        h_process: 0,
    };

    let ok = unsafe { ShellExecuteExW(&mut sei) };
    if ok == 0 {
        return Err("Auto-APO elevation cancelled or failed".into());
    }

    let mut exit_code: u32 = 0;
    if sei.h_process != 0 {
        let wait_rc = unsafe { WaitForSingleObject(sei.h_process, 60_000) };
        if wait_rc == WAIT_OBJECT_0 {
            let _ = unsafe { GetExitCodeProcess(sei.h_process, &mut exit_code) };
        }
        unsafe { CloseHandle(sei.h_process) };
    }

    if exit_code == 0 {
        Ok(())
    } else {
        Err(format!("Auto-APO helper exited with code {exit_code}"))
    }
}

/// Ensures only one instance of GOAT Equalizer runs per user session on Windows.
/// If another instance is already open (even hidden in system tray), focuses it and returns `None`.
#[cfg(target_os = "windows")]
pub struct SingleInstanceGuard(isize);

#[cfg(target_os = "windows")]
impl Drop for SingleInstanceGuard {
    fn drop(&mut self) {
        unsafe extern "system" {
            fn CloseHandle(h_object: isize) -> i32;
        }
        if self.0 != 0 {
            unsafe { CloseHandle(self.0) };
        }
    }
}

#[cfg(target_os = "windows")]
pub fn acquire_single_instance() -> Option<SingleInstanceGuard> {
    use std::ffi::c_void;
    use std::os::windows::ffi::OsStrExt;

    const ERROR_ALREADY_EXISTS: u32 = 183;
    const SW_SHOW: i32 = 5;
    const SW_RESTORE: i32 = 9;

    unsafe extern "system" {
        fn CreateMutexW(
            lp_mutex_attributes: *mut c_void,
            b_initial_owner: i32,
            lp_name: *const u16,
        ) -> isize;
        fn GetLastError() -> u32;
        fn CloseHandle(h_object: isize) -> i32;
        fn FindWindowW(lp_class_name: *const u16, lp_window_name: *const u16) -> isize;
        fn ShowWindow(h_wnd: isize, n_cmd_show: i32) -> i32;
        fn SetForegroundWindow(h_wnd: isize) -> i32;
    }

    let mutex_name: Vec<u16> = OsStr::new("Local\\GoatEqualizerSingleInstanceMutex")
        .encode_wide()
        .chain(std::iter::once(0))
        .collect();
    let handle = unsafe { CreateMutexW(std::ptr::null_mut(), 0, mutex_name.as_ptr()) };
    if handle == 0 {
        return Some(SingleInstanceGuard(0));
    }
    if unsafe { GetLastError() } == ERROR_ALREADY_EXISTS {
        unsafe { CloseHandle(handle) };
        let title: Vec<u16> = OsStr::new("GOAT Equalizer")
            .encode_wide()
            .chain(std::iter::once(0))
            .collect();
        let hwnd = unsafe { FindWindowW(std::ptr::null(), title.as_ptr()) };
        if hwnd != 0 {
            unsafe {
                ShowWindow(hwnd, SW_SHOW);
                ShowWindow(hwnd, SW_RESTORE);
                SetForegroundWindow(hwnd);
            }
        }
        return None;
    }
    Some(SingleInstanceGuard(handle))
}

fn map_locale_prefix(locale: &str) -> &'static str {
    let low = locale.trim().to_lowercase();
    if low.starts_with("it") {
        "it"
    } else if low.starts_with("es") {
        "es"
    } else if low.starts_with("fr") {
        "fr"
    } else if low.starts_with("de") {
        "de"
    } else if low.starts_with("zh") {
        "zh"
    } else {
        "en"
    }
}

/// Detects system UI language across IT, EN, ES, FR, DE, ZH — falls back to `"en"`.
pub fn detect_system_language() -> &'static str {
    #[cfg(target_os = "windows")]
    {
        unsafe extern "system" {
            fn GetUserDefaultLocaleName(lp_locale_name: *mut u16, cch_locale_name: i32) -> i32;
        }
        let mut buf = [0u16; 85];
        let len = unsafe { GetUserDefaultLocaleName(buf.as_mut_ptr(), buf.len() as i32) };
        if len > 1 {
            let locale = String::from_utf16_lossy(&buf[..(len as usize - 1)]);
            return map_locale_prefix(&locale);
        }
        "en"
    }
    #[cfg(not(target_os = "windows"))]
    {
        for key in ["LC_ALL", "LC_MESSAGES", "LANG"] {
            if let Ok(val) = env::var(key) {
                let low = val.trim().to_lowercase();
                if low.is_empty() || low == "c" || low == "posix" {
                    continue;
                }
                return map_locale_prefix(&low);
            }
        }
        "en"
    }
}

pub fn resolve_language(pref: &str) -> &'static str {
    match pref.trim().to_lowercase().as_str() {
        "it" => "it",
        "en" => "en",
        "es" => "es",
        "fr" => "fr",
        "de" => "de",
        "zh" => "zh",
        _ => detect_system_language(),
    }
}

#[cfg(target_os = "windows")]
mod win_autostart {
    use std::env;
    use std::ffi::OsStr;
    use std::os::windows::ffi::OsStrExt;

    #[allow(clippy::upper_case_acronyms)]
    type HKEY = isize;
    const HKEY_CURRENT_USER: HKEY = -2147483647i32 as isize;
    const KEY_READ: u32 = 0x20019;
    const KEY_SET_VALUE: u32 = 0x0002;
    const REG_SZ: u32 = 1;
    const ERROR_SUCCESS: u32 = 0;

    unsafe extern "system" {
        fn RegOpenKeyExW(
            h_key: HKEY,
            lp_sub_key: *const u16,
            ul_options: u32,
            sam_desired: u32,
            phk_result: *mut HKEY,
        ) -> u32;
        fn RegQueryValueExW(
            h_key: HKEY,
            lp_value_name: *const u16,
            lp_reserved: *mut u32,
            lp_type: *mut u32,
            lp_data: *mut u8,
            lpcb_data: *mut u32,
        ) -> u32;
        fn RegSetValueExW(
            h_key: HKEY,
            lp_value_name: *const u16,
            reserved: u32,
            dw_type: u32,
            lp_data: *const u8,
            cb_data: u32,
        ) -> u32;
        fn RegDeleteValueW(h_key: HKEY, lp_value_name: *const u16) -> u32;
        fn RegCloseKey(h_key: HKEY) -> u32;
    }

    fn to_wide(s: &str) -> Vec<u16> {
        OsStr::new(s).encode_wide().chain(std::iter::once(0)).collect()
    }

    const RUN_KEY: &str = "Software\\Microsoft\\Windows\\CurrentVersion\\Run";
    const VALUE_NAME: &str = "GoatEqualizer";

    pub fn is_enabled() -> bool {
        let sub = to_wide(RUN_KEY);
        let val = to_wide(VALUE_NAME);
        let mut hkey: HKEY = 0;
        let rc = unsafe { RegOpenKeyExW(HKEY_CURRENT_USER, sub.as_ptr(), 0, KEY_READ, &mut hkey) };
        if rc != ERROR_SUCCESS {
            return false;
        }
        let mut reg_type: u32 = 0;
        let mut cb: u32 = 0;
        let q = unsafe {
            RegQueryValueExW(
                hkey,
                val.as_ptr(),
                std::ptr::null_mut(),
                &mut reg_type,
                std::ptr::null_mut(),
                &mut cb,
            )
        };
        unsafe { RegCloseKey(hkey) };
        q == ERROR_SUCCESS && cb > 0
    }

    pub fn set_enabled(enable: bool) -> Result<bool, String> {
        let sub = to_wide(RUN_KEY);
        let val = to_wide(VALUE_NAME);
        let mut hkey: HKEY = 0;
        let rc = unsafe {
            RegOpenKeyExW(
                HKEY_CURRENT_USER,
                sub.as_ptr(),
                0,
                KEY_SET_VALUE,
                &mut hkey,
            )
        };
        if rc != ERROR_SUCCESS {
            return Err(format!("Registry open failed (code {rc})"));
        }

        let res = if enable {
            let exe = env::current_exe().map_err(|e| format!("current_exe failed: {e}"))?;
            let cmd = format!("\"{}\" --minimized", exe.display());
            let data = to_wide(&cmd);
            let bytes = (data.len() * 2) as u32;
            let st = unsafe {
                RegSetValueExW(
                    hkey,
                    val.as_ptr(),
                    0,
                    REG_SZ,
                    data.as_ptr() as *const u8,
                    bytes,
                )
            };
            if st == ERROR_SUCCESS {
                Ok(true)
            } else {
                Err(format!("RegSetValueExW failed (code {st})"))
            }
        } else {
            let _ = unsafe { RegDeleteValueW(hkey, val.as_ptr()) };
            Ok(false)
        };

        unsafe { RegCloseKey(hkey) };
        res
    }
}

#[cfg(not(target_os = "windows"))]
mod linux_autostart {
    use std::env;
    use std::fs;
    use std::path::PathBuf;

    fn entry_path() -> Result<PathBuf, String> {
        let config = env::var_os("XDG_CONFIG_HOME")
            .map(PathBuf::from)
            .or_else(|| env::var_os("HOME").map(|h| PathBuf::from(h).join(".config")))
            .ok_or_else(|| "User config directory not found".to_string())?;
        Ok(config.join("autostart").join("goat-equalizer.desktop"))
    }

    pub fn is_enabled() -> bool {
        entry_path().map(|p| p.exists()).unwrap_or(false)
    }

    pub fn set_enabled(enable: bool) -> Result<bool, String> {
        let path = entry_path()?;
        if !enable {
            if path.exists() {
                fs::remove_file(&path).map_err(|e| format!("Failed removing autostart entry: {e}"))?;
            }
            return Ok(false);
        }
        if let Some(parent) = path.parent() {
            fs::create_dir_all(parent).map_err(|e| format!("Failed creating autostart dir: {e}"))?;
        }
        let exe = env::current_exe().map_err(|e| format!("current_exe failed: {e}"))?;
        let content = format!(
            "[Desktop Entry]\nType=Application\nName=GOAT Equalizer\nComment=System-wide Equalizer, Compressor & Limiter\nExec=\"{}\" --minimized\nTerminal=false\nX-GNOME-Autostart-enabled=true\n",
            exe.display()
        );
        fs::write(&path, content).map_err(|e| format!("Failed writing autostart entry: {e}"))?;
        Ok(true)
    }
}

pub fn is_autostart_enabled() -> bool {
    #[cfg(target_os = "windows")]
    {
        win_autostart::is_enabled()
    }
    #[cfg(not(target_os = "windows"))]
    {
        linux_autostart::is_enabled()
    }
}

pub fn set_autostart_enabled(enable: bool) -> Result<bool, String> {
    #[cfg(target_os = "windows")]
    {
        win_autostart::set_enabled(enable)
    }
    #[cfg(not(target_os = "windows"))]
    {
        linux_autostart::set_enabled(enable)
    }
}

/// Opens a native OS "Save As .txt" file dialog and writes `content` to the chosen path.
/// Returns `Ok(Some(path_string))` if saved, or `Ok(None)` if the user cancelled.
pub fn save_txt_with_dialog(default_filename: &str, content: &str) -> Result<Option<String>, String> {
    let safe_base: String = default_filename
        .chars()
        .map(|c| {
            if c.is_ascii_alphanumeric() || matches!(c, ' ' | '-' | '_' | '.') {
                c
            } else {
                '_'
            }
        })
        .collect();
    let trimmed = safe_base.trim().trim_matches('.');
    let fname = if trimmed.is_empty() {
        "goat_preset.txt".to_string()
    } else if trimmed.to_ascii_lowercase().ends_with(".txt") {
        trimmed.to_string()
    } else {
        format!("{trimmed}.txt")
    };

    #[cfg(target_os = "windows")]
    {
        use std::ffi::{OsStr, c_void};
        use std::os::windows::ffi::OsStrExt;

        const OFN_OVERWRITEPROMPT: u32 = 0x0000_0002;
        const OFN_NOCHANGEDIR: u32 = 0x0000_0008;
        const OFN_PATHMUSTEXIST: u32 = 0x0000_0800;

        #[repr(C)]
        struct OpenFileNameW {
            l_struct_size: u32,
            hwnd_owner: isize,
            h_instance: isize,
            lpstr_filter: *const u16,
            lpstr_custom_filter: *mut u16,
            n_max_cust_filter: u32,
            n_filter_index: u32,
            lpstr_file: *mut u16,
            n_max_file: u32,
            lpstr_file_title: *mut u16,
            n_max_file_title: u32,
            lpstr_initial_dir: *const u16,
            lpstr_title: *const u16,
            flags: u32,
            n_file_offset: u16,
            n_file_extension: u16,
            lpstr_def_ext: *const u16,
            l_cust_data: isize,
            lpfn_hook: *mut c_void,
            lp_template_name: *const u16,
            pv_reserved: *mut c_void,
            dw_reserved: u32,
            flags_ex: u32,
        }

        #[link(name = "comdlg32")]
        unsafe extern "system" {
            fn GetSaveFileNameW(lpofn: *mut OpenFileNameW) -> i32;
        }

        let mut file_buf = vec![0u16; 1024];
        let encoded_name: Vec<u16> = OsStr::new(&fname).encode_wide().collect();
        let copy_len = encoded_name.len().min(file_buf.len() - 1);
        file_buf[..copy_len].copy_from_slice(&encoded_name[..copy_len]);

        let filter: Vec<u16> = "Equalizer APO / AutoEQ (*.txt)\0*.txt\0All Files (*.*)\0*.*\0\0"
            .encode_utf16()
            .collect();
        let def_ext: Vec<u16> = "txt\0".encode_utf16().collect();
        let title: Vec<u16> = "GOAT Equalizer — Export Preset (.txt)\0"
            .encode_utf16()
            .collect();

        let mut ofn = OpenFileNameW {
            l_struct_size: std::mem::size_of::<OpenFileNameW>() as u32,
            hwnd_owner: 0,
            h_instance: 0,
            lpstr_filter: filter.as_ptr(),
            lpstr_custom_filter: std::ptr::null_mut(),
            n_max_cust_filter: 0,
            n_filter_index: 1,
            lpstr_file: file_buf.as_mut_ptr(),
            n_max_file: file_buf.len() as u32,
            lpstr_file_title: std::ptr::null_mut(),
            n_max_file_title: 0,
            lpstr_initial_dir: std::ptr::null(),
            lpstr_title: title.as_ptr(),
            flags: OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR,
            n_file_offset: 0,
            n_file_extension: 0,
            lpstr_def_ext: def_ext.as_ptr(),
            l_cust_data: 0,
            lpfn_hook: std::ptr::null_mut(),
            lp_template_name: std::ptr::null(),
            pv_reserved: std::ptr::null_mut(),
            dw_reserved: 0,
            flags_ex: 0,
        };

        let ok = unsafe { GetSaveFileNameW(&mut ofn) };
        if ok == 0 {
            return Ok(None);
        }
        let end = file_buf.iter().position(|&c| c == 0).unwrap_or(file_buf.len());
        let chosen = String::from_utf16_lossy(&file_buf[..end]);
        std::fs::write(&chosen, content)
            .map_err(|e| format!("Failed writing exported .txt: {e}"))?;
        Ok(Some(chosen))
    }

    #[cfg(not(target_os = "windows"))]
    {
        use std::path::PathBuf;
        let home = env::var_os("HOME")
            .map(PathBuf::from)
            .unwrap_or_else(|| PathBuf::from("."));
        let default_path = home.join("Downloads").join(&fname);

        if let Ok(out) = hidden_command("zenity")
            .args([
                "--file-selection",
                "--save",
                "--confirm-overwrite",
                &format!("--filename={}", default_path.display()),
                "--file-filter=EQ Preset (*.txt) | *.txt",
            ])
            .output()
        {
            if out.status.success() {
                let chosen = String::from_utf8_lossy(&out.stdout).trim().to_string();
                if !chosen.is_empty() {
                    std::fs::write(&chosen, content)
                        .map_err(|e| format!("Failed writing exported .txt: {e}"))?;
                    return Ok(Some(chosen));
                }
                return Ok(None);
            }
            if out.status.code() == Some(1) {
                return Ok(None);
            }
        }

        if let Some(parent) = default_path.parent() {
            let _ = std::fs::create_dir_all(parent);
        }
        std::fs::write(&default_path, content)
            .map_err(|e| format!("Failed writing exported .txt: {e}"))?;
        Ok(Some(default_path.display().to_string()))
    }
}
