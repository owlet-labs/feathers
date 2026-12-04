# optin-guest

Level 1 is stable (v1): the host keeps answering it through the 0.x line and one major version after, and its table and records only ever grow at the end. This crate asks
for v1 first and then for the drafts before it. (Levels 2 and 3 of the opt-in are alpha; this crate has nothing of them.)

Level 1 of the opt-in (`include/guest/param_mod_display.h`), for a plugin written in Rust. It has no dependencies and no framework: give it the host's
`get_extension` and it hands back the table, then reads a parameter's record, the host's colours, whether the user is assigning, and offers the host a click or a
drag. Every entry is used only inside the table's own `size`, so a shorter or a longer host table is safe, and without the extension nothing is drawn or taken.

MIT-licensed, like the headers. `cargo test` runs the behaviour against a fake host and checks the layout of every struct against the C header itself.
