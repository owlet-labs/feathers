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

#include "fx/plugin/declared_device.h"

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

	/// A DECLARED PLUGIN'S ROW is one of the device's own controls, which does everything a control does.
	/// `plainParam`, for a parameter the plugin does not declare, is its id: the plugin has words for its values.
	void pointDeclared(DeviceControl* control, size_t field, std::optional<uint32_t> plainParam) {
		declared_ = control;
		field_ = field;
		plainParam_ = plainParam;
	}

	void point(const pl::ParamRow* row) {
		row_ = row != nullptr ? *row : pl::ParamRow {};
		pointed_ = row != nullptr;
		desc_.name = row_.name.c_str();
		desc_.modulatable = pointed_ && row_.modulatable;
	}
	[[nodiscard]] bool pointed() const { return pointed_ || declared_ != nullptr; }
	[[nodiscard]] uint32_t id() const { return row_.id; }
	[[nodiscard]] bool held() const { return held_; }

	const device::ParamDesc& desc() const override { return declared_ != nullptr ? declared_->desc() : desc_; }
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
	/// A DECLARED PLUGIN'S ROW THAT REACHES NOTHING (the plugin not running, or its declaration unread) is greyed and offers nothing, and what stands on it is
	/// kept.
	const char* unavailable() const override { return card_.deaf() ? "nothing set here reaches the plugin now: see the card's top line" : nullptr; }
	void setValue(double value) override {
		if (row_.unavailable || card_.deaf()) {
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
		if (row_.unavailable || card_.deaf()) {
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
		if (declared_ != nullptr) {
			void* s = card_.surface();
			if (s == nullptr || !plainParam_.has_value()) {
				return declared_->text();
			}
			const device::ParamDesc& d = declared_->desc();
			const double plain = d.min + declared_->value() * (d.max - d.min);
			const std::string words = pl::paramTextOf(s, *plainParam_, d.stepped ? std::round(plain) : plain);
			return words.empty() ? declared_->text() : words;
		}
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
			device::HostSlotStatus status = c->hostSlot();
			status.canExpose = status.canExpose && !card_.deaf(); // a pin that stands is said; no new one is offered onto nothing
			return status;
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
	[[nodiscard]] const char* routeRefusal() const override { return declared_ != nullptr ? declared_->routeRefusal() : nullptr; }
	[[nodiscard]] const char* tooltipOverride() const override { return declared_ != nullptr ? declared_->tooltipOverride() : nullptr; }
	void releaseValue(double value) override {
		if (card_.deaf()) {
			return;
		}
		if (declared_ != nullptr) {
			declared_->releaseValue(value);
			return;
		}
		setValue(value);
	}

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
		if (declared_ != nullptr) {
			return declared_;
		}
		void* s = card_.surface();
		const int k = s != nullptr && pointed_ ? pl::controlOf(s, row_.id) : -1;
		return k >= 0 ? &card_.control(static_cast<size_t>(k)) : nullptr;
	}
	/// The parameter's bank control, taken now if it has none; null (and the face says why) when all are in use.
	DeviceControl* take() {
		if (card_.deaf()) {
			return nullptr;
		}
		if (declared_ != nullptr) {
			return declared_;
		}
		void* s = card_.surface();
		const int k = s != nullptr && pointed_ ? pl::acquireControl(s, row_.id) : -1;
		return k >= 0 ? &card_.control(static_cast<size_t>(k)) : nullptr;
	}
	void touched() {
		if (void* s = card_.surface(); s != nullptr && declared_ != nullptr) {
			pl::noteTouchedField(s, field_);
		}
		else if (s != nullptr && pointed_) {
			pl::noteTouched(s, row_.id);
		}
	}

	PluginCard& card_;
	DeviceControl* declared_ = nullptr;
	size_t field_ = 0;
	std::optional<uint32_t> plainParam_;
	pl::ParamRow row_;
	bool pointed_ = false;
	bool held_ = false;
	DeviceControl* gesture_ = nullptr;
	DeviceControl* amounting_ = nullptr;
	device::ParamDesc desc_ {};
};

PluginCard::PluginCard(backplane::DeviceHost& host, WidgetRegistry&, DeviceInstanceId id, Notifier* notifier)
    : host_(host), device_(id), notifier_(notifier) {
	const device::Descriptor* d = host.descriptorOf(id);
	if (const hosting::DeclaredShape* shape = pl::declared::shapeOfDescriptor(d); shape != nullptr) {
		declared_ = d;
		for (size_t k = 0; k < shape->said.controls.size(); ++k) {
			if ((shape->said.controls[k].flags & hosting::kRetainedControl) == 0u) {
				shownDeclared_.push_back(k); // what only the patch knows is shown nowhere
			}
		}
		declaredControls_.resize(d->params.size());
	}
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
	if (void* s = surface(); s != nullptr && declared_ != nullptr) {
		(void)pl::takeHandSteps(s);
	}
}

PluginCard::~PluginCard() { endGuestDrag(); }

void PluginCard::takeGuestHands() {
	void* s = surface();
	if (s == nullptr || declared_ == nullptr) {
		return;
	}
	// ONE UNDO STEP FOR EACH HAND, as a drag on our own knob records: the value is in the row already.
	for (const pl::HandStep& step : pl::takeHandSteps(s)) {
		if (history_ != nullptr) {
			history_->record(std::make_unique<DeviceValueEdit>(host_, device_, step.field, static_cast<double>(step.before), static_cast<double>(step.after)));
		}
	}
}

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

std::optional<uint32_t> PluginCard::plainParamOf(size_t field) const {
	const hosting::DeclaredShape* shape = pl::declared::shapeOfDescriptor(declared_);
	if (shape == nullptr || field >= shape->said.controls.size() || (shape->said.controls[field].flags & hosting::kPlainControl) == 0u) {
		return std::nullopt;
	}
	return shape->said.controls[field].paramId;
}

DeviceControl& PluginCard::declaredControl(size_t k) const {
	if (declaredControls_[k] == nullptr) {
		declaredControls_[k] = std::make_unique<DeviceControl>(host_, device_, *declared_, k, mod_, history_);
	}
	return *declaredControls_[k];
}

size_t PluginCard::count() const {
	void* s = surface();
	if (inUseOnly_) {
		return s != nullptr ? shownRows_.size() : 0;
	}
	if (declared_ != nullptr) {
		return shownDeclared_.size();
	}
	return s != nullptr ? pl::paramCount(s) : 0;
}

device::Modulatable& PluginCard::bind(size_t slot, size_t item) {
	PluginRowControl& control = row(slot);
	if (declared_ != nullptr) {
		const size_t field = shownDeclared_[rowOfItem(item)];
		control.pointDeclared(&declaredControl(field), field, plainParamOf(field));
		return control;
	}
	void* s = surface();
	control.point(s != nullptr ? pl::paramRow(s, rowOfItem(item)) : nullptr);
	return control;
}

bool PluginCard::held(size_t slot) const { return row(slot).held(); }

std::string PluginCard::name(size_t item) const {
	if (declared_ != nullptr) {
		return declared_->params[shownDeclared_[rowOfItem(item)]].name;
	}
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
	std::vector<uint32_t> ids; // the parameters of the bank's controls in use; of a declared device, its own controls in use
	for (size_t i = 0; s != nullptr && declared_ != nullptr && i < shownDeclared_.size(); ++i) {
		if (pl::useOfField(s, shownDeclared_[i]) != 0u) {
			ids.push_back(static_cast<uint32_t>(shownDeclared_[i]));
		}
	}
	for (size_t k = 0; s != nullptr && declared_ == nullptr && k < pl::kBankSize; ++k) {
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
	for (size_t i = 0; declared_ != nullptr && i < shownDeclared_.size(); ++i) {
		if (std::binary_search(inUseIds_.begin(), inUseIds_.end(), static_cast<uint32_t>(shownDeclared_[i]))) {
			shownRows_.push_back(i);
		}
	}
	for (size_t i = 0, n = s != nullptr && declared_ == nullptr ? pl::paramCount(s) : 0; i < n && shownRows_.size() < inUseIds_.size(); ++i) {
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
	if (folded() || s == nullptr || (declared_ != nullptr ? shownDeclared_.empty() : pl::paramCount(s) == 0)) {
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
		const size_t at = declared_ != nullptr ? static_cast<size_t>(declared_->traits.enableControl) : pl::kEnableControl;
		enable_ = std::make_unique<DeviceControl>(host_, device_, *descriptor(), at, mod_, history_);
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
	for (auto& c : declaredControls_) {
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

size_t PluginCard::outputRowCap() const {
	if (laneAxis() != LaneAxis::Horizontal) {
		return kOutputRows;
	}
	const float card = height() > 0.0f ? static_cast<float>(height()) : kCardUnitHeight;
	const float list = static_cast<float>(kListRows) * KnobList::kPitch - KnobList::kRowGap;
	const float room = std::floor((card - listTop() - list - kRowGap) / kCardOutputStripHeight);
	return static_cast<size_t>(std::clamp(room, 1.0f, static_cast<float>(kOutputRows)));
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
	// DOWN TO THE OUTPUTS STRIP: the chips of the exports the card shows have rows of their own under the list.
	const visage::Bounds body = ownFrame().body;
	list_->setBounds(left, listTop(), width, std::max(0.0f, body.y() + body.height() - listTop() - kRowGap));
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
		face_.deaf = declared_ != nullptr;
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
		PluginWindowHead head { &host_, descriptor(), device_, face_.name, windowMenu(), instanceTintFor(device_, nest()), nest() };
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
	// THE ASSIGN IS THE EDITOR'S, held on the device while a source is armed AND NOT SUSPENDED (Alt held pauses it here and, by this, in the plugin's own
	// editor: its look goes and its presses are the plugin's own again). Taken back before another is taken: the instance may be a new one.
	// A DEVICE WHOSE CONTROLS REACH NOTHING takes no assign: its editor is not marked as waiting for one.
	if (const bool armed = mod_ != nullptr && mod_->assigning() && !now.deaf; !armed || assignOn_ != s) {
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

void PluginCard::takeGuestDrags() {
	void* s = surface();
	if (s != nullptr && (assignOn_ != nullptr || guestDrag_ != nullptr)) { // (the hold itself points at nothing: only its end matters)
		for (const pl::AssignDrag& d : pl::takeAssignDrags(s, this)) {
			if (d.phase == OPTIN_PMD_DRAG_BEGIN) {
				endGuestDrag();
				DeviceControl& c = declared_ != nullptr ? declaredControl(d.field) : control(d.field - pl::kFirstBank);
				if (mod_ == nullptr || !c.display().isDestination) {
					continue;
				}
				// AS A PRESS ON OUR OWN KNOB (`Knob::beginRouteDrag`): one undo step opens, and a control the source does not reach yet is given the seed.
				const float before = c.amountFor(mod_->source());
				guestDrag_ = &c;
				guestAnchor_ = before != 0.0f ? before : Knob::kRouteSeedAmount;
				c.beginAmountGesture();
				c.setAmount(guestAnchor_);
			}
			else if (guestDrag_ != nullptr && d.phase == OPTIN_PMD_DRAG_MOVE) {
				guestDrag_->setAmount(std::clamp(guestAnchor_ + static_cast<float>(d.travel), -device::kMaxAmount, device::kMaxAmount));
			}
			else if (d.phase == OPTIN_PMD_DRAG_END) {
				endGuestDrag();
			}
		}
	}
	if (guestDrag_ != nullptr && (s == nullptr || mod_ == nullptr || !mod_->armed())) {
		endGuestDrag(); // the assign ended under the hand
	}
}

void PluginCard::endGuestDrag() {
	if (guestDrag_ == nullptr || mod_ == nullptr) {
		guestDrag_ = nullptr;
		return;
	}
	// AN AMOUNT DRAGGED BACK TO NOTHING IS GONE, as on our own knob.
	if (const float amount = guestDrag_->amountFor(mod_->source()); amount != 0.0f && std::abs(amount) < device::kAmountUnroutedBelow) {
		guestDrag_->setAmount(0.0f);
	}
	guestDrag_->endAmountGesture();
	guestDrag_ = nullptr;
}

bool PluginCard::syncPinned() {
	PluginRowControl& pin = row(0);
	if (pin.held()) {
		return false;
	}
	void* s = surface();
	std::string name;
	bool pointed = false;
	if (declared_ != nullptr) {
		// THE LAST TOUCHED IS A CONTROL OF THE DEVICE'S OWN (its place in the row), where the running plugin still has it.
		const auto at = std::find_if(shownDeclared_.begin(), shownDeclared_.end(), [this](size_t k) { return static_cast<int64_t>(k) == face_.lastTouched; });
		pointed = at != shownDeclared_.end();
		pin.pointDeclared(pointed ? &declaredControl(*at) : nullptr, pointed ? *at : 0, pointed ? plainParamOf(*at) : std::nullopt);
		name = pointed ? declared_->params[*at].name : "";
	}
	else {
		const pl::ParamRow* found = nullptr;
		for (size_t i = 0; s != nullptr && face_.lastTouched >= 0 && found == nullptr; ++i) {
			const pl::ParamRow* p = pl::paramRow(s, i);
			if (p == nullptr) {
				break;
			}
			found = static_cast<int64_t>(p->id) == face_.lastTouched ? p : nullptr;
		}
		pin.point(found);
		pointed = found != nullptr;
		name = pointed ? found->name : std::string {};
	}
	std::string text = pointed ? pin.text() : std::string {};
	const bool shown = pointed && !folded();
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
	takeGuestDrags();
	takeGuestHands();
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
		// ONE MORE BEAT FOR WHAT THE PLUGIN'S OWN EDITOR READS (the device publishes on its own while the editor is open): a route edited on this card reaches
		// the editor this frame. The generation the editor polls moves only when something it draws changed.
		pl::publishModDisplay(s);
		// THE EXPORTS THE CARD SHOWS ARE THE BOUND ONES THE RUNNING PLUGIN HAS (mod-outputs): an export that is not is offered nowhere.
		host_.setOutputsShown(device_, pl::exportsOnMask(s));
	}
	const uint64_t outputs = s != nullptr ? outputsShown() : 0u;
	if (face_.deaf != drawnDeaf_) {
		drawnDeaf_ = face_.deaf;
		list_->reset(); // every row is greyed, or live again
		pinnedName_.clear();
		pinned_->redraw();
	}
	bool changed = !drawnValid_ || outputs != drawnOutputs_ || face_.name != drawnName_ || face_.status != drawnStatus_ || noticeShown() != drawnNotice_ || editor_.available != drawnEditorAvailable_;
	if (changed) {
		drawnValid_ = true;
		drawnOutputs_ = outputs;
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
