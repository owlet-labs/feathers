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

#include "fx/sampler/sample_data.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <map>
#include <mutex>
#include <numbers>

namespace feathers::fx::sampler {

namespace {

std::atomic<long> gLive { 0 };
std::atomic<long> gLiveBuffers { 0 };
std::atomic<uint64_t> gSerial { 0 };
std::mutex gCacheMutex;
std::map<std::string, std::weak_ptr<const SampleBuffers>>& gCache() {
	static std::map<std::string, std::weak_ptr<const SampleBuffers>> cache;
	return cache;
}

double besselI0(double x) {
	double sum = 1.0;
	double term = 1.0;
	const double q = x * x / 4.0;
	for (int k = 1; k < 64; ++k) {
		term *= q / (static_cast<double>(k) * static_cast<double>(k));
		sum += term;
		if (term < sum * 1e-17) {
			break;
		}
	}
	return sum;
}

/// THE OCTAVE FILTER: a Kaiser-windowed sinc, 63 taps, passband to 0.2 and stopband from 0.25 of the input rate (where
/// the decimated rate's Nyquist is), so what folds at the 2:1 step is at least ~80 dB down.
constexpr int kOctaveTaps = 63;
constexpr int kOctaveHalf = kOctaveTaps / 2;
static_assert(kOctaveHalf <= static_cast<int>(kPad));

std::array<float, kOctaveTaps> octaveKernel() {
	std::array<float, kOctaveTaps> h {};
	constexpr double kCutoff = 0.225; // cycles per input sample: the middle of the 0.2 .. 0.25 transition
	constexpr double kBeta = 8.0;
	const double i0 = besselI0(kBeta);
	double sum = 0.0;
	for (int j = 0; j < kOctaveTaps; ++j) {
		const double t = static_cast<double>(j - kOctaveHalf);
		const double x = 2.0 * kCutoff * t;
		const double sinc = t == 0.0 ? 1.0 : std::sin(std::numbers::pi * x) / (std::numbers::pi * x);
		const double u = t / static_cast<double>(kOctaveHalf);
		const double w = besselI0(kBeta * std::sqrt(std::max(0.0, 1.0 - u * u))) / i0;
		h[static_cast<size_t>(j)] = static_cast<float>(2.0 * kCutoff * sinc * w);
		sum += 2.0 * kCutoff * sinc * w;
	}
	for (float& v : h) {
		v = static_cast<float>(v / sum); // unity at DC
	}
	return h;
}

/// ONE LEVEL DOWN: y[m] = sum_j h[j] x[2m + j - half], zeros outside the source (its padding).
SampleLevel halve(const SampleLevel& in, unsigned channels, const std::array<float, kOctaveTaps>& h) {
	SampleLevel out;
	out.frames = (in.frames + 1) / 2;
	for (unsigned c = 0; c < channels; ++c) {
		const std::vector<float>& x = in.ch[c];
		std::vector<float>& y = out.ch[c];
		y.assign(out.frames + 2 * kPad, 0.0f);
		for (size_t m = 0; m < out.frames; ++m) {
			const size_t centre = kPad + 2 * m;
			double acc = 0.0;
			for (int j = 0; j < kOctaveTaps; ++j) {
				acc += static_cast<double>(h[static_cast<size_t>(j)]) * x[centre + static_cast<size_t>(j) - static_cast<size_t>(kOctaveHalf)];
			}
			y[kPad + m] = static_cast<float>(acc);
		}
	}
	return out;
}

} // namespace

std::shared_ptr<const SampleBuffers> buildSampleBuffers(const Decoded& d) {
	if (d.error != LoadError::Ok || d.frames == 0 || d.left.size() < d.frames || (d.channels == 2 && d.right.size() < d.frames)) {
		return nullptr;
	}
	auto data = std::shared_ptr<SampleBuffers>(new SampleBuffers(), [](SampleBuffers* p) {
		delete p;
		gLiveBuffers.fetch_sub(1, std::memory_order_relaxed);
	});
	gLiveBuffers.fetch_add(1, std::memory_order_relaxed);
	data->rate = d.rate;
	data->channels = d.channels == 2 ? 2u : 1u;
	data->frames = d.frames;
	SampleLevel top;
	top.frames = d.frames;
	top.ch[0].assign(d.frames + 2 * kPad, 0.0f);
	std::copy(d.left.begin(), d.left.begin() + static_cast<std::ptrdiff_t>(d.frames), top.ch[0].begin() + kPad);
	if (data->channels == 2) {
		top.ch[1].assign(d.frames + 2 * kPad, 0.0f);
		std::copy(d.right.begin(), d.right.begin() + static_cast<std::ptrdiff_t>(d.frames), top.ch[1].begin() + kPad);
	}
	data->levels.reserve(static_cast<size_t>(kMaxLevels) + 1);
	data->levels.push_back(std::move(top));
	const std::array<float, kOctaveTaps> h = octaveKernel();
	while (static_cast<int>(data->levels.size()) <= kMaxLevels && data->levels.back().frames >= 2) {
		data->levels.push_back(halve(data->levels.back(), data->channels, h));
	}
	// THE PICTURE: the peak of each bucket, over both channels.
	data->peaks.assign(kPeakBuckets, 0.0f);
	const SampleLevel& l0 = data->levels.front();
	for (size_t b = 0; b < kPeakBuckets; ++b) {
		const size_t from = b * d.frames / kPeakBuckets;
		const size_t to = std::max(from + 1, (b + 1) * d.frames / kPeakBuckets);
		float peak = 0.0f;
		for (size_t i = from; i < to && i < d.frames; ++i) {
			for (unsigned c = 0; c < data->channels; ++c) {
				peak = std::max(peak, std::abs(l0.ch[c][kPad + i]));
			}
		}
		data->peaks[b] = peak;
		data->peak = std::max(data->peak, peak); // the buckets cover every frame
	}
	return data;
}

SampleData* makeSampleData(std::shared_ptr<const SampleBuffers> buffers, const std::string& name) {
	auto* data = new SampleData();
	gLive.fetch_add(1, std::memory_order_relaxed);
	data->serial = gSerial.fetch_add(1, std::memory_order_relaxed) + 1;
	data->buffers = std::move(buffers);
	data->name = name;
	return data;
}

void freeSampleData(SampleData* data) noexcept {
	if (data != nullptr) {
		delete data;
		gLive.fetch_sub(1, std::memory_order_relaxed);
	}
}

std::shared_ptr<const SampleBuffers> cachedBuffers(const std::string& key) {
	const std::lock_guard<std::mutex> lock(gCacheMutex);
	auto& cache = gCache();
	const auto it = cache.find(key);
	if (it == cache.end()) {
		return nullptr;
	}
	std::shared_ptr<const SampleBuffers> alive = it->second.lock();
	if (alive == nullptr) {
		cache.erase(it);
	}
	return alive;
}

void rememberBuffers(const std::string& key, const std::shared_ptr<const SampleBuffers>& buffers) {
	const std::lock_guard<std::mutex> lock(gCacheMutex);
	auto& cache = gCache();
	// THE DEAD GO FIRST, so the map holds no more entries than there are live buffers (plus this one).
	for (auto it = cache.begin(); it != cache.end();) {
		it = it->second.expired() ? cache.erase(it) : std::next(it);
	}
	cache[key] = buffers;
}

long liveSampleBuffersForTest() noexcept { return gLiveBuffers.load(std::memory_order_relaxed); }

long liveSampleDataForTest() noexcept { return gLive.load(std::memory_order_relaxed); }

SampleSlot::~SampleSlot() {
	collect();
	freeSampleData(pending_.exchange(nullptr, std::memory_order_acq_rel));
	freeSampleData(running_);
	running_ = nullptr;
	mirror_ = nullptr;
}

void SampleSlot::collect() noexcept {
	for (auto& slot : retired_) {
		freeSampleData(slot.exchange(nullptr, std::memory_order_acq_rel));
	}
}

void SampleSlot::post(SampleData* d) {
	collect();
	// ONE STILL WAITING is one the audio thread never took, so it is this thread's to free: the exchange hands it back to
	// exactly one owner.
	freeSampleData(pending_.exchange(d, std::memory_order_acq_rel));
	mirror_ = d;
}

void SampleSlot::adopt() noexcept {
	if (pending_.load(std::memory_order_acquire) == nullptr) {
		return;
	}
	std::atomic<SampleData*>* room = nullptr;
	for (auto& slot : retired_) {
		if (slot.load(std::memory_order_acquire) == nullptr) {
			room = &slot;
			break;
		}
	}
	if (room == nullptr) {
		return;
	}
	SampleData* next = pending_.exchange(nullptr, std::memory_order_acq_rel);
	if (next == nullptr) {
		return;
	}
	SampleData* old = running_;
	running_ = next;
	if (old != nullptr) {
		room->store(old, std::memory_order_release);
	}
}

} // namespace feathers::fx::sampler
