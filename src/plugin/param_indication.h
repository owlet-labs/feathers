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

// PARAM INDICATION, THE LOG LINES (`clap.param-indication/4`, LOG ONLY): what a host says about a parameter, written as one event-log line each. The plugin
// acts on none of it; the lines tell us whether a host sends the extension at all, and what it says.

#include <clap/ext/param-indication.h>

#include <cstdint>
#include <string>

namespace feathers {

/// The automation state's word (`CLAP_PARAM_INDICATION_AUTOMATION_*`); `state=<n>` for a value the extension does not define.
[[nodiscard]] inline std::string paramIndicationStateWord(uint32_t state) {
	switch (state) {
	case CLAP_PARAM_INDICATION_AUTOMATION_NONE: return "none";
	case CLAP_PARAM_INDICATION_AUTOMATION_PRESENT: return "present";
	case CLAP_PARAM_INDICATION_AUTOMATION_PLAYING: return "playing";
	case CLAP_PARAM_INDICATION_AUTOMATION_RECORDING: return "recording";
	case CLAP_PARAM_INDICATION_AUTOMATION_OVERRIDING: return "overriding";
	default: return std::to_string(state);
	}
}

/// `param-indication mapping id=<id> key=<control key|-> has_mapping=<0|1> color=<0|1> label="<label>" description="<description>"`
[[nodiscard]] inline std::string paramIndicationMappingLine(const std::string& key, uint32_t id, bool hasMapping, bool hasColor, const char* label,
                                                            const char* description) {
	std::string line = "param-indication mapping id=" + std::to_string(id) + " key=" + key + " has_mapping=" + (hasMapping ? "1" : "0") + " color=" + (hasColor ? "1" : "0");
	if (label != nullptr) {
		line += std::string(" label=\"") + label + "\"";
	}
	if (description != nullptr) {
		line += std::string(" description=\"") + description + "\"";
	}
	return line;
}

/// `param-indication automation id=<id> key=<control key|-> state=<word> color=<0|1>`
[[nodiscard]] inline std::string paramIndicationAutomationLine(const std::string& key, uint32_t id, uint32_t state, bool hasColor) {
	return "param-indication automation id=" + std::to_string(id) + " key=" + key + " state=" + paramIndicationStateWord(state) + " color=" + (hasColor ? "1" : "0");
}

} // namespace feathers
