/*
 * Copyright © 2026 Owlet Records
 *
 * This file is part of Feathers.
 *
 * Feathers is free software: you can redistribute it and/or modify it under the terms of the GNU
 * General Public License as published by the Free Software Foundation, either version 3 of the
 * License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even
 * the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with Feathers. If not, see
 * <https://www.gnu.org/licenses/>.
 */

#pragma once

#include "backplane/device_host.h"
#include "fx/drum/drum_types.h"
#include "plugin/ui/controls.h"
#include "plugin/ui/device_control.h"
#include "plugin/ui/drum_device_likes.h"
#include "plugin/ui/drum_device_pad.h"
#include "plugin/ui/drum_device_ui.h"
#include "plugin/ui/trig_pad.h"
#include "plugin/ui/drum_hit_picture.h"
#include "plugin/ui/drum_pitch_readout.h"
#include "plugin/ui/expanded_overlay.h"
#include "plugin/ui/fader_pill.h"
#include "plugin/ui/knob.h"
#include "plugin/ui/master_strip.h"
#include "plugin/ui/section_heading.h"
#include "plugin/ui/switch_chip.h"
#include "plugin/ui/terrain_cluster.h"
#include "plugin/ui/value_box.h"

#include <array>
#include <memory>
#include <string>
#include <vector>

// THE DRUM DEVICE'S WINDOW, top to bottom: the selectors; the hit picture with a few handles; the strike row; the terrain cluster (the explore pad
// over Travel X and Y, which are unbounded) beside its traits, the Terrain Pitch mode, the settled-pitch readout and the velocity depths; the
// Kind's own group beside Drive; the master strip. A control the Kind does not read is hidden, not greyed. Every control of the device is here,
// bound by index.

namespace feathers::ui {

class DrumDeviceExpanded final : public ExpandedView {
public:
	DrumDeviceExpanded(backplane::DeviceHost& host, WidgetRegistry& registry, DeviceInstanceId id, Notifier* notifier = nullptr);
	DrumDeviceExpanded(backplane::DeviceHost&, WidgetRegistry&, size_t, Notifier* = nullptr) = delete;

	void draw(visage::Canvas& canvas) override;
	void resized() override;
	visage::Point minimumSize() const override { return { kWidth, kMinimumHeight }; }
	visage::Point maximumSize() const override { return { kWidth, kNoCap }; }
	std::string title() const override { return "Drum"; }
	std::string headerTitle() const override;
	bool updateContent() override;
	void modulationBound(ModState* mod, EditHistory* history) override;

	static constexpr float kWidth = 640.0f;
	/// What the editor guarantees a window: its 700 less the panel's title strip and padding. The window is clamped, never scrolled.
	static constexpr float kMinimumHeight = 648.0f;
	static constexpr float kPad = 12.0f;
	static constexpr float kPictureY = 36.0f;
	static constexpr float kPictureHeight = 143.0f;

	/// For the cases.
	[[nodiscard]] DrumDeviceModel& modelForTest() { return model_; }
	[[nodiscard]] HitPicture& pictureForTest() { return picture_; }
	/// The widget bound to control `p`, null where the control has none of its own (the picture's handles apart).
	[[nodiscard]] visage::Frame* widgetForTest(dd::Param p) const { return widgets_[static_cast<size_t>(p)].get(); }
	/// The Trigger's three-way face (Drone offered), shown instead of the plain one on a kind that can hold a hit.
	[[nodiscard]] visage::Frame* triggerDroneForTest() const { return triggerDrone_.get(); }
	[[nodiscard]] DrumDevicePad& padForTest() const { return *pad_; }
	[[nodiscard]] DrumLikeBar& likesForTest() const { return *likes_; }
	[[nodiscard]] PitchReadout& readoutForTest() const { return *readout_; }
	[[nodiscard]] TrigPad* trigPadForTest() const { return trigPad_.get(); }
	/// The window's own headings, as the rectangles their names are drawn in (the cluster's and the strip's apart).
	[[nodiscard]] std::vector<visage::Bounds> headingBoundsForTest() const {
		std::vector<visage::Bounds> out;
		for (const Heading& h : headings_) {
			out.push_back({ h.x, h.y, h.width, kSectionHeadingHeight });
		}
		return out;
	}
	[[nodiscard]] TerrainCluster& clusterForTest() const { return *cluster_; }
	[[nodiscard]] MasterStrip& masterForTest() const { return *master_; }

private:
	struct Heading {
		const char* title;
		float x, y, width;
	};
	void layOut();
	void follow();

	DrumDeviceModel model_;
	HitPicture picture_;
	std::array<std::unique_ptr<visage::Frame>, static_cast<size_t>(dd::Param::kCount)> widgets_ {};
	std::unique_ptr<DrumDevicePad> pad_;
	std::unique_ptr<DrumLikeBar> likes_;
	std::unique_ptr<TerrainCluster> cluster_; ///< after what it holds, so it goes first
	std::unique_ptr<MasterStrip> master_;
	std::vector<Heading> headings_;
	std::unique_ptr<SettledPitchControl> settledControl_;
	std::unique_ptr<PitchReadout> readout_;
	std::unique_ptr<TrigPad> trigPad_;
	DrumPadContext padContext_ {};
	EditHistory* padGroup_ = nullptr;
	feathers::drum::Kind shownKind_ = feathers::drum::Kind::kCount;
	bool shownGate_ = false;
	/// THE TRIGGER'S THREE-WAY FACE (One-shot | Gate | Drone), shown instead of the plain two-way one on a kind that can be held.
	std::unique_ptr<SegmentedControl> triggerDrone_;
	int shownKeys_ = 0;
	bool shownSettled_ = false;
};

} // namespace feathers::ui
