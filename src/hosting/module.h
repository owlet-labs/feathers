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

#include <string>

// A LOADED SHARED LIBRARY, AND THE ONE FILE THAT KNOWS HOW THE PLATFORM LOADS ONE (`module.cpp`). Everything above
// this asks for a path to be opened and a symbol by name; macOS bundles and Windows DLLs follow by editing that file alone.

namespace feathers::hosting {

class Module {
public:
	Module() = default;
	~Module() { close(); }
	Module(const Module&) = delete;
	Module& operator=(const Module&) = delete;
	Module(Module&& other) noexcept : handle_(other.handle_) { other.handle_ = nullptr; }
	Module& operator=(Module&& other) noexcept {
		if (this != &other) {
			close();
			handle_ = other.handle_;
			other.handle_ = nullptr;
		}
		return *this;
	}

	/// OPEN THE FILE AT `path`; on failure `error` says why and the module stays closed.
	[[nodiscard]] bool open(const std::string& path, std::string& error);
	void close() noexcept;
	[[nodiscard]] bool isOpen() const noexcept { return handle_ != nullptr; }
	/// THE SYMBOL BY NAME, or null.
	[[nodiscard]] void* symbol(const char* name) const noexcept;

private:
	void* handle_ = nullptr;
};

} // namespace feathers::hosting
