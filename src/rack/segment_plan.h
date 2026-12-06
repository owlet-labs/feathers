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

#include <cstddef>
#include <cstdint>

// THE LANE AS AN ORDERED RUN OF SEGMENTS — a pure function of the chain's audio devices, in chain order.
//
// Each audio device is either per voice this block (its Poly switch is on and it has voices) or on the bus.
// Read in chain order that makes three roles, and the role is a fact about where the device stands, not a
// second setting:
//   PerVoice — a Poly device with no bus device before it: its input is the voices' own audio.
//   Shared   — a bus device: its input is one signal, and it hands on one signal.
//   FanOut   — a Poly device after a bus device: its input is one shared signal. TODAY THE ENGINE STILL RUNS IT
//              INSIDE THE VOICES, BEFORE THE SUM, so it is the device that runs earlier in time than the chain
//              shows. This role is what a later stage instances per note over that one signal.
// Nothing here changes what runs. The engine renders as it always has; this only says, per block, which
// devices are out of time order, so that the change can be made and checked against it.
//
// A container that answers "something inside me is per voice" counts as Poly here; what lies inside it is
// planned by its own engine.
namespace feathers::rack {

enum class Role : uint8_t { Shared = 0, PerVoice = 1, FanOut = 2 };

/// What one audio device is this block, for the classifier. Legacy is a Poly device the engine keeps in the voice stage
/// wherever it stands (a container, a latent device, one with a chain site): it takes the voice stage's place in the
/// plan and does not make what follows it "after a bus device".
/// A Source is a `Traits::source` device: always per voice, never a bus device and never after one, and it does not make what follows it "after a
/// bus device".
enum class Item : uint8_t { Bus = 0, Poly = 1, Legacy = 2, Source = 3 };

struct PlanSummary {
	uint32_t perVoice = 0; ///< devices whose role is PerVoice
	uint32_t fanOut = 0;   ///< devices whose role is FanOut (out of time order today)
	uint32_t shared = 0;   ///< devices whose role is Shared
	uint32_t segments = 0; ///< maximal runs of one role; consecutive FanOut devices are one run
	uint32_t source = 0;   ///< source devices (role PerVoice, not counted in perVoice)
	uint32_t legacy = 0;   ///< Poly devices kept in the voice stage wherever they stand (role PerVoice, not counted in perVoice)
	[[nodiscard]] bool anyPoly() const noexcept { return perVoice + fanOut + legacy + source != 0; }
	[[nodiscard]] bool misordered() const noexcept { return fanOut != 0; }
	bool operator==(const PlanSummary&) const noexcept = default;
};

/// Streams a chain's audio devices in chain order. No allocation, no state beyond four integers.
class SegmentClassifier {
public:
	/// `sharedInput`: the signal entering the chain is already one shared signal (a container handed one), so every Poly device in it is after a bus device.
	explicit SegmentClassifier(bool sharedInput = false) noexcept : sharedSeen_(sharedInput) {}
	/// Whether a bus device (or a shared input) stands before the next device.
	[[nodiscard]] bool sharedSeen() const noexcept { return sharedSeen_; }
	/// The role of the next device, and the summary updated.
	Role next(Item item) noexcept {
		Role role = Role::Shared;
		if (item == Item::Source) {
			role = Role::PerVoice;
			++sum_.source;
		}
		else if (item == Item::Legacy) {
			role = Role::PerVoice;
			++sum_.legacy;
		}
		else if (item == Item::Bus) {
			sharedSeen_ = true;
			++sum_.shared;
		}
		else if (sharedSeen_) {
			role = Role::FanOut;
			++sum_.fanOut;
		}
		else {
			role = Role::PerVoice;
			++sum_.perVoice;
		}
		if (!any_ || role != last_) {
			++sum_.segments;
		}
		any_ = true;
		last_ = role;
		return role;
	}
	[[nodiscard]] const PlanSummary& summary() const noexcept { return sum_; }

private:
	PlanSummary sum_ {};
	Role last_ = Role::Shared;
	bool sharedSeen_ = false;
	bool any_ = false;
};

} // namespace feathers::rack
