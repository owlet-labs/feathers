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

#include "hosting/vst3_scanner.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <string>

#include "hosting/vst3_guest.h"
#include "hosting/vst3_module.h"

namespace feathers::hosting {

namespace fs = std::filesystem;

namespace {

std::string utf8Of(const fs::path& p) {
	const auto u = p.u8string();
	return std::string(u.begin(), u.end());
}

std::string lower(std::string s) {
	std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	return s;
}

std::vector<std::string> splitOn(const std::string& s, char sep) {
	std::vector<std::string> out;
	size_t from = 0;
	while (from <= s.size()) {
		const size_t at = s.find(sep, from);
		out.push_back(s.substr(from, at == std::string::npos ? std::string::npos : at - from));
		if (at == std::string::npos) {
			break;
		}
		from = at + 1;
	}
	return out;
}

class Vst3Scanner final : public FileScanner {
public:
	bool scan(const std::string& path, std::vector<PluginInfo>* out, std::string* error) override {
		Vst3BundleInfo bundle;
		std::string why;
		if (!scanVst3Bundle(path, &bundle, &why)) {
			*error = "cannot open: " + why;
			return false;
		}
		bool any = false;
		for (const Vst3ClassInfo& c : bundle.classes) {
			if (!c.isAudioModule() || c.classId.empty()) {
				continue; // the controller class, and anything else a factory lists, is not a plugin to offer
			}
			PluginInfo info;
			info.id = c.classId;
			info.name = c.name.empty() ? c.classId : c.name;
			info.vendor = c.vendor.empty() ? bundle.vendor : c.vendor;
			info.features = vst3HostedFeatures(c.subCategories);
			info.path = path;
			out->push_back(std::move(info));
			any = true;
		}
		if (!any) {
			*error = "the file offers no audio module";
			return false;
		}
		return true;
	}
};

} // namespace

std::unique_ptr<FileScanner> makeVst3Scanner() { return std::make_unique<Vst3Scanner>(); }

std::vector<std::string> vst3HostedFeatures(const std::string& subCategories) {
	constexpr bool kGuestTakesNotes = false; // Vst3Guest::takesNotes / queueNote come with the instrument stage
	std::vector<std::string> out = vst3Features(subCategories);
	if (!kGuestTakesNotes) {
		out.erase(std::remove(out.begin(), out.end(), std::string("instrument")), out.end());
	}
	return out;
}

std::vector<std::string> vst3Features(const std::string& subCategories) {
	std::vector<std::string> out;
	auto add = [&out](const std::string& f) {
		if (std::find(out.begin(), out.end(), f) == out.end()) {
			out.push_back(f);
		}
	};
	for (const std::string& raw : splitOn(subCategories, '|')) {
		const std::string t = lower(raw);
		if (t == "fx") {
			add("audio-effect");
		}
		else if (t == "instrument") {
			add("instrument");
		}
		else if (!t.empty()) {
			add(t); // "reverb", "synth", "analyzer": kept, and read by nothing that decides support
		}
	}
	return out;
}

std::vector<fs::path> vst3SearchPaths() {
	std::vector<fs::path> out;
#if defined(_WIN32)
	if (const char* c = std::getenv("COMMONPROGRAMFILES"); c != nullptr && c[0] != '\0') {
		out.push_back(fs::path(c) / "VST3");
	}
	if (const char* l = std::getenv("LOCALAPPDATA"); l != nullptr && l[0] != '\0') {
		out.push_back(fs::path(l) / "Programs" / "Common" / "VST3");
	}
	constexpr char kSep = ';';
#elif defined(__APPLE__)
	out.push_back("/Library/Audio/Plug-Ins/VST3");
	if (const char* home = std::getenv("HOME"); home != nullptr && home[0] != '\0') {
		out.push_back(fs::path(home) / "Library" / "Audio" / "Plug-Ins" / "VST3");
	}
	constexpr char kSep = ':';
#else
	out.push_back("/usr/lib/vst3");
	out.push_back("/usr/local/lib/vst3");
	if (const char* home = std::getenv("HOME"); home != nullptr && home[0] != '\0') {
		out.push_back(fs::path(home) / ".vst3");
	}
	constexpr char kSep = ':';
#endif
	if (const char* extra = std::getenv("VST3_PATH"); extra != nullptr && extra[0] != '\0') {
		for (const std::string& p : splitOn(extra, kSep)) {
			if (!p.empty()) {
				out.emplace_back(p);
			}
		}
	}
	return out;
}

void collectVst3(const fs::path& root, std::vector<fs::path>* out) {
	std::error_code ec;
	if (!fs::is_directory(root, ec)) {
		return;
	}
	std::vector<fs::path> found;
	for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
		const fs::path& p = it->path();
		if (lower(utf8Of(p.extension())) != ".vst3") {
			continue;
		}
		if (it->is_directory(ec)) {
			it.disable_recursion_pending(); // a bundle is one plugin file: it is not walked into
			if (!Vst3Library::binaryOf(utf8Of(p)).empty()) {
				found.push_back(p);
			}
			continue;
		}
#if defined(_WIN32)
		if (it->is_regular_file(ec)) {
			found.push_back(p); // a plugin that is one DLL
		}
#endif
	}
	std::sort(found.begin(), found.end(), [](const fs::path& a, const fs::path& b) { return utf8Of(a) < utf8Of(b); });
	out->insert(out->end(), found.begin(), found.end());
}

} // namespace feathers::hosting
