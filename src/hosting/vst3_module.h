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

#include <memory>
#include <string>

// A LOADED VST3 FILE AND THE ONE FILE THAT KNOWS HOW A PLATFORM LOADS ONE (`vst3_module.cpp`). Everything above it asks for a path to be opened and gets the plugin factory, or the reason it could not.
// Nothing here includes a VST3 header: the factory comes back as a bare pointer to the SDK's `IPluginFactory`, which the caller treats as the SDK does.
//
// PER PLATFORM (what `load` does; only the Linux row has been run, macOS and Windows are compiled by the public CI before anything else is claimed of them):
//   LINUX    <bundle>.vst3/Contents/<machine>-linux/<name>.so, dlopen(RTLD_NOW | RTLD_LOCAL | RTLD_NODELETE); the module's `ModuleEntry(handle)`, then `GetPluginFactory`.
//   MACOS    a bundle: CFBundleCreate, the executable loaded through the bundle, `bundleEntry(CFBundleRef)`, then `GetPluginFactory`.
//   WINDOWS  <bundle>.vst3/Contents/<arch>-win/<name>.vst3, or the file itself where a plugin is one DLL; LoadLibraryExW with LOAD_WITH_ALTERED_SEARCH_PATH, the optional `InitDll`, then `GetPluginFactory`.
// A FILE IS NEVER UNMAPPED on any of them (a plugin's library can leave pointers into itself in process-wide state), so `ModuleExit`/`bundleExit`/`ExitDll` are not called either.

namespace feathers::hosting {

class Vst3Library {
public:
	~Vst3Library();
	Vst3Library(const Vst3Library&) = delete;
	Vst3Library& operator=(const Vst3Library&) = delete;

	/// THE FILE AT `path`, loaded once per path and kept for the life of the process; on failure null, and `error` says why. MESSAGE THREAD (a plugin's entry point runs here).
	[[nodiscard]] static std::shared_ptr<Vst3Library> load(const std::string& path, std::string* error);

	/// ITS `IPluginFactory*`. The library holds one reference for ever; a caller that keeps the pointer takes its own.
	[[nodiscard]] void* factory() const noexcept { return factory_; }

	/// AN EXPORTED SYMBOL BY NAME, or null (a test finds the hooks of its fixture this way; no plugin is asked for anything but its entry points).
	[[nodiscard]] void* symbol(const char* name) const noexcept;

	/// THE FILE A BUNDLE PATH NAMES ON THIS PLATFORM, for the loader and for tests: empty when the layout does not hold one. Pure path work.
	[[nodiscard]] static std::string binaryOf(const std::string& bundle);

	/// WHETHER THE FILE AT `path` WAS CHANGED SINCE THIS PROCESS LOADED IT (its binary's size or time differs from what was loaded): the image still mapped is the old one, so what a scan would read from
	/// it is the old file's, and must not be recorded under the new file's time. False for a file this process never loaded.
	[[nodiscard]] static bool heldImageIsStale(const std::string& path);

private:
	Vst3Library() = default;
	void* handle_ = nullptr; // dlopen handle, HMODULE, or CFBundleRef
	void* factory_ = nullptr;
	uint64_t size_ = 0;  // the binary's, when it was loaded
	int64_t mtime_ = 0;
};

} // namespace feathers::hosting
