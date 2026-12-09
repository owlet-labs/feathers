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

FmTablePicture::FmTablePicture(device::Modulatable& table, device::Modulatable& position, Notifier* notifier, std::function<const TableSet*()> imported)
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
	return imported_ ? imported_() : nullptr;
}

void FmTablePicture::setState(std::string empty, std::string why, bool movable) {
	if (empty != empty_ || why != why_ || movable != movable_) {
		empty_ = std::move(empty);
		why_ = std::move(why);
		movable_ = movable;
		redraw();
	}
}

std::vector<float> FmTablePicture::samplesForTest(int count) const {
	const TableSet* table = shown();
	if (table == nullptr) {
		return {};
	}
	const TableSet& set = *table;
	const double at = std::clamp(position_.value(), 0.0, 1.0) * static_cast<double>(set.frames() - 1);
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
	std::vector<float> out(static_cast<size_t>(count));
	for (int i = 0; i < count; ++i) {
		double phase = 2.0 * static_cast<double>(i) / static_cast<double>(count);
		phase -= std::floor(phase);
		float gain = 1.0f;
		for (const fmwarp::Prepared& warp : warps_) {
			if (warp.type != fmwarp::PhaseWarp::None) {
				const fmwarp::Warped w = fmwarp::apply(warp, phase);
				phase = w.phase;
				gain *= w.gain;
			}
		}
		const float a = read(first, phase);
		out[static_cast<size_t>(i)] = gain * (a + (read(second, phase) - a) * between);
	}
	return out;
}

std::array<float, 8> FmTablePicture::signature() const {
	std::array<float, 8> out { static_cast<float>(table_.value()), static_cast<float>(position_.value()) };
	if (const ModHandlePlan plan = mod_.plan(); !plan.axes.empty()) {
		const ModAxisPlan& a = plan.axes.front();
		out[2] = a.halo ? a.glow : 0.0f;
		out[3] = a.hasStroke ? a.strokeLo : -1.0f;
		out[4] = a.hasStroke ? a.strokeHi : -1.0f;
		out[5] = a.hasDot ? a.dot : -1.0f;
		out[6] = a.hasDotR ? a.dotR : -1.0f;
		out[7] = a.stereo ? 1.0f : 0.0f;
	}
	return out;
}

bool FmTablePicture::refresh() {
	const std::array<float, 8> now = signature();
	const TableSet* table = shown();
	const uint64_t serial = table != nullptr ? table->buildSerial() : 0; // an import swaps the table under the same choice
	if (now == drawn_ && warps_ == drawnWarps_ && serial == drawnSerial_) {
		return false;
	}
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
	const float middle = (h - 2.0f * kMargin) * 0.5f;
	canvas.setColor(withAlpha(kMuted, 0.15f));
	canvas.fill(0.0f, middle, w, 1.0f);
	const int points = std::max(2, static_cast<int>(w));
	const std::vector<float> y = samplesForTest(points);
	if (y.empty()) {
		canvas.setColor(kMuted);
		canvas.text(empty_, font(kKnobReadoutSize), visage::Font::kCenter, 0.0f, 0.0f, w, h - 2.0f * kMargin);
	}
	canvas.setColor(kAccent);
	const float amplitude = std::max(middle - 4.0f, 1.0f);
	for (size_t i = 1; i < y.size(); ++i) {
		canvas.segment(static_cast<float>(i - 1), middle - amplitude * y[i - 1], static_cast<float>(i), middle - amplitude * y[i], 1.5f, true);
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
