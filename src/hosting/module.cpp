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

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <utility>

#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#include <sys/stat.h>
#endif

namespace feathers::hosting {

std::string utf8Of(const std::filesystem::path& p) {
	const std::u8string u = p.u8string();
	return std::string(reinterpret_cast<const char*>(u.data()), u.size());
}

std::filesystem::path pathOfUtf8(const std::string& s) {
	return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}

std::string resolveModuleFile(const std::string& path) {
	namespace fs = std::filesystem;
	std::error_code ec;
	const fs::path bundle = pathOfUtf8(path);
	if (!fs::is_directory(bundle, ec)) {
		return path; // a plain file: as it is
	}
	const fs::path macos = bundle / "Contents" / "MacOS";
	std::string name;
	{
		std::ifstream in(bundle / "Contents" / "Info.plist");
		std::stringstream text;
		text << in.rdbuf();
		const std::string plist = text.str();
		const std::string key = "<key>CFBundleExecutable</key>";
		if (const size_t at = plist.find(key); at != std::string::npos) {
			const size_t open = plist.find("<string>", at + key.size());
			const size_t close = open == std::string::npos ? std::string::npos : plist.find("</string>", open);
			if (open != std::string::npos && close != std::string::npos) {
				name = plist.substr(open + 8, close - (open + 8));
			}
		}
	}
	if (name.empty()) {
		name = utf8Of(bundle.stem()); // the bundle's own name
	}
	const fs::path exe = macos / pathOfUtf8(name);
	return fs::is_regular_file(exe, ec) ? utf8Of(exe) : std::string {};
}

#if defined(_WIN32)

namespace {
std::wstring wide(const std::string& utf8) {
	if (utf8.empty()) {
		return {};
	}
	const int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
	std::wstring out(static_cast<size_t>(n > 0 ? n : 0), L'\0');
	if (n > 0) {
		MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), n);
	}
	return out;
}

/// WHICH FILE a path names now, by volume and file index: the same through a change of its times, another once the file is replaced.
using FileIdentity = std::pair<uint64_t, uint64_t>;

bool identityOf(const std::string& file, FileIdentity* out) {
	const HANDLE h = CreateFileW(wide(file).c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (h == INVALID_HANDLE_VALUE) {
		return false;
	}
	BY_HANDLE_FILE_INFORMATION info {};
	const bool read = GetFileInformationByHandle(h, &info) != 0;
	CloseHandle(h);
	if (read) {
		*out = { info.dwVolumeSerialNumber, (static_cast<uint64_t>(info.nFileIndexHigh) << 32) | info.nFileIndexLow };
	}
	return read;
}

std::mutex& mappedMutex() {
	static std::mutex mutex;
	return mutex;
}

/// EVERY FILE THIS PROCESS HAS MAPPED, as it was the first time (images are never freed, so the first is the one every later load answers with).
std::map<std::string, FileIdentity>& mappedFiles() {
	static std::map<std::string, FileIdentity> files;
	return files;
}
} // namespace

bool Module::heldImageIsStale(const std::string& path) {
	const std::string file = resolveModuleFile(path);
	FileIdentity now;
	if (file.empty() || !identityOf(file, &now)) {
		return false;
	}
	const std::lock_guard lock(mappedMutex());
	const auto held = mappedFiles().find(file);
	return held != mappedFiles().end() && held->second != now;
}

bool Module::open(const std::string& path, std::string& error) {
	close();
	// A BUNDLE DIRECTORY (what a scan hands over for one) IS ITS EXECUTABLE here too; a plain DLL path is itself.
	const std::string file = resolveModuleFile(path);
	if (file.empty()) {
		error = "no executable inside the bundle " + path;
		return false;
	}
	// UTF-16 PATH, and the DLL's own directory searched for its dependencies (a plugin ships its helper DLLs beside it).
	// A NAME WITH NO EXTENSION (a bundle's executable) TAKES A TRAILING DOT, or the loader appends ".dll" to it.
	const std::string asked = pathOfUtf8(file).has_extension() ? file : file + ".";
	handle_ = static_cast<void*>(LoadLibraryExW(wide(asked).c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH));
	if (handle_ == nullptr) {
		error = "LoadLibrary failed for " + path + " (error " + std::to_string(static_cast<unsigned long>(GetLastError())) + ")";
		return false;
	}
	if (FileIdentity identity; identityOf(file, &identity)) {
		const std::lock_guard lock(mappedMutex());
		mappedFiles().try_emplace(file, identity);
	}
	return true;
}

void Module::close() noexcept {
	// NEVER FreeLibrary: a plugin's DLL can leave pointers into itself in process-wide state (see the header). The handle is forgotten; the image stays mapped for the life of the process.
	handle_ = nullptr;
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

bool Module::heldImageIsStale(const std::string&) { return false; } // a replaced file is opened afresh (`loaderName`)

bool Module::open(const std::string& path, std::string& error) {
	close();
	// A macOS BUNDLE IS ITS EXECUTABLE; elsewhere (and for a plain file) the path is the file.
	const std::string file = resolveModuleFile(path);
	if (file.empty()) {
		error = "no executable inside the bundle " + path;
		return false;
	}
	// LOCAL AND NOW: the plugin's symbols stay out of ours, and a missing dependency fails here, not in the middle of a block.
	// AND NEVER UNMAPPED: a plugin's library can leave pointers into itself in process-wide state (MEASURED with Conduit: after
	// `dlclose` a later `std::cout <<` from the next load of it crashed, the stream's locale facets pointing into the unmapped image,
	// and only when the next load landed at a different address). RTLD_NODELETE keeps the image mapped past `dlclose`, as hosts
	// that reload plugins do; the cost is the file's pages staying resident.
	int flags = RTLD_NOW | RTLD_LOCAL;
#ifdef RTLD_NODELETE
	flags |= RTLD_NODELETE;
#endif
	handle_ = dlopen(loaderName(file).c_str(), flags);
	if (handle_ == nullptr) {
		const char* why = dlerror();
		error = why != nullptr ? why : ("cannot open " + file);
		return false;
	}
	return true;
}

void Module::close() noexcept {
#if !defined(__APPLE__)
	if (handle_ != nullptr) {
		dlclose(handle_);
	}
#endif
	// macOS KEEPS THE REFERENCE: with RTLD_NODELETE alone an image closed there did not stay mapped, and the next load started it again.
	handle_ = nullptr;
}

void* Module::symbol(const char* name) const noexcept {
	return handle_ == nullptr ? nullptr : dlsym(handle_, name);
}

#endif

} // namespace feathers::hosting
