//! `tests/c/queue_test.c`: a C program uses the queue and the frame pool
//! through `include/` only, linked against the static library, the way
//! app_server's bridge does.

use std::{env, path::PathBuf, process::Command as Process};

#[test]
fn c_program_drives_the_queue_through_the_headers() {
    let manifest = PathBuf::from(env!("CARGO_MANIFEST_DIR"));
    // `cargo test` builds the library as an rlib only, so build the static
    // library app_server links, in a target directory of its own.
    let target_dir = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("staticlib");
    let status = Process::new(env!("CARGO"))
        .args(["build", "--locked", "--lib", "--manifest-path"])
        .arg(manifest.join("Cargo.toml"))
        .arg("--target-dir")
        .arg(&target_dir)
        .status()
        .expect("cannot run cargo");
    assert!(status.success(), "building the static library failed");
    let lib = target_dir.join("debug/libsmithay_koan.a");
    let out = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("koan-queue-test");
    let cc = env::var("CC").unwrap_or_else(|_| "cc".into());
    let status = Process::new(&cc)
        .args([
            "-std=c11",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-D_GNU_SOURCE",
            "-I",
        ])
        .arg(manifest.join("../../include"))
        .arg(manifest.join("tests/c/queue_test.c"))
        .arg(&lib)
        .args([
            "-lpixman-1",
            "-lxkbcommon",
            "-lpthread",
            "-ldl",
            "-lm",
            "-lrt",
            "-lutil",
            "-o",
        ])
        .arg(&out)
        .status()
        .unwrap_or_else(|err| panic!("cannot run {cc}: {err}"));
    assert!(status.success(), "{cc} failed on tests/c/queue_test.c");
    let output = Process::new(&out).output().unwrap();
    let stderr = String::from_utf8_lossy(&output.stderr);
    assert!(output.status.success(), "queue_test failed:\n{stderr}");
}
