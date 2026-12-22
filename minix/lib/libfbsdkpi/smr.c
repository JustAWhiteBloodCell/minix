/*
 * Safe memory reclamation (sys/smr.h) of libfbsdkpi.
 *
 * A read section is a critical section, and a critical section excludes the
 * other threads (machine/pcpu_aux.h). Thus a thread that enters and leaves
 * a critical section knows that all the read sections that started before
 * have ended. The sequence numbers only count.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/malloc.h>
#include <sys/smr.h>

static MALLOC_DEFINE(M_SMR, "smr", "safe memory reclamation");

struct smr_context {
	struct smr		sc_smr;		/* the virtual CPU */
	struct smr_shared	sc_shared;
};

smr_t
smr_create(const char *name, int limit, int flags)
{
	struct smr_context *sc;

	sc = malloc(sizeof(*sc), M_SMR, M_WAITOK | M_ZERO);
	sc->sc_shared.s_name = name;
	/* 0 is SMR_SEQ_INVALID; the numbers are odd. */
	sc->sc_shared.s_wr.seq = 1;
	sc->sc_shared.s_rd_seq = 1;
	sc->sc_smr.c_seq = SMR_SEQ_INVALID;
	sc->sc_smr.c_shared = &sc->sc_shared;
	sc->sc_smr.c_limit = limit;
	sc->sc_smr.c_flags = flags;
	return (&sc->sc_smr);
}

void
smr_destroy(smr_t smr)
{

	smr_synchronize(smr);
	free(__containerof(smr, struct smr_context, sc_smr), M_SMR);
}

smr_seq_t
smr_advance(smr_t smr)
{

	return (atomic_fetchadd_int(&smr->c_shared->s_wr.seq, 2) + 2);
}

/* A caller that must not wait gets false, unless the goal is behind. */
bool
smr_poll(smr_t smr, smr_seq_t goal, bool wait)
{

	if (SMR_SEQ_LEQ(goal, atomic_load_acq_int(&smr->c_shared->s_rd_seq)))
		return (true);
	if (!wait)
		return (false);
	critical_enter();
	if (SMR_SEQ_GT(goal, smr->c_shared->s_rd_seq))
		atomic_store_rel_int(&smr->c_shared->s_rd_seq, goal);
	critical_exit();
	return (true);
}
