// SPDX-License-Identifier: MIT
//
// The editor as the plugin sees it; one implementation per windowing system.

#pragma once

#include "demo.h"

#include <cstdint>
#include <cstring>
#include <memory>

namespace demo {

class Editor {
public:
	static constexpr uint32_t kWidth = 560;
	static constexpr uint32_t kHeight = 320;
	/// THE WINDOWING SYSTEM this build embeds in, as the host names it, and the parent handle that system's host hands over.
#if defined(_WIN32)
	static constexpr const char* kApi = CLAP_WINDOW_API_WIN32;
	static uint64_t parentOf(const clap_window& window) { return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(window.win32)); }
#elif defined(__APPLE__)
	static constexpr const char* kApi = CLAP_WINDOW_API_COCOA;
	static uint64_t parentOf(const clap_window& window) { return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(window.cocoa)); }
#else
	static constexpr const char* kApi = CLAP_WINDOW_API_X11;
	static uint64_t parentOf(const clap_window& window) { return static_cast<uint64_t>(window.x11); }
#endif
	static bool supports(const char* api, bool floating) { return !floating && std::strcmp(api, kApi) == 0; }
	/// Null when this system has no editor, or no window could be made in `parent`. `adopt` is told the parameter a press or a drag is on.
	static std::unique_ptr<Editor> open(Shared& shared, const clap_host& host, uint64_t parent, double scale);
	virtual ~Editor() = default;
	// The editor runs on a thread of its own, as plugin frameworks' editors commonly do: it reads and redraws without waiting on the host.
};

} // namespace demo
