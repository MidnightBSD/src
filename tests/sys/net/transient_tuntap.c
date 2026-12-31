/*-
 * Copyright (c) 2024 Kyle Evans <kevans@FreeBSD.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <sys/types.h>
#include <sys/ioctl.h>
#include <net/if_tun.h>
#include <net/if_tap.h>

#include <err.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

static void
check_transient(int fd, unsigned long request, int expected)
{
	int value;

	value = -1;
	if (ioctl(fd, request, &value) == -1)
		err(1, "get transient");
	if (value != expected)
		errx(1, "expected transient %d, got %d", expected, value);
}

int
main(int argc, char *argv[])
{
	unsigned long getreq, setreq;
	const char *mode, *tundev;
	int fd, other, value;

	if (argc != 3)
		errx(1, "usage: %s device default|clear|dup|exit", argv[0]);
	tundev = argv[1];
	mode = argv[2];
	if (strcmp(mode, "default") != 0 && strcmp(mode, "clear") != 0 &&
	    strcmp(mode, "dup") != 0 && strcmp(mode, "exit") != 0)
		errx(1, "unexpected mode: %s", mode);
	if (strncmp(tundev, "/dev/tun", 8) == 0) {
		getreq = TUNGTRANSIENT;
		setreq = TUNSTRANSIENT;
	} else if (strncmp(tundev, "/dev/tap", 8) == 0) {
		getreq = TAPGTRANSIENT;
		setreq = TAPSTRANSIENT;
	} else
		errx(1, "unexpected device: %s", tundev);

	fd = open(tundev, O_RDWR);
	if (fd == -1)
		err(1, "open %s", tundev);
	check_transient(fd, getreq, 0);
	if (strcmp(mode, "default") == 0)
		goto done;

	value = 1;
	if (ioctl(fd, setreq, &value) == -1)
		err(1, "set transient");
	check_transient(fd, getreq, 1);
	if (strcmp(mode, "exit") == 0)
		return (0);	/* Leave the final close to process exit. */
	if (strcmp(mode, "clear") == 0) {
		value = 0;
		if (ioctl(fd, setreq, &value) == -1)
			err(1, "clear transient");
		check_transient(fd, getreq, 0);
	} else {
		other = dup(fd);
		if (other == -1)
			err(1, "dup");
		if (close(fd) == -1)
			err(1, "first close");
		fd = other;
		check_transient(fd, getreq, 1);
	}

done:
	if (close(fd) == -1)
		err(1, "final close");
	return (0);
}
