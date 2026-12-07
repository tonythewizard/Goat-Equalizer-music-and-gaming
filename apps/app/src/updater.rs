//! Automatic update checker & 1-click installer via GitHub Releases (Windows & Linux).

use serde::{Deserialize, Serialize};
use std::env;
use std::fs::{self, File};
use std::io::{Read, Write};
use std::path::PathBuf;
use std::process::Command;
use std::time::Duration;

pub const CURRENT_VERSION: &str = env!("CARGO_PKG_VERSION");

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct UpdateInfo {
    pub current_version: String,
    pub latest_version: String,
    pub update_available: bool,
    pub release_notes: String,
    pub release_url: String,
    pub asset_name: Option<String>,
    pub download_url: Option<String>,
    pub asset_size_bytes: Option<u64>,
    pub status_message: String,
}

#[derive(Debug, Deserialize)]
struct GhAsset {
    name: String,
    browser_download_url: String,
    size: u64,
}

#[derive(Debug, Deserialize)]
struct GhRelease {
    tag_name: String,
    html_url: String,
    body: Option<String>,
    assets: Vec<GhAsset>,
}

fn parse_semver(tag: &str) -> (u64, u64, u64) {
    let clean = tag.trim().trim_start_matches(['v', 'V']);
    let core = clean.split(['-', '+']).next().unwrap_or(clean);
    let mut parts = core.split('.');
    let maj = parts.next().and_then(|s| s.parse().ok()).unwrap_or(0);
    let min = parts.next().and_then(|s| s.parse().ok()).unwrap_or(0);
    let pat = parts.next().and_then(|s| s.parse().ok()).unwrap_or(0);
    (maj, min, pat)
}

fn pick_platform_asset(assets: &[GhAsset]) -> Option<&GhAsset> {
    #[cfg(target_os = "windows")]
    let priorities = [".msi", "-setup.exe", ".exe", ".zip"];
    #[cfg(not(target_os = "windows"))]
    let priorities = [".appimage", ".deb", ".rpm", ".tar.gz"];

    for ext in priorities {
        if let Some(found) = assets
            .iter()
            .find(|a| a.name.to_lowercase().ends_with(ext))
        {
            return Some(found);
        }
    }
    None
}

fn build_client() -> Result<reqwest::blocking::Client, String> {
    reqwest::blocking::Client::builder()
        .user_agent(format!("GOAT-Equalizer/{CURRENT_VERSION}"))
        .timeout(Duration::from_secs(15))
        .build()
        .map_err(|e| format!("HTTP client error: {e}"))
}

pub fn check_for_updates(repo: &str) -> Result<UpdateInfo, String> {
    let repo_clean = repo.trim().trim_matches('/');
    if repo_clean.is_empty() || !repo_clean.contains('/') {
        return Err("Repository format must be 'owner/repo'".into());
    }

    let api_url = format!("https://api.github.com/repos/{repo_clean}/releases/latest");
    let client = build_client()?;
    let resp = client
        .get(&api_url)
        .header("Accept", "application/vnd.github+json")
        .send()
        .map_err(|e| format!("Network error: {e}"))?;
    let status = resp.status();

    if status.as_u16() == 404 {
        return Ok(UpdateInfo {
            current_version: CURRENT_VERSION.to_string(),
            latest_version: CURRENT_VERSION.to_string(),
            update_available: false,
            release_notes: String::new(),
            release_url: format!("https://github.com/{repo_clean}/releases"),
            asset_name: None,
            download_url: None,
            asset_size_bytes: None,
            status_message: "no_release_or_private".to_string(),
        });
    }

    if !status.is_success() {
        return Err(format!("GitHub API HTTP {}", status.as_u16()));
    }

    let release: GhRelease = resp
        .json()
        .map_err(|e| format!("Invalid release JSON: {e}"))?;

    let latest_clean = release.tag_name.trim().trim_start_matches(['v', 'V']).to_string();
    let update_available = parse_semver(&latest_clean) > parse_semver(CURRENT_VERSION);
    let chosen = pick_platform_asset(&release.assets);
    let download_url = chosen.map(|a| a.browser_download_url.clone());

    Ok(UpdateInfo {
        current_version: CURRENT_VERSION.to_string(),
        latest_version: latest_clean,
        update_available,
        release_notes: release.body.unwrap_or_default(),
        release_url: release.html_url,
        asset_name: chosen.map(|a| a.name.clone()),
        download_url,
        asset_size_bytes: chosen.map(|a| a.size),
        status_message: if update_available {
            "update_available".to_string()
        } else {
            "up_to_date".to_string()
        },
    })
}

pub fn download_and_launch_installer<F>(
    download_url: &str,
    asset_name: &str,
    mut on_progress: F,
) -> Result<PathBuf, String>
where
    F: FnMut(u8),
{
    let client = reqwest::blocking::Client::builder()
        .user_agent(format!("GOAT-Equalizer/{CURRENT_VERSION}"))
        .timeout(Duration::from_secs(300))
        .build()
        .map_err(|e| format!("HTTP client error: {e}"))?;

    let mut resp = client
        .get(download_url)
        .send()
        .map_err(|e| format!("Download failed: {e}"))?;
    if !resp.status().is_success() {
        return Err(format!("Download HTTP {}", resp.status().as_u16()));
    }

    let total = resp.content_length().unwrap_or(0);
    let temp_dir = env::temp_dir().join("GoatEqualizerUpdate");
    fs::create_dir_all(&temp_dir).map_err(|e| format!("Temp dir error: {e}"))?;

    let safe_name: String = asset_name
        .chars()
        .filter(|c| c.is_ascii_alphanumeric() || matches!(c, '.' | '-' | '_'))
        .collect();
    let dest = temp_dir.join(if safe_name.is_empty() {
        "goat-equalizer-update.bin"
    } else {
        &safe_name
    });

    let mut file = File::create(&dest).map_err(|e| format!("Cannot create installer file: {e}"))?;
    let mut buf = [0u8; 32768];
    let mut downloaded: u64 = 0;
    let mut last_pct: u8 = 0;
    on_progress(0);

    loop {
        let n = resp
            .read(&mut buf)
            .map_err(|e| format!("Read stream error: {e}"))?;
        if n == 0 {
            break;
        }
        file.write_all(&buf[..n])
            .map_err(|e| format!("Write error: {e}"))?;
        downloaded += n as u64;
        if let Some(pct_u64) = (downloaded * 100).checked_div(total) {
            let pct = pct_u64.min(100) as u8;
            if pct != last_pct {
                last_pct = pct;
                on_progress(pct);
            }
        }
    }
    file.flush().map_err(|e| format!("Flush error: {e}"))?;
    drop(file);
    on_progress(100);

    launch_installer(&dest)?;
    Ok(dest)
}

fn launch_installer(path: &PathBuf) -> Result<(), String> {
    let lower = path
        .file_name()
        .and_then(|s| s.to_str())
        .unwrap_or("")
        .to_lowercase();

    #[cfg(target_os = "windows")]
    {
        if lower.ends_with(".msi") {
            Command::new("msiexec")
                .args(["/i", &path.to_string_lossy()])
                .spawn()
                .map_err(|e| format!("Failed launching msiexec: {e}"))?;
        } else if lower.ends_with(".exe") {
            Command::new(path)
                .spawn()
                .map_err(|e| format!("Failed launching installer: {e}"))?;
        } else {
            Command::new("explorer")
                .arg(path)
                .spawn()
                .map_err(|e| format!("Failed opening downloaded file: {e}"))?;
        }
        Ok(())
    }

    #[cfg(not(target_os = "windows"))]
    {
        use std::os::unix::fs::PermissionsExt;
        if lower.ends_with(".appimage") {
            let _ = fs::set_permissions(path, fs::Permissions::from_mode(0o755));
            Command::new(path)
                .spawn()
                .map_err(|e| format!("Failed launching AppImage: {e}"))?;
        } else {
            Command::new("xdg-open")
                .arg(path)
                .spawn()
                .map_err(|e| format!("Failed opening package: {e}"))?;
        }
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn semver_ordering_works() {
        assert!(parse_semver("v0.2.0") > parse_semver("0.1.0"));
        assert!(parse_semver("1.0.0") > parse_semver("0.9.9"));
        assert_eq!(parse_semver("v0.1.0-rc1"), (0, 1, 0));
    }
}
