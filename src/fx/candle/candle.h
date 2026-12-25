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

#include "dsp/random_events.h"
#include "fx/candle/candle_types.h"
#include "fx/note_onsets.h"
#include "fx/dyn/meter_ramp.h"

#include <array>
#include <cstdint>
#include <vector>

struct PFFFT_Setup;

namespace feathers::fx::candle {

/// THE CANDLE's ENGINE: an STFT (`fftSizeFor`, a hop of a quarter) over the input's mid, kLayers layers of wax each a
/// magnitude, a frequency and a place per bin, the two ears' resynthesis, and the Stop wick's varispeed bands. Every
/// buffer is sized in `prepare`, the only allocation.
class Candle {
public:
	Candle() = default;
	Candle(const Candle&) = delete;
	Candle& operator=(const Candle&) = delete;
	~Candle();

	void prepare(double sampleRate);
	void reset() noexcept;

	void setTarget(const Settings& settings) noexcept { target_ = settings; }
	[[nodiscard]] const Settings& target() const noexcept { return target_; }

	void processStereo(float* left, float* right, int frames) noexcept;
	void processMono(float* mono, int frames) noexcept;

	void setReadingsSink(const device::ReadingsSink& sink) noexcept { sink_ = sink; }
	/// THE SONG's CLOCK, held for the next block (Marble Run's pattern).
	void setTransportClock(const device::TransportClock& clock) noexcept { clock_ = clock; }
	/// THE NOTES' ROAD (`fx/note_onsets.h`): the block's events, queued only while Notes is on.
	void queueNotes(const device::NoteEvent* in, size_t count) noexcept {
		if (target_.feedNotes || target_.poolTrack) {
			notes_.queue(in, count);
		}
	}
	void setTickPhase(int phase) noexcept { notes_.setTickPhase(phase); }

	/// SOUND TO COME: a layer of wax still sounding, the overlap-add still emptying, a Stop band not live, or the HP
	/// Wet's ring within its quiet of the last sound out.
	[[nodiscard]] bool holdsTail() const noexcept;

	enum class Kind : uint8_t {
		Free,
		Gather,  ///< taking the input in (a Freeze light's Catch, a Melt slice); not yet sounding
		Wax,     ///< melting
		Blob,    ///< broken off, falling without cling
		Droplet, ///< a splat's fleck
		Impact,  ///< a splat's burst of noise
	};
	enum class StopPhase : uint8_t { Live, Brake, Stopped, Spin, Back, Fade };

	// TEST SEAMS — the quantities the laws are stated on.
	[[nodiscard]] int fftSizeForTest() const noexcept { return n_; }
	[[nodiscard]] int hopForTest() const noexcept { return hop_; }
	[[nodiscard]] uint64_t lightsForTest() const noexcept { return lights_; }
	/// EVERY LIGHT ASKED FOR (a feed's or the Trig's, before a hop gathers them), and the sample of the last.
	[[nodiscard]] uint64_t asksForTest() const noexcept { return asks_; }
	[[nodiscard]] double blobShareForTest() const noexcept { return blobShare_; }
	[[nodiscard]] double poolLog2ForTest() const noexcept { return poolLog2(); }
	/// THE LAST BLOB's POWER WHEN IT BROKE OFF AND WHEN IT LANDED, the octaves it fell, and its droplets' least lift.
	[[nodiscard]] double lastBreakPowerForTest() const noexcept { return lastBreakPower_; }
	[[nodiscard]] double lastSplatPowerForTest() const noexcept { return lastSplatPower_; }
	[[nodiscard]] double lastSplatFallenForTest() const noexcept { return lastSplatFallen_; }
	[[nodiscard]] double lastLiftMinForTest() const noexcept { return lastLiftMin_; }
	[[nodiscard]] uint64_t lastAskAtForTest() const noexcept { return lastAskAt_; }
	[[nodiscard]] uint64_t hitsForTest() const noexcept { return hits_; }
	[[nodiscard]] uint64_t blobsForTest() const noexcept { return blobCount_; }
	[[nodiscard]] uint64_t blobDrawsForTest() const noexcept { return blobDraws_; }
	[[nodiscard]] uint64_t splatsForTest() const noexcept { return splatCount_; }
	[[nodiscard]] uint64_t dropletsForTest() const noexcept { return dropletCount_; }
	[[nodiscard]] uint64_t foldsForTest() const noexcept { return folds_; }
	[[nodiscard]] int layersForTest(Kind kind) const noexcept;
	[[nodiscard]] Kind kindForTest(int layer) const noexcept { return layers_[static_cast<size_t>(layer)].kind; }
	[[nodiscard]] double ageForTest(int layer) const noexcept { return layers_[static_cast<size_t>(layer)].age; }
	/// A LAYER's WAX AT BIN k: its magnitude (input amplitude), its frequency (bins) and its place (-1..1, before Halo).
	[[nodiscard]] float waxForTest(int layer, int k) const noexcept { return e_[at(layer, k)]; }
	[[nodiscard]] float freqForTest(int layer, int k) const noexcept { return f_[at(layer, k)]; }
	[[nodiscard]] float smokeForTest(int layer, int k) const noexcept { return se_[at(layer, k)]; }
	[[nodiscard]] float sideForTest(int layer, int k) const noexcept { return u_[at(layer, k)]; }
	[[nodiscard]] double binHzForTest() const noexcept { return binHz_; }
	[[nodiscard]] double speedAtForTest(int k) const noexcept;
	[[nodiscard]] StopPhase stopPhaseForTest(int band) const noexcept { return bands_[static_cast<size_t>(band)].phase; }
	[[nodiscard]] double stopSpeedForTest(int band) const noexcept { return bands_[static_cast<size_t>(band)].v; }
	[[nodiscard]] double stopLagForTest(int band) const noexcept { return bands_[static_cast<size_t>(band)].lag; }
	[[nodiscard]] double stopSecondsForTest(int band) const noexcept { return bands_[static_cast<size_t>(band)].stop; }
	[[nodiscard]] int stopBandsForTest() const noexcept { return stopBandCount_; }
	[[nodiscard]] uint64_t framesForTest() const noexcept { return framesRun_; }
	[[nodiscard]] uint64_t clicksForTest() const noexcept { return clicks_; }
	[[nodiscard]] uint64_t popsForTest() const noexcept { return pops_; }
	[[nodiscard]] uint64_t thumpsForTest() const noexcept { return thumps_; }
	[[nodiscard]] uint64_t grainsForTest() const noexcept { return grains_; }
	[[nodiscard]] uint64_t scratchHitsForTest() const noexcept { return scratchHits_; }
	[[nodiscard]] uint64_t spitsForTest() const noexcept { return spits_; }
	[[nodiscard]] double flameForTest() const noexcept { return flame_; }
	[[nodiscard]] double presenceForTest() const noexcept { return presence_; }
	[[nodiscard]] double turnForTest() const noexcept { return turn_; }
	[[nodiscard]] double wowCentsForTest() const noexcept { return wowCents_; }
	[[nodiscard]] float wearGainForTest(int k) const noexcept { return wearGain_[static_cast<size_t>(k)]; }
	/// THE NOISE ALONE, as the last sample made it (before Cut, HP Wet and Mix).
	[[nodiscard]] double noiseLForTest() const noexcept { return noiseL_; }

private:
	struct Layer {
		Kind kind = Kind::Free;
		uint64_t serial = 0;
		double age = 0.0;      ///< seconds since it was released (Wax, Blob) or made (Droplet, Impact)
		int frames = 0;        ///< frames gathered (Gather)
		int framesWanted = 1;  ///< frames to gather
		double norm = 1.0;     ///< the level a gathered layer is released at (Melt's slice norm)
		double swing = 1.0;    ///< which way round its drips swing as they fall, +-1
		double power = 0.0;    ///< its power, summed over bins, as of the last frame
		double running = 0.0;  ///< of that, the power that moved
		bool smoke = false;    ///< it carries smoke
		double place = 0.0;    ///< a droplet's place on the turning pool, 0..1 of a turn
		bool letGo = false;    ///< a held layer a light or a grid line let go (Burn's Clock): it fades over a step
		double fallen = 0.0;   ///< a blob's octaves fallen since it broke off, the power's mean
		double startPeak = 0.0; ///< a released layer's loudest bin then: it is spent at kSpentShare of it
	};
	/// A CLICK OF THE RECORD's: a decaying sinusoid, z rotating and shrinking by c each sample, its imaginary part heard.
	struct Click {
		bool on = false;
		double zr = 0.0, zi = 0.0;
		double cr = 0.0, ci = 0.0;
		double gl = 0.0, gr = 0.0;
	};
	struct Svf {
		float ic1 = 0.0f;
		float ic2 = 0.0f;
	};
	/// THE TONE's STATE, one for the noise alone and one for all of the wet (`ToneOn`).
	struct ToneState {
		std::array<Svf, 2> low {}, high {}, band {};
		int decimateLeft = 0;
		double heldL = 0.0, heldR = 0.0;
	};
	struct Band {
		StopPhase phase = StopPhase::Live;
		double t = 0.0;        ///< seconds into the brake or the spin
		double stop = 1.0;     ///< this band's stop time, seconds
		double restart = 0.0;  ///< the spin's time, seconds
		double curve = 2.0;    ///< the brake's and the spin's power, from Heat at the light (`stopCurveOf`)
		double v = 1.0;        ///< the tape's speed
		double lag = 0.0;      ///< samples behind the input
		double fade = 0.0;     ///< 0..1 onto the input (Fade)
		double fadeStep = 0.0;
		double fadeFrom = 1.0; ///< the read's level as the fade began
		bool blob = false;     ///< drops out early and splats
		double side = 0.0;     ///< Halo's place, -1..1
		float shadowL = 0.0f;  ///< the far ear's shadow, per channel
		float shadowR = 0.0f;
		double haloIn = 0.0;   ///< Halo eased in from a stop's start, 0..1 over kHaloInSeconds
		double rms = 0.0;      ///< its input's level, followed, for a splat
		double backFrom = 0.0; ///< the speed it had when the backspin took it
		double level = 0.0;    ///< the backspin's level, eased toward its speed
		std::array<Svf, 2> aa {}; ///< the backspin's read lowpass, per channel
	};
	struct Split {
		float low = 0.0f;
		float high = 0.0f;
	};

	void processFrames(float* left, float* right, int frames, bool mono) noexcept;
	void beginBlock() noexcept;
	void frame(bool lit) noexcept;
	void startMelt() noexcept;
	void analyse() noexcept;
	void gatherFrame(Layer& l, int index) noexcept;
	/// SOAK, one hop: the newest frozen layer (or a new one) takes its share of the input's spectrum.
	void soakFrame(double dt) noexcept;
	void release(int index) noexcept;
	int freeLayer() noexcept;
	void fold() noexcept;
	void breakBlob(bool forced) noexcept;
	void moveLayer(int index, double accel, double dt) noexcept;
	void splat(int index) noexcept;
	void synthesise() noexcept;
	void latch() noexcept;
	void stopLight(bool fromHit) noexcept;
	void stopRelease() noexcept;
	void stopSample(float xl, float xr, bool mono, double& outL, double& outR) noexcept;
	void publish() noexcept;
	void flickerTick() noexcept;
	void noiseSample(double speed, double& outL, double& outR) noexcept;
	/// THE TONE: the Grit, then the Filter, at the noise's own scale (before kNoiseGain).
	void toneSample(ToneState& t, double& outL, double& outR) noexcept;
	void startClick(double size, double hz, double seconds, double place, double phase) noexcept;
	void startPop(double size, double place) noexcept;
	void cutSample(double& l, double& r) noexcept;
	[[nodiscard]] double noiseUnit() noexcept;
	[[nodiscard]] double noiseGauss() noexcept;
	[[nodiscard]] double bedGauss() noexcept;
	[[nodiscard]] double nextUnit() noexcept;
	void seedFrom(int seed) noexcept;
	[[nodiscard]] double sideAt(uint64_t serial, double octaves) const noexcept;
	[[nodiscard]] size_t at(int layer, int k) const noexcept {
		return static_cast<size_t>(layer) * static_cast<size_t>(bins_) + static_cast<size_t>(k);
	}
	void release() noexcept;

	Settings target_ {};
	double sampleRate_ = 48000.0;
	device::ReadingsSink sink_ {};

	// THE TRANSFORM.
	int n_ = kFftAt48k;
	int hop_ = kFftAt48k / kOverlap;
	int bins_ = kFftAt48k / 2 + 1;
	double binHz_ = 48000.0 / kFftAt48k;
	PFFFT_Setup* setup_ = nullptr;
	float* frame_ = nullptr;  ///< aligned, n_
	float* spec_ = nullptr;   ///< aligned, n_
	float* work_ = nullptr;   ///< aligned, n_
	float* specR_ = nullptr;  ///< aligned, n_
	std::vector<float> window_;
	std::vector<float> in_;   ///< the input's mid, a ring of n_
	int inAt_ = 0;
	int hopCount_ = 0;
	std::vector<float> olaL_; ///< overlap-add, a ring of n_
	std::vector<float> olaR_;
	int olaAt_ = 0;
	int olaLive_ = 0;         ///< samples the overlap-add may still hold sound for

	// THE ANALYSIS, of the newest frame.
	std::vector<float> mag_;     ///< input amplitude per bin
	std::vector<float> inFreq_;  ///< instantaneous frequency, bins
	std::vector<float> inPhase_;
	std::vector<float> prevPhase_;
	bool analysed_ = false;

	// THE WAX: kLayers x bins_ each.
	std::array<Layer, kLayers> layers_ {};
	std::vector<float> e_, f_, u_;    ///< the wax: magnitude, frequency (bins), place
	std::vector<float> se_, sf_, su_; ///< its smoke
	std::vector<double> tmpP_, tmpF_, tmpU_;
	int gathering_ = -1;
	uint64_t serial_ = 0;

	// THE RESYNTHESIS.
	std::vector<double> accL_, accR_, accT_, accF_, accN_;
	std::vector<double> outPhase_;
	std::vector<float> lastPower_;
	std::vector<uint8_t> speedLevel_; ///< each bin's Drip speed, quantised to kSpeedLevels
	std::vector<float> shadow_;       ///< kShadowSteps x bins_: the far ear's amplitude
	static constexpr int kSpeedLevels = 65; ///< odd, so Drip 0 is exactly the middle level, speed 1
	DripField drip_ {};
	float dripLatched_ = -1.0f;
	std::array<double, kRings> ringPower_ {};
	std::array<double, kRings> ringRunning_ {};
	std::array<double, kRings> ringFall_ {};    ///< octaves a second the ring's running wax falls (smoke counts against)
	std::array<double, kRings> ringTotal_ {};
	std::array<double, kRings> ringMoving_ {};
	std::array<double, kRings> ringOctaves_ {};
	std::vector<uint8_t> binRing_;              ///< each bin's ring

	// THE STOP WICK.
	std::array<Band, kStopBands> bands_ {};
	int stopBandCount_ = 1;
	double bandMix_ = 0.0; ///< the live tape: 0 the input itself, 1 the bands' sum (Drip up)
	double bandMixStep_ = 1.0;
	std::vector<float> stopBuf_;   ///< kStopBands x 2 channels x stopLen_
	int stopLen_ = 1;
	int stopAt_ = 0;
	std::array<std::array<Svf, 2 * (kStopBands - 1)>, 2> splitLow_ {};
	std::array<std::array<Svf, 2 * (kStopBands - 1)>, 2> splitHigh_ {};
	std::array<std::array<Svf, 16>, 2> splitAp_ {};
	std::array<std::array<float, 3>, kStopBands - 1> splitCoef_ {}; ///< a1, a2, a3 of each corner
	float splitK_ = 1.41421356f;
	bool stopHeld_ = false;        ///< the tape is stopped (or stopping) and not yet released
	bool stopByTrig_ = false;
	int64_t stopHold_ = -1;        ///< samples a hit still holds it stopped; -1 until the next light
	std::vector<float> itdL_, itdR_; ///< each band's far-ear line, kStopBands x itdLen_
	int itdLen_ = 2;
	int itdAt_ = 0;
	double impact_ = 0.0;          ///< Stop's splat burst, its level
	double impactStep_ = 1.0;
	double impactSide_ = 0.0;

	// THE FLAME AND THE RECORD.
	uint32_t flickRng_ = 1;
	uint32_t noiseRng_ = 1;
	uint32_t bedRng_ = 1;
	std::array<double, 3> walk_ {};
	std::array<double, 3> walkTarget_ {};
	double gust_ = 0.0;
	double flame_ = 0.0;          ///< the flicker now, x Flicker, -1..1
	double flameFrom_ = 0.0;      ///< the tremolo's ramp across a tick
	double flameStep_ = 0.0;
	double turn_ = 0.0;           ///< the record's turn, 0..1
	double warp_ = 0.0;
	double warpTarget_ = 0.0;
	double flutter_ = 0.0;
	double wowCents_ = 0.0;
	double presence_ = 0.0;       ///< the noise's share of Noise: the wet's follower, smoothed
	double follow_ = 0.0;         ///< the wet's follower, Attack up and Decay down
	double presenceUp_ = 1.0;
	double presenceDown_ = 1.0;
	double followUp_ = 1.0; ///< Attack's step a sample
	double followRef_ = kNoiseFollowFloor; ///< the wet's recent peak, the noise's whole
	double refFall_ = 1.0;
	double cluster_ = 0.5;        ///< where the dust bunches
	double clusterTarget_ = 0.5;
	std::array<Click, kClickVoices> clickVoices_ {};
	int nextClick_ = 0;
	std::array<double, kMaxScratches> scratchAt_ {};
	std::array<double, kMaxScratches> scratchSize_ {};
	// THE CRACKLE: the dust's band, the pops' burst and lowpass, the playback chain.
	std::array<Svf, 2> dustBand_ {}, popLow_ {}, playLow_ {};
	std::array<double, 2> playHigh_ {};
	std::array<float, 3> dustCoef_ {}, popCoef_ {}, playCoef_ {};
	double playHighStep_ = 0.0;
	int64_t popLeft_ = 0;
	double popEnv_ = 0.0;
	double popFall_ = 1.0;
	double popL_ = 1.0, popR_ = 1.0;
	uint64_t pops_ = 0;
	// THE NOISE's FILTER AND GRIT.
	NoiseFilter noiseFilter_ {};
	bool noiseFilterOn_ = false;
	std::array<float, 3> nfLowCoef_ {}, nfHighCoef_ {}, nfBandCoef_ {};
	ToneState toneNoise_ {};
	ToneState toneWet_ {};
	// EACH KIND's OWN BED AND TEXTURE (the Shape's three).
	std::array<double, 2> bedA_ {}, bedB_ {}, bedC_ {}, digiLow_ {};
	double roar_ = 0.0, roar2_ = 0.0;
	double grain_ = 0.0;      ///< the hiss's grain envelope
	double thump_ = 0.0;      ///< the platter's thump, its level
	double thumpPhase_ = 0.0;
	double thumpHz_ = kThumpHz;
	uint64_t thumps_ = 0;
	uint64_t grains_ = 0;
	std::array<double, 2> pinkA_ {}, pinkB_ {}, pinkC_ {}, hissLow_ {}, hissLow2_ {}, hissLift_ {};
	double hissScale_ = 1.0;
	double rumbleA_ = 0.0, rumbleB_ = 0.0;
	double rumbleScale_ = 1.0;
	double humPhase_ = 0.0;
	int64_t burstLeft_ = 0;
	double noiseL_ = 0.0;
	uint64_t clicks_ = 0;
	uint64_t scratchHits_ = 0;
	uint64_t spits_ = 0;
	// THE CUT.
	std::array<Svf, 2> cutHp_ {}, cutLp_ {};
	std::array<float, 3> cutHpCoef_ {}, cutLpCoef_ {};
	double cutEnv_ = 0.0;
	double cutAttack_ = 1.0, cutRelease_ = 1.0;
	bool cutWasOn_ = false;
	// WEAR, per bin a hop.
	std::vector<float> wearGain_;
	float wearLatched_ = -1.0f;

	// THE PREDATOR.
	double onsetLowL_ = 0.0;
	double onsetLowR_ = 0.0;
	double onsetHighPassStep_ = 1.0;
	float onsetFast_ = 0.0f;
	float onsetSlow_ = 0.0f;
	bool armed_ = true;
	uint64_t sinceHit_ = 0;
	uint64_t minHitSamples_ = 1;
	float fastUp_ = 1.0f;
	float fastDown_ = 1.0f;
	float slowStep_ = 1.0f;
	float slowFall_ = 1.0f;

	static constexpr int kMonoChunk = 256;
	std::array<float, kMonoChunk> monoRight_ {};

	mod::TrigEdge trigEdge_ {};
	bool trigRose_ = false;
	uint64_t asks_ = 0;
	double lastBreakPower_ = 0.0, lastSplatPower_ = 0.0, lastSplatFallen_ = 0.0, lastLiftMin_ = 0.0;
	double blobShare_ = 0.0;    ///< this hop's blob chance over the steady rate (`blobShareOf`)
	double blobLevelWas_ = 0.0; ///< the input's slow level at the last hop
	uint64_t lastAskAt_ = 0;
	uint64_t samplesSeen_ = 0;
	// THE CLOCK: beats since reset (or the song's, while the host says), and the step last lit on.
	device::TransportClock clock_ {};
	double beats_ = 0.0;
	int64_t lastStep_ = 0;
	int clockRate_ = -1;
	bool resyncPending_ = true;
	bool lineCrossed_ = false; ///< a grid line since the last hop
	/// THE POOL WHERE IT IS: Pool's own place, or with Track and a note played, the note's, transposed by Pool.
	[[nodiscard]] double poolLog2() const noexcept {
		return target_.poolTrack && notes_.lastKey() >= 0 ? trackedPoolLog2(target_.pool, notes_.lastKey())
		                                                  : static_cast<double>(target_.pool);
	}
	[[nodiscard]] double secondsPerBeat() const noexcept { return clock_.haveTempo() ? clock_.secondsPerBeat : kFallbackSecondsPerBeat; }
	[[nodiscard]] double clockStepSeconds() const noexcept { return clockStepSecondsOf(target_.rate, secondsPerBeat()); }
	fx::NoteOnsets notes_ {};
	dsp::RandomEvents poisson_ {}; ///< the clock's lights under Poisson, its own stream from the seed
	bool lightPending_ = false;
	uint64_t hits_ = 0;
	uint64_t lights_ = 0;
	uint64_t blobCount_ = 0;
	uint64_t blobDraws_ = 0;
	uint64_t splatCount_ = 0;
	uint64_t dropletCount_ = 0;
	uint64_t folds_ = 0;
	uint64_t framesRun_ = 0;
	uint32_t rng_ = 1;
	int seedLatched_ = -1;

	int tickPhase_ = 0;
	uint64_t quietSamples_ = 0;
	uint64_t quietLimit_ = 1;
	fx::WetHighpass hp_ {};
	bool subThru_ = false;
	dyn::LinearRamp mix_;
	dyn::LinearRamp tapeLevel_; ///< the mixer's wax on Stop's tape
	dyn::LinearRamp dryLevel_;  ///< the mixer's dry send
	std::vector<float> dryLine_; ///< the dry send's wow line, two channels of kDryLineSamples
	int dryAt_ = 0;
	double dryDelay_ = 0.0;     ///< samples behind, as the wow moves it
	dyn::LinearRamp impactLevel_; ///< the mixer's blobs on Stop's splats
	double fadeGain_ = 1.0; ///< this hop's wax after the mixer over before it, as an amplitude (1: no fader down)
};

} // namespace feathers::fx::candle
