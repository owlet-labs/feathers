// SPDX-License-Identifier: MIT
//
// The Rust mirrors against the C header as a C COMPILER lays it out: a small program includes the real header and prints `offsetof` and `sizeof` of every field, and
// the numbers must equal Rust's. (`layout.rs` checks the same by reading the header text; this one asks the compiler, so the two cannot share a mistake.) The compiler
// is `$CC`, else `cc`, `gcc` or `clang`; with none of them the test fails, saying so.

use core::mem::{offset_of, size_of};
use optin_guest::raw::{Colors, Record, Rgb8, Table};
use std::collections::HashMap;
use std::path::PathBuf;
use std::process::Command;

fn compiler() -> String {
    let mut candidates: Vec<String> = Vec::new();
    if let Ok(cc) = std::env::var("CC") {
        candidates.push(cc);
    }
    candidates.extend(["cc", "gcc", "clang"].map(String::from));
    for c in &candidates {
        if Command::new(c)
            .arg("--version")
            .output()
            .map(|o| o.status.success())
            .unwrap_or(false)
        {
            return c.clone();
        }
    }
    panic!("no C compiler (set CC): tried {candidates:?}");
}

#[test]
#[cfg_attr(
    target_env = "msvc",
    ignore = "the compiler is driven with gcc-style flags; layout.rs checks the same facts from the header text"
)]
fn a_c_compiler_lays_the_structs_out_as_rust_does() {
    let include = PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../../include");
    // (struct, [fields]); each prints "struct.field offset" and "struct size".
    let table: &[(&str, &str, &[&str])] = &[
        ("optin_rgb8", "rgb8", &["red", "green", "blue", "reserved"]),
        (
            "optin_param_mod_display",
            "record",
            &[
                "size",
                "flags",
                "reach_lo",
                "reach_hi",
                "reach_lo_norm",
                "reach_hi_norm",
                "host_control",
                "value_flags",
                "base",
                "live_offset",
                "offset_left",
                "offset_right",
            ],
        ),
        (
            "optin_param_mod_display_colors",
            "colors",
            &["size", "mapped", "modulated", "armed", "left", "right"],
        ),
        (
            "optin_host_param_mod_display",
            "table",
            &[
                "size",
                "ctx",
                "generation",
                "get",
                "get_many",
                "get_colors",
                "assign_click",
                "assign_drag",
                "draws_from_base",
            ],
        ),
    ];
    let mut src = String::from("#include <stddef.h>\n#include <stdio.h>\n#include \"guest/param_mod_display.h\"\nint main(void) {\n");
    for (ty, tag, fields) in table {
        src.push_str(&format!("printf(\"{tag} size %zu\\n\", sizeof({ty}));\n"));
        for f in *fields {
            src.push_str(&format!(
                "printf(\"{tag}.{f} %zu\\n\", offsetof({ty}, {f}));\n"
            ));
        }
    }
    src.push_str("return 0;\n}\n");
    let dir = std::env::temp_dir().join(format!("optin_guest_layout_{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let c = dir.join("layout.c");
    let exe = dir.join(if cfg!(windows) {
        "layout.exe"
    } else {
        "layout"
    });
    std::fs::write(&c, src).unwrap();
    let cc = compiler();
    let built = Command::new(&cc)
        .arg("-std=c99")
        .arg("-I")
        .arg(&include)
        .arg(&c)
        .arg("-o")
        .arg(&exe)
        .output()
        .expect("run the C compiler");
    assert!(
        built.status.success(),
        "{cc} failed: {}",
        String::from_utf8_lossy(&built.stderr)
    );
    let out = Command::new(&exe).output().expect("run the layout program");
    assert!(out.status.success());
    let mut c_says: HashMap<String, usize> = HashMap::new();
    for line in String::from_utf8(out.stdout).unwrap().lines() {
        let (k, v) = line.rsplit_once(' ').unwrap();
        c_says.insert(k.to_string(), v.parse().unwrap());
    }
    let _ = std::fs::remove_dir_all(&dir);

    let mut rust: HashMap<String, usize> = HashMap::new();
    macro_rules! fields {
        ($tag:literal, $ty:ty, $($f:ident),+) => {
            rust.insert(concat!($tag, " size").to_string(), size_of::<$ty>());
            $( rust.insert(concat!($tag, ".", stringify!($f)).to_string(), offset_of!($ty, $f)); )+
        };
    }
    fields!("rgb8", Rgb8, red, green, blue, reserved);
    fields!(
        "record",
        Record,
        size,
        flags,
        reach_lo,
        reach_hi,
        reach_lo_norm,
        reach_hi_norm,
        host_control,
        value_flags,
        base,
        live_offset,
        offset_left,
        offset_right
    );
    fields!("colors", Colors, size, mapped, modulated, armed, left, right);
    fields!(
        "table",
        Table,
        size,
        ctx,
        generation,
        get,
        get_many,
        get_colors,
        assign_click,
        assign_drag,
        draws_from_base
    );
    assert_eq!(c_says.len(), rust.len(), "the same number of facts");
    for (k, v) in &c_says {
        assert_eq!(rust.get(k), Some(v), "{k}");
    }
}


#[test]
#[cfg_attr(
    target_env = "msvc",
    ignore = "the compiler is driven with gcc-style flags"
)]
fn a_c_compiler_lays_the_vst3_vtables_out_as_rust_does() {
    use optin_guest::vst3::{TableSource, TableSourceVtbl, Unknown, UnknownVtbl};
    let include = PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../../include");
    let src = "#include <stddef.h>\n#include <stdio.h>\n#include \"guest/param_mod_display_vst3.h\"\nint main(void) {\n\
printf(\"unknown_vtbl %zu\\n\", sizeof(optin_vst3_unknown_vtbl));\n\
printf(\"unknown %zu\\n\", sizeof(optin_vst3_unknown));\n\
printf(\"source_vtbl %zu\\n\", sizeof(optin_vst3_table_source_vtbl));\n\
printf(\"source %zu\\n\", sizeof(optin_vst3_table_source));\n\
printf(\"get_table %zu\\n\", offsetof(optin_vst3_table_source_vtbl, get_table));\n\
printf(\"release %zu\\n\", offsetof(optin_vst3_unknown_vtbl, release));\n\
return 0;\n}\n";
    let dir = std::env::temp_dir().join(format!("optin_guest_vst3_layout_{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let c = dir.join("layout.c");
    let exe = dir.join(if cfg!(windows) { "layout.exe" } else { "layout" });
    std::fs::write(&c, src).unwrap();
    let cc = compiler();
    let built = Command::new(&cc)
        .arg("-std=c99")
        .arg("-I")
        .arg(&include)
        .arg(&c)
        .arg("-o")
        .arg(&exe)
        .output()
        .expect("run the C compiler");
    assert!(built.status.success(), "{cc} failed: {}", String::from_utf8_lossy(&built.stderr));
    let out = Command::new(&exe).output().expect("run the layout program");
    assert!(out.status.success());
    let mut c_says: HashMap<String, usize> = HashMap::new();
    for line in String::from_utf8(out.stdout).unwrap().lines() {
        let (k, v) = line.rsplit_once(' ').unwrap();
        c_says.insert(k.to_string(), v.parse().unwrap());
    }
    let _ = std::fs::remove_dir_all(&dir);
    assert_eq!(c_says["unknown_vtbl"], size_of::<UnknownVtbl>());
    assert_eq!(c_says["unknown"], size_of::<Unknown>());
    assert_eq!(c_says["source_vtbl"], size_of::<TableSourceVtbl>());
    assert_eq!(c_says["source"], size_of::<TableSource>());
    assert_eq!(c_says["get_table"], offset_of!(TableSourceVtbl, get_table));
    assert_eq!(c_says["release"], offset_of!(UnknownVtbl, release));
}
