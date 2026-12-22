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

#include "backplane/device_host.h"
#include "fx/murmuration/murmuration_types.h"
#include "plugin/ui/controls.h"
#include "plugin/ui/device_control.h"
#include "plugin/ui/fx_card.h"
#include "plugin/ui/knob.h"
#include "plugin/ui/switch_chip.h"
#include "plugin/ui/widget_registry.h"

#include <array>
#include <memory>
#include <vector>

// MURMURATION'S CARD — the flock as a picture, and every control round it.
//
//   [ Grains | Taps ]                            [Roost]     how the birds play, and the freeze
//   ┌──────────────────────────────────────────┐
//   │  · ·  ·   the flock, live:                │   `FlockView`: each bird a dot — across is pan, up is pitch,
//   │    ·  ·· ·  across = pan, up = pitch,     │   nearer the centre in depth is larger and brighter — with a short
//   │   ·    ·    far in depth = small and dim  │   fading trail, and a flash when the predator hears a hit
//   └──────────────────────────────────────────┘
//   (◯) FLOCK (◯) GRAIN (◯) ENVELOPE (◯) COHESION (◯) FEAR (◯) REGROUP
//   (◯) ALTITUDE (◯) WINGSPAN (◯) DEPTH (◯) LINGER (◯) MIX (◯) SEED
//
// Grain Size, Envelope and Altitude mean nothing in Taps (`gateControl`), so they are hidden there and the knobs close
// up — hidden, not greyed (the honesty rule).
//
// WHAT REACHES WHAT, because the reachability guard takes this card's word: Mode — a segmented control; Roost — a
// chip; every other control a knob; Enabled — the square in the head, drawn by `FxCard` and answered here. The picture
// reaches nothing: it reads. There is no expanded view (`hasExpanded = false`), so the card is the whole device.

namespace feathers::ui {

/// THE FLOCK, AS THE ENGINE PUBLISHES IT (`fx::murmuration::Reading`). A frame that draws and offers nothing.
class FlockView final : public visage::Frame {
public:
	FlockView(const backplane::DeviceHost& host, DeviceInstanceId device) : host_(host), device_(device) {}

	/// READ THE LATEST READINGS. Answers whether anything drawn moved (`updateContent`'s contract).
	bool refresh();
	void draw(visage::Canvas& canvas) override;

	/// HOW MANY REFRESHES A TRAIL REMEMBERS, and how fast a hit's flash fades per refresh.
	static constexpr size_t kTrail = 6;
	static constexpr float kFlashDecay = 0.8f;

	/// WHAT THE PICTURE DRAWS — the test seam: the birds in the plot's own unit square (x right, y up, depth 0..1 with
	/// 0 the centre), each with its trail, and the flash's strength.
	struct Dot {
		float x = 0.5f;
		float y = 0.5f;
		float depth = 0.0f;
	};
	struct Model {
		int birds = 0;
		std::array<std::array<Dot, kTrail>, fx::murmuration::kMaxBirds> trails {}; ///< [bird][age], age 0 the newest
		size_t filled = 0; ///< how many of each trail's ages hold a real position
		float flash = 0.0f;
	};
	[[nodiscard]] const Model& modelForTest() const noexcept { return model_; }

	/// THE PLOT'S RECTANGLE INSIDE THIS FRAME, and a reading's place in it — asked by the drawing and by a case alike.
	[[nodiscard]] visage::Bounds plotBounds() const;
	[[nodiscard]] static Dot dotOf(float across, float height, float depth) noexcept;

private:
	const backplane::DeviceHost& host_;
	DeviceInstanceId device_ = kNoInstance;
	Model model_ {};
	int lastHitSeq_ = -1;
};

class MurmurationCard final : public FxCard {
public:
	MurmurationCard(backplane::DeviceHost& host, WidgetRegistry& registry, DeviceInstanceId id, Notifier* notifier = nullptr);
	MurmurationCard(backplane::DeviceHost&, WidgetRegistry&, size_t, Notifier* = nullptr) = delete;

	void drawContent(visage::Canvas& canvas) override;
	void drawHeadExtras(visage::Canvas& canvas) override;
	bool headEnabled() const override;
	void resized() override;
	float laneHeightAt(float) const override;
	float laneExtent(float cross) const override;
	void setModulation(ModState* mod, EditHistory* history) override;
	void foldedChanged() override;
	bool updateContent() override;

	const device::Descriptor* descriptor() const override { return &fx::murmuration::kDescriptor; }
	const backplane::DeviceHost* deviceHost() const override { return &host_; }
	DeviceInstanceId device() const override { return device_; }

	static constexpr float kPad = 10.0f;
	static constexpr float kRowGap = 8.0f;
	static constexpr float kKnobDiameter = Knob::kEngineRailDiameter;
	static constexpr float kCellHeight = Knob::columnHeight(kKnobDiameter);
	static constexpr float kSwitchHeight = 18.0f;
	static constexpr float kChipWidth = 58.0f;
	static constexpr float kModeWidth = 130.0f;
	static constexpr float kPictureHeight = 112.0f;
	static constexpr size_t kKnobsPerRow = 6;

	[[nodiscard]] static float openHeight();
	[[nodiscard]] static constexpr float foldedHeight() { return kSlotHeadHeight; }

	//-- test seams ---------------------------------------------------------------------------------//
	[[nodiscard]] visage::Frame* widgetForTest(fx::murmuration::Param p) const;
	[[nodiscard]] FlockView* viewForTest() const { return view_.get(); }

private:
	device::Modulatable* enableModulatable() override;
	[[nodiscard]] DeviceControl& control(fx::murmuration::Param p) const;
	[[nodiscard]] bool isLive(fx::murmuration::Param p) const;
	void layOut();

	backplane::DeviceHost& host_;
	DeviceInstanceId device_ = kNoInstance;
	Notifier* notifier_ = nullptr;
	int laidOutMode_ = -1;

	mutable std::vector<std::unique_ptr<DeviceControl>> controls_;
	std::unique_ptr<SegmentedControl> mode_;
	std::unique_ptr<SwitchChip> roost_;
	std::unique_ptr<FlockView> view_;
	std::vector<std::unique_ptr<Knob>> knobs_;
	ModState* mod_ = nullptr;
	EditHistory* history_ = nullptr;
};

} // namespace feathers::ui
