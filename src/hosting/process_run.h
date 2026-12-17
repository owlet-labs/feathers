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

#include <chrono>
#include <string>
#include <vector>

// **RUN ONE PROGRAM, READ ITS ANSWER, AND NEVER WAIT LONGER THAN A TIMEOUT** (Linux). The argument vector goes to the OS as an array (posix_spawn): no shell, nothing interpreted, a path with spaces, quotes or a leading
// dash is just a path. The child gets a MINIMAL environment and exactly these descriptors: 0, 1, 2 on /dev/null; 3 the answer pipe; 4 (only when the program is run from memory) its own image. Every other descriptor of
// the host is closed in the child, its signal mask is empty and its handlers default. It runs in a process group of its own, so a timeout kills it and anything it started: the kill is to THAT pid and group, before
// the child is reaped (so the pid cannot have been reused), never by name.
//
// A HOST MAY REAP OR IGNORE CHILDREN (SIGCHLD ignored, or a waitpid(-1) loop): the exit status is then not ours to read. `statusUnknown` says so, and the caller judges the answer by its text alone.

namespace feathers::hosting {

struct ProcessResult {
	bool started = false;        ///< the program could be started at all
	bool timedOut = false;       ///< it was killed for taking longer than the timeout
	bool tooMuchOutput = false;  ///< it was killed for answering with more than allowed
	bool signalled = false;      ///< it ended by a signal (a crash)
	bool statusUnknown = false;  ///< the host's SIGCHLD handling took the status: only the answer's text can be judged
	int exitCode = 0;            ///< its exit status when it exited by itself
	int signal = 0;              ///< the signal, when `signalled`
	std::string out;             ///< what it answered, at most `maxOutput` bytes
	std::string error;           ///< why it could not be started
	int childPid = 0;            ///< for a test: the pid that was started
};

/// WHAT TO RUN: a file by path, or an executable image held in memory (run from an anonymous memory file, `/proc/self/fd/4` in the child; `image` is non-empty).
struct ProcessSpec {
	std::string program;                ///< the path, when `image` is empty
	const unsigned char* image = nullptr;
	size_t imageSize = 0;
	std::vector<std::string> args;
	std::chrono::milliseconds timeout { 15000 };
	size_t maxOutput = 0;
};

[[nodiscard]] ProcessResult runProcess(const ProcessSpec& spec);

/// THE ENVIRONMENT A HELPER IS GIVEN, from the host's: HOME, USER, LOGNAME, LANG, LC_*, TMPDIR, XDG_*, PATH, LD_LIBRARY_PATH (a plugin that finds its own libraries through it did so when it was read in the host).
[[nodiscard]] std::vector<std::string> helperEnvironment(const char* const* hostEnvironment);

} // namespace feathers::hosting
