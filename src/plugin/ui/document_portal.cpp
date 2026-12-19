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

#include "plugin/ui/document_portal.h"

#include "fx/sampler/sample_file.h"

#if defined(__linux__)
#include "plugin/ui/file_dialog_bus.h"
#endif

namespace feathers::ui::portal {

namespace {
constexpr const char* kDocumentsName = "org.freedesktop.portal.Documents";
constexpr const char* kDocumentsPath = "/org/freedesktop/portal/documents";
} // namespace

dbus::Message getHostPathsCall(const std::vector<std::string>& ids, uint32_t serial) {
	dbus::Message m;
	m.type = dbus::Type::MethodCall;
	m.serial = serial;
	m.path = kDocumentsPath;
	m.interface = kDocumentsName;
	m.member = "GetHostPaths";
	m.destination = kDocumentsName;
	m.signature = "as";
	dbus::Writer w;
	const dbus::Writer::ArrayMark mark = w.beginArray(4);
	for (const std::string& id : ids) {
		w.string(id);
	}
	w.endArray(mark);
	m.body = w.take();
	return m;
}

std::optional<std::map<std::string, std::string>> parseHostPaths(const dbus::Message& reply) {
	if (reply.type != dbus::Type::MethodReturn || reply.signature != "a{say}") {
		return std::nullopt;
	}
	dbus::Reader r(reply);
	std::map<std::string, std::string> out;
	const size_t end = r.beginArray(8);
	while (r.ok() && r.pos() < end) {
		r.align(8);
		const std::string id = r.string();
		const size_t bytesEnd = r.beginArray(1);
		std::string path;
		while (r.ok() && r.pos() < bytesEnd) {
			path.push_back(static_cast<char>(r.byte()));
		}
		while (!path.empty() && path.back() == '\0') {
			path.pop_back();
		}
		out[id] = path;
	}
	return r.ok() ? std::optional<std::map<std::string, std::string>>(std::move(out)) : std::nullopt;
}

dbus::Message lookupCall(const std::string& hostPath, uint32_t serial) {
	dbus::Message m = getHostPathsCall({}, serial);
	m.member = "Lookup";
	m.signature = "ay";
	dbus::Writer w;
	const dbus::Writer::ArrayMark mark = w.beginArray(1);
	for (const char c : hostPath) {
		w.byte(static_cast<uint8_t>(c));
	}
	w.byte(0); // a filename is a NUL-terminated byte string
	w.endArray(mark);
	m.body = w.take();
	return m;
}

dbus::Message getMountPointCall(uint32_t serial) {
	dbus::Message m = getHostPathsCall({}, serial);
	m.member = "GetMountPoint";
	m.signature.clear();
	m.body.clear();
	return m;
}

std::optional<std::string> parseByteString(const dbus::Message& reply) {
	if (reply.type != dbus::Type::MethodReturn || reply.signature != "ay") {
		return std::nullopt;
	}
	dbus::Reader r(reply);
	const size_t end = r.beginArray(1);
	std::string out;
	while (r.ok() && r.pos() < end) {
		out.push_back(static_cast<char>(r.byte()));
	}
	while (!out.empty() && out.back() == '\0') {
		out.pop_back();
	}
	return r.ok() ? std::optional<std::string>(std::move(out)) : std::nullopt;
}

std::string hostPathOf(const std::string& path) {
	const std::optional<std::string> id = fx::sampler::documentPortalId(path);
	if (!id.has_value()) {
		return {};
	}
#if defined(__linux__)
	BusConnection bus;
	bool connected = false;
	for (const BusAddress& address : sessionBusAddresses()) {
		if (bus.connect(address)) {
			connected = true;
			break;
		}
	}
	if (!connected || !bus.authenticate(-1, kHostPathTimeoutMs) || bus.hello(-1, kHostPathTimeoutMs).empty()) {
		return {};
	}
	const std::optional<dbus::Message> reply = bus.call(getHostPathsCall({ *id }, 0), -1, kHostPathTimeoutMs);
	if (!reply.has_value()) {
		return {};
	}
	const auto paths = parseHostPaths(*reply);
	if (!paths.has_value()) {
		return {};
	}
	const auto at = paths->find(*id);
	return at != paths->end() ? at->second : std::string {};
#else
	return {};
#endif
}

std::string documentPathOf(const std::string& hostPath) {
#if defined(__linux__)
	if (hostPath.empty() || hostPath.front() != '/') {
		return {};
	}
	BusConnection bus;
	bool connected = false;
	for (const BusAddress& address : sessionBusAddresses()) {
		if (bus.connect(address)) {
			connected = true;
			break;
		}
	}
	if (!connected || !bus.authenticate(-1, kHostPathTimeoutMs) || bus.hello(-1, kHostPathTimeoutMs).empty()) {
		return {};
	}
	const std::optional<dbus::Message> found = bus.call(lookupCall(hostPath, 0), -1, kHostPathTimeoutMs);
	const std::optional<std::string> id = found.has_value() ? parseString(*found) : std::nullopt;
	if (!id.has_value() || id->empty()) {
		return {}; // not exported to this sandbox
	}
	const std::optional<dbus::Message> mounted = bus.call(getMountPointCall(0), -1, kHostPathTimeoutMs);
	const std::optional<std::string> mount = mounted.has_value() ? parseByteString(*mounted) : std::nullopt;
	if (!mount.has_value() || mount->empty()) {
		return {};
	}
	const size_t slash = hostPath.find_last_of('/');
	return *mount + "/" + *id + "/" + hostPath.substr(slash + 1);
#else
	(void)hostPath;
	return {};
#endif
}

void installHostPathMapper() {
	fx::sampler::setHostPathMapper(&hostPathOf);
	fx::sampler::setDocumentPathFinder(&documentPathOf);
}

} // namespace feathers::ui::portal
