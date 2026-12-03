//! The Rust types of the C interface have the layout of `include/*.h`:
//! a C compiler prints `sizeof`, `_Alignof` and `offsetof` of every struct
//! and field (`tests/c/layout.c`), and they are compared with the Rust
//! definitions (`tests/common/layout_table.rs`).

use std::{collections::HashMap, env, path::PathBuf, process::Command as Process};

use smithay_koan::{
    frame,
    queue::{
        Command, CreatePopup, CreateWindow, DestroyWindow, KeyboardFocus, KeyboardKey,
        KeyboardLayout, KeyboardModifiers, KoanList, MovePopup, NativeAction, OutputMode, Payload,
        PointerAxis, PointerButton, PointerMotion, PopupReady, SetBuffer, SetSize, SetTitle,
        SetVisibility, TestFence, TestPlace, TestPointer, ToplevelClose, ToplevelConfigure,
        WindowReady,
    },
};

include!("common/layout_table.rs");

fn c_layout() -> HashMap<String, Vec<usize>> {
    let manifest = PathBuf::from(env!("CARGO_MANIFEST_DIR"));
    let include = manifest.join("../../include");
    let out = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("koan-layout");
    let cc = env::var("CC").unwrap_or_else(|_| "cc".into());
    let status = Process::new(&cc)
        .args(["-std=c11", "-Wall", "-Werror", "-I"])
        .arg(&include)
        .arg(manifest.join("tests/c/layout.c"))
        .arg("-o")
        .arg(&out)
        .status()
        .unwrap_or_else(|err| panic!("cannot run {cc}: {err}"));
    assert!(status.success(), "{cc} failed on tests/c/layout.c");
    let output = Process::new(&out).output().unwrap();
    assert!(output.status.success());
    String::from_utf8(output.stdout)
        .unwrap()
        .lines()
        .map(|line| {
            let mut words = line.split_whitespace();
            let kind = words.next().unwrap();
            let name = words.next().unwrap();
            let values = words.map(|w| w.parse().unwrap()).collect();
            (format!("{kind} {name}"), values)
        })
        .collect()
}

#[test]
fn rust_types_match_the_c_headers() {
    let c = c_layout();
    let mut mismatches = Vec::new();
    for &(c_name, rust_name, size, align, fields) in LAYOUT {
        let key = format!("size {c_name}");
        if c[&key] != [size, align] {
            mismatches.push(format!(
                "{c_name} / {rust_name}: C size, align {:?}, Rust [{size}, {align}]",
                c[&key]
            ));
        }
        for &(field, offset) in fields {
            let key = format!("field {c_name}.{field}");
            if c[&key] != [offset] {
                mismatches.push(format!(
                    "{c_name}.{field}: C offset {:?}, Rust {offset}",
                    c[&key]
                ));
            }
        }
    }
    let payload = [size_of::<Payload>(), align_of::<Payload>()];
    if c["size koan_cmd_payload"] != payload {
        mismatches.push(format!(
            "koan_cmd_payload: C {:?}, Rust {payload:?}",
            c["size koan_cmd_payload"]
        ));
    }
    assert!(mismatches.is_empty(), "{}", mismatches.join("\n"));
}
