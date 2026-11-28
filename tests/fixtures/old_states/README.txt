Old-state fixtures: patches WRITTEN BY THE OLD BINARY (main a3ef2ab27, built-in container macros).

Each scenario is a pair: <name>.state is the plugin's own state.save output; <name>.manifest is a text list of the
facts the old binary's own getters reported at save time (macro values, names, types, polarity, each route's target
device + control key, amount and transfer, host param ids and values) plus the first 64 left samples of a fixed
render (8 blocks; scenarios a-c: a held note 60 on the synth; d: a 220 Hz tone; e: a constant 0.5 input; f has none,
it is note-only). Compare renders within a bound, not bit for bit.

Regenerate ONLY on the old code: cmake -DFEATHERS_OLD_STATE_GEN=ON, build test_clap_render, test_rack_clap and
test_rack_plugin, then run each with -tc="OLD STATE*" and FEATHERS_OLD_STATE_DIR=<dir>. The generators
(generate_*.inc, common.inc) write only under that directory and skip themselves without it.
