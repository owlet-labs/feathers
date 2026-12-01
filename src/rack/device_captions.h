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

#include "device/registry.h"

#include <algorithm>
#include <span>
#include <string_view>
#include <unordered_map>
#include <vector>

// **WHAT DEVICES CALL THEIR OWN OUTPUTS AT RUN TIME** (`LeafServices::setOutputCaptions`): held by the host that names sources, beside the user's labels and below
// them (a user's label wins, then a device's caption, then the declared name). View state the device restates whenever it changes: never saved.

namespace feathers::rack {

class DeviceCaptions {
public:
	/// TAKE `captions` FOR `device`, replacing what it gave before (empty takes them all back). Calls `changed(output)` for every output whose caption moved, and
	/// `changed(device::kDeviceCaption)` when the device's own did. Message thread.
	template <typename F>
	void set(DeviceInstanceId device, std::span<const device::OutputCaption> captions, F&& changed) {
		std::vector<device::OutputCaption> next(captions.begin(), captions.end());
		std::vector<device::OutputCaption>& was = map_[device];
		std::vector<size_t> touched;
		for (const auto& c : was) {
			touched.push_back(c.output);
		}
		for (const auto& c : next) {
			touched.push_back(c.output);
		}
		std::sort(touched.begin(), touched.end());
		touched.erase(std::unique(touched.begin(), touched.end()), touched.end());
		std::vector<size_t> moved;
		for (const size_t o : touched) {
			if (captionIn(was, o) != captionIn(next, o)) {
				moved.push_back(o);
			}
		}
		if (next.empty()) {
			map_.erase(device);
		}
		else {
			was = std::move(next);
		}
		for (const size_t o : moved) {
			changed(o);
		}
	}
	/// OUTPUT `output`'s caption, or empty.
	[[nodiscard]] std::string_view outputOf(DeviceInstanceId device, size_t output) const {
		const auto it = map_.find(device);
		return it == map_.end() ? std::string_view {} : captionIn(it->second, output);
	}
	/// THE DEVICE'S OWN CAPTION, or empty.
	[[nodiscard]] std::string_view deviceOf(DeviceInstanceId device) const { return outputOf(device, device::kDeviceCaption); }

private:
	static std::string_view captionIn(const std::vector<device::OutputCaption>& v, size_t output) {
		for (const auto& c : v) {
			if (c.output == output) {
				return c.name;
			}
		}
		return {};
	}
	std::unordered_map<DeviceInstanceId, std::vector<device::OutputCaption>> map_;
};

} // namespace feathers::rack
