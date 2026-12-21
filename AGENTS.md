# Notes for coding agents

This file is short on purpose. It points at the documents that hold the rules, so there is one copy of each.

## If you are changing Feathers itself

- **Read [`CLAUDE.md`](CLAUDE.md) first and follow it.** It is the contributor guide for people and agents alike:
  how to build and test, how to prove that a test proves something, and the engine, patch-state and UI rules the
  codebase relies on. Most of its rules exist because breaking them once produced a real defect.
- **Then [`CONTRIBUTING.md`](CONTRIBUTING.md)**: how to propose a change, code style, licence headers, and what a
  pull request should contain.
- **Building**: the [README](README.md#building).
- In short, the rules that catch agents most often:
  - build and run only the test binaries you touched while iterating, and run one case by name with
    `scripts/run-cases.sh <binary> "<case name>"`, never a bare `--test-case=`;
  - break the code a new test guards and watch the test go red before you believe a green;
  - assert the value a change is about, not that the output changed;
  - no allocation on the audio thread after activate;
  - a stored value is named by its key: rename a control and keep its key, change what its number means and give
    it a new one, and run `test_state_ledger` after any device edit;
  - `libs/` is vendored, except the device SDK: do not edit it in place.

## If you are adding Feathers support to a plugin

Read [`libs/feathers-device-sdk/AGENTS.md`](libs/feathers-device-sdk/AGENTS.md). It is the checklist for adopting
the opt-in from a plugin's side, in C, C++ or Rust, and it says which parts are stable and which are drafts.
