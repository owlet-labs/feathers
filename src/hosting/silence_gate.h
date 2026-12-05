/*
 * Copyright © 2026 Owlet Records
 *
 * This file is part of Feathers.
 *
 * Feathers is free software: you can redistribute it and/or modify it under the terms of the GNU
 * General Public License as published by the Free Software Foundation,
 * either version 3 of the License, or (at your option) any later version.
 *
 * Feathers is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 * without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with Feathers. If not, see
 * <https://www.gnu.org/licenses/>.
 */

#pragma once

#include <algorithm>
#include <cstdint>

namespace feathers::hosting {

/// THE SILENCE GATE OF A HOSTED THIRD-PARTY PLUGIN. The host's rule is that "done" is decided by the exactly silent output of the whole chain, and our own devices reach exact
/// zero. A plugin we did not write often rings on at a floor nobody hears (a dither, a denormal-sized recirculation: 1e-8 .. 6e-8 measured in Dragonfly Reverb and Airwindows),
/// so a rack holding one never slept. The device that holds the plugin writes exact zeros for it once all of these hold, and the rule stays whole for everything after it.
///   - its input has been exactly silent for as long as the plugin's own reported tail (CLAP's tail extension, 0 when it has none: an infinite tail never closes the gate),
///   - no value, modulation or control event has gone to the plugin in the block,
///   - and the plugin's output peak has stayed below `kSilenceGateThreshold` for `kSilenceGateHoldSeconds` more.
/// The plugin is kept running behind a closed gate: one that wakes by itself is heard from the first block whose own output rises above the threshold (that block is passed
/// whole, the decision being made after the plugin has run it), and a block with input or an event opens the gate and is passed whole as well. A plugin that sustains above the
/// threshold by design keeps the gate open for ever: there is no timeout. No user setting yet.
inline constexpr float kSilenceGateThreshold = 3.1622777e-7f; ///< -130 dBFS peak: above the floors measured in third-party plugins (-144 .. -160 dBFS), far below anything heard
inline constexpr double kSilenceGateHoldSeconds = 1.0;        ///< how long the output stays below the threshold, after the plugin's reported tail, before the gate closes
inline constexpr uint32_t kSilenceGateInfiniteTail = 0xFFFFFFFFu;

class SilenceGate {
public:
	/// THE HOLD IN SAMPLES, for the rate the plugin runs at. Off the audio thread (activate).
	void configure(double sampleRate) {
		holdSamples_ = static_cast<uint64_t>(kSilenceGateHoldSeconds * sampleRate + 0.5);
		reset();
	}

	void reset() {
		belowFor_ = 0;
		closed_ = false;
	}

	/// ONE BLOCK, decided AFTER the plugin has run it: true when its output is to be written as exact zeros. `samplesSinceInput` counts the input's silence including this
	/// block (0 when this block's input sounded); `tail` is the plugin's reported tail in samples when `tailKnown`. No allocation, one comparison per block.
	[[nodiscard]] bool closes(bool inputHeard, bool eventsSent, float outputPeak, uint64_t samplesSinceInput, bool tailKnown, uint32_t tail, int frames) {
		// `!(peak < threshold)` is also true for a NaN peak: a plugin gone wrong is never silenced into looking quiet.
		if (inputHeard || eventsSent || !(outputPeak < kSilenceGateThreshold)) {
			belowFor_ = 0;
			closed_ = false;
			return false;
		}
		if (tailKnown && tail == kSilenceGateInfiniteTail) {
			belowFor_ = 0;
			closed_ = false;
			return false;
		}
		// THE TAIL FIRST, THEN THE HOLD: the output's quiet is counted from the block in which the plugin's own tail has run out.
		if (samplesSinceInput < (tailKnown ? static_cast<uint64_t>(tail) : 0ull)) {
			belowFor_ = 0;
			closed_ = false;
			return false;
		}
		belowFor_ = std::min<uint64_t>(belowFor_ + static_cast<uint64_t>(frames), kCap);
		closed_ = belowFor_ >= holdSamples_;
		return closed_;
	}

	[[nodiscard]] bool closed() const { return closed_; }

private:
	static constexpr uint64_t kCap = 1ull << 40;
	uint64_t holdSamples_ = 48000;
	uint64_t belowFor_ = 0;
	bool closed_ = false;
};

} // namespace feathers::hosting