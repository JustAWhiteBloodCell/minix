/*	$NetBSD: res_state.c,v 1.8 2009/01/11 02:46:29 christos Exp $	*/

/*-
 * Copyright (c) 2004 The NetBSD Foundation, Inc.
 * All rights reserved.
 *
 * This code is derived from software contributed to The NetBSD Foundation
 * by Christos Zoulas.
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
#if defined(LIBC_SCCS) && !defined(lint)
__RCSID("$NetBSD: res_state.c,v 1.8 2009/01/11 02:46:29 christos Exp $");
#endif

#include "namespace.h"
#include "reentrant.h"

#include <sys/types.h>
#include <sys/queue.h>
#include <arpa/inet.h>
#include <arpa/nameser.h>
#include <netdb.h>
#include <resolv.h>
#include <stdlib.h>

/*
 * The resolver functions of libc get a resolver state with
 * __res_get_state() and give it back with __res_put_state().
 *
 * A program without threads uses the global state _nres. The program can
 * change it through _res, and the lookups use the changes.
 *
 * Threads must not share a state: a state holds the sockets to the name
 * servers, and a lookup reads its answers from these sockets. When the
 * program has threads, each lookup thus takes a state from a list of free
 * states, or makes a new state. This is in libc, and not in libpthread,
 * because a static program does not take an object from libpthread.a for
 * a symbol that libc.a defines.
 */

struct __res_state _nres
# if defined(__BIND_RES_TEXT)
	= { .retrans = RES_TIMEOUT, }	/*%< Motorola, et al. */
# endif
	;

struct res_free {
	/* __res_put_state() assumes that st_res is the first member. */
	struct __res_state	st_res;
	SLIST_ENTRY(res_free)	st_list;
};

static SLIST_HEAD(, res_free) res_free_list =
    SLIST_HEAD_INITIALIZER(res_free_list);
#ifdef _REENTRANT
static mutex_t res_free_mtx = MUTEX_INITIALIZER;
#endif


static res_state
res_get_global(void)
{
	if ((_nres.options & RES_INIT) == 0 && res_ninit(&_nres) == -1) {
		h_errno = NETDB_INTERNAL;
		return NULL;
	}
	return &_nres;
}

res_state
__res_get_state(void)
{
	struct res_free *st;
	res_state res;

	if (!__isthreaded)
		return res_get_global();

	mutex_lock(&res_free_mtx);
	st = SLIST_FIRST(&res_free_list);
	if (st != NULL)
		SLIST_REMOVE_HEAD(&res_free_list, st_list);
	mutex_unlock(&res_free_mtx);

	if (st == NULL) {
		if ((st = malloc(sizeof(*st))) == NULL) {
			h_errno = NETDB_INTERNAL;
			return NULL;
		}
		st->st_res.options = 0;
	}
	res = &st->st_res;
	if ((res->options & RES_INIT) == 0 && res_ninit(res) == -1) {
		h_errno = NETDB_INTERNAL;
		free(st);
		return NULL;
	}
	return res;
}

void
__res_put_state(res_state res)
{
	struct res_free *st = (struct res_free *)(void *)res;

	if (res == NULL || res == &_nres)
		return;
	mutex_lock(&res_free_mtx);
	SLIST_INSERT_HEAD(&res_free_list, st, st_list);
	mutex_unlock(&res_free_mtx);
}

/*
 * _res is a macro for (*__res_state()): source compatibility for
 * programs without threads.
 */
res_state
__res_state(void)
{
	return res_get_global();
}
