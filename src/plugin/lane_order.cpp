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
#include "plugin/lane_order.h"

#include <algorithm>
#include <vector>

namespace feathers {

namespace {

enum class Kind : uint8_t { NotAudio, Bus, Absent, Poly, Container };

Kind kindOf(const rack::RackPatch::Device& dev, const device::Catalogue& catalogue) {
	const device::Descriptor* d = catalogue(dev.tag.data());
	if (d == nullptr) {
		return Kind::Container; // a device this build cannot run: nothing to reason about, so nothing is moved across it
	}
	if (d->audio == nullptr) {
		return Kind::NotAudio;
	}
	if (d->container != nullptr || d->audio->beginPerVoiceBlock != nullptr) {
		return Kind::Container;
	}
	std::vector<float> row(d->params.size() + d->traits.extraState, 0.0f);
	rack::LoadReport report;
	(void)rack::rowOfValues(*d, dev, std::span<float>(row), &report, std::string(), nullptr);
	const bool poly = d->traits.perVoiceControl >= 0 && static_cast<size_t>(d->traits.perVoiceControl) < row.size()
	                  && row[static_cast<size_t>(d->traits.perVoiceControl)] >= 0.5f
	                  && device::polyAllowed(*d, [&](size_t c) { return c < row.size() ? row[c] : 0.0f; });
	if (poly) {
		return Kind::Poly;
	}
	const bool engineEnable = d->traits.enableControl >= 0 && static_cast<size_t>(d->traits.enableControl) < d->params.size();
	if (engineEnable && !device::enableOn(row[static_cast<size_t>(d->traits.enableControl)])) {
		return Kind::Absent;
	}
	return Kind::Bus;
}

} // namespace

size_t migrateLaneOrder(rack::RackPatch& patch, const device::Catalogue& catalogue, uint32_t laneChain) {
	std::vector<size_t> at; // the lane's devices, as places in `patch.device`
	for (size_t i = 0; i < patch.device.size(); ++i) {
		if (patch.device[i].chain == laneChain) {
			at.push_back(i);
		}
	}
	std::vector<Kind> kind(at.size());
	size_t firstBus = at.size();
	for (size_t k = 0; k < at.size(); ++k) {
		kind[k] = kindOf(patch.device[at[k]], catalogue);
		if (firstBus == at.size() && kind[k] == Kind::Bus) {
			firstBus = k;
		}
	}
	if (firstBus == at.size()) {
		return 0; // no bus device to be after
	}
	std::vector<size_t> movers; // lane places of the Poly devices after the first bus device, up to the first container
	for (size_t k = firstBus + 1; k < at.size() && kind[k] != Kind::Container; ++k) {
		if (kind[k] == Kind::Poly) {
			movers.push_back(k);
		}
	}
	if (movers.empty()) {
		return 0;
	}
	std::vector<rack::RackPatch::Device> lane;
	lane.reserve(at.size());
	for (const size_t i : at) {
		lane.push_back(std::move(patch.device[i]));
	}
	std::vector<rack::RackPatch::Device> arranged;
	arranged.reserve(lane.size());
	for (size_t k = 0; k < lane.size(); ++k) {
		if (k == firstBus) {
			for (const size_t m : movers) {
				arranged.push_back(std::move(lane[m]));
			}
		}
		if (std::find(movers.begin(), movers.end(), k) == movers.end()) {
			arranged.push_back(std::move(lane[k]));
		}
	}
	for (size_t k = 0; k < at.size(); ++k) {
		patch.device[at[k]] = std::move(arranged[k]);
	}
	return movers.size();
}

} // namespace feathers
