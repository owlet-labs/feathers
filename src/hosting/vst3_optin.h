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

#include "guest/param_mod_display_vst3.h"
#include "hosting/hosted_plugin.h"

#include "pluginterfaces/base/funknown.h"
#include "public.sdk/source/vst/hosting/hostclasses.h"

#include <array>
#include <atomic>
#include <mutex>

// **PARAM-MOD-DISPLAY OFFERED TO A VST3 PLUGIN** (DRAFT / ALPHA: the binding's id and shape are not settled, and nothing here is published). The plugin asks the HOST CONTEXT it was initialised with (the component's and the
// controller's are the same object), or the editor's frame, for one more interface, and gets the existing v1 table (`guest/param_mod_display.h`, unchanged) from it. The interface is plain-vtable shaped: FUnknown's three
// methods, then `getTable`, so a C or Rust plugin needs no VST3 SDK headers.

namespace feathers::hosting {

/// THE INTERFACE ID, 16 RAW BYTES, DEFINED ONLY IN THE GUEST HEADER (OPTIN_VST3_PARAM_MOD_DISPLAY_IID_BYTES: the first 16 bytes of the SHA-256 of the binding's id string, never the SDK's four-integer macro, whose byte order
/// differs by platform). The host answers the id the guest asks, taken from the same definition.
inline constexpr uint8_t kOptInTableIid[16] = OPTIN_VST3_PARAM_MOD_DISPLAY_IID_BYTES;

/// WHAT THE PLUGIN ASKS FOR: the table the host offers, valid as long as a reference to this object is held.
struct IOptInTable : Steinberg::FUnknown {
	virtual const optin_host_param_mod_display* PLUGIN_API getTable() = 0;
};

/// **THE REFERENCE-COUNTED BLOCK BEHIND THE TABLE**: it owns the table and a copy of the host's roads, never the device itself. `kill` (the instance is being torn down) makes every call answer "the host has nothing to say"
/// (get false, generation unchanged, no click taken, the rest no-ops) and waits for the calls already inside, so the device's state may go; a plugin that keeps its reference past `terminate` is then safe on any thread.
class OptInTable final : public IOptInTable {
public:
	/// NULL when the roads do not make the whole offer (the CLAP binding's rule: generation, get, get_many, colours and assign_click).
	[[nodiscard]] static OptInTable* make(const HostRoads& roads);
	void kill();
	/// WHETHER THE PLUGIN SAID IT DRAWS THIS PARAMETER'S CONTROL FROM THE RECORD'S BASE (`draws_from_base`). AUDIO-THREAD SAFE (no lock, no allocation).
	[[nodiscard]] bool drawsFromBase(uint32_t id) const noexcept;
	[[nodiscard]] bool dead() const noexcept { return dead_.load(std::memory_order_acquire); }

	const optin_host_param_mod_display* PLUGIN_API getTable() override { return &table_; }
	Steinberg::tresult PLUGIN_API queryInterface(const Steinberg::TUID iid, void** obj) override;
	Steinberg::uint32 PLUGIN_API addRef() override { return static_cast<Steinberg::uint32>(++refs_); }
	Steinberg::uint32 PLUGIN_API release() override;

private:
	friend struct OptInCalls;
	explicit OptInTable(const HostRoads& roads);
	~OptInTable() = default;
	HostRoads roads_;
	optin_host_param_mod_display table_ {};
	std::atomic<int> refs_ {1};
	std::atomic<bool> dead_ {false};
	std::atomic<int> inside_ {0};
	std::atomic<uint64_t> lastGeneration_ {1};
	static constexpr size_t kDrawsCapacity = 128;
	std::array<std::atomic<uint32_t>, kDrawsCapacity> draws_ {};
	std::atomic<uint32_t> drawsCount_ {0};
	std::mutex drawsMutex_;
};

/// THE HOST CONTEXT every hosted VST3 component and controller is initialised with: the SDK's (host name, the interfaces it supports) plus the opt-in table. (Like the SDK's it is never freed.)
class FeathersHostContext final : public Steinberg::Vst::HostApplication {
public:
	explicit FeathersHostContext(Steinberg::IPtr<OptInTable> table) : table_(std::move(table)) {}
	/// THE INSTANCE IS GOING: the context stops handing the table out (a plugin that kept the context may still ask).
	void detach();
	Steinberg::tresult PLUGIN_API queryInterface(const Steinberg::TUID iid, void** obj) override;

private:
	std::mutex mutex_;
	Steinberg::IPtr<OptInTable> table_;
};

} // namespace feathers::hosting
