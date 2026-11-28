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

#include "plugin/ui/plugin_card.h"

#include "plugin/ui/theme.h"

#include <visage_app/application_editor.h>
#include <visage_windowing/windowing.h>

#include <algorithm>
#include <cmath>

namespace feathers::ui {

namespace {

namespace pl = fx::plugin;

/// THE NATIVE WINDOW OF THE EDITOR THIS CARD IS IN (an X11 window id, an NSView, an HWND), or 0: the frame around the plugin's editor stays above it.
uint64_t nativeWindowAbove(const visage::Frame& frame) {
	for (const visage::Frame* f = &frame; f != nullptr; f = f->parent()) {
		if (const auto* editor = dynamic_cast<const visage::ApplicationEditor*>(f); editor != nullptr && editor->window() != nullptr) {
			return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(editor->window()->nativeHandle()));
		}
	}
	return 0;
}

} // namespace

/// A LABELLED CONTROL THAT IS PRESSED, and nothing more (the card's open-editor control).
class PluginButton final : public visage::Frame {
public:
	explicit PluginButton(std::function<void()> pressed) : pressed_(std::move(pressed)) {
		onMouseDown() = [this](const visage::MouseEvent&) {
			if (pressed_) {
				pressed_();
			}
		};
	}
	void setLabel(std::string label) {
		if (label != label_) {
			label_ = std::move(label);
			redraw();
		}
	}
	void setActive(bool active) {
		if (active != active_) {
			active_ = active;
			redraw();
		}
	}
	void draw(visage::Canvas& canvas) override {
		canvas.setColor(active_ ? kValue : kSurface);
		canvas.roundedRectangle(0.0f, 0.0f, width(), height(), 3.0f);
		canvas.setColor(active_ ? kSurface : kInk);
		canvas.text(label_, font(kKnobLabelSize), visage::Font::kCenter, 0.0f, 0.0f, width(), height());
	}

private:
	std::function<void()> pressed_;
	std::string label_;
	bool active_ = false;
};

PluginCard::PluginCard(backplane::DeviceHost& host, WidgetRegistry&, DeviceInstanceId id, Notifier* notifier)
    : host_(host), device_(id), notifier_(notifier) {
	controls_.resize(pl::kBankSize);
	labels_.resize(pl::kBankSize);
	for (size_t k = 0; k < pl::kBankSize; ++k) {
		labels_[k] = "A" + std::string(k < 9 ? "0" : "") + std::to_string(k + 1);
		auto knob = std::make_unique<Knob>(control(k), labels_[k].c_str(), notifier_);
		knob->setFaceDiameter(kKnobDiameter);
		knob->setVisible(false);
		addChild(knob.get());
		knobs_.push_back(std::move(knob));
	}
	open_ = std::make_unique<PluginButton>([this] { toggleEditor(); });
	open_->setVisible(false);
	addChild(open_.get());
	// THE HEAD'S OCCUPANTS, and the assign tags: a press on a tag arms (or disarms) its control.
	onMouseDown() = [this](const visage::MouseEvent& e) {
		noteCardPress(e);
		if (slotMenuAt(e.position)) {
			pressSlotMenu();
			return;
		}
		if (folded()) {
			return;
		}
		for (size_t cell = 0; cell < pl::kBankSize; ++cell) {
			if (cell <= face_.bound && tagBounds(cell).contains(e.position)) {
				toggleArm(cell);
				return;
			}
		}
	};
	refreshFace();
}

PluginCard::~PluginCard() = default;

DeviceControl& PluginCard::control(size_t k) const {
	if (controls_[k] == nullptr) {
		controls_[k] = std::make_unique<DeviceControl>(host_, device_, pl::kDescriptor, pl::kFirstBank + k, mod_, history_);
	}
	return *controls_[k];
}

void* PluginCard::surface() const { return host_.containerSurfaceOf(device_); }

void PluginCard::setModulation(ModState* mod, EditHistory* history) {
	mod_ = mod;
	history_ = history;
	for (auto& knob : knobs_) {
		knob->setModulation(mod, history);
	}
	for (size_t k = 0; k < pl::kBankSize; ++k) {
		control(k).setModulation(mod, history);
	}
}

float PluginCard::heightForRows(size_t rows) {
	return kSlotHeadHeight + 4.0f + kHeaderHeight + kRowGap + static_cast<float>(rows) * kCellHeight + kPad;
}

float PluginCard::laneHeightAt(float) const { return folded() ? foldedHeight() : heightForRows(rowsNeeded()) + noticeHeight(); }

float PluginCard::laneExtent(float cross) const {
	if (folded()) {
		return kCardHeadHeight;
	}
	return FxCard::laneExtent(cross);
}

std::string PluginCard::headName() const { return face_.name.empty() ? std::string("Plugin") : face_.name; }

visage::Bounds PluginCard::cellBounds(size_t cell) const {
	const float left = bodyLeft() + kPad;
	const float cellWidth = std::max(0.0f, bodyWidth() - 2.0f * kPad) / static_cast<float>(kColumns);
	const float top = kSlotHeadHeight + 4.0f + kHeaderHeight + kRowGap + noticeHeight();
	return { left + cellWidth * static_cast<float>(cell % kColumns), top + kCellHeight * static_cast<float>(cell / kColumns), cellWidth,
		     kCellHeight };
}

visage::Bounds PluginCard::tagBounds(size_t cell) const {
	const visage::Bounds c = cellBounds(cell);
	return { c.x() + 1.0f, c.y() + Knob::columnHeight(kKnobDiameter), std::max(0.0f, c.width() - 2.0f), kTagHeight };
}

void PluginCard::resized() { layOut(); }
void PluginCard::foldedChanged() { layOut(); }

void PluginCard::layOut() {
	const bool open = !folded();
	for (size_t k = 0; k < pl::kBankSize; ++k) {
		const visage::Bounds c = cellBounds(k);
		// `setBounds` UNCONDITIONALLY, so a scale change reaches every knob (CLAUDE.md's DPI rule).
		knobs_[k]->setBounds(c.x(), c.y(), c.width(), Knob::columnHeight(kKnobDiameter));
		knobs_[k]->setVisible(open && k < face_.bound);
	}
	const float buttonWidth = 78.0f;
	const float left = bodyLeft() + kPad;
	const float right = left + std::max(0.0f, bodyWidth() - 2.0f * kPad);
	open_->setBounds(right - buttonWidth, kSlotHeadHeight + 4.0f + 1.0f, buttonWidth, kHeaderHeight - 2.0f);
	open_->setVisible(open && editor_.available);
}

size_t PluginCard::rowsNeeded() const {
	// THE BOUND CONTROLS AND THE NEXT FREE SLOT, in rows of `kColumns`: one row to start, at most `kMaxRows`.
	const size_t cells = std::min(face_.bound + 1, pl::kBankSize);
	return std::clamp((cells + kColumns - 1) / kColumns, size_t { 1 }, kMaxRows);
}

size_t PluginCard::knobsShown() const {
	size_t n = 0;
	for (const auto& knob : knobs_) {
		n += knob->isVisible() ? 1 : 0;
	}
	return n;
}

bool PluginCard::openButtonShown() const { return open_->isVisible(); }

void PluginCard::refreshFace() {
	void* s = surface();
	if (s == nullptr) {
		face_ = {};
		face_.name = "Plugin";
		face_.status = "not running";
		editor_ = {};
		return;
	}
	face_ = pl::faceInfo(s);
	editor_ = pl::editorInfo(s);
}

void PluginCard::toggleEditor() {
	void* s = surface();
	if (s == nullptr) {
		return;
	}
	if (pl::editorInfo(s).open) {
		pl::closeEditor(s);
	}
	else {
		(void)pl::openEditor(s, nativeWindowAbove(*this), static_cast<double>(dpiScale()));
	}
	updateContent();
}

void PluginCard::toggleArm(size_t cell) {
	void* s = surface();
	if (s == nullptr || cell > face_.bound || cell > pl::kBankSize - 1) { // up to the next free slot
		return;
	}
	// A SECOND PRESS ON THE ARMED TAG DISARMS IT, as arming a source twice does.
	pl::setArmed(s, pl::armedControl(s) == static_cast<int>(cell) ? -1 : static_cast<int>(cell));
	if (notifier_ != nullptr && pl::armedControl(s) >= 0) {
		notifier_->say("Touch a control in the plugin's window to assign it");
	}
	updateContent();
}

bool PluginCard::updateContent() {
	refreshFace();
	// THE GLOW'S COLOUR IS THE HOST'S OWN MAPPING COLOUR, handed on to the frame whenever it changes (a hue rotation moves it).
	if (void* s = surface(); s != nullptr) {
		const uint32_t rgb = kModulation & 0xFFFFFFu;
		if (rgb != glowGiven_) {
			glowGiven_ = rgb;
			pl::setEditorGlowColor(s, rgb);
		}
	}
	bool changed = !drawnValid_;
	const size_t rows = rowsNeeded();
	changed = changed || rows != drawnRows_ || face_.name != drawnName_ || face_.status != drawnStatus_ || face_.bound != drawnBound_ || face_.armed != drawnArmed_
	          || face_.notice != drawnNotice_ || editor_.open != drawnEditorOpen_ || editor_.available != drawnEditorAvailable_;
	if (changed) {
		drawnValid_ = true;
		drawnName_ = face_.name;
		drawnStatus_ = face_.status;
		drawnBound_ = face_.bound;
		const bool taller = rows != drawnRows_ || face_.notice.empty() != drawnNotice_.empty();
		drawnNotice_ = face_.notice;
		drawnRows_ = rows;
		drawnArmed_ = face_.armed;
		drawnEditorOpen_ = editor_.open;
		drawnEditorAvailable_ = editor_.available;
		for (size_t k = 0; k < face_.boundNames.size() && k < labels_.size(); ++k) {
			if (!face_.boundNames[k].empty()) {
				labels_[k] = face_.boundNames[k];
				knobs_[k]->setLabel(labels_[k].c_str());
			}
		}
		layOut();
		open_->setLabel(editor_.open ? "Close editor" : "Open editor");
		open_->setActive(editor_.open);
		// A CARD THAT GROWS AS CONTROLS ARE BOUND asks the lane that holds it to measure again.
		if (taller && parent() != nullptr) {
			parent()->resized();
		}
		redraw();
	}
	return changed;
}

void PluginCard::drawContent(visage::Canvas& canvas) {
	if (folded()) {
		return;
	}
	const float left = bodyLeft() + kPad;
	const float width = std::max(0.0f, bodyWidth() - 2.0f * kPad);
	const float titleY = kSlotHeadHeight + 4.0f;
	const float buttonRoom = editor_.available ? 78.0f + 6.0f : 0.0f;
	// THE HEAD ALREADY NAMES THE PLUGIN: this row is its status (what is wrong, or what the armed assign wants), with the open control at its right.
	canvas.setColor(face_.armed >= 0 ? kModulation : kMuted);
	canvas.text(face_.status, font(kKnobLabelSize), visage::Font::kLeft, left, titleY, std::max(0.0f, width - buttonRoom), kHeaderHeight);
	if (!face_.notice.empty()) {
		float y = titleY + kHeaderHeight;
		size_t lines = 0;
		for (const std::string& line : wrappedLines(face_.notice, font(kKnobLabelSize), width)) {
			if (lines++ == kNoticeLines) {
				break;
			}
			canvas.setColor(kInk);
			canvas.text(line, font(kKnobLabelSize), visage::Font::kLeft, left, y, width, kNoticeLine);
			y += kNoticeLine;
		}
	}
	for (size_t cell = 0; cell <= std::min(face_.bound, pl::kBankSize - 1); ++cell) {
		const visage::Bounds c = cellBounds(cell);
		const bool armed = face_.armed == static_cast<int>(cell);
		if (armed) {
			// THE ARMED GROUND, the macro assign idiom's: the mapping colour at `kArmGlowAlpha`.
			canvas.setColor(withAlpha(kModulation, kArmGlowAlpha));
			canvas.roundedRectangle(c.x(), c.y(), c.width(), c.height(), 4.0f);
		}
		const visage::Bounds t = tagBounds(cell);
		if (cell < face_.bound) {
			canvas.setColor(armed ? kModulation : kMuted);
			canvas.text(armed ? "touch..." : "assign", font(kKnobLabelSize), visage::Font::kCenter, t.x(), t.y(), t.width(), t.height());
		}
		else {
			// THE NEXT FREE SLOT: an outline and "+ assign".
			canvas.setColor(armed ? kModulation : kMuted);
			canvas.text(armed ? "touch..." : "+ assign", font(kKnobLabelSize), visage::Font::kCenter, c.x(), c.y(), c.width(), c.height());
		}
	}
}

} // namespace feathers::ui
