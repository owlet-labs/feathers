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

#include "fx/plugin/plugin_types.h"

#include <cstdlib>
#include <memory>
#include <new>
#include <string>

namespace feathers::fx::plugin {

namespace {

struct OpsPlugin {
	std::unique_ptr<hosting::HostedPlugin> hosted;
	/// Whether the plugin file has been opened (or failed to) already: it is opened once, on the first prepare.
	bool opened = false;
	bool active = false;
	std::string error = "not prepared";

	/// OFF THE AUDIO THREAD (`prepare` is only called there): open the file on the first call, then activate.
	void prepare(double sampleRate, int maxFrames) {
		active = false;
		if (!opened) {
			opened = true;
			const char* path = std::getenv(kPathVariable);
			if (path == nullptr || *path == '\0') {
				error = std::string(kPathVariable) + " is not set";
				return;
			}
			hosting::OpenResult r = hosting::openHostedPlugin(path);
			if (r.plugin == nullptr) {
				error = r.error.empty() ? "the plugin did not open" : r.error;
				return;
			}
			hosted = std::move(r.plugin);
		}
		if (hosted == nullptr) {
			return; // already failed to open; `error` says why
		}
		if (!hosted->activate(sampleRate, maxFrames)) {
			error = "the plugin refused to activate";
			return;
		}
		active = true;
		error.clear();
	}
};

OpsPlugin& asPlugin(void* storage) { return *static_cast<OpsPlugin*>(storage); }
const OpsPlugin& asPlugin(const void* storage) { return *static_cast<const OpsPlugin*>(storage); }

} // namespace

Status statusForTest(const void* storage) {
	const OpsPlugin& s = asPlugin(storage);
	return Status { s.active, s.error };
}

const hosting::HostedPlugin* hostedForTest(const void* storage) { return asPlugin(storage).hosted.get(); }

const device::AudioOps kAudioOps {
    .stateBytes = sizeof(OpsPlugin),
    .stateAlign = alignof(OpsPlugin),
    .construct = [](void* storage) { new (storage) OpsPlugin(); },
    // DEACTIVATE AND DESTROY the plugin: the holder's thread, never the audio thread.
    .destruct =
        [](void* storage) {
	        OpsPlugin& s = asPlugin(storage);
	        if (s.hosted != nullptr) {
		        s.hosted->deactivate();
	        }
	        s.~OpsPlugin();
        },
    .prepare = [](void* storage, double sampleRate, int maxFrames) { asPlugin(storage).prepare(sampleRate, maxFrames); },
    .reset = [](void*) {},
    .setFields = [](void*, const float*, size_t) {},
    .processStereo =
        [](void* storage, float* left, float* right, int frames) {
	        OpsPlugin& s = asPlugin(storage);
	        // A REFUSED BLOCK LEAVES THE BUFFERS AS THEY ARRIVED (`HostedPlugin::processStereo`): dry.
	        if (s.active) {
		        (void)s.hosted->processStereo(left, right, frames);
	        }
        },
    .processMono = nullptr,
};

} // namespace feathers::fx::plugin
