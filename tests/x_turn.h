/*
 * Copyright © 2026 Owlet Records
 *
 * This file is part of Feathers.
 *
 * Feathers is free software: you can redistribute it and/or modify it under the terms of the GNU
 * General Public License as published by the Free Software Foundation, either version 3 of the
 * License, or (at your option) any later version.
 *
 * Feathers is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without
 * even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with Feathers. If not,
 * see <https://www.gnu.org/licenses/>.
 */#pragma once

// AN X SERVER HAS ONE KEYBOARD FOCUS AND ONE POINTER, whoever asks. A case that moves either holds a turn for as long as it relies on where they are, so
// cases run side by side on one display (a process each) wait for one another. One turn a thread at a time: a second one would wait for the first for ever.

#if defined(__linux__)

#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <string>

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

namespace feathers::test {

class XTurn {
public:
	XTurn() {
		std::string path = "/tmp/feathers-x-turn";
		for (const char* c = std::getenv("DISPLAY"); c != nullptr && *c != '\0'; ++c) {
			path += std::isalnum(static_cast<unsigned char>(*c)) != 0 ? *c : '_';
		}
		file_ = ::open(path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0666);
		while (file_ >= 0 && ::flock(file_, LOCK_EX) != 0 && errno == EINTR) {
		}
	}
	~XTurn() {
		if (file_ >= 0) {
			::close(file_); // the turn goes with it, as it does when a case dies
		}
	}
	XTurn(const XTurn&) = delete;
	XTurn& operator=(const XTurn&) = delete;

private:
	int file_ = -1;
};

} // namespace feathers::test

#endif
