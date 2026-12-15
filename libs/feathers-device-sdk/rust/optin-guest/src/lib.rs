// SPDX-License-Identifier: MIT
//
// LEVEL 1 IS STABLE (v1, see `include/guest/param_mod_display.h`): the host keeps answering it through the 0.x line and one major version after, and its table and
// record only ever grow at the end. (Levels 2 and 3 of the opt-in are alpha; this crate has nothing of them.)
//
// LEVEL 1 OF THE OPT-IN, FOR A PLUGIN WRITTEN IN RUST. The C header is the contract; this file mirrors its table and record (`raw`), reads them only inside
// their own `size`, and gives a safe API over them. It depends on nothing and knows no plugin framework: the caller supplies the host's
// `get_extension` and parameter ids as the host knows them.

use core::ffi::{c_void, CStr};
use core::mem::{offset_of, size_of};

/// The id a plugin passes to the host's `get_extension`, newest first; a plugin asks for each in turn and takes the first the host answers: v1, then the drafts before it.
pub const EXT_ID: &CStr = c"com.owletrecords.opt-in.param-mod-display.v1";
pub const EXT_ID_DRAFT5: &CStr = c"com.owletrecords.opt-in.param-mod-display.draft/5";
pub const EXT_ID_BEFORE: &CStr = c"com.owletrecords.opt-in.param-mod-display.draft/4";
pub const EXT_ID_BEFORE_THAT: &CStr = c"com.owletrecords.opt-in.param-mod-display.draft/3";

/// What is true of one parameter (`ParamDisplay::flags`).
pub const FLAG_MAPPED: u32 = 1 << 0;
pub const FLAG_MODULATED: u32 = 1 << 1;
pub const FLAG_ASSIGNING: u32 = 1 << 2;
pub const FLAG_ASSIGNABLE: u32 = 1 << 3;
pub const FLAG_STEREO: u32 = 1 << 5;

/// Which optional values are set (`ParamDisplay::value_flags`).
pub const VALUE_HAS_BASE: u32 = 1 << 0;
pub const VALUE_HAS_LIVE_OFFSET: u32 = 1 << 1;

/// The strength of the glow on a parameter that is already bound (`glow`).
pub const GLOW_BOUND: f32 = 0.34;

/// The C mirrors, field for field as the header has them. Public so a test can compare them with the header; a plugin has no use for them.
pub mod raw {
    use core::ffi::c_void;

    #[repr(C)]
    #[derive(Clone, Copy, Default)]
    pub struct Record {
        pub size: u32,
        pub flags: u32,
        pub reach_lo: f64,
        pub reach_hi: f64,
        pub reach_lo_norm: f64,
        pub reach_hi_norm: f64,
        pub host_control: i32,
        pub value_flags: u32,
        pub base: f64,
        pub live_offset: f64,
        pub offset_left: f64,
        pub offset_right: f64,
    }

    #[repr(C)]
    #[derive(Clone, Copy, Default)]
    pub struct Rgb8 {
        pub red: u8,
        pub green: u8,
        pub blue: u8,
        pub reserved: u8,
    }

    #[repr(C)]
    #[derive(Clone, Copy, Default)]
    pub struct Colors {
        pub size: u32,
        pub mapped: Rgb8,
        pub modulated: Rgb8,
        pub armed: Rgb8,
        pub left: Rgb8,
        pub right: Rgb8,
    }

    #[repr(C)]
    pub struct Table {
        pub size: u32,
        pub ctx: *mut c_void,
        pub generation: Option<unsafe extern "C" fn(*mut c_void) -> u64>,
        pub get: Option<unsafe extern "C" fn(*mut c_void, u32, *mut Record) -> bool>,
        pub get_many:
            Option<unsafe extern "C" fn(*mut c_void, *const u32, u32, *mut Record) -> bool>,
        pub get_colors: Option<unsafe extern "C" fn(*mut c_void, *mut Colors) -> bool>,
        pub assign_click: Option<unsafe extern "C" fn(*mut c_void, u32) -> bool>,
        pub assign_drag: Option<unsafe extern "C" fn(*mut c_void, u32, u32, f64) -> bool>,
        pub draws_from_base: Option<unsafe extern "C" fn(*mut c_void, u32)>,
    }
}
use raw::{Colors as RawColors, Record as RawRecord, Rgb8, Table};

/// A colour, 8 bits a channel.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Rgb(pub u8, pub u8, pub u8);

/// The host's colours, one per role, so a plugin's marks match the host's own.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct HostColors {
    /// A parameter a host control drives.
    pub mapped: Rgb,
    /// The reach ring.
    pub modulated: Rgb,
    /// The assign glow.
    pub armed: Rgb,
    /// The marks of the two ears of a stereo modulation.
    pub left: Rgb,
    pub right: Rgb,
}

impl Default for HostColors {
    /// The colours a widget uses without a host's.
    fn default() -> Self {
        HostColors {
            mapped: Rgb(0x2A, 0xB7, 0xA8),
            modulated: Rgb(0x92, 0xA4, 0xF2),
            armed: Rgb(0x92, 0xA4, 0xF2),
            left: Rgb(0x3F, 0xD0, 0xFF),
            right: Rgb(0xFF, 0x5F, 0xD2),
        }
    }
}

/// Where a drag stands (`assign_drag`'s phase).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum DragPhase {
    Begin = 0,
    Move = 1,
    End = 2,
}

/// One parameter as the host last published it. `Default` is the quiet record: no flags, no reach, nothing set; it draws nothing beyond what a widget
/// draws today, and it is what every read gives when there is no host, no extension, or nothing to say.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct ParamDisplay {
    pub flags: u32,
    /// The reach of the host's modulation as offsets from the base, in the plugin's units, and as signed fractions of the declared range.
    pub reach_lo: f64,
    pub reach_hi: f64,
    pub reach_lo_norm: f64,
    pub reach_hi_norm: f64,
    pub value_flags: u32,
    pub base: f64,
    pub live_offset: f64,
    pub offset_left: f64,
    pub offset_right: f64,
}

impl ParamDisplay {
    fn from_raw(r: &RawRecord) -> Self {
        ParamDisplay {
            flags: r.flags,
            reach_lo: r.reach_lo,
            reach_hi: r.reach_hi,
            reach_lo_norm: r.reach_lo_norm,
            reach_hi_norm: r.reach_hi_norm,
            value_flags: r.value_flags,
            base: r.base,
            live_offset: r.live_offset,
            offset_left: r.offset_left,
            offset_right: r.offset_right,
        }
    }

    pub fn mapped(&self) -> bool {
        self.flags & FLAG_MAPPED != 0
    }
    pub fn modulated(&self) -> bool {
        self.flags & FLAG_MODULATED != 0
    }
    pub fn assigning(&self) -> bool {
        self.flags & FLAG_ASSIGNING != 0
    }
    pub fn assignable(&self) -> bool {
        self.flags & FLAG_ASSIGNABLE != 0
    }
    pub fn stereo(&self) -> bool {
        self.flags & FLAG_STEREO != 0
    }

    /// How strongly a control glows, 0..1: not at all unless the host is assigning, fully where a click would bind, `GLOW_BOUND` on a parameter already bound.
    pub fn glow(&self) -> f32 {
        if !self.assigning() {
            0.0
        } else if self.assignable() {
            1.0
        } else if self.mapped() {
            GLOW_BOUND
        } else {
            0.0
        }
    }

    /// The reach on a dial whose position is the parameter's normalised value: from `base_norm + reach_lo_norm` to `base_norm + reach_hi_norm`, each end
    /// clamped to 0..1, low first. `None` when nothing modulates it, or the clamped reach is empty.
    pub fn reach_span(&self, base_norm: f32) -> Option<(f32, f32)> {
        if self.reach_lo_norm == 0.0 && self.reach_hi_norm == 0.0 {
            return None;
        }
        let a = ((base_norm as f64 + self.reach_lo_norm) as f32).clamp(0.0, 1.0);
        let b = ((base_norm as f64 + self.reach_hi_norm) as f32).clamp(0.0, 1.0);
        let (lo, hi) = if a < b { (a, b) } else { (b, a) };
        (hi > lo).then_some((lo, hi))
    }
}

/// The host's table, found and checked. Copy it freely; it is a pointer the host keeps for the plugin's life.
#[derive(Clone, Copy)]
pub struct HostDisplay {
    table: *const Table,
}

// The host answers every call of this extension from any thread (the header marks them thread-safe), and the table lives as long as the plugin.
unsafe impl Send for HostDisplay {}
unsafe impl Sync for HostDisplay {}

/// **DRAFT (alpha): THE VST3 BINDING OF LEVEL 1** (`include/guest/param_mod_display_vst3.h` is the contract; this mirrors it). Its id and interface identifier are not the CLAP v1 id and may change until
/// a real VST3 plugin has been verified on them; a change is a new id, never an edit of this one.
pub mod vst3 {
    use core::ffi::c_void;

    /// The binding's id, the one string its interface identifier is derived from.
    pub const ID: &str = "com.owletrecords.opt-in.param-mod-display.v1.vst3-draft1";
    /// The interface identifier, 16 raw bytes: the first 16 of the SHA-256 of [`ID`].
    pub const IID: [u8; 16] = [
        0x36, 0xff, 0xdd, 0x35, 0x54, 0x21, 0x1a, 0x63, 0x82, 0xe5, 0xe2, 0x34, 0xab, 0xe1, 0xd7, 0xc8,
    ];

    /// FUnknown's C++ vtable (`this` first, `tresult` an int32, 0 is kResultOk). The VST3 ABI is the C++ vtable ABI: not 32-bit Windows' stdcall.
    #[repr(C)]
    pub struct UnknownVtbl {
        pub query_interface:
            Option<unsafe extern "C" fn(*mut c_void, *const c_void, *mut *mut c_void) -> i32>,
        pub add_ref: Option<unsafe extern "C" fn(*mut c_void) -> u32>,
        pub release: Option<unsafe extern "C" fn(*mut c_void) -> u32>,
    }
    #[repr(C)]
    pub struct Unknown {
        pub vtbl: *const UnknownVtbl,
    }

    /// IOptInTable : FUnknown, with one method after the three.
    #[repr(C)]
    pub struct TableSourceVtbl {
        pub query_interface:
            Option<unsafe extern "C" fn(*mut c_void, *const c_void, *mut *mut c_void) -> i32>,
        pub add_ref: Option<unsafe extern "C" fn(*mut c_void) -> u32>,
        pub release: Option<unsafe extern "C" fn(*mut c_void) -> u32>,
        pub get_table: Option<unsafe extern "C" fn(*mut c_void) -> *const c_void>,
    }
    #[repr(C)]
    pub struct TableSource {
        pub vtbl: *const TableSourceVtbl,
    }

    /// The reference the host's block is kept alive by while the table is used; dropped, it is given back.
    pub struct Hold {
        pub(crate) source: *mut TableSource,
    }

    // The block's reference count is atomic on the host's side (the design's rule), so a reference may be given back from any thread.
    unsafe impl Send for Hold {}
    unsafe impl Sync for Hold {}

    impl Drop for Hold {
        fn drop(&mut self) {
            unsafe { release(self.source) };
        }
    }

    pub(crate) unsafe fn release(source: *mut TableSource) {
        if source.is_null() {
            return;
        }
        let vtbl = unsafe { (*source).vtbl };
        if vtbl.is_null() {
            return;
        }
        if let Some(release) = unsafe { (*vtbl).release } {
            unsafe { release(source as *mut c_void) };
        }
    }
}

impl HostDisplay {
    /// The table the host offers, asking for v1 and then each draft before it in turn. `get_extension` is the host's own (CLAP: `clap_host.get_extension`, called with the host's
    /// pointer): it returns the host's table for an id, or null.
    ///
    /// # Safety
    /// What `get_extension` returns must be null or a table the host keeps valid, with its `size` set, for as long as the returned value is used.
    pub unsafe fn find(mut get_extension: impl FnMut(&CStr) -> *const c_void) -> Option<Self> {
        for id in [EXT_ID, EXT_ID_DRAFT5, EXT_ID_BEFORE, EXT_ID_BEFORE_THAT] {
            if let Some(found) = unsafe { Self::from_table(get_extension(id)) } {
                return Some(found);
            }
        }
        None
    }

    /// A table the host handed over, if it holds what every host of this draft has (the calls up to and including `assign_click`); a shorter or partial
    /// table is no extension. What came after is asked for entry by entry, so a plugin built with a newer header keeps all an older host offers.
    ///
    /// # Safety
    /// `table` must be null or point to a table whose first `size` bytes are readable, kept valid while the result is used.
    pub unsafe fn from_table(table: *const c_void) -> Option<Self> {
        if table.is_null() {
            return None;
        }
        let t = unsafe { &*(table as *const Table) };
        let needed = offset_of!(Table, assign_click) + size_of::<Option<unsafe extern "C" fn()>>();
        if (t.size as usize) < needed
            || t.generation.is_none()
            || t.get.is_none()
            || t.get_many.is_none()
            || t.get_colors.is_none()
            || t.assign_click.is_none()
        {
            return None;
        }
        Some(HostDisplay {
            table: table as *const Table,
        })
    }

    /// **DRAFT (alpha).** The table a VST3 host offers, asked of the host context (the `FUnknown` the plugin was given at `initialize`, or its editor's frame): one
    /// `queryInterface` for [`vst3::IID`], then `getTable`. The [`vst3::Hold`] is the reference that keeps the host's block alive; keep it as long as the table is used.
    /// `None`, with nothing held, for no context, no such interface, no table, or a table short of what every host of this draft has. Main thread.
    ///
    /// # Safety
    /// `context` must be null or a live `FUnknown*` of the host (a C++ object with the VST3 vtable layout).
    pub unsafe fn find_vst3(context: *mut c_void) -> Option<(Self, vst3::Hold)> {
        if context.is_null() {
            return None;
        }
        let vtbl = unsafe { (*(context as *mut vst3::Unknown)).vtbl };
        if vtbl.is_null() {
            return None;
        }
        let query = unsafe { (*vtbl).query_interface }?;
        let mut obj: *mut c_void = core::ptr::null_mut();
        let iid = vst3::IID;
        if unsafe { query(context, iid.as_ptr() as *const c_void, &mut obj) } != 0 || obj.is_null() {
            return None;
        }
        // a successful queryInterface has added a reference
        let source = obj as *mut vst3::TableSource;
        let table = unsafe {
            let v = (*source).vtbl;
            if v.is_null() {
                core::ptr::null()
            } else {
                match (*v).get_table {
                    Some(get) => get(obj),
                    None => core::ptr::null(),
                }
            }
        };
        match unsafe { Self::from_table(table) } {
            Some(found) => Some((found, vst3::Hold { source })),
            None => {
                unsafe { vst3::release(source) };
                None
            }
        }
    }

    fn table(&self) -> &Table {
        unsafe { &*self.table }
    }

    /// Whether the table is long enough to hold the entry that ends at `end` (an offset plus the entry's size).
    fn holds(&self, end: usize) -> bool {
        self.table().size as usize >= end
    }

    /// A number that moves whenever anything a plugin would draw from this changes, and otherwise stays put; never 0. Poll it each frame and re-read only
    /// when it moved. The live values (`base`, `live_offset`, `offset_left`, `offset_right`) never move it.
    pub fn generation(&self) -> u64 {
        let t = self.table();
        unsafe { (t.generation.unwrap())(t.ctx) }
    }

    /// Parameter `param_id`, or the quiet record when the host has nothing to say.
    pub fn read(&self, param_id: u32) -> ParamDisplay {
        let t = self.table();
        let mut raw = RawRecord {
            size: size_of::<RawRecord>() as u32,
            host_control: -1,
            ..Default::default()
        };
        if unsafe { (t.get.unwrap())(t.ctx, param_id, &mut raw) } {
            ParamDisplay::from_raw(&raw)
        } else {
            ParamDisplay::default()
        }
    }

    /// Parameters `ids` into `out` (the shorter of the two), from one snapshot, for an editor that reads every dial each frame. Every record is left whole:
    /// the host's, or the quiet one. True only when the host answered.
    pub fn read_many(&self, ids: &[u32], out: &mut [ParamDisplay]) -> bool {
        const CHUNK: usize = 32;
        let n = ids.len().min(out.len());
        for o in out.iter_mut().take(n) {
            *o = ParamDisplay::default();
        }
        let t = self.table();
        let mut answered = n > 0;
        let mut at = 0;
        while at < n {
            let take = (n - at).min(CHUNK);
            let mut raws = [RawRecord {
                size: size_of::<RawRecord>() as u32,
                host_control: -1,
                ..Default::default()
            }; CHUNK];
            if unsafe {
                (t.get_many.unwrap())(t.ctx, ids[at..].as_ptr(), take as u32, raws.as_mut_ptr())
            } {
                for i in 0..take {
                    out[at + i] = ParamDisplay::from_raw(&raws[i]);
                }
            } else {
                answered = false;
            }
            at += take;
        }
        answered
    }

    /// The host's colours; a role an older host does not write stays the fallback. False in the second place when they are the fallbacks.
    pub fn colors(&self) -> (HostColors, bool) {
        let fallback = HostColors::default();
        let t = self.table();
        let rgb8 = |c: Rgb| -> Rgb8 {
            Rgb8 {
                red: c.0,
                green: c.1,
                blue: c.2,
                reserved: 0,
            }
        };
        let mut raw = RawColors {
            size: size_of::<RawColors>() as u32,
            mapped: rgb8(fallback.mapped),
            modulated: rgb8(fallback.modulated),
            armed: rgb8(fallback.armed),
            left: rgb8(fallback.left),
            right: rgb8(fallback.right),
        };
        let got = unsafe { (t.get_colors.unwrap())(t.ctx, &mut raw) };
        if !got || (raw.size as usize) < offset_of!(RawColors, armed) + size_of::<Rgb8>() {
            return (fallback, false);
        }
        let rgb = |c: Rgb8| Rgb(c.red, c.green, c.blue);
        (
            HostColors {
                mapped: rgb(raw.mapped),
                modulated: rgb(raw.modulated),
                armed: rgb(raw.armed),
                left: rgb(raw.left),
                right: rgb(raw.right),
            },
            true,
        )
    }

    /// A press on parameter `param_id`: true when the host took it as the user's pick (start no edit), false otherwise (handle the press as always).
    pub fn assign_click(&self, param_id: u32) -> bool {
        let t = self.table();
        unsafe { (t.assign_click.unwrap())(t.ctx, param_id) }
    }

    /// A drag on parameter `param_id`: true when the host takes it (while assigning it sets how much the armed source moves the parameter). False with a
    /// host that has no such entry; then send the press to `assign_click`. `travel` is how far the whole drag has come as a share of the parameter's
    /// range, up positive (0 on `Begin`). The host suspends the assign itself while its own suspend key is held.
    pub fn assign_drag(&self, param_id: u32, phase: DragPhase, travel: f64) -> bool {
        let t = self.table();
        match t.assign_drag {
            Some(f)
                if self.holds(
                    offset_of!(Table, assign_drag) + size_of::<Option<unsafe extern "C" fn()>>(),
                ) =>
            unsafe { f(t.ctx, param_id, phase as u32, travel) },
            _ => false,
        }
    }

    /// Say once, per parameter, that this editor draws the parameter's control from the record's `base` (the host may then keep sending values over a hand).
    /// False with a host that has no such entry.
    pub fn draws_from_base(&self, param_id: u32) -> bool {
        let t = self.table();
        match t.draws_from_base {
            Some(f)
                if self.holds(
                    offset_of!(Table, draws_from_base)
                        + size_of::<Option<unsafe extern "C" fn()>>(),
                ) =>
            {
                unsafe { f(t.ctx, param_id) };
                true
            }
            _ => false,
        }
    }
}
