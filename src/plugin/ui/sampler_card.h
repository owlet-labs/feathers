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

#pragma once

#include "backplane/device_host.h"
#include "fx/sampler/sample_file.h"
#include "fx/sampler/sampler_types.h"
#include "plugin/ui/control_face.h"
#include "plugin/ui/device_control.h"
#include "plugin/ui/file_dialog.h"
#include "plugin/ui/generic_card.h"
#include "plugin/ui/generic_expanded.h"
#include "plugin/ui/mod_handle.h"
#include "plugin/ui/tooltip.h"

#include <visage/ui.h>

#include <array>

#include <functional>
#include <utility>
#include <memory>
#include <string>
#include <vector>

// THE SAMPLER'S CARD — the sample as a picture, and the controls on it.
//
//   ┌──────────────────────────────────────┐
//   │ name               reason · note     │  the file: drop one on it, or click the picture to open one
//   │ |▁▃▇█▇▅▃▂▁▂▃▅▇█▇▅▃▂▁|                │  the waveform; outside Start..End dimmed
//   │ S     [ loop ]                    E  │  Start and End markers, the loop's two inside them while Loop is on
//   └──────────────────────────────────────┘
//   the rest as the generic rows: Mode (segmented), Loop, Key Follow and Poly (switches), Root, Coarse, Fine, Speed, Level
//
// **THE MARKERS ARE A GESTURE ROAD, THE ROWS ARE THE FACES**: Start, End and the loop's two points are rows too, so each has a face
// a hand can type into and arm for modulation; dragging a marker writes the same control.

namespace feathers::ui {

class Notifier;

/// **THE FILE'S PEAKS AS COLUMNS** (one a pixel over `span` from `left`, centred on `mid`, `wave` tall at full scale), brighter between x0 and
/// x1 (the part that plays): the Sampler's picture, and the FM Oscillator's Sample row's.
void drawSamplePeaks(visage::Canvas& canvas, const std::vector<float>& peaks, float left, float span, float mid, float wave, float x0, float x1);

/// THE PICTURE: the file's peaks, the four markers, and the file road (a drop, a click to open).
class SampleStrip final : public visage::Frame, public TooltipSource {
public:
	struct Roads {
		std::function<std::vector<float>()> peaks;     ///< the picture's peaks (empty: no sample)
		std::function<std::string()> label;            ///< the file's name and what is wrong with it
		std::function<void(const std::string&)> load;  ///< a dropped file
		std::function<void()> open;                    ///< a click away from every marker
		/// THE LOOP'S MARKERS AS SHARES OF START .. END (the FM Oscillator's Sample kind), not of the file (the Sampler's): drawn and dragged against the live Start .. End.
		bool loopOfRegion = false;
		/// WITH NO FILE, NO START AND END HANDLES (nothing to point at); the plot stays a drop target. Off: the Sampler's strip draws them always.
		bool pointsNeedFile = false;
		/// THE LOOP'S SEAM, while it has one: the crossfade as a share of the loop (0 with none, or when the loop has no seam). Drawn as a window before the loop's end.
		std::function<double()> seam;
		/// THE PLOT'S TOP BAND IS THE WAVE'S (the FM Oscillator's Sample row): the file's name and Load are frames drawn over the wave, not a band above it.
		bool labelOverWave = false;
		/// END STAYS AFTER START UNDER THE HAND (the FM Oscillator's Sample row): a dragged Start stops a `kMinSpan` short of End and a dragged End a `kMinSpan` past Start. An End at or before Start reads as
		/// the file's end (the engine's law, which stays), so a handle taken across the other would jump the region to the end of the file instead of ending it where the handle is.
		bool endAfterStart = false;
		/// THE PLOT PAINTS THE FILE'S NAME AND LOAD itself, behind the markers (so a handle is never under the name): called once a frame after the wave, before the loop band and the markers.
		std::function<void(visage::Canvas&)> paintOverlay;
		/// WHAT THE PLOT SAYS UNDER THE POINTER AWAY FROM EVERY MARKER (the tooltip), when it says anything.
		std::function<std::string()> hint;
	};
	SampleStrip(Roads roads, DeviceControl& start, DeviceControl& end, DeviceControl& loopStart, DeviceControl& loopEnd, DeviceControl& loop);

	void draw(visage::Canvas& canvas) override;
	bool receivesDragDropFiles() override { return true; }
	std::string dragDropFileExtensionRegex() override { return fx::sampler::kAudioDropRegex; }
	void dropFiles(const std::vector<std::string>& paths) override;
	void offeredControls(std::vector<Offered>& out) const override;
	/// OVER A MARKER, ITS CONTROL'S OWN DECLARATION; elsewhere nothing (a picture says nothing at a point).
	const char* tooltipAt(visage::Point local) const override;

	/// WHICH MARKER A PRESS AT `x` CATCHES (0 Start, 1 End, 2 Loop Start, 3 Loop End), or -1: the nearest within reach, the loop's
	/// only while Loop is on.
	[[nodiscard]] int markerAt(float x) const;
	/// THE X A FRACTION OF THE FILE IS DRAWN AT, and back.
	[[nodiscard]] float xOf(double fraction) const;
	[[nodiscard]] double fractionOf(float x) const;
	/// WHERE MARKER `m` STANDS AS A FRACTION OF THE FILE (its control's base value, or for a loop marker of a region-relative strip, that share of the live Start .. End), and the
	/// control value a marker at file fraction `f` writes (the inverse: frame to share).
	[[nodiscard]] double markerFraction(int m) const;
	[[nodiscard]] double valueAt(int m, double f) const;
	/// THE SEAM WINDOW AS DRAWN NOW (file fractions, from .. to; empty when none is drawn), for a case.
	[[nodiscard]] std::pair<double, double> seamSpan() const;
	/// THE PICTURE'S PEAKS NOW (a copy), for a case.
	[[nodiscard]] std::vector<float> peaksForTest() const { return roads_.peaks ? roads_.peaks() : std::vector<float> {}; }
	/// TEST SEAMS: drive a marker as a hand does (press, move, release), and whether the loop's markers show.
	void dragForTest(int marker, float fromX, float toX);
	[[nodiscard]] bool loopShownForTest() const { return loopShown(); }
	[[nodiscard]] const std::string& paintOrderForTest() const noexcept { return paintOrder_; }
	/// **EVERY MARKER IS A MODULATION TARGET** (`ModHandle`): armed, a press on a marker routes the armed source to it (the knob's own road), a right click asks about its sources, a modulated one draws its
	/// amount stroke and live dot. `modPlanForTest` is what marker `m` will paint; `refresh` repaints when any plan moved (the modulation alone is a reason), true when it did.
	[[nodiscard]] ModHandlePlan modPlanForTest(int m) const { return mods_[static_cast<size_t>(m)].plan(); }
	bool refresh();

	static constexpr float kInset = 4.0f;
	static constexpr float kLabelHeight = 12.0f;
	static constexpr float kGrabPixels = 7.0f;
	/// THE LEAST SHARE OF THE FILE BETWEEN START AND END that a hand leaves (`Roads::endAfterStart`).
	static constexpr double kMinSpan = 0.001;

private:
	[[nodiscard]] bool loopShown() const;
	[[nodiscard]] DeviceControl& marker(int m) const;
	void press(float x);
	/// A PRESS AS THE HAND MAKES IT: a secondary press asks about the marker's sources, an armed one routes the armed source, any other is `press(x)`.
	void down(const visage::MouseEvent& e);
	void move(float x);
	void release();
	/// A CONTROL VALUE TO A FRACTION OF THE FILE (the loop's are shares of Start .. End when the strip says so): the markers' own map.
	[[nodiscard]] double fractionOfValue(int m, double value) const;
	[[nodiscard]] bool markerShown(int m) const;

	Roads roads_;
	DeviceControl* start_;
	DeviceControl* end_;
	DeviceControl* loopStart_;
	DeviceControl* loopEnd_;
	DeviceControl* loop_;
	int dragging_ = -1;
	mutable std::string hint_;
	std::array<ModHandle, 4> mods_;
	int routing_ = -1; ///< the marker whose amount is being dragged (an armed press), else -1
	std::array<float, 24> drawnMods_ {};
	std::string paintOrder_; ///< what the last draw painted, in order: w the wave, o the overlay, m the markers (a case reads it)
};

/// **THE LOAD BUTTON** on the card and in its window (the window holds all the card does): a press opens the file dialog. It edits no
/// control of the device, so it offers none (`ControlFace`); the file it loads is the body's.
class SampleLoadButton final : public visage::Frame, public TooltipSource {
public:
	explicit SampleLoadButton(std::function<void()> press);
	void draw(visage::Canvas& canvas) override;
	const char* tooltipAt(visage::Point) const override;
	void offeredControls(std::vector<Offered>&) const override {}
	/// THE PRESS, as a click delivers it (a case presses without a window).
	void pressForTest() const {
		if (press_) {
			press_();
		}
	}
	static constexpr float kWidth = 40.0f;
	static constexpr float kHeight = 14.0f;

private:
	std::function<void()> press_;
};

class SamplerCard final : public GenericCard {
public:
	SamplerCard(backplane::DeviceHost& host, DeviceInstanceId id, Notifier* notifier = nullptr);
	/// **A LANE OR A SLOT IS NOT AN ID** — see `GenericCard`.
	SamplerCard(backplane::DeviceHost&, size_t, Notifier* = nullptr) = delete;
	~SamplerCard() override;

	static constexpr float kStripHeight = 64.0f;
	static constexpr float kStripGap = 8.0f;

	bool updateContent() override;
	void resized() override;

	/// **LOAD THE FILE AT `path`** (what a drop and the dialog's answer do): on success the patch's body moved and the host is told;
	/// either way the notice says what happened. Whether it took.
	bool loadSample(const std::string& path);
	/// THE PICTURE, for a case.
	[[nodiscard]] SampleStrip& stripForTest() const { return *strip_; }
	/// WHAT THE PICTURE'S LABEL SAYS.
	[[nodiscard]] std::string labelForTest() const { return label(); }
	[[nodiscard]] SampleLoadButton& loadButtonForTest() const { return *load_; }
	/// WHAT THE FILE DIALOG'S ANSWER DOES (`chooseFile`'s callback), for a case that cannot open a dialog.
	void dialogAnsweredForTest(const FileDialogResult& r);

protected:
	float bodyTopInset() const override { return kStripHeight + kStripGap; }

private:
	[[nodiscard]] visage::Bounds stripBounds() const;
	[[nodiscard]] std::string label() const;
	[[nodiscard]] void* sampleStorage() const { return ownHost().containerSurfaceOf(deviceId()); }
	void chooseFile();

	Notifier* notifier_ = nullptr;
	FileDialog dialog_; ///< the card's own: gone with it, so an answer never reaches a card that has gone
	std::unique_ptr<SampleStrip> strip_;
	std::unique_ptr<SampleLoadButton> load_;
	std::string drawnLabel_;
	uint64_t drawnSerial_ = 0;
};

/// **THE WINDOW: THE SAME PICTURE, OVER EVERY CONTROL** (`GenericExpanded`'s grid), so the window offers all the card does.
class SamplerExpanded final : public GenericExpanded {
public:
	/// `desc`: the lane's Sampler, or the engine's (`fx::sampler::kEngineDescriptor`, every control but Poly).
	SamplerExpanded(backplane::DeviceHost& host, WidgetRegistry& registry, DeviceInstanceId id, Notifier* notifier = nullptr,
	                const device::Descriptor& desc = fx::sampler::kDescriptor);
	~SamplerExpanded() override;

	static constexpr float kStripHeight = 96.0f;
	static constexpr float kStripGap = 10.0f;

	void resized() override;
	bool updateContent() override;
	[[nodiscard]] SampleStrip& stripForTest() const { return *strip_; }
	[[nodiscard]] SampleLoadButton& loadButtonForTest() const { return *load_; }
	void dialogAnsweredForTest(const FileDialogResult& r);
	/// WHAT THE WINDOW'S PICTURE'S LABEL SAYS.
	[[nodiscard]] std::string labelForTest() const;

protected:
	[[nodiscard]] float bodyTopInset() const override { return kStripHeight + kStripGap; }

private:
	[[nodiscard]] void* sampleStorage() const { return ownHost().containerSurfaceOf(deviceId()); }
	void answered(const FileDialogResult& r);
	Notifier* notifier_ = nullptr;
	FileDialog dialog_;
	std::unique_ptr<SampleStrip> strip_;
	std::unique_ptr<SampleLoadButton> load_;
	uint64_t drawnSerial_ = 0;
	std::string drawnLabel_;
};

/// THE FILE ROAD BOTH SURFACES TAKE: load `path` into the device's running instance, tell the host its body moved, and say what
/// happened. Whether it took.
bool loadSampleInto(backplane::DeviceHost& host, DeviceInstanceId id, Notifier* notifier, const std::string& path);
/// WHAT THE PICTURE'S LABEL SAYS for the device's running instance: the last hand load's failure while there is one (it stays until a good
/// load), else its file, what is wrong with it, and where it lives.
std::string sampleLabel(backplane::DeviceHost& host, DeviceInstanceId id);
/// THE FILE DIALOG'S ANSWER, ON EITHER SURFACE: a file is loaded; a failure of the dialog road leaves the persistent line (the reason
/// names the URI where there was one) and the notice; a cancel does nothing.
void sampleDialogAnswered(backplane::DeviceHost& host, DeviceInstanceId id, Notifier* notifier, const FileDialogResult& r);

} // namespace feathers::ui
