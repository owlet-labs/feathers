// SPDX-License-Identifier: MIT
//
// The Rust mirrors against the C header ITSELF: the header is read and its structs laid out by C's own rules (natural alignment), and every field's offset and each
// struct's size must equal what Rust has; the flags, glow strength and extension ids are read from the header too. Nothing here restates the header's numbers by hand,
// so a field added, moved or resized in C turns this red until the crate follows.

use core::mem::{align_of, offset_of, size_of};
use optin_guest::raw::{Colors, Record, Rgb8, Table};
use std::collections::HashMap;
use std::fs;
use std::path::PathBuf;

fn include_dir() -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../../include/guest")
}

fn read(name: &str) -> String {
    let path = include_dir().join(name);
    fs::read_to_string(&path).unwrap_or_else(|e| panic!("{}: {e}", path.display()))
}

fn strip_comments(text: &str) -> String {
    let mut out = String::new();
    let mut rest = text;
    while let Some(start) = rest.find("/*") {
        out.push_str(&rest[..start]);
        let end = rest[start + 2..]
            .find("*/")
            .expect("an unterminated comment")
            + start
            + 2;
        rest = &rest[end + 2..];
    }
    out.push_str(rest);
    out.lines()
        .map(|l| l.split("//").next().unwrap())
        .collect::<Vec<_>>()
        .join("\n")
}

#[derive(Debug, Clone)]
struct Laid {
    size: usize,
    align: usize,
    fields: Vec<(String, usize)>,
}

fn scalar(ty: &str) -> Option<(usize, usize)> {
    match ty {
        "uint8_t" | "bool" => Some((1, 1)),
        "uint32_t" | "int32_t" => Some((4, 4)),
        "uint64_t" | "double" => Some((8, 8)),
        _ => None,
    }
}

/// Every `typedef struct NAME { ... } NAME;` of the headers given, laid out as a C compiler lays it out.
fn structs(headers: &[&str]) -> HashMap<String, Laid> {
    let mut found: HashMap<String, Laid> = HashMap::new();
    for header in headers {
        let text = strip_comments(&read(header));
        let mut rest = text.as_str();
        while let Some(at) = rest.find("typedef struct ") {
            rest = &rest[at + "typedef struct ".len()..];
            let open = rest.find('{').unwrap();
            let close = rest.find('}').unwrap();
            let body = &rest[open + 1..close];
            let name = rest[close + 1..]
                .split(';')
                .next()
                .unwrap()
                .trim()
                .to_string();
            let mut offset = 0usize;
            let mut align = 1usize;
            let mut fields = Vec::new();
            for decl in body.split(';').map(str::trim).filter(|d| !d.is_empty()) {
                let (field, (size, al)) = if decl.contains("(*") {
                    // a function pointer: the name sits in `(*name)`
                    let name = decl
                        .split("(*")
                        .nth(1)
                        .unwrap()
                        .split(')')
                        .next()
                        .unwrap()
                        .trim();
                    (name.to_string(), (size_of::<usize>(), size_of::<usize>()))
                } else {
                    let words: Vec<&str> = decl.split_whitespace().collect();
                    let field = words.last().unwrap().trim_start_matches('*').to_string();
                    let ty = words[..words.len() - 1].join(" ");
                    let ty = ty.trim().to_string();
                    let measured = if ty.ends_with('*') || decl.contains('*') {
                        Some((size_of::<usize>(), size_of::<usize>()))
                    } else {
                        scalar(&ty).or_else(|| found.get(&ty).map(|s| (s.size, s.align)))
                    };
                    (
                        field,
                        measured.unwrap_or_else(|| {
                            panic!("a type the layout test does not know: {ty}")
                        }),
                    )
                };
                offset = offset.next_multiple_of(al);
                fields.push((field, offset));
                offset += size;
                align = align.max(al);
            }
            found.insert(
                name,
                Laid {
                    size: offset.next_multiple_of(align),
                    align,
                    fields,
                },
            );
            rest = &rest[close..];
        }
    }
    found
}

fn check(
    laid: &Laid,
    rust_size: usize,
    rust_align: usize,
    rust_fields: &[(&str, usize)],
    what: &str,
) {
    assert_eq!(laid.size, rust_size, "{what}: size");
    assert_eq!(laid.align, rust_align, "{what}: alignment");
    let c: Vec<&str> = laid.fields.iter().map(|(n, _)| n.as_str()).collect();
    let r: Vec<&str> = rust_fields.iter().map(|(n, _)| *n).collect();
    assert_eq!(c, r, "{what}: the same fields in the same order");
    for ((name, c_off), (_, r_off)) in laid.fields.iter().zip(rust_fields) {
        assert_eq!(c_off, r_off, "{what}: offset of {name}");
    }
}

#[test]
fn every_struct_has_the_headers_layout() {
    let all = structs(&["opt_in.h", "param_mod_display.h"]);
    check(
        &all["optin_rgb8"],
        size_of::<Rgb8>(),
        align_of::<Rgb8>(),
        &[
            ("red", offset_of!(Rgb8, red)),
            ("green", offset_of!(Rgb8, green)),
            ("blue", offset_of!(Rgb8, blue)),
            ("reserved", offset_of!(Rgb8, reserved)),
        ],
        "rgb8",
    );
    check(
        &all["optin_param_mod_display"],
        size_of::<Record>(),
        align_of::<Record>(),
        &[
            ("size", offset_of!(Record, size)),
            ("flags", offset_of!(Record, flags)),
            ("reach_lo", offset_of!(Record, reach_lo)),
            ("reach_hi", offset_of!(Record, reach_hi)),
            ("reach_lo_norm", offset_of!(Record, reach_lo_norm)),
            ("reach_hi_norm", offset_of!(Record, reach_hi_norm)),
            ("host_control", offset_of!(Record, host_control)),
            ("value_flags", offset_of!(Record, value_flags)),
            ("base", offset_of!(Record, base)),
            ("live_offset", offset_of!(Record, live_offset)),
            ("offset_left", offset_of!(Record, offset_left)),
            ("offset_right", offset_of!(Record, offset_right)),
        ],
        "record",
    );
    check(
        &all["optin_param_mod_display_colors"],
        size_of::<Colors>(),
        align_of::<Colors>(),
        &[
            ("size", offset_of!(Colors, size)),
            ("mapped", offset_of!(Colors, mapped)),
            ("modulated", offset_of!(Colors, modulated)),
            ("armed", offset_of!(Colors, armed)),
            ("left", offset_of!(Colors, left)),
            ("right", offset_of!(Colors, right)),
        ],
        "colors",
    );
    check(
        &all["optin_host_param_mod_display"],
        size_of::<Table>(),
        align_of::<Table>(),
        &[
            ("size", offset_of!(Table, size)),
            ("ctx", offset_of!(Table, ctx)),
            ("generation", offset_of!(Table, generation)),
            ("get", offset_of!(Table, get)),
            ("get_many", offset_of!(Table, get_many)),
            ("get_colors", offset_of!(Table, get_colors)),
            ("assign_click", offset_of!(Table, assign_click)),
            ("assign_drag", offset_of!(Table, assign_drag)),
            ("draws_from_base", offset_of!(Table, draws_from_base)),
        ],
        "table",
    );
}

/// `#define NAME VALUE` lines of the headers: the value text, after its comment is stripped.
fn defines(headers: &[&str]) -> HashMap<String, String> {
    let mut out = HashMap::new();
    for header in headers {
        for line in strip_comments(&read(header)).lines() {
            if let Some(rest) = line.trim().strip_prefix("#define ") {
                let mut parts = rest.splitn(2, char::is_whitespace);
                let name = parts.next().unwrap().to_string();
                if let Some(value) = parts.next() {
                    out.insert(name, value.trim().to_string());
                }
            }
        }
    }
    out
}

fn bit(value: &str) -> u32 {
    // "(1u << 3)"
    let n: u32 = value
        .trim_matches(|c| c == '(' || c == ')')
        .split("<<")
        .nth(1)
        .unwrap()
        .trim()
        .parse()
        .unwrap();
    1 << n
}

#[test]
fn flags_glow_and_ids_are_the_headers() {
    let d = defines(&["param_mod_display.h", "param_mod_display_draw.h"]);
    assert_eq!(
        optin_guest::FLAG_MAPPED,
        bit(&d["OPTIN_PARAM_MOD_DISPLAY_MAPPED"])
    );
    assert_eq!(
        optin_guest::FLAG_MODULATED,
        bit(&d["OPTIN_PARAM_MOD_DISPLAY_MODULATED"])
    );
    assert_eq!(
        optin_guest::FLAG_ASSIGNING,
        bit(&d["OPTIN_PARAM_MOD_DISPLAY_ASSIGNING"])
    );
    assert_eq!(
        optin_guest::FLAG_ASSIGNABLE,
        bit(&d["OPTIN_PARAM_MOD_DISPLAY_ASSIGNABLE"])
    );
    assert_eq!(
        optin_guest::FLAG_STEREO,
        bit(&d["OPTIN_PARAM_MOD_DISPLAY_STEREO"])
    );
    assert_eq!(
        optin_guest::VALUE_HAS_BASE,
        bit(&d["OPTIN_PARAM_MOD_DISPLAY_HAS_BASE"])
    );
    assert_eq!(
        optin_guest::VALUE_HAS_LIVE_OFFSET,
        bit(&d["OPTIN_PARAM_MOD_DISPLAY_HAS_LIVE_OFFSET"])
    );
    let glow: f32 = d["OPTIN_PMD_GLOW_BOUND"]
        .trim_end_matches('f')
        .parse()
        .unwrap();
    assert_eq!(optin_guest::GLOW_BOUND, glow);
    let quoted = |name: &str| d[name].trim_matches('"').to_string();
    assert_eq!(
        optin_guest::EXT_ID.to_str().unwrap(),
        quoted("OPTIN_EXT_PARAM_MOD_DISPLAY")
    );
    assert_eq!(
        optin_guest::EXT_ID_DRAFT5.to_str().unwrap(),
        quoted("OPTIN_EXT_PARAM_MOD_DISPLAY_DRAFT5")
    );
    assert_eq!(
        optin_guest::EXT_ID_BEFORE.to_str().unwrap(),
        quoted("OPTIN_EXT_PARAM_MOD_DISPLAY_BEFORE")
    );
    assert_eq!(
        optin_guest::EXT_ID_BEFORE_THAT.to_str().unwrap(),
        quoted("OPTIN_EXT_PARAM_MOD_DISPLAY_BEFORE_THAT")
    );
}

#[test]
fn the_fallback_colours_are_the_headers() {
    let d = defines(&["param_mod_display_draw.h"]);
    let rgb = |name: &str| {
        let v = u32::from_str_radix(d[name].trim_end_matches('u').trim_start_matches("0x"), 16)
            .unwrap();
        optin_guest::Rgb((v >> 16) as u8, (v >> 8) as u8, v as u8)
    };
    let c = optin_guest::HostColors::default();
    assert_eq!(c.mapped, rgb("OPTIN_PMD_FALLBACK_MAPPED_RGB"));
    assert_eq!(c.modulated, rgb("OPTIN_PMD_FALLBACK_MODULATED_RGB"));
    assert_eq!(c.armed, rgb("OPTIN_PMD_FALLBACK_ARMED_RGB"));
    assert_eq!(c.left, rgb("OPTIN_PMD_FALLBACK_LEFT_RGB"));
    assert_eq!(c.right, rgb("OPTIN_PMD_FALLBACK_RIGHT_RGB"));
}


#[test]
fn the_vst3_binding_id_and_interface_identifier_are_the_headers() {
    let header = strip_comments_keep_macros(&read("param_mod_display_vst3.h"));
    let id = header
        .lines()
        .find_map(|l| l.trim().strip_prefix("#define OPTIN_VST3_PARAM_MOD_DISPLAY_ID "))
        .expect("the header defines the id")
        .trim()
        .trim_matches('"')
        .to_string();
    assert_eq!(optin_guest::vst3::ID, id);
    // the bytes sit on the line after the macro's name: { 0x.., ... }
    let at = header.find("OPTIN_VST3_PARAM_MOD_DISPLAY_IID_BYTES").expect("the header defines the bytes");
    let rest = &header[at..];
    let open = rest.find('{').unwrap();
    let close = rest.find('}').unwrap();
    let bytes: Vec<u8> = rest[open + 1..close]
        .split(',')
        .map(|b| u8::from_str_radix(b.trim().trim_start_matches("0x"), 16).unwrap())
        .collect();
    assert_eq!(bytes.len(), 16);
    assert_eq!(optin_guest::vst3::IID.to_vec(), bytes);
}

/// The header's text with its comments removed, `#define` lines and continuation backslashes kept as lines.
fn strip_comments_keep_macros(text: &str) -> String {
    strip_comments(text).replace("\\\n", " ")
}
