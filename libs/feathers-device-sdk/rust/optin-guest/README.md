# optin-guest

ALPHA. This crate follows a draft extension: it may change without notice, and a plugin built against an earlier draft gets no fallback. Do not ship a plugin
against it yet.

Level 1 of the opt-in (`include/guest/param_mod_display.h`), for a plugin written in Rust. It has no dependencies and no framework: give it the host's
`get_extension` and it hands back the table, then reads a parameter's record, the host's colours, whether the user is assigning, and offers the host a click or a
drag. Every entry is used only inside the table's own `size`, so a shorter or a longer host table is safe, and without the extension nothing is drawn or taken.

MIT-licensed, like the headers. `cargo test` runs the behaviour against a fake host and checks the layout of every struct against the C header itself.
