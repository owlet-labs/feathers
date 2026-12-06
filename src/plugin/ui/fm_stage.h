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

#include "backplane/device_host.h"
#include "dsp/basic_shapes.h"
#include "plugin/bridge_device_host.h"
#include "plugin/gui_bridge.h"
#include "plugin/ui/chain_column.h"
#include "plugin/ui/controls.h"
#include "plugin/ui/device_control.h"
#include "plugin/ui/knob.h"
#include "plugin/ui/mod_state.h"
#include "plugin/ui/switch_chip.h"
#include "plugin/ui/value_box.h"
#include "plugin/ui/widget_registry.h"

#include <array>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include <visage/ui.h>

namespace feathers::rack {
class RackBridge;
}

namespace feathers::ui {

/// THE WAVE OF A BASIC SHAPES SLOT: the mix of its four shape proportions, drawn as one cycle. It reads the four controls of the lane's FM Source (sine, triangle, saw, square) and is repainted by `refresh()`
/// when the mix has moved.
class FmWavePicture : public visage::Frame {
public:
	explicit FmWavePicture(std::array<device::Modulatable*, 4> shapes);
	void draw(visage::Canvas& canvas) override;
	/// REPAINT IF THE MIX MOVED since the last call; whether it did.
	bool refresh();
	/// **THE PICTURE IS THE CONTROL**: four handles stand on the plot, one in each quarter of its width (Sine, Triangle, Saw, Square), each as high as its proportion; a press in a quarter takes that quarter's handle
	/// to the pointer's height and a drag moves it, as one gesture on the source's own control (so it undoes, modulates and shows in the device's window as any control does).
	[[nodiscard]] static int handleAt(float x, float width) noexcept;
	[[nodiscard]] static double valueAt(float y, float height) noexcept;
	/// WHERE A HANDLE STANDS, in the picture's own pixels.
	[[nodiscard]] visage::Point handlePosition(int handle) const;
	[[nodiscard]] int heldForTest() const noexcept { return held_; }

	[[nodiscard]] std::vector<float> samplesForTest(int count) const;

private:
	[[nodiscard]] ShapesMix mix() const;
	void grab(visage::Point at);
	void drag(visage::Point at);
	void release();
	std::array<device::Modulatable*, 4> shapes_;
	ShapesMix drawn_ {};
	int held_ = -1;
};

class FmTabs : public visage::Frame {
public:
	FmTabs(const char* first, const char* second);
	void draw(visage::Canvas& canvas) override;
	void setSelected(int index);
	[[nodiscard]] int selected() const noexcept { return selected_; }
	[[nodiscard]] int tabAt(visage::Point position) const;
	void onChange(std::function<void(int)> callback) { changed_ = std::move(callback); }

private:
	std::array<const char*, 2> names_;
	int selected_ = 0;
	std::function<void(int)> changed_;
};

/// **THE FM ENGINE'S STAGE, OVER THE FM RACK AT THE HEAD OF THE FX LANE.** Its controls are not host parameters: each slot's are the controls of the FM Source in the rack's lane (`fmsrc_*`), and the routes,
/// master, width and snap are the rack's own (`fmrack_*`), all reached as ordinary keyed device controls through the hosts (the bridge's for the head, the lane's own for a source), so they modulate, undo,
/// and expose to the host as any device control does. The stage is REBUILT from the record when its structure moves (the head's identity, a lane's first source) — `update()` compares a signature each tick —
/// and shows nothing until the head exists (it is made on the plugin's next main-thread beat). A lane with no source shows a caption saying where to add one.
class FmStage : public visage::Frame {
public:
	FmStage(ParamBridge& bridge, WidgetRegistry& registry, Notifier* notifier = nullptr);
	~FmStage() override;

	void draw(visage::Canvas& canvas) override;
	void resized() override;

	void setModulation(ModState* state, EditHistory* history);
	void update();

	/// WHETHER THE HEAD (and so the stage's controls) is there.
	[[nodiscard]] bool seatedForTest() const noexcept { return seated_; }
	/// THE KEY OF EACH CONTROL ON THE STAGE, in build order: "<lane letter>.<source key>" for a lane's source, the rack's own key otherwise.
	[[nodiscard]] const std::vector<std::string>& keysForTest() const noexcept { return keys_; }
	[[nodiscard]] std::vector<std::string> visibleKeysForTest() const;
	[[nodiscard]] std::vector<visage::Bounds> visibleBoundsForTest() const;
	[[nodiscard]] Knob* knobForTest(const std::string& key) const;
	[[nodiscard]] const FmWavePicture* pictureForTest(int slot) const { return pictures_[static_cast<size_t>(slot)].get(); }
	void selectTabForTest(int card, int tab);
	[[nodiscard]] int shownSlotForTest(int card) const noexcept { return card + 2 * tab_[static_cast<size_t>(card)]; }
	[[nodiscard]] bool compactForTest() const noexcept { return compact_; }
	[[nodiscard]] bool routeLiveForTest(int to, int from, int which) const;
	[[nodiscard]] const FmTabs& tabsForTest(int card) const { return *tabs_[static_cast<size_t>(card)]; }
	/// THE STAGE'S TWO VIEWS: 0 the sound (the cards and the routing), 1 the lanes (each shown slot's chain: its source and the devices after it, a column of cards with a (+)).
	[[nodiscard]] int viewForTest() const noexcept { return view_; }
	void selectViewForTest(int view);
	/// LANE `slot`'S COLUMN OF DEVICES, or null while it is not built (the sound view is up, or no modulation state was given).
	[[nodiscard]] ChainColumn* columnForTest(int slot) const noexcept { return columns_[static_cast<size_t>(slot)].get(); }
	[[nodiscard]] const FmTabs& viewTabsForTest() const { return *viewTabs_; }
	/// THE SLOT'S KIND AS THE STAGE READS IT: 0 off (disabled, or no source), 1 basic shapes, 2 noise, 3 sub.
	[[nodiscard]] int kindForTest(int slot) const { return kindOf(slot); }
	/// HOW MANY TIMES THE STAGE WAS REBUILT from the record.
	[[nodiscard]] size_t rebuildsForTest() const noexcept { return rebuilds_; }
	/// A LANE'S FIRST FM SOURCE (the device the lane's cell edits), or none.
	[[nodiscard]] DeviceInstanceId sourceForTest(int slot) const noexcept { return source_[static_cast<size_t>(slot)]; }

	static constexpr float kPad = 14.0f;
	static constexpr float kGap = 12.0f;
	static constexpr float kFace = 38.0f;
	static constexpr float kCompactFace = 26.0f;
	static constexpr float kCompactPad = 8.0f;
	static constexpr float kCornerKeepOut = 26.0f;

private:
	static constexpr size_t kSlotKnobs = 9;
	struct Slot {
		bool present = false;
		std::array<Knob*, kSlotKnobs> knob {};
		SegmentedControl* octave = nullptr;
		ValueBox* kind = nullptr;
		SwitchChip* enabled = nullptr;
		device::Modulatable* kindControl = nullptr;
		device::Modulatable* enabledControl = nullptr;
	};
	struct Cell {
		Knob* knob = nullptr;
		int to = 0;
		int from = 0;
		int which = 0;
		const char* fullLabel = "";
		const char* shortLabel = "";
	};
	struct Caption {
		visage::Bounds under;
		std::string text;
	};

	DeviceControl& bind(backplane::DeviceHost& host, DeviceInstanceId device, const device::Descriptor& desc, size_t index, ModState* own = nullptr);
	Knob* addKnob(DeviceControl& control, const std::string& key, const std::string& label, ModState* own = nullptr);
	SegmentedControl* addSegmented(DeviceControl& control, const std::string& key, std::span<const char* const> names);
	[[nodiscard]] int kindOf(int slot) const;
	[[nodiscard]] uint64_t structure() const;
	void tearDown();
	void build();
	[[nodiscard]] uint32_t signature() const;
	void layoutAll();
	void layoutCard(int card, const visage::Bounds& panel);
	void layoutMatrix(const visage::Bounds& panel);
	void layoutLanes();
	void setView(int view);
	void place(visage::Frame* frame, float x, float y, float w, float h);

	ParamBridge& bridge_;
	WidgetRegistry& registry_;
	Notifier* notifier_;
	BridgeDeviceHost headHost_;
	ModState* mod_ = nullptr;
	EditHistory* history_ = nullptr;
	bool seated_ = false;
	DeviceInstanceId head_ = kNoInstance;
	void* surface_ = nullptr;
	std::array<rack::RackBridge*, 4> laneHost_ {};
	std::array<DeviceInstanceId, 4> source_ {};
	uint64_t builtStructure_ = ~0ull;
	size_t rebuilds_ = 0;
	std::deque<std::string> labels_; ///< a deque: a knob holds a pointer to its label, which a vector would move
	std::vector<std::unique_ptr<DeviceControl>> devControls_;
	std::vector<ModState*> knobOwn_;    ///< the state a knob is routed by when it is not the editor's (a lane's), per knob
	std::vector<ModState*> controlOwn_; ///< the same, per control
	std::vector<std::unique_ptr<Knob>> knobs_;
	std::vector<std::unique_ptr<SegmentedControl>> segments_;
	std::vector<std::unique_ptr<ValueBox>> boxes_;
	std::vector<std::unique_ptr<SwitchChip>> chips_;
	std::array<std::unique_ptr<FmWavePicture>, 4> pictures_;
	std::array<std::array<std::string, 4>, 4> pictureKeys_ {}; ///< the keys of the four shape controls a picture's handles write
	std::array<std::unique_ptr<FmTabs>, 2> tabs_;
	std::unique_ptr<FmTabs> viewTabs_;
	int view_ = 0;
	/// A MODULATION STATE PER LANE (its columns' cards, and the lane's source controls on the sound view, route inside the lane's own host): a lone node, not parented to the editor's.
	std::array<ModState, 4> laneMod_;
	std::array<std::unique_ptr<ChainColumn>, 4> columns_;
	std::vector<std::string> keys_;
	std::vector<visage::Frame*> frames_; ///< one per entry of `keys_`
	std::array<Slot, 4> slot_ {};
	std::vector<Cell> cells_;
	Knob* master_ = nullptr;
	Knob* width_ = nullptr;
	SegmentedControl* snap_ = nullptr;
	std::array<int, 2> tab_ { 0, 0 };
	uint32_t laidSignature_ = ~0u;
	bool compact_ = false;
	std::array<visage::Bounds, 2> cardBounds_ {};
	visage::Bounds matrixBounds_ {};
	std::vector<Caption> captions_;
};

} // namespace feathers::ui
