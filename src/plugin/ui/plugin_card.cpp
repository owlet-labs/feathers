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

#include "plugin/ui/mod_state.h"
#include "plugin/ui/theme.h"

#include <visage_app/application_editor.h>
#include <visage_windowing/windowing.h>

#include <algorithm>
#include <bit>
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
	for (size_t k = 0; k < pl::kBankSize; ++k) {
		knobs_[k]->setCardRow({ .describe =
		                            [this, k] {
			                            void* s = surface();
			                            const bool held = s != nullptr && pl::useOfControl(s, k) != 0u;
			                            return std::pair<std::string, bool> { held ? "Remove from card (it has a route or a host pin)" : "Remove from card", !held };
		                            },
		                        .pick =
		                            [this, k] {
			                            if (void* s = surface()) {
				                            pl::removeFromCard(s, k);
				                            (void)updateContent();
			                            }
		                            } });
	}
	add_ = std::make_unique<PluginButton>([this] { pressAdd(); });
	add_->setLabel("+");
	add_->setVisible(false);
	addChild(add_.get());
	// THE HEAD'S OCCUPANTS.
	onMouseDown() = [this](const visage::MouseEvent& e) {
		noteCardPress(e);
		if (slotMenuAt(e.position)) {
			pressSlotMenu();
			return;
		}
		// THE HEAD'S ENABLE SQUARE: the base owns the toggle (the bypass), the card only routes the press.
		if (enablePressAt(e.position)) {
			return;
		}
	};
	refreshFace();
	// What the device reported before this card stood is not news to it.
	refusalsSeen_ = face_.refusals;
	escapesSeen_ = face_.escapes;
}

PluginCard::~PluginCard() {
	// A CARD THAT GOES TAKES ITS INTENT WITH IT; one still standing for this device sets the assign again on its next beat.
	if (void* s = surface(); s != nullptr && pl::intentOf(s) != pl::Intent::Idle) {
		pl::setIntent(s, pl::Intent::Idle);
	}
}

DeviceControl& PluginCard::control(size_t k) const {
	if (controls_[k] == nullptr) {
		controls_[k] = std::make_unique<DeviceControl>(host_, device_, pl::kDescriptor, pl::kFirstBank + k, mod_, history_);
	}
	return *controls_[k];
}

device::Modulatable* PluginCard::enableModulatable() {
	if (enable_ == nullptr) {
		enable_ = std::make_unique<DeviceControl>(host_, device_, pl::kDescriptor, pl::kEnableControl, mod_, history_);
	}
	return enable_.get();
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
	if (enable_ != nullptr) {
		enable_->setModulation(mod, history);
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

size_t PluginCard::cellOf(size_t k) const {
	if (k >= pl::kBankSize || ((face_.shown >> k) & 1u) == 0u) {
		return kNoCell;
	}
	return static_cast<size_t>(std::popcount(face_.shown & ((1u << k) - 1u))); // the controls in use, in the bank's order
}

visage::Frame* PluginCard::addButtonForTest() const { return add_->isVisible() ? add_.get() : nullptr; }

void PluginCard::resized() { layOut(); }
void PluginCard::foldedChanged() { layOut(); }

void PluginCard::layOut() {
	const bool open = !folded();
	for (size_t k = 0; k < pl::kBankSize; ++k) {
		const size_t cell = cellOf(k);
		const visage::Bounds c = cellBounds(cell == kNoCell ? k : cell);
		// `setBounds` UNCONDITIONALLY, so a scale change reaches every knob (CLAUDE.md's DPI rule).
		knobs_[k]->setBounds(c.x(), c.y(), c.width(), Knob::columnHeight(kKnobDiameter));
		knobs_[k]->setVisible(open && cell != kNoCell);
	}
	// THE "+" ENDS THE STATUS ROW, above the cells, so it is there however many of them there are. A plugin with no editor can be touched nowhere and has none.
	add_->setBounds(bodyLeft() + bodyWidth() - kPad - kAddWidth, kSlotHeadHeight + 4.0f + 2.0f, kAddWidth, kHeaderHeight - 4.0f);
	add_->setVisible(open && editor_.available);
}

size_t PluginCard::rowsNeeded() const {
	// THE CONTROLS IN USE, in rows of `kColumns`: one row to start, at most `kMaxRows`.
	const auto cells = static_cast<size_t>(std::popcount(face_.shown));
	return std::clamp((cells + kColumns - 1) / kColumns, size_t { 1 }, kMaxRows);
}

size_t PluginCard::knobsShown() const {
	size_t n = 0;
	for (const auto& knob : knobs_) {
		n += knob->isVisible() ? 1 : 0;
	}
	return n;
}

bool PluginCard::openButtonShown() const { return offersExpand(); }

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

visage::PopupMenu PluginCard::addMenu() {
	visage::PopupMenu menu;
	menu.addOption(kAddToCard, "Add to card");
	// EXPOSE ONLY WHERE THERE IS A HOST TO EXPOSE TO — asked of the device's enable, which always takes a slot (a bank control with no parameter takes none).
	if (enableModulatable()->hostSlot().state != device::HostSlotStatus::State::Unavailable) {
		menu.addOption(kAddExposed, "Expose to host");
	}
	menu.onSelection() = [this, alive = std::weak_ptr<void>(alive_)](int id) {
		if (!alive.expired() && (id == kAddToCard || id == kAddExposed)) {
			want(id == kAddToCard ? pl::Intent::Add : pl::Intent::Pin);
		}
	};
	return menu;
}

void PluginCard::pressAdd() {
	void* s = surface();
	if (s == nullptr) {
		return;
	}
	// A SECOND PRESS TAKES BACK WHAT THE FIRST ASKED FOR.
	if (const pl::Intent now = pl::intentOf(s); now == pl::Intent::Add || now == pl::Intent::Pin) {
		pl::setIntent(s, pl::Intent::Idle);
		(void)updateContent();
		return;
	}
	(void)showMenuAt(addMenu(), *add_, { 0.0f, 0.0f, add_->width(), add_->height() });
}

void PluginCard::want(pl::Intent intent) {
	void* s = surface();
	if (s == nullptr) {
		return;
	}
	if (!pl::editorInfo(s).open) {
		(void)pl::openEditor(s, nativeWindowAbove(*this), static_cast<double>(dpiScale()));
	}
	pl::setIntent(s, intent);
	if (notifier_ != nullptr) {
		notifier_->say("Touch a parameter in the plugin's window");
	}
	(void)updateContent();
}

void PluginCard::syncIntent() {
	void* s = surface();
	if (s == nullptr) {
		return;
	}
	if (const pl::FaceInfo now = pl::faceInfo(s); now.escapes != escapesSeen_) {
		escapesSeen_ = now.escapes;
		if (mod_ != nullptr && mod_->armed()) {
			(void)mod_->disarmTree();
		}
	}
	// THE ASSIGN IS THE EDITOR'S, AND THE DEVICE IS TOLD: while a source is armed a touch takes a control. Asked of the state each beat, not of its changes.
	const bool assigning = mod_ != nullptr && mod_->armed();
	if (assigning && pl::intentOf(s) == pl::Intent::Idle) {
		pl::setIntent(s, pl::Intent::Assign);
	}
	else if (!assigning && pl::intentOf(s) == pl::Intent::Assign) {
		pl::setIntent(s, pl::Intent::Idle);
	}
	const pl::FaceInfo face = pl::faceInfo(s);
	if (face.refusals != refusalsSeen_) {
		refusalsSeen_ = face.refusals;
		if (notifier_ != nullptr) {
			notifier_->say(pl::kBankFullMessage);
		}
	}
	if (face.pendingExpose >= 0) {
		DeviceControl& made = control(static_cast<size_t>(face.pendingExpose));
		std::string displaced;
		const bool pinned = made.exposeToHost(&displaced) || made.hostSlot().state == device::HostSlotStatus::State::Pinned;
		if (notifier_ != nullptr && !pinned) {
			notifier_->say("No free host slot");
		}
		else if (notifier_ != nullptr && !displaced.empty()) {
			notifier_->say("Host slot " + std::to_string(made.hostSlot().slot + 1) + " taken from " + displaced);
		}
		pl::exposeDone(s);
	}
}



bool PluginCard::updateContent() {
	syncIntent();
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
	changed = changed || rows != drawnRows_ || face_.name != drawnName_ || face_.status != drawnStatus_ || face_.shown != drawnShown_ || face_.intent != drawnIntent_
	          || face_.selected != drawnSelected_ || noticeShown() != drawnNotice_ || editor_.open != drawnEditorOpen_ || editor_.available != drawnEditorAvailable_;
	// A KNOB IS NAMED FOR THE PARAMETER IT HOLDS NOW, which a control given to another parameter changes with the same controls on the face.
	for (size_t k = 0; k < face_.boundNames.size() && k < labels_.size(); ++k) {
		if (!face_.boundNames[k].empty() && face_.boundNames[k] != labels_[k]) {
			labels_[k] = face_.boundNames[k];
			knobs_[k]->setLabel(labels_[k].c_str());
			changed = true;
		}
	}
	if (changed) {
		drawnValid_ = true;
		drawnName_ = face_.name;
		drawnStatus_ = face_.status;
		drawnShown_ = face_.shown;
		const bool taller = rows != drawnRows_ || noticeShown().empty() != drawnNotice_.empty();
		drawnNotice_ = noticeShown();
		drawnRows_ = rows;
		drawnIntent_ = face_.intent;
		drawnSelected_ = face_.selected;
		drawnEditorOpen_ = editor_.open;
		drawnEditorAvailable_ = editor_.available;
		layOut();
		// A CARD THAT GROWS AS PARAMETERS COME INTO USE asks the lane that holds it to measure again.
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
	const float buttonRoom = editor_.available ? kAddWidth + 4.0f : 0.0f;
	// THE HEAD ALREADY NAMES THE PLUGIN: this row is its status (what is wrong, or what a touch is wanted for), with the "+" at its end. The full bank's message is too
	// long for it and goes in the room below.
	const bool wanted = face_.intent != pl::Intent::Idle;
	if (face_.status != pl::kBankFullMessage) {
		canvas.setColor(wanted ? kModulation : kMuted);
		canvas.text(face_.status, font(kKnobLabelSize), visage::Font::kLeft, left, titleY, std::max(0.0f, width - buttonRoom), kHeaderHeight);
	}
	if (!noticeShown().empty()) {
		float y = titleY + kHeaderHeight;
		size_t lines = 0;
		for (const std::string& line : wrappedLines(noticeShown(), font(kKnobLabelSize), width)) {
			if (lines++ == kNoticeLines) {
				break;
			}
			canvas.setColor(kInk);
			canvas.text(line, font(kKnobLabelSize), visage::Font::kLeft, left, y, width, kNoticeLine);
			y += kNoticeLine;
		}
	}
	// THE CONTROL THE LAST TOUCH LANDED ON, on the armed ground (the mapping colour at `kArmGlowAlpha`).
	if (face_.selected >= 0) {
		if (const size_t cell = cellOf(static_cast<size_t>(face_.selected)); cell != kNoCell) {
			const visage::Bounds c = cellBounds(cell);
			canvas.setColor(withAlpha(kModulation, kArmGlowAlpha));
			canvas.roundedRectangle(c.x(), c.y(), c.width(), c.height(), 4.0f);
		}
	}
	if (face_.shown == 0u && editor_.available) {
		const visage::Bounds first = cellBounds(0);
		canvas.setColor(kMuted);
		canvas.text("+ adds a parameter", font(kKnobLabelSize), visage::Font::kCenter, left, first.y() + 6.0f, width, kNoticeLine);
		canvas.text("or arm a modulator and touch one", font(kKnobLabelSize), visage::Font::kCenter, left, first.y() + 6.0f + kNoticeLine, width, kNoticeLine);
	}
}



} // namespace feathers::ui
