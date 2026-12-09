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

#include "fx/fmsource/fm_source_slot.h"
#include "fx/wavetable/wavetable_types.h"

namespace feathers::fx::wavetable {

/// THE OSCILLATOR'S SETTINGS THAT THE WAVETABLE SHARES (pitch, level, warps), so the one pitch and warp code serves both.
[[nodiscard]] inline fmsource::Settings oscillatorSettingsOf(const Settings& s) {
	fmsource::Settings o;
	o.enabled = s.enabled;
	o.level = s.level;
	o.coarse = s.coarse;
	o.fine = s.fine;
	o.pitchOct = s.pitchOct;
	o.pitchSemi = s.pitchSemi;
	o.warp = s.warp;
	o.ratioNum = s.ratioNum;
	o.ratioDen = s.ratioDen;
	o.stackCount = s.stackCount;
	o.stackDetune = s.stackDetune;
	o.stackSpread = s.stackSpread;
	return o;
}

/// ONE SLOT'S CONTROLS FROM A ROW: the Oscillator's pitch and level, read as a table slot of the chosen built-in at the Position. A table not built yet reads as null (silence).
[[nodiscard]] inline fmx::SlotControls slotControlsOf(const Settings& s, const TableSet* imported) {
	fmx::SlotControls a = fmsource::slotControlsOf(oscillatorSettingsOf(s));
	a.kind = fmx::Kind::Table;
	a.table = s.table == kImportedTable ? imported : ::feathers::wavetable::builtinSet(s.table);
	a.tableSerial = a.table != nullptr ? a.table->buildSerial() : 0;
	a.position = s.position;
	a.removeFundamental = s.removeFund;
	a.frameNormalize = s.frameNorm;
	return a;
}

} // namespace feathers::fx::wavetable
