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

#include "plugin/ui/sampler_card.h"

#include "device/utf8_path.h"
#include "fx/sampler/sample_file.h"
#include "plugin/ui/document_portal.h"
#include "plugin/ui/notify_tray.h"
#include "plugin/ui/theme.h"

#include <algorithm>
#include <cmath>

namespace feathers::ui {

namespace smp = fx::sampler;

//--------------------------------------------------------------------------------------------------//
// THE PICTURE                                                                                       //
//--------------------------------------------------------------------------------------------------//

SampleStrip::SampleStrip(Roads roads, DeviceControl& start, DeviceControl& end, DeviceControl& loopStart, DeviceControl& loopEnd,
                         DeviceControl& loop)
    : roads_(std::move(roads)), start_(&start), end_(&end), loopStart_(&loopStart), loopEnd_(&loopEnd), loop_(&loop) {
	for (int m = 0; m < 4; ++m) {
		mods_[static_cast<size_t>(m)] = ModHandle({ ModHandleAxis { &marker(m), true, [this, m](double v) { return xOf(fractionOfValue(m, v)); } } });
	}
	onMouseDown() = [this](const visage::MouseEvent& e) { down(e); };
	onMouseDrag() = [this](const visage::MouseEvent& e) {
		if (routing_ >= 0) {
			mods_[static_cast<size_t>(routing_)].dragRoute(e);
			redraw();
			return;
		}
		move(e.position.x);
	};
	onMouseUp() = [this](const visage::MouseEvent&) {
		if (routing_ >= 0) {
			(void)mods_[static_cast<size_t>(routing_)].endRoute();
			routing_ = -1;
			redraw();
			return;
		}
		release();
	};
}

bool SampleStrip::markerShown(int m) const {
	if (m >= 2) {
		return loopShown();
	}
	return !roads_.pointsNeedFile || (roads_.peaks && !roads_.peaks().empty()); // no file: Start and End are not there
}

double SampleStrip::fractionOfValue(int m, double v) const {
	if (m < 2 || !roads_.loopOfRegion) {
		return v;
	}
	const double s = std::clamp(start_->value(), 0.0, 1.0);
	const double e = end_->value() > s ? std::min(end_->value(), 1.0) : 1.0; // an End at or before Start: the file's end
	return s + std::clamp(v, 0.0, 1.0) * (e - s);
}

void SampleStrip::down(const visage::MouseEvent& e) {
	const int m = markerAt(e.position.x);
	if (m >= 0) {
		ModHandle& mod = mods_[static_cast<size_t>(m)];
		// A SECONDARY PRESS ASKS ABOUT THE MARKER'S SOURCES AND SETS NOTHING.
		if (e.shouldTriggerPopup()) {
			(void)mod.showMenu(*this);
			return;
		}
		// ARMED, A PRESS ON A MARKER ROUTES THE ARMED SOURCE TO IT, by the amount drag a knob takes.
		const size_t axis = mod.routeAxisFor(e.isAltDown(), e.position, xOf(markerFraction(m)), e.position.y);
		if (axis != ModHandle::npos) {
			routing_ = m;
			mod.beginRoute(axis, e);
			redraw();
			return;
		}
	}
	press(e.position.x);
}

bool SampleStrip::refresh() {
	std::array<float, 24> now {};
	for (int m = 0; m < 4; ++m) {
		if (!markerShown(m)) {
			continue;
		}
		const ModHandlePlan plan = mods_[static_cast<size_t>(m)].plan();
		if (plan.axes.empty()) {
			continue;
		}
		const ModAxisPlan& a = plan.axes.front();
		const size_t i = static_cast<size_t>(m) * 6;
		now[i + 0] = a.halo ? a.glow : 0.0f;
		now[i + 1] = a.hasStroke ? a.strokeLo : -1.0f;
		now[i + 2] = a.hasStroke ? a.strokeHi : -1.0f;
		now[i + 3] = a.hasDot ? a.dot : -1.0f;
		now[i + 4] = a.hasDotR ? a.dotR : -1.0f;
		now[i + 5] = a.stereo ? 1.0f : 0.0f;
	}
	if (now == drawnMods_) {
		return false;
	}
	drawnMods_ = now;
	redraw();
	return true;
}

bool SampleStrip::loopShown() const { return loop_->value() >= 0.5; }

DeviceControl& SampleStrip::marker(int m) const {
	switch (m) {
	case 0: return *start_;
	case 1: return *end_;
	case 2: return *loopStart_;
	default: return *loopEnd_;
	}
}

float SampleStrip::xOf(double fraction) const {
	const float w = std::max(1.0f, static_cast<float>(width()) - 2.0f * kInset);
	return kInset + static_cast<float>(std::clamp(fraction, 0.0, 1.0)) * w;
}

double SampleStrip::fractionOf(float x) const {
	const float w = std::max(1.0f, static_cast<float>(width()) - 2.0f * kInset);
	return std::clamp(static_cast<double>((x - kInset) / w), 0.0, 1.0);
}

double SampleStrip::markerFraction(int m) const { return fractionOfValue(m, marker(m).value()); }

double SampleStrip::valueAt(int m, double f) const {
	if (roads_.endAfterStart && m == 0) {
		return std::min(f, std::max(0.0, end_->value() - kMinSpan));
	}
	if (roads_.endAfterStart && m == 1) {
		return std::max(f, std::min(start_->value() + kMinSpan, 1.0));
	}
	if (m < 2 || !roads_.loopOfRegion) {
		return f;
	}
	const double s = std::clamp(start_->value(), 0.0, 1.0);
	const double e = end_->value() > s ? std::min(end_->value(), 1.0) : 1.0;
	return e - s > 0.0 ? std::clamp((f - s) / (e - s), 0.0, 1.0) : 0.0;
}

std::pair<double, double> SampleStrip::seamSpan() const {
	if (!roads_.seam || !loopShown()) {
		return { 0.0, 0.0 };
	}
	const double share = std::clamp(roads_.seam(), 0.0, 0.5);
	const double l0 = std::min(markerFraction(2), markerFraction(3));
	const double l1 = std::max(markerFraction(2), markerFraction(3));
	const double w = std::min(share * (l1 - l0), l0); // never more than half the loop, nor more than the file holds before the loop (the partner's room)
	return w > 0.0 ? std::pair { l1 - w, l1 } : std::pair { 0.0, 0.0 };
}

int SampleStrip::markerAt(float x) const {
	int best = -1;
	float bestDistance = kGrabPixels;
	const int count = loopShown() ? 4 : 2;
	const bool points = !roads_.pointsNeedFile || (roads_.peaks && !roads_.peaks().empty());
	for (int m = 0; m < count; ++m) {
		if (m < 2 && !points) {
			continue; // no file: Start and End are not there to catch
		}
		const float d = std::fabs(x - xOf(markerFraction(m)));
		if (d <= bestDistance) {
			best = m;
			bestDistance = d;
		}
	}
	return best;
}

void SampleStrip::press(float x) {
	dragging_ = markerAt(x);
	if (dragging_ < 0) {
		if (roads_.open) {
			roads_.open();
		}
		return;
	}
	marker(dragging_).beginGesture();
	marker(dragging_).setValue(valueAt(dragging_, fractionOf(x)));
	redraw();
}

void SampleStrip::move(float x) {
	if (dragging_ < 0) {
		return;
	}
	marker(dragging_).setValue(valueAt(dragging_, fractionOf(x)));
	redraw();
}

void SampleStrip::release() {
	if (dragging_ >= 0) {
		marker(dragging_).endGesture();
	}
	dragging_ = -1;
}

void SampleStrip::dragForTest(int m, float fromX, float toX) {
	dragging_ = -1;
	press(fromX);
	if (dragging_ != m) {
		release();
		return;
	}
	move(toX);
	release();
}

void SampleStrip::dropFiles(const std::vector<std::string>& paths) {
	if (!paths.empty() && roads_.load) {
		roads_.load(paths.front());
	}
}

const char* SampleStrip::tooltipAt(visage::Point local) const {
	const int m = markerAt(local.x);
	if (m >= 0) {
		return marker(m).desc().tooltip;
	}
	if (roads_.hint) {
		hint_ = roads_.hint();
		return hint_.empty() ? nullptr : hint_.c_str();
	}
	return nullptr;
}

void SampleStrip::offeredControls(std::vector<Offered>& out) const {
	for (DeviceControl* c : { start_, end_, loopStart_, loopEnd_ }) {
		out.push_back({ c, Road::Gesture });
	}
}

void drawSamplePeaks(visage::Canvas& canvas, const std::vector<float>& peaks, float left, float span, float mid, float wave, float x0, float x1) {
	const int columns = static_cast<int>(span);
	for (int c = 0; c < columns && !peaks.empty(); ++c) {
		const size_t from = static_cast<size_t>(c) * peaks.size() / static_cast<size_t>(columns);
		const size_t to = std::max(from + 1, static_cast<size_t>(c + 1) * peaks.size() / static_cast<size_t>(columns));
		float peak = 0.0f;
		for (size_t i = from; i < to && i < peaks.size(); ++i) {
			peak = std::max(peak, peaks[i]);
		}
		const float x = left + static_cast<float>(c) + 0.5f;
		const bool inside = x >= x0 && x <= x1;
		canvas.setColor(withAlpha(kValue, inside ? 0.6f : 0.18f));
		const float half = std::min(1.0f, peak) * 0.5f * wave;
		canvas.segment(x, mid - half, x, std::max(mid + half, mid - half + 1.0f), 1.0f, false);
	}
}

void SampleStrip::draw(visage::Canvas& canvas) {
	const auto w = static_cast<float>(width());
	const auto h = static_cast<float>(height());
	canvas.setColor(withAlpha(kVoid, 0.6f));
	canvas.roundedRectangle(0.0f, 0.0f, w, h, 3.0f);
	const float top = roads_.labelOverWave ? kInset : kLabelHeight + 2.0f;
	const float wave = std::max(1.0f, h - top - kInset);
	const float mid = top + 0.5f * wave;
	const std::vector<float> peaks = roads_.peaks ? roads_.peaks() : std::vector<float> {};
	const float x0 = xOf(std::min(start_->value(), end_->value()));
	const float x1 = xOf(std::max(start_->value(), end_->value()));
	if (!peaks.empty()) {
		drawSamplePeaks(canvas, peaks, kInset, std::max(1.0f, w - 2.0f * kInset), mid, wave, x0, x1);
	}
	else {
		canvas.setColor(withAlpha(kMuted, 0.9f));
		canvas.text("drop a WAV, AIFF or FLAC here, or click to open one", font(kKnobReadoutSize), visage::Font::kCenter, 0.0f, mid - 6.0f, w, 12.0f);
	}
	paintOrder_.clear();
	paintOrder_ += 'w'; // the wave
	// THE LOOP, while it is on: a band between its two markers.
	if (loopShown()) {
		const float l0 = xOf(std::min(markerFraction(2), markerFraction(3)));
		const float l1 = xOf(std::max(markerFraction(2), markerFraction(3)));
		canvas.setColor(withAlpha(kAccent, 0.15f));
		canvas.rectangle(l0, top, std::max(1.0f, l1 - l0), wave);
		canvas.setColor(withAlpha(kAccent, 0.7f));
		for (const float x : { l0, l1 }) {
			canvas.segment(x, top, x, top + wave, 1.0f, true);
		}
	}
	// THE SEAM, a Forward loop's crossfade window before its end.
	if (const auto [s0, s1] = seamSpan(); s1 > s0) {
		canvas.setColor(withAlpha(kAccent, 0.35f));
		canvas.rectangle(xOf(s0), top, std::max(1.0f, xOf(s1) - xOf(s0)), wave);
	}
	// THE FILE'S NAME AND LOAD (the FM Oscillator's Sample row), painted here so the markers go over them: a handle is never under the name.
	if (roads_.paintOverlay) {
		roads_.paintOverlay(canvas);
		paintOrder_ += 'o';
	}
	// EACH MARKER'S MODULATION UNDER ITS HANDLE: the halo while a source is armed, and the stroke from the base to the modulated place (the handle stays at the base).
	for (int m = 0; m < 4; ++m) {
		if (markerShown(m)) {
			mods_[static_cast<size_t>(m)].drawUnder(canvas, xOf(markerFraction(m)), top - 1.5f, 3.0f);
		}
	}
	if (!roads_.pointsNeedFile || !peaks.empty()) {
		paintOrder_ += 'm';
		canvas.setColor(kAccent);
		for (const float x : { x0, x1 }) {
			canvas.segment(x, top, x, top + wave, 1.2f, true);
			canvas.rectangle(x - 3.0f, top - 3.0f, 6.0f, 3.0f);
		}
	}
	// AND THE LIVE DOT OVER IT.
	for (int m = 0; m < 4; ++m) {
		if (markerShown(m)) {
			mods_[static_cast<size_t>(m)].drawOver(canvas, xOf(markerFraction(m)), top - 1.5f, 3.0f);
		}
	}
	canvas.setColor(withAlpha(kInk, 0.85f));
	canvas.text(roads_.label ? roads_.label() : std::string(), font(kKnobReadoutSize), visage::Font::kLeft, kInset, 1.0f, w - 2.0f * kInset,
	            kLabelHeight);
}

//--------------------------------------------------------------------------------------------------//
// THE LOAD BUTTON                                                                                   //
//--------------------------------------------------------------------------------------------------//

SampleLoadButton::SampleLoadButton(std::function<void()> press) : press_(std::move(press)) {
	onMouseDown() = [this](const visage::MouseEvent&) { pressForTest(); };
	installTooltipHover(*this, *this);
}

void SampleLoadButton::draw(visage::Canvas& canvas) {
	canvas.setColor(kSurface);
	canvas.roundedRectangle(0.0f, 0.0f, width(), height(), 3.0f);
	canvas.setColor(kInk);
	canvas.text("Load", font(kKnobReadoutSize), visage::Font::kCenter, 0.0f, 0.0f, width(), height());
}

const char* SampleLoadButton::tooltipAt(visage::Point) const {
	return "Load a sample: a WAV, AIFF or FLAC file (or drop one on the picture). The patch keeps a pointer to the file, not its audio.";
}

//--------------------------------------------------------------------------------------------------//
// THE CARD                                                                                          //
//--------------------------------------------------------------------------------------------------//

SamplerCard::SamplerCard(backplane::DeviceHost& host, DeviceInstanceId id, Notifier* notifier)
    : GenericCard(host, id, smp::kDescriptor, notifier), notifier_(notifier) {
	SampleStrip::Roads roads;
	roads.peaks = [this] {
		void* s = sampleStorage();
		return s != nullptr ? smp::samplePeaks(s) : std::vector<float> {};
	};
	roads.label = [this] { return label(); };
	roads.load = [this](const std::string& path) { (void)loadSample(path); };
	roads.open = [this] { chooseFile(); };
	const auto at = [this](smp::Param p) -> DeviceControl& { return control(static_cast<size_t>(p)); };
	strip_ = std::make_unique<SampleStrip>(std::move(roads), at(smp::Param::Start), at(smp::Param::End), at(smp::Param::LoopStart),
	                                       at(smp::Param::LoopEnd), at(smp::Param::Loop));
	addChild(strip_.get());
	load_ = std::make_unique<SampleLoadButton>([this] { chooseFile(); });
	addChild(load_.get()); // after the picture: on top of its label row's right end
	portal::installHostPathMapper();
}

SamplerCard::~SamplerCard() = default;

visage::Bounds SamplerCard::stripBounds() const {
	const float left = bodyLeft() + kPad;
	const float top = kHeadHeight + kRowGap - bodyScroll();
	return { left, top, std::max(0.0f, bodyWidth() - 2.0f * kPad), kStripHeight };
}

void SamplerCard::resized() {
	GenericCard::resized();
	const visage::Bounds b = stripBounds();
	strip_->setBounds(b.x(), b.y(), b.width(), b.height());
	strip_->setVisible(!folded());
	load_->setBounds(b.right() - SampleLoadButton::kWidth - 2.0f, b.y() + 1.0f, SampleLoadButton::kWidth, SampleLoadButton::kHeight);
	load_->setVisible(!folded());
}

std::string sampleLabel(backplane::DeviceHost& host, DeviceInstanceId id) {
	void* s = host.containerSurfaceOf(id);
	if (s == nullptr) {
		return {};
	}
	if (std::string failed = smp::loadFailure(s); !failed.empty()) {
		return failed; // until the next good load: what was handed over and why it was not taken
	}
	std::string text = smp::sampleName(s);
	if (const std::string why = smp::unavailableReason(s); !why.empty()) {
		text += text.empty() ? why : " · " + why;
	}
	if (const std::string note = smp::locationNote(s); !note.empty()) {
		text += text.empty() ? note : " · " + note;
	}
	return text;
}

bool loadSampleInto(backplane::DeviceHost& host, DeviceInstanceId id, Notifier* notifier, const std::string& path) {
	void* s = host.containerSurfaceOf(id);
	if (s == nullptr) {
		return false;
	}
	const smp::LoadResult r = smp::loadFile(s, path);
	if (!r.ok) {
		if (notifier != nullptr) {
			notifier->say("Could not load the sample: " + r.reason);
		}
		return false;
	}
	host.bodyEdited(id);
	if (notifier != nullptr) {
		const std::string note = smp::locationNote(s);
		notifier->say("Loaded " + smp::sampleName(s) + (note.empty() ? std::string() : " (" + note + ")"));
	}
	return true;
}

std::string SamplerCard::label() const { return sampleLabel(ownHost(), deviceId()); }

bool SamplerCard::loadSample(const std::string& path) {
	if (!loadSampleInto(ownHost(), deviceId(), notifier_, path)) {
		return false;
	}
	(void)updateContent();
	return true;
}

void SamplerCard::chooseFile() {
	FileDialogOptions o;
	o.mode = FileDialogOptions::Mode::OpenFile;
	o.title = "Open sample";
	o.filters = { { "Audio", { "wav", "aif", "aiff", "flac" } } };
	o.parent = nativeWindowOf(this);
	(void)dialog_.open(o, [this](const FileDialogResult& r) { dialogAnsweredForTest(r); });
}

void SamplerCard::dialogAnsweredForTest(const FileDialogResult& r) {
	sampleDialogAnswered(ownHost(), deviceId(), notifier_, r);
	(void)updateContent();
}

void sampleDialogAnswered(backplane::DeviceHost& host, DeviceInstanceId id, Notifier* notifier, const FileDialogResult& r) {
	if (r.chosen()) {
		(void)loadSampleInto(host, id, notifier, feathers::utf8Of(r.path));
		return;
	}
	if (r.status != FileDialogResult::Status::Failed) {
		return; // a cancel is not a failure
	}
	if (void* s = host.containerSurfaceOf(id); s != nullptr) {
		smp::noteLoadFailure(s, smp::notLoadedLine(r.error, {}));
	}
	if (notifier != nullptr) {
		notifier->say(r.error);
	}
}

bool SamplerCard::updateContent() {
	bool moved = GenericCard::updateContent();
	// WHAT THE PICTURE DRAWS, COMPARED RATHER THAN ASSUMED: a new sample (its serial), or a new word about it.
	void* s = sampleStorage();
	const uint64_t serial = s != nullptr ? smp::sampleSerial(s) : 0;
	std::string text = label();
	if (serial != drawnSerial_ || text != drawnLabel_) {
		drawnSerial_ = serial;
		drawnLabel_ = std::move(text);
		moved = true;
	}
	if (s != nullptr) {
		smp::collect(s); // what the audio thread retired, freed on this thread's beat
	}
	const visage::Bounds b = stripBounds();
	strip_->setBounds(b.x(), b.y(), b.width(), b.height()); // the scroll moves it; setBounds de-duplicates
	moved = strip_->refresh() || moved; // a marker's modulation alone repaints the plot
	if (moved) {
		strip_->redraw();
		redraw();
	}
	return moved;
}

//--------------------------------------------------------------------------------------------------//
// THE WINDOW                                                                                        //
//--------------------------------------------------------------------------------------------------//

namespace {

void openSampleDialog(FileDialog& dialog, const visage::Frame* parent, std::function<void(const FileDialogResult&)> answered) {
	FileDialogOptions o;
	o.mode = FileDialogOptions::Mode::OpenFile;
	o.title = "Open sample";
	o.filters = { { "Audio", { "wav", "aif", "aiff", "flac" } } };
	o.parent = nativeWindowOf(parent);
	(void)dialog.open(o, std::move(answered));
}

} // namespace

SamplerExpanded::SamplerExpanded(backplane::DeviceHost& host, WidgetRegistry& registry, DeviceInstanceId id, Notifier* notifier,
                                 const device::Descriptor& desc)
    : GenericExpanded(host, registry, id, desc, notifier), notifier_(notifier) {
	SampleStrip::Roads roads;
	roads.peaks = [this] {
		void* s = sampleStorage();
		return s != nullptr ? smp::samplePeaks(s) : std::vector<float> {};
	};
	roads.label = [this] { return sampleLabel(ownHost(), deviceId()); };
	roads.load = [this](const std::string& path) {
		if (loadSampleInto(ownHost(), deviceId(), notifier_, path)) {
			(void)updateContent();
		}
	};
	roads.open = [this] { openSampleDialog(dialog_, this, [this](const FileDialogResult& r) { answered(r); }); };
	const auto at = [this](smp::Param p) -> DeviceControl& { return controlFor(static_cast<size_t>(p)); };
	strip_ = std::make_unique<SampleStrip>(std::move(roads), at(smp::Param::Start), at(smp::Param::End), at(smp::Param::LoopStart),
	                                       at(smp::Param::LoopEnd), at(smp::Param::Loop));
	addChild(strip_.get());
	load_ = std::make_unique<SampleLoadButton>([this] { openSampleDialog(dialog_, this, [this](const FileDialogResult& r) { answered(r); }); });
	addChild(load_.get());
	portal::installHostPathMapper();
}

void SamplerExpanded::answered(const FileDialogResult& r) {
	sampleDialogAnswered(ownHost(), deviceId(), notifier_, r);
	(void)updateContent();
}

void SamplerExpanded::dialogAnsweredForTest(const FileDialogResult& r) { answered(r); }

std::string SamplerExpanded::labelForTest() const { return sampleLabel(ownHost(), deviceId()); }

SamplerExpanded::~SamplerExpanded() = default;

void SamplerExpanded::resized() {
	GenericExpanded::resized();
	const float w = std::max(0.0f, static_cast<float>(width()) - 2.0f * kPad - bodyRightInset());
	strip_->setBounds(kPad, kPad, w, kStripHeight);
	strip_->setVisible(!bodyCollapsed());
	load_->setBounds(kPad + w - SampleLoadButton::kWidth - 2.0f, kPad + 1.0f, SampleLoadButton::kWidth, SampleLoadButton::kHeight);
	load_->setVisible(!bodyCollapsed());
}

bool SamplerExpanded::updateContent() {
	bool moved = GenericExpanded::updateContent();
	void* s = sampleStorage();
	const uint64_t serial = s != nullptr ? smp::sampleSerial(s) : 0;
	std::string text = sampleLabel(ownHost(), deviceId());
	if (serial != drawnSerial_ || text != drawnLabel_) {
		drawnSerial_ = serial;
		drawnLabel_ = std::move(text);
		moved = true;
	}
	if (s != nullptr) {
		smp::collect(s);
	}
	moved = strip_->refresh() || moved;
	if (moved) {
		strip_->redraw();
	}
	return moved;
}

} // namespace feathers::ui
