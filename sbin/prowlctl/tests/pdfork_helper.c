/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * pdfork_helper hold pidfile program [argument ...]
 *
 * A launcher for a daemon created with pdfork(2).  Start program with
 * PD_DAEMON, write its PID to pidfile and exit 0, leaving a forked holder
 * that keeps the process descriptor open for hold seconds.
 */
#include <sys/types.h>
#include <sys/procdesc.h>

#include <err.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

int
main(int argc, char **argv)
{
	FILE *fp;
	char *end;
	long hold;
	pid_t pid, holder;
	int pd;

	if (argc < 4)
		errx(2, "usage: pdfork_helper hold pidfile program "
		    "[argument ...]");
	errno = 0;
	hold = strtol(argv[1], &end, 10);
	if (errno != 0 || end == argv[1] || *end != '\0' || hold < 0 ||
	    hold > 3600)
		errx(2, "bad hold time: %s", argv[1]);

	/* The child does not inherit its own descriptor. */
	pid = pdfork(&pd, PD_DAEMON);
	if (pid == -1)
		err(1, "pdfork");
	if (pid == 0) {
		execv(argv[3], argv + 3);
		_exit(127);
	}

	holder = fork();
	if (holder == -1)
		err(1, "fork");
	if (holder == 0) {
		/* Exiting closes the last descriptor. */
		sleep((unsigned int)hold);
		_exit(0);
	}
	if (close(pd) == -1)
		err(1, "close");

	fp = fopen(argv[2], "w");
	if (fp == NULL)
		err(1, "%s", argv[2]);
	fprintf(fp, "%d\n", (int)pid);
	if (fclose(fp) != 0)
		err(1, "%s", argv[2]);
	return (0);
}
