/*
Copyright (C) 2026, the Q2RTX fork contributors.

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License along
with this program; if not, write to the Free Software Foundation, Inc.,
51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
*/

/*
q2pt_createtest <baseq2 directory>

Starts the path tracer through the q2pt API with no window, the way a host such as a level
editor would: q2pt_create, a few empty frames, q2pt_resize, more frames, q2pt_destroy, then
a second create and destroy. Uses the GPU.

Files come from a host-side reader (hostfiles.c) over the directory, its .pkz (zip) files and
its .pak files, as the q2pt API expects: q2pt itself reads no archives.
*/

#include "q2pt/q2pt.h"
#include "hostfiles.h"

#include <stdio.h>
#include <string.h>

/* the refresh entry points behind the q2pt API, used here to run empty frames */
extern void (*R_BeginFrame)(void);
extern void (*R_EndFrame)(void);

static int warnings, errors;

static void host_log(void* user, q2pt_log_level_t level, const char* message)
{
	(void)user;
	if (level == Q2PT_LOG_DEBUG)
		return;
	if (level == Q2PT_LOG_WARNING) warnings++;
	if (level == Q2PT_LOG_ERROR) errors++;
	fputs(message, level >= Q2PT_LOG_WARNING ? stderr : stdout);
}

/* ---- the test ---- */

static void frames(int n)
{
	for (int i = 0; i < n; i++) {
		R_BeginFrame();
		R_EndFrame();
	}
}

int main(int argc, char** argv)
{
	if (argc != 2) {
		fprintf(stderr, "usage: %s <baseq2 directory>\n", argv[0]);
		return 2;
	}
	printf("host: %d archives under %s\n", hostfiles_open(argv[1]), argv[1]);

	q2pt_create_info_t info = {
		.host = { NULL, host_log, host_load_file, host_free_file },
		.width = 640,
		.height = 360,
	};

	for (int round = 1; round <= 2; round++) {
		q2pt_context_t* context = NULL;
		q2pt_result_t result = q2pt_create(&info, &context);
		printf("round %d: q2pt_create -> %d\n", round, result);
		if (result != Q2PT_OK)
			return 1;

		q2pt_create_info_t second = info;
		q2pt_context_t* other = NULL;
		if (q2pt_create(&second, &other) == Q2PT_OK) {
			printf("FAIL: a second context was created while one exists\n");
			return 1;
		}

		frames(3);
		if (q2pt_resize(context, 800, 450) != Q2PT_OK) {
			printf("FAIL: q2pt_resize\n");
			return 1;
		}
		frames(3);
		q2pt_destroy(context);
		printf("round %d: destroyed\n", round);
	}

	printf("q2pt_createtest: %s (%d warnings, %d errors logged)\n",
		errors ? "FAIL" : "OK", warnings, errors);
	return errors ? 1 : 0;
}
