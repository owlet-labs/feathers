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

// SCENES, EDITING: WHERE A HAND'S EDIT OF A CONTROL GOES. Every host that shows a device's controls (the plugin's bridge, a nested rack's bridge) asks
// the same few questions, so they are answered here once, in terms of a `SceneOwner` (what the writer takes) and the gate's sound context
// (`device::OuterGate::soundEdit`, which names the sound an edit goes to):
//   - with two or more live sounds, a control the writer takes per sound has its offset written for that sound and the base left alone;
//   - with one live sound, or no sound named, or a control the writer does not take (out of reach, bound to a DAW slot, the Plugin device, shared
//     by flag or by default), the edit writes the base as it always did, and the control reads as shared.
// Message thread only.

#include "device/registry.h"
#include "rack/scene_log.h"
#include "rack/scene_owner.h"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>

namespace feathers::rack {

/// WHAT A HOST ANSWERS WITH: the owner of its table and the gate's reader of the sound an edit goes to. Either may be null (nothing per sound here).
struct SceneEditSite {
	SceneOwner* owner = nullptr;
	const void* soundHost = nullptr;
	bool (*soundEdit)(const void*, device::SoundEdit*) = nullptr;
};

/// THE SOUND AN EDIT GOES TO NOW: named, in range, and more than one sound HELD in the stack (switched on; a solo or the puck does not change that). Otherwise an edit writes the base.
[[nodiscard]] inline std::optional<device::SoundEdit> editedSound(const SceneEditSite& site) {
	device::SoundEdit edit;
	if (!scenesOn() || site.soundEdit == nullptr || !site.soundEdit(site.soundHost, &edit) || edit.sound >= kSceneCount || edit.liveCount < 2) {
		return std::nullopt;
	}
	return edit;
}

struct SceneControlState {
	bool capable = false;  ///< a flag may be set on it: "per sound" can be offered
	bool perSound = false; ///< an edit with two live sounds is per sound
};

[[nodiscard]] inline SceneControlState sceneStateOf(const SceneEditSite& site, const device::Descriptor* desc, DeviceInstanceId device, size_t control) {
	SceneControlState out;
	if (!scenesOn() || site.owner == nullptr || desc == nullptr || control >= desc->params.size() || desc->params[control].key == nullptr) {
		return out;
	}
	out.capable = site.owner->capable(device, desc->params[control].key);
	out.perSound = out.capable && site.owner->perSound(device, desc->params[control].key);
	return out;
}

/// THE SOUND AN EDIT OF THIS CONTROL GOES TO NOW (none: it writes the base).
[[nodiscard]] inline std::optional<uint32_t> editSoundFor(const SceneEditSite& site, const device::Descriptor* desc, DeviceInstanceId device, size_t control) {
	if (sceneRecording(site.soundHost)) {
		return std::nullopt; // a recorded turn writes the base
	}
	const std::optional<device::SoundEdit> sound = editedSound(site);
	if (!sound.has_value() || !sceneStateOf(site, desc, device, control).perSound) {
		return std::nullopt;
	}
	return sound->sound;
}

/// THE OPEN GESTURE'S LATCH FOR THIS CONTROL, if one is open (null: a one-shot write decides for itself).
[[nodiscard]] inline SceneOwner::Latch* openLatch(const SceneEditSite& site, const device::Descriptor* desc, DeviceInstanceId device, size_t control) {
	if (site.owner == nullptr || desc == nullptr || control >= desc->params.size() || desc->params[control].key == nullptr) {
		return nullptr;
	}
	return site.owner->latchFor(device, desc->params[control].key);
}

/// WHETHER AN EDIT OF THIS CONTROL CAN BE HEARD: true unless it goes to a sound the host judges inaudible (off, or at no weight). A hint only.
[[nodiscard]] inline bool editSoundAudible(const SceneEditSite& site, const device::Descriptor* desc, DeviceInstanceId device, size_t control) {
	const std::optional<device::SoundEdit> sound = editedSound(site);
	return !sound.has_value() || !sceneStateOf(site, desc, device, control).perSound || sound->audible;
}

/// WRITE `value` AS SOUND `sound`'S OFFSET, whatever sound is named now and however many are live (an undo's write). False for a control the writer
/// no longer takes per sound.
[[nodiscard]] inline bool writeSceneOffset(const SceneEditSite& site, const device::Descriptor* desc, DeviceInstanceId device, size_t control,
                                           float value, float base, uint32_t sound) {
	if (!sceneStateOf(site, desc, device, control).perSound) {
		return false;
	}
	return site.owner->setFromHand(device, desc->params[control].key, sound, value, base, device::routeSpanOf(desc->params[control]));
}

/// THE EDIT, ROUTED: true when `value` (the hand's, in the control's own units) was written as the named sound's offset from `base`.
[[nodiscard]] inline bool routeSceneEdit(const SceneEditSite& site, const device::Descriptor* desc, DeviceInstanceId device, size_t control,
                                         float value, float base) {
	if (!scenesOn()) {
		return false;
	}
	if (SceneOwner::Latch* latch = openLatch(site, desc, device, control)) {
		// THE DESTINATION WAS DECIDED AT THE GESTURE'S BEGIN and holds to its end, whatever the solo, the stack or the selection does meanwhile.
		++latch->writes;
		if (latch->mode != SceneOwner::Mode::Offset) {
			return false;
		}
		return site.owner->setFromHand(device, desc->params[control].key, latch->sound, value, base, device::routeSpanOf(desc->params[control]));
	}
	// A WRITE WITH NO GESTURE READS THE FLAG AT THE WRITE: recording, it is the base (`recordedBaseWrite` lands it so the selected sound shows the hand's value).
	if (sceneRecording(site.soundHost)) {
		return false;
	}
	const std::optional<device::SoundEdit> sound = editedSound(site);
	if (!sound.has_value() || !sceneStateOf(site, desc, device, control).perSound) {
		return false;
	}
	const double span = device::routeSpanOf(desc->params[control]);
	return site.owner->setFromHand(device, desc->params[control].key, sound->sound, value, base, span);
}

/// **THE BASE A RECORDED TURN WRITES SO THAT THE SELECTED SOUND SHOWS THE HAND'S VALUE** (the DAW records the base; every sound follows from its own offset).
/// A gesture latched to `RecordBase` uses the sound it began on; a write with no gesture asks the host now (recording, two sounds held, a control that is per
/// sound). Anything else writes `value` as it is. The BASE is clamped to the control's range and the offset is never rewritten: where the clamp bites the sound
/// sits at its limit, `Latch::pinned` says so and `Latch::limit` is what it shows.
[[nodiscard]] inline float recordedBaseWrite(const SceneEditSite& site, const device::Descriptor* desc, DeviceInstanceId device, size_t control, float value) {
	if (!scenesOn() || site.owner == nullptr || desc == nullptr || control >= desc->params.size() || desc->params[control].key == nullptr || site.owner->table() == nullptr) {
		return value;
	}
	SceneOwner::Latch* latch = openLatch(site, desc, device, control);
	std::optional<uint32_t> sound;
	if (latch != nullptr) {
		if (latch->mode == SceneOwner::Mode::RecordBase) {
			sound = latch->sound;
		}
	}
	else if (sceneRecording(site.soundHost)) {
		if (const std::optional<device::SoundEdit> edited = editedSound(site); edited.has_value() && sceneStateOf(site, desc, device, control).perSound) {
			sound = edited->sound;
		}
	}
	if (!sound.has_value()) {
		return value;
	}
	const device::ParamDesc& p = desc->params[control];
	const double offset = static_cast<double>(site.owner->table()->offsetOf(device, p.key, *sound)) * device::routeSpanOf(p);
	const double wanted = static_cast<double>(value) - offset;
	const double base = std::clamp(wanted, p.min, p.max);
	if (latch != nullptr) {
		latch->pinned = wanted != base;
		latch->limit = std::clamp(base + offset, p.min, p.max);
	}
	return static_cast<float>(base);
}

[[nodiscard]] inline const char* sceneModeWord(SceneOwner::Mode mode) noexcept {
	return mode == SceneOwner::Mode::Offset ? "offset" : mode == SceneOwner::Mode::RecordBase ? "record-base" : "base";
}

/// **THE LOG LINE OF A GESTURE'S BEGIN** (pure): `scene-begin device=<tag> control=<key> sound=<n> held=<n> to=<offset|record-base|base> why=<reason> rec=<0|1>`.
[[nodiscard]] inline std::string sceneBeginLogLine(const SceneOwner::Latch& latch, std::string_view deviceName) {
	return "scene-begin device=" + std::string(deviceName) + " control=" + latch.key + " sound=" + std::to_string(latch.sound + 1) + " held=" + std::to_string(latch.held)
	       + " to=" + sceneModeWord(latch.mode) + " why=" + SceneOwner::whyName(latch.why) + " rec=" + (latch.recording ? "1" : "0");
}

/// **THE LOG LINE OF ONE FINISHED GESTURE** (pure): `scene-edit device=<tag> control=<key> sound=<n> held=<n> to=<offset|record-base|base> why=<reason> rec=<0|1>
/// seat=<state> winner=<n> weight=<w> pinned=<0|1> writes=<n>`. `winner` is the sound with the most weight at the begin and `weight` the edited sound's share.
[[nodiscard]] inline std::string sceneGestureLogLine(const SceneOwner::Latch& latch, std::string_view deviceName) {
	char weight[24];
	std::snprintf(weight, sizeof weight, "%.3f", latch.weight);
	return "scene-edit device=" + std::string(deviceName) + " control=" + latch.key + " sound=" + std::to_string(latch.sound + 1) + " held="
	       + std::to_string(latch.held) + " to=" + sceneModeWord(latch.mode) + " why=" + SceneOwner::whyName(latch.why) + " rec=" + (latch.recording ? "1" : "0") + " seat=" + latch.seat
	       + " winner=" + std::to_string(latch.winner + 1) + " weight=" + weight + " pinned=" + (latch.pinned ? "1" : "0") + " writes=" + std::to_string(latch.writes);
}

/// **A GESTURE'S BEGIN THAT DECIDED NOTHING** (pure): `scene-begin-skipped device=<tag> control=<key> why=<owner-unbound|no-gate|macro-bound>`. No latch is opened, so no
/// end line follows; the write goes the base road as it always did.
[[nodiscard]] inline std::string sceneSkippedLogLine(std::string_view deviceName, std::string_view key, std::string_view why) {
	return "scene-begin-skipped device=" + std::string(deviceName) + " control=" + std::string(key) + " why=" + std::string(why);
}

/// What `beginSceneGesture` decided: the sound a per-sound gesture's writes go to (the undo record's), and whether the gesture is a recorded one (the base, so the
/// caller records the BASE before and after, not what the knob shows).
struct SceneGestureBegin {
	std::optional<uint32_t> sound;
	bool recordsBase = false;
};

/// **A GESTURE BEGINS: DECIDE WHERE ITS WRITES GO, ONCE.** Per sound (the named sound's offset), recorded (the base, the selected sound shown), or the base.
/// `Latch::why` says why a write is not per sound. A `scene-begin` line says what was decided.
[[nodiscard]] inline SceneGestureBegin beginSceneGesture(const SceneEditSite& site, const device::Descriptor* desc, DeviceInstanceId device, size_t control) {
	if (!scenesOn() || site.owner == nullptr || desc == nullptr || control >= desc->params.size() || desc->params[control].key == nullptr) {
		return {};
	}
	if (!site.owner->bound()) {
		site.owner->sayGesture(sceneSkippedLogLine(desc->traits.tag != nullptr ? desc->traits.tag : "?", desc->params[control].key, "owner-unbound"));
		return {};
	}
	const char* key = desc->params[control].key;
	device::SoundEdit edit;
	const bool named = site.soundEdit != nullptr && site.soundEdit(site.soundHost, &edit) && edit.sound < kSceneCount;
	SceneOwner::Latch latch;
	latch.device = device;
	latch.key = key;
	latch.sound = named ? edit.sound : 0;
	latch.held = named ? edit.liveCount : 0;
	latch.why = site.owner->whyNot(device, key, named, latch.held);
	// THE RECORDING FLAG IS READ HERE, ONCE: set, a turn is the DAW's to record (the base, with the host's Begin, values and End, as a Shared control sends) and
	// moves every sound; clear, it is the selected sound's offset and the host is told nothing. Nothing is sticky: the next gesture reads it afresh.
	latch.recording = sceneRecording(site.soundHost);
	if (latch.why == SceneOwner::Why::Ok && latch.recording) {
		latch.why = SceneOwner::Why::Recording;
	}
	std::snprintf(latch.seat, sizeof latch.seat, "%s", site.owner->seatName(device, key));
	latch.mode = latch.why == SceneOwner::Why::Ok ? SceneOwner::Mode::Offset
	             : latch.why == SceneOwner::Why::Recording ? SceneOwner::Mode::RecordBase
	                                                       : SceneOwner::Mode::Base;
	double weight = 0.0;
	uint32_t winner = 0;
	if (named && sceneWeightsOf(site.soundHost, latch.sound, &weight, &winner)) {
		latch.weight = weight;
		latch.winner = winner;
	}
	SceneGestureBegin out;
	out.sound = latch.mode == SceneOwner::Mode::Offset ? std::optional<uint32_t> { latch.sound } : std::nullopt;
	out.recordsBase = latch.mode == SceneOwner::Mode::RecordBase;
	site.owner->sayGesture(sceneBeginLogLine(latch, desc->traits.tag != nullptr ? desc->traits.tag : "?"));
	site.owner->beginLatch(std::move(latch));
	return out;
}

/// A GESTURE ENDS: close the latch and say what it did (main thread, one line per gesture that wrote).
inline void endSceneGesture(const SceneEditSite& site, const device::Descriptor* desc, DeviceInstanceId device, size_t control) {
	if (openLatch(site, desc, device, control) == nullptr) {
		return;
	}
	const SceneOwner::Latch latch = site.owner->endLatch();
	if (latch.writes > 0) {
		site.owner->sayGesture(sceneGestureLogLine(latch, desc->traits.tag != nullptr ? desc->traits.tag : "?"));
	}
}

/// WHAT THE CONTROL SHOWS: the base, or the named sound's value (base + its offset, landed as the engine lands it) when an edit would go there.
[[nodiscard]] inline float sceneShown(const SceneEditSite& site, const device::Descriptor* desc, DeviceInstanceId device, size_t control, float base) {
	// A GESTURE IN PROGRESS SHOWS WHAT ITS LATCH WRITES: the sound's value (base + its offset) or the base, whatever the selection does meanwhile. (The recording flag changes nothing shown.)
	std::optional<uint32_t> shownSound;
	if (const SceneOwner::Latch* latch = openLatch(site, desc, device, control)) {
		if (latch->mode == SceneOwner::Mode::Offset || latch->mode == SceneOwner::Mode::RecordBase) {
			shownSound = latch->sound;
		}
	}
	else if (const std::optional<device::SoundEdit> sound = editedSound(site); sound.has_value() && sceneStateOf(site, desc, device, control).perSound) {
		shownSound = sound->sound;
	}
	if (!shownSound.has_value() || site.owner->table() == nullptr) {
		return base;
	}
	const device::ParamDesc& p = desc->params[control];
	const double offset = static_cast<double>(site.owner->table()->offsetOf(device, p.key, *shownSound));
	if (offset == 0.0) {
		return base;
	}
	return static_cast<float>(device::withRouteOffset(p, static_cast<double>(base), offset * device::routeSpanOf(p)));
}

} // namespace feathers::rack
