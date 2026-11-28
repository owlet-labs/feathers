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

#include <filesystem>
#include <string>

// A LOADED SHARED LIBRARY, AND THE ONE FILE THAT KNOWS HOW THE PLATFORM LOADS ONE (`module.cpp`). Everything above
// this asks for a path to be opened and a symbol by name.
//
// PER PLATFORM (what \`open\` does; only the Linux row has been run):
//   LINUX    dlopen(RTLD_NOW | RTLD_LOCAL | RTLD_NODELETE).
//   MACOS    a \`.clap\` is a BUNDLE (a directory): \`resolveModuleFile\` finds its executable (Contents/MacOS/<CFBundleExecutable>), which is dlopen'ed with the same flags. A plain file is opened as it is.
//   WINDOWS  LoadLibraryExW on the UTF-16 path with LOAD_WITH_ALTERED_SEARCH_PATH, so a plugin's own DLLs beside it resolve.
// A MODULE IS NEVER UNMAPPED on any of them (Linux: RTLD_NODELETE; macOS: never `dlclose`d, the flag alone did not keep an image there; Windows: no FreeLibrary): a plugin's
// library can leave pointers into itself in process-wide state.

namespace feathers::hosting {

/// **PATHS ARE UTF-8 STRINGS EVERYWHERE ABOVE THE FILESYSTEM** (the scan's identities, the cache, a body's display hint, `Module::open`): `std::filesystem::path::string()` is the ANSI code page on Windows, which breaks a
/// path with a non-ASCII character in it (a user's name), so these two make the conversion explicit. On Linux and macOS they change no byte.
[[nodiscard]] std::string utf8Of(const std::filesystem::path& p);
[[nodiscard]] std::filesystem::path pathOfUtf8(const std::string& s);

/// **THE FILE TO LOAD FOR A PLUGIN PATH.** A path that is a bundle directory (macOS's \`.clap\`) is its executable: \`Contents/MacOS/<CFBundleExecutable>\` from the bundle's \`Contents/Info.plist\` (an XML plist; a
/// binary one, or a missing key, falls back to the bundle's own name without the extension, which is what plugin bundles are built with), or the empty string when the bundle holds no such file. Any other path comes back unchanged.
/// Pure file reading: it runs, and is tested, on every platform.
[[nodiscard]] std::string resolveModuleFile(const std::string& path);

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

	/// **WHETHER THE FILE AT `path` HAS BEEN REPLACED SINCE THIS PROCESS MAPPED IT AND CANNOT BE READ AGAIN**: Windows answers a mapped DLL's path with the image it already holds,
	/// so the file now there is read only by the next process. Always false elsewhere, where a replaced file is opened afresh.
	[[nodiscard]] static bool heldImageIsStale(const std::string& path);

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
