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

#include "hosting/plugin_directory.h"

#include "hosting/module.h"
#include "hosting/process_scanner.h"
#include "hosting/scan_core.h"
#if defined(FEATHERS_HOST_VST3)
#include "hosting/vst3_module.h"
#include "hosting/vst3_scanner.h"
#endif

#include <clap/clap.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <fstream>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <csignal>
#include <unistd.h>
#endif
#include <map>
#include <sstream>

namespace feathers::hosting {

// A CONSTANT, so the flag below is constant-initialised: a test binary's own static initialiser that sets it must not be overwritten by this unit's initialiser running later.
#ifdef FEATHERS_DIAGNOSTIC
inline constexpr bool kBuildDefault = true;
#else
inline constexpr bool kBuildDefault = false;
#endif
bool hostingDefault() noexcept { return kBuildDefault; }


namespace fs = std::filesystem;

namespace {

/// THE REASON A SENTINEL LEFT BEHIND GIVES, and the generation of the sentinel and blocklist format that makes it honest (see `openGuarded`).
constexpr const char* kFirstOpenReason = "[crash] the process ended while this plugin was being opened for the first time (created, initialised or activated); if the host was only closed at that moment, Retry clears this";

long currentProcessId() {
#if defined(_WIN32)
	return static_cast<long>(::GetCurrentProcessId());
#else
	return static_cast<long>(::getpid());
#endif
}

/// WHETHER A PROCESS IS STILL RUNNING: a first-open sentinel of a live process is that process mid-open (another instance, another host), never a crash.
bool processAlive(long pid) {
	if (pid <= 0) {
		return false;
	}
#if defined(_WIN32)
	HANDLE h = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
	if (h == nullptr) {
		return false;
	}
	DWORD code = 0;
	const bool alive = ::GetExitCodeProcess(h, &code) != 0 && code == STILL_ACTIVE;
	::CloseHandle(h);
	return alive;
#else
	return ::kill(static_cast<pid_t>(pid), 0) == 0 || errno == EPERM;
#endif
}
constexpr const char* kCrashReason = "the process ended while this file was being scanned (it most likely crashed)";
constexpr const char* kScanGeneration = "2";

/// TRUE ON THE SCAN THREAD ONLY: its reads are handed to the main thread (`PluginDirectory::readFile`).
thread_local bool tOnScanThread = false;

std::atomic<bool> gVst3Hostable { true }; // a case's way to be a build that cannot host it
std::atomic<bool> gHostingEnabled { kBuildDefault }; // the build's default until an editor applies the user's preference: the scan runs in-process
std::atomic<PluginDirectory*> gTestDirectory { nullptr };

/// A FIELD OF A LINE: tabs and newlines are the file's own, so they are spaces inside a value.
std::string clean(std::string s) {
	std::replace_if(s.begin(), s.end(), [](char c) { return c == '\t' || c == '\n' || c == '\r'; }, ' ');
	return s;
}

std::vector<std::string> split(const std::string& line, char sep) {
	std::vector<std::string> out;
	std::string field;
	std::istringstream in(line);
	while (std::getline(in, field, sep)) {
		out.push_back(field);
	}
	if (!line.empty() && line.back() == sep) {
		out.emplace_back();
	}
	return out;
}

std::string join(const std::vector<std::string>& v, char sep) {
	std::string out;
	for (size_t i = 0; i < v.size(); ++i) {
		out += (i == 0 ? "" : std::string(1, sep)) + clean(v[i]);
	}
	return out;
}

bool has(const std::vector<std::string>& features, const char* f) {
	return std::find(features.begin(), features.end(), f) != features.end();
}

/// WHAT THE DEVICE CAN HOST, from the features alone (see `PluginInfo::supported`): an audio effect, or an instrument. Run on every entry as it is made and as it is read back.
std::string lowerExt(const std::string& path) {
	std::string ext = utf8Of(pathOfUtf8(path).extension());
	std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	return ext;
}

void classify(PluginInfo& p) {
	p.format = lowerExt(p.path) == ".vst3" ? "vst3" : "clap";
	const bool effect = has(p.features, CLAP_PLUGIN_FEATURE_AUDIO_EFFECT);
	const bool instrument = has(p.features, CLAP_PLUGIN_FEATURE_INSTRUMENT);
	const bool kind = effect || instrument;
	p.supported = kind && formatHostable(p.format); // a cache written by a build that hosted more is read by one that hosts less: what it cannot open is not offered
	p.note = p.supported ? "" : kind ? "a plugin format this build cannot host" : has(p.features, CLAP_PLUGIN_FEATURE_NOTE_EFFECT) ? "a note effect: the Plugin device has no note road for it yet" : "not an audio effect or an instrument";
}

/// THE FILE A PLUGIN PATH LOADS: a bundle's executable, for every format (a .vst3 bundle's is found by its own layout).
std::string moduleFileOf(const std::string& path) {
#if defined(FEATHERS_HOST_VST3)
	if (lowerExt(path) == ".vst3") {
		const std::string binary = Vst3Library::binaryOf(path);
		return binary.empty() ? path : binary;
	}
#endif
	return resolveModuleFile(path);
}

/// A FILE REPLACED UNDER AN IMAGE THIS PROCESS STILL HOLDS: it cannot be read now, and is read at the next start.
bool imageIsStale(const std::string& path) {
#if defined(FEATHERS_HOST_VST3)
	if (lowerExt(path) == ".vst3") {
		return Vst3Library::heldImageIsStale(path);
	}
#endif
	return Module::heldImageIsStale(path);
}

int64_t mtimeOf(const fs::path& p) {
	std::error_code ec;
	const auto t = fs::last_write_time(p, ec);
	return ec ? 0 : static_cast<int64_t>(t.time_since_epoch().count());
}

/// THE FILES A SEARCH PATH HOLDS THAT ARE PLUGINS: every `.clap` below it, bytewise ordered. (A macOS bundle is a directory; its binary is the file to open.)
void collect(const fs::path& root, std::vector<fs::path>* out) {
	std::error_code ec;
	if (!fs::is_directory(root, ec)) {
		return;
	}
	std::vector<fs::path> found;
	for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
		const fs::path& p = it->path();
		if (p.extension() != ".clap") {
			if (lowerExt(utf8Of(p)) == ".vst3" && it->is_directory(ec)) {
				it.disable_recursion_pending(); // a VST3 bundle is another format's plugin: not walked into
			}
			continue;
		}
		// A BUNDLE (macOS's .clap directory) IS ONE PLUGIN FILE, named by the bundle's path: its executable is found by `resolveModuleFile` when it is read. It is not walked into.
		if (it->is_directory(ec)) {
			it.disable_recursion_pending();
			if (!resolveModuleFile(utf8Of(p)).empty()) {
				found.push_back(p);
			}
			continue;
		}
		if (it->is_regular_file(ec)) {
			found.push_back(p);
		}
	}
	std::sort(found.begin(), found.end(), [](const fs::path& a, const fs::path& b) { return utf8Of(a) < utf8Of(b); });
	out->insert(out->end(), found.begin(), found.end());
}

class InProcessScanner final : public FileScanner {
public:
	bool scan(const std::string& path, std::vector<PluginInfo>* out, std::string* error) override { return readDescriptors(path, out, error, nullptr); }
};

} // namespace

std::unique_ptr<FileScanner> makeInProcessScanner() { return std::make_unique<InProcessScanner>(); }

bool hostingEnabled() noexcept { return gHostingEnabled.load(); }
void setHostingEnabled(bool on) noexcept { gHostingEnabled.store(on); }

bool isOurOwn(const std::string& pluginId, const std::string& path) {
	if (pluginId.rfind("com.owlet.feathers", 0) == 0) {
		return true;
	}
	std::string stem = utf8Of(pathOfUtf8(path).stem());
	std::transform(stem.begin(), stem.end(), stem.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	return stem == "feathers" || stem.rfind("feathers-", 0) == 0; // feathers.clap, feathers-chain.clap, ... (the test probes are feathers_clap_probe*)
}

//------------------------------------------------------------------------------------------------//
// WHERE THINGS ARE                                                                                 //
//------------------------------------------------------------------------------------------------//

fs::path userCacheDir() {
#if defined(_WIN32)
	if (const char* local = std::getenv("LOCALAPPDATA"); local != nullptr && local[0] != '\0') {
		return fs::path(local) / "Feathers" / "Cache";
	}
	return {};
#elif defined(__APPLE__)
	if (const char* home = std::getenv("HOME"); home != nullptr && home[0] != '\0') {
		return fs::path(home) / "Library" / "Caches" / "Feathers";
	}
	return {};
#else
	if (const char* xdg = std::getenv("XDG_CACHE_HOME"); xdg != nullptr && xdg[0] != '\0') {
		return fs::path(xdg) / "feathers";
	}
	if (const char* home = std::getenv("HOME"); home != nullptr && home[0] != '\0') {
		return fs::path(home) / ".cache" / "feathers";
	}
	return {};
#endif
}

fs::path userConfigDir() {
#if defined(_WIN32)
	if (const char* local = std::getenv("LOCALAPPDATA"); local != nullptr && local[0] != '\0') {
		return fs::path(local) / "Feathers";
	}
	return {};
#else
	// WHERE THE EDITOR'S PREFERENCES ARE (`EditorPrefs::path`): XDG_CONFIG_HOME, else ~/.config, on Linux and macOS alike.
	if (const char* xdg = std::getenv("XDG_CONFIG_HOME"); xdg != nullptr && xdg[0] != '\0') {
		return fs::path(xdg) / "feathers";
	}
	if (const char* home = std::getenv("HOME"); home != nullptr && home[0] != '\0') {
		return fs::path(home) / ".config" / "feathers";
	}
	return {};
#endif
}

std::vector<fs::path> clapSearchPaths() {
	std::vector<fs::path> out;
#if defined(_WIN32)
	if (const char* c = std::getenv("COMMONPROGRAMFILES"); c != nullptr && c[0] != '\0') {
		out.push_back(fs::path(c) / "CLAP");
	}
	if (const char* l = std::getenv("LOCALAPPDATA"); l != nullptr && l[0] != '\0') {
		out.push_back(fs::path(l) / "Programs" / "Common" / "CLAP");
	}
	constexpr char kSep = ';';
#elif defined(__APPLE__)
	out.push_back("/Library/Audio/Plug-Ins/CLAP");
	if (const char* home = std::getenv("HOME"); home != nullptr && home[0] != '\0') {
		out.push_back(fs::path(home) / "Library" / "Audio" / "Plug-Ins" / "CLAP");
	}
	constexpr char kSep = ':';
#else
	out.push_back("/usr/lib/clap");
	if (const char* home = std::getenv("HOME"); home != nullptr && home[0] != '\0') {
		out.push_back(fs::path(home) / ".clap");
	}
	constexpr char kSep = ':';
#endif
	if (const char* extra = std::getenv("CLAP_PATH"); extra != nullptr && extra[0] != '\0') {
		for (const std::string& p : split(extra, kSep)) {
			if (!p.empty()) {
				out.emplace_back(p);
			}
		}
	}
	return out;
}

DirectoryPaths defaultPaths() {
	DirectoryPaths p;
	const fs::path cache = userCacheDir();
	const fs::path config = userConfigDir();
	if (!cache.empty()) {
		p.cacheFile = cache / "plugin-scan.cache";
		p.sentinelFile = cache / "plugin-scan.sentinel";
		p.firstOpenFile = cache / "plugin-first-open.sentinel";
		p.openedFile = cache / "plugin-opened.txt";
	}
	if (!config.empty()) {
		p.blocklistFile = config / "plugin-blocklist.txt";
	}
	p.searchPaths = clapSearchPaths();
#if defined(FEATHERS_HOST_VST3)
	for (fs::path& v : vst3SearchPaths()) {
		p.searchPaths.push_back(std::move(v));
	}
#endif
	return p;
}

//------------------------------------------------------------------------------------------------//
// THE DIRECTORY                                                                                    //
//------------------------------------------------------------------------------------------------//

PluginDirectory::PluginDirectory(DirectoryPaths paths, std::unique_ptr<FileScanner> scanner)
    : paths_(std::move(paths)), scanner_(std::move(scanner)) {
	if (!paths_.firstOpenFile.empty()) {
		static std::atomic<unsigned> instances { 0 };
		firstOpenOwn_ = paths_.firstOpenFile;
		firstOpenOwn_ += "." + std::to_string(static_cast<long>(currentProcessId())) + "-" + std::to_string(instances.fetch_add(1));
	}
#if defined(FEATHERS_HOST_VST3)
	otherScanners_.emplace_back(".vst3", makeVst3Scanner());
#endif
}

bool PluginDirectory::setScannerFor(const std::string& extension, std::unique_ptr<FileScanner> scanner) {
	std::lock_guard lock(mutex_);
	if (scanning_.load() || scanRunning_.load()) {
		return false; // the scan thread holds the scanner it was handed: nothing is replaced under it
	}
	for (auto& [ext, s] : otherScanners_) {
		if (ext == extension) {
			s = std::move(scanner);
			return true;
		}
	}
	otherScanners_.emplace_back(extension, std::move(scanner));
	return true;
}

FileScanner& PluginDirectory::inProcessFor(const std::string& path) {
	FileScanner& chosen = scannerFor(path);
	return chosen.isolated() ? *fallback_ : chosen;
}

std::string PluginDirectory::scanRoad() const {
	const std::lock_guard lock(mutex_);
	return roadNote_.empty() ? (scanner_ != nullptr ? scanner_->road() : std::string {}) : roadNote_;
}

ScanVerdict FileScanner::read(const std::string& path) {
	ScanVerdict v;
	std::string error;
	if (!scan(path, &v.plugins, &error)) {
		v.kind = ScanVerdict::Kind::Refused;
	}
	v.reason = error;
	return v;
}

FileScanner& PluginDirectory::scannerFor(const std::string& path) {
	const std::string ext = lowerExt(path);
	std::lock_guard lock(mutex_);
	for (auto& [e, s] : otherScanners_) {
		if (e == ext && s != nullptr) {
			return *s;
		}
	}
	return *scanner_;
}

PluginDirectory::~PluginDirectory() {
	// NO PLUGIN CODE RUNS FROM A DESTRUCTOR: the scan thread is told to stop and its pending hand-off is refused.
	{
		const std::lock_guard lock(handoffMutex_);
		stopping_ = true;
	}
	handoffCv_.notify_all();
	if (worker_.joinable()) {
		worker_.join();
	}
}

void PluginDirectory::load() {
	std::lock_guard lock(mutex_);
	files_.clear();
	blocked_.clear();
	if (!paths_.cacheFile.empty()) {
		std::ifstream in(paths_.cacheFile);
		std::string line;
		while (std::getline(in, line)) {
			const std::vector<std::string> f = split(line, '\t');
			if (f.empty()) {
				continue;
			}
			if (f[0] == "file" && f.size() >= 5) {
				FileEntry e;
				e.path = f[1];
				e.size = std::strtoull(f[2].c_str(), nullptr, 10);
				e.mtime = std::strtoll(f[3].c_str(), nullptr, 10);
				e.error = f[4];
				files_.push_back(std::move(e));
			}
			else if (f[0] == "plugin" && f.size() >= 9 && !files_.empty()) {
				PluginInfo p;
				p.id = f[1];
				p.name = f[2];
				p.vendor = f[3];
				p.version = f[4];
				p.features = split(f[5], ',');
				p.path = files_.back().path;
				classify(p); // from the features, not from what an older build wrote in columns 6 and 7; and the format from the path
				files_.back().plugins.push_back(std::move(p));
			}
		}
	}
	if (!paths_.blocklistFile.empty()) {
		std::ifstream in(paths_.blocklistFile);
		std::string line;
		while (std::getline(in, line)) {
			const std::vector<std::string> f = split(line, '\t');
			if (f.size() >= 4 && f[0] == "block") {
				// A CRASH ENTRY WITHOUT A GENERATION IS FROM A BUILD WHOSE SENTINEL WAS NOT YET HONEST (it was written before the file was opened, so a host that ended while the scan waited
				// named a file nothing had opened): it is dropped, and the file is read again. A user's own block carries another reason and stays.
				if (f.size() < 5 && f[3] == kCrashReason) {
					continue;
				}
				blocked_.push_back({ f[1], std::strtoll(f[2].c_str(), nullptr, 10), f[3] });
			}
		}
	}
	{
		const std::lock_guard open(firstOpenMutex_);
		opened_.clear();
		firstOpenActive_ = false;
		if (!paths_.openedFile.empty()) {
			std::ifstream in(paths_.openedFile);
			std::string line;
			while (std::getline(in, line)) {
				const std::vector<std::string> f = split(line, '\t');
				// THE LIST IS APPEND-ONLY, read in the order written: a later "opened" line for a file replaces its earlier one, a "dropped" line removes it. A list an earlier build wrote whole (one
				// "opened" line a file) reads as it did.
				if (f.size() >= 3 && f[0] == "opened") {
					std::erase_if(opened_, [&](const auto& o) { return o.first == f[1]; });
					opened_.emplace_back(f[1], std::strtoll(f[2].c_str(), nullptr, 10));
				}
				else if (f.size() >= 2 && f[0] == "dropped") {
					std::erase_if(opened_, [&](const auto& o) { return o.first == f[1]; });
				}
			}
		}
		// A FIRST-OPEN SENTINEL LEFT BEHIND names the file whose create, init or activate ended its process: blocklisted like a scan's crash, and no longer "opened". Every instance has a sentinel of its
		// own ("<name>.<pid>-<n>"), and one whose process is still running is that process mid-open, never a crash: it is left alone. (A host that was only closed during a first open looks the
		// same as one that crashed: Retry is the way back.)
		if (!paths_.firstOpenFile.empty()) {
			std::error_code ec;
			const std::string base = paths_.firstOpenFile.filename().string();
			std::vector<fs::path> found;
			for (fs::directory_iterator it(paths_.firstOpenFile.parent_path(), ec), end; !ec && it != end; it.increment(ec)) {
				const std::string name = it->path().filename().string();
				if (name == base || name.rfind(base + ".", 0) == 0) {
					found.push_back(it->path());
				}
			}
			for (const fs::path& sentinel : found) {
				const std::string name = sentinel.filename().string();
				if (name.size() > base.size() + 1 && sentinel != firstOpenOwn_) {
					const long pid = std::strtol(name.c_str() + base.size() + 1, nullptr, 10);
					if (processAlive(pid)) {
						continue;
					}
				}
				std::ifstream in(sentinel);
				std::string line;
				std::getline(in, line);
				const std::vector<std::string> f = split(line, '\t');
				in.close();
				fs::remove(sentinel, ec);
				if (f.size() >= 2) {
					blockLocked(f[0], std::strtoll(f[1].c_str(), nullptr, 10), kFirstOpenReason);
					std::erase_if(opened_, [&](const auto& o) { return o.first == f[0]; });
					saveDropped(f[0]);
				}
			}
		}
	}
	// A SENTINEL LEFT BEHIND IS A SCAN THAT NEVER FINISHED: the file it names took the process down, so it is blocklisted by path and mtime.
	if (!paths_.sentinelFile.empty()) {
		std::error_code ec;
		if (fs::exists(paths_.sentinelFile, ec)) {
			std::ifstream in(paths_.sentinelFile);
			std::string line;
			std::getline(in, line);
			const std::vector<std::string> f = split(line, '\t');
			in.close();
			if (f.size() >= 3 && f[2] == kScanGeneration) { // an older build's sentinel names a file that may never have been opened
				blockLocked(f[0], std::strtoll(f[1].c_str(), nullptr, 10), kCrashReason);
			}
			fs::remove(paths_.sentinelFile, ec);
		}
	}
}

// THE SHARED LIST IS APPEND-ONLY: a mark is one line written by one append (O_APPEND on POSIX, the append mode's FILE_APPEND_DATA on Windows), so two writers, in one process or in two, never rewrite
// each other's lines and a reader never meets a file another writer has just emptied. A rewrite in place (truncate, then the whole list from this one's memory) lost a mark whenever a second
// writer read the file inside the first one's truncate. The line is built whole and handed over with one write; it stays well inside the atomic bound for any path a file system allows.
void PluginDirectory::appendOpenedLine(const std::string& line) const {
	if (paths_.openedFile.empty()) {
		return;
	}
	std::error_code ec;
	fs::create_directories(paths_.openedFile.parent_path(), ec);
	std::ofstream out(paths_.openedFile, std::ios::app | std::ios::binary);
	out << line;
	out.flush();
}

void PluginDirectory::saveOpened(const std::string& path, int64_t mtime) const {
	appendOpenedLine("opened\t" + clean(path) + '\t' + std::to_string(mtime) + '\n');
}

void PluginDirectory::saveDropped(const std::string& path) const {
	appendOpenedLine("dropped\t" + clean(path) + '\n');
}

bool PluginDirectory::openedBefore(const std::string& path) const {
	const int64_t mtime = mtimeOf(pathOfUtf8(moduleFileOf(path)));
	const std::lock_guard lock(firstOpenMutex_);
	return std::any_of(opened_.begin(), opened_.end(), [&](const auto& o) { return o.first == path && o.second == mtime; });
}

bool PluginDirectory::beginFirstOpen(const std::string& path) {
	if (paths_.firstOpenFile.empty() || path.empty() || !hostingEnabled()) {
		return false;
	}
	const int64_t mtime = mtimeOf(pathOfUtf8(moduleFileOf(path)));
	const std::lock_guard lock(firstOpenMutex_);
	if (firstOpenActive_ || std::any_of(opened_.begin(), opened_.end(), [&](const auto& o) { return o.first == path && o.second == mtime; })) {
		return false;
	}
	std::error_code mk;
	fs::create_directories(firstOpenOwn_.parent_path(), mk);
	std::ofstream(firstOpenOwn_, std::ios::trunc) << clean(path) << '\t' << mtime << '\n';
	firstOpenActive_ = true;
	return true;
}

void PluginDirectory::endFirstOpen(const std::string& path, bool markOpened) {
	const int64_t mtime = mtimeOf(pathOfUtf8(moduleFileOf(path)));
	const std::lock_guard lock(firstOpenMutex_);
	if (!firstOpenActive_) {
		return;
	}
	std::error_code rm;
	fs::remove(firstOpenOwn_, rm);
	firstOpenActive_ = false;
	if (markOpened) {
		std::erase_if(opened_, [&](const auto& o) { return o.first == path; });
		opened_.emplace_back(path, mtime);
		saveOpened(path, mtime);
	}
}

FirstOpenScope::FirstOpenScope(const std::string& path, bool marksOpened) : path_(path), marksOpened_(marksOpened) { active_ = pluginDirectory().beginFirstOpen(path_); }

FirstOpenScope::~FirstOpenScope() {
	if (active_) {
		pluginDirectory().endFirstOpen(path_, marksOpened_ && succeeded_);
	}
}

void PluginDirectory::blockLocked(const std::string& path, int64_t mtime, std::string reason) {
	std::erase_if(blocked_, [&](const BlockedFile& b) { return b.path == path; });
	blocked_.push_back({ path, mtime, std::move(reason) });
	std::erase_if(files_, [&](const FileEntry& e) { return e.path == path; });
	saveBlocklist();
	saveCache();
}

bool PluginDirectory::blockedLocked(const std::string& path) const {
	return std::any_of(blocked_.begin(), blocked_.end(), [&](const BlockedFile& b) { return b.path == path; });
}

void PluginDirectory::block(const std::string& path, const std::string& reason) {
	const int64_t mtime = mtimeOf(path);
	std::lock_guard lock(mutex_);
	blockLocked(path, mtime, reason);
}

std::string PluginDirectory::blockedReasonFor(const std::string& path) const {
	std::lock_guard lock(mutex_);
	for (const BlockedFile& b : blocked_) {
		if (b.path == path) {
			return b.reason;
		}
	}
	return {};
}

std::string PluginDirectory::statusLine() const {
	const ScanProgress p = scanProgress();
	return p.running ? "Scanning plugins: " + std::to_string(p.done) + " of " + std::to_string(p.total) + " files" : std::string {};
}

void PluginDirectory::saveCache() const {
	if (paths_.cacheFile.empty()) {
		return;
	}
	std::error_code ec;
	fs::create_directories(paths_.cacheFile.parent_path(), ec);
	std::ofstream out(paths_.cacheFile, std::ios::trunc);
	for (const FileEntry& e : files_) {
		out << "file\t" << clean(e.path) << '\t' << e.size << '\t' << e.mtime << '\t' << clean(e.error) << '\n';
		for (const PluginInfo& p : e.plugins) {
			out << "plugin\t" << clean(p.id) << '\t' << clean(p.name) << '\t' << clean(p.vendor) << '\t' << clean(p.version) << '\t'
			    << join(p.features, ',') << '\t' << (p.supported ? "1" : "0") << '\t' << clean(p.note) << "\t-\n";
		}
	}
}

void PluginDirectory::saveBlocklist() const {
	if (paths_.blocklistFile.empty()) {
		return;
	}
	std::error_code ec;
	fs::create_directories(paths_.blocklistFile.parent_path(), ec);
	std::ofstream out(paths_.blocklistFile, std::ios::trunc);
	for (const BlockedFile& b : blocked_) {
		out << "block\t" << clean(b.path) << '\t' << b.mtime << '\t' << clean(b.reason) << '\t' << kScanGeneration << '\n';
	}
}

std::vector<fs::path> PluginDirectory::rootsLocked() const {
	std::vector<fs::path> roots = paths_.searchPaths;
	for (const fs::path& user : userFolders_) {
		if (std::find(roots.begin(), roots.end(), user) == roots.end()) {
			roots.push_back(user);
		}
	}
	return roots;
}

size_t PluginDirectory::rootIndexOf(const std::string& path) const {
	const std::vector<fs::path> roots = rootsLocked();
	for (size_t i = 0; i < roots.size(); ++i) {
		const std::string root = utf8Of(roots[i]);
		// UNDER THE FOLDER, not merely sharing its first letters ("/plugins" is not "/plugins-old/x.clap").
		if (!root.empty() && path.size() > root.size() && path.compare(0, root.size(), root) == 0
		    && (path[root.size()] == '/' || path[root.size()] == '\\' || root.back() == '/' || root.back() == '\\')) {
			return i;
		}
	}
	return roots.size();
}

void PluginDirectory::setUserFolders(std::vector<fs::path> folders) {
	std::lock_guard lock(mutex_);
	userFolders_.clear();
	for (fs::path& f : folders) {
		if (!f.empty() && std::find(userFolders_.begin(), userFolders_.end(), f) == userFolders_.end()) {
			userFolders_.push_back(std::move(f));
		}
	}
}

std::vector<fs::path> PluginDirectory::userFolders() const {
	std::lock_guard lock(mutex_);
	return userFolders_;
}

std::vector<PluginDirectory::FolderInfo> PluginDirectory::folders() const {
	std::lock_guard lock(mutex_);
	std::vector<FolderInfo> out;
	const std::vector<fs::path> roots = rootsLocked();
	for (size_t i = 0; i < roots.size(); ++i) {
		FolderInfo info;
		info.path = roots[i];
		info.user = i >= paths_.searchPaths.size();
		std::error_code ec;
		info.exists = fs::is_directory(roots[i], ec);
		if (info.exists) {
			fs::directory_iterator it(roots[i], ec);
			info.readable = !ec;
		}
		for (const FileEntry& e : files_) {
			if (rootIndexOf(e.path) == i && !blockedLocked(e.path)) {
				++info.files;
				info.plugins += e.plugins.size();
			}
		}
		out.push_back(std::move(info));
	}
	return out;
}

void PluginDirectory::scan(bool force) {
	std::vector<fs::path> files;
	std::vector<fs::path> roots;
	{
		std::lock_guard lock(mutex_);
		roots = rootsLocked();
	}
	for (const fs::path& root : roots) {
		collect(root, &files);
#if defined(FEATHERS_HOST_VST3)
		collectVst3(root, &files);
#endif
	}
	// PROGRESS: the files found are the total; each one looked at (read, cached, blocklisted or skipped) counts, and the flag drops however the scan ends.
	struct Running {
		PluginDirectory& d;
		explicit Running(PluginDirectory& dir, size_t total) : d(dir) {
			d.scanDone_.store(0);
			d.scanTotal_.store(total);
			d.scanRunning_.store(true);
		}
		~Running() { d.scanRunning_.store(false); }
	} running(*this, files.size());
	std::vector<FileEntry> next;
	for (const fs::path& file : files) {
		const struct Counted {
			std::atomic<size_t>& n;
			~Counted() { n.fetch_add(1); }
		} counted { scanDone_ };
		const std::string path = utf8Of(file);
		if (isOurOwn("", path)) {
			continue; // our own plugin files are never hosted, and never opened
		}
		std::error_code ec;
		// A BUNDLE'S SIZE AND MTIME ARE ITS EXECUTABLE'S (a directory's own change when nothing in the plugin did).
		const fs::path target = pathOfUtf8(moduleFileOf(path));
		const uint64_t size = fs::file_size(target, ec);
		const int64_t mtime = mtimeOf(target);
		FileEntry reuse;
		bool blockedNow = false;
		bool cached = false;
		{
			std::lock_guard lock(mutex_);
			for (auto it = blocked_.begin(); it != blocked_.end();) {
				if (it->path == path && it->mtime == mtime) {
					blockedNow = true;
					++it;
				}
				else if (it->path == path) {
					it = blocked_.erase(it); // the file changed: it is tried again
					saveBlocklist();
				}
				else {
					++it;
				}
			}
			for (const FileEntry& e : files_) {
				if (!force && e.path == path && e.size == size && e.mtime == mtime) {
					reuse = e;
					cached = true;
				}
			}
		}
		if (blockedNow) {
			continue;
		}
		if (cached) {
			next.push_back(std::move(reuse));
			continue;
		}
		// A FILE REPLACED UNDER AN IMAGE THIS PROCESS STILL HOLDS CANNOT BE READ NOW (`Module::heldImageIsStale`): what was read from that image stays, under its old size and
		// time, so the next start reads the new file.
		if (imageIsStale(path)) {
			const std::lock_guard lock(mutex_);
			const auto before = std::find_if(files_.begin(), files_.end(), [&path](const FileEntry& e) { return e.path == path; });
			if (before != files_.end()) {
				next.push_back(*before);
				continue;
			}
		}
		FileEntry e;
		e.path = path;
		e.size = size;
		e.mtime = mtime;
		++filesRead_;
		std::string error;
		std::vector<PluginInfo> found;
		readFile(path, &found, &error);
		e.error = error;
		for (PluginInfo& p : found) {
			if (isOurOwn(p.id, path)) {
				continue;
			}
			classify(p);
			e.plugins.push_back(std::move(p));
		}
		next.push_back(std::move(e));
	}
	std::lock_guard lock(mutex_);
	files_ = std::move(next);
	scanFinished_.store(true);
	saveCache();
}

void PluginDirectory::scanInBackground(bool force) {
	if (!hostingEnabled()) {
		return; // OFF: no plugin file is opened by the product's road (`scan` itself is the caller's, for cases)
	}
	{
		std::lock_guard lock(mutex_);
		if (scanning_.load()) { // one at a time: what is asked for meanwhile runs after it
			again_ = true;
			againForce_ = againForce_ || force;
			return;
		}
		scanDone_.store(0);
		scanTotal_.store(0);
		scanning_.store(true);
	}
	if (worker_.joinable()) {
		worker_.join();
	}
	worker_ = std::thread([this, force] {
		tOnScanThread = true;
		bool forced = force;
		for (;;) {
			scan(forced);
			std::lock_guard lock(mutex_);
			if (!again_ || !hostingEnabled()) {
				again_ = false;
				againForce_ = false;
				scanning_.store(false);
				return;
			}
			forced = againForce_;
			again_ = false;
			againForce_ = false;
		}
	});
}

void PluginDirectory::waitForScan() {
	// The caller serves the hand-offs, then joins.
	while (worker_.joinable() && scanning_.load()) {
		if (!service()) {
			std::unique_lock lock(handoffMutex_);
			handoffCv_.wait_for(lock, std::chrono::milliseconds(2), [this] { return handoff_.path != nullptr && !handoff_.taken; });
		}
	}
	if (worker_.joinable()) {
		worker_.join();
	}
}

void PluginDirectory::openGuarded(const std::string& path, std::vector<PluginInfo>* out, std::string* error) {
	// THE SENTINEL EXISTS ONLY WHILE A PLUGIN'S CODE RUNS (here, on the thread that opens): written before the open, removed after, so a file that ends the process is the one left
	// named, and a scan that merely waits for the main thread names nothing.
	if (!paths_.sentinelFile.empty()) {
		std::error_code mk;
		fs::create_directories(paths_.sentinelFile.parent_path(), mk);
		std::ofstream(paths_.sentinelFile, std::ios::trunc) << clean(path) << '\t' << mtimeOf(pathOfUtf8(moduleFileOf(path))) << '\t' << kScanGeneration << '\n';
	}
	(void)inProcessFor(path).scan(path, out, error);
	if (!paths_.sentinelFile.empty()) {
		std::error_code rm;
		fs::remove(paths_.sentinelFile, rm);
	}
}

void PluginDirectory::readFile(const std::string& path, std::vector<PluginInfo>* out, std::string* error) {
	// A HELPER PROCESS READS THE FILE ON THIS THREAD, whichever it is: a plugin's code runs in the helper, so neither the sentinel nor the main thread is wanted. The verdict on a file that crashed, hung or
	// was refused blocklists it, class first in the reason. A helper that could NOT BE STARTED is the one case that reads the file in this process, inside the sentinel, with the road named.
	if (FileScanner& chosen = scannerFor(path); chosen.isolated() && !helperUnavailable_.load()) {
		ScanVerdict v = chosen.read(path);
		using Kind = ScanVerdict::Kind;
		if (v.kind == Kind::Listed) {
			*out = std::move(v.plugins);
			return;
		}
		if (v.kind == Kind::NotAPlugin) {
			*error = v.reason;
			return;
		}
		if (v.kind != Kind::Unavailable) {
			const int64_t mtime = mtimeOf(pathOfUtf8(moduleFileOf(path)));
			{
				const std::lock_guard lock(mutex_);
				blockLocked(path, mtime, v.reason);
			}
			*error = v.reason;
			return;
		}
		{
			const std::lock_guard lock(mutex_);
			roadNote_ = "this process (the scan helper could not be started: " + clean(v.reason).substr(0, 80) + ")";
		}
		helperUnavailable_.store(true);
	}
	if (!tOnScanThread) {
		openGuarded(path, out, error); // a case's or a tool's own thread: it is the caller's to choose
		return;
	}
	std::unique_lock lock(handoffMutex_);
	if (stopping_) {
		*error = "not read: the host is shutting down";
		return;
	}
	handoff_ = Handoff { &path, out, error, false, false };
	handoffWaiting_.store(true);
	handoffCv_.notify_all();
	handoffCv_.wait(lock, [this] { return handoff_.done || stopping_; });
	if (!handoff_.done) {
		handoffWaiting_.store(false);
		handoff_ = Handoff {};
		*error = "not read: the host is shutting down";
		return;
	}
	handoff_ = Handoff {};
}

bool PluginDirectory::service() {
	if (!handoffWaiting_.load()) {
		return false;
	}
	Handoff h;
	{
		const std::lock_guard lock(handoffMutex_);
		if (handoff_.path == nullptr || handoff_.taken || handoff_.done) {
			return false;
		}
		handoff_.taken = true;
		h = handoff_;
	}
	openGuarded(*h.path, h.out, h.error); // the plugin's code: on THIS thread, the caller's, which is the main thread
	{
		const std::lock_guard lock(handoffMutex_);
		handoff_.done = true;
		handoffWaiting_.store(false);
	}
	handoffCv_.notify_all();
	return true;
}

bool PluginDirectory::unblock(const std::string& path) {
	std::lock_guard lock(mutex_);
	const size_t before = blocked_.size();
	std::erase_if(blocked_, [&](const BlockedFile& b) { return b.path == path; });
	saveBlocklist();
	if (blocked_.size() == before) {
		return false;
	}
	std::erase_if(files_, [&](const FileEntry& e) { return e.path == path; }); // whatever an older cache says of it, it is read again before it is offered
	return true;
}

bool PluginDirectory::retry(const std::string& path) {
	if (!unblock(path)) {
		return false;
	}
	scanInBackground(false);
	return true;
}

void PluginDirectory::clearBlocked() {
	const std::vector<BlockedFile> was = blocked();
	for (const BlockedFile& b : was) {
		(void)unblock(b.path);
	}
	if (!was.empty()) {
		scanInBackground(false);
	}
}

std::vector<PluginInfo> PluginDirectory::everything() const {
	std::lock_guard lock(mutex_);
	std::vector<PluginInfo> all;
	const size_t none = rootsLocked().size();
	for (const FileEntry& e : files_) {
		if (rootIndexOf(e.path) == none || blockedLocked(e.path)) {
			continue; // a folder taken away offers nothing, rescanned or not; nor does a blocklisted file
		}
		all.insert(all.end(), e.plugins.begin(), e.plugins.end());
	}
	return all;
}

std::vector<std::string> PluginDirectory::filesOffering(const std::string& format, const std::string& id) const {
	std::lock_guard lock(mutex_);
	std::vector<std::pair<size_t, std::string>> order;
	const size_t none = rootsLocked().size();
	for (const FileEntry& e : files_) {
		if (rootIndexOf(e.path) == none) {
			continue; // loading is only from the folders listed now
		}
		// A BLOCKLISTED FILE IS NEVER LOADED, whatever a menu offered before it was blocklisted or a patch names: the rescan race, and a cache older than the blocklist.
		if (blockedLocked(e.path)) {
			continue;
		}
		for (const PluginInfo& p : e.plugins) {
			if (p.id == id && p.format == format && p.supported) {
				order.emplace_back(rootIndexOf(e.path), e.path);
			}
		}
	}
	std::sort(order.begin(), order.end());
	std::vector<std::string> out;
	for (auto& [index, path] : order) {
		out.push_back(std::move(path));
	}
	return out;
}

bool formatHostable(const std::string& format) noexcept {
	if (format == "clap") {
		return true;
	}
#if defined(FEATHERS_HOST_VST3)
	return format == "vst3" && gVst3Hostable.load();
#else
	return false;
#endif
}

void setVst3HostableForTest(bool on) noexcept { gVst3Hostable.store(on); }

bool PluginInfo::needsNotes() const {
	return has(features, CLAP_PLUGIN_FEATURE_INSTRUMENT) && !has(features, CLAP_PLUGIN_FEATURE_AUDIO_EFFECT);
}

std::vector<PluginInfo> PluginDirectory::offered(bool notes) const {
	std::vector<PluginInfo> all = everything();
	std::vector<PluginInfo> out;
	for (const PluginInfo& p : all) {
		if (p.supported && (notes || !p.needsNotes())) {
			out.push_back(p);
		}
	}
	// ONE ROW PER FORMAT AND ID, from the file the loading rule picks first (so what a menu names is what a pick will load). The order is a strict weak one: format and id, then the file's rank.
	std::map<std::pair<std::string, std::string>, std::vector<std::string>> orders;
	for (const PluginInfo& p : out) {
		const auto key = std::make_pair(p.format, p.id);
		if (orders.find(key) == orders.end()) {
			orders[key] = filesOffering(p.format, p.id);
		}
	}
	const auto rankOf = [&orders](const PluginInfo& p) {
		const std::vector<std::string>& order = orders.at({p.format, p.id});
		return std::find(order.begin(), order.end(), p.path) - order.begin();
	};
	std::sort(out.begin(), out.end(), [&rankOf](const PluginInfo& a, const PluginInfo& b) {
		if (a.id != b.id) {
			return a.id < b.id;
		}
		if (a.format != b.format) {
			return a.format < b.format;
		}
		return rankOf(a) < rankOf(b);
	});
	std::vector<PluginInfo> unique;
	for (PluginInfo& p : out) {
		if (unique.empty() || unique.back().id != p.id || unique.back().format != p.format) {
			unique.push_back(std::move(p));
		}
	}
	std::sort(unique.begin(), unique.end(), [](const PluginInfo& a, const PluginInfo& b) {
		if (a.name != b.name) {
			return a.name < b.name;
		}
		if (a.vendor != b.vendor) {
			return a.vendor < b.vendor;
		}
		return a.id != b.id ? a.id < b.id : a.format < b.format;
	});
	return unique;
}

std::vector<BlockedFile> PluginDirectory::blocked() const {
	std::lock_guard lock(mutex_);
	return blocked_;
}

PluginDirectory& pluginDirectory() {
	if (PluginDirectory* test = gTestDirectory.load()) {
		return *test;
	}
	static PluginDirectory* const process = [] {
		auto* d = new PluginDirectory(defaultPaths(), makeDefaultScanner()); // lives for the process
		d->load();
		return d;
	}();
	return *process;
}

void setPluginDirectoryForTest(PluginDirectory* directory) { gTestDirectory.store(directory); }

} // namespace feathers::hosting
