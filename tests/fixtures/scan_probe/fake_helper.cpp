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
// **A STAND-IN FOR THE SCAN HELPER** that says what a broken or hostile helper would, so the host's side of the protocol is tested apart from any plugin. Run as `fake -- <mode>`; the answer goes on fd 3 as the real helper's does.
//   flood      answers 600 KB.            garbage    answers text that is no protocol.    badlen   a plugin line whose length field runs past the text.    silent  exits 0 and answers nothing.
//   disagree   answers a listing and exits 3.    notplugin   answers ERR and exits 0.     exit9   exits 9 without answering.    fds   answers the descriptors it holds.    env  answers its environment.
//   closeandhang  closes its answer and then hangs.    forge  a valid answer for a different plugin id than the file.   pid  answers its own pid and pgid.

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <string>
#include <unistd.h>

extern char** environ;

namespace {
void say(const std::string& s) {
	size_t done = 0;
	while (done < s.size()) {
		const ssize_t n = ::write(3, s.data() + done, s.size() - done);
		if (n <= 0) {
			return;
		}
		done += static_cast<size_t>(n);
	}
}
const char* kGood = "FEATHERS-SCAN 1\nP 5:a.b.c 4:Fake 4:Acme 3:1.0 12:audio-effect\nEND 1\n";
} // namespace

int main(int argc, char** argv) {
	if (argc < 3) {
		return 2;
	}
	const std::string mode = argv[2];
	if (mode == "flood") {
		say("FEATHERS-SCAN 1\n");
		const std::string chunk(4096, 'P');
		for (int i = 0; i < 150; ++i) {
			say(chunk);
		}
		return 0;
	}
	if (mode == "garbage") {
		say("this is not an answer\n");
		return 0;
	}
	if (mode == "badlen") {
		say("FEATHERS-SCAN 1\nP 99999:a 1:b 1:c 1:d 1:e\nEND 1\n");
		return 0;
	}
	if (mode == "silent") {
		return 0;
	}
	if (mode == "disagree") {
		say(kGood);
		return 3;
	}
	if (mode == "notplugin") {
		say("FEATHERS-SCAN 1\nERR 6:not me\n");
		return 3;
	}
	if (mode == "exit9") {
		return 9;
	}
	if (mode == "fds") {
		std::string out;
		if (DIR* d = ::opendir("/proc/self/fd")) {
			while (const dirent* e = ::readdir(d)) {
				if (e->d_name[0] != '.') {
					out += std::string(e->d_name) + "\n";
				}
			}
			::closedir(d);
		}
		say(out);
		return 0;
	}
	if (mode == "env") {
		std::string out;
		for (char** e = environ; *e != nullptr; ++e) {
			out += std::string(*e) + "\n";
		}
		say(out);
		return 0;
	}
	if (mode == "closeandhang") {
		::close(3);
		for (;;) {
			::sleep(60);
		}
	}
	if (mode == "forge") {
		say(kGood);
		return 0;
	}
	if (mode == "pid") {
		say(std::to_string(::getpid()) + " " + std::to_string(::getpgrp()) + "\n");
		return 0;
	}
	return 2;
}
