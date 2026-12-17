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

#include "hosting/scan_protocol.h"

#include <algorithm>

namespace feathers::hosting::scanproto {

namespace {

std::string cleaned(const std::string& s, size_t limit) {
	std::string out = s.substr(0, std::min(s.size(), limit));
	for (char& c : out) {
		if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f) {
			c = ' ';
		}
	}
	return out;
}

void putField(std::string* out, const std::string& s, size_t limit) {
	const std::string c = cleaned(s, limit);
	*out += ' ';
	*out += std::to_string(c.size());
	*out += ':';
	*out += c;
}

/// A CURSOR OVER THE TEXT that can only move forward and never past its end.
struct Cursor {
	const std::string& t;
	size_t at = 0;
	[[nodiscard]] bool eof() const { return at >= t.size(); }
	bool literal(const char* lit) {
		const std::string l(lit);
		if (t.compare(at, l.size(), l) != 0) {
			return false;
		}
		at += l.size();
		return true;
	}
	/// ` <len>:<bytes>`, bounded.
	bool field(std::string* out, size_t limit, bool controlsAllowed = false) {
		if (!literal(" ")) {
			return false;
		}
		size_t len = 0;
		size_t digits = 0;
		while (at < t.size() && t[at] >= '0' && t[at] <= '9' && digits < 5) {
			len = len * 10 + static_cast<size_t>(t[at] - '0');
			++at;
			++digits;
		}
		if (digits == 0 || len > limit || at >= t.size() || t[at] != ':') {
			return false;
		}
		++at;
		if (t.size() - at < len) {
			return false;
		}
		*out = t.substr(at, len);
		at += len;
		if (!controlsAllowed) {
			for (const char c : *out) {
				if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f) {
					return false;
				}
			}
		}
		return true;
	}
	bool newline() { return literal("\n"); }
};

Parsed rejected(std::string why) {
	Parsed p;
	p.message = std::move(why);
	return p;
}

} // namespace

std::string encodeOk(const std::vector<PluginInfo>& plugins) {
	std::string out = "FEATHERS-SCAN 1\n";
	size_t n = 0;
	for (const PluginInfo& p : plugins) {
		if (n >= kMaxPlugins) {
			break;
		}
		std::string features;
		for (const std::string& f : p.features) {
			features += (features.empty() ? "" : ",") + cleaned(f, kMaxString);
		}
		out += 'P';
		putField(&out, p.id, kMaxString);
		putField(&out, p.name, kMaxString);
		putField(&out, p.vendor, kMaxString);
		putField(&out, p.version, kMaxString);
		putField(&out, features, kMaxFeatures);
		out += '\n';
		++n;
	}
	out += "END " + std::to_string(n) + "\n";
	return out;
}

std::string encodeNotAPlugin(const std::string& reason) {
	std::string out = "FEATHERS-SCAN 1\nERR";
	putField(&out, reason, kMaxString);
	out += '\n';
	return out;
}

Parsed parse(const std::string& text) {
	if (text.size() > kMaxOutput) {
		return rejected("the scan helper printed more than it may");
	}
	Cursor c { text };
	if (!c.literal("FEATHERS-SCAN 1\n")) {
		return rejected("the scan helper's output does not start as expected");
	}
	if (c.literal("ERR")) {
		std::string reason;
		if (!c.field(&reason, kMaxString) || !c.newline() || !c.eof()) {
			return rejected("malformed output from the scan helper");
		}
		Parsed p;
		p.ok = true;
		p.notAPlugin = true;
		p.message = reason;
		return p;
	}
	Parsed p;
	while (c.literal("P")) {
		if (p.plugins.size() >= kMaxPlugins) {
			return rejected("the scan helper listed too many plugins");
		}
		PluginInfo info;
		std::string features;
		if (!c.field(&info.id, kMaxString) || !c.field(&info.name, kMaxString) || !c.field(&info.vendor, kMaxString) || !c.field(&info.version, kMaxString)
		    || !c.field(&features, kMaxFeatures) || !c.newline() || info.id.empty()) {
			return rejected("malformed plugin line from the scan helper");
		}
		size_t from = 0;
		while (from <= features.size() && !features.empty()) {
			const size_t comma = features.find(',', from);
			const size_t end = comma == std::string::npos ? features.size() : comma;
			if (end > from) {
				info.features.push_back(features.substr(from, end - from));
			}
			if (comma == std::string::npos) {
				break;
			}
			from = comma + 1;
		}
		p.plugins.push_back(std::move(info));
	}
	if (!c.literal("END ")) {
		return rejected("the scan helper's output is not terminated");
	}
	size_t count = 0;
	size_t digits = 0;
	while (!c.eof() && text[c.at] >= '0' && text[c.at] <= '9' && digits < 6) {
		count = count * 10 + static_cast<size_t>(text[c.at] - '0');
		++c.at;
		++digits;
	}
	if (digits == 0 || !c.newline() || !c.eof() || count != p.plugins.size()) {
		return rejected("the scan helper's plugin count does not match what it listed");
	}
	p.ok = true;
	return p;
}

} // namespace feathers::hosting::scanproto
