use std::path::PathBuf;

fn main() {
    let manifest_dir = PathBuf::from(std::env::var("CARGO_MANIFEST_DIR").unwrap());
    let root = manifest_dir.parent().unwrap().parent().unwrap();

    let dsp_inc = root.join("core").join("dsp").join("include");
    let ipc_inc = root.join("core").join("ipc").join("include");
    let dsp_src = root.join("core").join("dsp").join("src");
    let ipc_src = root.join("core").join("ipc").join("src");

    let sources = [
        dsp_src.join("goat_eq.c"),
        dsp_src.join("goat_neural_warmth.c"),
        dsp_src.join("goat_comp.c"),
        dsp_src.join("goat_limiter.c"),
        dsp_src.join("goat_chain.c"),
        ipc_src.join("goat_ipc.c"),
    ];

    for s in &sources {
        println!("cargo:rerun-if-changed={}", s.display());
    }
    println!("cargo:rerun-if-changed={}", dsp_inc.join("goat_dsp.h").display());
    println!("cargo:rerun-if-changed={}", dsp_src.join("goat_math.h").display());
    println!("cargo:rerun-if-changed={}", ipc_inc.join("goat_ipc.h").display());

    let mut build = cc::Build::new();
    build
        .include(&dsp_inc)
        .include(&ipc_inc)
        .files(&sources)
        .warnings(true);

    if cfg!(target_env = "msvc") {
        build.flag("/std:c11").define("_CRT_SECURE_NO_WARNINGS", None);
    } else {
        build.flag("-std=c11").flag("-O3");
    }

    build.compile("goat_core_c");

    if cfg!(target_os = "linux") {
        println!("cargo:rustc-link-lib=m");
        println!("cargo:rustc-link-lib=rt");
    }
}
