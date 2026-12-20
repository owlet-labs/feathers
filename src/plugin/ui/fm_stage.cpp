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

#include "plugin/ui/fm_stage.h"

#include "plugin/ui/fm_source_card.h"
#include "plugin/ui/device_menu.h"
#include "dsp/basic_shapes.h"
#include "fx/fmrack/fm_rack_types.h"
#include "fx/fmrack/native_oscillator.h"
#include "fx/fmsource/fm_source_types.h"
#include "rack/inner_chain.h"
#include "rack/rack_bridge.h"
#include "plugin/ui/rack_views.h"
#include "plugin/ui/theme.h"

#include <algorithm>
#include <cmath>

namespace feathers::ui {

namespace fmrack = feathers::fx::fmrack;
namespace fmsource = feathers::fx::fmsource;

namespace {

constexpr float kCornerRadius = 6.0f;
constexpr float kTitleHeight = 22.0f;

} // namespace

// ---- THE STAGE -------------------------------------------------------------------------------------------------------

namespace {

constexpr int kOff = 0;

size_t indexOf(fmsource::Param p) { return static_cast<size_t>(p); }
size_t indexOf(fmrack::Param p) { return static_cast<size_t>(p); }

} // namespace

DeviceControl& FmStage::bind(backplane::DeviceHost& host, DeviceInstanceId device, const device::Descriptor& desc, size_t index, ModState* own) {
	devControls_.push_back(std::make_unique<DeviceControl>(host, device, desc, index, own != nullptr ? own : mod_, history_));
	controlOwn_.push_back(own);
	return *devControls_.back();
}

Knob* FmStage::addKnob(DeviceControl& control, const std::string& key, const std::string& label, ModState* own) {
	labels_.push_back(label);
	auto knob = std::make_unique<Knob>(control, labels_.back().c_str(), notifier_);
	knob->setFaceDiameter(kFace);
	knob->setModulation(own != nullptr ? own : mod_, history_);
	knobOwn_.push_back(own);
	Knob* raw = knob.get();
	addChild(raw);
	knobs_.push_back(std::move(knob));
	keys_.push_back(key);
	frames_.push_back(raw);
	return raw;
}

SegmentedControl* FmStage::addSegmented(DeviceControl& control, const std::string& key, std::span<const char* const> names) {
	auto seg = std::make_unique<SegmentedControl>(control, registry_, names, notifier_);
	SegmentedControl* raw = seg.get();
	addChild(raw);
	segments_.push_back(std::move(seg));
	keys_.push_back(key);
	frames_.push_back(raw);
	return raw;
}

/// THE FOUR OSCILLATORS AS A RACK'S CHAINS, for the rack's own tab bar: each exists (a lane with no source is still a lane), is named by its letter, and is viewed by the stage. Nothing here is played or paged:
/// the engine plays all four.
class FmSlotsModel final : public RackViewModel {
public:
	FmSlotsModel(const int& selected, std::function<void(int)> view) : selected_(selected), view_(std::move(view)) {}
	RackViewKind view() const override { return RackViewKind::Tabs; }
	RackRoutingKind routing() const override { return RackRoutingKind::Parallel; }
	size_t chainSlots() const override { return 4; }
	RackChainView chain(size_t slot) const override { return { true, std::string(1, static_cast<char>('A' + slot)), kChainAnyKey, 0 }; }
	size_t viewedChain() const override { return static_cast<size_t>(selected_); }
	void viewChain(size_t slot) override { view_(static_cast<int>(slot)); }
	size_t playingChain() const override { return 0; }
	void setPlayingChain(size_t) override {}
	device::Modulatable* playingControl() override { return nullptr; }
	int page() const override { return 0; }
	void setPage(int) override {}
	bool expanded(size_t) const override { return false; }
	void setExpanded(size_t, bool) override {}
	bool macrosOpen() const override { return false; }
	void setMacrosOpen(bool) override {}
	RackKeyMask takeStruck() override { return {}; }
	device::Modulatable* kitLevel() override { return nullptr; }

private:
	const int& selected_;
	std::function<void(int)> view_;
};

FmStage::FmStage(ParamBridge& bridge, WidgetRegistry& registry, Notifier* notifier) : bridge_(bridge), registry_(registry), notifier_(notifier), headHost_(bridge) {
	model_ = std::make_unique<FmSlotsModel>(selected_, [this](int slot) { selectSlot(slot); });
	bar_ = std::make_unique<RackTabBar>(*model_, RackFlow::LeftRight);
	addChild(bar_.get());
	build();
}

FmStage::~FmStage() {
	tearDown();
	removeChild(bar_.get());
}

void FmStage::selectSlot(int slot) {
	selected_ = std::clamp(slot, 0, 3);
	layoutAll();
}

void FmStage::setModulation(ModState* state, EditHistory* history) {
	mod_ = state;
	history_ = history;
	// A LANE'S OWN STATE FOLLOWS THE EDITOR'S, as a rack chain's does: a source armed outside (an LFO or envelope of the strip) is an outer source in here, so a drag on a lane card's control routes it; the head's controls are the editor's.
	// (Only while the stage is seated: an editor with no FM in it keeps its one lone state.)
	followLanes();
	for (size_t i = 0; i < knobs_.size(); ++i) {
		knobs_[i]->setModulation(knobOwn_[i] != nullptr ? knobOwn_[i] : state, history);
	}
	for (size_t i = 0; i < devControls_.size(); ++i) {
		devControls_[i]->setModulation(controlOwn_[i] != nullptr ? controlOwn_[i] : state, history);
	}
}

void FmStage::setPresentedOn(SurfaceLayers* host) {
	presenter_ = host;
	for (std::unique_ptr<ChainColumn>& column : columns_) {
		if (column != nullptr) {
			column->setPresentedOn(host);
		}
	}
}

void FmStage::followLanes() {
	for (ModState& lane : laneMod_) {
		lane.setParent(seated_ ? mod_ : nullptr);
	}
}

void FmStage::releaseForClose() {
	tearDown();
	builtStructure_ = 0; // whatever is there at the reopen is built then: 0 is "nothing", which a seated structure never is
	laidSignature_ = ~0u;
}

void FmStage::tearDown() {
	for (std::unique_ptr<ChainColumn>& column : columns_) {
		if (column != nullptr) {
			removeChild(column.get());
			column.reset();
		}
	}
	for (visage::Frame* frame : frames_) {
		removeChild(frame);
	}
	// THE FRAMES FIRST, the controls they borrow after them
	knobs_.clear();
	segments_.clear();
	devControls_.clear();
	knobOwn_.clear();
	controlOwn_.clear();
	frames_.clear();
	keys_.clear();
	labels_.clear();
	slot_ = {};
	master_ = nullptr;
	width_ = nullptr;
	snap_ = nullptr;
	laneHost_ = {};
	source_ = {};
	seated_ = false;
	followLanes();
	head_ = kNoInstance;
	surface_ = nullptr;
}

/// WHAT THE STAGE IS BUILT FROM: the head's identity and running instance, and each lane's first source and its host. Zero for no head.
uint64_t FmStage::structure() const {
	const rack::ChainRecord& record = bridge_.chainRecord();
	const DeviceInstanceId head = bridge_.rootDevice();
	if (head == kNoInstance) {
		return 0;
	}
	const rack::DeviceState& row = record.rowOf(head);
	if (!row.live() || !device::sameTag(row.tag.data(), fmrack::kTraits.tag)) {
		return 0;
	}
	void* surface = bridge_.fxBodies().surfaceOf(head);
	if (surface == nullptr) {
		return 0;
	}
	uint64_t h = 1469598103934665603ull;
	const auto mixIn = [&](uint64_t v) { h = (h ^ v) * 1099511628211ull; };
	mixIn(head);
	// **THE INSTANCE BY ITS SERIAL, NOT ITS ADDRESS** (`ContainerBodies::surfaceSerialOf`): a rack rebuilt where the freed one was has its address,
	// and a structure that mixed in the address saw "no change" and kept its cards over the freed lanes. The lanes are the instance's own, so the
	// serial names them too; whether each lane has a host is still mixed in.
	mixIn(bridge_.fxBodies().surfaceSerialOf(head));
	for (size_t lane = 0; lane < fmrack::kLaneCount; ++lane) {
		rack::InnerChain* chain = fmrack::laneOf(surface, lane);
		rack::RackBridge* host = chain != nullptr ? chain->bridge() : nullptr;
		mixIn(host != nullptr ? 1u : 0u);
		if (host == nullptr) {
			continue;
		}
		for (size_t position = 0; position < host->chainLength(); ++position) {
			const DeviceInstanceId id = host->deviceAtPosition(position);
			if (id != kNoInstance && fmrack::isNativeOscillator(host->descriptorOf(id))) {
				mixIn(id);
				break;
			}
		}
	}
	return h;
}

void FmStage::build() {
	builtStructure_ = structure();
	++rebuilds_;
	if (builtStructure_ == 0) {
		return;
	}
	head_ = bridge_.rootDevice();
	surface_ = bridge_.fxBodies().surfaceOf(head_);
	seated_ = true;
	followLanes();
	for (int s = 0; s < 4; ++s) {
		const size_t lane = static_cast<size_t>(s);
		rack::InnerChain* chain = fmrack::laneOf(surface_, lane);
		rack::RackBridge* host = chain != nullptr ? chain->bridge() : nullptr;
		laneHost_[lane] = host;
		if (host == nullptr) {
			continue;
		}
		for (size_t position = 0; position < host->chainLength(); ++position) {
			const DeviceInstanceId id = host->deviceAtPosition(position);
			if (id != kNoInstance && fmrack::isNativeOscillator(host->descriptorOf(id))) {
				source_[lane] = id;
				break;
			}
		}
		if (source_[lane] == kNoInstance) {
			continue;
		}
		Slot& slot = slot_[lane];
		slot.present = true;
		// THE OSCILLATOR'S OWN CONTROLS ARE ITS CARD'S (a normal card in the chain beside the tabs): the stage keeps only the two it reads, the on switch and (an Oscillator's) its kind, to grey a route the engine zeroes.
		const device::Descriptor& desc = *host->descriptorOf(source_[lane]);
		slot.kindControl = device::sameTag(desc.traits.tag, fmsource::kTraits.tag) ? &bind(*host, source_[lane], desc, indexOf(fmsource::Param::Kind), &laneMod_[lane]) : nullptr;
		slot.enabledControl = &bind(*host, source_[lane], desc, static_cast<size_t>(desc.traits.enableControl), &laneMod_[lane]);
	}
	const device::Descriptor& rackDesc = fmrack::kDescriptor;
	master_ = addKnob(bind(headHost_, head_, rackDesc, indexOf(fmrack::Param::Master)), rackDesc.params[indexOf(fmrack::Param::Master)].key, "Master");
	width_ = addKnob(bind(headHost_, head_, rackDesc, indexOf(fmrack::Param::Width)), rackDesc.params[indexOf(fmrack::Param::Width)].key, "Width");
	snap_ = addSegmented(bind(headHost_, head_, rackDesc, indexOf(fmrack::Param::Snap)), rackDesc.params[indexOf(fmrack::Param::Snap)].key, std::span<const char* const>(fmrack::kOffOnNames));
}

int FmStage::kindOf(int slot) const {
	const Slot& s = slot_[static_cast<size_t>(slot)];
	if (!s.present || s.enabledControl->value() < 0.5) {
		return kOff;
	}
	return s.kindControl == nullptr ? 1 : 1 + std::clamp(static_cast<int>(std::lround(s.kindControl->value())), 0, 3); // a native oscillator with no kind has a phase; the four kinds make 1..4
}

FmLaneSend FmStage::sendOf(int lane) const {
	using State = FmLaneSend::State;
	const auto l = static_cast<size_t>(lane);
	FmLaneSend out;
	rack::RackBridge* host = laneHost_[l];
	if (host == nullptr) {
		return out;
	}
	// THE SOUND-MAKER: the lane's Oscillator if it has one, else its first generator. Its output is what is sent, and the effects after it shape only what is heard.
	const bool oscillator = source_[l] != kNoInstance;
	DeviceInstanceId maker = source_[l];
	const device::Descriptor* made = oscillator ? host->descriptorOf(maker) : nullptr;
	bool past = false, effects = false;
	for (size_t position = 0; position < host->chainLength(); ++position) {
		const DeviceInstanceId id = host->deviceAtPosition(position);
		const device::Descriptor* d = id != kNoInstance ? host->descriptorOf(id) : nullptr;
		if (d == nullptr) {
			continue;
		}
		if (past) {
			effects = effects || (d->audio != nullptr && !d->traits.source);
		}
		else if (id == maker || (!oscillator && declaresTag(*d, "generator"))) {
			maker = id;
			made = d;
			past = true;
		}
	}
	if (made == nullptr) {
		return out;
	}
	if (oscillator && kindOf(lane) == kOff) {
		out.state = State::OscillatorOff;
		out.device = made->traits.name;
		return out;
	}
	out.state = State::Sends;
	out.device = made->traits.name;
	out.before = effects;
	// THE ENGINE'S VERDICT, as its last block found the lane. Before its first block it answers "nothing there" of every lane, which the record above already denies.
	const fmrack::CanSend verdict = surface_ != nullptr ? fmrack::canSend(surface_, l) : fmrack::CanSend {};
	if (!oscillator && verdict.reason == fmrack::SendRefusal::BusDevice) {
		const int poly = made->traits.perVoiceControl;
		out.state = State::NotPerNote;
		out.hasPoly = poly >= 0 && host->fieldAt(maker, static_cast<size_t>(poly)) < 0.5f;
	}
	else if (!oscillator && verdict.reason == fmrack::SendRefusal::Latent) {
		out.state = State::Latent;
	}
	return out;
}

FmLaneSends FmStage::sendsNow() const {
	FmLaneSends out;
	for (int s = 0; s < 4; ++s) {
		out[static_cast<size_t>(s)] = sendOf(s);
	}
	return out;
}

uint32_t FmStage::signature() const {
	uint32_t out = 0;
	for (int s = 0; s < 4; ++s) {
		out |= static_cast<uint32_t>(kindOf(s)) << (3 * s); // three bits a slot: the kinds are 0 (off) to 4 (Wavetable)
	}
	out |= static_cast<uint32_t>(selected_) << 12;
	out |= static_cast<uint32_t>(seated_) << 14;
	return out;
}

// WHAT THE STAGE WAS BUILT OVER, CHECKED AGAINST WHAT IS THERE NOW: the lanes' cards hold their lane's host, so a structure that moved takes them down before anything can reach them. Cheap (a hash of the record), and called
// by the editor's tick whether the stage is shown or not: a hidden stage is walked by the editor's zoom and every other walk of the tree as a shown one is, and a card over a freed lane crashes there.
void FmStage::reseat() {
	if (structure() != builtStructure_) {
		tearDown();
		build();
		laidSignature_ = ~0u;
	}
}

void FmStage::update() {
	reseat();
	const bool moved = signature() != laidSignature_;
	if (const FmLaneSends sends = sendsNow(); moved || sends != told_) {
		told_ = sends;
		for (size_t s = 0; s < columns_.size(); ++s) {
			tellCards(s);
		}
	}
	if (moved) {
		layoutAll();
	}
	// THE CHAIN IN FRONT IS TICKED AS EVERY CHAIN SURFACE TICKS ITS OWN (`FxLaneRail::update`): the record's changes get their cards, a held card scrolls the column, and each card reads its device again — what a pick, a modulator
	// or the host changed is on the card, not only in the engine.
	// EVERY BUILT CHAIN IS SYNCED, in front or not: a window opened from one stays up while another is in front, and closes with its device.
	for (const std::unique_ptr<ChainColumn>& built : columns_) {
		if (built != nullptr) {
			built->syncCards();
		}
	}
	if (ChainColumn* column = columns_[static_cast<size_t>(selected_)].get(); column != nullptr && column->isVisible()) {
		(void)column->tickDrag();
		(void)column->updateCards();
	}
}

/// EACH OSCILLATOR CARD IS TOLD WHERE IT STANDS: its lane, and what each lane can send (a warp from one that cannot is heard by nothing).
void FmStage::tellCards(size_t slot) {
	if (columns_[slot] == nullptr) {
		return;
	}
	columns_[slot]->setCardHook([lane = static_cast<int>(slot), sends = sendsNow()](FxCard& card) {
		if (auto* oscillator = dynamic_cast<FmSourceCard*>(&card)) {
			oscillator->setPlace(lane, sends);
		}
	});
}

void FmStage::place(visage::Frame* frame, float x, float y, float w, float h) {
	frame->setVisible(true);
	frame->setBounds(x, y, w, h);
}

void FmStage::resized() { layoutAll(); }

void FmStage::layoutAll() {
	// A LAYOUT CAN COME BEFORE ANY TICK — the reopen's set_parent lays the editor out (and a host answers its resize inside it): so it lays out what is there now.
	reseat();
	// ONE CHAIN VIEW, as a rack's h-flow chain view, at every width: the chain tabs (A..D, the rack's own bar) down the left, and beside them the oscillator in front as its chain: the source's own CARD first, then the devices after it, a
	// row of cards as tall as a lane's (what does not fit the width scrolls in the chain); the routing and master block BELOW. Nothing is hidden.
	for (visage::Frame* frame : frames_) {
		frame->setVisible(false);
	}
	for (std::unique_ptr<ChainColumn>& column : columns_) {
		if (column != nullptr) {
			column->setVisible(false);
		}
	}
	captions_.clear();
	const float w = width();
	const float h = height();
	compact_ = w < 700.0f;
	const float face = compact_ ? kCompactFace : kFace;
	for (std::unique_ptr<Knob>& knob : knobs_) {
		knob->setFaceDiameter(face);
	}
	const float rowHeight = Knob::columnHeight(face);
	const float pad = compact_ ? kCompactPad : kPad;
	const float gap = compact_ ? 6.0f : kGap;
	const float barWidth = RackTabBar::kThickness;
	const float matrixHeight = (compact_ ? 18.0f : kTitleHeight + 8.0f) + rowHeight + 8.0f; // Master, Width, Snap: one row
	matrixBounds_ = { pad, h - pad - matrixHeight, w - 2.0f * pad, matrixHeight };
	const float bodyHeight = std::max(matrixBounds_.y() - gap - pad, 0.0f);
	const float bodyX = pad + barWidth + 4.0f;
	const float bodyWidth = std::max(w - pad - bodyX, 0.0f);
	chainBounds_ = { bodyX, pad, bodyWidth, bodyHeight };
	bar_->setVisible(seated_);
	bar_->setBounds(pad, pad, barWidth, bodyHeight);
	bar_->refresh();
	if (seated_) {
		layoutChain();
		layoutMatrix(matrixBounds_);
	}
	laidSignature_ = signature();
	redraw();
}

void FmStage::layoutChain() {
	const size_t s = static_cast<size_t>(selected_);
	std::unique_ptr<ChainColumn>& column = columns_[s];
	if (column == nullptr && laneHost_[s] != nullptr && mod_ != nullptr && history_ != nullptr) {
		column = std::make_unique<ChainColumn>(*laneHost_[s], registry_, laneMod_[s], *history_, notifier_);
		column->setHorizontal(true);
		column->setFmLane(true);
		// A LANE IS A CHAIN HELD BY THE RACK, and four of them are: each its own window key (the lanes' device ids repeat), all one deep.
		DeviceNest nest = DeviceNest::under(DeviceNest {}, head_);
		nest.path = DeviceNest::under(nest, static_cast<uint32_t>(s) + 1).path;
		column->setNest(nest);
		column->setPresentedOn(presenter_);
		// ONE OSCILLATOR A LANE (the engine renders one): a lane that holds one offers and accepts no other, by the (+) or by a drop.
		column->setAdmit([host = laneHost_[s]](const device::Descriptor& d) {
			if (!fmrack::isNativeOscillator(&d)) {
				return true;
			}
			for (size_t position = 0; position < host->chainLength(); ++position) {
				const DeviceInstanceId id = host->deviceAtPosition(position);
				if (id != kNoInstance && fmrack::isNativeOscillator(host->descriptorOf(id))) {
					return false;
				}
			}
			return true;
		});
		addChild(column.get());
		tellCards(s);
	}
	if (column != nullptr) {
		column->setCardCross(kCardUnitHeight);           // a lane's card height, whatever the room
		place(column.get(), chainBounds_.x() + 2.0f, chainBounds_.y() + 2.0f, std::max(chainBounds_.width() - 4.0f, 0.0f), std::max(chainBounds_.height() - 4.0f, 0.0f));
	}
}

void FmStage::layoutMatrix(const visage::Bounds& m) {
	if (master_ == nullptr) {
		return;
	}
	const float face = compact_ ? kCompactFace : kFace;
	const float rowHeight = Knob::columnHeight(face);
	const float inner = compact_ ? kCompactPad : kPad;
	// WHOLE PIXELS, so neighbouring cells meet exactly rather than overlapping by a rounding error
	const float each = std::floor(std::min((m.width() - 2.0f * inner) / 3.0f, 3.0f * face));
	const float top = m.y() + (compact_ ? 18.0f : kTitleHeight + 8.0f);
	place(master_, m.x() + inner, top, each, rowHeight);
	place(width_, m.x() + inner + each, top, each, rowHeight);
	const float x = m.x() + inner + 2.0f * each;
	const float segHeight = 22.0f;
	const float segY = top + (face - segHeight) * 0.5f;
	place(snap_, x + 2.0f, segY, each - 4.0f, segHeight);
	captions_.push_back({ { x + 2.0f, segY, each - 4.0f, segHeight }, "Snap" });
}

Knob* FmStage::knobForTest(const std::string& key) const {
	for (size_t i = 0; i < keys_.size(); ++i) {
		if (keys_[i] == key) {
			return dynamic_cast<Knob*>(frames_[i]);
		}
	}
	return nullptr;
}

visage::Frame* FmStage::frameForTest(const std::string& key) const {
	for (size_t i = 0; i < keys_.size(); ++i) {
		if (keys_[i] == key) {
			return frames_[i];
		}
	}
	return nullptr;
}

std::vector<std::string> FmStage::visibleKeysForTest() const {
	std::vector<std::string> out;
	for (size_t i = 0; i < keys_.size(); ++i) {
		if (frames_[i]->isVisible()) {
			out.push_back(keys_[i]);
		}
	}
	return out;
}

std::vector<visage::Bounds> FmStage::visibleBoundsForTest() const {
	std::vector<visage::Bounds> out;
	for (size_t i = 0; i < keys_.size(); ++i) {
		if (frames_[i]->isVisible()) {
			out.push_back(frames_[i]->bounds());
		}
	}
	return out;
}

void FmStage::draw(visage::Canvas& canvas) {
	const auto panel = [&](const visage::Bounds& b) {
		canvas.setColor(kSurface);
		canvas.roundedRectangle(b.x(), b.y(), b.width(), b.height(), kCornerRadius);
		canvas.setColor(kLine);
		canvas.roundedRectangleBorder(b.x(), b.y(), b.width(), b.height(), kCornerRadius, 1.0f);
	};
	panel(chainBounds_);
	panel(matrixBounds_);
	const visage::Font& face = font(kKnobLabelSize);
	canvas.setColor(kMuted);
	drawTracked(canvas, upper("Mix"), face, kKnobLabelTracking, matrixBounds_.x() + (compact_ ? kCompactPad : kPad), matrixBounds_.y() + (compact_ ? 3.0f : 6.0f),
	            Knob::kLabelHeight);
	// A SEGMENTED CONTROL'S NAME, on the line under it, as a knob's caption sits under its face.
	for (const Caption& caption : captions_) {
		const std::string text = upper(caption.text.c_str());
		const float tw = trackedWidth(face, text, kKnobLabelTracking);
		drawTracked(canvas, text, face, kKnobLabelTracking, caption.under.x() + (caption.under.width() - tw) * 0.5f, caption.under.bottom() + Knob::kGap, Knob::kLabelHeight);
	}
}

} // namespace feathers::ui