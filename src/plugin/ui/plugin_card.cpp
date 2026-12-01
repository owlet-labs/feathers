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

#include "plugin/ui/hosted_window.h"

#include "plugin/ui/mod_readout.h"
#include "plugin/ui/mod_state.h"
#include "plugin/ui/notify_tray.h"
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

/// ONE ROW'S CONTROL: whichever parameter the row points at. With a bank control standing for it, that control (routes, host slot and all); with none, the plugin's own
/// parameter, set directly — and a bank control is taken the moment something is to stand on it.
class PluginRowControl final : public device::Modulatable, public RoutedControl, public RecordsEdits, public RouteReadoutSubject {
public:
	explicit PluginRowControl(PluginCard& card) : card_(card) {
		desc_.key = "row";
		desc_.name = "";
		desc_.min = 0.0;
		desc_.max = 1.0;
		desc_.unit = device::Unit::Number;
	}

	void point(const pl::ParamRow* row) {
		row_ = row != nullptr ? *row : pl::ParamRow {};
		pointed_ = row != nullptr;
		desc_.name = row_.name.c_str();
		desc_.modulatable = pointed_ && row_.modulatable;
	}
	[[nodiscard]] bool pointed() const { return pointed_; }
	[[nodiscard]] uint32_t id() const { return row_.id; }
	[[nodiscard]] bool held() const { return held_; }

	const device::ParamDesc& desc() const override { return desc_; }
	double value() const override {
		if (const DeviceControl* c = bound()) {
			return c->value();
		}
		void* s = card_.surface();
		if (s == nullptr || !pointed_ || !(row_.max > row_.min)) {
			return 0.0;
		}
		return std::clamp((pl::paramValueOf(s, row_.id) - row_.min) / (row_.max - row_.min), 0.0, 1.0);
	}
	void setValue(double value) override {
		if (row_.unavailable) {
			return; // its route is kept; the plugin takes nothing from us on it now
		}
		touched();
		if (DeviceControl* c = bound()) {
			c->setValue(value);
			return;
		}
		if (void* s = card_.surface(); s != nullptr && pointed_) {
			const double plain = row_.min + std::clamp(value, 0.0, 1.0) * (row_.max - row_.min);
			pl::setParamValue(s, row_.id, row_.stepped ? std::round(plain) : plain);
		}
	}
	device::ModDisplay display() const override {
		if (row_.unavailable) {
			device::ModDisplay quiet; // no glow and no ring where nothing is sent
			quiet.base = value();
			quiet.modulated = quiet.base;
			quiet.modulatedR = quiet.base;
			return quiet;
		}
		if (const DeviceControl* c = bound()) {
			return c->display();
		}
		device::ModDisplay out;
		out.isDestination = desc_.modulatable;
		out.base = value();
		out.modulated = out.base;
		out.modulatedR = out.base;
		if (out.isDestination && card_.mod_ != nullptr && card_.mod_->assigning()) {
			out.armed = true;
			// MAY THE ARMED SOURCE REACH THIS DEVICE — asked of the device's enable, which takes a route at any time; a bank control is taken when the drag begins.
			out.routable = card_.host_.mayRoute(card_.mod_->source(), backplane::Destination::control(card_.device_, pl::kEnableControl));
		}
		return out;
	}
	float amountFor(device::Source source) const override {
		const DeviceControl* c = bound();
		return c != nullptr ? c->amountFor(source) : 0.0f;
	}
	void setAmount(float amount) override {
		if (DeviceControl* c = amounting_ != nullptr ? amounting_ : take()) {
			c->setAmount(amount);
		}
	}
	void beginGesture() override {
		held_ = true;
		touched();
		gesture_ = bound();
		if (gesture_ != nullptr) {
			gesture_->beginGesture();
		}
	}
	void endGesture() override {
		held_ = false;
		if (gesture_ != nullptr) {
			gesture_->endGesture();
			gesture_ = nullptr;
		}
	}
	void beginAmountGesture() override {
		held_ = true;
		touched();
		amounting_ = take();
		if (amounting_ != nullptr) {
			amounting_->beginAmountGesture();
		}
	}
	void endAmountGesture() override {
		held_ = false;
		if (amounting_ != nullptr) {
			amounting_->endAmountGesture();
			amounting_ = nullptr;
		}
	}
	void beginHostGesture() override {
		if (DeviceControl* c = bound()) {
			c->beginHostGesture();
		}
	}
	void endHostGesture() override {
		if (DeviceControl* c = bound()) {
			c->endHostGesture();
		}
	}
	/// THE PLUGIN'S OWN WORDS for where its parameter stands.
	std::string text() const override {
		void* s = card_.surface();
		if (s == nullptr || !pointed_) {
			return {};
		}
		if (row_.unavailable) {
			return "unavailable";
		}
		const DeviceControl* c = bound();
		const double plain = c != nullptr ? row_.min + c->value() * (row_.max - row_.min) : pl::paramValueOf(s, row_.id);
		return pl::paramTextOf(s, row_.id, row_.stepped ? std::round(plain) : plain);
	}
	[[nodiscard]] device::HostSlotStatus hostSlot() const override {
		if (const DeviceControl* c = bound()) {
			return c->hostSlot();
		}
		// UNBOUND: a host with a pool offers the verb (asked of the enable, which always takes a slot).
		device::HostSlotStatus status = card_.host_.hostSlotOf(card_.device_, pl::kEnableControl);
		if (status.state == device::HostSlotStatus::State::Unavailable || !pointed_) {
			return {};
		}
		device::HostSlotStatus unbound;
		unbound.state = device::HostSlotStatus::State::Unslotted;
		unbound.canExpose = true;
		return unbound;
	}
	bool exposeToHost(std::string* displaced) override {
		touched();
		DeviceControl* c = take();
		return c != nullptr && c->exposeToHost(displaced);
	}
	bool unpinFromHost() override {
		DeviceControl* c = bound();
		return c != nullptr && c->unpinFromHost();
	}
	[[nodiscard]] uint64_t hostSlotGeneration() const noexcept override { return card_.host_.hostSlotGeneration(); }

	[[nodiscard]] ModState* routingState() const override { return card_.mod_; }
	[[nodiscard]] EditHistory* recordsInto() const override { return card_.history_; }
	[[nodiscard]] const void* readoutIdentity() const noexcept override { return this; }
	[[nodiscard]] device::Destination readoutDestination() const noexcept override {
		const DeviceControl* c = bound();
		return c != nullptr ? c->readoutDestination() : backplane::Destination::control(card_.device_, pl::kEnableControl);
	}
	[[nodiscard]] std::optional<ModReadout> routeReadout(device::Source source) override {
		DeviceControl* c = bound();
		return c != nullptr ? c->routeReadout(source) : std::nullopt;
	}
	void readoutEnded() override {
		if (DeviceControl* c = bound()) {
			c->readoutEnded();
		}
	}

private:
	[[nodiscard]] DeviceControl* bound() const {
		void* s = card_.surface();
		const int k = s != nullptr && pointed_ ? pl::controlOf(s, row_.id) : -1;
		return k >= 0 ? &card_.control(static_cast<size_t>(k)) : nullptr;
	}
	/// The parameter's bank control, taken now if it has none; null (and the face says why) when all are in use.
	DeviceControl* take() {
		void* s = card_.surface();
		const int k = s != nullptr && pointed_ ? pl::acquireControl(s, row_.id) : -1;
		return k >= 0 ? &card_.control(static_cast<size_t>(k)) : nullptr;
	}
	void touched() {
		if (void* s = card_.surface(); s != nullptr && pointed_) {
			pl::noteTouched(s, row_.id);
		}
	}

	PluginCard& card_;
	pl::ParamRow row_;
	bool pointed_ = false;
	bool held_ = false;
	DeviceControl* gesture_ = nullptr;
	DeviceControl* amounting_ = nullptr;
	device::ParamDesc desc_ {};
};

PluginCard::PluginCard(backplane::DeviceHost& host, WidgetRegistry&, DeviceInstanceId id, Notifier* notifier)
    : host_(host), device_(id), notifier_(notifier) {
	pinned_ = std::make_unique<Knob>(row(0), "", notifier_);
	pinned_->setLabelPlacement(Knob::LabelPlacement::Right);
	pinned_->setFaceDiameter(KnobList::kKnobDiameter);
	pinned_->setVisible(false);
	addChild(pinned_.get());
	list_ = std::make_unique<KnobList>(static_cast<KnobListSource&>(*this), 1, notifier_);
	addChild(list_.get());
	inUseChip_ = std::make_unique<SwitchChip>(inUse_, "In use");
	inUseChip_->setFullName("In use");
	inUseChip_->setVisible(false);
	addChild(inUseChip_.get());
	onDpiChange() += [this] {
		if (void* s = surface()) {
			pl::setEditorScale(s, static_cast<double>(dpiScale()));
		}
	};
	// THE HEAD'S OCCUPANTS.
	onMouseDown() = [this](const visage::MouseEvent& e) {
		noteCardPress(e);
		if (slotMenuAt(e.position)) {
			pressSlotMenu();
			return;
		}
		// THE HEAD'S ENABLE SQUARE: the base owns the toggle (the bypass), the card only routes the press.
		(void)enablePressAt(e.position);
	};
	refreshFace();
	// What the device reported before this card stood is not news to it.
	refusalsSeen_ = face_.refusals;
	escapesSeen_ = face_.escapes;
}

PluginCard::~PluginCard() = default;

DeviceControl& PluginCard::control(size_t k) const {
	if (controls_[k] == nullptr) {
		controls_[k] = std::make_unique<DeviceControl>(host_, device_, pl::kDescriptor, pl::kFirstBank + k, mod_, history_);
	}
	return *controls_[k];
}

PluginRowControl& PluginCard::row(size_t slot) const {
	while (rows_.size() <= slot) {
		rows_.push_back(std::make_unique<PluginRowControl>(const_cast<PluginCard&>(*this)));
	}
	return *rows_[slot];
}

size_t PluginCard::count() const {
	void* s = surface();
	if (s == nullptr) {
		return 0;
	}
	return inUseOnly_ ? shownRows_.size() : pl::paramCount(s);
}

device::Modulatable& PluginCard::bind(size_t slot, size_t item) {
	PluginRowControl& control = row(slot);
	void* s = surface();
	control.point(s != nullptr ? pl::paramRow(s, rowOfItem(item)) : nullptr);
	return control;
}

bool PluginCard::held(size_t slot) const { return row(slot).held(); }

std::string PluginCard::name(size_t item) const {
	void* s = surface();
	const pl::ParamRow* p = s != nullptr ? pl::paramRow(s, rowOfItem(item)) : nullptr;
	return p != nullptr ? p->name : std::string {};
}

const device::ParamDesc& PluginCard::InUseControl::desc() const {
	static constexpr const char* kNames[] = { "Off", "On" };
	static constexpr device::ParamDesc kDesc { .key = "view.in_use", .name = "In use", .min = 0.0, .max = 1.0, .def = 0.0, .stepped = true,
		                                       .unit = device::Unit::Choice, .names = kNames, .modulatable = false,
		                                       .tooltip = "Filter the list: show only the parameters in use here (a route, a host pin or automation). Press again for all",
		                                       .gateControl = 0, .gateMask = 0, .hostSlot = false };
	return kDesc;
}

bool PluginCard::syncInUse() {
	void* s = surface();
	std::vector<uint32_t> ids;
	for (size_t k = 0; s != nullptr && k < pl::kBankSize; ++k) {
		pl::Binding b;
		if (pl::useOfControl(s, k) != 0u && pl::bindingOf(s, k, &b)) {
			ids.push_back(b.id);
		}
	}
	std::sort(ids.begin(), ids.end());
	const uint32_t list = s != nullptr ? pl::listGeneration(s) : 0u;
	if (ids == inUseIds_ && list == inUseList_) {
		return false;
	}
	inUseIds_ = std::move(ids);
	inUseList_ = list;
	// THE ROWS OF THE DEVICE'S LIST THAT CARRY ONE OF THEM, in that list's order: a row does not move because something was put on it.
	shownRows_.clear();
	for (size_t i = 0, n = s != nullptr ? pl::paramCount(s) : 0; i < n && shownRows_.size() < inUseIds_.size(); ++i) {
		if (std::binary_search(inUseIds_.begin(), inUseIds_.end(), pl::paramRow(s, i)->id)) {
			shownRows_.push_back(i);
		}
	}
	return true;
}

void PluginCard::showInUseOnly(bool only) {
	if (only == inUseOnly_) {
		return;
	}
	inUseOnly_ = only;
	inUseIds_.clear();
	shownRows_.clear();
	inUseList_ = 0;
	if (only) {
		(void)syncInUse();
	}
	list_->reset();
	(void)list_->refresh();
	inUseChip_->redraw();
	redraw();
	syncExtent();
}

visage::Bounds PluginCard::headChipBounds() const {
	void* s = surface();
	if (folded() || s == nullptr || pl::paramCount(s) == 0) {
		return {};
	}
	if (headEdge() == CardHeadEdge::Left) {
		// ON A SPINE, above the marks stacked from its foot.
		const visage::Bounds mark = spineMark(5);
		return mark.width() > 0.0f ? visage::Bounds { 1.0f, mark.y(), kCardHeadHeight - 2.0f, kChipHeight } : visage::Bounds {};
	}
	// INBOARD OF THE LEFTMOST MARK THE HEAD HAS.
	const visage::Bounds site = siteBounds();
	const visage::Bounds expand = expandBounds();
	const visage::Bounds enable = enableBounds();
	const visage::Bounds ref = site.width() > 0.0f ? site : expand.width() > 0.0f ? expand : enable.width() > 0.0f ? enable : slotMenuBounds();
	return { ref.x() - 6.0f - kChipWidth, (kCardHeadHeight - kChipHeight) * 0.5f, kChipWidth, kChipHeight };
}

void PluginCard::drawHeadExtras(visage::Canvas& canvas) { drawSlotMenu(canvas, kMuted); }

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
	pinned_->setModulation(mod, history);
	list_->setModulation(mod, history);
	for (auto& c : controls_) {
		if (c != nullptr) {
			c->setModulation(mod, history);
		}
	}
	if (enable_ != nullptr) {
		enable_->setModulation(mod, history);
	}
}

float PluginCard::laneHeightAt(float width) const {
	if (folded()) {
		return foldedHeight();
	}
	// A LANE THAT RUNS ACROSS GIVES EVERY CARD ITS HEIGHT; one that runs down asks the card, which takes what its rows need.
	return laneAxis() == LaneAxis::Horizontal ? kCardUnitHeight : fittedHeight(width);
}

float PluginCard::listTop() const { return pinnedTop() + KnobList::kRowHeight + 2.0f * kRowGap; }

float PluginCard::fittedHeight(float width) const {
	const size_t rows = std::min(count(), kListRows);
	const float list = rows > 0 ? static_cast<float>(rows) * KnobList::kPitch - KnobList::kRowGap : inUseOnly_ ? KnobList::kRowHeight : 0.0f;
	return listTop() + list + kRowGap + outputStripHeightAt(width);
}

void PluginCard::syncExtent() {
	if (folded() || laneAxis() != LaneAxis::Vertical) {
		return;
	}
	if (const float now = fittedHeight(static_cast<float>(this->width())); now != toldHeight_) {
		toldHeight_ = now;
		extentChanged();
		layOut(); // a lane that left the card's rectangle alone still gets its rows put right
	}
}

float PluginCard::laneExtent(float cross) const {
	if (folded()) {
		return kCardHeadHeight;
	}
	return FxCard::laneExtent(cross);
}

std::string PluginCard::headName() const { return face_.name.empty() ? std::string("Plugin") : face_.name; }

float PluginCard::pinnedTop() const {
	float top = bodyTopEdge() + 4.0f;
	if (!noticeShown().empty()) {
		top += static_cast<float>(kNoticeLines) * kNoticeLine + kRowGap;
	}
	else if (!face_.status.empty()) {
		top += kStatusHeight + kRowGap;
	}
	return top;
}

void PluginCard::resized() { layOut(); }
void PluginCard::foldedChanged() { layOut(); }

void PluginCard::layOut() {
	const bool open = !folded();
	const float left = bodyLeft() + kPad;
	const float width = std::max(0.0f, bodyWidth() - 2.0f * kPad);
	const float top = pinnedTop();
	// `setBounds` UNCONDITIONALLY, so a scale change reaches every knob (CLAUDE.md's DPI rule).
	pinned_->setBounds(left, top, std::max(0.0f, width - KnobList::kBarGrab), KnobList::kRowHeight);
	pinned_->setVisible(open && row(0).pointed());
	const float strip = laneAxis() == LaneAxis::Vertical ? outputStripHeight() : 0.0f;
	list_->setBounds(left, listTop(), width, std::max(0.0f, static_cast<float>(height()) - listTop() - kRowGap - strip));
	list_->setVisible(open);
	const visage::Bounds chip = headChipBounds();
	inUseChip_->setLabel(headEdge() == CardHeadEdge::Left ? "Use" : "In use"); // a spine is as wide as the short word
	inUseChip_->setBounds(chip);
	inUseChip_->setVisible(chip.width() > 0.0f);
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
		// IN OUR DETACHED KIND OF WINDOW, its head standing for this device; where the platform has none, in the plain frame.
		PluginWindowHead head { &host_, &pl::kDescriptor, device_, face_.name, windowMenu(), instanceTintFor(device_, nest()), nest() };
		(void)pl::openEditor(s, nativeWindowAbove(*this), static_cast<double>(dpiScale()), pluginWindowMaker(std::move(head)));
	}
	updateContent();
}

const std::shared_ptr<PluginWindowMenu>& PluginCard::windowMenu() {
	if (windowMenu_ == nullptr && onWindowMenu) {
		windowMenu_ = std::make_shared<PluginWindowMenu>([this](const SlotMenuOrigin& origin) {
			if (const auto open = onWindowMenu; open) {
				open(origin);
			}
		});
	}
	return windowMenu_;
}

void PluginCard::syncAssign() {
	void* s = surface();
	if (s == nullptr) {
		return;
	}
	const pl::FaceInfo now = pl::faceInfo(s);
	if (now.escapes != escapesSeen_) {
		escapesSeen_ = now.escapes;
		if (mod_ != nullptr && mod_->armed()) {
			(void)mod_->disarmTree();
		}
		assignHold_.reset();
		assignOn_ = nullptr;
	}
	// THE ASSIGN IS THE EDITOR'S, held on the device while a source is armed. Taken back before another is taken: the instance may be a new one.
	if (const bool armed = mod_ != nullptr && mod_->armed(); !armed || assignOn_ != s) {
		assignHold_.reset();
		assignOn_ = nullptr;
		if (armed) {
			assignHold_ = pl::holdAssign(s);
			assignOn_ = s;
		}
	}
	if (now.refusals != refusalsSeen_) {
		refusalsSeen_ = now.refusals;
		if (notifier_ != nullptr) {
			notifier_->say(pl::kBankFullMessage);
		}
	}
}

bool PluginCard::syncPinned() {
	PluginRowControl& pin = row(0);
	if (pin.held()) {
		return false;
	}
	void* s = surface();
	const pl::ParamRow* found = nullptr;
	for (size_t i = 0; s != nullptr && face_.lastTouched >= 0 && found == nullptr; ++i) {
		const pl::ParamRow* p = pl::paramRow(s, i);
		if (p == nullptr) {
			break;
		}
		found = static_cast<int64_t>(p->id) == face_.lastTouched ? p : nullptr;
	}
	pin.point(found);
	std::string name = found != nullptr ? found->name : std::string {};
	std::string text = found != nullptr ? pin.text() : std::string {};
	const bool shown = found != nullptr && !folded();
	if (name == pinnedName_ && text == pinnedText_ && shown == pinned_->isVisible()) {
		return false;
	}
	pinnedName_ = std::move(name);
	pinnedText_ = std::move(text);
	pinned_->setLabel(pinnedName_.c_str());
	pinned_->setVisible(shown);
	pinned_->redraw();
	return true;
}

bool PluginCard::updateContent() {
	syncAssign();
	refreshFace();
	if (editor_.open) {
		offerPluginWindowMenu(&host_, device_, windowMenu()); // a window opened from a card that has since gone takes this one's menu
	}
	// THE GLOW'S COLOUR IS THE HOST'S OWN MAPPING COLOUR, handed on to the frame whenever it changes (a hue rotation moves it).
	void* s = surface();
	if (s != nullptr) {
		const uint32_t rgb = kModulation & 0xFFFFFFu;
		if (rgb != glowGiven_) {
			glowGiven_ = rgb;
			pl::setEditorGlowColor(s, rgb);
		}
	}
	bool changed = !drawnValid_ || face_.name != drawnName_ || face_.status != drawnStatus_ || noticeShown() != drawnNotice_ || editor_.available != drawnEditorAvailable_;
	if (changed) {
		drawnValid_ = true;
		drawnName_ = face_.name;
		drawnStatus_ = face_.status;
		drawnNotice_ = noticeShown();
		drawnEditorAvailable_ = editor_.available;
		layOut();
		redraw();
	}
	if (const uint32_t generation = s != nullptr ? pl::listGeneration(s) : 0u; generation != listSeen_) {
		listSeen_ = generation;
		list_->reset();
		pinnedName_.clear();
		layOut(); // a list that appeared or went takes the head's switch with it
	}
	if (inUseOnly_ && syncInUse()) {
		list_->reset();
		changed = true;
		redraw();
	}
	syncExtent();
	changed = syncPinned() || changed;
	if (!folded()) {
		changed = list_->refresh() || changed;
	}
	return changed;
}

void PluginCard::drawContent(visage::Canvas& canvas) {
	if (folded()) {
		return;
	}
	const float left = bodyLeft() + kPad;
	const float width = std::max(0.0f, bodyWidth() - 2.0f * kPad);
	const float titleY = bodyTopEdge() + 4.0f;
	// THE LINE ABOVE THE PINNED ROW is there only when something is wrong; what is too long for a line takes the room below it.
	if (!noticeShown().empty()) {
		float y = titleY;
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
	else if (!face_.status.empty()) {
		canvas.setColor(kMuted);
		canvas.text(face_.status, font(kKnobLabelSize), visage::Font::kLeft, left, titleY, width, kStatusHeight);
	}
	if (inUseOnly_ && shownRows_.empty()) {
		canvas.setColor(kMuted);
		canvas.text("nothing routed, pinned or automated", font(kKnobLabelSize), visage::Font::kCenter, left, list_->y(), width, KnobList::kRowHeight);
	}
	// THE PINNED ROW'S GROUND (empty until something is touched), and a rule under it where the scrolling starts.
	const float top = pinnedTop();
	canvas.setColor(withAlpha(kMuted, 0.3f));
	canvas.fill(left, top + KnobList::kRowHeight + kRowGap, width, 1.0f);
	canvas.setColor(withAlpha(kMuted, 0.12f));
	canvas.roundedRectangle(left - 3.0f, top - 3.0f, width + 6.0f, KnobList::kRowHeight + 6.0f, 4.0f);
}

} // namespace feathers::ui
