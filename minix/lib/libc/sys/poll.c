/*	$NetBSD: poll.c,v 1.3 2008/04/29 05:46:08 martin Exp $	*/

/*-
 * Copyright (c) 2003 The NetBSD Foundation, Inc.
 * All rights reserved.
 *
 * This code is derived from software contributed to The NetBSD Foundation
 * by Charles Blundell.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE NETBSD FOUNDATION, INC. AND CONTRIBUTORS
 * ``AS IS'' AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED
 * TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL THE FOUNDATION OR CONTRIBUTORS
 * BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 * POSSIBILITY OF SUCH DAMAGE.
 */

#include <sys/cdefs.h>
#include "namespace.h"
#include <lib.h>

#include <sys/param.h>
#include <sys/types.h>
#include <sys/time.h>
#include <unistd.h>
#include <sys/poll.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>

#include <signal.h>

int _sys_poll(struct pollfd *, nfds_t, int);
int _sys___pollts50(struct pollfd *, nfds_t, const struct timespec *,
	const sigset_t *);
int __minix_pollselect(int, fd_set *, fd_set *, fd_set *, fd_set *,
	const struct timeval *, const sigset_t *);

#ifdef __weak_alias
__weak_alias(poll, _sys_poll)
__weak_alias(__pollts50, _sys___pollts50)
#endif

/*
 * poll(2) on top of select(2), with the time-out 'tv' (NULL: no time-out)
 * and the signal mask 'mask' while the call waits (NULL: no change).
 *
 * select fails with EBADF if a descriptor is not open, but poll sets
 * POLLNVAL for that descriptor and examines the other descriptors.  Thus
 * after EBADF, poll_select runs again with 'check_open': it sets POLLNVAL
 * for each descriptor that is not open, and does not wait if there is
 * one.
 *
 * VFS watches each descriptor for a hang-up (POLLHUP) also when 'events'
 * has no bits: poll always reports POLLHUP.
 */
static int
poll_select(struct pollfd *p, nfds_t nfds, const struct timeval *tv,
	const sigset_t *mask, int check_open)
{
	static const struct timeval zero = { 0, 0 };
	fd_set sets[4], *rd, *wr, *except, *hup;
	nfds_t i;
	size_t setsize;
	int highfd, rval, nval = 0;

	/*
	 * The sets have a bit for each descriptor up to the highest one.  For
	 * a descriptor at or above FD_SETSIZE, the sets come from malloc.
	 */
	highfd = -1;
	for (i = 0; i < nfds; i++)
		if (p[i].fd > highfd)
			highfd = p[i].fd;
	if (highfd < FD_SETSIZE) {
		rd = &sets[0];
		setsize = sizeof(fd_set);
	} else {
		setsize = howmany(highfd + 1, __NFDBITS) * sizeof(__fd_mask);
		if ((rd = malloc(4 * setsize)) == NULL)
			return -1;
	}
	wr = (fd_set *)((char *)rd + setsize);
	except = (fd_set *)((char *)rd + 2 * setsize);
	hup = (fd_set *)((char *)rd + 3 * setsize);
	memset(rd, 0, 4 * setsize);

	highfd = -1;
	for (i = 0; i < nfds; i++) {
		p[i].revents = 0;
		if (p[i].fd < 0)
			continue;
		if (check_open && fcntl(p[i].fd, F_GETFD) == -1 &&
		    errno == EBADF) {
			p[i].revents = POLLNVAL;
			nval++;
			continue;
		}
		if (p[i].fd > highfd)
			highfd = p[i].fd;

		FD_SET(p[i].fd, hup);
		if (p[i].events & (POLLIN|POLLRDNORM))
			FD_SET(p[i].fd, rd);
		if (p[i].events & (POLLOUT|POLLWRNORM|POLLWRBAND))
			FD_SET(p[i].fd, wr);
		if (p[i].events & (POLLRDBAND|POLLPRI))
			FD_SET(p[i].fd, except);
	}

	if (nval > 0)
		tv = &zero;
	rval = __minix_pollselect(highfd + 1, rd, wr, except, hup, tv, mask);
	if (rval < 0 && errno == EBADF && !check_open) {
		if (rd != &sets[0])
			free(rd);
		return poll_select(p, nfds, tv, mask, 1);
	}
	if (rval <= 0) {
		if (rd != &sets[0])
			free(rd);
		return rval < 0 ? rval : nval;
	}

	rval = nval;
	for (i = 0; i < nfds; i++) {
		if (p[i].fd < 0 || p[i].revents == POLLNVAL)
			continue;
		if (FD_ISSET(p[i].fd, rd))
			p[i].revents |= p[i].events & (POLLIN|POLLRDNORM);
		if (FD_ISSET(p[i].fd, wr))
			p[i].revents |=
			    p[i].events & (POLLOUT|POLLWRNORM|POLLWRBAND);
		if (FD_ISSET(p[i].fd, except))
			p[i].revents |= p[i].events & (POLLRDBAND|POLLPRI);
		/* POLLHUP and POLLOUT do not come together (POSIX). */
		if (FD_ISSET(p[i].fd, hup))
			p[i].revents = (p[i].revents &
			    ~(POLLOUT|POLLWRNORM|POLLWRBAND)) | POLLHUP;
		if (p[i].revents != 0)
			rval++;
	}
	if (rd != &sets[0])
		free(rd);
	return rval;
}

int
_sys_poll(struct pollfd *p, nfds_t nfds, int timout)
{
	struct timeval tv;

	tv.tv_sec = timout / 1000;
	tv.tv_usec = (timout % 1000) * 1000;
	return poll_select(p, nfds, timout < 0 ? NULL : &tv, NULL, 0);
}

int
_sys___pollts50(struct pollfd *p, nfds_t nfds, const struct timespec *ts,
	const sigset_t *mask)
{
	struct timeval tv;

	if (ts != NULL) {
		if (ts->tv_sec < 0 || ts->tv_nsec < 0 ||
		    ts->tv_nsec >= 1000000000L) {
			errno = EINVAL;
			return -1;
		}
		/* Round up: the call must not return before the time-out. */
		tv.tv_sec = ts->tv_sec;
		tv.tv_usec = (ts->tv_nsec + 999) / 1000;
		if (tv.tv_usec == 1000000) {
			tv.tv_sec++;
			tv.tv_usec = 0;
		}
	}
	return poll_select(p, nfds, ts != NULL ? &tv : NULL, mask, 0);
}
