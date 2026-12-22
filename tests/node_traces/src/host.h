/*
 * The host side of the recorder (host.c).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef HOST_H_
#define HOST_H_

const char *host_env(const char *name);

/* Run @p test in a process of its own, adding to the recording @p path.
 * @p stored: the flash already holds the script's config. @return 0 = it ran. */
int host_power_on(const char *test, const char *path, int part, int stored);

void host_open(const char *path);
void host_line(const char *line);
void host_remove(const char *path);
int host_copy(const char *from, const char *to);

/* Compare two recordings and print the first difference. */
int host_same(const char *want, const char *got);

#endif /* HOST_H_ */
