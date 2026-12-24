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

// A test binary that dies of SIGPIPE leaves no doctest summary and no hint of which write met a closed
// descriptor (an X connection, a plugin's pipe). Including this header in a windowed or hosting test
// binary makes that death name its writer: the handler prints the stack to stderr, restores the default
// action and raises the signal again, so the process still ends as it would have. SIGPIPE is NOT ignored.
#if defined(__linux__) && __has_include(<execinfo.h>)
#include <execinfo.h>
#include <signal.h>
#include <unistd.h>

namespace feathers_test_sigpipe {

inline void onSigpipe(int sig) {
	static const char head[] = "\nSIGPIPE: a write met a closed descriptor. Stack of the writer:\n";
	const ssize_t wrote = ::write(STDERR_FILENO, head, sizeof head - 1);
	(void)wrote;
	void* frames[64];
	const int n = ::backtrace(frames, 64);
	::backtrace_symbols_fd(frames, n, STDERR_FILENO);
	::signal(sig, SIG_DFL);
	::raise(sig);
}

struct Install {
	Install() {
		// backtrace() loads libgcc on its first call, which is not safe inside a handler: do it here.
		void* warm[4];
		(void)::backtrace(warm, 4);
		struct sigaction sa {};
		sa.sa_handler = onSigpipe;
		sigemptyset(&sa.sa_mask);
		sa.sa_flags = SA_RESETHAND;
		::sigaction(SIGPIPE, &sa, nullptr);
	}
};

inline const Install gInstall;

} // namespace feathers_test_sigpipe
#endif
