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

#include <memory>
#include <string>

// THE SEAM BETWEEN A DEVICE AND A PLUGIN LOADED FROM OUTSIDE. The rack device that hosts a third-party plugin
// talks to this interface and to nothing of any plugin format: CLAP is its first implementation
// (`clap_guest.h`), and another format is a new class behind `openHostedPlugin`, with the device untouched.
//
// THREADS, WHICH THE CALLER MUST KEEP: `activate`, `deactivate` and destruction are made off the audio thread
// (the message thread, or a test's main thread); `processStereo` is the audio thread's and allocates nothing.

namespace feathers::hosting {

class HostedPlugin {
public:
	virtual ~HostedPlugin() = default;

	/// MAKE THE PLUGIN READY FOR AUDIO at `sampleRate`, with no call longer than `maxFrames`. Off the audio thread. A
	/// plugin already active is deactivated first. False leaves it inactive, and `processStereo` then refuses.
	virtual bool activate(double sampleRate, int maxFrames) = 0;

	/// STOP IT. Off the audio thread; harmless when not active.
	virtual void deactivate() = 0;

	/// ONE STEREO BLOCK, IN PLACE. True: `left` and `right` now hold the plugin's output. False: the plugin did not
	/// produce output and BOTH BUFFERS ARE EXACTLY AS THEY ARRIVED, so a caller that ignores the answer passes the
	/// signal dry. No allocation.
	virtual bool processStereo(float* left, float* right, int frames) = 0;
};

/// THE OUTCOME OF OPENING A PLUGIN FILE: the plugin, or why not. Off the audio thread.
struct OpenResult {
	std::unique_ptr<HostedPlugin> plugin;
	std::string error;
};

/// OPEN THE FIRST PLUGIN IN THE FILE AT `path`, whatever format the file is (CLAP is the one so far). The plugin
/// is created and initialised but not active.
[[nodiscard]] OpenResult openHostedPlugin(const std::string& path);

} // namespace feathers::hosting
