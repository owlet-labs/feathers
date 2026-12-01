/*
 * Copyright © 2026 Owlet Records
 *
 * This file is part of Feathers.
 *
 * Feathers is free software: you can redistribute it and/or modify it under the terms of the GNU
 * General Public License as published by the Free Software Foundation, either version 3 of the
 * License, or (at your option) any later version.
 *
 * Feathers is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without
 * even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with Feathers. If not,
 * see <https://www.gnu.org/licenses/>.
 */
#pragma once

#include "device/registry.h"
#include "hosting/declared.h"

#include <cstdint>
#include <string>
#include <vector>

// **A DEVICE OF ITS OWN FOR A PLUGIN THAT DECLARES ITSELF** (the opt-in's level 3): its own tag, its declared controls and sources, found again from what a
// patch saved beside it, before any plugin is looked for. What it keeps is in its body: which plugin (a file's path only to show, never opened), the
// declaration as it was, and the plugin's own state. **THE BODY IS PATCH DATA**: its declaration passes the same admission as a live one, and one that does
// not leaves the tag unknown, so the device stands in its place and saves back out as it came.
//
// THE DEVICE RUNS AS THE PLUGIN DEVICE DOES (`plugin.cpp`, whose ops it carries): its controls are the declared ones, in the device's own fields.

namespace feathers::fx::plugin::declared {

struct Body {
	std::string pluginId;
	std::string name;
	/// Where the plugin was found, to say so; never a road to load it by.
	std::string path;
	hosting::Declaration said;
	std::vector<uint8_t> state;
};

/// THE BODY'S BYTES, false when it would be more than a body may be; and back, false unless the bytes are exactly one body.
[[nodiscard]] bool encodeBody(const Body& body, std::vector<uint8_t>* out);
[[nodiscard]] bool parseBody(const uint8_t* data, size_t bytes, Body* out);

/// THE DEVICE A SAVED BODY DESCRIBES, made known under `tag` if it is not yet: null, with the reason, when the body cannot be read, its declaration is
/// refused, `tag` is not its plugin's, or another plugin holds the tag. The first declaration a tag is known by stands. MESSAGE THREAD.
const device::Descriptor* learn(const char* tag, const uint8_t* data, size_t bytes, std::string* why = nullptr);
/// THE DEVICE KNOWN UNDER `tag`, or null. Takes no lock and allocates nothing: any thread.
[[nodiscard]] const device::Descriptor* find(const char* tag) noexcept;
/// What a descriptor of ours is made of; null for any other descriptor.
[[nodiscard]] const hosting::DeclaredShape* shapeOfDescriptor(const device::Descriptor* descriptor) noexcept;
/// What the device known for this plugin is made of, or null.
[[nodiscard]] const hosting::DeclaredShape* shapeOf(const std::string& pluginId) noexcept;
/// A number that names this making of a descriptor and no other (0 for one that is not ours): what a cache keys on.
[[nodiscard]] uint64_t serialOf(const device::Descriptor* descriptor) noexcept;
/// TEST ONLY — forget what is known, as a fresh process would. Descriptors already handed out stay whole.
void forgetAllForTest();

/// **HOW A PICKED PLUGIN ARRIVES**: for one that declares itself in a way a host takes, the tag of its own device (made known here) and the body to add it
/// with; for any other, an empty tag, and the caller adds the Plugin device. What a file declares is read from it once and remembered while the file's size
/// and time stand (an optimisation only: loading never needs it). MESSAGE THREAD: it may open the plugin.
[[nodiscard]] std::string arrivalFor(const std::string& pluginId, const std::string& name, const std::string& path, std::vector<uint8_t>* body);

// WHAT THE PLUGIN DEVICE GIVES A DECLARED ONE (`plugin.cpp`).
/// The declaration the plugin `pluginId` of the file at `path` makes now; false when the file will not open it or it declares nothing readable.
[[nodiscard]] bool declarationIn(const std::string& path, const std::string& pluginId, hosting::Declaration* out);
/// THE DECLARATION THE PLUGIN MAKES NOW, read from a file this machine offers it in (never a path a patch names); false when it is not here, third-party
/// plugins are off, or it declares nothing readable. MESSAGE THREAD: it opens the plugin and closes it.
[[nodiscard]] bool liveDeclarationOf(const std::string& pluginId, hosting::Declaration* out);
[[nodiscard]] const device::AudioOps& declaredAudioOps();
[[nodiscard]] const device::ModOps& declaredModOps();
[[nodiscard]] const device::BodyOps& declaredBodyOps();

} // namespace feathers::fx::plugin::declared
