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

#include "dsp/wavetable.h"

#include "pffft/pffft.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <memory>
#include <vector>

namespace feathers {

namespace {

std::atomic<uint64_t> gSerial { 0 };

/// A pffft real setup and two aligned work buffers of one length, freed with the scope.
struct Fft {
	explicit Fft(int n)
	    : n(n), setup(pffft_new_setup(n, PFFFT_REAL)), a(static_cast<float*>(pffft_aligned_malloc(sizeof(float) * static_cast<size_t>(n)))),
	      b(static_cast<float*>(pffft_aligned_malloc(sizeof(float) * static_cast<size_t>(n)))) {}
	~Fft() {
		pffft_aligned_free(a);
		pffft_aligned_free(b);
		pffft_destroy_setup(setup);
	}
	Fft(const Fft&) = delete;
	Fft& operator=(const Fft&) = delete;
	int n;
	PFFFT_Setup* setup;
	float* a;
	float* b;
};

} // namespace

std::shared_ptr<const TableSet> TableSet::build(const float* frames, int frameCount) {
	if (frames == nullptr || frameCount < 1 || frameCount > kMaxFrames) {
		return nullptr;
	}
	constexpr int kN = kSourceLength;
	// The source's spectrum, per frame, in pffft's ordered real layout: [Re0, Re(N/2), Re1, Im1, Re2, Im2, ...] (Im with the e^-i sign). Kept as doubles-of-float: pffft is single precision.
	Fft src(kN);
	std::vector<std::unique_ptr<Fft>> inv;
	inv.reserve(kMips);
	for (int m = 0; m < kMips; ++m) {
		inv.push_back(std::make_unique<Fft>(mipLength(m)));
	}
	std::vector<float> spectra(static_cast<size_t>(frameCount) * kN);
	double peak = 0.0;
	for (int f = 0; f < frameCount; ++f) {
		const float* x = frames + static_cast<size_t>(f) * kN;
		std::copy(x, x + kN, src.a);
		pffft_transform_ordered(src.setup, src.a, src.b, nullptr, PFFFT_FORWARD);
		src.b[0] = 0.0f; // the DC is dropped
		std::copy(src.b, src.b + kN, spectra.begin() + static_cast<ptrdiff_t>(f) * kN);
		// The peak of what the table will hold: the source less its mean.
		double mean = 0.0;
		for (int i = 0; i < kN; ++i) {
			mean += static_cast<double>(x[i]);
		}
		mean /= kN;
		for (int i = 0; i < kN; ++i) {
			peak = std::max(peak, std::fabs(static_cast<double>(x[i]) - mean));
		}
	}
	std::shared_ptr<TableSet> t(new TableSet());
	t->frames_ = frameCount;
	t->scale_ = peak > 1.0 ? static_cast<float>(1.0 / peak) : 1.0f;
	t->data_.assign(static_cast<size_t>(frameCount) * kFrameStride, 0.0f);
	for (int f = 0; f < frameCount; ++f) {
		const float* s = spectra.data() + static_cast<size_t>(f) * kN;
		for (int m = 0; m < kMips; ++m) {
			Fft& g = *inv[static_cast<size_t>(m)];
			const int len = g.n;
			const int keep = kShapesTopHarmonics >> m; // harmonics 1..keep
			std::fill_n(g.a, len, 0.0f);
			// Harmonic k of the source is harmonic k of the row (both are one cycle). The backward transform is unscaled and sums a coefficient twice (it adds its mirror), so a row coefficient is the
			// source's divided by the source length: x[n] = (2/N) sum_k (Re X_k cos - Im X_k sin) comes back as sum_k 2 (Re Y_k cos - Im Y_k sin) with Y = X / N.
			const float norm = t->scale_ * static_cast<float>(1.0 / kN);
			for (int k = 1; k < kN / 2 && k <= keep; ++k) {
				g.a[2 * k] = s[2 * k] * norm;
				g.a[2 * k + 1] = s[2 * k + 1] * norm;
			}
			if (keep >= kN / 2) {
				// The source's Nyquist (harmonic 1024) is a lone cosine of amplitude Re X / N; in a longer row it is an ordinary harmonic, so half goes to each side of the mirror.
				g.a[2 * (kN / 2)] = s[1] * norm * 0.5f;
			}
			pffft_transform_ordered(g.setup, g.a, g.b, nullptr, PFFFT_BACKWARD);
			float* row = t->data_.data() + static_cast<size_t>(f) * kFrameStride + mipOffset(m);
			std::copy(g.b, g.b + len, row);
			row[len] = row[0];
		}
	}
	t->serial_ = gSerial.fetch_add(1, std::memory_order_relaxed) + 1;
	return t;
}

} // namespace feathers
