/*
 * Copyright © 2026 Owlet Records
 *
 * This file is part of Feathers.
 *
 * Feathers is free software: you can redistribute it and/or modify it under the terms of the GNU
 * General Public License as published by the Free Software Foundation, either version 3 of the
 * License, or (at your option) any later version.
 *
 * Feathers is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even
 * the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU General
 * Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with Feathers. If not, see
 * <https://www.gnu.org/licenses/>.
 */

#pragma once

#include "device/registry.h"
#include "rack/fragment.h"

#include <cstddef>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>
#include <visage/ui.h>

// **A CARD DRAGGED FROM ONE CHAIN ONTO ANOTHER** — what a card surface offers (the fx lane, a chain column, the rack
// editor), and how the surface that holds the dragged card finds the one under the hand.
//
// **THE TARGET IS ASKED OF THE WINDOW'S OWN HIT TEST, NOT OF A LIST.** The frame under the pointer, and its ancestors,
// innermost first: so a panel over a lane hides that lane, a chain nested in a card wins over the lane the card stands in,
// and a surface that is hidden or gone is simply not found. Nothing is registered and nothing is remembered between
// events but the mark to take down, which is held behind the target's life token.
//
// **ONE WINDOW.** A panel popped out into its own OS window is another frame tree, with its own coordinates: a drag does
// not cross into it. Cut and paste do.

namespace feathers::ui {

/// WHERE A DRAGGED CARD WOULD LAND: the chain, and the position in it (0 before the first device).
struct DeviceDrop {
	rack::FragmentSite* site = nullptr;
	size_t position = 0;
};

class DeviceDropTarget {
public:
	virtual ~DeviceDropTarget() = default;
	/// Where devices of these descriptors dropped at `inWindow` would land here; nullopt where this surface takes nothing
	/// there. A null descriptor is a device the build does not know.
	[[nodiscard]] virtual std::optional<DeviceDrop> dropAt(visage::Point inWindow,
	                                                       std::span<const device::Descriptor* const> devices) = 0;
	/// DRAW (or take down) THE DESTINATION LINE for a card another surface holds.
	virtual void showDrop(const std::optional<DeviceDrop>& drop) = 0;
	/// Expires with the surface.
	[[nodiscard]] std::weak_ptr<const void> dropLife() const { return dropLife_; }

protected:
	/// FIRST THING IN A SURFACE'S DESTRUCTOR: a card inside it may hold a mark on it, and must find it gone rather than
	/// write to it while it is coming apart.
	void closeDrops() noexcept { dropLife_.reset(); }

private:
	std::shared_ptr<const void> dropLife_ = std::make_shared<char>('\0');
};

/// **THE SURFACE UNDER THE HAND, OTHER THAN THE ONE HOLDING THE CARD** — the drop it offers, or nullopt: the pointer is
/// over the holding surface itself, or over nothing that takes the devices. `from` is the holding surface's chain and
/// `ids` the devices held: a chain INSIDE one of them is never offered (a container cannot be put into itself).
[[nodiscard]] inline std::optional<std::pair<DeviceDropTarget*, DeviceDrop>>
dropUnder(visage::Frame& holder, rack::FragmentSite& from, std::span<const DeviceInstanceId> ids, visage::Point inWindow) {
	visage::Frame* root = holder.topParentFrame();
	std::vector<const device::Descriptor*> devices;
	for (const DeviceInstanceId id : ids) {
		devices.push_back(from.fragmentRecord().descriptorOf(id));
	}
	for (visage::Frame* f = root->frameAtPoint(inWindow - root->positionInWindow()); f != nullptr; f = f->parent()) {
		if (f == &holder) {
			return std::nullopt;
		}
		auto* target = dynamic_cast<DeviceDropTarget*>(f);
		if (target == nullptr) {
			continue;
		}
		const std::optional<DeviceDrop> drop = target->dropAt(inWindow, devices);
		if (!drop.has_value() || drop->site == nullptr) {
			continue;
		}
		bool inside = false;
		for (const DeviceInstanceId id : ids) {
			inside = inside || drop->site->fragmentWithin(from.fragmentHolderKey(), id);
		}
		if (!inside) {
			return std::make_pair(target, *drop);
		}
	}
	return std::nullopt;
}

/// **THE HOLDING SURFACE'S SIDE**: the one other surface marked for the card in hand. Taking another, ending the drag or
/// destroying the holder takes the mark down.
class DeviceDragOut {
public:
	DeviceDragOut() = default;
	DeviceDragOut(const DeviceDragOut&) = delete;
	DeviceDragOut& operator=(const DeviceDragOut&) = delete;
	~DeviceDragOut() { clear(); }

	/// The pointer moved: mark what is under it. The drop another surface offers, if one does.
	std::optional<DeviceDrop> move(visage::Frame& holder, rack::FragmentSite& from, std::span<const DeviceInstanceId> ids,
	                               visage::Point inWindow) {
		const auto found = dropUnder(holder, from, ids, inWindow);
		if (!found.has_value() || found->first != target_ || life_.expired()) {
			clear();
		}
		if (!found.has_value()) {
			return std::nullopt;
		}
		target_ = found->first;
		life_ = target_->dropLife();
		target_->showDrop(found->second);
		return found->second;
	}

	void clear() {
		if (target_ != nullptr && !life_.expired()) {
			target_->showDrop(std::nullopt);
		}
		target_ = nullptr;
		life_.reset();
	}

private:
	DeviceDropTarget* target_ = nullptr;
	std::weak_ptr<const void> life_;
};

} // namespace feathers::ui
