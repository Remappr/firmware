/*
 * The host side of the recorder (trace.c): files, and one process per power-on.
 * Built into the native simulator's runner, so it uses the host's C library.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "host.h"
#include "nsi_timer_model.h"

static FILE *out;

void __wrap_hwtimer_set_silent_ticks(int64_t ticks);

/* The simulator counts silent ticks one by one: at 1 us a tick that is most of the
 * suite's time. So put the timer straight at the tick that the kernel waits for; at
 * 1 us (prj.conf) every time is on a tick. The kernel sets it anew after each one. */
void __wrap_hwtimer_set_silent_ticks(int64_t ticks)
{
	hwtimer_enable((uint64_t)ticks + 1U);
}

const char *host_env(const char *name)
{
	return getenv(name);
}

int host_power_on(const char *test, const char *path, int part, int stored)
{
	char exe[1024];
	char cmd[4096];
	const ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);

	if (n < 0) {
		return -1;
	}
	exe[n] = '\0';
	/* The flash file outlives the process: it is the board's flash. */
	(void)snprintf(cmd, sizeof(cmd),
		       "TRACE_OUT='%s' TRACE_PART=%d TRACE_STORED=%d '%s' -no-rt "
		       "-test='node_traces::test_%s' -flash='%s.flash' %s >>'%s.log' 2>&1",
		       path, part, stored, exe, test, path,
		       (part == 0 && stored == 0) ? "-flash_erase" : "", path);
	return system(cmd);
}

void host_open(const char *path)
{
	out = fopen(path, "a");
}

void host_line(const char *line)
{
	if (out != NULL) {
		(void)fprintf(out, "%s\n", line);
		(void)fflush(out);
	}
}

void host_remove(const char *path)
{
	(void)remove(path);
}

int host_copy(const char *from, const char *to)
{
	char buf[4096];
	size_t n;
	FILE *a = fopen(from, "r");
	FILE *b = fopen(to, "w");
	int rc = (a == NULL || b == NULL) ? -1 : 0;

	while (rc == 0 && (n = fread(buf, 1, sizeof(buf), a)) > 0U) {
		rc = (fwrite(buf, 1, n, b) == n) ? 0 : -1;
	}
	if (a != NULL) {
		(void)fclose(a);
	}
	if (b != NULL && fclose(b) != 0) {
		rc = -1;
	}
	return rc;
}

int host_same(const char *want, const char *got)
{
	char a[512];
	char b[512];
	FILE *fa = fopen(want, "r");
	FILE *fb = fopen(got, "r");
	int same = (fa != NULL && fb != NULL);

	for (int line = 1; same; line++) {
		const char *ra = fgets(a, sizeof(a), fa);
		const char *rb = fgets(b, sizeof(b), fb);

		if (ra == NULL && rb == NULL) {
			break;
		}
		if (ra == NULL || rb == NULL || strcmp(a, b) != 0) {
			printf("line %d differs\n  want (%s): %s  got  (%s): %s", line, want,
			       (ra != NULL) ? a : "the end\n", got, (rb != NULL) ? b : "the end\n");
			same = 0;
		}
	}
	if (fa == NULL || fb == NULL) {
		printf("cannot read %s\n", (fa == NULL) ? want : got);
	}
	if (fa != NULL) {
		(void)fclose(fa);
	}
	if (fb != NULL) {
		(void)fclose(fb);
	}
	return same;
}
