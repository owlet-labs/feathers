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
#include <sys/stat.h>

#include <map>
#include <mutex>
#include <utility>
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

namespace {

/// THE NAME TO HAND THE LOADER FOR THE FILE AT `path` AS IT IS NOW. Images are never unmapped (below), and the loader answers a name it has seen with the image it already holds
/// without looking at the file: a file replaced on disk (an update: a new inode) would never be read again in this process. A replaced file is therefore asked for under another
/// spelling of the same path ("dir/./name"), which the loader opens and, finding a file it does not hold, maps.
std::string loaderName(const std::string& path) {
	struct Seen {
		std::pair<dev_t, ino_t> file;
		size_t replaced = 0;
	};
	static std::mutex mutex;
	static std::map<std::string, Seen> seen;
	struct stat st {};
	const size_t slash = path.rfind('/');
	if (slash == std::string::npos || ::stat(path.c_str(), &st) != 0) {
		return path;
	}
	const std::pair<dev_t, ino_t> file { st.st_dev, st.st_ino };
	std::lock_guard lock(mutex);
	Seen& s = seen.try_emplace(path, Seen { file }).first->second;
	if (s.file != file) {
		s.file = file;
		++s.replaced;
	}
	std::string name = path.substr(0, slash + 1);
	for (size_t i = 0; i < s.replaced; ++i) {
		name += "./";
	}
	return name + path.substr(slash + 1);
}

} // namespace

bool Module::open(const std::string& path, std::string& error) {
	close();
	// LOCAL AND NOW: the plugin's symbols stay out of ours, and a missing dependency fails here, not in the middle of a block.
	// AND NEVER UNMAPPED: a plugin's library can leave pointers into itself in process-wide state (MEASURED with Conduit: after
	// `dlclose` a later `std::cout <<` from the next load of it crashed, the stream's locale facets pointing into the unmapped image,
	// and only when the next load landed at a different address). RTLD_NODELETE keeps the image mapped past `dlclose`, as hosts
	// that reload plugins do; the cost is the file's pages staying resident.
	int flags = RTLD_NOW | RTLD_LOCAL;
#ifdef RTLD_NODELETE
	flags |= RTLD_NODELETE;
#endif
	handle_ = dlopen(loaderName(path).c_str(), flags);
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
