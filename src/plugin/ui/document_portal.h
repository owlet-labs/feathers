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

#pragma once

#include "plugin/ui/dbus_wire.h"

#include <map>
#include <optional>
#include <string>
#include <vector>

// THE DOCUMENTS PORTAL'S ONE QUESTION WE ASK: WHERE ON THE HOST IS THIS DOCUMENT. A sandboxed host's file chooser hands over
// `/run/user/<uid>/doc/<id>/<name>`, a path good for this session only; a patch should remember the file's own path. The
// message and its reply are pure bytes (every platform builds and tests them); the ask itself is Linux's, on the message
// thread, bounded, over the same session-bus client the file dialog uses.

namespace feathers::ui::portal {

/// `org.freedesktop.portal.Documents.GetHostPaths(as doc_ids)`.
[[nodiscard]] dbus::Message getHostPathsCall(const std::vector<std::string>& ids, uint32_t serial);
/// Its reply, `a{say}`: document id to the host's path (the byte string's trailing NUL dropped). Nothing for an error or a
/// reply of another shape.
[[nodiscard]] std::optional<std::map<std::string, std::string>> parseHostPaths(const dbus::Message& reply);
/// **THE HOST PATH OF THE PORTAL DOCUMENT AT `path`**, asked of the session bus (bounded: `kHostPathTimeoutMs` a step), or empty
/// when `path` is no portal document, or the portal does not say. MESSAGE THREAD. The `fx::sampler::HostPathMapper` the editor installs.
[[nodiscard]] std::string hostPathOf(const std::string& path);
inline constexpr int kHostPathTimeoutMs = 500;
/// `org.freedesktop.portal.Documents.Lookup(ay filename)`: the document id of a host file already exported, "" when it is not.
[[nodiscard]] dbus::Message lookupCall(const std::string& hostPath, uint32_t serial);
/// `org.freedesktop.portal.Documents.GetMountPoint()`, and its reply: the folder the documents are mounted under (the byte string's NUL dropped).
[[nodiscard]] dbus::Message getMountPointCall(uint32_t serial);
[[nodiscard]] std::optional<std::string> parseByteString(const dbus::Message& reply);
/// **THE PORTAL PATH OF A HOST FILE THIS SANDBOX WAS GIVEN** (`<mount>/<id>/<name>`), or empty when the portal does not have it. MESSAGE
/// THREAD, bounded. The `fx::sampler::DocumentPathFinder` the editor installs: a recalled pointer's road when its host path cannot be read.
[[nodiscard]] std::string documentPathOf(const std::string& hostPath);
/// INSTALL `hostPathOf` and `documentPathOf` into the sample loader (idempotent): what every sample surface calls as it is built.
void installHostPathMapper();

} // namespace feathers::ui::portal
