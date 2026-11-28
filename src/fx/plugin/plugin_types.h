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

#include "device/device.h"
#include "device/registry.h"
#include "hosting/hosted_plugin.h"

#include <string_view>

// PLUGIN — A THIRD-PARTY PLUGIN HOSTED AS A RACK DEVICE (first milestone). It loads the plugin file named by the
// environment variable `FEATHERS_GUEST_PATH`, takes the first plugin in it (or the one `FEATHERS_GUEST_ID` names), and passes the stereo signal through it.
// It has no parameters, no window and no stored state yet.
//
// IT TALKS TO `hosting::HostedPlugin` AND TO NOTHING OF ANY PLUGIN FORMAT, so a second format is a new class behind
// `hosting::openHostedPlugin` with this device untouched.
//
// WHERE EACH STEP RUNS: the file is opened, and the plugin created and ACTIVATED, in `AudioOps::prepare` (the engine
// calls it off the audio thread, in provisioning and in every re-prepare); it is deactivated and destroyed in
// `destruct`, which also never runs on the audio thread. `processStereo` only forwards the block.
//
// A MISSING OR FAILING PLUGIN PASSES THE SIGNAL THROUGH DRY: an unset variable, a file that will not load, a plugin
// that refuses to activate or that refuses a block all leave the buffers as they arrived, and `statusForTest` says why.
//
// NOT OFFERED IN ANY ADD MENU (`device::unlistedInAddMenus`): with the variable unset it does nothing, and a control
// that does nothing is not offered. It is reached by a patch that names it, or by a test.

namespace feathers::fx::plugin {

inline constexpr const char* kPathVariable = "FEATHERS_GUEST_PATH";

/// WHICH PLUGIN OF THAT FILE, by its CLAP id, when a file holds several. Unset takes the first; an id the file does not offer leaves the
/// device dry with the reason. A saved body's own id wins over it (a patch names its plugin; the environment names the file).
inline constexpr const char* kIdVariable = "FEATHERS_GUEST_ID";

/// THE FORMAT A BODY NAMES FOR A CLAP PLUGIN.
inline constexpr const char* kFormatClap = "clap";

inline constexpr const char* kTags[] = { "utility", "fx" };

inline constexpr device::Traits kTraits {
	.tag = "plugin",
	.name = "Plugin",
	.hasCard = false,
	.hasExpanded = false,
	.perVoiceControl = -1,
	.tags = kTags,
};

extern const device::AudioOps kAudioOps;
extern const device::BodyOps kBodyOps;

/// TEST ONLY — what the device made of its plugin.
struct Status {
	/// A plugin is loaded and active.
	bool active = false;
	/// The body names a plugin that could not be loaded: the device is a placeholder (dry), its body kept as it was.
	bool missing = false;
	/// The plugin loaded but refused the state its body carries.
	bool stateRefused = false;
	/// Why not, when it is not: empty while active.
	std::string_view error;
};
[[nodiscard]] Status statusForTest(const void* storage);

/// TEST ONLY — the loaded plugin (null when there is none), for a test that knows its format and reads a probe's counts.
[[nodiscard]] const hosting::HostedPlugin* hostedForTest(const void* storage);

inline constexpr device::Descriptor kDescriptor {
	.traits = kTraits,
	.params = {},
	.outputs = {},
	.audio = &kAudioOps,
	// THE BODY: which plugin, where from, and what it saved (plugin_body.h).
	.body = &kBodyOps,
	.category = device::Category::Utility,
};

} // namespace feathers::fx::plugin
