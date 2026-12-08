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

#include "fx/wavetable/wavetable_slot.h"
#include "fx/wavetable/wavetable_user.h"

namespace feathers::fx::wavetable {

/// THE DEVICE INSTANCE (shared by the render road in wavetable.cpp and the import and body roads in wavetable_user.cpp). The user table lives in the MAIN instance only; per-voice instances never
/// hold one (the FM holder reads the main storage), so outside an FM lane "Imported" is silent.
struct OpsWavetable {
	Settings state {};
	fmsource::GroupedVoice voice;
	double sampleRate = 48000.0;
	double noteHz = 261.6255653005986;
	float notePitch = 60.0f;
	size_t voiceSlot = 0;
	bool startPending = true;
	bool slaved = false;
	UserSlot user;

	[[nodiscard]] fmx::Controls controlsOf() const {
		fmx::Controls c;
		for (fmx::SlotControls& s : c.slot) {
			s = fmsource::offSlot();
		}
		c.slot[0] = slotControlsOf(state, nullptr);
		c.master = 1.0f;
		c.width = 0.0f;
		c.snap = false;
		return c;
	}
};

inline OpsWavetable& opsOf(void* storage) { return *static_cast<OpsWavetable*>(storage); }
inline const OpsWavetable& opsOf(const void* storage) { return *static_cast<const OpsWavetable*>(storage); }

} // namespace feathers::fx::wavetable
