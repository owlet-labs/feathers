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
#include "plugin/ui/fm_table_picture.h"

#include <numbers>

#include "dsp/fm_edge_warps.h"
#include "dsp/wavetable_builtin.h"
#include "plugin/ui/theme.h"

#include <algorithm>
#include <cmath>

namespace feathers::ui {

namespace {
constexpr uint32_t kScopeGround = 0xff030509; // the wave picture's own
constexpr float kCornerRadius = 6.0f;
constexpr float kMarkRadius = 5.0f;
/// A mip with more harmonics than the picture has points to show, and rows as long as the source frames.
constexpr int kPictureMip = 2;
} // namespace

FmTablePicture::FmTablePicture(device::Modulatable& table, device::Modulatable& position, Notifier* notifier, std::function<std::shared_ptr<const TableSet>()> imported)
    : table_(table), position_(position), notifier_(notifier), imported_(std::move(imported)) {
	wavetable::ensureBuiltins(); // the message thread's to build; the audio thread only reads them
	mod_ = ModHandle({ ModHandleAxis { &position_, true, [this](double v) { return xOf(v); } } });
	drawn_ = signature();
	onMouseDown() = [this](const visage::MouseEvent& e) { down(e); };
	onMouseDrag() = [this](const visage::MouseEvent& e) {
		if (routing_) {
			mod_.dragRoute(e);
			sayAmount();
			redraw();
		}
		else if (held_) {
			take(e.position);
		}
	};
	onMouseUp() = [this](const visage::MouseEvent&) {
		if (routing_) {
			(void)mod_.endRoute();
			routing_ = false;
		}
		else if (held_) {
			position_.endGesture();
			held_ = false;
		}
		redraw();
	};
	installTooltipHover(*this, *this); // last: it chains the handlers already set
}

float FmTablePicture::xOf(double value) const {
	return kMargin + std::max(width() - 2.0f * kMargin, 1.0f) * static_cast<float>(std::clamp(value, 0.0, 1.0));
}

float FmTablePicture::markY() const { return height() - kMargin; }

double FmTablePicture::valueAt(float x, float width) noexcept {
	return std::clamp(static_cast<double>((x - kMargin) / std::max(width - 2.0f * kMargin, 1.0f)), 0.0, 1.0);
}

const TableSet* FmTablePicture::shown() const {
	const int table = static_cast<int>(std::lround(table_.value()));
	if (table >= 0 && table < wavetable::kBuiltinCount) {
		return wavetable::builtinSet(table);
	}
	keep_ = imported_ ? imported_() : nullptr;
	return keep_.get();
}

void FmTablePicture::setState(std::string empty, std::string why, bool movable) {
	if (empty != empty_ || why != why_ || movable != movable_) {
		empty_ = std::move(empty);
		why_ = std::move(why);
		movable_ = movable;
		redraw();
	}
}

std::vector<float> FmTablePicture::samplesForTest(int count) const { return sectionAt(position_.value(), count, 2.0, false); }

std::vector<float> FmTablePicture::sectionAt(double position, int count, double cycles, bool closed) const {
	const TableSet* table = shown();
	if (table == nullptr || count < 2) {
		return {};
	}
	const TableSet& set = *table;
	const double at = std::clamp(position, 0.0, 1.0) * static_cast<double>(set.frames() - 1);
	const int first = std::min(static_cast<int>(at), set.frames() - 1);
	const int second = std::min(first + 1, set.frames() - 1);
	const float between = static_cast<float>(at - first);
	constexpr int kLength = TableSet::mipLength(kPictureMip);
	const auto read = [&](int frame, double phase) {
		const float* row = set.row(frame, kPictureMip);
		const double x = phase * kLength;
		const int i = std::min(static_cast<int>(x), kLength - 1);
		const float part = static_cast<float>(x - i);
		return row[i] + (row[i + 1] - row[i]) * part;
	};
	const double span = static_cast<double>(closed ? count - 1 : count);
	std::vector<float> out(static_cast<size_t>(count));
	// WITH A WARP THAT ACTS, REMOVE FUNDAMENTAL TAKES OUT THE FIRST HARMONIC OF WHAT IS PLAYED (the warped cycle), at the note's own phase, after the warp: the engine's pure function gives the pair. With none it is the table's own first harmonic, taken
	// at the read phase as the voice does.
	const bool warpActs = warps_[0].type != fmwarp::PhaseWarp::None || warps_[1].type != fmwarp::PhaseWarp::None;
	const bool after = removeFund_ && warpActs;
	wavetable::FirstHarmonic played;
	if (after) {
		played = wavetable::firstHarmonicOfCycle(set, static_cast<float>(std::clamp(position, 0.0, 1.0)), kPictureMip, cycleWarps_, normalize_, scratch_);
	}
	for (int i = 0; i < count; ++i) {
		double phase = cycles * static_cast<double>(i) / span;
		phase -= std::floor(phase);
		if (closed && i == count - 1) {
			phase = std::nextafter(1.0, 0.0); // the cycle's end, not its start again
		}
		const double notePhase = phase;
		const fmwarp::Warped warped = fmedge::applyAll(warps_, phase);
		phase = warped.phase;
		const float gain = warped.gain;
		// THE VOICE'S ORDER: each frame is read at the warped phase, its first harmonic taken out at that same phase, then scaled by its levelling gain, then the two are crossfaded; the warp's gain last.
		float a = read(first, phase);
		float b = read(second, phase);
		if (removeFund_ && !after) {
			const double x = phase * kLength;
			const int k = std::min(static_cast<int>(x), kLength - 1);
			const float part = static_cast<float>(x - k);
			const float* const cosine = TableSet::fundamentalBasis(kPictureMip);
			const float* const sine = cosine + (kLength + 1);
			const float c = cosine[k] + (cosine[k + 1] - cosine[k]) * part;
			const float s = sine[k] + (sine[k + 1] - sine[k]) * part;
			const float* const fa = set.fundamental(first, kPictureMip);
			const float* const fb = set.fundamental(second, kPictureMip);
			a -= fa[0] * c + fa[1] * s;
			b -= fb[0] * c + fb[1] * s;
		}
		float weightA = 1.0f - between, weightB = between;
		if (normalize_) {
			weightA *= set.frameGain(first);
			weightB *= between != 0.0f ? set.frameGain(second) : 0.0f;
		}
		float y = gain * (a * weightA + b * weightB);
		if (after) {
			y -= played.a * static_cast<float>(std::cos(2.0 * std::numbers::pi * notePhase)) + played.b * static_cast<float>(std::sin(2.0 * std::numbers::pi * notePhase));
		}
		out[static_cast<size_t>(i)] = y;
	}
	return out;
}

int FmTablePicture::sliceCount(int frames, float height) noexcept {
	const float rise = (height - 2.0f * kMargin - 8.0f) * 0.32f;
	const int room = std::max(2, static_cast<int>(rise / kSliceStep));
	return std::clamp(std::min(frames, room), 1, kMaxSlices);
}

int FmTablePicture::pointCount(float width) noexcept { return std::clamp(static_cast<int>(width / 2.0f), 24, kMaxPoints); }

double FmTablePicture::movedSection(double here, const ModHandlePlan& plan, bool reached, bool held) noexcept {
	if (!reached || held || plan.axes.empty() || !plan.axes.front().hasDot) {
		return here;
	}
	return std::clamp(static_cast<double>(plan.axes.front().dot), 0.0, 1.0);
}

bool FmTablePicture::modulationReaches() const {
	const device::ModDisplay d = position_.display();
	return d.amount != 0.0f || d.routedElsewhere;
}

std::vector<FmTablePicture::Slice> FmTablePicture::surface(int slices, int points) const {
	const TableSet* table = shown();
	if (table == nullptr) {
		return {};
	}
	std::vector<Slice> out;
	const int n = std::clamp(std::min(slices, table->frames()), 1, kMaxSlices);
	const double here = std::clamp(position_.value(), 0.0, 1.0);
	// THE MOVED SECTION: where modulation has Position now, when that is a place of its own.
	const double moved = movedSection(here, mod_.plan(), modulationReaches(), held_);
	// BACK TO FRONT: the deepest section first, so a nearer one hides what it stands in front of. The current section stands among them at its own depth.
	struct Item {
		Kind kind;
		double at;
	};
	std::vector<Item> items;
	for (int k = 0; k < n; ++k) {
		items.push_back({ Kind::Frame, n == 1 ? 0.0 : static_cast<double>(k) / static_cast<double>(n - 1) });
	}
	items.push_back({ Kind::Current, here });
	std::stable_sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return a.at > b.at; });
	if (std::abs(moved - here) > 1.0e-4) {
		items.push_back({ Kind::Moved, moved }); // last: a ghost over the rest
	}
	for (const Item& item : items) {
		out.push_back({ item.kind, static_cast<float>(item.at), sectionAt(item.at, points, 1.0, true) });
	}
	return out;
}

std::array<float, 8> FmTablePicture::signature() const {
	std::array<float, 8> out { static_cast<float>(table_.value()), static_cast<float>(position_.value()) };
	if (const ModHandlePlan plan = mod_.plan(); !plan.axes.empty()) {
		const ModAxisPlan& a = plan.axes.front();
		const bool dots = modulationReaches() && !held_; // the same rule as the ghost section: a stale number is not drawn
		out[2] = a.halo ? a.glow : 0.0f;
		out[3] = a.hasStroke ? a.strokeLo : -1.0f;
		out[4] = a.hasStroke ? a.strokeHi : -1.0f;
		out[5] = a.hasDot && dots ? a.dot : -1.0f;
		out[6] = a.hasDotR && dots ? a.dotR : -1.0f;
		out[7] = a.stereo ? 1.0f : 0.0f;
	}
	return out;
}

bool FmTablePicture::refresh() {
	const std::array<float, 8> now = signature();
	const TableSet* table = shown();
	const uint64_t serial = table != nullptr ? table->buildSerial() : 0; // an import swaps the table under the same choice
	if (now == drawn_ && warps_ == drawnWarps_ && serial == drawnSerial_ && removeFund_ == drawnRemoveFund_ && normalize_ == drawnNormalize_ && stackParts_ == drawnStackParts_ && stackCents_ == drawnStackCents_) {
		return false;
	}
	drawnStackParts_ = stackParts_;
	drawnStackCents_ = stackCents_;
	drawnRemoveFund_ = removeFund_;
	drawnNormalize_ = normalize_;
	drawnSerial_ = serial;
	drawn_ = now;
	drawnWarps_ = warps_;
	redraw();
	return true;
}

void FmTablePicture::sayAmount() const {
	if (notifier_ != nullptr) {
		const long percent = std::lround(position_.display().amount * 100.0f);
		notifier_->say(std::string(position_.desc().name) + " amount " + (percent >= 0 ? "+" : "") + std::to_string(percent) + '%');
	}
}

void FmTablePicture::down(const visage::MouseEvent& e) {
	if (e.shouldTriggerPopup()) {
		(void)mod_.showMenu(*this);
		return;
	}
	const size_t axis = mod_.routeAxisFor(e.isAltDown(), e.position, markX(), markY());
	if (axis != ModHandle::npos) {
		routing_ = true;
		mod_.beginRoute(axis, e);
		sayAmount();
		redraw();
		return;
	}
	if (!movable_) {
		return; // no table, or one frame: Position does nothing, so a hand takes nothing
	}
	held_ = true;
	position_.beginGesture();
	take(e.position);
}

void FmTablePicture::take(visage::Point at) {
	position_.setValue(valueAt(at.x, width()));
	if (notifier_ != nullptr) {
		notifier_->say(std::string(position_.desc().name) + ' ' + position_.text());
	}
	(void)refresh();
	redraw();
}

void FmTablePicture::draw(visage::Canvas& canvas) {
	const float w = width();
	const float h = height();
	canvas.setColor(kScopeGround);
	canvas.roundedRectangle(0.0f, 0.0f, w, h, kCornerRadius);
	canvas.setColor(kLine);
	canvas.roundedRectangleBorder(0.0f, 0.0f, w, h, kCornerRadius, 1.0f);
	const TableSet* table = shown();
	if (table == nullptr) {
		canvas.setColor(kMuted);
		canvas.text(empty_, font(kKnobReadoutSize), visage::Font::kCenter, 0.0f, 0.0f, w, h - 2.0f * kMargin);
	}
	else {
		// THE SURFACE: each section is one cycle, nearer ones lower and further left, deeper ones higher and further right; each is filled below its curve in the picture's own ground, so it hides what stands behind it.
		const float avail = h - 2.0f * kMargin - 8.0f;
		const float amplitude = avail * 0.34f;
		const float rise = avail * 0.32f;
		const float shift = std::min(w * 0.16f, 40.0f);
		const float plotWidth = std::max(w - 2.0f * kMargin - shift, 8.0f);
		const float bottom = h - kMargin - 8.0f;
		const int points = pointCount(plotWidth);
		const float step = plotWidth / static_cast<float>(points - 1);
		const std::vector<Slice> slices = surface(sliceCount(table->frames(), h), points);
		for (const Slice& s : slices) {
			const float depth = s.at;
			const float floorY = bottom - depth * rise;       // the lowest the section reaches
			const float baseY = floorY - amplitude;           // its zero line
			const float left = kMargin + depth * shift;
			const auto yAt = [&](size_t i) { return baseY - amplitude * std::clamp(s.y[i], -1.0f, 1.0f); };
			if (s.kind != Kind::Moved) {
				canvas.setColor(kScopeGround);
				for (size_t i = 0; i < s.y.size(); ++i) {
					const float y = yAt(i);
					canvas.fill(left + step * static_cast<float>(i) - step * 0.5f, y, step + 0.5f, std::max(floorY - y, 0.0f));
				}
			}
			// THE STACK'S PARTS: faint copies of the current section either side of it, the cycle read a little earlier and later.
			if (s.kind == Kind::Current && s.y.size() > 2) {
				const long period = static_cast<long>(s.y.size()) - 1;
				canvas.setColor(withAlpha(kAccent, 0.22f));
				for (const double offset : StackDepiction::offsets(stackParts_, stackCents_)) {
					const long by = std::lround(offset * static_cast<double>(period));
					const auto at = [&](long i) { return static_cast<size_t>((((i - by) % period) + period) % period); };
					for (long i = 1; i <= period; ++i) {
						canvas.segment(left + step * static_cast<float>(i - 1), baseY - amplitude * std::clamp(s.y[at(i - 1)], -1.0f, 1.0f), left + step * static_cast<float>(i),
						               baseY - amplitude * std::clamp(s.y[at(i)], -1.0f, 1.0f), 1.0f, true);
					}
				}
			}
			float thickness = 1.0f;
			if (s.kind == Kind::Current) {
				canvas.setColor(kAccent);
				thickness = 2.5f;
			}
			else if (s.kind == Kind::Moved) {
				canvas.setColor(withAlpha(kAccent, 0.8f));
				thickness = 1.5f;
			}
			else {
				canvas.setColor(withAlpha(kInk, 0.2f + 0.35f * (1.0f - depth)));
			}
			for (size_t i = 1; i < s.y.size(); ++i) {
				canvas.segment(left + step * static_cast<float>(i - 1), yAt(i - 1), left + step * static_cast<float>(i), yAt(i), thickness, true);
			}
		}
	}
	// WHERE IN THE TABLE: a rail along the foot and the mark on it.
	canvas.setColor(withAlpha(kMuted, 0.3f));
	canvas.fill(kMargin, markY(), std::max(w - 2.0f * kMargin, 0.0f), 1.0f);
	if (!movable_) {
		return;
	}
	const float x = markX();
	mod_.drawUnder(canvas, x, markY(), kMarkRadius);
	canvas.setColor(withAlpha(kAccent, held_ || routing_ ? 0.9f : 0.6f));
	canvas.circle(x - kMarkRadius, markY() - kMarkRadius, 2.0f * kMarkRadius);
	mod_.drawOver(canvas, x, markY(), kMarkRadius);
}

FmImportChip::FmImportChip(std::function<void()> press) : press_(std::move(press)) {
	onMouseDown() = [this](const visage::MouseEvent&) {
		if (available_ && press_) {
			press_();
		}
	};
	installTooltipHover(*this, *this);
}

const char* FmImportChip::tooltipAt(visage::Point) const {
	return available_ ? "Import a wavetable: a WAV file of 2048-sample frames, 1 to 256 of them. It is saved in the patch."
	                  : "Import is not available: this desktop offers no file dialog.";
}

void FmImportChip::draw(visage::Canvas& canvas) {
	canvas.setColor(kSurface);
	canvas.roundedRectangle(0.0f, 0.0f, width(), height(), 4.0f);
	canvas.setColor(available_ ? kInk : withAlpha(kMuted, 0.5f));
	canvas.text("Import", font(kKnobReadoutSize), visage::Font::kCenter, 0.0f, 0.0f, width(), height());
}

} // namespace feathers::ui
