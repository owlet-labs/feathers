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
#include "rack/scene_owner.h"

#include <cstddef>
#include <optional>

namespace feathers::rack {

/// WHAT A HOST ANSWERS WITH: the owner of its table and the gate's reader of the sound an edit goes to. Either may be null (nothing per sound here).
struct SceneEditSite {
	SceneOwner* owner = nullptr;
	const void* soundHost = nullptr;
	bool (*soundEdit)(const void*, device::SoundEdit*) = nullptr;
};

/// **WHETHER A DAW SLOT DRIVES A CONTROL, ASKED OF THE POOL AT WRITE TIME** (never of a mirror that a service beat refreshes, which leaves a gap): the
/// slot is Pinned ("Expose to host") or Anchored (the host wrote to it). A Default or Recent slot is a recyclable seat a touch or the defaults filled,
/// which drives nothing until the host writes (and then it is Anchored), so it does not make a control shared.
[[nodiscard]] inline bool slotDrivesControl(const device::HostSlotStatus& status) noexcept {
	return status.state == device::HostSlotStatus::State::Pinned || status.state == device::HostSlotStatus::State::Anchored;
}

/// THE SOUND AN EDIT GOES TO NOW: named, in range, and more than one sound live. Otherwise an edit writes the base.
[[nodiscard]] inline std::optional<device::SoundEdit> editedSound(const SceneEditSite& site) {
	device::SoundEdit edit;
	if (site.soundEdit == nullptr || !site.soundEdit(site.soundHost, &edit) || edit.sound >= kSceneCount || edit.liveCount < 2) {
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
	if (site.owner == nullptr || desc == nullptr || control >= desc->params.size() || desc->params[control].key == nullptr) {
		return out;
	}
	out.capable = site.owner->capable(device, desc->params[control].key);
	out.perSound = out.capable && site.owner->perSound(device, desc->params[control].key);
	return out;
}

/// THE SOUND AN EDIT OF THIS CONTROL GOES TO NOW (none: it writes the base).
[[nodiscard]] inline std::optional<uint32_t> editSoundFor(const SceneEditSite& site, const device::Descriptor* desc, DeviceInstanceId device, size_t control) {
	const std::optional<device::SoundEdit> sound = editedSound(site);
	if (!sound.has_value() || !sceneStateOf(site, desc, device, control).perSound) {
		return std::nullopt;
	}
	return sound->sound;
}

/// **A CONTROL A DAW SLOT DRIVES THAT STILL HOLDS OFFSETS: WHAT THE HAND SEES AND WRITES.** Becoming DAW-bound changes only where an edit goes (to the base).
/// The offsets already held are kept and keep blending, so nothing steps when a slot is pinned, anchored or unpinned; while bound the control shows
/// base + the edited sound's offset (what the engine plays for that sound), and a hand's value `v` writes the base `v - offset`. THE DAW'S OWN VALUE AND THE
/// KNOB'S MAY THEREFORE DIFFER BY THAT OFFSET. Zero for any other control (per sound as usual, shared, or no sound named).
[[nodiscard]] inline double boundOffsetUnits(const SceneEditSite& site, const device::Descriptor* desc, DeviceInstanceId device, size_t control) {
	if (site.owner == nullptr || desc == nullptr || control >= desc->params.size() || desc->params[control].key == nullptr || site.soundEdit == nullptr) {
		return 0.0;
	}
	device::SoundEdit edit;
	if (!site.soundEdit(site.soundHost, &edit) || edit.sound >= kSceneCount || edit.liveCount < 2) {
		return 0.0;
	}
	const device::ParamDesc& p = desc->params[control];
	if (!site.owner->heldWhileBound(device, p.key) || site.owner->table() == nullptr) {
		return 0.0;
	}
	return static_cast<double>(site.owner->table()->offsetOf(device, p.key, edit.sound)) * device::routeSpanOf(p);
}

/// The base a hand's value writes for a control the DAW drives and that still holds offsets: the value less the edited sound's offset (identity otherwise).
[[nodiscard]] inline float boundBaseWrite(const SceneEditSite& site, const device::Descriptor* desc, DeviceInstanceId device, size_t control, float value) {
	const double offset = boundOffsetUnits(site, desc, device, control);
	return offset == 0.0 ? value : static_cast<float>(static_cast<double>(value) - offset);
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
	const std::optional<device::SoundEdit> sound = editedSound(site);
	if (!sound.has_value() || !sceneStateOf(site, desc, device, control).perSound) {
		return false;
	}
	const double span = device::routeSpanOf(desc->params[control]);
	return site.owner->setFromHand(device, desc->params[control].key, sound->sound, value, base, span);
}

/// WHAT THE CONTROL SHOWS: the base, or the named sound's value (base + its offset, landed as the engine lands it) when an edit would go there.
[[nodiscard]] inline float sceneShown(const SceneEditSite& site, const device::Descriptor* desc, DeviceInstanceId device, size_t control, float base) {
	const std::optional<device::SoundEdit> sound = editedSound(site);
	if (const double held = boundOffsetUnits(site, desc, device, control); held != 0.0) {
		return static_cast<float>(device::withRouteOffset(desc->params[control], static_cast<double>(base), held)); // the DAW drives the base; the offset still blends
	}
	if (!sound.has_value() || !sceneStateOf(site, desc, device, control).perSound || site.owner->table() == nullptr) {
		return base;
	}
	const device::ParamDesc& p = desc->params[control];
	const double offset = static_cast<double>(site.owner->table()->offsetOf(device, p.key, sound->sound));
	if (offset == 0.0) {
		return base;
	}
	return static_cast<float>(device::withRouteOffset(p, static_cast<double>(base), offset * device::routeSpanOf(p)));
}

} // namespace feathers::rack
