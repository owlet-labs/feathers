// SPDX-License-Identifier: MIT
//
// The demo plugin's own model: its parameters and what the editor and the audio share.

#pragma once

#include <clap/clap.h>

#include <array>
#include <atomic>
#include <cstdint>

namespace demo {

/// A parameter's id from its name, stable for as long as the name is.
constexpr clap_id idOf(const char* name) {
	uint32_t h = 0;
	for (const char* c = name; *c != 0; ++c) {
		h = h * 31u + static_cast<uint8_t>(*c);
	}
	return h & ~(1u << 31);
}

struct ParamSpec {
	const char* key;
	const char* name;
	double min;
	double max;
	double def;
	bool stepped;
};

enum Param : size_t { kRate, kDepth, kTone, kDrive, kMix, kShape, kSpread, kParamCount };

inline constexpr std::array<ParamSpec, kParamCount> kParams { {
	{ "rate", "Rate", 0.1, 20.0, 2.0, false },
	{ "depth", "Depth", 0.0, 1.0, 0.6, false },
	{ "tone", "Tone", 0.0, 1.0, 1.0, false },
	{ "drive", "Drive", 0.0, 1.0, 0.0, false },
	{ "mix", "Mix", 0.0, 1.0, 1.0, false },
	{ "shape", "Shape", 0.0, 3.0, 0.0, true },
	{ "spread", "Spread", 0.0, 1.0, 0.0, true },
} };

/// SHAPE IS NO PARAMETER OF THE FORMAT: a setting of our own, saved in our state, that a host knows by the declaration alone.
constexpr bool isParam(size_t at) { return at != kShape; }
inline constexpr uint32_t kFormatParams = kParamCount - 1;

/// What a hand in the editor did, waiting to go out to the host.
struct Gesture {
	uint16_t type = 0; ///< CLAP_EVENT_PARAM_VALUE, _GESTURE_BEGIN or _GESTURE_END
	size_t param = 0;
	double value = 0.0;
};

/// WHAT THE AUDIO AND THE EDITOR SHARE: the values, the oscillator's phase (turns, 0..1) and the editor's gestures (one writer, one reader).
struct Shared {
	std::array<std::atomic<double>, kParamCount> value {};
	/// What a host adds to each by modulation, in its units (level 3's control events; 0 where it adds nothing): to the left ear, and to the right where a
	/// control is stereo.
	std::array<std::atomic<double>, kParamCount> offset {};
	std::array<std::atomic<double>, kParamCount> offsetRight {};
	std::atomic<double> phase { 0.0 };
	/// How far the right channel's oscillator stands ahead of the left, in turns.
	std::atomic<double> ahead { 0.0 };
	static constexpr size_t kQueue = 128;
	std::array<Gesture, kQueue> queue {};
	std::atomic<size_t> head { 0 };
	std::atomic<size_t> tail { 0 };

	Shared() {
		for (size_t i = 0; i < kParamCount; ++i) {
			value[i].store(kParams[i].def, std::memory_order_relaxed);
		}
	}
	void say(const Gesture& g) {
		const size_t h = head.load(std::memory_order_relaxed);
		if (h - tail.load(std::memory_order_acquire) < kQueue) {
			queue[h % kQueue] = g;
			head.store(h + 1, std::memory_order_release);
		}
	}
	bool hear(Gesture* g) {
		const size_t t = tail.load(std::memory_order_relaxed);
		if (t == head.load(std::memory_order_acquire)) {
			return false;
		}
		*g = queue[t % kQueue];
		tail.store(t + 1, std::memory_order_release);
		return true;
	}
};

/// The oscillator's value, 0..1, `turns` into its cycle, in shape 0..3 (sine, triangle, square, saw).
float wave(double turns, int shape);

} // namespace demo
