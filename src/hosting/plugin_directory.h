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

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// **THE PLUGINS THIS MACHINE HAS, FOUND BY A SCAN, AND WHAT A SAVED PATCH MAY LOAD.** A scan reads each plugin file's factory descriptors (id, name, vendor, version,
// features) and NEVER creates a plugin to list it; it runs off the audio and UI threads. The device loads a plugin only from a file a scan found in the search paths, chosen
// by the id a patch names — a path a patch carries is a hint for display and is never opened.
//
// CRASH ISOLATION, IN-PROCESS FIRST (the sentinel). Before a file is opened its path and mtime are written to a sentinel file, and the sentinel is removed after the file has been
// read. A sentinel found at the next start names the file that took the process down: it is blocklisted by path and mtime, with the reason, and neither opened by a scan nor loaded
// for a patch until the file changes (a scan then reads it again) or a user clears it. A hang is bounded only by the user. The scanner sits behind `FileScanner`, which an out-of-process helper replaces later without anything above changing.
//
// WHERE IT LIVES (`userCacheDir`, `userConfigDir`): the scan cache and the sentinel in the user's cache directory (Linux $XDG_CACHE_HOME/feathers else ~/.cache/feathers; macOS
// ~/Library/Caches/Feathers; Windows %LOCALAPPDATA%\Feathers\Cache), the blocklist (a user's decisions) in the config directory (Linux $XDG_CONFIG_HOME/feathers else
// ~/.config/feathers — where the editor's preferences are; macOS the same; Windows %LOCALAPPDATA%\Feathers). The cache is keyed by path, size and mtime, so an unchanged file is not reopened.

namespace feathers::hosting {

/// ONE PLUGIN A FILE OFFERS, as its factory describes it.
struct PluginInfo {
	std::string id;
	std::string name;
	std::string vendor;
	std::string version;
	std::vector<std::string> features;
	std::string path; ///< the file it came from
	/// THE FORMAT OF THE FILE IT CAME FROM ("clap", "vst3"), as a saved body names it. Worked out from the file's extension each time an entry is made or read back (never stored in the cache),
	/// so a cache written before a second format was hostable is still read, and its entries are CLAP.
	std::string format = "clap";
	/// WHETHER THE DEVICE CAN HOST IT: an audio effect, or an instrument (which is only OFFERED where the site has a note road: `offered(true)`). A note effect, or anything else,
	/// is listed but unsupported. Worked out from `features` each time an entry is made or read back, never trusted from the cache, so a cache written before instruments were
	/// hostable offers them without a rescan.
	bool supported = false;
	std::string note; ///< why not, when not
	/// AN INSTRUMENT THAT IS NOT ALSO AN AUDIO EFFECT: it needs notes, and makes its sound from them.
	[[nodiscard]] bool needsNotes() const;
};

/// A FILE THE SCAN WILL NOT OPEN, by path and mtime (a changed file is tried again), and why.
struct BlockedFile {
	std::string path;
	int64_t mtime = 0;
	std::string reason;
};

/// **WHAT READING ONE FILE DOES**, the seam an out-of-process helper replaces: the plugins the file offers, or why it could not be read. Never creates a plugin.
class FileScanner {
public:
	virtual ~FileScanner() = default;
	[[nodiscard]] virtual bool scan(const std::string& path, std::vector<PluginInfo>* out, std::string* error) = 0;
};

/// THE IN-PROCESS SCANNER: opens the module, `clap_entry.init`, reads the factory's descriptors, `deinit`.
[[nodiscard]] std::unique_ptr<FileScanner> makeInProcessScanner();

/// WHERE EVERYTHING IS KEPT. A test hands a directory of its own; the platform's are `defaultPaths`.
struct DirectoryPaths {
	std::filesystem::path cacheFile;
	std::filesystem::path blocklistFile;
	std::filesystem::path sentinelFile;
	std::vector<std::filesystem::path> searchPaths;
};
[[nodiscard]] DirectoryPaths defaultPaths();
[[nodiscard]] std::filesystem::path userCacheDir();
[[nodiscard]] std::filesystem::path userConfigDir();
/// THE STANDARD CLAP SEARCH PATHS FOR THIS OS, then every entry of `CLAP_PATH` (':' separated; ';' on Windows).
[[nodiscard]] std::vector<std::filesystem::path> clapSearchPaths();

class PluginDirectory {
public:
	PluginDirectory(DirectoryPaths paths, std::unique_ptr<FileScanner> scanner);
	~PluginDirectory();
	PluginDirectory(const PluginDirectory&) = delete;
	PluginDirectory& operator=(const PluginDirectory&) = delete;

	/// READ THE CACHE AND THE BLOCKLIST, and recover from a sentinel a crashed scan left (its file is blocklisted, with the reason). Opens no plugin file. Safe at project load.
	void load();
	/// SCAN THE SEARCH PATHS, now, on the calling thread (so: not the UI's or the audio's): files already known by path, size and mtime are not reopened unless `force`. A
	/// blocklisted file is not opened. Writes the cache.
	void scan(bool force = false);
	/// THE SAME ON A THREAD OF ITS OWN, at most one at a time: one asked for while another runs follows it (a folder added or a file cleared meanwhile is not missed).
	///
	/// **A PLUGIN'S CODE NEVER RUNS ON THAT THREAD.** The thread walks the folders, stats the files and decides from the cache and the blocklist which ones must be opened;
	/// each opening (`dlopen`, `clap_entry.init`, the factory read, `deinit`) is handed to the MAIN thread, which runs it in `service()`: where a host expects a plugin's entry to be
	/// called, and never beside our own use of Xlib or the loader. (A pack of third-party plugins deadlocked the editor's open when their first read ran on the scan thread while the
	/// main thread was bringing up the window.) The thread waits for each hand-off; the main thread never waits for the thread.
	void scanInBackground(bool force = false);
	/// **THE MAIN THREAD'S VISIT**: reads AT MOST ONE file the scan thread has handed over (so a folder of new plugins costs the editor one file's opening per beat, never the folder's),
	/// and returns whether it read one. Cheap when nothing waits: one atomic load. Called from the editor's beat and from the host's `on_main_thread`; a case calls it as the main thread.
	///
	/// THE SENTINEL AND THE BLOCKLIST now guard the main thread: a file whose init hangs or crashes still takes the process down once, and is skipped at the next start. The cure for that
	/// (a child process that opens the files) is parked, not done: `FileScanner` is its seam.
	bool service();
	/// WAIT FOR THE SCAN TO END, serving its hand-offs on the calling thread meanwhile (so the caller is the main thread of this call: a case, a tool), then join it.
	void waitForScan();
	[[nodiscard]] bool scanning() const noexcept { return scanning_.load(); }
	/// **HOW FAR A SCAN HAS GOT**, for a status line while a first scan of many files runs: files looked at so far (read, cached or blocklisted) of the files it found. `running` is true from the moment a scan
	/// starts, on whichever thread it runs.
	struct ScanProgress {
		bool running = false;
		size_t done = 0;
		size_t total = 0;
	};
	[[nodiscard]] ScanProgress scanProgress() const noexcept { return { scanRunning_.load() || scanning_.load(), scanDone_.load(), scanTotal_.load() }; }
	/// THE PROGRESS AS A USER READS IT ("Scanning plugins: 3 of 40 files"), empty when no scan runs.
	[[nodiscard]] std::string statusLine() const;
	/// WHETHER A SCAN HAS COMPLETED since this directory was made (its result is then what the directory lists).
	[[nodiscard]] bool scanFinished() const noexcept { return scanFinished_.load(); }
	/// BLOCKLIST A FILE NOW, by path and its current mtime, with the reason (the same entry a crash makes). A blocklisted file is never offered and never loaded until its entry is cleared (`unblock`).
	void block(const std::string& path, const std::string& reason);
	/// WHY THIS FILE IS BLOCKLISTED, or empty when it is not.
	[[nodiscard]] std::string blockedReasonFor(const std::string& path) const;
	/// A USER'S "RESCAN": every file is read again.
	void rescan() { scanInBackground(true); }
	/// A BLOCKLISTED FILE TAKEN OFF THE LIST: the next scan reads it.
	bool unblock(const std::string& path);
	/// A USER'S "RETRY": `unblock`, and a scan that reads what is not yet read. False for a file that is not on the list.
	bool retry(const std::string& path);
	/// A USER'S "CLEAR ALL": the blocklist emptied, and a scan that reads those files.
	void clearBlocked();

	/// THE PLUGINS TO OFFER: the supported ones, by name then vendor then id, each from the file the loading rule picks. Empty when nothing was found. `notes` says the SITE the
	/// menu is for has a note road: only then is an instrument offered (a lane without notes would show a device that can never sound: it is left out, not greyed).
	[[nodiscard]] std::vector<PluginInfo> offered(bool notes = false) const;
	/// EVERY PLUGIN FOUND, supported or not (the browser's own listing and the cases').
	[[nodiscard]] std::vector<PluginInfo> everything() const;
	/// THE FILES THAT OFFER `id`, in the order the device tries them: by search path (the order the paths are listed in), then by path, bytewise. Only files a scan found, and never a blocklisted one.
	[[nodiscard]] std::vector<std::string> filesOffering(const std::string& id) const { return filesOffering("clap", id); }
	/// THE SAME FOR ONE FORMAT: an id belongs to a format (the two never share files, and an id alone could name a plugin of each).
	[[nodiscard]] std::vector<std::string> filesOffering(const std::string& format, const std::string& id) const;
	/// A SCANNER FOR A FORMAT OTHER THAN CLAP, by its file extension (".vst3"): a build that hosts it makes one at start; a case may put its own in its place.
	/// False, and nothing changed, while a scan is running (a scan holds the scanner it was handed).
	bool setScannerFor(const std::string& extension, std::unique_ptr<FileScanner> scanner);
	[[nodiscard]] std::vector<BlockedFile> blocked() const;
	[[nodiscard]] const DirectoryPaths& paths() const noexcept { return paths_; }

	/// **THE USER'S OWN FOLDERS**, scanned exactly like the standard ones (cache, sentinel, blocklist) and searched after them in the loading rule's order. The editor's preferences
	/// hold them (never a patch or a preset) and hand them here at start; a change takes effect at the next scan, but a folder taken away stops offering and loading at once.
	void setUserFolders(std::vector<std::filesystem::path> folders);
	[[nodiscard]] std::vector<std::filesystem::path> userFolders() const;
	/// EVERY FOLDER A SCAN LOOKS IN, the standard ones then the user's, each with what is known of it: whether it exists, whether it can be read, how many plugin files and plugins it holds.
	struct FolderInfo {
		std::filesystem::path path;
		bool user = false;
		bool exists = false;
		bool readable = false;
		size_t files = 0;
		size_t plugins = 0;
	};
	[[nodiscard]] std::vector<FolderInfo> folders() const;
	/// HOW MANY FILES THE SCANNER HAS BEEN ASKED TO READ since this directory was made — a case's way to see that the cache was used.
	[[nodiscard]] size_t filesReadForTest() const noexcept { return filesRead_.load(); }

private:
	struct FileEntry {
		std::string path;
		uint64_t size = 0;
		int64_t mtime = 0;
		std::string error;
		std::vector<PluginInfo> plugins;
	};
	void saveCache() const;
	void saveBlocklist() const;
	void blockLocked(const std::string& path, int64_t mtime, std::string reason);
	/// THE BLOCKLIST, CONSULTED BY EVERY ROAD THAT OFFERS OR LOADS. Caller holds the lock.
	[[nodiscard]] bool blockedLocked(const std::string& path) const;
	[[nodiscard]] size_t rootIndexOf(const std::string& path) const;
	/// THE STANDARD SEARCH PATHS THEN THE USER'S. Caller holds the lock.
	[[nodiscard]] std::vector<std::filesystem::path> rootsLocked() const;

	DirectoryPaths paths_;
	std::unique_ptr<FileScanner> scanner_;
	std::vector<std::pair<std::string, std::unique_ptr<FileScanner>>> otherScanners_; ///< by extension, lowercase
	[[nodiscard]] FileScanner& scannerFor(const std::string& path);
	mutable std::mutex mutex_;
	std::vector<FileEntry> files_;
	std::vector<std::filesystem::path> userFolders_;
	std::vector<BlockedFile> blocked_;
	bool again_ = false; ///< a scan was asked for while one ran
	bool againForce_ = false;
	std::atomic<bool> scanning_ { false };
	std::atomic<bool> scanRunning_ { false };
	std::atomic<bool> scanFinished_ { false };
	std::atomic<size_t> scanDone_ { 0 };
	std::atomic<size_t> scanTotal_ { 0 };
	std::atomic<size_t> filesRead_ { 0 };
	std::thread worker_;
	/// THE HAND-OFF to the main thread: the file the scan thread wants read, and where its answer goes. One at a time (the thread waits for each).
	struct Handoff {
		const std::string* path = nullptr;
		std::vector<PluginInfo>* out = nullptr;
		std::string* error = nullptr;
		bool taken = false;
		bool done = false;
	};
	/// READ ONE FILE: on the calling thread, or, from the scan thread, by the main thread's `service()`.
	void openGuarded(const std::string& path, std::vector<PluginInfo>* out, std::string* error); ///< the scanner reads one file, inside the sentinel
	void readFile(const std::string& path, std::vector<PluginInfo>* out, std::string* error);
	std::mutex handoffMutex_;
	std::condition_variable handoffCv_;
	Handoff handoff_;
	std::atomic<bool> handoffWaiting_ { false };
	bool stopping_ = false;
};

/// THE PROCESS'S DIRECTORY, made on first use with the platform's paths and the in-process scanner and loaded from the cache (no plugin file is opened).
[[nodiscard]] PluginDirectory& pluginDirectory();
/// A TEST'S OWN DIRECTORY in its place (null restores the process's).
void setPluginDirectoryForTest(PluginDirectory* directory);

/// **THE PREFERENCE THAT SWITCHES PLUGIN HOSTING**, default OFF (the editor's `hostPlugins` flag, set from the settings screen): off, nothing is scanned, nothing is offered and the Plugin device loads nothing (dry, with the reason). The scan opens every plugin file in-process, and until an out-of-process scanner exists a user chooses to take that risk.
[[nodiscard]] bool hostingEnabled() noexcept;
/// **WHAT THE PREFERENCE IS WHEN THE USER HAS NOT WRITTEN ONE — decided here, in ONE place, and read by both editors**: ON in a diagnostic build (FEATHERS_DIAGNOSTIC: the maintainer's own installs), OFF in every other. A
/// value the user has written in the editor's preferences always wins, in both directions.
[[nodiscard]] bool hostingDefault() noexcept;
void setHostingEnabled(bool on) noexcept;

/// WHETHER THIS BUILD CAN HOST A FILE OF A FORMAT ("clap" always; "vst3" where the build carries its guest).
[[nodiscard]] bool formatHostable(const std::string& format) noexcept;
/// A CASE'S WAY TO BE A BUILD THAT DOES NOT HOST VST3 (true again to undo it): a cache read now lists its .vst3 rows as unsupported.
void setVst3HostableForTest(bool on) noexcept;

/// OUR OWN PLUGINS ARE NEVER HOSTED, by id and by file name (they sit in the same folder).
[[nodiscard]] bool isOurOwn(const std::string& pluginId, const std::string& path);

} // namespace feathers::hosting
