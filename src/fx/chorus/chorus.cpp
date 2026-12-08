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

#include "device/transport_lock.h"
#include "dsp/sinc_delay_line.h"
#include "dsp/tpt_one_pole.h"
#include "fx/chorus/chorus_types.h"
#include "fx/wet_highpass.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <new>

namespace feathers::fx::chorus {

namespace {

/// **THE KERNEL AT BANDWIDTH 1** (a delta at every whole-sample read, the flanger's choice): a chorus has no voiced lowpass of its own, the Tone controls
/// are for that. Namespace scope, so it is built during the library's initialisation and never inside a render call.
const dsp::SincTable kSincTable { 1.0 };

using Line = dsp::SincDelayLine<kLineSize>;

inline float finiteOr0(float x) noexcept {
	return std::isfinite(x) ? x : 0.0f;
}

/// A SMOOTHED VALUE'S STEP toward its target, snapped when it is within a millionth (so a settled control is exactly its target).
inline void approach(float& value, float target, float alpha) noexcept {
	value += (target - value) * alpha;
	if (std::fabs(target - value) < 1.0e-6f) {
		value = target;
	}
}

constexpr int kBeatsRoad = 1;
constexpr int kSecondsRoad = 2;
constexpr double kSmoothSeconds = 0.02;
constexpr double kEnableSeconds = 0.01;
constexpr double kFilterNyquistFraction = 0.45;

class Chorus {
public:
	void prepare(double sampleRate) noexcept {
		sampleRate_ = sampleRate > 1.0 ? sampleRate : 48000.0;
		corrCoef_ = static_cast<float>(1.0 - std::exp(-1.0 / (sampleRate_ * 0.3)));
		// A FRESH INSTANCE (or a new rate) starts its sweep where the seed says; `reset` does not.
		started_ = false;
		phase_ = startPhaseOf(left_.seed);
		reset();
	}

	/// **AS IF JUST SWITCHED ON, EXCEPT FOR THE SWEEP'S PHASE, ON THE BUS.** The lines and filters are emptied and the smoothing and the lock forgotten, but a free-running
	/// sweep is a CLOCK and not a memory: a host that resets the plugin (a transport start, a stop, a jump) must not restart it, or the sweep's start is heard at every one.
	/// So the bus keeps its phase. A POLY NOTE'S INSTANCE does restart, at the seed's phase and its note's own step: the instance exists for that note, and its sweep
	/// starting from a derived phase at note-on is the derivation (a shared clock across notes would need the host's, which a stopped transport does not give).
	void reset() noexcept {
		sumLR_ = sumLL_ = sumRR_ = 0.0f;
		clearAll();
		lock_.release();
		primed_ = false;
		tickPos_ = 0;
		tapsNow_ = 0;
		act_ = 0.0f;
		if (left_.poly) {
			started_ = false;
			phase_ = startPhaseOf(left_.seed);
			onceLeft_ = left_.retrig == Retrig::Once ? 1.0 : 0.0; // a Poly note's one cycle starts with its instance
		}
	}

	void setFields(const float* fields, size_t fieldsPresent) noexcept {
		Row row {};
		const size_t take = std::min(fieldsPresent, row.size());
		for (size_t i = 0; i < take; ++i) {
			row[i] = fields[i];
		}
		left_ = stateOf(row, take);
		stereoLive_ = false; // a row alone means mono until setFieldsR says otherwise
		if (!started_) {
			phase_ = startPhaseOf(left_.seed);
		}
	}

	void setFieldsR(const float* fieldsR, size_t fieldsPresent, const device::ControlMask& live) noexcept {
		Row row {};
		const size_t take = std::min(fieldsPresent, row.size());
		for (size_t i = 0; i < take; ++i) {
			row[i] = fieldsR[i];
		}
		right_ = stateOf(row, take);
		stereoLive_ = live.test(static_cast<size_t>(Param::Delay)) || live.test(static_cast<size_t>(Param::Depth))
		              || live.test(static_cast<size_t>(Param::Offset));
	}

	void setTransportClock(const device::TransportClock& clock) noexcept { clock_ = clock; }
	/// THE MOD ROAD'S TICK, which carries the note-on edge the engine derives from the note events (every note-on, not only the first of a phrase).
	void noteTick(const device::ModTickContext& ctx) noexcept {
		if (ctx.retrigger) {
			pendingRetrig_ = true;
		}
	}
	void setNoteContext(const device::NoteContext& note) noexcept {
		// LATCHED ONLY WHILE A KEY IS HELD, so a releasing voice keeps its note's phase through its tail.
		if (note.gate && std::isfinite(note.pitchSemitones)) {
			noteKey_ = std::clamp(static_cast<int>(std::lround(note.pitchSemitones)), 0, 255);
		}
	}
	/// WHAT OUTPUT `o` IS PUTTING OUT: tap 1's sweep value, per ear (Wide has the one wet, so both read the left).
	[[nodiscard]] float output(size_t o) const noexcept {
		return static_cast<float>(lfoEnd_[o == 1 && earsNow_ > 1 ? 1 : 0][0]);
	}
	void setReadingsSink(device::ReadingsSink sink) noexcept { sink_ = sink; }

	void process(float* left, float* right, int frames) noexcept {
		run(frames, [&](int pos, int tp) { sample(left[pos], right[pos], tp); });
	}

	/// **THE MONO ROAD, FOR A VOICE RENDERED IN ONE CHANNEL** (a host skips a device that has none): the voice is run as the same signal in both ears and the two ears'
	/// outputs are averaged, so a per-note chorus sounds in a mono chunk (its width, which needs two channels, is not there; the host renders the voice in stereo when a
	/// stereo route reaches the device).
	void processMono(float* mono, int frames) noexcept {
		run(frames, [&](int pos, int tp) {
			float a = mono[pos];
			float b = a;
			sample(a, b, tp);
			mono[pos] = 0.5f * (a + b);
		});
	}


	[[nodiscard]] bool holdsTail() const noexcept { return !flushed_ && (left_.enabled || act_ > 0.0f); }

	/// THE OUTPUT'S CORRELATION, kept by three one-pole sums (about 300 ms), so the readout needs no buffer and no allocation.
	void track(float l, float r) noexcept {
		const float c = corrCoef_;
		sumLR_ += (l * r - sumLR_) * c;
		sumLL_ += (l * l - sumLL_) * c;
		sumRR_ += (r * r - sumRR_) * c;
	}

	void publishReadings() noexcept {
		if (sink_.publish == nullptr) {
			return;
		}
		float values[kReadingCount] {};
		const float power = std::sqrt(sumLL_ * sumRR_);
		const bool heard = power > 1.0e-12f;
		values[static_cast<size_t>(Reading::BasePhase)] = static_cast<float>(lastBasePhase_);
		values[static_cast<size_t>(Reading::Correlation)] = heard ? std::clamp(sumLR_ / power, -1.0f, 1.0f) : 0.0f;
		values[static_cast<size_t>(Reading::Heard)] = heard ? 1.0f : 0.0f;
		sink_.publish(sink_.context, values, kReadingCount);
	}

	// TEST SEAMS (chorus_types.h).
	[[nodiscard]] double basePhase() const noexcept { return lastBasePhase_; }
	[[nodiscard]] double tapLfo(int ear, int tap) const noexcept { return lfoEnd_[ear & 1][tap % kMaxTaps]; }
	[[nodiscard]] float tapDelay(int ear, int tap) const noexcept { return dEnd_[ear & 1][tap % kMaxTaps]; }
	[[nodiscard]] int taps() const noexcept { return tapsNow_; }
	[[nodiscard]] float monoSafeNow() const noexcept { return aEnd_; }
	[[nodiscard]] bool flushed() const noexcept { return flushed_; }

private:
	/// THE CONTROL-TICK WALK, shared by both roads: `io(pos, tp)` renders sample `pos` of the call, the `tp`th of its tick.
	template <typename Io> void run(int frames, Io&& io) noexcept {
		if (!left_.enabled && act_ <= 0.0f && primed_) {
			// A DISABLED DEVICE IS A WIRE: the lines go empty once, and the buffers are left as they came.
			if (!flushed_) {
				clearAll();
			}
			return;
		}
		int pos = 0;
		while (pos < frames) {
			if (tickPos_ == 0) {
				beginTick(pos);
			}
			const int count = std::min(frames - pos, kControlTick - tickPos_);
			for (int j = 0; j < count; ++j) {
				io(pos + j, tickPos_ + j + 1);
			}
			tickPos_ += count;
			pos += count;
			if (tickPos_ == kControlTick) {
				tickPos_ = 0;
			}
		}
		publishReadings();
	}

	/// THE EAR'S OWN ROW: the left ear reads the stored row, the right the right-ear row while a stereo route is live.
	[[nodiscard]] const Settings& earSettings(int ear) const noexcept { return ear == 1 && stereoLive_ ? right_ : left_; }

	void clearAll() noexcept {
		line_[0].clear();
		line_[1].clear();
		hp_.reset();
		lp_[0].reset();
		lp_[1].reset();
		quiet_ = 0;
		flushed_ = true;
	}

	/// WHERE THE SWEEP STANDS AT THIS TICK'S START, in cycles in [0, 1), and the cycles a sample advances it by.
	double tickPhase(int offsetSamples, double cyclesPerSecond, double inc, double& advance) noexcept {
		advance = inc * static_cast<double>(kControlTick);
		const Retrig retrig = left_.retrig;
		if (retrig == Retrig::Off) {
			// HELD STILL AT THE CYCLE'S START: Sine's first tap sits on Delay itself, so a hand or a modulator moves the delay and nothing else does.
			lock_.release();
			phase_ = 0.0;
			advance = 0.0;
			return 0.0;
		}
		if (retrig == Retrig::Once) {
			// ONE CYCLE FROM A NOTE, THEN HELD where it ends: the cycles left run down by what each tick advances.
			lock_.release();
			const double now = phase_;
			advance = onceLeft_ > 0.0 && advance > 0.0 ? std::min(advance, onceLeft_) : 0.0;
			onceLeft_ = advance > 0.0 ? std::max(onceLeft_ - advance, 0.0) : onceLeft_;
			const double ahead = phase_ + advance;
			phase_ = std::isfinite(ahead) ? ahead - std::floor(ahead) : 0.0;
			return now;
		}
		const double tickSeconds = static_cast<double>(kControlTick) / sampleRate_;
		const double offsetSeconds = static_cast<double>(offsetSamples) / sampleRate_;
		bool locked = false;
		double turns = 0.0;
		// THE SONG LOCKS THE SWEEP IN FREE ONLY: a note-restarted sweep is its own clock.
		const bool follows = retrig == Retrig::Free;
		if (follows && clock_.playing && isSynced(left_.sync) && clock_.haveTempo() && clock_.havePositionBeats()) {
			const double spb = clock_.secondsPerBeat;
			turns = lock_.follow(clock_.songPositionBeats + offsetSeconds / spb, syncDivisionBeats(left_.sync), tickSeconds / spb, kBeatsRoad);
			locked = true;
		}
		else if (follows && clock_.playing && clock_.havePositionSeconds() && cyclesPerSecond > 0.0 && std::isfinite(cyclesPerSecond)) {
			turns = lock_.follow(clock_.songPositionSeconds + offsetSeconds, 1.0 / cyclesPerSecond, tickSeconds, kSecondsRoad);
			locked = true;
		}
		else {
			lock_.release();
		}
		if (locked) {
			phase_ = turns - std::floor(turns);
			// A TRANSPORT THAT HANDS OVER NONSENSE IS NOT FOLLOWED: start over, and the lock re-anchors on the next sane tick.
			if (!std::isfinite(phase_) || phase_ >= 1.0) {
				phase_ = 0.0;
				lock_.release();
			}
		}
		const double now = phase_;
		const double next = phase_ + inc * static_cast<double>(kControlTick);
		phase_ = std::isfinite(next) ? next - std::floor(next) : 0.0;
		return now;
	}

	void beginTick(int offsetSamples) noexcept {
		const Settings& s = left_;
		const auto sr = static_cast<float>(sampleRate_);
		const float alpha = static_cast<float>(1.0 - std::exp(-static_cast<double>(kControlTick) / (sampleRate_ * kSmoothSeconds)));
		const bool wide = s.mode == Mode::Wide;
		const int ears = wide ? 1 : 2;
		const int taps = tapCountFor(s.mode, s.voices);
		const double step = tapPhaseStep(s.mode);

		// THE SMOOTHED CONTROLS: each follows its target by a 20 ms one-pole per tick; the first tick takes the targets whole.
		const bool prime = !primed_;
		for (int e = 0; e < 2; ++e) {
			const Settings& es = earSettings(e);
			if (prime) {
				delayLog2_[e] = es.delayLog2;
				depth_[e] = es.depth;
			}
			approach(delayLog2_[e], es.delayLog2, alpha);
			approach(depth_[e], es.depth, alpha);
		}
		const float aTarget = s.monoSafeOn && !wide ? s.monoSafe : 0.0f;
		if (prime) {
			width_ = s.width;
			feedback_ = s.feedback;
			mix_ = s.mix;
			mono_ = aTarget;
			hpLog2_ = s.hpLog2;
			lpLog2_ = s.lpLog2;
			act_ = s.enabled ? 1.0f : 0.0f;
			mixEnd_ = mix_ * act_;
			aEnd_ = mono_;
		}
		approach(width_, s.width, alpha);
		approach(feedback_, s.feedback, alpha);
		approach(mix_, s.mix, alpha);
		approach(mono_, aTarget, alpha);
		approach(hpLog2_, s.hpLog2, alpha);
		approach(lpLog2_, s.lpLog2, alpha);
		const float actStep = static_cast<float>(static_cast<double>(kControlTick) / (sampleRate_ * kEnableSeconds));
		const float actTarget = s.enabled ? 1.0f : 0.0f;
		act_ += std::clamp(actTarget - act_, -actStep, actStep);
		mixStart_ = mixEnd_;
		mixEnd_ = mix_ * act_;
		aStart_ = aEnd_;
		aEnd_ = mono_;

		// THE WET'S TONE: a stage that sits at its open end is skipped, and its state is held empty.
		hpOn_ = !hpOff(hpLog2_);
		lpOn_ = !lpOpen(lpLog2_);
		if (hpOn_) {
			if (hpLog2_ != hpApplied_) {
				hp_.set(fx::highpassAt(true, std::exp2(static_cast<double>(hpLog2_)), sampleRate_, kFilterNyquistFraction));
				hpApplied_ = hpLog2_;
			}
		}
		else {
			hp_.reset();
			hpApplied_ = -1.0f;
		}
		if (lpOn_) {
			if (lpLog2_ != lpApplied_) {
				const float hz = std::min(std::exp2(lpLog2_), sr * static_cast<float>(kFilterNyquistFraction));
				lp_[0].setCutoff(hz, sr);
				lp_[1].setCutoff(hz, sr);
				lpApplied_ = lpLog2_;
			}
		}
		else {
			lp_[0].reset();
			lp_[1].reset();
			lpApplied_ = -1.0f;
		}

		// THE SWEEP.
		const double cps = isSynced(s.sync) ? 1.0 / (syncDivisionBeats(s.sync) * (clock_.haveTempo() ? clock_.secondsPerBeat : 1.0))
		                                    : std::exp2(static_cast<double>(s.rateLog2));
		const double inc = std::isfinite(cps) ? cps / sampleRate_ : 0.0;
		// A NOTE-ON THE MOD ROAD SAW (`noteTick`): a bus sweep in Retrigger or Once restarts at the seed's phase; a Poly note's instance restarts in `reset`.
		bool restarted = false;
		if (pendingRetrig_) {
			pendingRetrig_ = false;
			if (!s.poly && (s.retrig == Retrig::Retrigger || s.retrig == Retrig::Once)) {
				phase_ = startPhaseOf(s.seed);
				lock_.release();
				onceLeft_ = s.retrig == Retrig::Once ? 1.0 : 0.0;
				restarted = true;
			}
		}
		double advance = 0.0;
		const double phase0 = tickPhase(offsetSamples, cps, inc, advance);
		lastBasePhase_ = phase0;
		const double phaseEnd = phase0 + advance;
		// UNDER POLY the note's own step is added to every tap's phase, and to the Drift hash's salt: derived from the key, so the same note sounds the same on every load.
		const double shift = s.poly && noteKey_ >= 0 ? notePhaseOf(noteKey_) : 0.0;
		const uint32_t saltAdd = s.poly && noteKey_ >= 0 ? noteSaltOf(noteKey_) : 0u;
		const bool retap = prime || restarted || taps != tapsNow_ || ears != earsNow_;
		for (int e = 0; e < ears; ++e) {
			const Settings& es = earSettings(e);
			const double delaySamples = std::exp2(static_cast<double>(delayLog2_[e])) * sampleRate_;
			for (int k = 0; k < taps; ++k) {
				const auto salt = static_cast<uint32_t>(2 * k + e) + saltAdd;
				const double offset = earPhaseOffset(e, es.offsetDegrees);
				const auto delayAt = [&](double base) {
					const double lfo = lfoValue(s.shape, base + shift + static_cast<double>(k) * step + offset, s.seed, salt);
					return sweptDelay(delaySamples, static_cast<double>(depth_[e]), lfo);
				};
				dStart_[e][k] = retap ? delayAt(phase0) : dEnd_[e][k];
				dEnd_[e][k] = delayAt(phaseEnd);
				dStep_[e][k] = (dEnd_[e][k] - dStart_[e][k]) * (1.0f / static_cast<float>(kControlTick));
				lfoEnd_[e][k] = lfoValue(s.shape, phaseEnd + shift + static_cast<double>(k) * step + offset, s.seed, salt);
			}
		}
		tapsNow_ = taps;
		earsNow_ = ears;
		for (int k = 0; k < taps; ++k) {
			pans_[k] = panOf(width_, k, taps);
		}
		norm_ = tapNorm(taps);
		primed_ = true;
		started_ = true;
	}

	void sample(float& outL, float& outR, int tp) noexcept {
		const Settings& s = left_;
		const float t = static_cast<float>(tp) * (1.0f / static_cast<float>(kControlTick));
		const float mixNow = mixStart_ + (mixEnd_ - mixStart_) * t;
		const float inL = finiteOr0(outL);
		const float inR = finiteOr0(outR);
		const int taps = tapsNow_;
		float feedL = 0.0f;
		float feedR = 0.0f;
		if (s.mode == Mode::Wide) {
			// ONE WET FROM THE MID: added to the left ear and taken from the right, so its mono sum is exactly zero.
			float w = 0.0f;
			for (int k = 0; k < taps; ++k) {
				w += line_[0].read(dStart_[0][k] + dStep_[0][k] * static_cast<float>(tp));
			}
			w = tone(0, w * norm_);
			const float mid = 0.5f * (inL + inR);
			feedL = mid + feedback_ * w;
			line_[0].write(feedL);
			line_[1].write(0.0f);
			outL = inL + mixNow * w;
			outR = inR - mixNow * w;
			track(outL, outR);
			noteQuiet(feedL, 0.0f);
			return;
		}
		float tapV[2][kMaxTaps];
		for (int e = 0; e < 2; ++e) {
			for (int k = 0; k < taps; ++k) {
				tapV[e][k] = line_[e].read(dStart_[e][k] + dStep_[e][k] * static_cast<float>(tp));
			}
		}
		float wetL = 0.0f;
		float wetR = 0.0f;
		for (int k = 0; k < taps; ++k) {
			wetL += pans_[k].same * tapV[0][k] + pans_[k].cross * tapV[1][k];
			wetR += pans_[k].same * tapV[1][k] + pans_[k].cross * tapV[0][k];
		}
		wetL = tone(0, wetL * norm_);
		wetR = tone(1, wetR * norm_);
		feedL = inL + feedback_ * wetL;
		feedR = inR + feedback_ * wetR;
		line_[0].write(feedL);
		line_[1].write(feedR);
		const float a = aStart_ + (aEnd_ - aStart_) * t;
		if (a != 0.0f) {
			const float wetMid = 0.5f * (wetL + wetR);
			const float dryMid = 0.5f * (inL + inR);
			wetL = monoSafeWet(wetL, wetMid, dryMid, a);
			wetR = monoSafeWet(wetR, wetMid, dryMid, a);
		}
		outL = (1.0f - mixNow) * inL + mixNow * wetL;
		outR = (1.0f - mixNow) * inR + mixNow * wetR;
		track(outL, outR);
		noteQuiet(feedL, feedR);
	}

	[[nodiscard]] float tone(int ch, float x) noexcept {
		if (hpOn_) {
			x = hp_.wet(ch, x);
		}
		if (lpOn_) {
			x = lp_[ch].lowpass(x);
		}
		return x;
	}

	/// **THE TAIL IS DECLARED OVER** once everything written to the lines has been below the floor for a whole line: nothing audible is discarded, and the
	/// output reaches exact zero.
	void noteQuiet(float a, float b) noexcept {
		if (std::fabs(a) < kSilenceFloor && std::fabs(b) < kSilenceFloor) {
			if (quiet_ < kLineSize + kControlTick) {
				++quiet_;
			}
			if (quiet_ >= kLineSize + kControlTick && !flushed_) {
				clearAll();
			}
		}
		else {
			quiet_ = 0;
			flushed_ = false;
		}
	}

	double sampleRate_ = 48000.0;
	Settings left_ {};
	Settings right_ {};
	bool stereoLive_ = false;
	device::TransportClock clock_ {};
	device::TransportLock lock_ {};

	std::array<Line, 2> line_ { Line(kSincTable), Line(kSincTable) };
	fx::WetHighpass hp_ {};
	std::array<dsp::TptOnePole, 2> lp_ {};
	bool hpOn_ = false;
	bool lpOn_ = false;
	float hpApplied_ = -1.0f;
	float lpApplied_ = -1.0f;

	bool started_ = false;
	bool primed_ = false;
	int tickPos_ = 0;
	double phase_ = 0.0;
	double lastBasePhase_ = 0.0;

	float delayLog2_[2] {};
	float depth_[2] {};
	float width_ = 0.0f;
	float feedback_ = 0.0f;
	float mix_ = 0.0f;
	float mono_ = 0.0f;
	float hpLog2_ = 0.0f;
	float lpLog2_ = 0.0f;
	float act_ = 0.0f;
	float mixStart_ = 0.0f;
	float mixEnd_ = 0.0f;
	float aStart_ = 0.0f;
	float aEnd_ = 0.0f;

	int noteKey_ = -1;
	bool pendingRetrig_ = false;
	double onceLeft_ = 0.0;
	int tapsNow_ = 0;
	int earsNow_ = 0;
	float dStart_[2][kMaxTaps] {};
	float dEnd_[2][kMaxTaps] {};
	float dStep_[2][kMaxTaps] {};
	double lfoEnd_[2][kMaxTaps] {};
	Pan pans_[kMaxTaps] {};
	float norm_ = 1.0f;

	device::ReadingsSink sink_ {};
	float sumLR_ = 0.0f;
	float sumLL_ = 0.0f;
	float sumRR_ = 0.0f;
	float corrCoef_ = 0.0f;
	int quiet_ = 0;
	bool flushed_ = true;
};

[[nodiscard]] Chorus& asOps(void* storage) {
	return *static_cast<Chorus*>(storage);
}
[[nodiscard]] const Chorus& asOps(const void* storage) {
	return *static_cast<const Chorus*>(storage);
}

} // namespace

double basePhaseForTest(const void* storage) { return asOps(storage).basePhase(); }
double tapLfoForTest(const void* storage, int ear, int tap) { return asOps(storage).tapLfo(ear, tap); }
float tapDelayForTest(const void* storage, int ear, int tap) { return asOps(storage).tapDelay(ear, tap); }
int tapCountForTest(const void* storage) { return asOps(storage).taps(); }
float monoSafeNowForTest(const void* storage) { return asOps(storage).monoSafeNow(); }
bool flushedForTest(const void* storage) { return asOps(storage).flushed(); }

const device::AudioOps kAudioOps {
    .stateBytes = sizeof(Chorus),
    .stateAlign = alignof(Chorus),
    .construct = [](void* storage) { new (storage) Chorus(); },
    .destruct = [](void* storage) { asOps(storage).~Chorus(); },
    .prepare = [](void* storage, double sampleRate, int) { asOps(storage).prepare(sampleRate); },
    .reset = [](void* storage) { asOps(storage).reset(); },
    .setFields = [](void* storage, const float* fields, size_t fieldsPresent) { asOps(storage).setFields(fields, fieldsPresent); },
    .setNoteContext = [](void* storage, const device::NoteContext& note) { asOps(storage).setNoteContext(note); },
    .setTransportClock = [](void* storage, const device::TransportClock& clock) { asOps(storage).setTransportClock(clock); },
    .processStereo = [](void* storage, float* left, float* right, int frames) { asOps(storage).process(left, right, frames); },
    .processMono = [](void* storage, float* mono, int frames) { asOps(storage).processMono(mono, frames); },
    .setReadingsSink = [](void* storage, device::ReadingsSink sink) { asOps(storage).setReadingsSink(sink); },
    .setFieldsR =
        [](void* storage, const float* fieldsR, size_t fieldsPresent, const device::ControlMask& live) {
	        asOps(storage).setFieldsR(fieldsR, fieldsPresent, live);
        },
    .holdsTail = [](const void* storage) { return asOps(storage).holdsTail(); },
};

/// **THE SWEEP AS MODULATION OUTPUTS.** The device's audio table is its engine, so the entries that duplicate it describe the same object; the sweep values are
/// written by the audio road's own control ticks; this table's tick only takes the note-on edge (`noteTick`), since the engine runs on its own 16-sample tick, from its own samples.
const device::ModOps kModOps {
    .stateBytes = sizeof(Chorus),
    .stateAlign = alignof(Chorus),
    .construct = [](void* storage) { kAudioOps.construct(storage); },
    .destruct = [](void* storage) { kAudioOps.destruct(storage); },
    .prepare = [](void* storage, double sampleRate) { kAudioOps.prepare(storage, sampleRate, device::kDefaultMaxFrames); },
    .reset = [](void* storage) { kAudioOps.reset(storage); },
    .setFields = [](void* storage, const float* fields, size_t fieldsPresent) { kAudioOps.setFields(storage, fields, fieldsPresent); },
    .blockSamples = static_cast<size_t>(device::kTickWindow),
    .tick = [](void* storage, const device::ModTickContext& ctx) { asOps(storage).noteTick(ctx); },
    .outputAt = [](const void* storage, size_t output) { return asOps(storage).output(output); },
    // NO PLAYHEAD: the picture draws the sweep from the row and the published phase.
    .playhead = nullptr,
};

} // namespace feathers::fx::chorus
