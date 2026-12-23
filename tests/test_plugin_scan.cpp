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
// THE PLUGIN SCAN HELPER AND THE HOST'S SIDE OF IT: a plugin that aborts, crashes, ends the process, hangs, is slow, prints, refuses, or answers with more than the protocol allows is a verdict on a FILE and never
// reaches the test process; the answer is judged as untrusted text; the helper runs from memory (or from a file when memory will not run it) with a minimal environment and no inherited descriptors. Linux only.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "hosting/plugin_directory.h"
#include "hosting/process_run.h"
#include "hosting/process_scanner.h"
#include "hosting/scan_protocol.h"

#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

using namespace feathers::hosting;
namespace fs = std::filesystem;
using Kind = ScanVerdict::Kind;
using namespace std::chrono_literals;

namespace {

std::string probe(const char* mode) { return std::string(FEATHERS_SCAN_PROBE_DIR) + "/scan_probe_" + mode + ".clap"; }

ProcessScannerOptions viaFile(std::chrono::milliseconds timeout = 15s, std::chrono::milliseconds retry = 30s) {
	ProcessScannerOptions o;
	o.helperPath = FEATHERS_SCAN_HELPER_PATH;
	o.timeout = timeout;
	o.retryTimeout = retry;
	return o;
}

ProcessScannerOptions viaMemory(std::chrono::milliseconds timeout = 15s, std::chrono::milliseconds retry = 30s) {
	ProcessScannerOptions o;
	o.image = embeddedScanHelper(&o.imageSize);
	o.timeout = timeout;
	o.retryTimeout = retry;
	return o;
}

ProcessScannerOptions fake(std::chrono::milliseconds timeout = 5s) {
	ProcessScannerOptions o;
	o.helperPath = FEATHERS_SCAN_FAKE_PATH;
	o.timeout = timeout;
	o.retryTimeout = timeout;
	return o;
}

ProcessResult runFake(const char* mode, std::chrono::milliseconds timeout = 5s) {
	ProcessSpec spec;
	spec.program = FEATHERS_SCAN_FAKE_PATH;
	spec.args = { "--", mode };
	spec.timeout = timeout;
	spec.maxOutput = scanproto::kMaxOutput;
	return runProcess(spec);
}

bool alive(int pid) { return ::kill(pid, 0) == 0; }

struct Dir {
	fs::path root;
	Dir() {
		root = fs::temp_directory_path() / ("feathers-scan-test-" + std::to_string(::getpid()) + "-" + std::to_string(counter()++));
		fs::create_directories(root);
	}
	~Dir() {
		std::error_code ec;
		fs::remove_all(root, ec);
	}
	static int& counter() {
		static int n = 0;
		return n;
	}
	fs::path operator/(const std::string& s) const { return root / s; }
};

} // namespace

TEST_CASE("the helper reads a plugin file's descriptors, from a file and from memory") {
	for (const bool memory : { false, true }) {
		auto scanner = makeProcessScanner(memory ? viaMemory() : viaFile());
		REQUIRE(scanner != nullptr);
		const ScanVerdict v = scanner->read(probe("ok"));
		INFO("verdict: " << v.reason);
		REQUIRE(v.kind == Kind::Listed);
		REQUIRE(v.plugins.size() == 1);
		CHECK(v.plugins[0].id == "test.feathers.scan.ok");
		CHECK(v.plugins[0].name == "Scan Probe");
		CHECK(v.plugins[0].vendor == "Feathers tests");
		CHECK(v.plugins[0].version == "1.2.3");
		CHECK(v.plugins[0].features == std::vector<std::string> { "audio-effect", "utility" });
		CHECK(v.plugins[0].path == probe("ok"));
	}
}

TEST_CASE("the embedded helper is the helper that was built") {
	size_t size = 0;
	const unsigned char* image = embeddedScanHelper(&size);
	REQUIRE(image != nullptr);
	std::ifstream in(FEATHERS_SCAN_HELPER_PATH, std::ios::binary);
	const std::string built((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	REQUIRE(built.size() == size);
	CHECK(std::equal(built.begin(), built.end(), reinterpret_cast<const char*>(image)));
}

TEST_CASE("a plugin that aborts, crashes or ends the process is a crash verdict and this process lives") {
	auto scanner = makeProcessScanner(viaMemory());
	const ScanVerdict a = scanner->read(probe("abort"));
	CHECK(a.kind == Kind::Crash);
	CHECK(a.reason.rfind("[crash]", 0) == 0);
	CHECK(a.reason.find("signal 6") != std::string::npos);
	const ScanVerdict s = scanner->read(probe("segv"));
	CHECK(s.kind == Kind::Crash);
	CHECK((s.reason.find("signal 11") != std::string::npos || s.reason.find("exit status") != std::string::npos)); // (a sanitizer's handler turns the signal into an exit status)
	const ScanVerdict e = scanner->read(probe("exitnow"));
	CHECK(e.kind == Kind::Crash);
	CHECK(e.reason.find("exit status 7") != std::string::npos);
	CHECK(a.plugins.empty());
}

TEST_CASE("a plugin that refuses to initialise is refused, not crashed") {
	const ScanVerdict v = makeProcessScanner(viaMemory())->read(probe("refuse"));
	CHECK(v.kind == Kind::Refused);
	CHECK(v.reason.rfind("[refused]", 0) == 0);
}

TEST_CASE("a hang is killed at the timeout, tried once more at the retry timeout, then a hang verdict, and nothing is left running") {
	auto scanner = makeProcessScanner(viaMemory(300ms, 700ms));
	const auto t0 = std::chrono::steady_clock::now();
	const ScanVerdict v = scanner->read(probe("hang"));
	const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0);
	CHECK(v.kind == Kind::Hang);
	CHECK(v.reason.rfind("[hang]", 0) == 0);
	CHECK(took >= 950ms); // both attempts were made (300 + 700)
	CHECK(took < 4000ms);
}

TEST_CASE("the kill reaches the helper and its own group, by the pid that was started") {
	ProcessSpec spec;
	spec.program = FEATHERS_SCAN_HELPER_PATH;
	spec.args = { "--", probe("hang") };
	spec.timeout = 300ms;
	spec.maxOutput = scanproto::kMaxOutput;
	const ProcessResult r = runProcess(spec);
	REQUIRE(r.started);
	CHECK(r.timedOut);
	REQUIRE(r.childPid > 1);
	CHECK_FALSE(alive(r.childPid)); // reaped: no zombie, no survivor
	CHECK(::kill(-r.childPid, 0) != 0); // and nothing else in its group
}

TEST_CASE("a slow plugin inside the timeout is listed") {
	const ScanVerdict v = makeProcessScanner(viaMemory(5s, 5s))->read(probe("slow"));
	CHECK(v.kind == Kind::Listed);
	CHECK(v.plugins.size() == 1);
}

TEST_CASE("what a plugin prints cannot forge or corrupt the answer") {
	const ScanVerdict v = makeProcessScanner(viaMemory())->read(probe("spam"));
	REQUIRE(v.kind == Kind::Listed); // the forged "END 0" on stdout, stderr and fd 3 went nowhere
	CHECK(v.plugins.size() == 1);
	CHECK(v.plugins[0].id == "test.feathers.scan.spam");
}

TEST_CASE("long strings are bounded and listed; a factory larger than the protocol lists is cut") {
	const ScanVerdict l = makeProcessScanner(viaMemory())->read(probe("long"));
	REQUIRE(l.kind == Kind::Listed);
	REQUIRE(l.plugins.size() == 1);
	CHECK(l.plugins[0].name.size() <= scanproto::kMaxString);
	CHECK(l.plugins[0].name.find('\n') == std::string::npos);
	CHECK(l.plugins[0].name.find('\t') == std::string::npos);
	CHECK(l.plugins[0].vendor.size() == scanproto::kMaxString);
	const ScanVerdict m = makeProcessScanner(viaMemory())->read(probe("many"));
	REQUIRE(m.kind == Kind::Listed);
	CHECK(m.plugins.size() == scanproto::kMaxPlugins);
}

TEST_CASE("a file that is not a plugin is benign") {
	Dir d;
	std::ofstream(d / "notes.clap") << "just text";
	const ScanVerdict v = makeProcessScanner(viaMemory())->read((d / "notes.clap").string());
	CHECK(v.kind == Kind::NotAPlugin);
	CHECK_FALSE(v.reason.empty());
}

TEST_CASE("the host judges the answer as untrusted text") {
	auto scanner = makeProcessScanner(fake());
	struct Row {
		const char* mode;
		Kind kind;
		const char* inReason;
	};
	const Row rows[] = {
		{ "flood", Kind::Refused, "longer than it may" },
		{ "garbage", Kind::Refused, "does not start" },
		{ "badlen", Kind::Refused, "malformed" },
		{ "silent", Kind::Refused, "does not start" },
		{ "disagree", Kind::Refused, "disagree" },
		{ "exit9", Kind::Crash, "exit status 9" },
	};
	for (const Row& row : rows) {
		const ScanVerdict v = scanner->read(row.mode);
		INFO(row.mode << ": " << v.reason);
		CHECK(v.kind == row.kind);
		CHECK(v.reason.find(row.inReason) != std::string::npos);
		CHECK(v.plugins.empty());
	}
	CHECK(scanner->read("notplugin").kind == Kind::NotAPlugin);
	const ScanVerdict ok = scanner->read("forge");
	CHECK(ok.kind == Kind::Listed); // a well-formed answer is believed as to what it lists...
	REQUIRE(ok.plugins.size() == 1);
	CHECK(ok.plugins[0].path == "forge"); // ...but the file it came from is the host's own word
}

TEST_CASE("an answer that is closed while the helper keeps running is still bound by the timeout") {
	const auto t0 = std::chrono::steady_clock::now();
	const ProcessResult r = runFake("closeandhang", 400ms);
	CHECK(r.started);
	CHECK(r.timedOut);
	CHECK(std::chrono::steady_clock::now() - t0 < 4s);
	CHECK_FALSE(alive(r.childPid));
}

TEST_CASE("the helper holds only its answer and no descriptor of the host") {
	int pipeFds[2];
	REQUIRE(::pipe(pipeFds) == 0);
	int leaked[2] = { ::fcntl(pipeFds[0], F_DUPFD, 40), ::fcntl(pipeFds[1], F_DUPFD, 41) }; // NOT close-on-exec, and high: an ordinary host leaves descriptors like these
	::close(pipeFds[0]);
	::close(pipeFds[1]);
	REQUIRE(leaked[0] >= 40);
	REQUIRE((::fcntl(leaked[0], F_GETFD) & FD_CLOEXEC) == 0);
	const ProcessResult r = runFake("fds");
	::close(leaked[0]);
	::close(leaked[1]);
	INFO("the helper held: " << r.out);
	REQUIRE(r.started);
	std::vector<int> fds;
	size_t at = 0;
	while (at < r.out.size()) {
		const size_t nl = r.out.find('\n', at);
		fds.push_back(std::atoi(r.out.substr(at, nl - at).c_str()));
		at = nl + 1;
	}
	// 0, 1, 2 (/dev/null), 3 (the answer), and the directory the listing itself opened: nothing above that
	CHECK(fds.size() <= 5);
	for (const int fd : fds) {
		CHECK(fd <= 4);
	}
	CHECK(std::find(fds.begin(), fds.end(), leaked[0]) == fds.end());
	CHECK(std::find(fds.begin(), fds.end(), leaked[1]) == fds.end());
}

TEST_CASE("the helper's environment is the minimal one") {
	::setenv("FEATHERS_SCAN_TEST_SECRET", "hello", 1);
	::setenv("XDG_CONFIG_HOME", "/tmp/xdg-test", 1);
	const ProcessResult r = runFake("env");
	::unsetenv("FEATHERS_SCAN_TEST_SECRET");
	REQUIRE(r.started);
	CHECK(r.out.find("FEATHERS_SCAN_TEST_SECRET") == std::string::npos);
	CHECK(r.out.find("XDG_CONFIG_HOME=/tmp/xdg-test") != std::string::npos);
	CHECK(r.out.find("HOME=") != std::string::npos);
}

TEST_CASE("the helper runs in a group of its own") {
	const ProcessResult r = runFake("pid");
	REQUIRE(r.started);
	int pid = 0;
	int pgid = 0;
	REQUIRE(std::sscanf(r.out.c_str(), "%d %d", &pid, &pgid) == 2);
	CHECK(pgid == pid);
	CHECK(pgid != ::getpgrp());
}

TEST_CASE("a host that ignores its children's exit still gets a judged answer") {
	struct sigaction ignore {};
	ignore.sa_handler = SIG_IGN;
	struct sigaction before {};
	REQUIRE(::sigaction(SIGCHLD, &ignore, &before) == 0);
	const ScanVerdict v = makeProcessScanner(viaMemory())->read(probe("ok"));
	const ScanVerdict crash = makeProcessScanner(viaMemory())->read(probe("abort"));
	const ProcessResult hang = runFake("closeandhang", 400ms);
	::sigaction(SIGCHLD, &before, nullptr);
	CHECK(v.kind == Kind::Listed);
	CHECK(crash.kind == Kind::Crash); // no answer: judged by that, with no status to read
	CHECK(hang.timedOut);
}

TEST_CASE("memory that will not run an image: the helper is written once to the cache directory under its contents' name") {
	Dir d;
	ProcessScannerOptions o = viaMemory();
	o.avoidMemory = true;
	o.extractDir = d.root;
	auto scanner = makeProcessScanner(o);
	const ScanVerdict v = scanner->read(probe("ok"));
	REQUIRE(v.kind == Kind::Listed);
	std::vector<fs::path> files;
	for (const auto& e : fs::directory_iterator(d.root)) {
		files.push_back(e.path());
	}
	REQUIRE(files.size() == 1);
	CHECK(files[0].filename().string().rfind("scan-", 0) == 0);
	struct stat st {};
	REQUIRE(::stat(files[0].c_str(), &st) == 0);
	CHECK((st.st_mode & 0777) == 0700);
	CHECK(scanner->road().find("a file") != std::string::npos);
	const auto stamp = fs::last_write_time(files[0]);
	auto second = makeProcessScanner(o);
	CHECK(second->read(probe("ok")).kind == Kind::Listed);
	CHECK(fs::last_write_time(files[0]) == stamp); // reused, not written again
}

TEST_CASE("a helper that cannot be started is Unavailable, which is the file's innocence") {
	ProcessScannerOptions o;
	o.helperPath = "/nonexistent/feathers-plugin-scan";
	const ScanVerdict v = makeProcessScanner(o)->read(probe("ok"));
	CHECK(v.kind == Kind::Unavailable);
	CHECK_FALSE(v.reason.empty());
	ProcessScannerOptions none; // no image and no path
	CHECK(makeProcessScanner(none)->read(probe("ok")).kind == Kind::Unavailable);
}

//------------------------------------------------------------------------------------------------//
// THE DIRECTORY                                                                                    //
//------------------------------------------------------------------------------------------------//

namespace {
DirectoryPaths pathsIn(const Dir& d, const fs::path& search) {
	DirectoryPaths p;
	p.cacheFile = d / "cache.txt";
	p.blocklistFile = d / "blocklist.txt";
	p.sentinelFile = d / "sentinel.txt";
	p.searchPaths = { search };
	return p;
}
void copyProbe(const char* mode, const fs::path& to) { fs::copy_file(probe(mode), to / (std::string("probe_") + mode + ".clap"), fs::copy_options::overwrite_existing); }
} // namespace

TEST_CASE("a scan with a crashing, a hanging and a good plugin lists the good one and blocklists the others with their class") {
	Dir d;
	const fs::path plugins = d / "plugins";
	fs::create_directories(plugins);
	for (const char* m : { "ok", "abort", "hang", "refuse", "exitnow" }) {
		copyProbe(m, plugins);
	}
	PluginDirectory dir(pathsIn(d, plugins), makeProcessScanner(viaMemory(500ms, 800ms)));
	dir.load();
	dir.scan(true);
	const std::vector<PluginInfo> all = dir.everything();
	REQUIRE(all.size() == 1);
	CHECK(all[0].id == "test.feathers.scan.ok");
	const std::string crash = dir.blockedReasonFor((plugins / "probe_abort.clap").string());
	const std::string hang = dir.blockedReasonFor((plugins / "probe_hang.clap").string());
	const std::string refuse = dir.blockedReasonFor((plugins / "probe_refuse.clap").string());
	CHECK(crash.rfind("[crash]", 0) == 0);
	CHECK(hang.rfind("[hang]", 0) == 0);
	CHECK(refuse.rfind("[refused]", 0) == 0);
	CHECK(dir.blockedReasonFor((plugins / "probe_exitnow.clap").string()).rfind("[crash]", 0) == 0);
	CHECK(dir.blocked().size() == 4);
	CHECK(dir.scanRoad().find("helper process") != std::string::npos);

	// THE BLOCKLIST SURVIVES A RESTART AND A BLOCKED FILE IS NOT OPENED AGAIN
	PluginDirectory again(pathsIn(d, plugins), makeProcessScanner(viaMemory(500ms, 800ms)));
	again.load();
	CHECK(again.blocked().size() == 4);
	again.scan(false);
	CHECK(again.filesReadForTest() == 0);
}

TEST_CASE("a blocked file is read again when the user retries it") {
	Dir d;
	const fs::path plugins = d / "plugins";
	fs::create_directories(plugins);
	copyProbe("abort", plugins);
	PluginDirectory dir(pathsIn(d, plugins), makeProcessScanner(viaMemory()));
	dir.load();
	dir.scan(true);
	const std::string path = (plugins / "probe_abort.clap").string();
	REQUIRE(dir.blockedReasonFor(path).rfind("[crash]", 0) == 0);
	CHECK(dir.unblock(path));
	CHECK(dir.blockedReasonFor(path).empty());
	dir.scan(false);
	CHECK(dir.filesReadForTest() == 2); // read again (and blocked again, the same verdict)
	CHECK(dir.blockedReasonFor(path).rfind("[crash]", 0) == 0);
}

TEST_CASE("a helper that cannot start reads the file in this process, inside the sentinel, and says so; a helper that started and failed never does") {
	Dir d;
	const fs::path plugins = d / "plugins";
	fs::create_directories(plugins);
	copyProbe("ok", plugins);
	ProcessScannerOptions broken;
	broken.helperPath = "/nonexistent/feathers-plugin-scan";
	PluginDirectory dir(pathsIn(d, plugins), makeProcessScanner(broken));
	dir.load();
	dir.scan(true);
	REQUIRE(dir.everything().size() == 1);
	CHECK(dir.everything()[0].id == "test.feathers.scan.ok");
	CHECK(dir.scanRoad().rfind("this process", 0) == 0);
	CHECK(dir.scanRoad().find("could not be started") != std::string::npos);
	CHECK_FALSE(fs::exists(d / "sentinel.txt")); // removed after the read
	// (a plugin that aborted would have ended THIS test process: the crash case above is the proof it is never read here after a failed helper)
}

TEST_CASE("the answer's grammar: every deviation is a rejection and nothing reads past the text") {
	using namespace scanproto;
	PluginInfo p;
	p.id = "a.b";
	p.name = "N";
	p.features = { "audio-effect" };
	const std::string good = encodeOk({ p });
	CHECK(parse(good).ok);
	CHECK_FALSE(parse(good.substr(0, good.size() - 1)).ok);                // no final newline
	CHECK_FALSE(parse(good.substr(0, good.size() - 8)).ok);                // cut inside END
	CHECK_FALSE(parse(good + "x").ok);                                      // trailing text
	CHECK_FALSE(parse("FEATHERS-SCAN 2\nEND 0\n").ok);                     // another version
	CHECK_FALSE(parse("FEATHERS-SCAN 1\nP 3:a.b 1:N 0: 0: 0:\nEND 2\n").ok); // count mismatch
	CHECK_FALSE(parse("FEATHERS-SCAN 1\nP 300:" + std::string(300, 'a') + " 0: 0: 0: 0:\nEND 1\n").ok); // over a field's limit
	CHECK_FALSE(parse("FEATHERS-SCAN 1\nP 4:a\tb 0: 0: 0: 0:\nEND 1\n").ok); // a control character inside a field
	CHECK_FALSE(parse("FEATHERS-SCAN 1\nP 0: 0: 0: 0: 0:\nEND 1\n").ok);   // an empty id
	CHECK_FALSE(parse(std::string(kMaxOutput + 1, 'x')).ok);
	std::string many = "FEATHERS-SCAN 1\n";
	for (size_t i = 0; i <= kMaxPlugins; ++i) {
		many += "P 1:a 0: 0: 0: 0:\n";
	}
	many += "END " + std::to_string(kMaxPlugins + 1) + "\n";
	CHECK_FALSE(parse(many).ok);
	const Parsed none = parse(encodeNotAPlugin("why"));
	CHECK(none.ok);
	CHECK(none.notAPlugin);
	CHECK(none.message == "why");
}

//------------------------------------------------------------------------------------------------//
// THE FIRST-OPEN GUARD                                                                             //
//------------------------------------------------------------------------------------------------//

#include "hosting/hosting_prefs.h"

namespace {

/// THE FIRST-OPEN SENTINELS IN A STATE DIRECTORY (each instance has one of its own: "first-open.sentinel.<pid>-<n>").
int sentinelCount(const fs::path& dir) {
	int n = 0;
	for (const auto& e : fs::directory_iterator(dir)) {
		n += e.path().filename().string().rfind("first-open.sentinel", 0) == 0 ? 1 : 0;
	}
	return n;
}

DirectoryPaths statePaths(const fs::path& dir) {
	DirectoryPaths p;
	p.cacheFile = dir / "cache.txt";
	p.blocklistFile = dir / "blocklist.txt";
	p.sentinelFile = dir / "sentinel.txt";
	p.firstOpenFile = dir / "first-open.sentinel";
	p.openedFile = dir / "opened.txt";
	return p;
}

ProcessResult openInChild(const fs::path& state, const std::string& file, bool activate) {
	ProcessSpec spec;
	spec.program = FEATHERS_FIRST_OPEN_CHILD_PATH;
	spec.args = { state.string(), file, activate ? "1" : "0" };
	spec.timeout = 20s;
	spec.maxOutput = 1000;
	return runProcess(spec);
}

struct HostingOn {
	bool was = hostingEnabled();
	HostingOn() { setHostingEnabled(true); }
	~HostingOn() { setHostingEnabled(was); }
};

} // namespace

TEST_CASE("a plugin that ends the process when it is first initialised or activated is blocklisted at the next start, with the reason") {
	const HostingOn on;
	for (const bool activation : { false, true }) {
		Dir d;
		const char* mode = activation ? "abortactivate" : "abortinit";
		const fs::path file = d / (std::string(mode) + ".clap");
		fs::copy_file(probe(mode), file);
		const ProcessResult r = openInChild(d.root, file.string(), true);
		INFO(mode);
		REQUIRE(r.started);
		CHECK(r.signalled);
		CHECK(r.signal == SIGABRT);
		CHECK(sentinelCount(d.root) == 1); // what the process left behind
		PluginDirectory next(statePaths(d.root), makeInProcessScanner());
		next.load();
		const std::string why = next.blockedReasonFor(file.string());
		CHECK(why.rfind("[crash]", 0) == 0);
		CHECK(why.find("first time") != std::string::npos);
		CHECK_FALSE(next.openedBefore(file.string()));
		CHECK(sentinelCount(d.root) == 0);
	}
}

TEST_CASE("a plugin that opens once is on the opened list and is no longer guarded; a changed file is guarded again") {
	const HostingOn on;
	Dir d;
	const fs::path file = d / "fine.clap";
	fs::copy_file(probe("abortinit"), file); // it aborts in plugin.init: so the working one is the plain "ok" probe below
	fs::remove(file);
	fs::copy_file(probe("ok"), file);
	const ProcessResult r = openInChild(d.root, file.string(), true);
	REQUIRE(r.started);
	CHECK(r.exitCode == 0);
	CHECK(sentinelCount(d.root) == 0); // gone: nothing ended the process
	PluginDirectory again(statePaths(d.root), makeInProcessScanner());
	again.load();
	CHECK(again.blocked().empty());
	CHECK(again.openedBefore(file.string()));
	CHECK_FALSE(again.beginFirstOpen(file.string())); // opened before: no sentinel
	CHECK(sentinelCount(d.root) == 0);
	fs::last_write_time(file, fs::last_write_time(file) + 10s); // the file changed: it is a new file
	CHECK_FALSE(again.openedBefore(file.string()));
	CHECK(again.beginFirstOpen(file.string()));
	CHECK(sentinelCount(d.root) == 1);
	again.endFirstOpen(file.string(), false);
	CHECK(sentinelCount(d.root) == 0);
	CHECK_FALSE(again.openedBefore(file.string()));
}

TEST_CASE("a plugin that merely refuses is neither blocklisted nor counted as opened, and leaves no sentinel") {
	const HostingOn on;
	Dir d;
	const fs::path file = d / "refuses.clap";
	fs::copy_file(probe("refuse"), file);
	const ProcessResult r = openInChild(d.root, file.string(), true);
	REQUIRE(r.started);
	CHECK(r.exitCode == 3);
	CHECK(sentinelCount(d.root) == 0);
	PluginDirectory next(statePaths(d.root), makeInProcessScanner());
	next.load();
	CHECK(next.blocked().empty());
	CHECK_FALSE(next.openedBefore(file.string()));
}

TEST_CASE("the first-open guard is off with hosting off, and with no state file") {
	Dir d;
	const fs::path file = d / "fine.clap";
	fs::copy_file(probe("ok"), file);
	PluginDirectory dir(statePaths(d.root), makeInProcessScanner());
	dir.load();
	{
		const HostingOn on;
		setHostingEnabled(false);
		CHECK_FALSE(dir.beginFirstOpen(file.string()));
	}
	DirectoryPaths none = statePaths(d.root);
	none.firstOpenFile.clear();
	PluginDirectory unguarded(none, makeInProcessScanner());
	const HostingOn on;
	CHECK_FALSE(unguarded.beginFirstOpen(file.string()));
	CHECK(dir.beginFirstOpen(file.string()));
	dir.endFirstOpen(file.string(), false);
}

TEST_CASE("two instances in one process, and two processes, first-opening files at once never blame a healthy plugin") {
	const HostingOn on;
	Dir d;
	const fs::path a = d / "a.clap";
	const fs::path b = d / "b.clap";
	fs::copy_file(probe("ok"), a);
	fs::copy_file(probe("ok"), b);
	// FEATHERS AND THE CHAIN IN ONE HOST: two directories, one state directory, each with a sentinel of its own.
	PluginDirectory feathers(statePaths(d.root), makeInProcessScanner());
	PluginDirectory chain(statePaths(d.root), makeInProcessScanner());
	feathers.load();
	chain.load();
	REQUIRE(feathers.beginFirstOpen(a.string()));
	REQUIRE(chain.beginFirstOpen(b.string()));
	CHECK(sentinelCount(d.root) == 2);
	// A THIRD INSTANCE STARTING NOW (a new track) finds two sentinels of a LIVE process: not crashes.
	PluginDirectory newcomer(statePaths(d.root), makeInProcessScanner());
	newcomer.load();
	CHECK(newcomer.blocked().empty());
	CHECK(sentinelCount(d.root) == 2);
	chain.endFirstOpen(b.string(), true);
	CHECK(sentinelCount(d.root) == 1); // the other instance's sentinel is not the one that went
	feathers.endFirstOpen(a.string(), true);
	CHECK(sentinelCount(d.root) == 0);
	PluginDirectory later(statePaths(d.root), makeInProcessScanner());
	later.load();
	CHECK(later.blocked().empty());
	CHECK(later.openedBefore(a.string())); // both instances' entries are on the shared list: neither overwrote the other
	CHECK(later.openedBefore(b.string()));

	// TWO HOST PROCESSES OPENING THE SAME NEVER-OPENED FILE AT ONCE, four times over
	const fs::path same = d / "same.clap";
	fs::copy_file(probe("ok"), same);
	std::vector<std::thread> threads;
	std::vector<int> codes(4, -1);
	for (size_t i = 0; i < codes.size(); ++i) {
		threads.emplace_back([&, i] {
			const ProcessResult r = openInChild(d.root, same.string(), true);
			codes[i] = r.started && !r.signalled ? r.exitCode : -2;
		});
	}
	for (std::thread& t : threads) {
		t.join();
	}
	for (const int c : codes) {
		CHECK(c == 0);
	}
	CHECK(sentinelCount(d.root) == 0);
	PluginDirectory last(statePaths(d.root), makeInProcessScanner());
	last.load();
	CHECK(last.blocked().empty());
	CHECK(last.openedBefore(same.string()));
	CHECK(last.openedBefore(a.string())); // and nothing was lost from the list
}

TEST_CASE("the shared opened list loses no entry when four instances mark files opened at once, many times over") {
	// FOUR DIRECTORIES ON ONE STATE DIRECTORY (Feathers, the Chain, two hosts), each marking its own files opened as fast as it can: every mark must be on the list a later start reads. The instrument is the count of
	// marks that are missing; a list rewritten in place by whoever finishes last loses the ones another writer had just put there.
	const HostingOn on;
	Dir d;
	constexpr int kInstances = 4;
	constexpr int kMarksEach = 80;
	std::vector<std::unique_ptr<PluginDirectory>> dirs;
	for (int t = 0; t < kInstances; ++t) {
		dirs.push_back(std::make_unique<PluginDirectory>(statePaths(d.root), makeInProcessScanner()));
		dirs.back()->load();
	}
	std::vector<std::vector<std::string>> files(kInstances);
	for (int t = 0; t < kInstances; ++t) {
		for (int i = 0; i < kMarksEach; ++i) {
			const fs::path f = d / ("w" + std::to_string(t) + "_" + std::to_string(i) + ".clap");
			std::ofstream(f) << "x";
			files[static_cast<size_t>(t)].push_back(f.string());
		}
	}
	std::vector<std::thread> threads;
	for (int t = 0; t < kInstances; ++t) {
		threads.emplace_back([&, t] {
			for (const std::string& f : files[static_cast<size_t>(t)]) {
				if (dirs[static_cast<size_t>(t)]->beginFirstOpen(f)) {
					dirs[static_cast<size_t>(t)]->endFirstOpen(f, true);
				}
			}
		});
	}
	for (std::thread& t : threads) {
		t.join();
	}
	PluginDirectory later(statePaths(d.root), makeInProcessScanner());
	later.load();
	CHECK(later.blocked().empty());
	int missing = 0;
	for (const std::vector<std::string>& each : files) {
		for (const std::string& f : each) {
			missing += later.openedBefore(f) ? 0 : 1;
		}
	}
	CHECK(missing == 0);
	CHECK(sentinelCount(d.root) == 0);
}

TEST_CASE("four host processes first-opening four different files at once, round after round, lose no mark from the list") {
	const HostingOn on;
	Dir d;
	constexpr int kRounds = 20;
	constexpr int kProcs = 4;
	std::vector<fs::path> all;
	for (int r = 0; r < kRounds; ++r) {
		std::vector<fs::path> round;
		for (int p = 0; p < kProcs; ++p) {
			const fs::path f = d / ("r" + std::to_string(r) + "p" + std::to_string(p) + ".clap");
			fs::copy_file(probe("ok"), f);
			round.push_back(f);
			all.push_back(f);
		}
		std::vector<std::thread> threads;
		std::vector<int> codes(kProcs, -1);
		for (int p = 0; p < kProcs; ++p) {
			threads.emplace_back([&, p] {
				const ProcessResult res = openInChild(d.root, round[static_cast<size_t>(p)].string(), true);
				codes[static_cast<size_t>(p)] = res.started && !res.signalled ? res.exitCode : -2;
			});
		}
		for (std::thread& t : threads) {
			t.join();
		}
		for (const int c : codes) {
			REQUIRE(c == 0);
		}
	}
	PluginDirectory last(statePaths(d.root), makeInProcessScanner());
	last.load();
	CHECK(last.blocked().empty());
	int missing = 0;
	for (const fs::path& f : all) {
		missing += last.openedBefore(f.string()) ? 0 : 1;
	}
	CHECK(missing == 0);
}

TEST_CASE("an old opened list is read as it is, and a later mark for a file replaces its entry") {
	const HostingOn on;
	Dir d;
	const fs::path a = d / "a.clap";
	const fs::path b = d / "b.clap";
	fs::copy_file(probe("ok"), a);
	fs::copy_file(probe("ok"), b);
	const DirectoryPaths paths = statePaths(d.root);
	// THE FILE AS EVERY EARLIER BUILD WROTE IT: one "opened" line a file (a's taken from a directory that marked it, so its mtime is the platform's), and one for b with an mtime it never had.
	std::string aLine;
	{
		Dir scratch;
		PluginDirectory marker(statePaths(scratch.root), makeInProcessScanner());
		marker.load();
		REQUIRE(marker.beginFirstOpen(a.string()));
		marker.endFirstOpen(a.string(), true);
		std::ifstream in(statePaths(scratch.root).openedFile);
		std::getline(in, aLine);
		REQUIRE(aLine.rfind("opened\t", 0) == 0);
	}
	{
		std::ofstream out(paths.openedFile);
		out << aLine << "\n";
		out << "opened\t" << b.string() << "\t1\n";
	}
	PluginDirectory dir(paths, makeInProcessScanner());
	dir.load();
	CHECK(dir.openedBefore(a.string()));
	CHECK_FALSE(dir.openedBefore(b.string())); // an entry for another mtime is not the file as it is now
	REQUIRE(dir.beginFirstOpen(b.string()));
	dir.endFirstOpen(b.string(), true);
	PluginDirectory again(paths, makeInProcessScanner());
	again.load();
	CHECK(again.openedBefore(a.string()));
	CHECK(again.openedBefore(b.string())); // the later line replaced the stale one
}

TEST_CASE("a host killed in the middle of a first open is indistinguishable from a crash: the file is blocklisted, says why, and Retry gives it back") {
	const HostingOn on;
	Dir d;
	const fs::path file = d / "slow-first-open.clap";
	fs::copy_file(probe("hang"), file); // inside the plugin's own entry init when the host is killed
	ProcessSpec spec;
	spec.program = FEATHERS_FIRST_OPEN_CHILD_PATH;
	spec.args = { d.root.string(), file.string(), "1" };
	spec.timeout = 500ms; // the kill (a user's force-quit) lands while the plugin is still opening
	spec.maxOutput = 1000;
	const ProcessResult r = runProcess(spec);
	REQUIRE(r.started);
	REQUIRE(r.timedOut);
	CHECK(sentinelCount(d.root) == 1);
	PluginDirectory next(statePaths(d.root), makeInProcessScanner());
	next.load();
	const std::string why = next.blockedReasonFor(file.string());
	CHECK(why.find("first time") != std::string::npos);
	CHECK(why.find("Retry") != std::string::npos); // the reason names the way back
	CHECK(sentinelCount(d.root) == 0);
	CHECK(next.unblock(file.string()));
	CHECK(next.blockedReasonFor(file.string()).empty());
	PluginDirectory after(statePaths(d.root), makeInProcessScanner());
	after.load();
	CHECK(after.blocked().empty()); // Retry survives a restart
}

