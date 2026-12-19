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

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

// A SAMPLE AS THE FM VOICE SEES IT: audio it does not own, read at any fractional frame through a function the owner
// supplies. The voice is DSP and knows nothing of files, decoders or how the audio is stored; the owner (the FM Source's
// sample holder) keeps the audio alive for every render that can see the view, and stamps a build serial the voice keys on
// (an address is not an identity: a freed sample's place may hold the next one).

namespace feathers::fmx {

struct SampleView {
	/// The owner's audio, opaque here.
	const void* data = nullptr;
	/// CHANNEL `channel`'S VALUE AT FRAME `frame` (fractional, in the file's own frames), band-limited for a read that
	/// moves `step` file frames per call (the owner picks its mip and its kernel by it); 0 outside the file. AUDIO THREAD:
	/// allocates nothing.
	float (*read)(const void* data, int channel, double frame, double step) noexcept = nullptr;
	/// The file's length in frames, its rate, and its channels (1 or 2).
	double frames = 0.0;
	double rate = 48000.0;
	int channels = 1;
	/// THE FILE'S LARGEST MAGNITUDE, stamped by the owner when the file was built (never scanned here): 0 is an all-zero file, which holds no voice.
	float peak = 1.0f;

	[[nodiscard]] bool usable() const noexcept { return data != nullptr && read != nullptr && frames >= 1.0 && rate > 0.0; }
	friend bool operator==(const SampleView&, const SampleView&) = default;
};

//------------------------------------------------------------------------------------------------//
// THE REGION READ: where a sample slot reads, as a pure function of how far it has travelled      //
//------------------------------------------------------------------------------------------------//
//
// The voice owns the state (the unwrapped travel, the start latched at the note, whether and where the key was released, whether the
// read has finished) and asks this, per read, what it means. Nothing here holds state, so a read that skipped N frames (an idle slot)
// lands exactly where one that read them all would: the answer depends on the travel alone.

/// How the read passes the loop's end: it does not loop, it wraps to the loop's start, or it turns back and forth between the two.
enum class SampleLoop : uint8_t { Off, Forward, PingPong };
/// GATED: the region (and its loop) plays while the voice lasts, the voice's own envelope ends it. ONE-SHOT: the region plays to its end
/// whatever the key does; a loop in it holds only while the key is down (a sustain loop), and from the release the read plays on to End.
enum class SamplePlay : uint8_t { Gated, OneShot };

/// THE REGION, in the file's own frames. Every field is taken as given and made sane here (the rules at `sampleRegionRead`).
struct SampleRegion {
	/// Where a note starts (latched by the voice at the note's first sample) and where it stops. An end at or before the start is the file's end.
	double start = 0.0;
	double end = 0.0;
	SampleLoop loop = SampleLoop::Off;
	/// The loop's two points, inside start .. end.
	double loopStart = 0.0;
	double loopEnd = 0.0;
	/// FORWARD ONLY: the loop's seam crossfade, as a fraction (0 .. 0.5) of the loop's length; equal-power. Ping-pong has no seam.
	double crossfade = 0.0;
	/// The fade in at the read's first frames and the fade out before it runs off the region, in frames (linear gain).
	double fadeIn = 0.0;
	double fadeOut = 0.0;
	/// TRUE: the read starts at `end` and travels toward `start` (a negative speed). The loop and the fades are mirrored with it.
	bool reverse = false;
	SamplePlay play = SamplePlay::Gated;

	friend bool operator==(const SampleRegion&, const SampleRegion&) = default;
};

/// THE KEY, AS THE VOICE LATCHED IT: whether it was released and the travel (frames from the start) at the release. The one value the
/// release rule needs: from it the read after the release is closed-form as well.
struct SampleGate {
	bool released = false;
	double releasedAt = 0.0;

	friend bool operator==(const SampleGate&, const SampleGate&) = default;
};

/// WHAT A READ AT THAT TRAVEL MEANS.
struct SampleRead {
	/// The frame to read (fractional, file frames), and its weight; inside a Forward loop's seam window also the partner frame across the
	/// seam and its weight (equal power: `weight^2 + partnerWeight^2 == 1`). Outside the window `partnerWeight` is 0 and `partner` is `frame`.
	double frame = 0.0;
	float weight = 1.0f;
	double partner = 0.0;
	float partnerWeight = 0.0f;
	/// The fades' gain at this frame, 0..1 (1 between the fades).
	float gain = 1.0f;
	/// The read has run off the region for good (no loop holds it): the slot is silent from here, its phase going on.
	bool finished = false;

	friend bool operator==(const SampleRead&, const SampleRead&) = default;
};

/// **THE READ AT `travel`** frames travelled since the latched start (0 or more; the voice adds the step times the speed's size, the
/// direction is `region.reverse`), in a file of `fileFrames` frames, under the key `gate`. PURE AND CLOSED-FORM: no state, no allocation;
/// the same travel gives the same answer however it was reached. AUDIO THREAD SAFE.
///
/// THE RULES (every degenerate case has an answer, and none divides by zero or makes a NaN):
///   - A file of under one frame (or not a number): `finished`, gain 0, frame 0.
///   - `start` is clamped to 0 .. fileFrames; an `end` at or before the start is the file's end (the default End 0 means "to the end"), and
///     an end past the file is the file's end. EMPTY (finished at once) only when the start is at or past the file's end.
///   - `loopStart` and `loopEnd` are clamped into start .. end; a loop shorter than one frame (`loopEnd - loopStart < 1` after the clamp) is Off.
///   - Fades below 0 are 0; fades that together exceed the region are shrunk in proportion until they fit it exactly. The fade in covers the
///     first frames of the READ (near End when reversed); the fade out covers the last frames before the edge the read will run off, and
///     only where nothing will hold it there (no loop, or a One-shot after its release).
///   - Travel below 0 (or not a number) is 0. A speed of 0 is the caller's: the travel does not move, so the read stays on its frame.
///   - FORWARD, LOOP FORWARD: the read runs from start to `loopEnd`, then `loopStart + (travel - (loopEnd - start)) mod length`. The seam
///     window is the crossfade's last frames before `loopEnd` (on every pass, the first included); the partner is the frame one loop length
///     EARLIER, and the crossfade is clamped to half the loop and so that the partner never passes the file's frame 0.
///   - FORWARD, PING-PONG: from start to `loopEnd`, then back to `loopStart` and forward again: a triangle of period twice the loop's length.
///   - REVERSE PLAYS THE SAME FRAMES BACKWARDS: the frame is `(end - 1) - u`, where u is the travel mapped exactly as forward's but with
///     the loop's points mirrored (the head meets the loop at `end - loopStart` and wraps or turns to `end - loopEnd`). Travel 0 reads
///     `end - 1`; a region 100..300 reversed reads 299 at 0 and 99.5 at 199.5, and is finished at 200. LOOP FORWARD reversed wraps from
///     `loopStart` up to `loopEnd`'s frame below it, travelling down; its seam window is the crossfade's last frames before the wrap (in
///     travel), the partner one loop length LATER, the crossfade clamped to `fileFrames - loopEnd` so the partner stays in the file.
///     PING-PONG reversed first arrives at `loopStart`, then the triangle. Reverse with the loop Off finishes at start.
///   - Ping-pong has no seam and ignores the crossfade. The seam's two weights are equal power (`weight^2 + partnerWeight^2 == 1`), the
///     primary falling from 1 to 0 across the window as the partner rises, so the wrap lands on the partner's frame with no step.
///   - THE RELEASE (One-shot only; Gated ignores the key) IS CONTINUOUS: after `gate.releasedAt` the frame is the pre-release frame at that
///     travel (looped, on whatever ping-pong leg it was on) plus the REGION's direction times the travel since (toward End, or toward Start
///     when reversed, whatever the leg's direction: a head on a backward leg turns at the release, a kink, not a step); no loop holds it
///     after. A release before the read reached the loop is no loop at all. A release inside a Forward seam window DROPS THE CROSSFADE:
///     the primary alone, at weight 1, from the release on (deliberate: the seam belongs to a held loop).
///   - A RELEASE FROM A LOOP fades out over `min(fadeOut, span - u at the release)`: a release already inside the fade-out zone (the loop's
///     far end lies there) fades from gain 1 over the way left, so the gain does not step at the release. With no loop the full fade out
///     applies, before any release as after it.
///   - THE EDGE: where nothing holds the read, it is `finished` once u reaches the region's span (the same test both ways: the head at
///     `end` forward, below `start` reversed): gain 0 and the frame clamped to the region's edge (`end` forward, `start` reversed). The
///     boundary frame itself is not read.
[[nodiscard]] inline SampleRead sampleRegionRead(double travel, const SampleRegion& region, double fileFrames, const SampleGate& gate) noexcept {
	SampleRead out;
	if (!(fileFrames >= 1.0)) {
		out.gain = 0.0f;
		out.finished = true;
		return out;
	}
	const double fileEnd = fileFrames;
	// THE REGION, made sane.
	const double s = std::clamp(std::isfinite(region.start) ? region.start : 0.0, 0.0, fileEnd);
	const double e = region.end > s && std::isfinite(region.end) ? std::min(region.end, fileEnd) : fileEnd;
	if (!(e > s)) {
		out.frame = s;
		out.partner = s;
		out.gain = 0.0f;
		out.finished = true;
		return out;
	}
	const double span = e - s;
	const double ls = std::clamp(std::isfinite(region.loopStart) ? region.loopStart : s, s, e);
	const double le = std::clamp(std::isfinite(region.loopEnd) ? region.loopEnd : e, s, e);
	const double len = le - ls;
	const bool looped = region.loop != SampleLoop::Off && len >= 1.0;
	double fi = std::isfinite(region.fadeIn) ? std::max(0.0, region.fadeIn) : 0.0;
	double fo = std::isfinite(region.fadeOut) ? std::max(0.0, region.fadeOut) : 0.0;
	if (fi + fo > span) {
		const double k = span / (fi + fo);
		fi *= k;
		fo *= k;
	}
	const double t = travel > 0.0 && std::isfinite(travel) ? travel : 0.0;
	const bool rev = region.reverse;
	// THE READ IN ITS OWN COORDINATE u: 0 at the first frame read, `span` at the edge it runs off. Forward the frame is `start + u`; reversed
	// it is the mirror, `(end - 1) - u`, so a reversed read plays the same frames backwards. The loop's points in u: the head meets the loop
	// at `uEnd` (loopEnd forward, loopStart reversed) and wraps or turns back to `uStart`.
	const double uStart = rev ? e - le : ls - s;
	const double uEnd = rev ? e - ls : le - s;
	const auto frameOf = [&](double u) { return rev ? (e - 1.0) - u : s + u; };
	// THE PRE-RELEASE u AT TRAVEL `x`: the plain read until the loop is met, then the loop's mapping.
	const auto held = [&](double x) -> double {
		if (!looped || x < uEnd) {
			return x;
		}
		const double v = x - uEnd;
		if (region.loop == SampleLoop::Forward) {
			return uStart + std::fmod(v, len);
		}
		const double q = std::fmod(v, 2.0 * len);
		return q < len ? uEnd - q : uStart + (q - len);
	};
	const bool releasedNow = region.play == SamplePlay::OneShot && gate.released && t >= std::max(0.0, gate.releasedAt);
	double u = 0.0;
	bool free = !looped; // nothing will hold the read: the edge and the fade out apply
	double foNow = fo;   // the fade out in force: a release from a loop fades over the way left when that is shorter
	if (releasedNow) {
		const double r = std::isfinite(gate.releasedAt) ? std::max(0.0, gate.releasedAt) : 0.0;
		const double atRelease = held(r);
		u = atRelease + (t - r); // the region's direction is +u, whatever the leg was doing
		free = true;
		if (looped) {
			foNow = std::min(fo, span - atRelease);
		}
	}
	else {
		u = held(t);
	}
	// THE EDGE: finished once u reaches the span, the same test both ways; the frame clamped to the region's edge.
	if (free && u >= span) {
		out.frame = rev ? s : e;
		out.partner = out.frame;
		out.weight = 1.0f;
		out.gain = 0.0f;
		out.finished = true;
		return out;
	}
	const double head = frameOf(u);
	out.frame = head;
	out.partner = head;
	// THE SEAM (Forward loop, while it holds): the window before the wrap in u, the partner one loop length across it (earlier forward,
	// later reversed), the crossfade clamped so the partner stays inside the file.
	if (looped && !free && region.loop == SampleLoop::Forward) {
		double w = std::isfinite(region.crossfade) ? std::clamp(region.crossfade, 0.0, 0.5) * len : 0.0;
		w = std::min(w, rev ? std::max(0.0, fileEnd - le) : ls);
		if (w > 1.0e-9) {
			const double into = u - (uEnd - w);
			if (into > 0.0 && into <= w) {
				const double x = into / w;
				constexpr double kQuarterTurn = 1.5707963267948966;
				out.weight = static_cast<float>(std::cos(x * kQuarterTurn));
				out.partnerWeight = static_cast<float>(std::sin(x * kQuarterTurn));
				out.partner = rev ? head + len : head - len;
			}
		}
	}
	// THE FADES (they multiply): in over the read's first frames, out over the last before an edge nothing holds it from.
	double gain = 1.0;
	if (fi > 0.0) {
		gain *= std::min(1.0, t / fi);
	}
	if (free && foNow > 0.0) {
		gain *= std::clamp((span - u) / foNow, 0.0, 1.0);
	}
	out.gain = static_cast<float>(gain);
	return out;
}

/// **THE HEAD AT `travel`**: the frame the read is at (as `sampleRegionRead` gives it, the seam's partner aside) and which way it moves
/// through the file, +1 toward later frames, -1 toward earlier (a ping-pong's leg, a reversed read). `finished` as the read says. PURE.
struct SampleHead {
	double frame = 0.0;
	int direction = 1;
	bool finished = false;

	friend bool operator==(const SampleHead&, const SampleHead&) = default;
};

/// **THE REBASE: A GEOMETRY CHANGE DOES NOT MOVE THE HEAD.** When the region's geometry changes under a sounding note (End, a loop point,
/// the loop mode, the direction), the voice asks for the travel under `next` at which the head is
/// where it is under `prev` at `travel`: the same FRAME, and moving the same way through the file where `next` lets it (a ping-pong leg
/// is kept; a direction flip turns it round, by definition of the flip). The key is rebased with it: under `next` the released read
/// continues from the same frame (`gate.releasedAt` moved so that the travel since the release is unchanged).
///   - A HEAD A HELD LOOP OF `next` CANNOT HOLD where it is (its loop end moved behind the head, or the loop turned on with the head past
///     its end): FORWARD, an early wrap to the loop's start (`loopStart` forward, `loopEnd - 1` reversed), a step with no seam smoothing;
///     PING-PONG, a turn at the new far end, `u' = uEnd'` on the down leg (continuous to within the move).
///   - A head past `next`'s region (End moved behind it): a free read is `finished` from there; a held one is placed as above.
///   - The loop turned off: the head keeps its frame and runs on to the edge.
///   - A DIRECTION FLIP keeps the frame and turns the head round in the file: a head on a ping-pong's down leg stays on the down leg of
///     the flipped u (u is mirrored with the direction), so it now moves the other way through the file.
///   - Not a geometry change (only fades, the crossfade, the play mode): `travel` and `gate` come back unchanged.
/// PURE AND CLOSED-FORM in (`prev`, `next`, `travel`, `gate`): no state, no allocation. The VOICE keeps the bias the rebase gives (in the
/// travel's own fixed point) and the gate it returns; the read stays a function of the travel alone.
struct SampleRebase {
	double travel = 0.0;
	SampleGate gate {};

	friend bool operator==(const SampleRebase&, const SampleRebase&) = default;
};
/// Whether `a` and `b` differ in what the head's place depends on (start, End, loop mode and points, direction): the rebase's trigger.
[[nodiscard]] inline bool sampleGeometryDiffers(const SampleRegion& a, const SampleRegion& b) noexcept {
	return a.start != b.start || a.end != b.end || a.loop != b.loop || a.loopStart != b.loopStart || a.loopEnd != b.loopEnd || a.reverse != b.reverse;
}
namespace detail {
/// THE REGION MADE SANE as `sampleRegionRead` makes it, in the read's coordinate u (the rules there).
struct SampleGeom {
	bool ok = false;
	double s = 0.0, e = 0.0, span = 0.0, len = 0.0, uStart = 0.0, uEnd = 0.0;
	bool looped = false;
	bool rev = false;
	[[nodiscard]] double frameOf(double u) const noexcept { return rev ? (e - 1.0) - u : s + u; }
	[[nodiscard]] double uOf(double frame) const noexcept { return rev ? (e - 1.0) - frame : frame - s; }
};
inline SampleGeom sampleGeomOf(const SampleRegion& region, double fileFrames) noexcept {
	SampleGeom g;
	if (!(fileFrames >= 1.0)) {
		return g;
	}
	g.s = std::clamp(std::isfinite(region.start) ? region.start : 0.0, 0.0, fileFrames);
	g.e = region.end > g.s && std::isfinite(region.end) ? std::min(region.end, fileFrames) : fileFrames;
	if (!(g.e > g.s)) {
		return g;
	}
	g.span = g.e - g.s;
	const double ls = std::clamp(std::isfinite(region.loopStart) ? region.loopStart : g.s, g.s, g.e);
	const double le = std::clamp(std::isfinite(region.loopEnd) ? region.loopEnd : g.e, g.s, g.e);
	g.len = le - ls;
	g.looped = region.loop != SampleLoop::Off && g.len >= 1.0;
	g.rev = region.reverse;
	g.uStart = g.rev ? g.e - le : ls - g.s;
	g.uEnd = g.rev ? g.e - ls : le - g.s;
	g.ok = true;
	return g;
}
/// WHERE THE READ IS AT `travel`, in u, which way u moves (+1, or -1 on a ping-pong's way back), and whether nothing holds it.
struct SampleAt {
	double u = 0.0;
	int du = 1;
	bool free = true;
	bool released = false;
	double releasedAt = 0.0;
};
inline SampleAt sampleAtOf(const SampleGeom& g, const SampleRegion& region, double travel, const SampleGate& gate) noexcept {
	SampleAt a;
	const double t = travel > 0.0 && std::isfinite(travel) ? travel : 0.0;
	const auto held = [&](double x, int* du) -> double {
		*du = 1;
		if (!g.looped || x < g.uEnd) {
			return x;
		}
		const double v = x - g.uEnd;
		if (region.loop == SampleLoop::Forward) {
			return g.uStart + std::fmod(v, g.len);
		}
		const double q = std::fmod(v, 2.0 * g.len);
		if (q < g.len) {
			*du = -1;
			return g.uEnd - q;
		}
		return g.uStart + (q - g.len);
	};
	if (region.play == SamplePlay::OneShot && gate.released && t >= std::max(0.0, gate.releasedAt)) {
		const double r = std::isfinite(gate.releasedAt) ? std::max(0.0, gate.releasedAt) : 0.0;
		int du = 1;
		a.u = held(r, &du) + (t - r);
		a.du = 1;
		a.free = true;
		a.released = true;
		a.releasedAt = r;
		return a;
	}
	a.u = held(t, &a.du);
	a.free = !g.looped;
	return a;
}
/// THE TRAVEL AT WHICH THE HELD (UNRELEASED) READ OF `g` IS AT `u` MOVING `du`: on its first pass while it has not yet wrapped (`wrapped`
/// false), else on the first pass through the loop after a wrap; a head the loop cannot hold is put where a wrap would.
inline double sampleHeldTravelOf(const SampleGeom& g, const SampleRegion& region, double u, int du, bool wrapped) noexcept {
	if (!g.looped) {
		return std::max(0.0, u);
	}
	if (u < g.uStart) {
		return std::max(0.0, u); // in the lead-in, before the loop
	}
	if (u >= g.uEnd) {
		return g.uEnd; // behind the loop's end: where the wrap (or a ping-pong's turn) puts it
	}
	if (region.loop == SampleLoop::Forward) {
		return wrapped ? g.uEnd + (u - g.uStart) : u;
	}
	if (du < 0) {
		return g.uEnd + std::min(g.uEnd - u, g.len); // on the way back
	}
	return wrapped ? g.uEnd + g.len + (u - g.uStart) : u;
}
} // namespace detail

inline SampleHead sampleHeadAt(double travel, const SampleRegion& region, double fileFrames, const SampleGate& gate) noexcept {
	SampleHead h;
	const detail::SampleGeom g = detail::sampleGeomOf(region, fileFrames);
	if (!g.ok) {
		h.frame = g.s;
		h.finished = true;
		return h;
	}
	const detail::SampleAt a = detail::sampleAtOf(g, region, travel, gate);
	h.direction = g.rev ? -a.du : a.du;
	if (a.free && a.u >= g.span) {
		h.frame = g.rev ? g.s : g.e;
		h.finished = true;
		return h;
	}
	h.frame = g.frameOf(a.u);
	return h;
}

inline SampleRebase sampleRebase(double travel, const SampleGate& gate, const SampleRegion& prev, const SampleRegion& next, double fileFrames) noexcept {
	SampleRebase out { travel, gate };
	if (!sampleGeometryDiffers(prev, next)) {
		return out;
	}
	const detail::SampleGeom gp = detail::sampleGeomOf(prev, fileFrames);
	const detail::SampleGeom gn = detail::sampleGeomOf(next, fileFrames);
	if (!gp.ok || !gn.ok) {
		return out;
	}
	const detail::SampleAt ap = detail::sampleAtOf(gp, prev, travel, gate);
	if (ap.free && ap.u >= gp.span) {
		return out; // already run off: it stays so
	}
	// THE HEAD: its frame and which way it moves through the file; a flip of the direction turns it round, by definition.
	const double frame = gp.frameOf(ap.u);
	int fileDir = gp.rev ? -ap.du : ap.du;
	if (prev.reverse != next.reverse) {
		fileDir = -fileDir;
	}
	const double u = gn.uOf(frame);
	const int du = gn.rev ? -fileDir : fileDir;
	const double t = travel > 0.0 && std::isfinite(travel) ? travel : 0.0;
	if (ap.released) {
		// RELEASED: the read since the release is unchanged, and the pre-release read is put where it lands the head.
		const double since = t - ap.releasedAt;
		const double w = u - since;
		// A pre-release read that would lie before the region's start (`w` below 0) is a release point below 0: the read takes it as 0, where every held read is still at its
		// start, so the head is at `u` all the same, and the time since the release is kept exactly.
		// A pre-release read past where `next`'s held loop can be (`w` at or past its end) cannot keep both: the FRAME is kept, the release placed at the last travel before the loop
		// (where the held read is still `travel` itself), the time since it the least it can be moved.
		if (gn.looped && w >= gn.uEnd) {
			const double r = std::nextafter(gn.uEnd, 0.0);
			out.gate.releasedAt = r;
			out.travel = std::max(0.0, u);
			return out;
		}
		const double r = w >= 0.0 ? detail::sampleHeldTravelOf(gn, next, w, 1, ap.releasedAt >= gp.uEnd) : w;
		out.travel = std::max(0.0, r + since); // a head before the new read's start: at its start (the travel is never below 0)
		out.gate.releasedAt = r + since >= 0.0 ? r : out.travel - since; // r itself where it stands (a sum taken back would round off the loop's end)
		return out;
	}
	out.travel = detail::sampleHeldTravelOf(gn, next, u, du, gp.looped && t >= gp.uEnd);
	if (gate.released && std::isfinite(gate.releasedAt)) {
		out.gate.releasedAt = gate.releasedAt + (out.travel - t); // a release still ahead of the head keeps its distance ahead
	}
	return out;
}

} // namespace feathers::fmx
