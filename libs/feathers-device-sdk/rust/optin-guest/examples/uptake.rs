// SPDX-License-Identifier: MIT
//
// THE RUST CODE OF docs/sdk/opt-in-level-1.md, built by `cargo test` (examples are built with the tests) and compared with the guide by
// tests/test_opt_in_guide.cpp in the Feathers repository: the guide's fenced blocks are copies of what stands between the [snippet:begin ...] and
// [snippet:end ...] lines below. Edit both together.

#![allow(dead_code)]

use std::ffi::{c_void, CStr};

// [snippet:begin rust-find]
use optin_guest::{DragPhase, HostDisplay};

// At init. `host_get_extension` is the host's own, called with the host pointer: it returns the host's table for an id, or null.
// None means the host offers nothing: draw as you always have.
fn find_host_display(host_get_extension: impl FnMut(&CStr) -> *const c_void) -> Option<HostDisplay> {
    unsafe { HostDisplay::find(host_get_extension) }
}
// [snippet:end rust-find]

// [snippet:begin rust-frame]
// Each frame, for one dial whose position is the parameter's normalised value (base_norm): the glow (0..1, strongest where a click would bind) and the
// reach ring, if the host's modulation reaches anywhere, as dial positions 0..1 with lo <= hi.
fn read_ring(display: &HostDisplay, param_id: u32, base_norm: f32) -> (f32, Option<(f32, f32)>) {
    let d = display.read(param_id); // a quiet record if the host has nothing to say
    (d.glow(), d.reach_span(base_norm))
}

// The host's colours for the marks; false in the second place when they are the SDK's own.
fn host_colours(display: &HostDisplay) -> (optin_guest::HostColors, bool) {
    display.colors()
}
// [snippet:end rust-frame]

// [snippet:begin rust-hand]
// A press on a control. True: the click is the host's, so start no value edit and send no gesture.
fn press_on_control(display: &HostDisplay, param_id: u32) -> bool {
    display.assign_click(param_id)
}

// A drag, if the user may set how much the host's source moves the parameter: Begin on the press, Move as the pointer goes, End on release.
// travel is how far the whole drag has come as a share of the parameter's range, up positive (0 on Begin). True on Begin: the drag is the host's.
fn drag_on_control(display: &HostDisplay, param_id: u32, phase: DragPhase, travel: f64) -> bool {
    display.assign_drag(param_id, phase, travel)
}

// Once per parameter whose control you draw from the record's base.
fn control_drawn_from_base(display: &HostDisplay, param_id: u32) {
    display.draws_from_base(param_id);
}
// [snippet:end rust-hand]

fn main() {}
