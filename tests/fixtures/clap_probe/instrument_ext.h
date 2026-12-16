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

#include <clap/clap.h>

#include <array>
#include <cstdint>

// THE INSTRUMENT PROBE'S OWN DECLARATION — what a test may assume about it without asking the code that hosts it. The probe is a polyphonic
// instrument: it declares NO audio input, one stereo output and one CLAP-dialect note input; a note on starts a voice at the SAMPLE the event
// names (the voice is `kAmplitude * cos(2 pi f t)`, so its first sample is `kAmplitude`, never zero), a note off starts a linear fade of
// `kReleaseSamples`, a choke ends a voice at once; the frequency is `440 * 2^((key - 69) / 12)`. It reports, through its test extension, every
// event it was handed with the sample it fell on, how many audio inputs each block carried, and whether an event list ever went back in time.

namespace feathers::test::instrument {

inline constexpr const char* kPluginId = "test.feathers.probe.instrument";
inline constexpr const char* kExtensionId = "feathers.test.instrument";
inline constexpr double kAmplitude = 0.25;
inline constexpr uint32_t kReleaseSamples = 480;

/// ONE EVENT THE PLUGIN WAS HANDED, in the order it was handed.
struct Event {
	uint16_t type = 0; ///< CLAP's event type id
	int32_t noteId = -1;
	int16_t port = 0;
	int16_t channel = 0;
	int16_t key = 0;
	int32_t expressionId = -1;
	double value = 0.0; ///< a note event's velocity; an expression's value
	uint32_t time = 0;  ///< the event's offset inside its block
	uint64_t frame = 0; ///< the sample it fell on, counted from the first block this instance processed
	uint32_t block = 0; ///< which block it came in
	std::array<uint8_t, 3> midi {}; ///< a CLAP_EVENT_MIDI's bytes as handed (a note or not; any other MIDI message is recorded too, with `channel` from its status and no voice change)
};

struct Extension {
	uint32_t (*logged)(const clap_plugin* plugin);
	void (*event)(const clap_plugin* plugin, uint32_t index, Event* out);
	void (*clear)(const clap_plugin* plugin);
	/// How many voices make sound now (started and not yet faded out).
	uint32_t (*sounding)(const clap_plugin* plugin);
	/// The `audio_inputs_count` of the last block.
	uint32_t (*audioInputsSeen)(const clap_plugin* plugin);
	/// How many events came with a time earlier than the one before them in the same block.
	uint32_t (*outOfOrder)(const clap_plugin* plugin);
	uint32_t (*resets)(const clap_plugin* plugin);
	uint32_t (*blocks)(const clap_plugin* plugin);
	/// The most frames in a block.
	uint32_t (*longestBlock)(const clap_plugin* plugin);
	/// A CONSTANT ADDED TO EVERY OUTPUT SAMPLE, voices or none, from now on (0 turns it off): the idle ring of a plugin that never goes quiet by itself.
	void (*setFloor)(const clap_plugin* plugin, double value);
	/// The largest absolute sample among the audio inputs of the last block (0 when it had none, or was handed silence).
	float (*inputPeak)(const clap_plugin* plugin);
};

} // namespace feathers::test::instrument
