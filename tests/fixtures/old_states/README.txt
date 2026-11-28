Old-state fixtures: patches WRITTEN BY THE OLD BINARY (main a3ef2ab27, built-in container macros).

Each scenario is a pair: <name>.state is the plugin's own state.save output; <name>.manifest is a text list of the
facts the old binary's own getters reported at save time (macro values, names, types, polarity, each route's target
device + control key, amount and transfer, host param ids and values) plus the first 64 left samples of a fixed

it is note-only). Compare renders within a bound, not bit for bit.

Regenerate ONLY on the old code: cmake -DFEATHERS_OLD_STATE_GEN=ON, build test_clap_render, test_rack_clap and
test_rack_plugin, then run each with -tc="OLD STATE*" and FEATHERS_OLD_STATE_DIR=<dir>. The generators
(generate_*.inc, common.inc) write only under that directory and skip themselves without it.

The render is taken FROM THE BLOB: a fresh old-binary plugin loads it, takes one settle (the synth scenarios) or one block and a main-thread visit,
then renders eight blocks. The instance built by hand renders differently (it carries the history of its own edits), so a case that loads a blob
cannot be compared against it.
