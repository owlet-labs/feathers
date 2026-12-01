// SPDX-License-Identifier: MIT
//
// The editor as the plugin sees it; one implementation per windowing system.

#pragma once

#include "demo.h"

#include <cstdint>
#include <memory>

namespace demo {

class Editor {
public:
	static constexpr uint32_t kWidth = 560;
	static constexpr uint32_t kHeight = 320;
	/// Null when this system has no editor, or no window could be made in `parent`. `adopt` is told the parameter a press or a drag is on.
	static std::unique_ptr<Editor> open(Shared& shared, const clap_host& host, uint64_t parent, double scale);
	virtual ~Editor() = default;
	// The editor runs on a thread of its own, as plugin frameworks' editors commonly do: it reads and redraws without waiting on the host.
};

} // namespace demo
