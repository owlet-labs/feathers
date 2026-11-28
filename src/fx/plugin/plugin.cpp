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

#include "fx/plugin/plugin_body.h"

#include <cstdlib>
#include <memory>
#include <new>
#include <string>
#include <utility>
#include <vector>

namespace feathers::fx::plugin {

namespace {

struct OpsPlugin {
	std::unique_ptr<hosting::HostedPlugin> hosted;
	/// What `prepare` was last told, so a plugin opened later (by a body that arrives after it) is activated the same way.
	double rate = 0.0;
	int maxFrames = 0;
	bool prepared = false;
	bool active = false;

	/// THE SAVED BODY, once one has loaded: parsed, and kept as the exact bytes it came as. The bytes are what a save writes
	/// while the plugin it names is not running (missing, or its state refused), so a device that cannot host its plugin still
	/// returns the user's work unchanged.
	bool hasBody = false;
	Body body;
	std::vector<uint8_t> held;
	/// The plugin is loaded but refused the state the body carries: the body stays the truth until it is replaced.
	bool stateRefused = false;
	/// The body names a plugin this build cannot load. The device is a placeholder: dry, with the body kept.
	bool missing = false;
	std::string error = "not prepared";

	/// OFF THE AUDIO THREAD. Let go of the plugin: deactivate and destroy it.
	void drop() {
		if (hosted != nullptr) {
			hosted->deactivate();
			hosted.reset();
		}
		active = false;
	}

	void activateIfPrepared() {
		active = false;
		if (hosted == nullptr || !prepared) {
			return;
		}
		if (!hosted->activate(rate, maxFrames)) {
			error = "the plugin refused to activate";
			return;
		}
		active = true;
		error.clear();
	}

	/// PUT THE BODY'S SAVED STATE INTO THE LOADED PLUGIN. A plugin that refuses it keeps the body as the truth (`stateRefused`).
	void restoreBlob() {
		stateRefused = false;
		if (hasBody && !body.blob.empty() && !hosted->loadState(body.blob.data(), body.blob.size())) {
			stateRefused = true;
		}
	}

	/// OFF THE AUDIO THREAD: find the plugin and make it ready. **THE ONLY FILE EVER OPENED IS THE ONE THE ENVIRONMENT NAMES**: a saved
	/// patch must never choose which file the host loads (that would be code execution from a patch), so the path a body carries is
	/// kept for display and diagnosis and is never opened. With a body the plugin is the one it names, taken from the environment's
	/// file only if that file offers the id; without one, the first plugin in the environment's file.
	void open() {
		stateRefused = false;
		missing = false;
		const char* env = std::getenv(kPathVariable);
		const std::string envPath = env != nullptr ? env : "";
		std::string why = envPath.empty() ? std::string(kPathVariable) + " is not set" : "the plugin did not open";
		if (hasBody && body.format != kFormatClap) {
			why = "a plugin format this build cannot host (" + body.format + ")";
		}
		else if (!envPath.empty()) {
			const char* idEnv = std::getenv(kIdVariable);
			const std::string wanted = hasBody ? body.id : (idEnv != nullptr ? std::string(idEnv) : std::string {});
			hosting::OpenResult r = hosting::openHostedPlugin(envPath, wanted);
			if (r.plugin != nullptr) {
				hosted = std::move(r.plugin);
			}
			else if (!r.error.empty()) {
				why = r.error;
			}
		}
		if (hosted == nullptr) {
			missing = hasBody;
			error = hasBody ? "Plugin missing: " + body.id + " (looked in " + (envPath.empty() ? std::string(kPathVariable) + ", unset" : envPath)
			                      + ": " + why + "; saved from " + body.path + ")"
			                : why;
			return;
		}
		restoreBlob();
		activateIfPrepared();
	}

	/// OFF THE AUDIO THREAD (`prepare` is only called there).
	void prepare(double sampleRate, int frames) {
		rate = sampleRate;
		maxFrames = frames;
		prepared = true;
		if (hosted == nullptr) {
			open();
		}
		else {
			activateIfPrepared();
		}
	}

	/// TAKE A SAVED BODY (message thread, all or nothing: bytes this build cannot read leave the device as it was).
	bool load(const uint8_t* data, size_t bytes) {
		Body b;
		if (!parseBody(data, bytes, &b)) {
			return false;
		}
		held.assign(data, data + bytes);
		body = std::move(b);
		hasBody = true;
		if (hosted != nullptr && hosted->format() == body.format && hosted->pluginId() == body.id) {
			restoreBlob();
			return true;
		}
		drop();
		open();
		return true;
	}

	/// WRITE THE BODY (message thread): the running plugin's own state when it is running, the held bytes verbatim when it is not.
	bool save(const device::ByteSink& sink) {
		if (hosted != nullptr && !stateRefused) {
			Body b;
			b.format = hosted->format();
			b.id = hosted->pluginId();
			b.path = hosted->path();
			std::vector<uint8_t> bytes;
			if (!hosted->saveState(b.blob) || !encodeBody(b, &bytes)) {
				return false;
			}
			sink(bytes.data(), bytes.size());
			return true;
		}
		if (hasBody) {
			sink(held.data(), held.size());
			return true;
		}
		return true; // nothing held: an empty body
	}
};

OpsPlugin& asPlugin(void* storage) { return *static_cast<OpsPlugin*>(storage); }
const OpsPlugin& asPlugin(const void* storage) { return *static_cast<const OpsPlugin*>(storage); }

} // namespace

Status statusForTest(const void* storage) {
	const OpsPlugin& s = asPlugin(storage);
	return Status { s.active, s.missing, s.stateRefused, s.error };
}

const hosting::HostedPlugin* hostedForTest(const void* storage) { return asPlugin(storage).hosted.get(); }

const device::AudioOps kAudioOps {
    .stateBytes = sizeof(OpsPlugin),
    .stateAlign = alignof(OpsPlugin),
    .construct = [](void* storage) { new (storage) OpsPlugin(); },
    // DEACTIVATE AND DESTROY the plugin: the holder's thread, never the audio thread.
    .destruct =
        [](void* storage) {
	        asPlugin(storage).drop();
	        asPlugin(storage).~OpsPlugin();
        },
    .prepare = [](void* storage, double sampleRate, int maxFrames) { asPlugin(storage).prepare(sampleRate, maxFrames); },
    .reset = [](void*) {},
    .setFields = [](void*, const float*, size_t) {},
    .processStereo =
        [](void* storage, float* left, float* right, int frames) {
	        OpsPlugin& s = asPlugin(storage);
	        // A REFUSED BLOCK LEAVES THE BUFFERS AS THEY ARRIVED (`HostedPlugin::processStereo`): dry. So does a placeholder.
	        if (s.active) {
		        (void)s.hosted->processStereo(left, right, frames);
	        }
        },
    .processMono = nullptr,
};

const device::BodyOps kBodyOps {
    .saveState = [](const void* storage, const device::ByteSink& sink) { return const_cast<OpsPlugin*>(&asPlugin(storage))->save(sink); },
    .loadState = [](void* storage, const uint8_t* data, size_t bytes) { return asPlugin(storage).load(data, bytes); },
    .maxBodyBytes = kMaxBodyBytes,
};

} // namespace feathers::fx::plugin
