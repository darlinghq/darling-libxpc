/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Lubos Dolezel
 *
 * Run as an ordinary process without the launchd service-stats entitlement.
 */

#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

int main(void)
{
	int (*copy)(const char *, uint32_t, void *, uint32_t) = dlsym(RTLD_DEFAULT, "_launch_service_stats_copy_impl");
	int (*enable)(const char *, uint32_t) = dlsym(RTLD_DEFAULT, "launch_service_stats_enable");
	int (*disable)(const char *) = dlsym(RTLD_DEFAULT, "launch_service_stats_disable");
	const char *(*errorString)(int) = dlsym(RTLD_DEFAULT, "xpc_strerror");

	if (!copy || !enable || !disable || !errorString) {
		fputs("Launch-service statistics entry points unavailable\n", stderr);
		return 1;
	}

	const char *monitors[] = { "org.darling.probe.launch-stats", "com.apple.cfprefsd.xpc.daemon" };
	for (unsigned i = 0; i < sizeof(monitors) / sizeof(monitors[0]); ++i) {
		int enableStatus = enable(monitors[i], 25);
		int disableStatus = disable(monitors[i]);
		if (enableStatus != 144 || disableStatus != 144) {
			fprintf(stderr, "Monitor operations returned %d and %d\n", enableStatus, disableStatus);
			return 1;
		}
	}
	for (uint32_t version = 2; version <= 6; ++version) {
		for (unsigned i = 0; i < sizeof(monitors) / sizeof(monitors[0]); ++i) {
			uint64_t result[4], expected[4];
			memset(result, 0xa5, sizeof(result));
			memset(expected, 0xa5, sizeof(expected));
			int status = copy(monitors[i], 25, result, version);
			if (status != 144 || memcmp(result, expected, sizeof(result)) != 0) {
				fprintf(stderr, "Version %u returned %d or modified the result\n", version, status);
				return 1;
			}
		}
	}

	const char *message = errorString(144);
	if (!message || strcmp(message, "Requestor lacks required entitlement") != 0)
		return 1;
	puts("PASS launch-service statistics permission failure preserves output");
	return 0;
}
