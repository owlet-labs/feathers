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

#include "plugin/ui/featherverb_expanded.h"
#include "plugin/ui/menu_anchor.h"

#include "fx/conv/ir_ref.h"
#include "fx/featherverb/featherverb.h"
#include "fx/featherverb/featherverb_tips.h"
#include "plugin/ui/knob.h"
#include "device/utf8_path.h"
#include "plugin/ui/section_heading.h"
#include "plugin/ui/switch_chip.h"
#include "plugin/ui/theme.h"
#include "plugin/ui/value_box.h"
#include "plugin/ui/wet_highpass_control.h"
#include "plugin/ui/zone_coord_cell.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

#include "fx/conv/ir_browse.h"

namespace feathers::ui {

namespace fv = fx::featherverb;

namespace {

/// **STRETCH, A KNOB OVER THE DEVICE'S SHAPE RATHER THAN A PARAMETER.** It rebuilds the IR's spectra, so it
/// cannot be modulated and is not automatable; it is saved in the body. The knob reads log2 of the factor
/// (x0.25 .. x4, 1 in the middle), shows the drag live, and hands the device the new shape once, when the
/// hand lets go — a rebuild per pixel of drag would be tens of milliseconds each.
class StretchControl final : public OwnedControl {
public:
	using Surface = std::function<fv::Featherverb*()>;
	/// `edited` is told after a shape the device took (backlog JV: the host cannot see a body move).
	StretchControl(Surface surface, std::function<void()> edited)
	    : surface_(std::move(surface)), edited_(std::move(edited)) {}

	const device::ParamDesc& desc() const override { return kDesc; }
	double value() const override {
		if (dragging_) {
			return pending_;
		}
		const fv::Featherverb* verb = surface_();
		return verb != nullptr ? std::log2(static_cast<double>(verb->irShape().stretch)) : 0.0;
	}
	void setValue(double value) override {
		pending_ = std::clamp(value, kDesc.min, kDesc.max);
		if (!dragging_) {
			apply();
		}
	}
	device::ModDisplay display() const override { return {}; }
	void setAmount(float) override {}
	void beginGesture() override {
		pending_ = value();
		dragging_ = true;
	}
	void endGesture() override {
		dragging_ = false;
		apply();
	}
	std::string text() const override {
		char buf[16];
		std::snprintf(buf, sizeof buf, "x%.2f", std::exp2(value()));
		return buf;
	}

private:
	void apply() {
		fv::Featherverb* verb = surface_();
		if (verb == nullptr) {
			return;
		}
		const fx::conv::IrShape was = verb->irShape();
		fx::conv::IrShape shape = was;
		shape.stretch = std::clamp(static_cast<float>(std::exp2(pending_)), fx::conv::kIrStretchMin, fx::conv::kIrStretchMax);
		if (verb->setIrShape(shape) && !(shape == was)) {
			edited_();
		}
	}

	static constexpr device::ParamDesc kDesc {
	    .name = "Stretch",
	    .min = -2.0,
	    .max = 2.0,
	    .def = 0.0,
	    .stepped = false,
	    .unit = fx::ParamUnit::Number,
	    .names = {},
	    .modulatable = false,
	    .offsetsMayLeaveRange = false,
	    .tooltip = "The impulse made longer and lower together, or shorter and higher — as a tape played slower "
	               "or faster. Rebuilds the impulse, so it follows the hand when it lets go",
	    .shortName = "Stretch"};

	Surface surface_;
	std::function<void()> edited_;
	double pending_ = 0.0;
	bool dragging_ = false;
};

/// **LITE, A SWITCH OVER THE DEVICE'S SHAPE.** The chosen form is "Cheaper tail": the IR past `conv::kLiteSplit` runs
/// at half rate — measured 17% less work on a 6 s IR at 96 kHz, and duller above a quarter of the rate in the
/// late tail. It rebuilds the kernel, so it is saved in the body and applied when clicked.
class LiteControl final : public OwnedControl {
public:
	using Surface = std::function<fv::Featherverb*()>;
	/// `edited` as `StretchControl`'s.
	LiteControl(Surface surface, std::function<void()> edited)
	    : surface_(std::move(surface)), edited_(std::move(edited)) {}

	const device::ParamDesc& desc() const override { return kDesc; }
	double value() const override {
		const fv::Featherverb* verb = surface_();
		return verb != nullptr && verb->irShape().lite ? 1.0 : 0.0;
	}
	void setValue(double value) override {
		fv::Featherverb* verb = surface_();
		if (verb == nullptr) {
			return;
		}
		const fx::conv::IrShape was = verb->irShape();
		fx::conv::IrShape shape = was;
		shape.lite = value >= 0.5;
		if (verb->setIrShape(shape) && !(shape == was)) {
			edited_();
		}
	}
	device::ModDisplay display() const override { return {}; }
	void setAmount(float) override {}
	void beginGesture() override {}
	void endGesture() override {}
	std::string text() const override { return value() >= 0.5 ? "On" : "Off"; }

private:
	static constexpr const char* kNames[] = { "Off", "On" };
	static constexpr device::ParamDesc kDesc {
	    .name = "Lite",
	    .min = 0.0,
	    .max = 1.0,
	    .def = 0.0,
	    .stepped = true,
	    .unit = fx::ParamUnit::Choice,
	    .names = kNames,
	    .modulatable = false,
	    .offsetsMayLeaveRange = false,
	    .tooltip = "The late tail at half the sample rate: cheaper, and a little duller up top past the first "
	               "third of a second",
	    .shortName = "Lite"};

	Surface surface_;
	std::function<void()> edited_;
};

} // namespace

/// **THE IMPULSE BROWSER'S SOURCE** (backlog JH, over presets-2's shared `ItemStepper`): the generated rooms, then a
/// folder's IRs (`FeatherverbExpanded::choices`). CACHED — the stepper reads count, label and current on every
/// paint — and re-read only when the device's IR changes (`refresh`, from `updateContent`). A load that fails
/// returns false, so the stepper passes over it exactly as it passes over one known not to load.
class FeatherverbExpanded::IrSource final : public ItemSource {
public:
	explicit IrSource(FeatherverbExpanded& panel) : panel_(panel) {}
	void refresh() {
		choices_ = panel_.choices();
		current_ = indexOf(panel_.currentChoice());
	}
	[[nodiscard]] size_t itemCount() const override { return choices_.size(); }
	[[nodiscard]] std::string itemLabel(size_t index) const override {
		return index < choices_.size() ? labelOf(choices_[index]) : std::string();
	}
	[[nodiscard]] int currentItem() const override { return current_; }
	bool selectItem(size_t index) override {
		if (index >= choices_.size() || !panel_.apply(choices_[index])) {
			return false;
		}
		current_ = static_cast<int>(index);
		return true;
	}
	[[nodiscard]] bool itemsWrap() const override { return true; }
	/// THE LIST'S VERBS: a file through the OS's dialog, and the folder it walks (the OS's picker, or the menu).
	[[nodiscard]] std::vector<ItemAction> itemActions() const override {
		return { { kLoadIrAction, "Load IR...", FileDialog::available() }, { kChooseFolderAction, "Choose folder...", true } };
	}
	void itemAct(int id) override {
		if (id == kLoadIrAction) {
			panel_.loadIrFromDialog();
		}
		else if (id == kChooseFolderAction) {
			panel_.chooseFolderFromDialog();
		}
	}
	/// A LOADED IR THE LIST CANNOT SHOW — moved or deleted since it loaded; it still sounds, so it is still named.
	[[nodiscard]] std::string itemPlaceholder() const override {
		const fx::conv::IrChoice here = panel_.currentChoice();
		return here.generated < 0 && here.path.empty() ? std::string("-") : labelOf(here);
	}

private:
	[[nodiscard]] int indexOf(const fx::conv::IrChoice& here) const {
		for (size_t i = 0; i < choices_.size(); ++i) {
			const fx::conv::IrChoice& c = choices_[i];
			const bool same = here.generated >= 0 ? c.generated == here.generated
			                                      : c.generated < 0
			                                            && feathers::pathFromUtf8(c.path).filename()
			                                                   == feathers::pathFromUtf8(here.path).filename();
			if (same) {
				return static_cast<int>(i);
			}
		}
		return -1;
	}

	FeatherverbExpanded& panel_;
	std::vector<fx::conv::IrChoice> choices_;
	int current_ = -1;
};

bool FeatherverbExpanded::canBrowse() const {
	return verb() != nullptr; // the generated rooms are always there to walk
}

std::vector<fx::conv::IrChoice> FeatherverbExpanded::choices() const {
	const fv::Featherverb* v = verb();
	if (v == nullptr) {
		return {};
	}
	return fx::conv::irChoices(fx::conv::kGeneratedRooms, browseFolder());
}

std::string FeatherverbExpanded::browseFolder() const {
	// THE FOLDER: the loaded file's own; on a generated room, the LAST FOLDER BROWSED, so stepping out of the files
	// into the rooms and back does not lose the way; and before any file, the fixed one (made on first use).
	if (const fv::Featherverb* v = verb(); v != nullptr && !v->irPath().empty()) {
		lastFolder_ = feathers::utf8Of(feathers::pathFromUtf8(v->irPath()).parent_path());
	}
	return !lastFolder_.empty() ? lastFolder_ : fx::conv::defaultIrFolder(true);
}

bool FeatherverbExpanded::useFolder(const std::string& folder) {
	fv::Featherverb* v = verb();
	if (v == nullptr) {
		return false;
	}
	// ITS FIRST IMPULSE THAT LOADS, in the order the arrows walk: loading it is what points the browser there.
	for (const std::string& file : fx::conv::irFilesIn(folder)) {
		if (v->loadIr(file)) {
			bodyEdited();
			lastFolder_ = folder;
			view_->clearError();
			source_->refresh();
			stepper_->forgetFailures();
			stepper_->redraw();
			redraw();
			return true;
		}
	}
	view_->setError("nothing in " + feathers::utf8Of(feathers::pathFromUtf8(folder).filename()) + " loads");
	redraw();
	return false;
}

void FeatherverbExpanded::loadIrFromDialog() {
	FileDialogOptions o;
	o.mode = FileDialogOptions::Mode::OpenFile;
	o.title = "Load impulse response";
	o.startDir = browseFolder();
	o.filters = { { "Audio", { "wav", "aif", "aiff", "flac" } } };
	o.parent = nativeWindowOf(this);
	(void)irDialog_.open(o, [this](const FileDialogResult& r) {
		fv::Featherverb* v = verb();
		if (v == nullptr) {
			return;
		}
		if (r.chosen()) {
			if (v->loadIr(feathers::utf8Of(r.path))) {
				bodyEdited();
				view_->clearError();
				source_->refresh();
				stepper_->forgetFailures();
				stepper_->redraw();
			}
			else {
				view_->setError(v->irError());
			}
		}
		else if (r.status == FileDialogResult::Status::Failed) {
			view_->setError(r.error);
		}
		redraw();
	});
}

void FeatherverbExpanded::chooseFolderFromDialog() {
	// NO DIALOG ON THIS DESKTOP (no portal, no zenity or kdialog): the menu that walks the disk, next tick.
	if (!FileDialog::available()) {
		pendingFolderMenu_ = browseFolder();
		return;
	}
	FileDialogOptions o;
	o.mode = FileDialogOptions::Mode::OpenFolder;
	o.title = "Choose impulse folder";
	o.startDir = browseFolder();
	o.parent = nativeWindowOf(this);
	(void)irDialog_.open(o, [this](const FileDialogResult& r) {
		if (r.chosen()) {
			(void)useFolder(feathers::utf8Of(r.path));
		}
		else if (r.status == FileDialogResult::Status::Failed) {
			view_->setError(r.error);
			redraw();
		}
	});
}

void FeatherverbExpanded::showFolderMenu(const std::string& folder) {
#if defined(_WIN32)
	const char* home = std::getenv("USERPROFILE");
#else
	const char* home = std::getenv("HOME");
#endif
	const std::vector<fx::conv::FolderRow> rows =
	    fx::conv::folderRows(folder, fx::conv::defaultIrFolder(true), home != nullptr ? home : "");
	using Kind = fx::conv::FolderRow::Kind;
	visage::PopupMenu menu;
	for (size_t i = 0; i < rows.size(); ++i) {
		const fx::conv::FolderRow& row = rows[i];
		if (row.kind == Kind::Break) {
			menu.addBreak();
		}
		else if (row.kind == Kind::Header) {
			menu.addOption(-1, row.label).enable(false);
		}
		else {
			menu.addOption(static_cast<int>(i), row.label).enable(row.enabled);
		}
	}
	// A STEP INTO A FOLDER opens the menu again there, at the next tick (this one is still closing); "Use" browses it.
	menu.onSelection() = [this, rows](int id) {
		if (id < 0 || static_cast<size_t>(id) >= rows.size()) {
			return;
		}
		const fx::conv::FolderRow& row = rows[static_cast<size_t>(id)];
		if (row.kind == Kind::Enter) {
			pendingFolderMenu_ = row.path;
		}
		else if (row.kind == Kind::Use) {
			(void)useFolder(row.path);
		}
	};
	showMenuAt(std::move(menu), *stepper_, stepper_->nameBounds());
}

fx::conv::IrChoice FeatherverbExpanded::currentChoice() const {
	const fv::Featherverb* v = verb();
	if (v == nullptr) {
		return {};
	}
	return v->irPath().empty() ? fx::conv::IrChoice { v->generatedRoom(), {} } : fx::conv::IrChoice { -1, v->irPath() };
}

bool FeatherverbExpanded::apply(const fx::conv::IrChoice& choice) {
	fv::Featherverb* v = verb();
	if (v == nullptr) {
		return false;
	}
	if (choice.generated >= 0) {
		v->useGeneratedIr(choice.generated);
	}
	else if (!v->loadIr(choice.path)) {
		return false;
	}
	bodyEdited();
	view_->clearError();
	redraw();
	return true;
}

bool FeatherverbExpanded::stepIr(int step) {
	if (verb() == nullptr || step == 0) {
		return false;
	}
	const int before = source_->currentItem();
	stepper_->step(step);
	return source_->currentItem() != before;
}

std::string FeatherverbExpanded::labelOf(const fx::conv::IrChoice& choice) {
	return choice.generated >= 0 ? std::string("Generated · ") + fx::conv::generatedRoomName(choice.generated)
	                             : fx::conv::irDisplayName(choice.path);
}

std::vector<std::string> FeatherverbExpanded::irListForTest() const {
	// THE SHARED ROW'S OWN LIST (`ItemStepper::listRows`), the current one marked "X" — the house mark.
	std::vector<std::string> rows;
	for (const ItemStepper::Row& row : stepper_->listRows()) {
		rows.push_back((row.current ? "X  " : "   ") + row.label);
	}
	return rows;
}

bool FeatherverbExpanded::showIrList() {
	if (verb() == nullptr) {
		return false;
	}
	stepper_->showList();
	return true;
}

ItemStepper& FeatherverbExpanded::stepperForTest() const { return *stepper_; }
float FeatherverbExpanded::prevArrowXForTest() { return 0.5f * kArrowW; }
float FeatherverbExpanded::nextArrowXForTest() { return 1.5f * kArrowW + kNameW; }



FeatherverbExpanded::FeatherverbExpanded(backplane::DeviceHost& host, WidgetRegistry& registry, DeviceInstanceId id,
                                         const device::Descriptor& desc, Notifier* notifier)
    : GenericExpanded(host, registry, id, desc, notifier) {
	// THE PRESETS, as SKLITTER's panel builds them. The bank is read now so the first draw lists it; selecting nothing
	// on open means opening the panel changes no sound. A load keeps only the bypass.
	presets_ = std::make_unique<PresetBrowser>(std::vector<std::string> { "Init" },
	                                           std::vector<PresetData> { PresetData { initDevicePreset(desc) } },
	                                           devicePresetBank(desc), PresetBrowser::kPanelStyle);
	presets_->setBounds(0.0f, 0.0f, presets_->barWidth(), PresetBrowser::kPanelStyle.height);
	presets_->loadBankFromDisk();
	presetProvider_ = std::make_unique<DevicePresetProvider>(host, desc, id, std::span<const uint8_t> {}, notifier);
	presets_->setProvider(presetProvider_.get());
	presets_->setNotifier(notifier);
	presets_->onSelected([this](int) { redrawAll(); });
	// THE PANEL OPENS ON THE PRESET THIS DEVICE CAME FROM, and names every later one into the patch (backlog QC).
	bindPresetIdentity(
	    *presets_, [&host, id] { return host.devicePreset(id); },
	    [&host, id](const PresetIdentity& identity) { host.setDevicePreset(id, identity); });
	source_ = std::make_unique<IrSource>(*this);
	stepper_ = std::make_unique<ItemStepper>(*source_, ItemStepper::Style { 18.0f, kNameW, kArrowW });
	addChild(stepper_.get());
	view_ = std::make_unique<IrView>([this]() { return verb(); }, [this] { bodyEdited(); });
	addChild(view_.get());
	stretch_ = std::make_unique<Knob>(std::make_unique<StretchControl>([this]() { return verb(); }, [this] { bodyEdited(); }), "Stretch", notifier);
	addChild(stretch_.get());
	liteControl_ = std::make_unique<LiteControl>([this]() { return verb(); }, [this] { bodyEdited(); });
	lite_ = std::make_unique<SwitchChip>(*liteControl_, "LITE");
	// NOT A PARAM CONTROL (backlog QK): LITE is the IR body's own state (`LiteControl`), which no source can reach.
	lite_->setShowsModulation(false);
	addChild(lite_.get());
	source_->refresh();

	cloud_ = std::make_unique<FeatherverbCloud>(host, id, controlFor(static_cast<size_t>(fv::Param::Hpf)),
	                                            controlFor(static_cast<size_t>(fv::Param::Lpf)));
	addChild(cloud_.get());
	// THE MASTER STRIP holds the grid's own cells, moved into it; Dub beside Mix, which it changes the meaning of.
	master_ = std::make_unique<MasterStrip>();
	const auto slot = [this](fv::Param p, float w, float h) {
		visage::Frame* cell = cellOf(static_cast<size_t>(p));
		removeChild(cell);
		return MasterStrip::Slot { cell, w, h };
	};
	const float knobH = Knob::columnHeight(kKnobDiameter);
	master_->setSlots({ slot(fv::Param::HpWet, 56.0f, knobH), slot(fv::Param::SubThru, 56.0f, SwitchChip::kHeight),
	                    slot(fv::Param::Width, 52.0f, knobH), slot(fv::Param::Balance, 56.0f, knobH),
	                    slot(fv::Param::Dub, 40.0f, SwitchChip::kHeight), slot(fv::Param::Mix, 52.0f, knobH) });
	addChild(master_.get());
}

FeatherverbExpanded::~FeatherverbExpanded() {
	// THE STRIP'S CELLS belong to the base, which outlives it: taken out before either goes.
	for (const fv::Param p : { fv::Param::HpWet, fv::Param::SubThru, fv::Param::Width, fv::Param::Balance, fv::Param::Dub, fv::Param::Mix }) {
		if (visage::Frame* cell = cellOf(static_cast<size_t>(p)); cell != nullptr && cell->parent() == master_.get()) {
			master_->removeChild(cell);
		}
	}
}

fv::Featherverb* FeatherverbExpanded::verb() const {
	return static_cast<fv::Featherverb*>(ownHost().containerSurfaceOf(deviceId()));
}

bool FeatherverbExpanded::drawnBySubclass(size_t) const { return true; }

visage::Point FeatherverbExpanded::minimumSize() const { return { kWidth, kHeight }; }

visage::Point FeatherverbExpanded::maximumSize() const { return { kNoCap, kHeight + kPad }; }

std::string FeatherverbExpanded::stripText() const {
	const fv::Featherverb* v = verb();
	if (v == nullptr) {
		return {};
	}
	if (!view_->lastError().empty()) {
		return "could not load: " + view_->lastError();
	}
	if (v->irPath().empty()) {
		return labelOf(currentChoice());
	}
	std::string text = fx::conv::irDisplayName(v->irPath());
	if (!v->irError().empty()) {
		text += " — missing (" + v->irError() + ")";
	}
	else if (v->irTruncated()) {
		text += " — cut at " + std::to_string(static_cast<int>(fv::kConvMaxIrSeconds)) + " s";
	}
	return text;
}

void FeatherverbExpanded::resized() {
	GenericExpanded::resized(); // hides every cell (all are this window's to seat)
	const float w = static_cast<float>(width());
	const auto seat = [this](fv::Param p, float x, float y, float wide, float high) {
		visage::Frame* cell = cellOf(static_cast<size_t>(p));
		if (cell == nullptr) {
			return;
		}
		cell->setVisible(relevant(static_cast<size_t>(p)));
		cell->setBounds(x, y, wide, high);
	};
	const auto face = [this](fv::Param p, float diameter) {
		visage::Frame* cell = cellOf(static_cast<size_t>(p));
		if (auto* knob = dynamic_cast<Knob*>(cell); knob != nullptr) {
			knob->setFaceDiameter(diameter);
		}
		else if (auto* zone = dynamic_cast<ZoneCoordCell*>(cell); zone != nullptr) {
			zone->setFaceDiameter(diameter);
		}
	};
	const float knobH = Knob::columnHeight(kKnobDiameter);
	seat(fv::Param::SizeMode, kPad, 4.0f, 150.0f, ValueBox::kHeight);

	cloud_->setBounds(kPad, kCloudY, std::max(0.0f, w - 2.0f * kPad - kMeterWidth - 4.0f), kCloudHeight);

	constexpr float kSpaceCell = 84.0f;
	float x = kPad;
	for (const fv::Param p : { fv::Param::Size, fv::Param::Room, fv::Param::Predelay, fv::Param::Matrix, fv::Param::Character }) {
		face(p, kKnobDiameter);
		seat(p, x, kKnobY, kSpaceCell, kCellHeight);
		x += kSpaceCell;
	}
	x = 456.0f;
	for (const fv::Param p : { fv::Param::Decay, fv::Param::Damping }) {
		face(p, kKnobDiameter);
		seat(p, x, kKnobY, kSpaceCell, kCellHeight);
		x += kSpaceCell;
	}

	// THE CONVOLUTION: its header row, then the impulse with its four knobs.
	const float rowY = kConvY + 6.0f;
	if (auto* mode = dynamic_cast<ValueBox*>(cellOf(static_cast<size_t>(fv::Param::ConvMode))); mode != nullptr) {
		mode->setCompact(true);
	}
	seat(fv::Param::ConvMode, 112.0f, rowY, 110.0f, 18.0f);
	stepper_->setBounds(232.0f, rowY, stepper_->totalWidth(), 18.0f);
	lite_->setBounds(232.0f + stepper_->totalWidth() + 12.0f, rowY + 1.0f, 48.0f, SwitchChip::kHeight);
	view_->setBounds(kPad, kViewY, kViewWidth, kViewHeight);
	const float knobsX = kPad + kViewWidth + 4.0f;
	const float cell = std::max(0.0f, w - kPad - knobsX) / 4.0f;
	const float smallH = Knob::columnHeight(kConvKnobDiameter);
	const fv::Param conv[] = { fv::Param::ConvBlend, fv::Param::ConvPredelay, fv::Param::ConvFeedback };
	for (size_t i = 0; i < std::size(conv); ++i) {
		face(conv[i], kConvKnobDiameter);
		seat(conv[i], knobsX + static_cast<float>(i) * cell, kViewY + 6.0f, cell, smallH);
		// SEATED ALWAYS, greyed where the mode leaves it without effect (`applyEnables`).
		if (visage::Frame* f = cellOf(static_cast<size_t>(conv[i])); f != nullptr) {
			f->setVisible(true);
		}
	}
	stretch_->setFaceDiameter(kConvKnobDiameter);
	stretch_->setBounds(knobsX + 3.0f * cell, kViewY + 6.0f, cell, smallH);

	// THE BOTTOM ROW: Oversample and Input, then the master strip against the right edge.
	const float chipY = kMasterY + 0.5f * (kMasterHeight - SwitchChip::kHeight);
	seat(fv::Param::Oversample, kPad, chipY, 100.0f, SwitchChip::kHeight);
	face(fv::Param::InputGain, kKnobDiameter);
	seat(fv::Param::InputGain, kPad + 176.0f, kMasterY + 0.5f * (kMasterHeight - knobH), 70.0f, knobH);
	for (const fv::Param p : { fv::Param::HpWet, fv::Param::Width, fv::Param::Balance, fv::Param::Mix }) {
		face(p, kKnobDiameter);
	}
	for (const fv::Param p : { fv::Param::HpWet, fv::Param::SubThru, fv::Param::Width, fv::Param::Balance, fv::Param::Dub, fv::Param::Mix }) {
		if (visage::Frame* f = cellOf(static_cast<size_t>(p)); f != nullptr) {
			f->setVisible(true);
		}
	}
	master_->setBounds(258.0f, kMasterY, std::max(0.0f, w - 258.0f), kMasterHeight);
	master_->resized();
	shownMode_ = -1; // what a re-seat undid is put back
	(void)applyEnables();
	(void)applySubThru();
}

std::vector<visage::Bounds> FeatherverbExpanded::headingBoundsForTest() const {
	const float h = kSectionHeadingHeight;
	return { { 176.0f, 4.0f, 240.0f, ValueBox::kHeight }, // the engine's description
		     { kPad, kHeadingY, 424.0f, h },
		     { 456.0f, kHeadingY, 252.0f, h },
		     { kPad, kConvY + 6.0f, 90.0f, 18.0f } };
}

bool FeatherverbExpanded::applySubThru() {
	const auto at = [this](fv::Param p) { return ownHost().fieldAt(deviceId(), static_cast<size_t>(p)); };
	const bool live = wetHighpassFiltering(at(fv::Param::HpWet), fx::kWetHighpassLog2Min, false, 0.0, 0.0)
	                  && at(fv::Param::Dub) < 0.5f && at(fv::Param::Mix) > 0.0f;
	auto* chip = dynamic_cast<SwitchChip*>(cellOf(static_cast<size_t>(fv::Param::SubThru)));
	if (chip == nullptr) {
		return false;
	}
	chip->setEnabled(live);
	const bool moved = live != subThruLive_;
	subThruLive_ = live;
	return moved;
}

bool FeatherverbExpanded::applyEnables() {
	const int mode = static_cast<int>(std::lround(ownHost().fieldAt(deviceId(), static_cast<size_t>(fv::Param::ConvMode))));
	if (mode == shownMode_) {
		return false;
	}
	shownMode_ = mode;
	const bool on = mode != fv::kConvOff;
	if (auto* blend = dynamic_cast<Knob*>(cellOf(static_cast<size_t>(fv::Param::ConvBlend))); blend != nullptr) {
		blend->setEnabled(relevant(static_cast<size_t>(fv::Param::ConvBlend)));
	}
	for (const fv::Param p : { fv::Param::ConvPredelay, fv::Param::ConvFeedback }) {
		if (auto* knob = dynamic_cast<Knob*>(cellOf(static_cast<size_t>(p))); knob != nullptr) {
			knob->setEnabled(on);
		}
	}
	stretch_->setEnabled(on);
	// THE CHIP HAS NO GREYED STATE, so it goes while Conv is Off — where Lite would change nothing.
	lite_->setVisible(on);
	return true;
}

void FeatherverbExpanded::applyTips() {
	const int size = static_cast<int>(std::lround(ownHost().fieldAt(deviceId(), static_cast<size_t>(fv::Param::SizeMode))));
	const int conv = static_cast<int>(std::lround(ownHost().fieldAt(deviceId(), static_cast<size_t>(fv::Param::ConvMode))));
	const int key = size * fv::kConvModes + conv;
	if (key == drawnTips_) {
		return;
	}
	drawnTips_ = key;
	for (const fv::Param p : { fv::Param::Character, fv::Param::Predelay, fv::Param::Matrix, fv::Param::ConvBlend }) {
		const char* text = fv::tipFor(p, size, conv);
		controlFor(static_cast<size_t>(p)).setTooltipOverride(text != nullptr ? text : "");
	}
}

bool FeatherverbExpanded::updateContent() {
	applyTips(); // THE TIP TABLE: a tick finds the mode moved on any road (click, automation, preset, undo).
	// THE FOLDER MENU THE LAST TICK ASKED FOR (`showFolderMenu`): opened here, where no other menu is closing.
	if (!pendingFolderMenu_.empty()) {
		const std::string folder = pendingFolderMenu_;
		pendingFolderMenu_.clear();
		// THE PANEL ASKING, NOT A RE-CLICK: whatever list the stepper still has open is replaced rather
		// than toggled shut (`showMenuAt`'s toggle, backlog GG).
		dismissMenuOf(*stepper_);
		showFolderMenu(folder);
	}
	bool told = GenericExpanded::updateContent();
	// THE BASE'S RE-LAYOUT (a live set that moved) hid what is seated here.
	if (visage::Frame* engine = cellOf(static_cast<size_t>(fv::Param::SizeMode)); engine != nullptr && !engine->isVisible()) {
		resized();
		told = true;
	}
	if (const int engine = static_cast<int>(std::lround(ownHost().fieldAt(deviceId(), static_cast<size_t>(fv::Param::SizeMode))));
	    engine != shownEngine_) {
		shownEngine_ = engine;
		resized(); // Oversample comes and goes with Aurora
		redraw();
		told = true;
	}
	cloud_->refreshWatch();
	if (cloud_->refresh()) {
		told = true;
	}
	if (applySubThru()) {
		told = true;
	}
	if (applyEnables()) {
		redraw();
		told = true;
	}
	if (view_->refresh()) {
		told = true;
	}
	if (const fv::Featherverb* v = verb(); v != nullptr && v->irShape().lite != shownLite_) {
		shownLite_ = v->irShape().lite;
		lite_->redraw();
		told = true;
	}
	// THE BROWSER'S LIST FOLLOWS THE DEVICE: a new file, room or source re-reads it (never the per-paint reads).
	if (const fv::Featherverb* v = verb(); v != nullptr) {
		const std::string key = v->irPath() + "#" + std::to_string(v->generatedRoom()) + "#" + std::to_string(v->sourceSerial());
		if (key != shownIrKey_) {
			shownIrKey_ = key;
			source_->refresh();
			stepper_->forgetFailures();
			stepper_->redraw();
			told = true;
		}
	}
	const std::string text = stripText();
	if (text != shownStrip_) {
		shownStrip_ = text;
		view_->redraw(); // the status reads on the waveform now
		told = true;
	}
	// THE METER BESIDE INPUT (backlog LA): a frame only when a bar moved (`FeatherverbCard::updateContent`).
	if (const featherverb_meter::Fractions now = featherverb_meter::read(ownHost(), deviceId()); !(now == shownMeter_)) {
		shownMeter_ = now;
		redraw();
		told = true;
	}
	return told;
}

void FeatherverbExpanded::draw(visage::Canvas& canvas) {
	GenericExpanded::draw(canvas);
}

visage::Bounds FeatherverbExpanded::meterBounds() const {
	return { static_cast<float>(width()) - kPad - kMeterWidth, kCloudY + 2.0f, kMeterWidth, kCloudHeight - 4.0f };
}

void FeatherverbExpanded::drawBodyExtras(visage::Canvas& canvas) {
	const float w = static_cast<float>(width());
	const int engine = std::clamp(
	    static_cast<int>(std::lround(ownHost().fieldAt(deviceId(), static_cast<size_t>(fv::Param::SizeMode)))), 0, fv::kModes - 1);
	canvas.setColor(kInk);
	canvas.text(fv::kEngineDescriptions[engine], font(kControlSize), visage::Font::kLeft, 176.0f, 4.0f, w - 176.0f - kPad,
	            ValueBox::kHeight);
	drawSectionHeading(canvas, "SPACE", kPad, kHeadingY, 424.0f);
	drawSectionHeading(canvas, "TONE", 456.0f, kHeadingY, 252.0f);
	canvas.setColor(withAlpha(kLine, 0.8f));
	canvas.segment(0.0f, kConvY, w, kConvY, 1.0f, false);
	canvas.segment(0.0f, kMasterY, w, kMasterY, 1.0f, false);
	canvas.setColor(kAccent);
	canvas.text("CONVOLUTION", font(kKnobLabelSize), visage::Font::kLeft, kPad, kConvY + 6.0f, 96.0f, 18.0f);
	featherverb_meter::draw(canvas, meterBounds(), featherverb_meter::read(ownHost(), deviceId()));
}

} // namespace feathers::ui
