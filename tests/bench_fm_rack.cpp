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
// THE FM RACK'S PRICE, PIECE BY PIECE — NOT A TEST (no add_test), bench_render's posture: microseconds per 256-frame block of ONE voice, for the same patch (A saw+sine, B a sine modulator at a fifth at level 0, D a sub at 0.3,
// FM 0.6 from B into A) three ways: the engine's voice alone (`fmx::Voice`, in the 32-sample calls it takes), behind `GroupedVoice` (any call length, the road a lone FM Source uses), and through the whole
// holder (`FmRack`'s per-voice pass: joint render, the lanes, the sum). The difference between the rows is what each layer costs. Usage: bench_fm_rack [blocks] [voices].

#include "dsp/fm_voice.h"
#include "dsp/halfband.h"
#include "fx/fmrack/fm_rack_types.h"
#include "fx/fmsource/fm_source_slot.h"
#include "rack/inner_chain.h"
#include "rack/rack_bridge.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <vector>

namespace {

namespace fr = feathers::fx::fmrack;
namespace fs = feathers::fx::fmsource;
namespace fmx = feathers::fmx;
using feathers::DeviceInstanceId;

constexpr double kRate = 48000.0;
constexpr int kBlock = 256;

const feathers::device::Descriptor* findFmSource(void*, const char* tag) {
	return feathers::device::sameTag(tag, fs::kTraits.tag) ? &fs::kDescriptor : nullptr;
}

std::array<fs::Settings, 4> patch() {
	std::array<fs::Settings, 4> lane {};
	lane[0].saw = 1.0f;
	lane[1].coarse = static_cast<float>(12.0 * std::log2(1.5));
	lane[1].level = 0.0f;
	lane[2].kind = static_cast<int>(fs::Kind::Noise);
	lane[2].level = 0.0f;
	lane[2].enabled = false;
	lane[3].kind = static_cast<int>(fs::Kind::Sub);
	lane[3].level = 0.3f;
	return lane;
}

fmx::Controls controls() {
	const std::array<fs::Settings, 4> lane = patch();
	fmx::Controls c;
	for (size_t i = 0; i < 4; ++i) {
		c.slot[i] = lane[i].enabled ? fs::slotControlsOf(lane[i]) : fs::offSlot();
	}
	c.route[static_cast<size_t>(fmx::routeIndex(0, 1))].fm = 0.6f;
	c.master = 1.0f;
	return c;
}

template <class F>
double microsPerBlock(int blocks, F&& block) {
	for (int i = 0; i < 200; ++i) {
		block();
	}
	const auto t0 = std::chrono::steady_clock::now();
	for (int i = 0; i < blocks; ++i) {
		block();
	}
	const auto t1 = std::chrono::steady_clock::now();
	return std::chrono::duration<double, std::micro>(t1 - t0).count() / blocks;
}

} // namespace

int main(int argc, char** argv) {
	const int blocks = argc > 1 ? std::atoi(argv[1]) : 4000;
	const size_t voices = argc > 2 ? static_cast<size_t>(std::atoi(argv[2])) : 8;
	std::vector<float> l(kBlock), r(kBlock);
	double checksum = 0.0;

	{
		// THE DECIMATOR ALONE: 4x to 1x, the road every mix (and each kept-apart slot) takes, in the voice's 32-sample calls.
		feathers::Halfband4x dec;
		std::vector<float> in(4 * kBlock, 0.1f);
		const double us = microsPerBlock(blocks, [&] {
			for (int at = 0; at < kBlock; at += 32) {
				dec.decimate(in.data() + 4 * at, l.data() + at, 32);
			}
			checksum += l[5];
		});
		std::printf("  Halfband4x::decimate, one mix:        %.1f us/block\n", us);
	}
	{
		// THE VOICE'S PRICE BY WHAT IS ON, mono: one slot, two, two with the FM, three, and the three shapes' richness.
		struct Variant {
			const char* name;
			int slots;
			bool route;
			bool rich;
		};
		for (const Variant& variant : { Variant { "A only", 1, false, false }, Variant { "A+B no route", 2, false, false }, Variant { "A+B FM", 2, true, false }, Variant { "A+B+D FM", 3, true, false }, Variant { "A+B+D FM, all shapes", 3, true, true } }) {
			fmx::Controls c = controls();
			c.slot[1].level = 0.5f; // B is heard where it is not a modulator only
			if (variant.slots < 3) {
				c.slot[3] = fs::offSlot();
			}
			if (variant.slots < 2) {
				c.slot[1] = fs::offSlot();
			}
			if (!variant.route) {
				c.route[static_cast<size_t>(fmx::routeIndex(0, 1))].fm = 0.0f;
			}
			if (variant.rich) {
				c.slot[0].shapes = { 1.0f, 1.0f, 1.0f, 1.0f };
				c.slot[1].shapes = { 1.0f, 1.0f, 1.0f, 1.0f };
			}
			fmx::Voice v;
			v.setSampleRate(kRate);
			v.reset();
			v.setControls(c);
			v.noteOn(130.8, 1);
			const double us = microsPerBlock(blocks, [&] {
				for (int at = 0; at < kBlock; at += 32) {
					v.renderMono(l.data() + at, 32);
				}
				checksum += l[5];
			});
			std::printf("  fmx::Voice mono, %-22s %.1f us/block\n", variant.name, us);
		}
	}
	{
		fmx::Voice v;
		v.setSampleRate(kRate);
		v.reset();
		v.setControls(controls());
		v.noteOn(130.8, 1);
		const double us = microsPerBlock(blocks, [&] {
			for (int at = 0; at < kBlock; at += 32) {
				v.renderStereo(l.data() + at, r.data() + at, 32);
			}
			checksum += l[5];
		});
		std::printf("fmx::Voice stereo, 32-sample calls: %.1f us/block/voice\n", us);
	}
	{
		fmx::Voice v;
		v.setSampleRate(kRate);
		v.reset();
		v.setControls(controls());
		v.noteOn(130.8, 1);
		const double us = microsPerBlock(blocks, [&] {
			for (int at = 0; at < kBlock; at += 32) {
				v.renderMono(l.data() + at, 32);
			}
			checksum += l[5];
		});
		std::printf("fmx::Voice mono, 32-sample calls:   %.1f us/block/voice\n", us);
	}
	{
		fs::GroupedVoice g;
		g.begin(controls(), kRate, 130.8, 1);
		const double us = microsPerBlock(blocks, [&] {
			std::fill(l.begin(), l.end(), 0.0f);
			std::fill(r.begin(), r.end(), 0.0f);
			g.renderAdd(l.data(), r.data(), kBlock, true);
			checksum += l[5];
		});
		std::printf("GroupedVoice::renderAdd, stereo:    %.1f us/block/voice\n", us);
	}
	{
		const feathers::device::AudioOps& ops = fr::kAudioOps;
		void* storage = ::operator new(ops.stateBytes, std::align_val_t(ops.stateAlign));
		ops.construct(storage);
		const feathers::device::Catalogue catalogue { nullptr, &findFmSource };
		fr::kContainerOps.adopt(storage, catalogue);
		fr::kContainerOps.setVoices(storage, voices);
		ops.prepare(storage, kRate, 256);
		std::array<fs::Settings, 4> lane = patch();
		lane[0].warp[0] = { 1, 0.15f, fs::kWarpSourceLaneA + 1 }; // PM from B at 0.6 cycles
		for (size_t i = 0; i < 4; ++i) {
			feathers::rack::RackBridge* b = fr::laneOf(storage, i)->bridge();
			const DeviceInstanceId id = b->addDevice(fs::kTraits.tag);
			const fs::Row row = fs::rowOf(lane[i]);
			for (size_t f = 0; f < row.size(); ++f) {
				b->setField(id, f, row[f]);
			}
			b->drain();
		}
		fr::Settings s;
		const fr::Row row = fr::rowOf(s);
		ops.setFields(storage, row.data(), row.size());
		feathers::device::NoteContext note;
		note.pitchSemitones = 48.0f;
		note.gate = true;
		for (size_t v = 0; v < voices; ++v) {
			ops.resetVoice(storage, v);
		}
		const double us = microsPerBlock(blocks, [&] {
			ops.beginPerVoiceBlock(storage);
			for (size_t v = 0; v < voices; ++v) {
				std::fill(l.begin(), l.end(), 0.0f);
				std::fill(r.begin(), r.end(), 0.0f);
				ops.processVoice(storage, v, l.data(), r.data(), kBlock, note);
				checksum += l[5];
			}
		});
		std::printf("FmRack, %zu voices through the holder: %.1f us/block total, %.1f per voice\n", voices, us, us / static_cast<double>(voices));
		ops.destruct(storage);
		::operator delete(storage, std::align_val_t(ops.stateAlign));
	}
	std::printf("(checksum %.4f)\n", checksum);
	return 0;
}