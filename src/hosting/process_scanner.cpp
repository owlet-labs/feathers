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
#include "hosting/process_scanner.h"

#include "hosting/module.h"
#include "hosting/process_run.h"
#include "hosting/scan_protocol.h"

#include <cstdlib>
#include <fstream>
#include <mutex>

#if defined(__linux__)
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace feathers::hosting {

namespace fs = std::filesystem;

#if defined(__linux__)

namespace {

using Kind = ScanVerdict::Kind;

/// A NAME MADE FROM THE IMAGE'S CONTENTS (FNV-1a, 64 bits): a different helper is a different file, the same one is reused.
std::string nameOf(const unsigned char* image, size_t size) {
	uint64_t h = 1469598103934665603ull;
	for (size_t i = 0; i < size; ++i) {
		h = (h ^ image[i]) * 1099511628211ull;
	}
	char buf[40];
	std::snprintf(buf, sizeof buf, "scan-%016llx", static_cast<unsigned long long>(h));
	return buf;
}

bool sameContents(const fs::path& file, const unsigned char* image, size_t size) {
	std::error_code ec;
	if (!fs::is_regular_file(file, ec) || fs::file_size(file, ec) != size) {
		return false;
	}
	std::ifstream in(file, std::ios::binary);
	std::string got(size, '\0');
	in.read(got.data(), static_cast<std::streamsize>(size));
	return in.gcount() == static_cast<std::streamsize>(size) && std::equal(got.begin(), got.end(), reinterpret_cast<const char*>(image));
}

class ProcessScanner final : public FileScanner {
public:
	explicit ProcessScanner(ProcessScannerOptions options) : options_(std::move(options)) { road_ = "a helper process"; }

	bool isolated() const override { return true; }
	std::string road() const override {
		const std::lock_guard lock(roadMutex_);
		return road_;
	}

	ScanVerdict read(const std::string& path) override {
		ScanVerdict first = attempt(path, options_.timeout);
		if (first.kind != Kind::Hang) {
			return first;
		}
		// A HANG IS GIVEN ONE MORE, LONGER, TRY BEFORE IT IS A VERDICT: a cold disk or a loaded machine is not the plugin's fault.
		return attempt(path, options_.retryTimeout);
	}

	bool scan(const std::string& path, std::vector<PluginInfo>* out, std::string* error) override {
		ScanVerdict v = read(path);
		*out = std::move(v.plugins);
		*error = v.reason;
		return v.kind == Kind::Listed;
	}

private:
	ScanVerdict attempt(const std::string& path, std::chrono::milliseconds timeout) {
		ProcessSpec spec;
		spec.args = { "--", path };
		spec.timeout = timeout;
		spec.maxOutput = scanproto::kMaxOutput;
		const bool byPath = !options_.helperPath.empty();
		if (byPath) {
			spec.program = options_.helperPath;
		}
		else if (options_.image != nullptr && options_.imageSize > 0 && !extracted_ && !options_.avoidMemory) {
			spec.image = options_.image;
			spec.imageSize = options_.imageSize;
		}
		else if (options_.image != nullptr && !extracted_) {
			if (!extract()) {
				return unavailable("the helper could not be written to " + options_.extractDir.string());
			}
			spec.program = extractedPath_;
		}
		else if (extracted_) {
			spec.program = extractedPath_;
		}
		else {
			return unavailable("this build carries no plugin scanner helper");
		}
		ProcessResult run = runProcess(spec);
		if (!run.started && spec.image != nullptr) {
			// MEMORY WILL NOT RUN IT (no /proc, a policy against anonymous executables): a file of its own in the cache directory.
			if (!extract()) {
				return unavailable(run.error + "; and the helper could not be written to " + options_.extractDir.string());
			}
			spec.image = nullptr;
			spec.imageSize = 0;
			spec.program = extractedPath_;
			run = runProcess(spec);
		}
		if (!run.started) {
			return unavailable(run.error);
		}
		return judge(run, path, timeout);
	}

	bool extract() {
		if (options_.extractDir.empty()) {
			return false;
		}
		std::error_code ec;
		fs::create_directories(options_.extractDir, ec);
		const fs::path target = options_.extractDir / nameOf(options_.image, options_.imageSize);
		if (!sameContents(target, options_.image, options_.imageSize)) {
			const fs::path tmp = target.string() + "." + std::to_string(::getpid()) + ".tmp";
			{
				std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
				out.write(reinterpret_cast<const char*>(options_.image), static_cast<std::streamsize>(options_.imageSize));
				if (!out) {
					fs::remove(tmp, ec);
					return false;
				}
			}
			::chmod(tmp.c_str(), 0700);
			fs::rename(tmp, target, ec);
			if (ec) {
				fs::remove(tmp, ec);
				return false;
			}
		}
		extractedPath_ = target.string();
		extracted_ = true;
		const std::lock_guard lock(roadMutex_);
		road_ = "a helper process, run from a file (memory would not run it)";
		return true;
	}

	static ScanVerdict verdict(Kind kind, std::string reason) {
		ScanVerdict v;
		v.kind = kind;
		v.reason = std::move(reason);
		return v;
	}
	static ScanVerdict unavailable(std::string why) { return verdict(Kind::Unavailable, std::move(why)); }

	ScanVerdict judge(const ProcessResult& run, const std::string& path, std::chrono::milliseconds timeout) {
		if (run.timedOut) {
			return verdict(Kind::Hang, "[hang] the plugin did not finish describing itself within " + std::to_string(timeout.count() / 1000) + " s");
		}
		if (run.tooMuchOutput) {
			return verdict(Kind::Refused, "[refused] the scanner's answer was longer than it may be");
		}
		if (run.signalled) {
			return verdict(Kind::Crash, "[crash] the plugin crashed the scanner while it was being read (signal " + std::to_string(run.signal) + ")");
		}
		if (!run.statusUnknown) {
			if (run.exitCode == 4) {
				return verdict(Kind::Refused, "[refused] the plugin would not initialise");
			}
			if (run.exitCode != scanproto::kExitOk && run.exitCode != scanproto::kExitNotAPlugin) {
				return verdict(Kind::Crash, "[crash] the scanner ended while reading this file (exit status " + std::to_string(run.exitCode) + ")");
			}
		}
		scanproto::Parsed parsed = scanproto::parse(run.out);
		if (!parsed.ok) {
			return verdict(run.statusUnknown ? Kind::Crash : Kind::Refused, std::string(run.statusUnknown ? "[crash] " : "[refused] ") + parsed.message);
		}
		if (!run.statusUnknown && parsed.notAPlugin != (run.exitCode == scanproto::kExitNotAPlugin)) {
			return verdict(Kind::Refused, "[refused] the scanner's answer and its exit status disagree");
		}
		if (parsed.notAPlugin) {
			return verdict(Kind::NotAPlugin, parsed.message); // benign: listed with its reason, not blocklisted
		}
		ScanVerdict v;
		v.kind = Kind::Listed;
		for (PluginInfo& p : parsed.plugins) {
			p.path = path;
		}
		v.plugins = std::move(parsed.plugins);
		return v;
	}

	ProcessScannerOptions options_;
	bool extracted_ = false;
	std::string extractedPath_;
	mutable std::mutex roadMutex_;
	std::string road_;
};

} // namespace

std::unique_ptr<FileScanner> makeProcessScanner(ProcessScannerOptions options) { return std::make_unique<ProcessScanner>(std::move(options)); }

#else

std::unique_ptr<FileScanner> makeProcessScanner(ProcessScannerOptions) { return nullptr; }

#endif

namespace {
/// THE IN-PROCESS SCANNER WITH A REASON FOR BEING THE ONE, which the status line gives.
class NamedInProcessScanner final : public FileScanner {
public:
	NamedInProcessScanner(std::unique_ptr<FileScanner> inner, std::string road) : inner_(std::move(inner)), road_(std::move(road)) {}
	bool scan(const std::string& path, std::vector<PluginInfo>* out, std::string* error) override { return inner_->scan(path, out, error); }
	std::string road() const override { return road_; }

private:
	std::unique_ptr<FileScanner> inner_;
	std::string road_;
};
} // namespace

std::unique_ptr<FileScanner> makeDefaultScanner() {
#if defined(__linux__)
	if (const char* inProcess = std::getenv("FEATHERS_SCAN_IN_PROCESS"); inProcess != nullptr && inProcess[0] != '\0') {
		return std::make_unique<NamedInProcessScanner>(makeInProcessScanner(), "this process (chosen by FEATHERS_SCAN_IN_PROCESS)");
	}
	ProcessScannerOptions options;
	if (const char* env = std::getenv("FEATHERS_SCAN_HELPER"); env != nullptr && env[0] != '\0') {
		options.helperPath = env;
	}
	else {
		options.image = embeddedScanHelper(&options.imageSize);
		if (options.image == nullptr) {
			return std::make_unique<NamedInProcessScanner>(makeInProcessScanner(), "this process (this build has no scan helper)");
		}
		options.extractDir = userCacheDir();
	}
	return makeProcessScanner(std::move(options));
#else
	return std::make_unique<NamedInProcessScanner>(makeInProcessScanner(), "this process (no scan helper on this platform yet)");
#endif
}

} // namespace feathers::hosting
