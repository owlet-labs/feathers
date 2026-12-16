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
#include "hosting/process_run.h"

#if defined(__linux__)

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstring>

#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace feathers::hosting {

namespace {

void closeFd(int fd) {
	if (fd >= 0) {
		::close(fd);
	}
}

/// A DESCRIPTOR MOVED OUT OF THE LOW NUMBERS, close-on-exec, so the child's own 0..4 can be assigned without one landing on another.
int movedHigh(int fd) {
	int high = ::fcntl(fd, F_DUPFD_CLOEXEC, 10);
	if (high < 0) {
		return fd; // no room above 10 (a tiny descriptor limit): it stays where it is
	}
	::close(fd);
	return high;
}

} // namespace

std::vector<std::string> helperEnvironment(const char* const* host) {
	std::vector<std::string> out;
	for (const char* const* e = host; e != nullptr && *e != nullptr; ++e) {
		const std::string s(*e);
		const size_t eq = s.find('=');
		if (eq == std::string::npos) {
			continue;
		}
		const std::string k = s.substr(0, eq);
		if (k == "HOME" || k == "USER" || k == "LOGNAME" || k == "LANG" || k == "TMPDIR" || k == "PATH" || k == "LD_LIBRARY_PATH" || k.rfind("LC_", 0) == 0 || k.rfind("XDG_", 0) == 0) {
			out.push_back(s);
		}
	}
	return out;
}

ProcessResult runProcess(const ProcessSpec& spec) {
	ProcessResult r;
	const bool fromMemory = spec.image != nullptr && spec.imageSize > 0;
	int pipeFds[2] = { -1, -1 };
	if (::pipe2(pipeFds, O_CLOEXEC) != 0) {
		r.error = std::string("pipe: ") + std::strerror(errno);
		return r;
	}
	pipeFds[0] = movedHigh(pipeFds[0]);
	int writeEnd = movedHigh(pipeFds[1]);
	int image = -1;
	if (fromMemory) {
		image = static_cast<int>(::memfd_create("feathers-plugin-scan", MFD_CLOEXEC));
		size_t done = 0;
		while (image >= 0 && done < spec.imageSize) {
			const ssize_t n = ::write(image, spec.image + done, spec.imageSize - done);
			if (n < 0 && errno == EINTR) {
				continue;
			}
			if (n <= 0) {
				closeFd(image);
				image = -1;
				break;
			}
			done += static_cast<size_t>(n);
		}
		if (image < 0) {
			closeFd(pipeFds[0]);
			closeFd(writeEnd);
			r.error = "cannot make the helper's image in memory";
			return r;
		}
		::fchmod(image, 0700);
		image = movedHigh(image);
	}

	posix_spawn_file_actions_t actions;
	posix_spawnattr_t attr;
	posix_spawn_file_actions_init(&actions);
	posix_spawnattr_init(&attr);
	posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
	posix_spawn_file_actions_addopen(&actions, 1, "/dev/null", O_WRONLY, 0);
	posix_spawn_file_actions_addopen(&actions, 2, "/dev/null", O_WRONLY, 0);
	posix_spawn_file_actions_adddup2(&actions, writeEnd, 3);
	if (fromMemory) {
		posix_spawn_file_actions_adddup2(&actions, image, 4);
	}
	posix_spawn_file_actions_addclosefrom_np(&actions, 5); // the host's other descriptors do not reach a plugin's code
	sigset_t none;
	sigemptyset(&none);
	sigset_t all;
	sigfillset(&all);
	posix_spawnattr_setsigmask(&attr, &none);
	posix_spawnattr_setsigdefault(&attr, &all);
	posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
	posix_spawnattr_setpgroup(&attr, 0);

	const std::string program = fromMemory ? std::string("/proc/self/fd/4") : spec.program;
	std::vector<std::string> argStrings;
	argStrings.push_back("feathers-plugin-scan");
	for (const std::string& a : spec.args) {
		argStrings.push_back(a);
	}
	std::vector<char*> argv;
	for (std::string& a : argStrings) {
		argv.push_back(a.data());
	}
	argv.push_back(nullptr);
	std::vector<std::string> envStrings = helperEnvironment(environ);
	std::vector<char*> envp;
	for (std::string& e : envStrings) {
		envp.push_back(e.data());
	}
	envp.push_back(nullptr);

	pid_t pid = 0;
	const int rc = ::posix_spawn(&pid, program.c_str(), &actions, &attr, argv.data(), envp.data());
	posix_spawn_file_actions_destroy(&actions);
	posix_spawnattr_destroy(&attr);
	closeFd(writeEnd);
	closeFd(image);
	if (rc != 0) {
		closeFd(pipeFds[0]);
		r.error = std::string("cannot start the plugin scanner: ") + std::strerror(rc);
		return r;
	}
	r.started = true;
	r.childPid = static_cast<int>(pid);

	const auto deadline = std::chrono::steady_clock::now() + spec.timeout;
	bool killed = false;
	// THE KILL IS TO THE PID WE STARTED AND ITS OWN GROUP (pgid == pid, set at spawn), and only while the child is not yet reaped, so neither can be another process's.
	const auto killGroup = [&] {
		if (!killed) {
			::kill(-pid, SIGKILL);
			::kill(pid, SIGKILL);
			killed = true;
		}
	};
	char buffer[4096];
	for (;;) {
		const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
		if (left.count() <= 0) {
			r.timedOut = true;
			killGroup();
			break;
		}
		pollfd p { pipeFds[0], POLLIN, 0 };
		const int ready = ::poll(&p, 1, static_cast<int>(std::min<long long>(left.count(), 1000)));
		if (ready < 0) {
			if (errno == EINTR) {
				continue;
			}
			killGroup();
			break;
		}
		if (ready == 0) {
			continue;
		}
		const ssize_t n = ::read(pipeFds[0], buffer, sizeof buffer);
		if (n > 0) {
			r.out.append(buffer, static_cast<size_t>(n));
			if (spec.maxOutput > 0 && r.out.size() > spec.maxOutput) {
				r.out.resize(spec.maxOutput);
				r.tooMuchOutput = true;
				killGroup();
				break;
			}
		}
		else if (n == 0) {
			break; // the answer pipe closed: the child ended, or closed it
		}
		else if (errno != EINTR) {
			break;
		}
	}
	closeFd(pipeFds[0]);
	// A CHILD THAT CLOSED ITS ANSWER BUT KEEPS RUNNING IS STILL BOUND BY THE SAME DEADLINE.
	int status = 0;
	for (;;) {
		const pid_t w = ::waitpid(pid, &status, WNOHANG);
		if (w == pid) {
			break;
		}
		if (w < 0 && errno != EINTR) {
			// THE HOST TOOK THE STATUS (SIGCHLD ignored, or a reaper): no status to read, and the child may or may not be gone.
			r.statusUnknown = true;
			status = 0;
			if (::kill(pid, 0) != 0) {
				break;
			}
		}
		if (std::chrono::steady_clock::now() >= deadline) {
			r.timedOut = true;
			killGroup();
			if (r.statusUnknown) {
				break;
			}
		}
		::usleep(2000);
	}
	if (r.statusUnknown) {
		return r;
	}
	if (WIFSIGNALED(status) && !killed) {
		r.signalled = true;
		r.signal = WTERMSIG(status);
	}
	else if (WIFEXITED(status)) {
		r.exitCode = WEXITSTATUS(status);
	}
	return r;
}

} // namespace feathers::hosting

#endif
