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

#include "composite/composite_types.h"
#include "rack/parallel_rack.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace feathers {

namespace {

enum class Kind : uint8_t { NotAudio, Bus, Absent, Poly, Container };

bool bodyParse(const std::vector<uint8_t>& body, rack::RackPatch* out) {
	return !body.empty() && rack::parseRackText(std::string_view(reinterpret_cast<const char*>(body.data()), body.size()), out) && out->present;
}

bool bodyWrite(const rack::RackPatch& patch, std::vector<uint8_t>* out) {
	std::string text;
	if (!rack::rackToText(patch, &text, false)) {
		return false;
	}
	out->assign(text.begin(), text.end());
	return true;
}

/// THE FRAMING OF A RACK'S BODY (`Rack::saveState`, version 5): magic, version, chain count, the lane's document, then per chain its id, its fields and its
/// body, then the exports. Each chain's body goes through `chainFn`; everything else is copied as it stands. False: not a body this reads.
template <typename ChainFn>
bool transformRackBody(std::vector<uint8_t>* body, ChainFn&& chainFn) {
	const std::vector<uint8_t>& in = *body;
	size_t at = 0;
	const auto get = [&](auto* v) {
		if (in.size() - at < sizeof(*v)) {
			return false;
		}
		std::memcpy(v, in.data() + at, sizeof(*v));
		at += sizeof(*v);
		return true;
	};
	uint32_t magic = 0;
	uint16_t version = 0;
	uint32_t count = 0;
	if (!get(&magic) || magic != rack::parallel::kBodyMagic || !get(&version) || version != rack::parallel::kBodyVersionMacros || !get(&count)) {
		return false;
	}
	uint32_t laneBytes = 0;
	if (!get(&laneBytes) || in.size() - at < laneBytes) {
		return false;
	}
	at += laneBytes;
	std::vector<uint8_t> out(in.begin(), in.begin() + static_cast<std::ptrdiff_t>(at));
	const auto put = [&](const void* v, size_t n) {
		const auto* p = static_cast<const uint8_t*>(v);
		out.insert(out.end(), p, p + n);
	};
	for (uint32_t c = 0; c < count; ++c) {
		const size_t start = at;
		uint16_t id = 0;
		uint8_t fields = 0;
		if (!get(&id) || !get(&fields)) {
			return false;
		}
		for (uint8_t f = 0; f < fields; ++f) {
			uint8_t len = 0;
			float value = 0.0f;
			if (!get(&len) || in.size() - at < len) {
				return false;
			}
			at += len;
			if (!get(&value)) {
				return false;
			}
		}
		put(in.data() + start, at - start);
		uint32_t bodyBytes = 0;
		if (!get(&bodyBytes) || in.size() - at < bodyBytes) {
			return false;
		}
		std::vector<uint8_t> chainBody(in.begin() + static_cast<std::ptrdiff_t>(at), in.begin() + static_cast<std::ptrdiff_t>(at + bodyBytes));
		at += bodyBytes;
		if (!chainBody.empty()) {
			chainFn(&chainBody);
		}
		const auto size = static_cast<uint32_t>(chainBody.size());
		put(&size, sizeof(size));
		put(chainBody.data(), chainBody.size());
	}
	put(in.data() + at, in.size() - at); // the exports
	*body = std::move(out);
	return true;
}

bool isChain(const device::Descriptor& d) { return device::sameTag(d.traits.tag, composite::kTraits.tag); }
bool isRack(const device::Descriptor& d) { return device::sameTag(d.traits.tag, rack::parallel::kTraits.tag); }

bool polyOn(const device::Descriptor& d, const rack::RackPatch::Device& dev) {
	if (d.traits.perVoiceControl < 0) {
		return false;
	}
	std::vector<float> row(d.params.size() + d.traits.extraState, 0.0f);
	rack::LoadReport report;
	(void)rack::rowOfValues(d, dev, std::span<float>(row), &report, std::string(), nullptr);
	return static_cast<size_t>(d.traits.perVoiceControl) < row.size() && row[static_cast<size_t>(d.traits.perVoiceControl)] >= 0.5f
	       && device::polyAllowed(d, [&](size_t c) { return c < row.size() ? row[c] : 0.0f; });
}

/// A Poly switch on, anywhere inside this patch's devices (Chains and Racks included), switched off. Returns how many.
size_t clearPoly(rack::RackPatch* patch, const device::Catalogue& catalogue) {
	size_t cleared = 0;
	for (rack::RackPatch::Device& dev : patch->device) {
		const device::Descriptor* d = catalogue(dev.tag.data());
		if (d == nullptr) {
			continue;
		}
		if (isChain(*d) || isRack(*d)) {
			const auto inChain = [&](std::vector<uint8_t>* body) {
				rack::RackPatch inner;
				if (bodyParse(*body, &inner)) {
					if (const size_t n = clearPoly(&inner, catalogue); n > 0 && bodyWrite(inner, body)) {
						cleared += n;
					}
				}
			};
			if (isChain(*d)) {
				inChain(&dev.body);
			}
			else {
				(void)transformRackBody(&dev.body, inChain);
			}
			continue;
		}
		if (d->audio != nullptr && polyOn(*d, dev)) {
			const device::ParamDesc& poly = d->params[static_cast<size_t>(d->traits.perVoiceControl)];
			for (rack::RackPatch::Value& v : dev.values) {
				if (v.key != poly.key) {
					continue;
				}
				if (v.kind == rack::RackPatch::Value::Kind::Number) {
					v.number = 0.0f;
					++cleared;
				}
				else if (v.kind == rack::RackPatch::Value::Kind::Label && !poly.names.empty()) {
					v.text = poly.names[0]; // a switch is a Choice, stored by its label: the first is Off
					++cleared;
				}
			}
		}
	}
	return cleared;
}

struct Seen {
	Kind kind = Kind::NotAudio;
	bool hasPoly = false; ///< for a container: something inside is Poly
	bool chain = false;   ///< a Chain whose audio devices are all Poly (counted as Poly)
};

/// WHAT KIND OF DEVICE THIS IS FOR THE ORDER, migrating a container's inside on the way (its body rewritten in place).
Seen kindOf(rack::RackPatch::Device& dev, const device::Catalogue& catalogue, LaneMigration* report) {
	const device::Descriptor* d = catalogue(dev.tag.data());
	if (d == nullptr) {
		return { Kind::Container, false }; // a device this build cannot run: nothing to reason about, so nothing is moved across it
	}
	if (d->audio == nullptr) {
		return { Kind::NotAudio, false };
	}
	if (isRack(*d)) {
		// A RACK HANDS ITS CHAINS ONE SHARED SIGNAL and no voice reached them: a Poly switch on in one ran once on the bus. It now fans out, so it goes off.
		const auto inChain = [&](std::vector<uint8_t>* body) {
			rack::RackPatch inner;
			if (bodyParse(*body, &inner)) {
				if (const size_t n = clearPoly(&inner, catalogue); n > 0 && bodyWrite(inner, body)) {
					report->cleared += n;
				}
			}
		};
		(void)transformRackBody(&dev.body, inChain);
		return { Kind::Bus, false };
	}
	if (isChain(*d)) {
		rack::RackPatch inner;
		if (!bodyParse(dev.body, &inner)) {
			return { Kind::Bus, false }; // an empty Chain
		}
		const LaneMigration inside = migrateLaneOrder(inner, catalogue, 0);
		report->moved += inside.moved;
		report->cleared += inside.cleared;
		report->unpreserved += inside.unpreserved;
		if (inside.changed() > 0) {
			(void)bodyWrite(inner, &dev.body);
		}
		size_t poly = 0;
		size_t bus = 0;
		bool barrier = false;
		for (rack::RackPatch::Device& in : inner.device) {
			LaneMigration none;
			const Seen k = kindOf(in, catalogue, &none);
			poly += k.kind == Kind::Poly ? 1u : 0u;
			bus += k.kind == Kind::Bus && !k.hasPoly ? 1u : 0u;
			barrier = barrier || k.kind == Kind::Container;
			poly += k.kind == Kind::Bus && k.hasPoly ? 1u : 0u;
		}
		if (barrier || (poly > 0 && bus > 0)) {
			return { Kind::Container, poly > 0 }; // Poly and bus devices in one Chain: it cannot be moved whole
		}
		return poly > 0 ? Seen { Kind::Poly, true, true } : Seen { Kind::Bus, false, false };
	}
	if (d->container != nullptr || d->audio->beginPerVoiceBlock != nullptr) {
		return { Kind::Container, false };
	}
	if (polyOn(*d, dev)) {
		return { Kind::Poly, true };
	}
	const bool engineEnable = d->traits.enableControl >= 0 && static_cast<size_t>(d->traits.enableControl) < d->params.size();
	if (engineEnable) {
		std::vector<float> row(d->params.size() + d->traits.extraState, 0.0f);
		rack::LoadReport lr;
		(void)rack::rowOfValues(*d, dev, std::span<float>(row), &lr, std::string(), nullptr);
		if (!device::enableOn(row[static_cast<size_t>(d->traits.enableControl)])) {
			return { Kind::Absent, false };
		}
	}
	return { Kind::Bus, false };
}

} // namespace

LaneMigration migrateLaneOrder(rack::RackPatch& patch, const device::Catalogue& catalogue, uint32_t laneChain, bool movePlainPoly) {
	LaneMigration report;
	std::vector<size_t> at; // the lane's devices, as places in `patch.device`
	for (size_t i = 0; i < patch.device.size(); ++i) {
		if (patch.device[i].chain == laneChain) {
			at.push_back(i);
		}
	}
	std::vector<Seen> seen(at.size());
	size_t firstBus = at.size();
	for (size_t k = 0; k < at.size(); ++k) {
		seen[k] = kindOf(patch.device[at[k]], catalogue, &report);
		if (firstBus == at.size() && seen[k].kind == Kind::Bus) {
			firstBus = k;
		}
	}
	if (firstBus == at.size()) {
		return report; // no bus device to be after
	}
	std::vector<size_t> movers; // lane places of the Poly devices after the first bus device, up to the first container
	for (size_t k = firstBus + 1; k < at.size(); ++k) {
		if (seen[k].kind == Kind::Container) {
			if (seen[k].hasPoly) {
				++report.unpreserved;
			}
			break;
		}
		if (seen[k].kind == Kind::Poly && (movePlainPoly || seen[k].chain)) {
			movers.push_back(k);
		}
	}
	if (movers.empty()) {
		return report;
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
	report.moved += movers.size();
	return report;
}

} // namespace feathers
