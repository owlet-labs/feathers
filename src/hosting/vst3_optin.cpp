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
#include "hosting/vst3_optin.h"

#include <algorithm>
#include <cstring>
#include <thread>

namespace feathers::hosting {

namespace {
// A STRUCT FILLED WHOLE ON OUR SIDE AND COPIED NO FURTHER THAN THE PLUGIN'S `size` SAYS, which is then set to what was written (the CLAP binding's rule: a plugin built against a shorter struct gets its prefix).
template <typename T>
void copyPrefix(T* out, const T& full) {
	const uint32_t n = std::min<uint32_t>(out->size, static_cast<uint32_t>(sizeof(T)));
	if (n < sizeof(uint32_t)) {
		return;
	}
	std::memcpy(reinterpret_cast<char*>(out) + sizeof(uint32_t), reinterpret_cast<const char*>(&full) + sizeof(uint32_t), n - sizeof(uint32_t));
	out->size = n;
}
} // namespace

/// THE TABLE'S CALLS: each is let in while the block lives and answers nothing once it is dead.
struct OptInCalls {
	struct Guard {
		explicit Guard(OptInTable& t) : t_(t) {
			t_.inside_.fetch_add(1);
			ok = !t_.dead_.load(std::memory_order_acquire);
		}
		~Guard() { t_.inside_.fetch_sub(1); }
		Guard(const Guard&) = delete;
		Guard& operator=(const Guard&) = delete;
		bool ok = false;

	private:
		OptInTable& t_;
	};
	static OptInTable& of(void* ctx) { return *static_cast<OptInTable*>(ctx); }

	static uint64_t generation(void* ctx) {
		OptInTable& t = of(ctx);
		const Guard g(t);
		if (!g.ok) {
			return t.lastGeneration_.load();
		}
		const uint64_t v = t.roads_.modDisplayGeneration(t.roads_.ctx);
		t.lastGeneration_.store(v);
		return v;
	}
	static bool get(void* ctx, uint32_t id, optin_param_mod_display* out) {
		OptInTable& t = of(ctx);
		const Guard g(t);
		if (!g.ok || out == nullptr) {
			return false;
		}
		optin_param_mod_display full {};
		full.size = sizeof(full);
		if (!t.roads_.modDisplayGet(t.roads_.ctx, id, &full)) {
			return false;
		}
		copyPrefix(out, full);
		return true;
	}
	static bool getMany(void* ctx, const uint32_t* ids, uint32_t n, optin_param_mod_display* out) {
		OptInTable& t = of(ctx);
		const Guard g(t);
		if (!g.ok || out == nullptr || (ids == nullptr && n > 0)) {
			return false;
		}
		constexpr uint32_t kChunk = 64; // the stack, not the heap: more dials are answered in chunks of one snapshot each
		for (uint32_t at = 0; at < n; at += kChunk) {
			const uint32_t m = std::min(kChunk, n - at);
			std::array<optin_param_mod_display, kChunk> full {};
			for (uint32_t i = 0; i < m; ++i) {
				full[i].size = sizeof(optin_param_mod_display);
			}
			if (!t.roads_.modDisplayGetMany(t.roads_.ctx, ids + at, m, full.data())) {
				return false;
			}
			for (uint32_t i = 0; i < m; ++i) {
				copyPrefix(&out[at + i], full[i]);
			}
		}
		return true;
	}
	static bool colors(void* ctx, optin_param_mod_display_colors* out) {
		OptInTable& t = of(ctx);
		const Guard g(t);
		if (!g.ok || out == nullptr) {
			return false;
		}
		optin_param_mod_display_colors full {};
		full.size = sizeof(full);
		if (!t.roads_.modDisplayColors(t.roads_.ctx, &full)) {
			return false;
		}
		copyPrefix(out, full);
		return true;
	}
	static bool click(void* ctx, uint32_t id) {
		OptInTable& t = of(ctx);
		const Guard g(t);
		return g.ok && t.roads_.modDisplayAssignClick(t.roads_.ctx, id);
	}
	static bool drag(void* ctx, uint32_t id, uint32_t phase, double travel) {
		OptInTable& t = of(ctx);
		const Guard g(t);
		return g.ok && t.roads_.modDisplayAssignDrag != nullptr && t.roads_.modDisplayAssignDrag(t.roads_.ctx, id, phase, travel);
	}
	static void drawsFromBase(void* ctx, uint32_t id) {
		OptInTable& t = of(ctx);
		const Guard g(t);
		if (!g.ok) {
			return;
		}
		{
			const std::lock_guard<std::mutex> lock(t.drawsMutex_);
			const uint32_t n = t.drawsCount_.load(std::memory_order_relaxed);
			bool known = false;
			for (uint32_t i = 0; i < n && !known; ++i) {
				known = t.draws_[i].load(std::memory_order_relaxed) == id;
			}
			if (!known && n < OptInTable::kDrawsCapacity) {
				t.draws_[n].store(id, std::memory_order_relaxed);
				t.drawsCount_.store(n + 1, std::memory_order_release); // the slot is written before the count that shows it
			}
		}
		if (t.roads_.modDisplayDrawsFromBase != nullptr) {
			t.roads_.modDisplayDrawsFromBase(t.roads_.ctx, id);
		}
	}
};

OptInTable::OptInTable(const HostRoads& roads) : roads_(roads) {
	table_ = optin_host_param_mod_display { sizeof(optin_host_param_mod_display), this, OptInCalls::generation, OptInCalls::get, OptInCalls::getMany, OptInCalls::colors, OptInCalls::click, OptInCalls::drag, OptInCalls::drawsFromBase };
}

OptInTable* OptInTable::make(const HostRoads& roads) {
	if (roads.modDisplayGeneration == nullptr || roads.modDisplayGet == nullptr || roads.modDisplayGetMany == nullptr || roads.modDisplayColors == nullptr || roads.modDisplayAssignClick == nullptr) {
		return nullptr;
	}
	return new OptInTable(roads);
}

void OptInTable::kill() {
	dead_.store(true, std::memory_order_release);
	while (inside_.load() != 0) {
		std::this_thread::yield();
	}
}

bool OptInTable::drawsFromBase(uint32_t id) const noexcept {
	const uint32_t n = drawsCount_.load(std::memory_order_acquire);
	for (uint32_t i = 0; i < n; ++i) {
		if (draws_[i].load(std::memory_order_relaxed) == id) {
			return true;
		}
	}
	return false;
}

Steinberg::tresult PLUGIN_API OptInTable::queryInterface(const Steinberg::TUID iid, void** obj) {
	if (obj == nullptr) {
		return Steinberg::kInvalidArgument;
	}
	if (std::memcmp(iid, kOptInTableIid, 16) == 0 || std::memcmp(iid, Steinberg::FUnknown::iid, 16) == 0) {
		addRef();
		*obj = static_cast<IOptInTable*>(this);
		return Steinberg::kResultOk;
	}
	*obj = nullptr;
	return Steinberg::kNoInterface;
}

Steinberg::uint32 PLUGIN_API OptInTable::release() {
	const int left = --refs_;
	if (left == 0) {
		delete this;
	}
	return static_cast<Steinberg::uint32>(left);
}

void FeathersHostContext::detach() {
	const std::lock_guard<std::mutex> lock(mutex_);
	table_ = nullptr;
}

Steinberg::tresult PLUGIN_API FeathersHostContext::queryInterface(const Steinberg::TUID iid, void** obj) {
	if (obj != nullptr && std::memcmp(iid, kOptInTableIid, 16) == 0) {
		const std::lock_guard<std::mutex> lock(mutex_);
		if (table_ != nullptr) {
			table_->addRef();
			*obj = static_cast<IOptInTable*>(table_.get());
			return Steinberg::kResultOk;
		}
		*obj = nullptr;
		return Steinberg::kNoInterface;
	}
	return HostApplication::queryInterface(iid, obj);
}

} // namespace feathers::hosting
