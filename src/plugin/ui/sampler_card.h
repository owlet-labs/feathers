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
#include "plugin/ui/type_in.h"
#include "plugin/ui/tooltip.h"

#include <visage/ui.h>

#include <array>
#include <cstdint>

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
		/// **THE FADES AS RAMPS** (the FM Oscillator's Sample row): Fade In rises from Start to a dot, Fade Out falls from a dot to End, and the Crossfade is a dot on the loop's seam window; each dot is
		/// dragged along x and is a modulation target like the flags. Null where the device has none. `seconds` is the file's length (0 with none): a fade's width on the plot is its time over it.
		DeviceControl* fadeIn = nullptr;
		DeviceControl* fadeOut = nullptr;
		DeviceControl* crossfade = nullptr;
		std::function<double()> seconds;
		/// **ZOOM** (the FM Oscillator's Sample row): the peaks of a span of the file (fractions `lo` .. `hi`) in `columns` buckets, and the sample's serial (a swap invalidates what was cached).
		std::function<std::vector<float>(double lo, double hi, int columns)> peaksIn;
		std::function<uint64_t()> serial;
		bool zoomable = false;
		/// **THE OFFSET** (the FM Oscillator's Sample row): the control that slides the region, and the shift it makes of the live Start, End and Offset (the device's own function, so the plot draws what plays).
		/// The bar along the plot's bottom edge IS the region: dragging it writes the Offset; the flags and dots stand at their effective places, a ghost line marks the base.
		DeviceControl* offset = nullptr;
		std::function<double(double start, double end, double offset)> shiftOf;
	};
	SampleStrip(Roads roads, DeviceControl& start, DeviceControl& end, DeviceControl& loopStart, DeviceControl& loopEnd, DeviceControl& loop);

	void draw(visage::Canvas& canvas) override;
	bool receivesDragDropFiles() override { return true; }
	std::string dragDropFileExtensionRegex() override { return fx::sampler::kAudioDropRegex; }
	void dropFiles(const std::vector<std::string>& paths) override;
	void offeredControls(std::vector<Offered>& out) const override;
	/// OVER A MARKER, ITS CONTROL'S OWN DECLARATION; elsewhere nothing (a picture says nothing at a point).
	const char* tooltipAt(visage::Point local) const override;

	/// WHICH FLAG A PRESS AT `x` CATCHES (0 Start, 1 End, 2 Loop Start, 3 Loop End), or -1: the nearest within reach, the loop's only while Loop is on. ON A TIE THE LOWER ONE WINS, so End is taken
	/// before a Loop End standing on it (the loop's default), and Start before a Loop Start.
	[[nodiscard]] int markerAt(float x) const;
	/// WHICH MARKER A PRESS AT `p` CATCHES, the fade and crossfade dots (4 Fade In, 5 Fade Out, 6 Crossfade) first, by distance on the plot, then the flags by x; -1 for none.
	static constexpr int kMarkerCount = 8;
	[[nodiscard]] int grabAt(visage::Point p) const;
	/// THE SHIFT THE OFFSET MAKES NOW (0 with none), in fractions of the file.
	[[nodiscard]] double shift() const;
	/// WHERE MARKER `m`'S HANDLE IS DRAWN (the flags' cap, a dot's centre), in the plot's frame.
	[[nodiscard]] visage::Point markerCentre(int m) const;
	[[nodiscard]] bool markerShown(int m) const;
	/// **THE VIEW**: the span of the file the plot shows, as fractions `lo` .. `hi` (0 .. 1 whole). The wheel zooms about the pointer, a horizontal wheel, a middle-button drag and a handle dragged past the edge pan.
	/// Per view: nothing here is patch state.
	[[nodiscard]] std::pair<double, double> view() const { return { viewLo_, viewHi_ }; }
	[[nodiscard]] bool zoomed() const { return viewHi_ - viewLo_ < 0.9999; }
	void setView(double lo, double hi);
	void zoomAbout(double fraction, double factor);
	void panBy(double fractionDelta);
	static constexpr double kMinView = 1.0 / 64.0;
	/// A WHEEL AS THE HAND TURNS IT, for a case (a real wheel reaches it through the card's gate, which a headless case has not focused).
	void wheelForTest(float x, float deltaX, float deltaY) { wheel(x, deltaX, deltaY); }
	/// THE MARKER'S READOUT TEXT NOW (what the bubble says while it is hovered or dragged), "" when none.
	[[nodiscard]] std::string readoutForTest() const { return readout(); }
	[[nodiscard]] TextField* typeInFieldForTest() const { return typeIn_.field(); }
	[[nodiscard]] bool typeInEditingForTest() const { return typeIn_.editing(); }
	void dragForTest(int marker, visage::Point from, visage::Point to);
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
	static constexpr float kDotRadius = 3.5f;
	static constexpr float kDotGrab = 6.0f; ///< a dot is taken within this many pixels of its centre
	static constexpr float kBarHeight = 5.0f; ///< the Offset bar, along the plot's bottom edge
	static constexpr float kLabelHeight = 12.0f;
	static constexpr float kGrabPixels = 7.0f;
	/// THE LEAST SHARE OF THE FILE BETWEEN START AND END that a hand leaves (`Roads::endAfterStart`).
	static constexpr double kMinSpan = 0.001;

private:
	[[nodiscard]] bool loopShown() const;
	[[nodiscard]] DeviceControl& marker(int m) const;
	void press(float x);
	void press(visage::Point p);
	void wheel(float x, float deltaX, float deltaY);
	[[nodiscard]] std::string readout() const;
	[[nodiscard]] float plotTop() const;
	[[nodiscard]] float plotWave() const;
	[[nodiscard]] visage::Bounds typeInBounds(int m) const;
	/// A PRESS AS THE HAND MAKES IT: a secondary press asks about the marker's sources, an armed one routes the armed source, any other is `press(x)`.
	void down(const visage::MouseEvent& e);
	void move(float x);
	void release();
	/// A CONTROL VALUE TO A FRACTION OF THE FILE (the loop's are shares of Start .. End when the strip says so): the markers' own map.
	[[nodiscard]] double fractionOfValue(int m, double value) const;

	Roads roads_;
	DeviceControl* start_;
	DeviceControl* end_;
	DeviceControl* loopStart_;
	DeviceControl* loopEnd_;
	DeviceControl* loop_;
	int dragging_ = -1;
	mutable std::string hint_;
	std::array<ModHandle, kMarkerCount> mods_;
	double viewLo_ = 0.0;
	double viewHi_ = 1.0;
	bool panning_ = false;
	float panAnchorX_ = 0.0f;
	double panAnchorLo_ = 0.0;
	double offsetAnchorF_ = 0.0;     ///< where the hand took the Offset bar, as a fraction of the file, and the Offset it held
	double offsetAnchorValue_ = 0.0;
	int hover_ = -1;
	TypeIn typeIn_ { *this };
	mutable std::vector<float> zoomPeaks_; ///< the span's peaks, kept while the view, the width and the sample stand
	mutable double zoomLo_ = -1.0, zoomHi_ = -1.0;
	mutable int zoomColumns_ = 0;
	mutable uint64_t zoomSerial_ = ~0ull;
	int routing_ = -1; ///< the marker whose amount is being dragged (an armed press), else -1
	std::array<float, kMarkerCount * 6> drawnMods_ {};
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
