/*
 * Copyright © 2026 Owlet Records
 *
 * This file is part of Feathers.
 *
 * Feathers is free software: you can redistribute it and/or modify it under the
 * terms of the GNU General Public License as published by the Free Software Foundation,
 * either version 3 of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 * without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with this program.
 * If not, see <https://www.gnu.org/licenses/>.
 */

// THE HOST SOAK BATTERY: runs every CLAP plugin of one file or a folder through OUR hosting code (the HostedPlugin / ClapGuest roads the device uses, not a second
// host), one CHILD PROCESS per plugin with a timeout, so a crash or a hang is a recorded result and not the end of the run.
//
//   soak-host [options] <file.clap | folder>...
//     --timeout S        seconds one plugin's checks may take before the child is killed (default 240)
//     --scan-timeout S   the same for reading a file's descriptors (default 30)
//     --only TEXT        run only the checks whose name contains TEXT
//     --plugin TEXT      run only the plugins whose id contains TEXT
//     --strict           exit non-zero on a FAIL too (default: on a CRASH or a HANG)
//     --no-ftz           do not set flush-to-zero on the audio thread (default: set, as Feathers sets it around every hosted block)
//     --child-list FILE, --child-run FILE ID    internal: the two child modes
//
// ONE LINE PER PLUGIN PER CHECK: PASS, FAIL, CRASH, HANG or SKIP, and a short reason; then a table of counts. A child that dies marks the check it was in CRASH (with the signal
// and the last of what it printed, or the AddressSanitizer summary under -DFEATHERS_SANITIZE=address) and every check after it SKIP. The GUI checks need a display: run under
// scripts/venue-xvfb.sh run -- (the private one); without a display they are SKIP.
//
// THE CHECKS: descriptor (the factory's), open, params (declarations consistent), flush-inactive (params.flush while nothing runs), process-<rate>-<block> (silence, noise and an
// impulse at 44.1 and 96 kHz and blocks of 32, 512 and 4096: finite, no denormal storm, a tail that ends), param-sweep (every parameter by value events, and by param_mod where
// flagged), state-roundtrip, restart-and-rescan (requests honoured), latency-tail, gui-embedded and gui-floating (made, shown, hidden, destroyed three times), bank-rows (the
// device's 240-row bank against the parameter count), and four teardown orders. The audio thread is a thread of its own in every process check, so a plugin that asserts its
// threads is held to them.
//
// For a plugin that takes notes: controller-passage (a note under a pitch-bend sweep and a sustain pedal held across its note-off, rendered with the controllers, without
// them and with them again: how much they change, and whether the plugin renders the same passage the same way twice) and note-burst (dense notes with a controller every
// four samples, through the guest's note send, then a release: finite, held notes all ended, and what was dropped counted).
//
// NOT HERE: the bank itself filled by the device (this tool hosts the plugin, not the rack).

#include "hosting/clap_guest.h"
#include "hosting/hosted_plugin.h"
#include "hosting/plugin_directory.h"
#include "hosting/silence_gate.h"
#include "plugin/denormal_guard.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#if defined(_WIN32)
int main() {
	std::fprintf(stderr, "soak-host: this tool runs on Linux and macOS (it needs fork and a display connection)\n");
	return 2;
}
#else

#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#if defined(__linux__) && defined(FEATHERS_SOAK_X11)
#include <X11/Xlib.h>
// Xlib defines these as macros; HostedPlugin::GuiKind::None is one of ours.
#undef None
#undef Bool
#undef Status
#undef Always
#endif

extern char** environ;

namespace {

namespace fs = std::filesystem;
using namespace feathers::hosting;
using Clock = std::chrono::steady_clock;

// ---- THE PROTOCOL a child speaks: tab-separated lines that begin with "@@" (everything else a plugin prints is its own) -----------------------------------------------------

void say(const char* kind, const std::string& a, const std::string& b = {}, const std::string& c = {}) {
	std::string line = std::string("@@") + kind + "\t" + a;
	if (!b.empty() || !c.empty()) {
		line += "\t" + b + "\t" + c;
	}
	for (char& ch : line) {
		if (ch == '\n' || ch == '\r') {
			ch = ' ';
		}
	}
	std::printf("%s\n", line.c_str());
	std::fflush(stdout);
}

struct Result {
	std::string status = "PASS";
	std::string reason;
};

Result pass(std::string reason = {}) { return { "PASS", std::move(reason) }; }
Result fail(std::string reason) { return { "FAIL", std::move(reason) }; }
Result skip(std::string reason) { return { "SKIP", std::move(reason) }; }

std::string fmt(const char* f, double a = 0, double b = 0, double c = 0) {
	char buf[256];
	std::snprintf(buf, sizeof(buf), f, a, b, c);
	return buf;
}

// ---- WHAT THE HOST LENDS THE PLUGIN, and counts of what it asked ---------------------------------------------------------------------------------------------------

struct Env {
	std::string path;
	std::string id;
	std::atomic<int> mainThreadRequests { 0 };
	std::atomic<int> restartRequests { 0 };
	std::atomic<int> processRequests { 0 };
	std::atomic<int> dirtyMarks { 0 };
	std::atomic<int> guiResizeRequests { 0 };
	std::atomic<int> guiShowRequests { 0 };
	std::atomic<int> guiHideRequests { 0 };
	std::atomic<int> guiClosedCalls { 0 };
	struct Timer {
		uint32_t id;
		uint32_t periodMs;
		Clock::time_point due;
	};
	std::vector<Timer> timers;
	uint32_t nextTimer = 1;
	std::vector<std::pair<int, uint32_t>> fds;
	HostedPlugin* plugin = nullptr;
	HostRoads roads;

	Env() {
		roads.ctx = this;
		roads.requestMainThread = [](void* c) { static_cast<Env*>(c)->mainThreadRequests++; };
		roads.requestRestart = [](void* c) { static_cast<Env*>(c)->restartRequests++; };
		roads.requestProcess = [](void* c) { static_cast<Env*>(c)->processRequests++; };
		roads.markDirty = [](void* c) { static_cast<Env*>(c)->dirtyMarks++; };
		roads.registerTimer = [](void* c, uint32_t ms) -> uint32_t {
			auto* e = static_cast<Env*>(c);
			const uint32_t id = e->nextTimer++;
			e->timers.push_back({ id, std::max<uint32_t>(ms, 1), Clock::now() + std::chrono::milliseconds(ms) });
			return id;
		};
		roads.unregisterTimer = [](void* c, uint32_t id) {
			auto* e = static_cast<Env*>(c);
			e->timers.erase(std::remove_if(e->timers.begin(), e->timers.end(), [id](const Timer& t) { return t.id == id; }), e->timers.end());
		};
		roads.registerFd = [](void* c, int fd, uint32_t flags) {
			static_cast<Env*>(c)->fds.emplace_back(fd, flags);
			return true;
		};
		roads.unregisterFd = [](void* c, int fd) {
			auto* e = static_cast<Env*>(c);
			e->fds.erase(std::remove_if(e->fds.begin(), e->fds.end(), [fd](const auto& p) { return p.first == fd; }), e->fds.end());
		};
		roads.guiRequestResize = [](void* c, uint32_t, uint32_t) {
			static_cast<Env*>(c)->guiResizeRequests++;
			return true;
		};
		roads.guiRequestShow = [](void* c) { static_cast<Env*>(c)->guiShowRequests++; };
		roads.guiRequestHide = [](void* c) { static_cast<Env*>(c)->guiHideRequests++; };
		roads.guiClosed = [](void* c, bool) { static_cast<Env*>(c)->guiClosedCalls++; };
	}

	/// THE MESSAGE THREAD'S BEAT for `ms`: what the plugin asked for from other threads, its timers, and the descriptors it watches.
	void pump(int ms) {
		const auto end = Clock::now() + std::chrono::milliseconds(ms);
		do {
			if (plugin != nullptr) {
				if (mainThreadRequests.exchange(0) > 0) {
					plugin->onMainThread();
				}
				for (Timer& t : std::vector<Timer>(timers)) {
					if (Clock::now() >= t.due && plugin != nullptr) {
						plugin->onTimer(t.id);
						for (Timer& live : timers) {
							if (live.id == t.id) {
								live.due = Clock::now() + std::chrono::milliseconds(live.periodMs);
							}
						}
					}
				}
				if (!fds.empty()) {
					std::vector<pollfd> set;
					for (const auto& [fd, flags] : fds) {
						set.push_back({ fd, static_cast<short>(((flags & 1u) != 0 ? POLLIN : 0) | ((flags & 2u) != 0 ? POLLOUT : 0)), 0 });
					}
					if (::poll(set.data(), set.size(), 0) > 0) {
						for (const pollfd& p : set) {
							if (p.revents != 0 && plugin != nullptr) {
								plugin->onFd(p.fd, ((p.revents & POLLIN) != 0 ? 1u : 0u) | ((p.revents & POLLOUT) != 0 ? 2u : 0u) | ((p.revents & (POLLERR | POLLHUP)) != 0 ? 4u : 0u));
							}
						}
					}
				}
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(3));
		} while (Clock::now() < end);
	}
};

std::unique_ptr<HostedPlugin> openPlugin(Env& env, std::string* error) {
	OpenResult r = openHostedPlugin(env.path, env.id, env.roads);
	if (r.plugin == nullptr) {
		*error = r.error.empty() ? "no plugin and no reason" : r.error;
		return nullptr;
	}
	env.plugin = r.plugin.get();
	return std::move(r.plugin);
}

// ---- AUDIO -----------------------------------------------------------------------------------------------------------------------------------------------------------

enum class Signal { Silence, Noise, Impulse };

struct Meter {
	uint64_t samples = 0;
	uint64_t nonFinite = 0;
	uint64_t denormals = 0;
	uint64_t refused = 0; // blocks the plugin did not process
	double peak = 0.0;
	double worstBlockRatio = 0.0; // block time over block duration
	double meanBlockRatio = 0.0;
	uint64_t blocks = 0;
	uint64_t quietBlocks = 0; // blocks whose whole output stayed under -80 dB
	double gateClosedAt = -1.0; // seconds into the run at which the silence gate (hosting/silence_gate.h) first writes zeros for it; -1: it never did
};

/// BLOCKS OF `signal` THROUGH THE PLUGIN ON A THREAD OF ITS OWN (the audio thread), measured. The caller's thread waits.
/// `gateTail` (when not null: the plugin's reported tail, or none) runs the host's own silence gate beside the blocks, as the device that holds a plugin does, and says when it closes.
Meter runBlocks(HostedPlugin& p, double rate, int block, double seconds, Signal signal, uint32_t* seed, bool* anyBlock = nullptr, const std::optional<uint32_t>* gateTail = nullptr) {
	Meter m;
	std::thread audio([&] {
		// THE AUDIO THREAD AS FEATHERS RUNS A HOSTED PLUGIN: flush-to-zero and denormals-are-zero, as the plugin's own process() sets them for every block it runs. `--no-ftz` takes
		// them off, to see what a plugin does on a host that does not.
		std::optional<feathers::DenormalGuard> guard;
		if (std::getenv("SOAK_NO_FTZ") == nullptr) {
			guard.emplace();
		}
		feathers::hosting::SilenceGate gate;
		gate.configure(rate);
		uint64_t samplesSinceInput = 0;
		std::vector<float> l(static_cast<size_t>(block)), r(static_cast<size_t>(block));
		const int total = std::max(1, static_cast<int>(std::lround(seconds * rate / block)));
		for (int b = 0; b < total; ++b) {
			for (int i = 0; i < block; ++i) {
				float v = 0.0f;
				if (signal == Signal::Noise) {
					*seed ^= *seed << 13;
					*seed ^= *seed >> 17;
					*seed ^= *seed << 5;
					v = 0.25f * (static_cast<float>(static_cast<int32_t>(*seed)) / 2147483648.0f);
				}
				else if (signal == Signal::Impulse && b == 0 && i == 0) {
					v = 1.0f;
				}
				l[static_cast<size_t>(i)] = v;
				r[static_cast<size_t>(i)] = v;
			}
			const auto t0 = Clock::now();
			const bool ok = p.processStereo(l.data(), r.data(), block);
			const double ratio = std::chrono::duration<double>(Clock::now() - t0).count() / (static_cast<double>(block) / rate);
			m.worstBlockRatio = std::max(m.worstBlockRatio, ratio);
			m.meanBlockRatio += ratio;
			++m.blocks;
			if (!ok) {
				++m.refused;
				continue;
			}
			double blockPeak = 0.0;
			for (int i = 0; i < block; ++i) {
				for (const float x : { l[static_cast<size_t>(i)], r[static_cast<size_t>(i)] }) {
					if (std::isfinite(x)) {
						blockPeak = std::max(blockPeak, static_cast<double>(std::fabs(x)));
					}
					++m.samples;
					if (!std::isfinite(x)) {
						++m.nonFinite;
					}
					else {
						// By the bits, not by comparison: under the DAZ this thread runs with, `x != 0.0f` and fpclassify read a subnormal as zero, and the storm would be invisible to the tool that is meant to see it.
						uint32_t bits;
						std::memcpy(&bits, &x, sizeof bits);
						if ((bits & 0x7f800000u) == 0u && (bits & 0x007fffffu) != 0u) {
							++m.denormals;
						}
						m.peak = std::max(m.peak, static_cast<double>(std::fabs(x)));
					}
				}
			}
			if (blockPeak < 1.0e-4) {
				++m.quietBlocks;
			}
			if (gateTail != nullptr) {
				samplesSinceInput += static_cast<uint64_t>(block);
				const bool closed = gate.closes(signal != Signal::Silence, p.eventsInLastBlock() != 0, static_cast<float>(blockPeak), samplesSinceInput, gateTail->has_value(), gateTail->value_or(0u), block);
				if (closed && m.gateClosedAt < 0.0) {
					m.gateClosedAt = static_cast<double>(b + 1) * block / rate;
				}
			}
		}
		if (anyBlock != nullptr) {
			*anyBlock = true;
		}
	});
	audio.join();
	if (m.blocks > 0) {
		m.meanBlockRatio /= static_cast<double>(m.blocks);
	}
	return m;
}

// ---- THE CHECKS ------------------------------------------------------------------------------------------------------------------------------------------------

struct Check {
	std::string name;
	std::function<Result(Env&)> run;
};


/// WHETHER A VALUE IS ONE THE PARAMETER MAY TAKE.
double clampTo(const HostedPlugin::ParamInfo& p, double v) {
	v = std::clamp(v, p.min, p.max);
	return p.stepped ? std::round(v) : v;
}

Result checkParams(Env& env) {
	std::string error;
	auto plugin = openPlugin(env, &error);
	if (!plugin) {
		return fail(error);
	}
	const auto params = plugin->params();
	std::map<uint32_t, int> seen;
	std::string bad;
	int unnamed = 0;
	for (const auto& p : params) {
		++seen[p.id];
		if (p.name.empty()) {
			++unnamed;
		}
		if (!(p.min <= p.max) || !std::isfinite(p.min) || !std::isfinite(p.max)) {
			bad += " '" + p.name + "' range " + fmt("%g..%g", p.min, p.max) + ";";
		}
		else if (p.def < p.min - 1e-9 || p.def > p.max + 1e-9) {
			bad += " '" + p.name + "' default " + fmt("%g", p.def) + " outside " + fmt("%g..%g", p.min, p.max) + ";";
		}
		HostedPlugin::ParamInfo again;
		if (!plugin->paramInfo(p.id, &again) || again.id != p.id) {
			bad += " '" + p.name + "' paramInfo disagrees;";
		}
		double v = 0.0;
		if (!plugin->paramValue(p.id, &v) || !std::isfinite(v)) {
			bad += " '" + p.name + "' has no finite value;";
		}
		if (bad.size() > 400) {
			break;
		}
	}
	for (const auto& [id, n] : seen) {
		if (n > 1) {
			bad += " id " + std::to_string(id) + " declared " + std::to_string(n) + " times;";
		}
	}
	plugin.reset();
	env.plugin = nullptr;
	if (!bad.empty()) {
		return fail(bad.substr(0, 400));
	}
	return pass(std::to_string(params.size()) + " parameters" + (unnamed > 0 ? ", " + std::to_string(unnamed) + " unnamed" : ""));
}

Result checkFlushInactive(Env& env) {
	std::string error;
	auto plugin = openPlugin(env, &error);
	if (!plugin) {
		return fail(error);
	}
	const auto params = plugin->params();
	std::vector<HostedPlugin::GuestEvent> events(HostedPlugin::kMaxGuestEvents);
	size_t out = 0;
	for (int round = 0; round < 3; ++round) {
		for (const auto& p : params) {
			if (!p.readOnly) {
				plugin->queueParamValue(p.id, clampTo(p, 0.5 * (p.min + p.max)));
				break;
			}
		}
		plugin->flushParams();
		out += plugin->takeEvents(events.data(), events.size());
	}
	if (plugin->activate(48000.0, 512)) {
		plugin->deactivate();
		plugin->flushParams(); // and flushed again after a deactivate
		out += plugin->takeEvents(events.data(), events.size());
	}
	plugin.reset();
	env.plugin = nullptr;
	return pass(std::to_string(out) + " events out");
}

Result checkProcess(Env& env, double rate, int block) {
	std::string error;
	auto plugin = openPlugin(env, &error);
	if (!plugin) {
		return fail(error);
	}
	if (!plugin->activate(rate, block)) {
		return fail("activate refused");
	}
	HostTransport transport;
	transport.tempoBpm = 120.0;
	transport.signatureNumerator = 4;
	transport.signatureDenominator = 4;
	transport.songBeats = 0.0;
	transport.songSeconds = 0.0;
	transport.playing = true;
	HostTransport stopped = transport;
	stopped.playing = false; // a generator that runs on the song clock is silent while the song is stopped: the silence and the tail are judged with it stopped
	plugin->setTransport(stopped);
	uint32_t seed = 0x1234567u;
	std::string notes;
	std::string tailNote;
	const uint32_t latency = plugin->latencySamples();
	uint32_t tail = 0;
	const bool hasTail = plugin->tailSamples(&tail);
	// SILENCE IN: what a plugin does by itself.
	const Meter silent = runBlocks(*plugin, rate, block, 0.3, Signal::Silence, &seed);
	env.pump(5);
	plugin->setTransport(transport); // playing, for the signal
	const Meter noise = runBlocks(*plugin, rate, block, 0.4, Signal::Noise, &seed);
	const Meter impulse = runBlocks(*plugin, rate, block, 0.1, Signal::Impulse, &seed);
	plugin->setTransport(stopped);
	// THE TAIL: silence until it ends, or a cap (the plugin's own tail, else 3 s; never more than 8).
	double capSeconds = 10.0; // no reported tail: long enough to see a slow reverb fall below the silence gate's threshold and stay there for its hold
	const bool infiniteTail = hasTail && tail == HostedPlugin::kTailInfinite;
	if (hasTail && !infiniteTail) {
		capSeconds = std::min(40.0, std::max(25.0, static_cast<double>(tail) / rate + 1.5)); // the gate's hold (1 s) comes after the plugin's own tail
	}
	const std::optional<uint32_t> gateTail = hasTail ? std::optional<uint32_t>(tail) : std::nullopt;
	const Meter during = runBlocks(*plugin, rate, block, capSeconds, Signal::Silence, &seed, nullptr, &gateTail);
	const Meter last = runBlocks(*plugin, rate, block, std::max(0.1, 4.0 * block / rate), Signal::Silence, &seed);
	plugin->resetPlugin();
	const Meter afterReset = runBlocks(*plugin, rate, block, 0.1, Signal::Silence, &seed);
	env.pump(5);
	plugin->deactivate();
	plugin.reset();
	env.plugin = nullptr;

	Meter all;
	for (const Meter* m : { &silent, &noise, &impulse, &during, &last, &afterReset }) {
		all.nonFinite += m->nonFinite;
		all.denormals += m->denormals;
		all.samples += m->samples;
		all.refused += m->refused;
		all.blocks += m->blocks;
		all.meanBlockRatio += m->meanBlockRatio * static_cast<double>(m->blocks);
		all.worstBlockRatio = std::max(all.worstBlockRatio, m->worstBlockRatio);
	}
	all.meanBlockRatio /= static_cast<double>(std::max<uint64_t>(1, all.blocks));
	if (all.nonFinite > 0) {
		return fail(std::to_string(all.nonFinite) + " NaN or infinite samples in " + std::to_string(all.samples));
	}
	if (all.refused == all.blocks) {
		return fail("the plugin refused every block");
	}
	if (noise.peak > 1.0e4) {
		return fail("output peak " + fmt("%g", noise.peak) + " on noise at -12 dB");
	}
	const double denormalShare = static_cast<double>(all.denormals) / static_cast<double>(std::max<uint64_t>(1, all.samples));
	if (denormalShare > 0.01) {
		return fail(fmt("denormal storm: %.1f%% of output samples are subnormal", 100.0 * denormalShare));
	}
	if (all.meanBlockRatio > 1.0) {
		return fail(fmt("slower than real time: mean %.2f of a block's duration", all.meanBlockRatio));
	}
	if (silent.peak > 1.0e-4) {
		notes += "sounds on silence (a source, peak " + fmt("%.3g", silent.peak) + "); ";
	}
	else if (infiniteTail) {
		notes += "tail declared infinite; ";
	}
	else if (last.peak > 1.0e-4 && during.quietBlocks > 0) {
		notes += "output comes and goes on silent input (a clocked or random source); ";
	}
	else if (last.peak > 1.0e-4 && hasTail) {
		tailNote = "claimed tail " + fmt("%.2f", static_cast<double>(tail) / rate) + " s is shorter than measured: peak " + fmt("%.3g", last.peak) + " still sounding after " + fmt("%.1f", capSeconds) + " s of silence; ";
	}
	else if (last.peak > 1.0e-4) {
		return fail("the tail does not end: peak " + fmt("%.3g", last.peak) + " after " + fmt("%.1f", capSeconds) + " s of silence");
	}
	else if (last.peak > 0.0) {
		const std::string sleeps = during.gateClosedAt >= 0.0 ? "the silence gate (-130 dBFS for 1 s after the tail) closes it after " + fmt("%.1f", during.gateClosedAt) + " s: a rack holding it sleeps" : "the silence gate (-130 dBFS for 1 s after the tail) has not closed it within " + fmt("%.0f", capSeconds) + " s: a rack holding it stays awake until it does";
		tailNote = "tail ended below -80 dB but never reaches exact silence (peak " + fmt("%.3g", last.peak) + "): " + sleeps + "; ";
	}
	else {
		notes += "tail ended; ";
	}
	if (afterReset.peak > 1.0e-4 && silent.peak <= 1.0e-4) {
		notes += "reset left output " + fmt("%.3g", afterReset.peak) + "; ";
	}
	const std::string summary = notes + "latency " + std::to_string(latency) + ", mean " + fmt("%.0f%%", 100.0 * all.meanBlockRatio) + " of real time";
	if (!tailNote.empty()) {
		return { "NOTE", tailNote + summary };
	}
	return pass(summary);
}

// ---- NOTES AND CONTROLLERS ------------------------------------------------------------------------------------------------------------------------------------------

/// ONE EVENT OF A SCRIPTED PASSAGE, at its sample from the start.
struct Scripted {
	uint64_t at = 0;
	HostedPlugin::HostNote note;
};

/// ONE MORE EVENT (out of line: GCC 14 at -O3 misreads an aggregate pushed into a vector inline as an overflow of its padding).
[[gnu::noinline]] void add(std::vector<Scripted>& list, uint64_t at, const HostedPlugin::HostNote& note) {
	Scripted s;
	s.at = at;
	s.note = note;
	list.push_back(s);
}

HostedPlugin::HostNote hostNote(HostedPlugin::HostNote::Kind kind, int key, int32_t id, double velocity) {
	HostedPlugin::HostNote n;
	n.kind = kind;
	n.key = static_cast<int16_t>(key);
	n.noteId = id;
	n.velocity = velocity;
	return n;
}

HostedPlugin::HostNote controller(uint8_t status, uint8_t d1, uint8_t d2) {
	HostedPlugin::HostNote n;
	n.kind = HostedPlugin::HostNote::Kind::Midi;
	n.key = -1;
	n.noteId = -1;
	n.channel = static_cast<int16_t>(status & 0x0f);
	n.midiStatus = status;
	n.midiData1 = d1;
	n.midiData2 = d2;
	return n;
}

/// THE PASSAGE, LEFT CHANNEL, rendered on an audio thread of its own from a fresh instance (`events` sorted by sample). Empty when the plugin would not open or activate.
std::vector<float> renderScripted(Env& env, const std::vector<Scripted>& events, double rate, int block, double seconds, std::string* error, uint32_t* dropped = nullptr, uint32_t* heldAtEnd = nullptr) {
	auto plugin = openPlugin(env, error);
	if (!plugin || !plugin->activate(rate, block)) {
		if (error->empty()) {
			*error = "activate refused";
		}
		return {};
	}
	HostTransport transport;
	transport.tempoBpm = 120.0;
	transport.playing = true;
	plugin->setTransport(transport);
	std::vector<float> out;
	std::thread audio([&] {
		feathers::DenormalGuard guard;
		std::vector<float> l(static_cast<size_t>(block)), r(static_cast<size_t>(block));
		const auto total = static_cast<uint64_t>(std::llround(seconds * rate / block));
		size_t next = 0;
		for (uint64_t b = 0; b < total; ++b) {
			const uint64_t start = b * static_cast<uint64_t>(block);
			for (; next < events.size() && events[next].at < start + static_cast<uint64_t>(block); ++next) {
				HostedPlugin::HostNote n = events[next].note;
				n.offset = static_cast<uint32_t>(events[next].at - start);
				(void)plugin->queueNote(n);
			}
			std::fill(l.begin(), l.end(), 0.0f);
			std::fill(r.begin(), r.end(), 0.0f);
			if (!plugin->processStereo(l.data(), r.data(), block)) {
				std::fill(l.begin(), l.end(), 0.0f);
			}
			out.insert(out.end(), l.begin(), l.end());
		}
		if (dropped != nullptr) {
			const auto* clap = dynamic_cast<const ClapGuest*>(plugin.get());
			*dropped = plugin->notesDropped() + (clap != nullptr ? clap->controllersDropped() : 0u);
		}
		if (heldAtEnd != nullptr) {
			*heldAtEnd = plugin->heldNotes();
		}
	});
	audio.join();
	env.pump(5);
	plugin->deactivate();
	plugin.reset();
	env.plugin = nullptr;
	return out;
}

Result checkControllerPassage(Env& env) {
	std::string error;
	{
		auto probe = openPlugin(env, &error);
		if (!probe) {
			return fail(error);
		}
		if (!probe->activate(48000.0, 256)) {
			return fail("activate refused");
		}
		const bool notes = probe->takesNotes();
		probe->deactivate();
		probe.reset();
		env.plugin = nullptr;
		if (!notes) {
			return skip("no note input");
		}
	}
	constexpr double kRate = 48000.0;
	constexpr int kBlock = 256;
	constexpr double kSeconds = 1.6;
	const auto at = [](double seconds) { return static_cast<uint64_t>(std::llround(seconds * kRate)); };
	// A NOTE AT 0, ENDED AT 0.5 s UNDER A PEDAL PUT DOWN AT 0.05 s AND LIFTED AT 1.2 s; a bend through one full cycle (up to the top, down to the bottom, back) from 0.1 to 0.9 s, one step a block.
	const auto passage = [&](bool controllers) {
		std::vector<Scripted> e;
		add(e, 0, hostNote(HostedPlugin::HostNote::Kind::On, 60, 1, 0.8));
		add(e, at(0.5), hostNote(HostedPlugin::HostNote::Kind::Off, 60, 1, 0.0));
		if (controllers) {
			add(e, at(0.05), controller(0xB0, 64, 127));
			add(e, at(1.2), controller(0xB0, 64, 0));
			const uint64_t from = at(0.1);
			const uint64_t to = at(0.9);
			for (uint64_t t = from; t <= to; t += kBlock) {
				const double phase = static_cast<double>(t - from) / static_cast<double>(to - from);
				const int v = std::clamp(8192 + static_cast<int>(std::lround(8191.0 * std::sin(2.0 * 3.14159265358979323846 * phase))), 0, 16383);
				add(e, t, controller(0xE0, static_cast<uint8_t>(v & 0x7f), static_cast<uint8_t>(v >> 7)));
			}
		}
		std::stable_sort(e.begin(), e.end(), [](const Scripted& a, const Scripted& b) { return a.at < b.at; });
		return e;
	};
	const std::vector<float> with = renderScripted(env, passage(true), kRate, kBlock, kSeconds, &error);
	const std::vector<float> without = renderScripted(env, passage(false), kRate, kBlock, kSeconds, &error);
	const std::vector<float> again = renderScripted(env, passage(true), kRate, kBlock, kSeconds, &error);
	const std::vector<float> without2 = renderScripted(env, passage(false), kRate, kBlock, kSeconds, &error); // the plugin's own run-to-run difference, for a plugin that is not deterministic
	if (with.empty() || without.empty() || again.empty() || without2.empty() || with.size() != without.size() || with.size() != again.size() || with.size() != without2.size()) {
		return fail("a render did not run: " + error);
	}
	double diff = 0.0;
	double repeat = 0.0;
	double level = 0.0;
	double own = 0.0;
	double ownRepeat = 0.0;
	for (size_t i = 0; i < with.size(); ++i) {
		own += static_cast<double>(without[i] - without2[i]) * static_cast<double>(without[i] - without2[i]);
		ownRepeat += static_cast<double>(with[i] - again[i]) * static_cast<double>(with[i] - again[i]);
		diff += static_cast<double>(with[i] - without[i]) * static_cast<double>(with[i] - without[i]);
		repeat = std::max(repeat, static_cast<double>(std::fabs(with[i] - again[i])));
		level += static_cast<double>(with[i]) * static_cast<double>(with[i]);
	}
	const auto energy = [&](const std::vector<float>& v, uint64_t a, uint64_t b) {
		double sum = 0.0;
		for (uint64_t i = a; i < b && i < v.size(); ++i) {
			sum += static_cast<double>(v[i]) * static_cast<double>(v[i]);
		}
		return sum;
	};
	const double sustainWith = energy(with, at(0.5), at(1.2));
	const double sustainWithout = energy(without, at(0.5), at(1.2));
	const bool identical = std::memcmp(with.data(), again.data(), with.size() * sizeof(float)) == 0;
	const std::string numbers = fmt("RMS of with-minus-without %.4g (RMS of with %.4g); ", std::sqrt(diff / static_cast<double>(with.size())), std::sqrt(level / static_cast<double>(with.size())))
	                            + fmt("energy 0.5-1.2 s after the note-off: with %.4g, without %.4g; ", sustainWith, sustainWithout)
	                            + (identical ? std::string("the two renders with controllers are bit-identical")
	                                         : fmt("the two renders with controllers differ by up to %.3g (RMS %.4g), and two without them by RMS %.4g: the plugin does not render a passage the same way twice",
	                                               repeat, std::sqrt(ownRepeat / static_cast<double>(with.size())), std::sqrt(own / static_cast<double>(with.size()))));
	if (level == 0.0) {
		return { "NOTE", "silent passage: " + numbers };
	}
	if (diff == 0.0) {
		return fail("the controllers changed nothing: " + numbers);
	}
	return identical ? pass(numbers) : Result { "NOTE", numbers };
}

Result checkNoteBurst(Env& env) {
	constexpr double kRate = 48000.0;
	constexpr int kBlock = 64;
	constexpr double kSeconds = 2.0;
	// A NOTE EVERY 8 SAMPLES (each held for 40), A CONTROLLER EVERY 4: sustain, bend, channel and poly pressure, mod wheel and a program change in turn, on two channels.
	std::vector<Scripted> e;
	const auto total = static_cast<uint64_t>(kSeconds * kRate) - 4800;
	for (uint64_t t = 0; t < total; t += 4) {
		const auto k = static_cast<uint32_t>(t / 4);
		const uint8_t ch = static_cast<uint8_t>(k % 2);
		switch (k % 6) {
		case 0: add(e, t, controller(static_cast<uint8_t>(0xB0 | ch), 64, (k / 6) % 2 == 0 ? 127 : 0)); break;
		case 1: add(e, t, controller(static_cast<uint8_t>(0xE0 | ch), static_cast<uint8_t>(k & 0x7f), static_cast<uint8_t>((k >> 7) & 0x7f))); break;
		case 2: add(e, t, controller(static_cast<uint8_t>(0xD0 | ch), static_cast<uint8_t>(k & 0x7f), 0)); break;
		case 3: add(e, t, controller(static_cast<uint8_t>(0xA0 | ch), static_cast<uint8_t>(48 + k % 24), static_cast<uint8_t>(k & 0x7f))); break;
		case 4: add(e, t, controller(static_cast<uint8_t>(0xB0 | ch), 1, static_cast<uint8_t>(k & 0x7f))); break;
		default: add(e, t, controller(static_cast<uint8_t>(0xC0 | ch), static_cast<uint8_t>(k % 8), 0)); break;
		}
		if (t % 8 == 0) {
			const int key = 48 + static_cast<int>((t / 8) % 24);
			add(e, t, hostNote(HostedPlugin::HostNote::Kind::On, key, static_cast<int32_t>(t), 0.7));
			add(e, t + 40, hostNote(HostedPlugin::HostNote::Kind::Off, key, static_cast<int32_t>(t), 0.0));
		}
	}
	add(e, total, controller(0xB0, 64, 0));
	add(e, total, controller(0xB1, 64, 0));
	std::stable_sort(e.begin(), e.end(), [](const Scripted& a, const Scripted& b) { return a.at < b.at; });
	std::string error;
	{
		auto probe = openPlugin(env, &error);
		if (!probe) {
			return fail(error);
		}
		const bool notes = probe->activate(kRate, kBlock) && probe->takesNotes();
		probe->deactivate();
		probe.reset();
		env.plugin = nullptr;
		if (!notes) {
			return skip("no note input");
		}
	}
	uint32_t dropped = 0;
	uint32_t held = 0;
	const std::vector<float> out = renderScripted(env, e, kRate, kBlock, kSeconds, &error, &dropped, &held);
	if (out.empty()) {
		return fail("the burst did not run: " + error);
	}
	uint64_t nonFinite = 0;
	double peak = 0.0;
	double lastPeak = 0.0;
	for (size_t i = 0; i < out.size(); ++i) {
		if (!std::isfinite(out[i])) {
			++nonFinite;
			continue;
		}
		peak = std::max(peak, static_cast<double>(std::fabs(out[i])));
		if (i + 2400 >= out.size()) {
			lastPeak = std::max(lastPeak, static_cast<double>(std::fabs(out[i])));
		}
	}
	const auto controllers = std::count_if(e.begin(), e.end(), [](const Scripted& s) { return s.note.kind == HostedPlugin::HostNote::Kind::Midi; });
	const std::string summary = std::to_string(e.size()) + " events (" + std::to_string(controllers) + " controllers) in " + fmt("%.1f", kSeconds) + " s, " + std::to_string(dropped) + " not delivered (room or form), peak " + fmt("%.3g", peak) + ", last 50 ms peak " + fmt("%.3g", lastPeak);
	if (nonFinite > 0) {
		return fail(std::to_string(nonFinite) + " NaN or infinite samples: " + summary);
	}
	if (held != 0) {
		return fail(std::to_string(held) + " notes still held after every end was sent: " + summary);
	}
	return pass(summary);
}

Result checkParamSweep(Env& env) {
	std::string error;
	auto plugin = openPlugin(env, &error);
	if (!plugin) {
		return fail(error);
	}
	if (!plugin->activate(48000.0, 512)) {
		return fail("activate refused");
	}
	const auto params = plugin->params();
	uint32_t seed = 0x9E3779B9u;
	const auto start = Clock::now();
	size_t swept = 0;
	size_t modulated = 0;
	std::string bad;
	std::vector<HostedPlugin::GuestEvent> events(HostedPlugin::kMaxGuestEvents);
	for (const auto& p : params) {
		if (std::chrono::duration<double>(Clock::now() - start).count() > 80.0) {
			break;
		}
		if (p.readOnly) {
			continue;
		}
		++swept;
		for (const double v : { p.min, p.max, p.def, 0.5 * (p.min + p.max), p.min + 0.37 * (p.max - p.min) }) {
			plugin->queueParamValue(p.id, clampTo(p, v));
			const Meter m = runBlocks(*plugin, 48000.0, 512, 512.0 / 48000.0, Signal::Noise, &seed);
			(void)plugin->takeEvents(events.data(), events.size());
			if (m.nonFinite > 0 && bad.size() < 300) {
				bad += " '" + p.name + "'=" + fmt("%g", clampTo(p, v)) + " gave " + std::to_string(m.nonFinite) + " non-finite samples;";
			}
			double back = 0.0;
			if (plugin->paramValue(p.id, &back) && !std::isfinite(back) && bad.size() < 300) {
				bad += " '" + p.name + "' reads back non-finite;";
			}
		}
		if (p.modulatable) {
			++modulated;
			for (const double amount : { 0.5, -0.5, 0.0 }) {
				plugin->queueParamMod(p.id, amount * (p.max - p.min));
				const Meter m = runBlocks(*plugin, 48000.0, 512, 512.0 / 48000.0, Signal::Noise, &seed);
				if (m.nonFinite > 0 && bad.size() < 300) {
					bad += " '" + p.name + "' modulated by " + fmt("%g", amount) + " of its range gave non-finite output;";
				}
			}
		}
	}
	env.pump(5);
	plugin->deactivate();
	plugin.reset();
	env.plugin = nullptr;
	if (!bad.empty()) {
		return fail(bad);
	}
	return pass(std::to_string(swept) + " of " + std::to_string(params.size()) + " swept by value, " + std::to_string(modulated) + " by param_mod");
}

/// ONE SAVE, LOAD, COMPARE ROUND: the values named by parameter id, read after the plugin has had the exchange a host gives a plugin that is not processing (a plugin may apply a
/// loaded state on its next flush or block, as the specification lets it: Six Sines does), and whether a second save gives the first save's bytes.
struct StateRun {
	std::string error;
	size_t bytes = 0;
	size_t compared = 0;
	size_t differ = 0;
	std::string bad;
	bool resavedSame = false;
};

StateRun stateRun(Env& env, bool moveParams) {
	StateRun run;
	std::string error;
	auto plugin = openPlugin(env, &error);
	if (!plugin) {
		run.error = error;
		return run;
	}
	if (!plugin->activate(48000.0, 512)) {
		run.error = "activate refused";
		return run;
	}
	const auto params = plugin->params();
	uint32_t seed = 7;
	size_t moved = 0;
	if (moveParams) {
		for (const auto& p : params) {
			if (p.readOnly || p.hidden || moved >= 64) {
				continue;
			}
			const double target = clampTo(p, p.min + (p.def - p.min < 0.5 * (p.max - p.min) ? 0.73 : 0.21) * (p.max - p.min));
			plugin->queueParamValue(p.id, target);
			++moved;
		}
	}
	(void)runBlocks(*plugin, 48000.0, 512, 0.05, Signal::Noise, &seed);
	env.pump(150); // a plugin may publish what its audio thread took to a main-thread mirror on its own beat: a host's idle loop runs it before the next read
	std::map<uint32_t, double> before;
	for (const auto& p : params) {
		double v = 0.0;
		if (plugin->paramValue(p.id, &v)) {
			before[p.id] = v;
		}
	}
	std::vector<uint8_t> bytes;
	if (!plugin->saveState(bytes)) {
		plugin->deactivate();
		run.error = "saveState answered false";
		return run;
	}
	run.bytes = bytes.size();
	plugin->deactivate();
	plugin.reset();
	env.plugin = nullptr;
	plugin = openPlugin(env, &error);
	if (!plugin) {
		run.error = "reopen: " + error;
		return run;
	}
	if (!plugin->activate(48000.0, 512)) {
		run.error = "activate refused after reopen";
		return run;
	}
	if (!plugin->loadState(bytes.data(), bytes.size())) {
		run.error = "loadState refused its own saved " + std::to_string(bytes.size()) + " bytes";
		return run;
	}
	plugin->flushParams(); // WHAT A HOST DOES FOR A PLUGIN IT IS NOT PROCESSING: a plugin that applies a loaded state on its next flush (it asks for one) is judged after it
	env.pump(150);
	for (const auto& p : params) {
		const auto it = before.find(p.id);
		double v = 0.0;
		if (it == before.end() || !plugin->paramValue(p.id, &v)) {
			continue;
		}
		++run.compared;
		const double tol = p.stepped ? 0.0 : 1.0e-5 * std::max(1.0, p.max - p.min);
		if (std::fabs(v - it->second) > tol) {
			++run.differ;
			if (run.bad.size() < 250) {
				run.bad += " '" + p.name + "' (id " + std::to_string(p.id) + ") " + fmt("%g", it->second) + " became " + fmt("%g", v) + ";";
			}
		}
	}
	std::vector<uint8_t> again;
	run.resavedSame = plugin->saveState(again) && again == bytes;
	(void)runBlocks(*plugin, 48000.0, 512, 0.05, Signal::Noise, &seed);
	plugin->deactivate();
	plugin.reset();
	env.plugin = nullptr;
	return run;
}

Result checkState(Env& env) {
	const StateRun moved = stateRun(env, true);
	if (!moved.error.empty()) {
		return fail(moved.error);
	}
	if (moved.differ == 0) {
		return pass(std::to_string(moved.bytes) + " bytes, " + std::to_string(moved.compared) + " values the same");
	}
	if (moved.resavedSame) {
		// THE STATE IS STABLE AND THE PLUGIN KEEPS NOTHING FOR THESE VALUES: if a round of the defaults alone is clean, what differs is what its state does not hold (a bypass, an unused slot), not a fault of the load.
		const StateRun defaults = stateRun(env, false);
		if (defaults.error.empty() && defaults.differ == 0 && defaults.resavedSame) {
			return { "NOTE", "not persisted by the plugin: " + std::to_string(moved.differ) + " of " + std::to_string(moved.compared) + " values differ after load, but save, load, save gives the same bytes and the defaults round-trip clean:" + moved.bad };
		}
	}
	return fail(std::to_string(moved.differ) + " parameters differ after load:" + moved.bad + (moved.resavedSame ? "" : " (and a second save differs from the first)"));
}

Result checkRestartRescan(Env& env) {
	std::string error;
	auto plugin = openPlugin(env, &error);
	if (!plugin) {
		return fail(error);
	}
	if (!plugin->activate(48000.0, 512)) {
		return fail("activate refused");
	}
	uint32_t seed = 3;
	std::string notes;
	int rescans = 0;
	int restarts = 0;
	for (int round = 0; round < 4; ++round) {
		(void)runBlocks(*plugin, 48000.0, 512, 0.1, Signal::Noise, &seed);
		env.pump(20);
		bool values = false;
		if (plugin->paramsRescanPending(&values)) {
			++rescans;
			const auto again = plugin->params(); // the declarations read afresh, as the device does
			(void)again;
			plugin->paramsRescanHandled();
		}
		if (env.restartRequests.exchange(0) > 0) {
			++restarts;
			plugin->deactivate();
			if (!plugin->activate(48000.0, 512)) {
				return fail("re-activate after the plugin's own restart request was refused");
			}
		}
	}
	const int callbacks = env.mainThreadRequests.load();
	plugin->deactivate();
	plugin.reset();
	env.plugin = nullptr;
	if (rescans == 0 && restarts == 0) {
		return skip("the plugin never asked for a rescan or a restart (" + std::to_string(env.processRequests.load()) + " process requests, " + std::to_string(env.dirtyMarks.load()) + " dirty marks, " + std::to_string(callbacks) + " callbacks)");
	}
	return pass(std::to_string(rescans) + " rescans and " + std::to_string(restarts) + " restarts honoured");
}

Result checkLatencyTail(Env& env) {
	std::string error;
	auto plugin = openPlugin(env, &error);
	if (!plugin) {
		return fail(error);
	}
	std::string notes;
	for (const double rate : { 44100.0, 96000.0 }) {
		if (!plugin->activate(rate, 512)) {
			return fail("activate refused at " + fmt("%.0f", rate));
		}
		const uint32_t latency = plugin->latencySamples();
		uint32_t tail = 0;
		const bool hasTail = plugin->tailSamples(&tail);
		if (latency > static_cast<uint32_t>(10.0 * rate)) {
			return fail("latency " + std::to_string(latency) + " samples is over ten seconds at " + fmt("%.0f", rate));
		}
		notes += fmt("%.0f", rate) + " Hz: latency " + std::to_string(latency) + (hasTail ? (tail == HostedPlugin::kTailInfinite ? ", tail infinite; " : ", tail " + std::to_string(tail) + "; ") : ", no tail; ");
		plugin->deactivate();
	}
	plugin.reset();
	env.plugin = nullptr;
	return pass(notes);
}

Result checkBankRows(Env& env) {
	std::string error;
	auto plugin = openPlugin(env, &error);
	if (!plugin) {
		return fail(error);
	}
	const auto params = plugin->params();
	size_t usable = 0;
	std::map<std::string, int> names;
	for (const auto& p : params) {
		if (!p.hidden) {
			++usable;
		}
		++names[p.name];
	}
	size_t duplicates = 0;
	for (const auto& [name, n] : names) {
		if (n > 1) {
			duplicates += static_cast<size_t>(n - 1);
		}
	}
	plugin.reset();
	env.plugin = nullptr;
	constexpr size_t kBankRows = 240;
	return pass(std::to_string(params.size()) + " parameters, " + std::to_string(usable) + " not hidden; the bank shows the first " + std::to_string(std::min(usable, kBankRows)) + (usable > kBankRows ? ", " + std::to_string(usable - kBankRows) + " reachable only by search" : "") + (duplicates > 0 ? "; " + std::to_string(duplicates) + " repeated names" : "") + " (the rack's own bank is not driven by this tool)");
}

// ---- THE GUI ---------------------------------------------------------------------------------------------------------------------------------------------------------

#if defined(__linux__) && defined(FEATHERS_SOAK_X11)
/// THE X ERRORS A PLUGIN CAUSES, recorded instead of ending the process (Xlib's default handler exits): each becomes part of the check's verdict.
std::vector<std::string> gXErrors;
int recordXError(Display* display, XErrorEvent* e) {
	char text[128] = "";
	XGetErrorText(display, e->error_code, text, sizeof(text));
	char request[64] = "";
	std::snprintf(request, sizeof(request), "%d", e->request_code);
	gXErrors.push_back(std::string(text) + " in request " + request + " (minor " + std::to_string(e->minor_code) + ")");
	return 0;
}

/// THE ATOMS A DESKTOP'S WINDOW MANAGER HAS ALREADY MADE, made here: a bare X server (the private display has no window manager) lacks them, and a toolkit that asks for one that
/// "should exist" gets 0 and sends it to the server. They are the same names every EWMH window manager publishes.
void internDesktopAtoms(Display* display) {
	static const char* const kNames[] = { "_NET_SUPPORTED", "_NET_WM_NAME", "_NET_WM_PID", "_NET_WM_STATE", "_NET_WM_STATE_ABOVE", "_NET_WM_STATE_FULLSCREEN", "_NET_WM_WINDOW_TYPE",
		                                  "_NET_WM_WINDOW_TYPE_NORMAL", "_NET_WM_WINDOW_TYPE_DIALOG", "_NET_WM_WINDOW_TYPE_UTILITY", "_NET_WM_USER_TIME", "_NET_WM_PING", "_NET_WM_ICON",
		                                  "_NET_FRAME_EXTENTS", "_NET_ACTIVE_WINDOW", "_NET_WORKAREA", "_NET_CURRENT_DESKTOP", "_NET_WM_STATE_SKIP_TASKBAR", "_NET_WM_STATE_MODAL",
		                                  "_NET_WM_ALLOWED_ACTIONS", "_NET_WM_SYNC_REQUEST", "_NET_WM_WINDOW_OPACITY", "_MOTIF_WM_HINTS", "WM_PROTOCOLS", "WM_DELETE_WINDOW", "XdndAware",
		                                  "UTF8_STRING", "CLIPBOARD", "TARGETS", "_XEMBED", "_XEMBED_INFO" };
	for (const char* name : kNames) {
		(void)XInternAtom(display, name, False);
	}
	XSync(display, False);
}

Result checkGui(Env& env, bool embedded) {
	std::string error;
	auto plugin = openPlugin(env, &error);
	if (!plugin) {
		return fail(error);
	}
	const HostedPlugin::GuiKind kind = plugin->guiKind();
	if (kind == HostedPlugin::GuiKind::None) {
		return skip("no gui");
	}
	if (embedded && kind == HostedPlugin::GuiKind::FloatingOnly) {
		return skip("the plugin offers a floating window only");
	}
	if (!embedded && kind == HostedPlugin::GuiKind::Embedded) {
		// An embeddable plugin may still make a floating one: tried, and a refusal is not a failure.
	}
	Display* display = XOpenDisplay(nullptr);
	if (display == nullptr) {
		return skip("no display (run under scripts/venue-xvfb.sh run --)");
	}
	internDesktopAtoms(display);
	gXErrors.clear();
	XSetErrorHandler(recordXError);
	if (!plugin->activate(48000.0, 512)) {
		XCloseDisplay(display);
		return fail("activate refused");
	}
	const Window parent = XCreateSimpleWindow(display, DefaultRootWindow(display), 0, 0, 900, 700, 0, 0, 0);
	XMapWindow(display, parent);
	XSync(display, False);
	std::string notes;
	Result result = pass();
	for (int cycle = 0; cycle < 3 && result.status == "PASS"; ++cycle) {
		uint32_t w = 0, h = 0;
		const bool made = embedded ? plugin->guiOpen(static_cast<uint64_t>(parent), 1.0, &w, &h) : plugin->guiOpenFloating(static_cast<uint64_t>(parent), 1.0);
		if (!made) {
			result = embedded ? fail("guiOpen refused on cycle " + std::to_string(cycle + 1)) : skip("the plugin makes no floating window (guiOpenFloating answered false)");
			break;
		}
		plugin->guiShow();
		env.pump(150);
		if (cycle == 1 && embedded) {
			uint32_t w2 = w, h2 = h;
			(void)plugin->guiRescale(2.0, &w2, &h2);
			if (plugin->guiCanResize()) {
				w2 = w + 40;
				h2 = h + 30;
				(void)plugin->guiSetSize(&w2, &h2);
			}
			env.pump(50);
		}
		plugin->guiHide();
		env.pump(50);
		plugin->guiClose();
		XSync(display, False);
		env.pump(30);
		if (cycle == 0) {
			notes = embedded ? fmt("%.0fx%.0f px", static_cast<double>(w), static_cast<double>(h)) : "floating";
		}
	}
	if (result.status == "PASS") {
		uint32_t seed = 5;
		(void)runBlocks(*plugin, 48000.0, 512, 0.05, Signal::Noise, &seed); // and the plugin still works after its window was made and destroyed
		result.reason = "3 cycles of make, show, hide, destroy; " + notes + "; " + std::to_string(env.guiResizeRequests.load()) + " resize requests";
	}
	XSync(display, False);
	if (!gXErrors.empty() && result.status == "PASS") {
		result = fail(std::to_string(gXErrors.size()) + " X errors caused by the plugin's window, the first: " + gXErrors.front());
	}
	plugin->deactivate();
	plugin.reset();
	env.plugin = nullptr;
	XDestroyWindow(display, parent);
	XSync(display, False);
	XCloseDisplay(display);
	return result;
}
#else
Result checkGui(Env&, bool) { return skip("this build has no X11 connection (Linux with FEATHERS_SOAK_X11 only)"); }
#endif

// ---- TEARDOWN ORDERS -------------------------------------------------------------------------------------------------------------------------------------------

Result teardownInactive(Env& env) {
	std::string error;
	auto plugin = openPlugin(env, &error);
	if (!plugin) {
		return fail(error);
	}
	plugin.reset();
	env.plugin = nullptr;
	return pass("destroyed straight after open");
}

Result teardownActive(Env& env) {
	std::string error;
	auto plugin = openPlugin(env, &error);
	if (!plugin) {
		return fail(error);
	}
	if (!plugin->activate(48000.0, 512)) {
		return fail("activate refused");
	}
	uint32_t seed = 11;
	(void)runBlocks(*plugin, 48000.0, 512, 0.1, Signal::Noise, &seed);
	plugin.reset(); // destroyed active and processing: the host's own teardown must stop it in order
	env.plugin = nullptr;
	return pass("destroyed while active, without a deactivate");
}

Result teardownReactivate(Env& env) {
	std::string error;
	auto plugin = openPlugin(env, &error);
	if (!plugin) {
		return fail(error);
	}
	uint32_t seed = 13;
	for (int round = 0; round < 3; ++round) {
		const double rate = round == 1 ? 96000.0 : 44100.0;
		const int block = round == 2 ? 64 : 256;
		if (!plugin->activate(rate, block)) {
			return fail("activate refused on round " + std::to_string(round + 1));
		}
		(void)runBlocks(*plugin, rate, block, 0.05, Signal::Noise, &seed);
		plugin->deactivate();
		plugin->deactivate(); // harmless when not active
	}
	plugin.reset();
	env.plugin = nullptr;
	return pass("activate, process, deactivate three times at different rates");
}

#if defined(__linux__) && defined(FEATHERS_SOAK_X11)
Result teardownGuiOpen(Env& env) {
	std::string error;
	auto plugin = openPlugin(env, &error);
	if (!plugin) {
		return fail(error);
	}
	if (plugin->guiKind() != HostedPlugin::GuiKind::Embedded) {
		return skip("no embeddable gui");
	}
	Display* display = XOpenDisplay(nullptr);
	if (display == nullptr) {
		return skip("no display");
	}
	internDesktopAtoms(display);
	gXErrors.clear();
	XSetErrorHandler(recordXError);
	if (!plugin->activate(48000.0, 512)) {
		XCloseDisplay(display);
		return fail("activate refused");
	}
	const Window parent = XCreateSimpleWindow(display, DefaultRootWindow(display), 0, 0, 900, 700, 0, 0, 0);
	XMapWindow(display, parent);
	XSync(display, False);
	uint32_t w = 0, h = 0;
	Result r = pass("destroyed with its editor still open");
	if (!plugin->guiOpen(static_cast<uint64_t>(parent), 1.0, &w, &h)) {
		r = skip("guiOpen refused");
	}
	else {
		plugin->guiShow();
		env.pump(80);
	}
	plugin.reset(); // the host's destructor closes the editor before the plugin is deactivated and destroyed
	env.plugin = nullptr;
	XDestroyWindow(display, parent);
	XSync(display, False);
	XCloseDisplay(display);
	if (!gXErrors.empty() && r.status == "PASS") {
		r = fail(std::to_string(gXErrors.size()) + " X errors, the first: " + gXErrors.front());
	}
	return r;
}
#else
Result teardownGuiOpen(Env&) { return skip("this build has no X11 connection"); }
#endif

std::vector<Check> allChecks() {
	std::vector<Check> checks;
	checks.push_back({ "params", checkParams });
	checks.push_back({ "flush-inactive", checkFlushInactive });
	for (const double rate : { 44100.0, 96000.0 }) {
		for (const int block : { 32, 512, 4096 }) {
			checks.push_back({ "process-" + std::to_string(static_cast<int>(rate)) + "-" + std::to_string(block), [rate, block](Env& e) { return checkProcess(e, rate, block); } });
		}
	}
	checks.push_back({ "param-sweep", checkParamSweep });
	checks.push_back({ "controller-passage", checkControllerPassage });
	checks.push_back({ "note-burst", checkNoteBurst });
	checks.push_back({ "state-roundtrip", checkState });
	checks.push_back({ "restart-and-rescan", checkRestartRescan });
	checks.push_back({ "latency-tail", checkLatencyTail });
	checks.push_back({ "gui-embedded", [](Env& e) { return checkGui(e, true); } });
	checks.push_back({ "gui-floating", [](Env& e) { return checkGui(e, false); } });
	checks.push_back({ "bank-rows", checkBankRows });
	checks.push_back({ "teardown-inactive", teardownInactive });
	checks.push_back({ "teardown-active", teardownActive });
	checks.push_back({ "teardown-reactivate", teardownReactivate });
	checks.push_back({ "teardown-gui-open", teardownGuiOpen });
	return checks;
}

// ---- THE CHILD MODES ---------------------------------------------------------------------------------------------------------------------------------------------

/// A FILE'S PLUGINS AND THEIR DESCRIPTORS: one line per plugin, and the descriptor check's result for each.
int childList(const std::string& path) {
	std::vector<PluginInfo> infos;
	std::string error;
	auto scanner = makeInProcessScanner();
	say("BEGIN", "scan");
	if (!scanner->scan(path, &infos, &error)) {
		say("RESULT", "scan", "FAIL", error);
		return 0;
	}
	say("RESULT", "scan", infos.empty() ? "FAIL" : "PASS", std::to_string(infos.size()) + " plugin(s)");
	std::map<std::string, int> ids;
	for (const PluginInfo& info : infos) {
		++ids[info.id];
	}
	for (const PluginInfo& info : infos) {
		say("PLUGIN", info.id, info.name);
		std::string bad;
		if (info.id.empty()) {
			bad += " empty id;";
		}
		for (const char c : info.id) {
			if (static_cast<unsigned char>(c) < 0x21 || static_cast<unsigned char>(c) > 0x7e) {
				bad += " id has a character outside printable ASCII;";
				break;
			}
		}
		if (info.name.empty()) {
			bad += " empty name;";
		}
		if (info.version.empty()) {
			bad += " empty version;";
		}
		if (info.features.empty()) {
			bad += " no features;";
		}
		if (ids[info.id] > 1) {
			bad += " id repeated in the file;";
		}
		std::string feats;
		for (const std::string& f : info.features) {
			feats += (feats.empty() ? "" : ",") + f;
		}
		say("RESULT", "descriptor:" + info.id, bad.empty() ? "PASS" : "FAIL", bad.empty() ? info.name + " " + info.version + " [" + feats + "]" + (info.supported ? "" : " (" + info.note + ")") : bad);
	}
	return 0;
}

int childRun(const std::string& path, const std::string& id, const std::string& only) {
	Env env;
	env.path = path;
	env.id = id;
#if defined(__linux__) && defined(FEATHERS_SOAK_X11)
	XInitThreads(); // a plugin's editor thread and ours share the connection
#endif
	std::string error;
	say("BEGIN", "open");
	{
		auto plugin = openPlugin(env, &error);
		if (!plugin) {
			say("RESULT", "open", "FAIL", error);
			return 0;
		}
		const std::string name = plugin->displayName();
		env.plugin = nullptr;
		plugin.reset(); // destroyed BEFORE the verdict, so a plugin that dies in its destroy is a CRASH of `open`
		say("RESULT", "open", "PASS", name + ", created and destroyed");
	}
	for (const Check& check : allChecks()) {
		if (!only.empty() && check.name.find(only) == std::string::npos) {
			continue;
		}
		say("BEGIN", check.name);
		const auto t0 = Clock::now();
		Result r;
		try {
			r = check.run(env);
		}
		catch (const std::exception& e) {
			r = fail(std::string("exception: ") + e.what());
		}
		catch (...) {
			r = fail("exception of an unknown type");
		}
		const double ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
		say("RESULT", check.name, r.status, r.reason + (r.reason.empty() ? "" : " ") + fmt("(%.0f ms)", ms));
	}
	return 0;
}

// ---- THE PARENT ------------------------------------------------------------------------------------------------------------------------------------------------------

struct ChildOutcome {
	bool spawned = false;
	bool timedOut = false;
	int signal = 0;
	int exitCode = 0;
	std::vector<std::string> lines;  // the "@@" lines, tab-split later
	std::string tail;                // the last of everything else
};

ChildOutcome runChild(const std::vector<std::string>& args, int timeoutSeconds) {
	ChildOutcome out;
	int pipefd[2];
	if (::pipe(pipefd) != 0) {
		return out;
	}
	posix_spawn_file_actions_t actions;
	posix_spawn_file_actions_init(&actions);
	posix_spawn_file_actions_adddup2(&actions, pipefd[1], 1);
	posix_spawn_file_actions_adddup2(&actions, pipefd[1], 2);
	posix_spawn_file_actions_addclose(&actions, pipefd[0]);
	std::vector<char*> argv;
	std::vector<std::string> own = args;
	for (std::string& a : own) {
		argv.push_back(a.data());
	}
	argv.push_back(nullptr);
	pid_t pid = 0;
	const int rc = posix_spawn(&pid, own[0].c_str(), &actions, nullptr, argv.data(), environ);
	posix_spawn_file_actions_destroy(&actions);
	::close(pipefd[1]);
	if (rc != 0) {
		::close(pipefd[0]);
		return out;
	}
	out.spawned = true;
	const auto deadline = Clock::now() + std::chrono::seconds(timeoutSeconds);
	std::string pending;
	char buf[4096];
	bool open = true;
	while (open) {
		const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
		if (left <= 0) {
			out.timedOut = true;
			break;
		}
		pollfd p { pipefd[0], POLLIN, 0 };
		const int ready = ::poll(&p, 1, static_cast<int>(std::min<long long>(left, 500)));
		if (ready > 0) {
			const ssize_t n = ::read(pipefd[0], buf, sizeof(buf));
			if (n <= 0) {
				open = false;
			}
			else {
				pending.append(buf, static_cast<size_t>(n));
				size_t nl;
				while ((nl = pending.find('\n')) != std::string::npos) {
					const std::string line = pending.substr(0, nl);
					pending.erase(0, nl + 1);
					if (line.rfind("@@", 0) == 0) {
						out.lines.push_back(line.substr(2));
					}
					else if (!line.empty()) {
						out.tail += line + "\n";
						if (out.tail.size() > 6000) {
							out.tail.erase(0, out.tail.size() - 4000);
						}
					}
				}
			}
		}
	}
	if (out.timedOut) {
		::kill(pid, SIGKILL); // by pid, never by name
	}
	int status = 0;
	::waitpid(pid, &status, 0);
	::close(pipefd[0]);
	if (!pending.empty()) {
		out.tail += pending;
	}
	if (WIFSIGNALED(status)) {
		out.signal = WTERMSIG(status);
	}
	else if (WIFEXITED(status)) {
		out.exitCode = WEXITSTATUS(status);
	}
	return out;
}

std::vector<std::string> splitTabs(const std::string& s) {
	std::vector<std::string> out;
	size_t at = 0;
	for (;;) {
		const size_t t = s.find('\t', at);
		out.push_back(s.substr(at, t == std::string::npos ? std::string::npos : t - at));
		if (t == std::string::npos) {
			return out;
		}
		at = t + 1;
	}
}

/// WHAT A DEAD CHILD LEAVES: the AddressSanitizer summary if it spoke, else the last line it printed.
std::string deathNote(const ChildOutcome& o) {
	std::string note;
	const size_t asan = o.tail.find("ERROR: AddressSanitizer");
	if (asan != std::string::npos) {
		note = o.tail.substr(asan, o.tail.find('\n', asan) - asan);
	}
	else if (const size_t ub = o.tail.find("runtime error"); ub != std::string::npos) {
		note = o.tail.substr(ub, o.tail.find('\n', ub) - ub);
	}
	else if (!o.tail.empty()) {
		std::string t = o.tail;
		while (!t.empty() && t.back() == '\n') {
			t.pop_back();
		}
		note = "last output: " + t.substr(t.rfind('\n') == std::string::npos ? 0 : t.rfind('\n') + 1);
	}
	return note;
}

struct Row {
	std::string plugin;
	std::string check;
	std::string status;
	std::string reason;
};

/// THE CHECKS A CHILD REPORTED, with the one it died in marked CRASH or HANG and the ones after it SKIP (`expected`: the names it would have run).
void absorb(const ChildOutcome& o, const std::string& who, const std::vector<std::string>& expected, std::vector<Row>& rows) {
	std::string current;
	std::vector<std::string> done;
	for (const std::string& line : o.lines) {
		const std::vector<std::string> f = splitTabs(line);
		if (f[0] == "BEGIN" && f.size() > 1) {
			current = f[1];
		}
		else if (f[0] == "RESULT" && f.size() >= 4) {
			rows.push_back({ who, f[1], f[2], f[3] });
			done.push_back(f[1]);
			current.clear();
		}
	}
	const bool dead = o.timedOut || o.signal != 0 || !o.spawned;
	if (dead || (!current.empty())) {
		std::string why;
		if (!o.spawned) {
			why = "the child could not be started";
		}
		else if (o.timedOut) {
			why = "no result before the timeout";
		}
		else if (o.signal != 0) {
			why = std::string("killed by signal ") + std::to_string(o.signal) + " (" + (strsignal(o.signal) != nullptr ? strsignal(o.signal) : "?") + ")";
		}
		else {
			why = "the child ended inside the check with exit code " + std::to_string(o.exitCode);
		}
		const std::string note = deathNote(o);
		if (!note.empty()) {
			why += "; " + note;
		}
		const std::string where = current.empty() ? (expected.empty() ? std::string("run") : std::string("between checks")) : current;
		if (!current.empty()) {
			rows.push_back({ who, current, o.timedOut ? "HANG" : "CRASH", why });
		}
		else {
			rows.push_back({ who, "run", o.timedOut ? "HANG" : "CRASH", why });
		}
		for (const std::string& name : expected) {
			if (name != current && std::find(done.begin(), done.end(), name) == done.end()) {
				rows.push_back({ who, name, "SKIP", "not run: the child died in " + where });
			}
		}
	}
	else if (o.exitCode != 0) {
		rows.push_back({ who, "run", "FAIL", "the child exited with code " + std::to_string(o.exitCode) + " " + deathNote(o) });
	}
}

int parentMain(int argc, char** argv) {
	int timeout = 240;
	int scanTimeout = 30;
	bool strict = false;
	std::string only;
	std::string pluginFilter;
	std::vector<std::string> targets;
	for (int i = 1; i < argc; ++i) {
		const std::string a = argv[i];
		if (a == "--timeout" && i + 1 < argc) {
			timeout = std::atoi(argv[++i]);
		}
		else if (a == "--scan-timeout" && i + 1 < argc) {
			scanTimeout = std::atoi(argv[++i]);
		}
		else if (a == "--only" && i + 1 < argc) {
			only = argv[++i];
		}
		else if (a == "--plugin" && i + 1 < argc) {
			pluginFilter = argv[++i];
		}
		else if (a == "--no-ftz") {
			::setenv("SOAK_NO_FTZ", "1", 1); // the children inherit it
		}
		else if (a == "--strict") {
			strict = true;
		}
		else if (a == "-h" || a == "--help") {
			std::printf("usage: soak-host [--timeout S] [--scan-timeout S] [--only TEXT] [--strict] <file.clap | folder>...\n");
			return 0;
		}
		else {
			targets.push_back(a);
		}
	}
	if (targets.empty()) {
		std::fprintf(stderr, "soak-host: give a .clap file or a folder (see --help)\n");
		return 2;
	}
	std::vector<std::string> files;
	for (const std::string& t : targets) {
		std::error_code ec;
		if (fs::is_directory(t, ec) && fs::path(t).extension() != ".clap") {
			for (fs::recursive_directory_iterator it(t, ec), end; it != end; it.increment(ec)) {
				if (it->path().extension() == ".clap") {
					files.push_back(it->path().string());
					it.disable_recursion_pending();
				}
			}
		}
		else {
			files.push_back(t);
		}
	}
	std::sort(files.begin(), files.end());
	const std::string self = fs::exists("/proc/self/exe") ? fs::read_symlink("/proc/self/exe").string() : std::string(argv[0]);
	std::vector<Row> rows;
	const std::vector<std::string> names = [&] {
		std::vector<std::string> n;
		for (const Check& c : allChecks()) {
			if (only.empty() || c.name.find(only) != std::string::npos) {
				n.push_back(c.name);
			}
		}
		return n;
	}();
	for (const std::string& file : files) {
		const std::string who = fs::path(file).filename().string();
		const ChildOutcome listing = runChild({ self, "--child-list", file }, scanTimeout);
		std::vector<std::string> ids;
		std::vector<Row> fileRows;
		absorb(listing, who, { "scan" }, fileRows);
		for (const std::string& line : listing.lines) {
			const std::vector<std::string> f = splitTabs(line);
			if (f[0] == "PLUGIN" && f.size() > 1 && (pluginFilter.empty() || f[1].find(pluginFilter) != std::string::npos)) {
				ids.push_back(f[1]);
			}
		}
		for (Row& r : fileRows) {
			const size_t colon = r.check.find(':');
			if (colon != std::string::npos) {
				r.plugin = who + ":" + r.check.substr(colon + 1);
				r.check = r.check.substr(0, colon);
			}
			rows.push_back(r);
		}
		for (const std::string& id : ids) {
			const ChildOutcome run = runChild({ self, "--child-run", file, id, only }, timeout);
			std::vector<std::string> expected = { "open" };
			expected.insert(expected.end(), names.begin(), names.end());
			absorb(run, who + ":" + id, expected, rows);
		}
	}
	std::map<std::string, int> counts;
	for (size_t i = 0; i < rows.size(); ++i) {
		const Row& r = rows[i];
		++counts[r.status];
		// THE CHECKS A DEAD CHILD NEVER REACHED are one line, not twenty.
		if (r.status == "SKIP" && r.reason.rfind("not run: the child died", 0) == 0) {
			size_t n = 1;
			while (i + 1 < rows.size() && rows[i + 1].plugin == r.plugin && rows[i + 1].status == "SKIP" && rows[i + 1].reason == r.reason) {
				++i;
				++n;
				++counts["SKIP"];
			}
			std::printf("%-8s %-44s %-22s %s\n", r.status.c_str(), r.plugin.c_str(), ("(" + std::to_string(n) + " checks)").c_str(), r.reason.c_str());
			continue;
		}
		std::printf("%-8s %-44s %-22s %s\n", r.status.c_str(), r.plugin.c_str(), r.check.c_str(), r.reason.c_str());
	}
	std::printf("\nSUMMARY: %zu files; PASS %d, NOTE %d, FAIL %d, CRASH %d, HANG %d, SKIP %d\n", files.size(), counts["PASS"], counts["NOTE"], counts["FAIL"], counts["CRASH"], counts["HANG"], counts["SKIP"]);
	const int bad = counts["CRASH"] + counts["HANG"] + (strict ? counts["FAIL"] : 0);
	return bad > 0 ? 1 : 0;
}

} // namespace

int main(int argc, char** argv) {
	if (argc >= 3 && std::strcmp(argv[1], "--child-list") == 0) {
		return childList(argv[2]);
	}
	if (argc >= 4 && std::strcmp(argv[1], "--child-run") == 0) {
		return childRun(argv[2], argv[3], argc >= 5 ? argv[4] : "");
	}
	return parentMain(argc, argv);
}

#endif // !_WIN32
