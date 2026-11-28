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

#include "hosting/module.h"

#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace feathers::hosting {

#if defined(_WIN32)

bool Module::open(const std::string& path, std::string& error) {
	close();
	handle_ = static_cast<void*>(LoadLibraryA(path.c_str()));
	if (handle_ == nullptr) {
		error = "LoadLibrary failed for " + path;
		return false;
	}
	return true;
}

void Module::close() noexcept {
	if (handle_ != nullptr) {
		FreeLibrary(static_cast<HMODULE>(handle_));
		handle_ = nullptr;
	}
}

void* Module::symbol(const char* name) const noexcept {
	return handle_ == nullptr ? nullptr : reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(handle_), name));
}

#else

bool Module::open(const std::string& path, std::string& error) {
	close();
	// LOCAL AND NOW: the plugin's symbols stay out of ours, and a missing dependency fails here, not in the middle of a block.
	handle_ = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
	if (handle_ == nullptr) {
		const char* why = dlerror();
		error = why != nullptr ? why : ("cannot open " + path);
		return false;
	}
	return true;
}

void Module::close() noexcept {
	if (handle_ != nullptr) {
		dlclose(handle_);
		handle_ = nullptr;
	}
}

void* Module::symbol(const char* name) const noexcept {
	return handle_ == nullptr ? nullptr : dlsym(handle_, name);
}

#endif

} // namespace feathers::hosting
