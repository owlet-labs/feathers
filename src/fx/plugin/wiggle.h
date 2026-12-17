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
#pragma once

// THE WIGGLE: while a modulation source is armed (assign mode), a parameter the hand moves in the plugin's OWN editor is watched, and when the assign ends (or the armed source
// changes) each such parameter is handed back as one route's worth (the signed displacement, in the parameter's normalised range) and put back where it started. This file is the
// bookkeeping only: it knows nothing of a host or a plugin. The device feeds it what the plugin did and what it sent, and acts on what it answers. MESSAGE THREAD.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace feathers::fx::plugin {

class WiggleTracker {
public:
	/// A displacement under this (of the parameter's range) is no wiggle (a nudge): no route, and the knob is left as the hand left it.
	static constexpr double kMinDepth = 0.01;
	/// A plugin that sends no gestures: a change over this that the device did not send is the hand's.
	static constexpr double kEcho = 0.005;
	/// More parameters than this appearing in one beat with no gesture is a preset load or a rescan, not a wiggle.
	static constexpr size_t kFlood = 8;
	/// Beats a value must hold still before a gestureless parameter is put back.
	static constexpr uint32_t kStillBeats = 2;

	enum class Kind : uint8_t { Begin, Value, End };

	/// WHAT THE HOST SAYS THIS BEAT: the armed source (0: none) and whether a held Alt pauses it. Escape is no word of its own here: it ends assigning like any other exit (the source goes), and the host's count of
	/// Escapes (`AssignState::cancels`) is kept for editors that want it and means nothing to a wiggle: undo is the way back.
	struct Assign {
		uint64_t source = 0;
		bool paused = false;
	};
	/// ONE PARAMETER TO MAKE A ROUTE OF: from `source`, signed `depth` (end - base, normalised). The device answers each with `committed`.
	struct Commit {
		uint32_t id = 0;
		uint64_t source = 0;
		double depth = 0.0;
		double base = 0.0;
	};
	/// ONE PARAMETER TO PUT BACK (normalised): the device writes it and marks the write its own.
	struct Back {
		uint32_t id = 0;
		double value = 0.0;
	};

	/// WHAT THE PLUGIN DID. `eligible`: the parameter is listed, continuous, and under no host automation or pin. `normal` is the value in 0..1. `seen` (the value before) is
	/// the tracker's own memory of the parameter, or `fallback` (the plugin's value now) for one it has not heard of.
	void hand(uint32_t id, Kind kind, double normal, bool eligible, double fallback) {
		double& was = seenOf(id, fallback);
		const double before = was;
		was = normal;
		if (kind == Kind::Value) {
			auto it = sent_.find(id);
			if (it != sent_.end() && std::abs(it->second - normal) <= kEcho) {
				return; // what we sent, said back
			}
		}
		Rec* r = find(id);
		if (kind == Kind::Begin) {
			gestures_ = true;
			if (r != nullptr && r->backing) {
				r->down = true; // the hand took hold again before the knob was put back: it stays where it is put back to
				return;
			}
			if (r != nullptr) {
				r->down = true; // a value that came before the gesture's beginning (a flush sends them so) already made the record: its base is where the parameter stood before it
				r->gesture = true;
				r->still = 0;
				return;
			}
			if (!eligible || !recording()) {
				return;
			}
			Rec n;
			n.base = before;
			n.last = before;
			n.source = armed_;
			n.down = true;
			n.gesture = true;
			recs_[id] = n;
			return;
		}
		if (kind == Kind::End) {
			if (r != nullptr) {
				r->down = false;
				r->still = 0;
			}
			return;
		}
		// A VALUE
		if (r != nullptr) {
			if (r->backing) {
				r->still = 0; // being put back: it moves on, and the put-back waits for it
				return;
			}
			r->last = normal;
			r->still = 0;
			return;
		}
		if (gestures_ || !eligible || !recording() || std::abs(normal - before) <= kEcho) {
			return; // a plugin that sends gestures says its hand with them; a value alone from one is not the hand's
		}
		Rec n;
		n.base = before;
		n.last = normal;
		n.source = armed_;
		recs_[id] = n;
		++fresh_;
		freshIds_.push_back(id);
	}

	/// THE DEVICE SENT THIS VALUE TO THE PLUGIN (a write, a route's value, a put-back): what comes back within the echo is not the hand's.
	void sent(uint32_t id, double normal) {
		sent_[id] = normal;
		seen_[id] = normal;
	}

	/// THE VALUE THE DEVICE HOLDS SENT FOR `id`, as the plugin may say it back: what is within the echo of it is not the hand's. (Not what the parameter was before.)
	void echo(uint32_t id, double normal) { sent_[id] = normal; }

	/// WHAT A PARAMETER HOLDS (normalised), as assigning begins: where a wiggle of it starts.
	void prime(uint32_t id, double normal) { seen_[id] = normal; }

	/// ONE BEAT, after the events of it: the commits it asks for (answer each with `committed`).
	[[nodiscard]] std::vector<Commit> beat(const Assign& now) {
		std::vector<Commit> out;
		if (fresh_ > kFlood) {
			for (const uint32_t id : freshIds_) {
				recs_.erase(id); // a preset load: no wiggle, nothing pending
			}
		}
		fresh_ = 0;
		freshIds_.clear();
		paused_ = now.paused;
		if (now.paused) {
			return out; // neither recorded nor finalised while Alt holds it
		}
		if (now.source != armed_) {
			for (auto& [id, r] : recs_) {
				if (r.backing || r.source != armed_) {
					continue;
				}
				r.backing = true;
				if (std::abs(r.last - r.base) >= kMinDepth) {
					out.push_back(Commit { id, r.source, r.last - r.base, r.base });
					r.awaiting = true;
				}
				else {
					r.dead = true; // a nudge: left as the hand left it
				}
			}
			armed_ = now.source;
		}
		for (auto& [id, r] : recs_) {
			if (!r.down && !r.gesture && r.still < 1000u) {
				++r.still;
			}
		}
		return out;
	}

	/// THE DEVICE MADE (or could not make) the route for `id`: a refused one is left where the hand left it.
	void committed(uint32_t id, bool ok) {
		if (Rec* r = find(id)) {
			r->awaiting = false;
			if (!ok) {
				r->dead = true;
			}
		}
	}

	/// THE PARAMETERS TO PUT BACK NOW: a finalised wiggle once the hand has let go (a plugin's gesture ended) or its value held still.
	[[nodiscard]] std::vector<Back> takeBacks() {
		std::vector<Back> out;
		for (auto it = recs_.begin(); it != recs_.end();) {
			Rec& r = it->second;
			if (r.dead) {
				it = recs_.erase(it);
				continue;
			}
			if (r.backing && !r.awaiting && !r.down) {
				const bool still = r.gesture || r.still >= kStillBeats;
				if (still) {
					out.push_back(Back { it->first, r.base });
					it = recs_.erase(it);
					continue;
				}
			}
			++it;
		}
		return out;
	}

	/// WHETHER ANYTHING IS PENDING (for a test, and for a device that sleeps).
	[[nodiscard]] size_t pending() const { return recs_.size(); }
	[[nodiscard]] bool watching(uint32_t id) const { return recs_.count(id) != 0u; }

	/// THE PLUGIN WAS CHANGED UNDER THE TRACKER (another plugin, a patch load): nothing pending is meaningful.
	void reset() {
		recs_.clear();
		seen_.clear();
		sent_.clear();
		fresh_ = 0;
		freshIds_.clear();
		gestures_ = false;
	}

private:
	struct Rec {
		double base = 0.0;
		double last = 0.0;
		uint64_t source = 0;
		bool down = false;
		bool gesture = false;
		bool backing = false;
		bool awaiting = false;
		bool dead = false;
		uint32_t still = 0;
	};
	[[nodiscard]] bool recording() const { return armed_ != 0u && !paused_; }
	Rec* find(uint32_t id) {
		const auto it = recs_.find(id);
		return it == recs_.end() ? nullptr : &it->second;
	}
	double& seenOf(uint32_t id, double fallback) {
		const auto it = seen_.find(id);
		if (it != seen_.end()) {
			return it->second;
		}
		return seen_.emplace(id, fallback).first->second;
	}

	std::unordered_map<uint32_t, Rec> recs_;
	std::unordered_map<uint32_t, double> seen_;
	std::unordered_map<uint32_t, double> sent_;
	std::vector<uint32_t> freshIds_;
	size_t fresh_ = 0;
	uint64_t armed_ = 0;
	bool gestures_ = false;
	bool paused_ = false;
};

} // namespace feathers::fx::plugin
