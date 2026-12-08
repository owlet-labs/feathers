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

#include <array>
#include <cstddef>
#include <iterator>

// **WARP SLOTS: THE TYPE TABLE.** An oscillator has two warp slots; each is a TYPE, an AMOUNT and, for a type that listens to another oscillator, a SOURCE (an oscillator named by its letter, never by what it is).
// ONE TABLE, one row per type: a new type is a row here plus its function in the voice; the menus, the keys and the tests read this table. Wave 1 is the four ROUTES the FM Rack had as eighteen knobs:
// PM (the modulator moves the receiver's phase, an index in cycles: what the old "FM" knob did), AM and RM (the receiver times the modulator). True frequency modulation is a later row.

namespace feathers::fx::fmsource {

inline constexpr size_t kWarpSlots = 2;

/// HOW A TYPE REACHES THE VOICE: which cell of the route (`fmx::Route`) its amount fills, or none (a type that only bends its own phase).
enum class WarpRoute : int { None, Pm, Am, Ring };

struct WarpType {
	const char* name;
	bool needsSource;
	WarpRoute route;
	/// WHAT AMOUNT 1 MEANS: the route's value at the top of the knob (PM: an index of this many cycles of phase).
	float fullScale;
	const char* tooltip;
};

inline constexpr WarpType kWarpTypes[] = {
    {"Off", false, WarpRoute::None, 0.0f, "No warp."},
    {"PM", true, WarpRoute::Pm, 4.0f, "Phase modulation: the chosen oscillator moves this one's phase. At full, the modulator at full level moves it four cycles."},
    {"AM", true, WarpRoute::Am, 1.0f, "Amplitude modulation: the chosen oscillator's signal scales this one's level."},
    {"RM", true, WarpRoute::Ring, 1.0f, "Ring modulation: this oscillator is multiplied by the chosen oscillator's signal."},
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

/// WHETHER A WARP IS HEARD BY THE OSCILLATOR IN `lane`.
[[nodiscard]] constexpr bool warpActive(const Warp& w, size_t lane) {
	return w.type > 0 && w.type < kWarpTypeCount && kWarpTypes[w.type].route != WarpRoute::None && warpSourceLane(w, lane) >= 0;
}

} // namespace feathers::fx::fmsource