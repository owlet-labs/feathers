// SPDX-License-Identifier: MIT
//
// The safe API against a fake host: what a plugin reads, what it is told to draw, what it offers back, and that a shorter, longer or missing table is safe.

use core::ffi::{c_void, CStr};
use core::mem::{offset_of, size_of};
use optin_guest::raw::{Colors, Record, Rgb8, Table};
use optin_guest::*;
use std::sync::Mutex;

// One fake host at a time: the table's calls are plain functions, so what they answer lives here.
static HOST: Mutex<Fake> = Mutex::new(Fake::new());
static SERIAL: Mutex<()> = Mutex::new(());

struct Fake {
    record: Record,
    answers: bool,
    colors: Option<Colors>,
    assigning: bool,
    clicks: u32,
    drags: Vec<(u32, u32, f64)>,
    draws: Vec<u32>,
    many_calls: u32,
}

impl Fake {
    const fn new() -> Self {
        Fake {
            record: Record {
                size: 0,
                flags: 0,
                reach_lo: 0.0,
                reach_hi: 0.0,
                reach_lo_norm: 0.0,
                reach_hi_norm: 0.0,
                host_control: -1,
                value_flags: 0,
                base: 0.0,
                live_offset: 0.0,
                offset_left: 0.0,
                offset_right: 0.0,
            },
            answers: true,
            colors: None,
            assigning: false,
            clicks: 0,
            drags: Vec::new(),
            draws: Vec::new(),
            many_calls: 0,
        }
    }
}

unsafe extern "C" fn generation(_: *mut c_void) -> u64 {
    41
}
unsafe extern "C" fn get(_: *mut c_void, id: u32, out: *mut Record) -> bool {
    let h = HOST.lock().unwrap();
    if !h.answers || id != 7 {
        return false;
    }
    let size = unsafe { (*out).size };
    unsafe { *out = h.record };
    unsafe { (*out).size = size };
    true
}
unsafe extern "C" fn get_many(_: *mut c_void, ids: *const u32, n: u32, out: *mut Record) -> bool {
    let mut h = HOST.lock().unwrap();
    h.many_calls += 1;
    if !h.answers {
        return false;
    }
    for i in 0..n as usize {
        let id = unsafe { *ids.add(i) };
        let mut r = h.record;
        r.reach_hi = id as f64; // each record says which id it was asked for
        unsafe { *out.add(i) = r };
    }
    true
}
unsafe extern "C" fn get_colors(_: *mut c_void, out: *mut Colors) -> bool {
    let h = HOST.lock().unwrap();
    match h.colors {
        Some(c) => {
            unsafe { *out = c };
            true
        }
        None => false,
    }
}
unsafe extern "C" fn assign_click(_: *mut c_void, id: u32) -> bool {
    let mut h = HOST.lock().unwrap();
    h.clicks += 1;
    h.assigning && id == 7
}
unsafe extern "C" fn assign_drag(_: *mut c_void, id: u32, phase: u32, travel: f64) -> bool {
    let mut h = HOST.lock().unwrap();
    h.drags.push((id, phase, travel));
    h.assigning && id == 7
}
unsafe extern "C" fn draws_from_base(_: *mut c_void, id: u32) {
    HOST.lock().unwrap().draws.push(id);
}

fn table() -> Table {
    Table {
        size: size_of::<Table>() as u32,
        ctx: core::ptr::null_mut(),
        generation: Some(generation),
        get: Some(get),
        get_many: Some(get_many),
        get_colors: Some(get_colors),
        assign_click: Some(assign_click),
        assign_drag: Some(assign_drag),
        draws_from_base: Some(draws_from_base),
    }
}

fn reset() -> std::sync::MutexGuard<'static, ()> {
    let guard = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
    *HOST.lock().unwrap() = Fake::new();
    guard
}

fn with(t: &Table) -> HostDisplay {
    unsafe { HostDisplay::from_table(t as *const Table as *const c_void) }
        .expect("a complete table")
}

#[test]
fn reads_a_record_the_generation_and_the_hosts_colours() {
    let _g = reset();
    {
        let mut h = HOST.lock().unwrap();
        h.record.flags = FLAG_MAPPED | FLAG_MODULATED;
        h.record.reach_lo_norm = -0.25;
        h.record.reach_hi_norm = 0.5;
        h.record.value_flags = VALUE_HAS_BASE;
        h.record.base = 0.3;
        h.colors = Some(Colors {
            size: size_of::<Colors>() as u32,
            mapped: Rgb8 {
                red: 1,
                green: 2,
                blue: 3,
                reserved: 0,
            },
            modulated: Rgb8 {
                red: 4,
                green: 5,
                blue: 6,
                reserved: 0,
            },
            armed: Rgb8 {
                red: 7,
                green: 8,
                blue: 9,
                reserved: 0,
            },
            left: Rgb8 {
                red: 10,
                green: 11,
                blue: 12,
                reserved: 0,
            },
            right: Rgb8 {
                red: 13,
                green: 14,
                blue: 15,
                reserved: 0,
            },
        });
    }
    let t = table();
    let host = with(&t);
    assert_eq!(host.generation(), 41);
    let d = host.read(7);
    assert!(d.mapped() && d.modulated() && !d.assigning());
    assert_eq!(
        (d.reach_lo_norm, d.reach_hi_norm, d.base),
        (-0.25, 0.5, 0.3)
    );
    assert_eq!(d.value_flags, VALUE_HAS_BASE);
    let (c, host_colors) = host.colors();
    assert!(host_colors);
    assert_eq!(
        (c.mapped, c.armed, c.right),
        (Rgb(1, 2, 3), Rgb(7, 8, 9), Rgb(13, 14, 15))
    );
}

#[test]
fn a_host_with_nothing_to_say_gives_the_quiet_record_and_the_fallback_colours() {
    let _g = reset();
    let t = table();
    let host = with(&t);
    assert_eq!(host.read(99), ParamDisplay::default()); // the fake answers only id 7
    HOST.lock().unwrap().answers = false;
    assert_eq!(host.read(7), ParamDisplay::default());
    let (c, host_colors) = host.colors(); // the fake has no colours
    assert!(!host_colors);
    assert_eq!(c, HostColors::default());
}

#[test]
fn read_many_asks_in_chunks_and_leaves_every_record_whole() {
    let _g = reset();
    let t = table();
    let host = with(&t);
    let ids: Vec<u32> = (100..175).collect(); // more than one chunk
    let mut out = vec![ParamDisplay::default(); ids.len()];
    assert!(host.read_many(&ids, &mut out));
    for (i, id) in ids.iter().enumerate() {
        assert_eq!(out[i].reach_hi, *id as f64, "record {i}");
    }
    assert_eq!(HOST.lock().unwrap().many_calls, 3);
    HOST.lock().unwrap().answers = false;
    assert!(!host.read_many(&ids, &mut out));
    assert!(out.iter().all(|r| *r == ParamDisplay::default()));
}

#[test]
fn a_click_is_taken_only_while_assigning_and_a_drag_goes_through_its_phases() {
    let _g = reset();
    let t = table();
    let host = with(&t);
    assert!(!host.assign_click(7));
    assert!(!host.assign_drag(7, DragPhase::Begin, 0.0));
    HOST.lock().unwrap().assigning = true;
    assert!(host.assign_click(7));
    assert!(!host.assign_click(8));
    assert!(host.assign_drag(7, DragPhase::Begin, 0.0));
    assert!(host.assign_drag(7, DragPhase::Move, 0.25));
    assert!(host.assign_drag(7, DragPhase::End, 0.0));
    let drags = HOST.lock().unwrap().drags.clone();
    assert_eq!(
        drags[drags.len() - 3..],
        [(7, 0, 0.0), (7, 1, 0.25), (7, 2, 0.0)]
    );
    assert!(host.draws_from_base(7));
    assert_eq!(HOST.lock().unwrap().draws, vec![7]);
}

#[test]
fn a_shorter_table_keeps_what_it_has_and_never_calls_past_its_size() {
    let _g = reset();
    HOST.lock().unwrap().assigning = true;
    // The table as it stood before the drag entry (size, ctx, five calls), then one that holds only part of an entry.
    for size in [
        offset_of!(Table, assign_drag),
        offset_of!(Table, assign_drag) + size_of::<usize>() - 1,
    ] {
        let mut t = table();
        t.size = size as u32;
        let host = with(&t);
        assert_eq!(host.generation(), 41);
        assert!(host.assign_click(7));
        assert!(!host.assign_drag(7, DragPhase::Move, 0.25));
        assert!(
            HOST.lock().unwrap().drags.is_empty(),
            "what lies past the host's size is never called"
        );
        assert!(!host.draws_from_base(7));
        assert!(HOST.lock().unwrap().draws.is_empty());
    }
    // A table that ends before the last call every host of this draft has is no extension.
    let mut t = table();
    t.size = offset_of!(Table, assign_click) as u32;
    assert!(unsafe { HostDisplay::from_table(&t as *const Table as *const c_void) }.is_none());
    // ... and so is one that lacks any of the calls every host of this draft has.
    let lacking: [fn(&mut Table); 5] = [
        |t| t.generation = None,
        |t| t.get = None,
        |t| t.get_many = None,
        |t| t.get_colors = None,
        |t| t.assign_click = None,
    ];
    for strip in lacking {
        t = table();
        strip(&mut t);
        assert!(unsafe { HostDisplay::from_table(&t as *const Table as *const c_void) }.is_none());
    }
    assert!(unsafe { HostDisplay::from_table(core::ptr::null()) }.is_none());
}

#[test]
fn a_longer_table_answers_the_same() {
    let _g = reset();
    HOST.lock().unwrap().assigning = true;
    #[repr(C)]
    struct Longer {
        table: Table,
        later: [usize; 3],
    }
    let mut longer = Longer {
        table: table(),
        later: [1, 2, 3],
    };
    longer.table.size = size_of::<Longer>() as u32;
    let host = unsafe { HostDisplay::from_table(&longer as *const Longer as *const c_void) }
        .expect("a longer table");
    assert_eq!(host.generation(), 41);
    assert!(host.assign_click(7));
    assert!(host.assign_drag(7, DragPhase::Move, 0.25));
    assert!(host.draws_from_base(7));
}

#[test]
fn the_newest_number_is_asked_for_first_and_older_ones_in_turn() {
    let _g = reset();
    let t = table();
    let mut asked: Vec<String> = Vec::new();
    let found = unsafe {
        HostDisplay::find(|id: &CStr| {
            asked.push(id.to_str().unwrap().to_string());
            if id == EXT_ID_BEFORE_THAT {
                &t as *const Table as *const c_void
            } else {
                core::ptr::null()
            }
        })
    };
    assert!(found.is_some());
    assert_eq!(
        asked,
        [
            EXT_ID.to_str().unwrap(),
            EXT_ID_DRAFT5.to_str().unwrap(),
            EXT_ID_BEFORE.to_str().unwrap(),
            EXT_ID_BEFORE_THAT.to_str().unwrap()
        ]
    );
    let none = unsafe { HostDisplay::find(|_| core::ptr::null()) };
    assert!(none.is_none());
}

#[test]
fn glow_follows_the_flags() {
    let d = |flags| ParamDisplay {
        flags,
        ..Default::default()
    };
    assert_eq!(d(FLAG_MAPPED).glow(), 0.0); // not assigning
    assert_eq!(d(FLAG_ASSIGNING).glow(), 0.0); // assigning, not bound and not the pick
    assert_eq!(d(FLAG_ASSIGNING | FLAG_ASSIGNABLE).glow(), 1.0);
    assert_eq!(
        d(FLAG_ASSIGNING | FLAG_ASSIGNABLE | FLAG_MAPPED).glow(),
        1.0
    );
    assert_eq!(d(FLAG_ASSIGNING | FLAG_MAPPED).glow(), GLOW_BOUND);
}

#[test]
fn the_reach_is_the_base_plus_each_normalised_end_clamped() {
    let d = |lo, hi| ParamDisplay {
        reach_lo_norm: lo,
        reach_hi_norm: hi,
        ..Default::default()
    };
    assert_eq!(d(0.0, 0.0).reach_span(0.5), None);
    assert_eq!(d(-0.25, 0.5).reach_span(0.5), Some((0.25, 1.0))); // 0.5 + 0.5 clamps to 1
    assert_eq!(d(-0.75, 0.25).reach_span(0.5), Some((0.0, 0.75)));
    assert_eq!(d(0.25, -0.25).reach_span(0.5), Some((0.25, 0.75))); // either order
    assert_eq!(d(0.25, 0.5).reach_span(1.0), None); // clamped to nothing
}
