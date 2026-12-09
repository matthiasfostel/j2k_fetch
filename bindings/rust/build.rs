// Builds the C++ library with CMake (from the repository this crate lives in)
// and links it statically, with libcurl and the C++ runtime from the system.
//
// Environment:
//   J2K_FETCH_BUILD_DIR  use an existing CMake build instead (it must have
//                        built the j2kfetch_c_static target)
//   J2K_FETCH_CMAKE      the cmake program (default: cmake)
use std::env;
use std::path::{Path, PathBuf};
use std::process::Command;

fn run(cmd: &mut Command) {
    let status = cmd.status().unwrap_or_else(|e| panic!("failed to run {:?}: {}", cmd, e));
    if !status.success() {
        panic!("{:?} failed with {}", cmd, status);
    }
}

fn main() {
    let manifest = PathBuf::from(env::var("CARGO_MANIFEST_DIR").unwrap());
    let root = manifest.join("..").join("..").canonicalize().expect("repository root");
    println!("cargo:rerun-if-env-changed=J2K_FETCH_BUILD_DIR");
    println!("cargo:rerun-if-env-changed=J2K_FETCH_CMAKE");

    let build_dir = match env::var_os("J2K_FETCH_BUILD_DIR") {
        Some(dir) => PathBuf::from(dir),
        None => {
            for dir in ["src", "include", "tools"] {
                println!("cargo:rerun-if-changed={}", root.join(dir).display());
            }
            println!("cargo:rerun-if-changed={}", root.join("CMakeLists.txt").display());
            let dir = PathBuf::from(env::var("OUT_DIR").unwrap()).join("cmake-build");
            let cmake = env::var("J2K_FETCH_CMAKE").unwrap_or_else(|_| "cmake".into());
            if !root.join("third_party/OpenHTJ2K/CMakeLists.txt").exists() {
                panic!("third_party/OpenHTJ2K is empty: run git submodule update --init");
            }
            run(Command::new(&cmake)
                .arg("-S").arg(&root)
                .arg("-B").arg(&dir)
                .arg("-DCMAKE_BUILD_TYPE=Release")
                .arg("-DJ2KF_BUILD_TESTS=OFF"));
            let jobs = env::var("NUM_JOBS").unwrap_or_else(|_| "4".into());
            run(Command::new(&cmake)
                .arg("--build").arg(&dir)
                .arg("--config").arg("Release")
                .arg("--parallel").arg(jobs)
                .arg("--target").arg("j2kfetch_c_static").arg("j2k_fetch"));
            dir
        }
    };

    let list = build_dir.join("j2kfetch_static_libs.txt");
    let libs = std::fs::read_to_string(&list)
        .unwrap_or_else(|e| panic!("{}: {} (build the j2kfetch_c_static target)", list.display(), e));
    for lib in libs.lines().filter(|l| !l.is_empty()) {
        let path = Path::new(lib);
        let dir = path.parent().unwrap();
        let stem = path.file_stem().unwrap().to_str().unwrap();
        let name = stem.strip_prefix("lib").filter(|_| !cfg!(target_env = "msvc")).unwrap_or(stem);
        println!("cargo:rustc-link-search=native={}", dir.display());
        println!("cargo:rustc-link-lib=static={}", name);
    }
    let target = env::var("TARGET").unwrap();
    if libs.contains("j2k_fetch_http") {
        println!("cargo:rustc-link-lib=dylib={}", if target.contains("msvc") { "libcurl" } else { "curl" });
    }
    if target.contains("apple") {
        println!("cargo:rustc-link-lib=dylib=c++");
    } else if !target.contains("msvc") {
        println!("cargo:rustc-link-lib=dylib=stdc++");
        println!("cargo:rustc-link-lib=dylib=pthread");
    }
    // For the tests: the native tool built alongside, to compare with
    let tool = build_dir.join(if target.contains("windows") { "j2k_fetch.exe" } else { "j2k_fetch" });
    println!("cargo:rustc-env=J2K_FETCH_NATIVE_TOOL={}", tool.display());
    println!("cargo:rustc-env=J2K_FETCH_REPO_ROOT={}", root.display());
}
