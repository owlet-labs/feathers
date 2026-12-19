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

// A SAMPLE FOR EVERY SWEEP THAT MEETS THE SAMPLER. A Sampler with no file is silent, so a sweep that builds every device from the registry would
// see a wire and call its controls dead, its reset blind, its tail absent. Each such fixture hands the Sampler this file through the device's real
// file road (`fx::sampler::loadFile`, the editor's), written once per process to the system temp folder and never to a user's sample folder.
//
// THE FILE IS SHORT ON PURPOSE, AND NO SHORTER: 3000 stereo frames at 48 kHz (62.5 ms). Long enough that the varied row's region (a fifth of it,
// read about four and a half times the file's rate) is still playing after a sweep's 64-frame warm-up; short enough that a probe of 1024 frames
// at a note two octaves up (four times the rate) runs off its end, so Loop, Loop Start and Loop End are heard (`framesFor` gives the Sampler 1024). Its two ears differ, nothing in it is exactly zero, and it is the same
// samples on every run (a sine under a fixed noise sequence, falling to a tenth of its level).

#include "device/device.h"
#include "fx/sampler/sample_file.h"
#include "fx/sampler/sampler_types.h"

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

namespace feathers::test {

inline constexpr size_t kFixtureSampleFrames = 3000;

/// THE FIXTURE SAMPLE'S PATH, written on first use (IEEE float, stereo, 48 kHz, from the format's own layout).
inline const std::string& fixtureSamplePath() {
	static const std::string path = [] {
#if defined(_WIN32)
		const int pid = _getpid();
#else
		const int pid = static_cast<int>(::getpid());
#endif
		const std::filesystem::path p = std::filesystem::temp_directory_path() / ("feathers-fixture-sample-" + std::to_string(pid) + ".wav");
		std::vector<uint8_t> b;
		const auto put = [&b](uint64_t v, int n) {
			for (int i = 0; i < n; ++i) {
				b.push_back(static_cast<uint8_t>(v >> (8 * i)));
			}
		};
		const auto tag = [&b](const char* t) { b.insert(b.end(), t, t + 4); };
		const uint64_t data = kFixtureSampleFrames * 2 * 4;
		tag("RIFF");
		put(36 + data, 4);
		tag("WAVE");
		tag("fmt ");
		put(16, 4);
		put(3, 2);
		put(2, 2);
		put(48000, 4);
		put(48000 * 8, 4);
		put(8, 2);
		put(32, 2);
		tag("data");
		put(data, 4);
		uint32_t s = 0x5a3c1e7bu;
		for (size_t i = 0; i < kFixtureSampleFrames; ++i) {
			const double t = static_cast<double>(i);
			const double fall = 1.0 - 0.9 * t / static_cast<double>(kFixtureSampleFrames);
			s = s * 1664525u + 1013904223u;
			const double noise = static_cast<double>(static_cast<int32_t>(s >> 8) % 2001 - 1000) / 1000.0;
			const float l = static_cast<float>(fall * (0.5 * std::sin(0.071 * t) + 0.2 * noise) + 0.01);
			const float r = static_cast<float>(fall * (0.5 * std::sin(0.113 * t + 0.4) - 0.2 * noise) - 0.01);
			for (const float v : { l, r }) {
				uint32_t bits = 0;
				std::memcpy(&bits, &v, 4);
				put(bits, 4);
			}
		}
		std::ofstream out(p, std::ios::binary | std::ios::trunc);
		out.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
		return p.string();
	}();
	return path;
}

/// THE BODY A PATCH HOLDS FOR A SAMPLER THAT PLAYS THE FIXTURE FILE: its pointer (path, size, FNV-1a 64 over the bytes), for a fixture that builds
/// the device through a host's provision with bodies — the patch road.
inline std::vector<uint8_t> fixtureSampleBody() {
	const std::string& path = fixtureSamplePath();
	std::ifstream in(path, std::ios::binary);
	const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	const fx::sampler::SamplePointer p = fx::sampler::pointerFor(std::filesystem::canonical(path).string(), bytes.size(),
	                                                             fx::sampler::fnv1a64(bytes.data(), bytes.size()), fx::sampler::sampleRoot());
	return fx::sampler::encodePointer(true, p);
}

/// WHETHER `d` IS A SAMPLER (the lane's, or the engine's root source).
inline bool isSampler(const device::Descriptor& d) {
	return device::sameTag(d.traits.tag, fx::sampler::kTraits.tag) || device::sameTag(d.traits.tag, fx::sampler::kEngineTraits.tag);
}

/// HAND A SAMPLER INSTANCE (a bus instance: the one that owns the sample) THE FIXTURE FILE, on the patch road (its body: the pointer, which the device
/// follows to the file and checks by size and hash); nothing for any other device. True if it took. The road a loaded patch takes, and the one a sweep
/// building thousands of instances can afford: an unchanged file is decoded once and its buffers shared (`fx::sampler::cachedBuffers`).
inline bool giveFixtureSample(const device::Descriptor& d, void* storage) {
	if (storage == nullptr || !isSampler(d) || d.body == nullptr || d.body->loadState == nullptr) {
		return false;
	}
	static const std::vector<uint8_t> body = fixtureSampleBody();
	return d.body->loadState(storage, body.data(), body.size()) && fx::sampler::hasSample(storage);
}

/// THE SAME FOR THE DEVICE `id` OF A LANE (a `LaneRack`, or anything with its `slotOf` and `engineForTest`).
template <typename Lane>
bool giveFixtureSampleIn(const Lane& lane, DeviceInstanceId id) {
	const size_t slot = lane.slotOf(id);
	const auto& engine = lane.engineForTest();
	if (slot >= engine.slotCount()) {
		return false;
	}
	const auto& held = engine.slotAtLane(slot);
	const device::Descriptor* d = held.desc.load(std::memory_order_acquire);
	return d != nullptr && giveFixtureSample(*d, held.storage.get());
}

} // namespace feathers::test
