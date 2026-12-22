/*
 * opencrypto(9) of FreeBSD: there is no provider. ZFS cannot make or load the
 * key of an encrypted dataset: crypto_newsession() gives an error first.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/malloc.h>
#include <opencrypto/cryptodev.h>

#define UNUSED_FUNCTION(name)						\
	panic("zfs: %s() is not available", name)

int
crypto_newsession(crypto_session_t *cses __unused,
    const struct crypto_session_params *csp __unused, int flags __unused)
{

	return (EOPNOTSUPP);
}

void
crypto_freesession(crypto_session_t cses __unused)
{
}

uint32_t
crypto_ses2caps(crypto_session_t cses __unused)
{

	UNUSED_FUNCTION(__func__);
}

struct cryptop *
crypto_getreq(crypto_session_t cses __unused, int how __unused)
{

	UNUSED_FUNCTION(__func__);
}

void
crypto_freereq(struct cryptop *crp __unused)
{

	UNUSED_FUNCTION(__func__);
}

int
crypto_dispatch(struct cryptop *crp __unused)
{

	UNUSED_FUNCTION(__func__);
}
