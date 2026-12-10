/*
 * Copyright © 2026 Owlet Records
 *
 * This file is part of Feathers.
 *
 * Feathers is free software: you can redistribute it and/or modify it under the
 * terms of the GNU General Public License as published by the Free Software Foundation,
 * either version 3 of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 * without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with this program.
 * If not, see <https://www.gnu.org/licenses/>.
 */

#pragma once

// THE WAVETABLE AS THE OSCILLATOR'S KIND, for the tests that were written against the separate Wavetable device: that device's names (its Settings, Param, row, tag, slot conversion and the imported-table API) read
// here as the Oscillator of kind Wavetable. Its parameters have the same names in the same roles, so a test keeps its shape; only what the kind makes different is spelled out (a Settings starts at kind Wavetable).

#include "dsp/wavetable_builtin.h"
#include "fx/fmsource/fm_source_slot.h"
#include "fx/fmsource/fm_source_types.h"
#include "fx/wavetable/wavetable_user.h"

namespace feathers::tests::wtd {

using namespace ::feathers::fx::wavetable; // the imported table's API: importFrames, hasImported, adoptedTable, kBodyOps and the rest

using Param = ::feathers::fx::fmsource::Param;
using Row = ::feathers::fx::fmsource::Row;
using ::feathers::fx::fmsource::kDescriptor;
using ::feathers::fx::fmsource::kImportedTable;
using ::feathers::fx::fmsource::kParamDescs;
using ::feathers::fx::fmsource::kTableNames;
using ::feathers::fx::fmsource::kTraits;
using ::feathers::fx::fmsource::rowOf;
using ::feathers::fx::fmsource::stateOf;
using ::feathers::fx::fmsource::kCoarseMaxSemitones;
using ::feathers::fx::fmsource::kFineMaxCents;
using ::feathers::fx::fmsource::kPitchOctMax;
using ::feathers::fx::fmsource::kPitchSemiMax;

/// An Oscillator's settings at kind Wavetable.
struct Settings : ::feathers::fx::fmsource::Settings {
	Settings() { kind = static_cast<int>(::feathers::fx::fmsource::Kind::Wavetable); }
	Settings(const ::feathers::fx::fmsource::Settings& o) : ::feathers::fx::fmsource::Settings(o) {}
};

/// The kernel's slot for a row (the imported table null reads as silence).
[[nodiscard]] inline fmx::SlotControls slotControlsOf(const ::feathers::fx::fmsource::Settings& s, const TableSet* imported) { return ::feathers::fx::fmsource::slotControlsOf(s, imported); }
[[nodiscard]] inline ::feathers::fx::fmsource::Settings oscillatorSettingsOf(const ::feathers::fx::fmsource::Settings& s) { return s; }

} // namespace feathers::tests::wtd
