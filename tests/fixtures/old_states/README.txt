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

THE SYNTH'S OWN MACROS (synth_*.state / .manifest, the five blobs): written by the build in which the synth's four macros are host parameters
0x80/0x90/0xA0/0xB0, their polarity/type/name a block of the state, and every route from one a core source. Built through the plugin's own roads (devices
through the test extension, a stream spliced from the plugin's own save with the chains and macros blocks replaced by the product's writers, state.load, the
host values written as host events) and saved by the plugin's own state.save; the manifest is READ FROM A FRESH PLUGIN that loaded the blob. Facts are text
lines (macro values/names/types/polarity, every route's ends, amount and curve, the engine's base and resolved values for the probes the manifest names)
and two stored renders (eight blocks after a load, and 200 blocks later). Regenerate only on the code they describe: -DFEATHERS_OLD_STATE_GEN=ON, build
test_clap_render, run the "SYNTH MACRO FIXTURES" cases with FEATHERS_OLD_STATE_DIR=<dir>. Where a macro lives is read by two functions in
synth_macros_facts.inc (readMacroStructure, readMacroRoutes); a stage that moves the macros repoints those.
