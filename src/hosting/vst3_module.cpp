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

#include "hosting/vst3_module.h"

#include "pluginterfaces/base/ipluginbase.h"

#include <filesystem>
#include <map>
#include <mutex>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#else
#include <dlfcn.h>
#include <sys/utsname.h>
#endif

namespace feathers::hosting {

namespace {

namespace fs = std::filesystem;

using GetFactoryFn = Steinberg::IPluginFactory* (*)();

// (Every caller sits under a platform guard, so a build for a platform with none of them would leave it unused.)
[[maybe_unused]] std::string stemOf(const std::string& bundle) {
	fs::path p(bundle);
	if (p.filename().empty()) {
		p = p.parent_path(); // a trailing separator
	}
	return p.stem().string();
}

#if defined(_WIN32)
const char* architecture() {
#if defined(_M_ARM64EC)
	return "arm64ec-win";
#elif defined(_M_ARM64)
	return "arm64-win";
#elif defined(_M_X64)
	return "x86_64-win";
#else
	return "x86-win";
#endif
}
std::wstring wideOf(const std::string& utf8) {
	if (utf8.empty()) {
		return {};
	}
	const int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
	std::wstring w(static_cast<size_t>(n), L'\0');
	MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), w.data(), n);
	return w;
}
std::string lastError() { return "error " + std::to_string(GetLastError()); }
#endif

} // namespace

std::string Vst3Library::binaryOf(const std::string& bundle) {
	std::error_code ec;
	const fs::path root(bundle);
#if defined(_WIN32)
	if (fs::is_regular_file(root, ec)) {
		return bundle; // a plugin that is one DLL
	}
	const fs::path inner = root / "Contents" / architecture() / (stemOf(bundle) + ".vst3");
	return fs::is_regular_file(inner, ec) ? inner.string() : std::string();
#elif defined(__APPLE__)
	// The bundle is loaded as a bundle; the file inside is only named here for tests: Contents/MacOS/<name> (the bundle's own name, as plugin bundles are built).
	// A BUNDLE HOLDS A BINARY: the file named for the bundle, else the one file the folder holds (a bundle's plist may name its executable otherwise). A folder with neither is no plugin.
	const fs::path macos = root / "Contents" / "MacOS";
	if (!fs::is_directory(root, ec)) {
		return {};
	}
	const fs::path inner = macos / stemOf(bundle);
	if (fs::is_regular_file(inner, ec)) {
		return inner.string();
	}
	std::vector<std::string> files;
	for (fs::directory_iterator it(macos, ec), end; !ec && it != end; it.increment(ec)) {
		if (it->is_regular_file(ec)) {
			files.push_back(it->path().string());
		}
	}
	return files.size() == 1 ? files[0] : std::string();
#else
	utsname u {};
	if (uname(&u) != 0) {
		return {};
	}
	const fs::path inner = root / "Contents" / (std::string(u.machine) + "-linux") / (stemOf(bundle) + ".so");
	return fs::is_regular_file(inner, ec) ? inner.string() : std::string();
#endif
}

void* Vst3Library::symbol(const char* name) const noexcept {
	if (handle_ == nullptr) {
		return nullptr;
	}
#if defined(_WIN32)
	return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(handle_), name));
#elif defined(__APPLE__)
	CFStringRef key = CFStringCreateWithCString(kCFAllocatorDefault, name, kCFStringEncodingUTF8);
	void* s = key != nullptr ? CFBundleGetFunctionPointerForName(static_cast<CFBundleRef>(handle_), key) : nullptr;
	if (key != nullptr) {
		CFRelease(key);
	}
	return s;
#else
	return dlsym(handle_, name);
#endif
}

Vst3Library::~Vst3Library() = default; // never unmapped: see the header

namespace {
std::mutex& loadedMutex() {
	static std::mutex mutex;
	return mutex;
}
std::map<std::string, std::shared_ptr<Vst3Library>>& loadedLibraries() {
	static std::map<std::string, std::shared_ptr<Vst3Library>> loaded;
	return loaded;
}
void stampOf(const std::string& file, uint64_t* size, int64_t* mtime) {
	std::error_code ec;
	const std::filesystem::path p(std::u8string(reinterpret_cast<const char8_t*>(file.data()), file.size()));
	*size = std::filesystem::file_size(p, ec);
	const auto t = std::filesystem::last_write_time(p, ec);
	*mtime = ec ? 0 : static_cast<int64_t>(t.time_since_epoch().count());
}
} // namespace

bool Vst3Library::heldImageIsStale(const std::string& path) {
	std::shared_ptr<Vst3Library> held;
	{
		const std::lock_guard<std::mutex> lock(loadedMutex());
		const auto it = loadedLibraries().find(path);
		if (it == loadedLibraries().end()) {
			return false;
		}
		held = it->second;
	}
	uint64_t size = 0;
	int64_t mtime = 0;
	stampOf(binaryOf(path), &size, &mtime);
	return size != held->size_ || mtime != held->mtime_;
}

std::shared_ptr<Vst3Library> Vst3Library::load(const std::string& path, std::string* error) {
	auto& loaded = loadedLibraries();
	const std::lock_guard<std::mutex> lock(loadedMutex());
	if (const auto it = loaded.find(path); it != loaded.end()) {
		return it->second;
	}
	auto fail = [&](const std::string& why) -> std::shared_ptr<Vst3Library> {
		if (error != nullptr) {
			*error = why;
		}
		return nullptr;
	};
	std::shared_ptr<Vst3Library> lib(new Vst3Library());
#if defined(_WIN32)
	const std::string file = binaryOf(path);
	if (file.empty()) {
		return fail(path + " is not a VST3 file or bundle for " + architecture());
	}
	HMODULE h = LoadLibraryExW(wideOf(file).c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
	if (h == nullptr) {
		return fail("LoadLibraryExW failed for " + file + ": " + lastError());
	}
	lib->handle_ = h;
	using InitFn = bool (*)();
	if (auto init = reinterpret_cast<InitFn>(GetProcAddress(h, "InitDll")); init != nullptr && !init()) {
		return fail("InitDll refused");
	}
#elif defined(__APPLE__)
	std::error_code ec;
	if (!fs::is_directory(fs::path(path), ec)) {
		return fail(path + " is not a bundle directory");
	}
	CFURLRef url = CFURLCreateFromFileSystemRepresentation(kCFAllocatorDefault, reinterpret_cast<const UInt8*>(path.c_str()), static_cast<CFIndex>(path.size()), true);
	if (url == nullptr) {
		return fail("cannot make a URL of " + path);
	}
	CFBundleRef bundle = CFBundleCreate(kCFAllocatorDefault, url);
	CFRelease(url);
	if (bundle == nullptr) {
		return fail("CFBundleCreate failed for " + path);
	}
	CFErrorRef cfError = nullptr;
	if (!CFBundleLoadExecutableAndReturnError(bundle, &cfError)) {
		std::string why;
		if (cfError != nullptr) {
			if (CFStringRef text = CFErrorCopyDescription(cfError); text != nullptr) {
				char buffer[1024] = {};
				if (CFStringGetCString(text, buffer, sizeof buffer, kCFStringEncodingUTF8)) {
					why = std::string(": ") + buffer;
				}
				CFRelease(text);
			}
			CFRelease(cfError);
		}
		CFRelease(bundle);
		return fail("the bundle's executable cannot be loaded: " + path + why);
	}
	lib->handle_ = bundle; // kept for ever
	using EntryFn = bool (*)(CFBundleRef);
	auto entry = reinterpret_cast<EntryFn>(lib->symbol("bundleEntry"));
	if (entry == nullptr) {
		return fail("the bundle exports no bundleEntry: " + path);
	}
	if (!entry(bundle)) {
		return fail("bundleEntry refused");
	}
#else
	const std::string file = binaryOf(path);
	if (file.empty()) {
		return fail(path + " is not a VST3 bundle for this machine (Contents/<machine>-linux/<name>.so)");
	}
	void* h = dlopen(file.c_str(), RTLD_NOW | RTLD_LOCAL | RTLD_NODELETE);
	if (h == nullptr) {
		const char* why = dlerror();
		return fail("cannot load " + file + ": " + (why != nullptr ? why : "unknown"));
	}
	lib->handle_ = h;
	using EntryFn = bool (*)(void*);
	if (auto entry = reinterpret_cast<EntryFn>(dlsym(h, "ModuleEntry")); entry != nullptr && !entry(h)) {
		return fail("ModuleEntry refused");
	}
#endif
	auto getFactory = reinterpret_cast<GetFactoryFn>(lib->symbol("GetPluginFactory"));
	if (getFactory == nullptr) {
		return fail("the file exports no GetPluginFactory");
	}
	Steinberg::IPluginFactory* f = getFactory(); // one reference, ours for ever
	if (f == nullptr) {
		return fail("GetPluginFactory returned nothing");
	}
	lib->factory_ = f;
	stampOf(binaryOf(path), &lib->size_, &lib->mtime_);
	loaded[path] = lib;
	return lib;
}

} // namespace feathers::hosting
