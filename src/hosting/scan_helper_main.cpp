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
// **THE SCAN HELPER** — `feathers-plugin-scan -- <plugin file>`: opens that one file, reads its factory's descriptors, answers (`scan_protocol.h`) and exits. No GUI, no audio, no shell, no state: it is the
// process a faulty plugin may take down instead of the host. It runs plugin code (`clap_entry.init` is the plugin's own).
//
// THE ANSWER GOES ON A DESCRIPTOR THE PLUGIN WAS NEVER GIVEN: the host starts the helper with the answer pipe on fd 3. The helper moves it to a high close-on-exec number, points 0, 1, 2 and 3 at /dev/null and only
// then opens the plugin, so a plugin that prints to stdout cannot forge or corrupt the answer. Exit 0: listed. Exit 3: not a CLAP file. Anything else, and any signal, is for the host to judge.

#include "hosting/scan_core.h"
#include "hosting/scan_protocol.h"

#include <cstdio>
#include <cstring>
#include <string>

#include <fcntl.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <unistd.h>

namespace {

/// THE ANSWER'S DESCRIPTOR, and the lines the plugin's own output goes to.
int takeAnswerChannel() {
	int high = ::fcntl(3, F_DUPFD_CLOEXEC, 100);
	if (high < 0) {
		high = ::fcntl(3, F_DUPFD_CLOEXEC, 10);
	}
	const int null = ::open("/dev/null", O_RDWR);
	if (null >= 0) {
		for (int fd = 0; fd <= 4; ++fd) {
			if (fd != null) {
				(void)::dup2(null, fd); // 4 held the helper's own image, when it was run from memory: gone, and nothing can run it again
			}
		}
		if (null > 4) {
			::close(null);
		}
	}
	return high;
}

void say(int fd, const std::string& text) {
	size_t done = 0;
	while (done < text.size()) {
		const ssize_t n = ::write(fd, text.data() + done, text.size() - done);
		if (n <= 0) {
			return;
		}
		done += static_cast<size_t>(n);
	}
}

} // namespace

int main(int argc, char** argv) {
	// NO CORE DUMPS: a plugin that crashes here is the host's news, not a file on the user's disk. And if the host is gone, so is this.
	const rlimit none { 0, 0 };
	(void)setrlimit(RLIMIT_CORE, &none);
	(void)prctl(PR_SET_PDEATHSIG, SIGKILL);
	if (argc != 3 || std::strcmp(argv[1], "--") != 0) {
		std::fputs("usage: feathers-plugin-scan -- <plugin file>\n", stderr);
		return 2;
	}
	const std::string file = argv[2];
	if (::fcntl(3, F_GETFD) < 0) {
		return 2; // not started by a host: no answer channel
	}
	const int answer = takeAnswerChannel();
	if (answer < 0) {
		return 2;
	}
	std::vector<feathers::hosting::PluginInfo> plugins;
	std::string error;
	bool notAPlugin = false;
	if (!feathers::hosting::readDescriptors(file, &plugins, &error, &notAPlugin)) {
		if (notAPlugin) {
			say(answer, feathers::hosting::scanproto::encodeNotAPlugin(error));
			return feathers::hosting::scanproto::kExitNotAPlugin;
		}
		return 4; // the plugin refused to initialise: a bad file, said by the status alone
	}
	say(answer, feathers::hosting::scanproto::encodeOk(plugins));
	return feathers::hosting::scanproto::kExitOk;
}
