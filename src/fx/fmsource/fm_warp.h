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
 *
 * --- Additional terms under GNU GPL version 3 section 7 ---
 * This file requires preservation of the above copyright notice and author attribution
 * in all copies or substantial portions of this file.
 */

#pragma once

#include "dsp/fm_phase_warps.h"

#include <array>
#include <cstddef>
#include <iterator>

// **WARP SLOTS: THE TYPE TABLE.** An oscillator has two warp slots; each is a TYPE, an AMOUNT and, for a type that listens to another oscillator, a SOURCE (an oscillator named by its letter, never by what it is).
// ONE TABLE, one row per type: a new type is a row here plus its function in the voice; the menus, the keys and the tests read this table. Wave 1 is the four ROUTES the FM Rack had as eighteen knobs:
// PM (the modulator moves the receiver's phase, an index in cycles: what the old "FM" knob did), AM and RM (the receiver times the modulator). True frequency modulation is a later row.

namespace feathers::fx::fmsource {

inline constexpr size_t kWarpSlots = 2;

/// HOW A TYPE REACHES THE VOICE: which cell of the route (`fmx::Route`) its amount fills, PHASE (it bends the oscillator's own read, `dsp/fm_phase_warps.h`), or none (Off).
enum class WarpRoute : int { None, Pm, Am, Ring, Phase };

struct WarpType {
	const char* name;
	bool needsSource;
	WarpRoute route;
	/// WHAT AMOUNT 1 MEANS: the route's value at the top of the knob (PM: an index of this many cycles of phase).
	float fullScale;
	const char* tooltip;
	/// A `WarpRoute::Phase` type's function.
	fmwarp::PhaseWarp phase = fmwarp::PhaseWarp::None;
};

inline constexpr WarpType kWarpTypes[] = {
    {"Off", false, WarpRoute::None, 0.0f, "No warp."},
    {"PM", true, WarpRoute::Pm, 4.0f, "Phase modulation: the chosen oscillator moves this one's phase. At full, the modulator at full level moves it four cycles."},
    {"AM", true, WarpRoute::Am, 1.0f, "Amplitude modulation: the chosen oscillator's signal scales this one's level."},
    {"RM", true, WarpRoute::Ring, 1.0f, "Ring modulation: this oscillator is multiplied by the chosen oscillator's signal."},
    {"Bend", false, WarpRoute::Phase, 1.0f, "Bends both halves of the cycle toward its middle, the same on each side. At full the read moves up to 8 times faster.", fmwarp::PhaseWarp::Bend},
    {"Asym", false, WarpRoute::Phase, 1.0f, "Bends the whole cycle to one side. At full the read moves up to 8 times faster.", fmwarp::PhaseWarp::Asym},
    {"Pulse width", false, WarpRoute::Phase, 1.0f, "Squeezes the cycle into the start of the period and holds for the rest. At full it takes one eighth of the period.", fmwarp::PhaseWarp::PulseWidth},
    {"Sync window", false, WarpRoute::Phase, 1.0f, "Reads the cycle 1 to 8 times a period, restarting each period, faded out over the last eighth before the restart.", fmwarp::PhaseWarp::SyncWindow},
    {"Mirror", false, WarpRoute::Phase, 1.0f, "Reads the cycle forward and then back. The amount places the turn; 50% is the middle. It mirrors at every amount.", fmwarp::PhaseWarp::Mirror},
    {"Filter", false, WarpRoute::Phase, 1.0f, "A resonance at 1 to 8 times the note: the cycle read that many times a period, decaying to each restart.", fmwarp::PhaseWarp::Filter},
    {"Clip", false, WarpRoute::Phase, 1.0f, "Drives the read up to 4 times about the middle of the cycle and holds the ends flat.", fmwarp::PhaseWarp::Clip},
    {"Fold", false, WarpRoute::Phase, 1.0f, "Drives the read up to 4 times about the middle of the cycle and folds it back at each end.", fmwarp::PhaseWarp::Fold},
    {"Quantize", false, WarpRoute::Phase, 1.0f, "Reads the cycle in steps: 2048 steps at the bottom of the knob, 4 at the top.", fmwarp::PhaseWarp::Quantize},
    {"PD", false, WarpRoute::Phase, 1.0f, "Phase distortion: reads the first half of the cycle faster and the second slower. At full the first half takes one twentieth of the period.", fmwarp::PhaseWarp::PhaseDist},
    {"Hard sync", false, WarpRoute::Phase, 1.0f, "Reads the cycle faster, from 1 to 8 times, and starts it again each time the oscillator's own cycle begins, as an oscillator synced to a master does.", fmwarp::PhaseWarp::Sync},
    {"Flip", false, WarpRoute::Phase, 1.0f, "Turns the sound upside down from a point in the cycle to its end; the point moves from the end (nothing) to the start (the whole cycle) as the knob goes up.", fmwarp::PhaseWarp::Flip},
};
inline constexpr int kWarpTypeCount = static_cast<int>(std::size(kWarpTypes));

/// THE TYPE NAMES AS A CHOICE'S LABELS (stored by label), built from the table so the two cannot drift.
inline constexpr std::array<const char*, std::size(kWarpTypes)> kWarpTypeNames = [] {
	std::array<const char*, std::size(kWarpTypes)> a {};
	for (size_t i = 0; i < a.size(); ++i) {
		a[i] = kWarpTypes[i].name;
	}
	return a;
}();
/// WHERE A WARP LISTENS: Normal (the next lane), None, or a lane by its letter. A LANE, never what is in it.
inline constexpr const char* kWarpSourceNames[] = { "Normal", "None", "Lane A", "Lane B", "Lane C", "Lane D" };
inline constexpr int kWarpSourceNormal = 0;
inline constexpr int kWarpSourceNone = 1;
inline constexpr int kWarpSourceLaneA = 2;
inline constexpr int kWarpSourceCount = static_cast<int>(std::size(kWarpSourceNames));
inline constexpr int kWarpLanes = 4;

/// ONE WARP SLOT'S ROW.
struct Warp {
	int type = 0;        ///< an index into kWarpTypes
	float amount = 0.0f; ///< 0..1, of the type's full scale
	int in = kWarpSourceNormal;
	float var = 0.0f;    ///< a second shape for a type that has one; no type does yet, so no surface shows it

	friend bool operator==(const Warp&, const Warp&) = default;
};

/// THE LANE A WARP OF THE OSCILLATOR IN `lane` HEARS, or -1: Normal is the next lane (no skipping past an empty one), and only a LATER lane than the receiver's can be heard.
[[nodiscard]] constexpr int warpSourceLane(const Warp& w, size_t lane) {
	const int from = w.in == kWarpSourceNormal ? static_cast<int>(lane) + 1 : w.in >= kWarpSourceLaneA ? w.in - kWarpSourceLaneA : -1;
	return from > static_cast<int>(lane) && from < kWarpLanes ? from : -1;
}

/// THE PHASE WARP A SLOT ASKS FOR, or None (Off, or a route). It needs no source and is the same in every lane.
[[nodiscard]] constexpr fmwarp::PhaseWarp phaseWarpOf(const Warp& w) { return w.type > 0 && w.type < kWarpTypeCount ? kWarpTypes[w.type].phase : fmwarp::PhaseWarp::None; }

/// WHETHER A ROUTED WARP IS HEARD BY THE OSCILLATOR IN `lane` (a phase warp is no route).
[[nodiscard]] constexpr bool warpActive(const Warp& w, size_t lane) {
	return w.type > 0 && w.type < kWarpTypeCount && kWarpTypes[w.type].route != WarpRoute::None && kWarpTypes[w.type].route != WarpRoute::Phase && warpSourceLane(w, lane) >= 0;
}

} // namespace feathers::fx::fmsource