use std::path::PathBuf;

fn main() {
    println!("cargo::rustc-check-cfg=cfg(goat_has_embedded_win_apo)");
    println!("cargo::rustc-check-cfg=cfg(goat_has_embedded_pw)");

    let manifest_dir = PathBuf::from(std::env::var("CARGO_MANIFEST_DIR").unwrap());
    let root = manifest_dir.parent().unwrap().parent().unwrap();
    let cmake_build = root.join("build");

    #[cfg(target_os = "windows")]
    {
        let dll = cmake_build.join("GoatEqualizerAPO.dll");
        let ctl = cmake_build.join("goat-apo-ctl.exe");
        println!("cargo:rerun-if-changed={}", dll.display());
        println!("cargo:rerun-if-changed={}", ctl.display());

        if dll.is_file() && ctl.is_file() {
            println!("cargo:rustc-cfg=goat_has_embedded_win_apo");
            println!("cargo:rustc-env=GOAT_EMBED_APO_DLL={}", dll.display());
            println!("cargo:rustc-env=GOAT_EMBED_APO_CTL={}", ctl.display());
        }
    }

    #[cfg(target_os = "linux")]
    {
        let pw = cmake_build.join("goat-pipewire-daemon");
        println!("cargo:rerun-if-changed={}", pw.display());
        if pw.is_file() {
            println!("cargo:rustc-cfg=goat_has_embedded_pw");
            println!("cargo:rustc-env=GOAT_EMBED_PW_DAEMON={}", pw.display());
        }
    }

    tauri_build::build()
}
