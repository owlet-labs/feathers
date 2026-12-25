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


#include "fx/candle/candle_types.h"

#include <algorithm>
#include <cmath>

namespace feathers::fx::candle {

namespace {

const device::ParamDesc* descOf(Param param) {
	const auto index = static_cast<size_t>(param);
	if (index >= std::size(kParamDescs)) {
		return nullptr;
	}
	return &kParamDescs[index];
}

float coerce(const device::ParamDesc& desc, float value) {
	if (!std::isfinite(value)) {
		return static_cast<float>(desc.def);
	}
	const float clamped = device::coerceControl(desc, value);
	return desc.stepped ? static_cast<float>(std::lround(clamped)) : clamped;
}

} // namespace

Row rowOf(const State& state) {
	Row row {};
	const Settings& s = state.settings;
	const auto put = [&](Param p, float v) { row[static_cast<size_t>(p)] = v; };
	put(Param::Enabled, s.enabled ? 1.0f : 0.0f);
	put(Param::Wick, static_cast<float>(s.wick));
	put(Param::FeedHits, s.feedHits ? 1.0f : 0.0f);
	put(Param::FeedClock, s.feedClock ? 1.0f : 0.0f);
	put(Param::FeedNotes, s.feedNotes ? 1.0f : 0.0f);
	put(Param::Rate, static_cast<float>(s.rate));
	put(Param::Poisson, s.poisson ? 1.0f : 0.0f);
	put(Param::Trig, s.trig);
	put(Param::Catch, s.catchLog2);
	put(Param::Soak, s.soak);
	put(Param::Restart, s.restart);
	put(Param::Heat, s.heat);
	put(Param::StopTime, s.stopTime);
	put(Param::Wax, s.wax);
	put(Param::Drip, s.drip);
	put(Param::Smear, s.smear);
	put(Param::Blobs, s.blobs);
	put(Param::BlobSize, s.blobSize);
	put(Param::Splat, s.splat);
	put(Param::Pool, s.pool);
	put(Param::PoolTrack, s.poolTrack ? 1.0f : 0.0f);
	put(Param::Smoke, s.smoke);
	put(Param::Halo, s.halo);
	put(Param::Flicker, s.flicker);
	put(Param::DryLevel, s.dryLevel);
	put(Param::WaxLevel, s.waxLevel);
	put(Param::BlobLevel, s.blobLevel);
	put(Param::SplatLevel, s.splatLevel);
	put(Param::SmokeLevel, s.smokeLevel);
	put(Param::Noise, s.noise);
	put(Param::Play, s.play ? 1.0f : 0.0f);
	put(Param::NoiseAttack, s.noiseAttack);
	put(Param::NoiseDecay, s.noiseDecay);
	put(Param::NoiseKind, static_cast<float>(s.noiseKind));
	for (size_t k = 0; k < kNoiseKinds; ++k) {
		row[static_cast<size_t>(Param::NoiseCrackle) + k] = s.noiseValues[k];
	}
	put(Param::NoiseFilterKind, static_cast<float>(s.noiseFilterKind));
	for (size_t k = 1; k < kNoiseFilterZones; ++k) { // Open (0) has no value
		row[static_cast<size_t>(Param::NoiseFilterLow) + k - 1] = s.noiseFilterValues[k];
	}
	put(Param::GritKind, static_cast<float>(s.gritKind));
	put(Param::ToneOn, static_cast<float>(s.toneOn));
	for (size_t k = 0; k < kGritZones; ++k) {
		row[static_cast<size_t>(Param::GritWarm) + k] = s.gritValues[k];
	}
	put(Param::NoiseDensity, s.noiseDensity);
	put(Param::NoiseSize, s.noiseSize);
	put(Param::NoiseAmbient, s.noiseAmbient);
	put(Param::Cut, s.cut);
	put(Param::Wear, s.wear);
	put(Param::Wow, s.wow);
	put(Param::Back, s.back ? 1.0f : 0.0f);
	put(Param::HpWet, s.hpWet);
	put(Param::SubThru, s.subThru ? 1.0f : 0.0f);
	put(Param::Mix, s.mix);
	put(Param::Dub, s.dub ? 1.0f : 0.0f);
	put(Param::DryOn, s.dryOn ? 1.0f : 0.0f);
	put(Param::WaxOn, s.waxOn ? 1.0f : 0.0f);
	put(Param::BlobsOn, s.blobsOn ? 1.0f : 0.0f);
	put(Param::SplatOn, s.splatOn ? 1.0f : 0.0f);
	put(Param::SmokeOn, s.smokeOn ? 1.0f : 0.0f);
	put(Param::NoiseOn, s.noiseOn ? 1.0f : 0.0f);
	put(Param::Seed, static_cast<float>(s.seed));
	return row;
}

State stateOf(const Row& row, size_t fieldsPresent) {
	State out {};
	const auto read = [&](Param p) {
		const device::ParamDesc* d = descOf(p);
		if (d == nullptr) {
			return 0.0f;
		}
		return static_cast<size_t>(p) < fieldsPresent ? coerce(*d, row[static_cast<size_t>(p)])
		                                              : static_cast<float>(d->def);
	};
	const auto readInt = [&](Param p) { return static_cast<int>(std::lround(read(p))); };
	Settings& s = out.settings;
	s.enabled = read(Param::Enabled) >= 0.5f;
	s.wick = std::clamp(readInt(Param::Wick), 0, static_cast<int>(kWicks) - 1);
	s.feedHits = read(Param::FeedHits) >= 0.5f;
	s.feedClock = read(Param::FeedClock) >= 0.5f;
	s.feedNotes = read(Param::FeedNotes) >= 0.5f;
	s.rate = std::clamp(readInt(Param::Rate), 0, static_cast<int>(device::kDivisionCount) - 1);
	s.poisson = read(Param::Poisson) >= 0.5f;
	s.trig = read(Param::Trig);
	s.catchLog2 = read(Param::Catch);
	s.soak = read(Param::Soak);
	s.restart = read(Param::Restart);
	s.heat = read(Param::Heat);
	s.stopTime = read(Param::StopTime);
	s.wax = read(Param::Wax);
	s.drip = read(Param::Drip);
	s.smear = read(Param::Smear);
	s.blobs = read(Param::Blobs);
	s.blobSize = read(Param::BlobSize);
	s.splat = read(Param::Splat);
	s.pool = read(Param::Pool);
	s.poolTrack = read(Param::PoolTrack) >= 0.5f;
	s.smoke = read(Param::Smoke);
	s.halo = read(Param::Halo);
	s.flicker = read(Param::Flicker);
	s.dryLevel = read(Param::DryLevel);
	s.waxLevel = read(Param::WaxLevel);
	s.blobLevel = read(Param::BlobLevel);
	s.splatLevel = read(Param::SplatLevel);
	s.smokeLevel = read(Param::SmokeLevel);
	s.noise = read(Param::Noise);
	s.play = read(Param::Play) >= 0.5f;
	s.noiseAttack = read(Param::NoiseAttack);
	s.noiseDecay = read(Param::NoiseDecay);
	s.noiseKind = std::clamp(readInt(Param::NoiseKind), 0, static_cast<int>(kNoiseKinds) - 1);
	for (size_t k = 0; k < kNoiseKinds; ++k) {
		s.noiseValues[k] = read(static_cast<Param>(static_cast<int>(Param::NoiseCrackle) + static_cast<int>(k)));
	}
	s.noiseFilterKind = std::clamp(readInt(Param::NoiseFilterKind), 0, static_cast<int>(kNoiseFilterZones) - 1);
	for (size_t k = 1; k < kNoiseFilterZones; ++k) { // Open (0) has no value
		s.noiseFilterValues[k] = read(static_cast<Param>(static_cast<int>(Param::NoiseFilterLow) + static_cast<int>(k) - 1));
	}
	s.gritKind = std::clamp(readInt(Param::GritKind), 0, static_cast<int>(kGritZones) - 1);
	s.toneOn = std::clamp(readInt(Param::ToneOn), 0, static_cast<int>(ToneOn::kCount) - 1);
	for (size_t k = 0; k < kGritZones; ++k) {
		s.gritValues[k] = read(static_cast<Param>(static_cast<int>(Param::GritWarm) + static_cast<int>(k)));
	}
	s.noiseDensity = read(Param::NoiseDensity);
	s.noiseSize = read(Param::NoiseSize);
	s.noiseAmbient = read(Param::NoiseAmbient);
	s.cut = read(Param::Cut);
	s.wear = read(Param::Wear);
	s.wow = read(Param::Wow);
	s.back = read(Param::Back) >= 0.5f;
	s.hpWet = read(Param::HpWet);
	s.subThru = read(Param::SubThru) >= 0.5f;
	s.mix = read(Param::Mix);
	s.dub = read(Param::Dub) >= 0.5f;
	s.dryOn = read(Param::DryOn) >= 0.5f;
	s.waxOn = read(Param::WaxOn) >= 0.5f;
	s.blobsOn = read(Param::BlobsOn) >= 0.5f;
	s.splatOn = read(Param::SplatOn) >= 0.5f;
	s.smokeOn = read(Param::SmokeOn) >= 0.5f;
	s.noiseOn = read(Param::NoiseOn) >= 0.5f;
	s.seed = readInt(Param::Seed);
	return out;
}

float valueOf(const State& state, Param param) {
	return rowOf(state)[static_cast<size_t>(param)];
}

void setValueOf(State* state, Param param, float value) {
	Row row = rowOf(*state);
	row[static_cast<size_t>(param)] = value;
	*state = stateOf(row, static_cast<size_t>(Param::kCount));
}

} // namespace feathers::fx::candle
