/*
 * _lwp_create(2) gives the ID of the new thread before the thread runs, as
 * on NetBSD. libpthread uses the ID in the thread record (pt_lid) to unpark
 * the thread: if a waiting thread has ID 0, _lwp_unpark(0) does nothing and
 * the thread waits forever.
 *
 * Each round makes a thread that reads the ID variable of its creator at
 * once and compares it with _lwp_self(). On SMP the new thread can run on
 * another CPU before _lwp_create() returns to the creator.
 */
#include <sys/mman.h>
#include <sys/tls.h>
#include <lwp.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>
#include <ucontext.h>

#define ROUNDS		50
#define STACK_SIZE	(64 * 1024)

static volatile lwpid_t lid;		/* _lwp_create() writes it */
static volatile lwpid_t seen, self;
static volatile int done;

static void
start(void *arg)
{
	seen = lid;
	self = _lwp_self();
	done = 1;
	_lwp_exit();
}

int
main(void)
{
	struct tls_tcb *tcb;
	ucontext_t uc;
	lwpid_t new_lid;
	void *stack;
	int i, early = 0;

	for (i = 0; i < ROUNDS; i++) {
		/* Each thread has its own stack: the test does not wait for
		 * the end of the thread. */
		stack = mmap(NULL, STACK_SIZE, PROT_READ | PROT_WRITE,
		    MAP_ANON | MAP_PRIVATE, -1, 0);
		if (stack == MAP_FAILED ||
		    (tcb = _rtld_tls_allocate()) == NULL) {
			perror("stack");
			return 2;
		}
		lid = 0;
		done = 0;
		_lwp_makecontext(&uc, start, NULL, tcb, stack, STACK_SIZE);
		if (_lwp_create(&uc, 0, (lwpid_t *)&lid) != 0) {
			perror("_lwp_create");
			return 2;
		}
		new_lid = lid;
		while (!done)
			sched_yield();
		if (seen != self)
			early++;
		if (self != new_lid) {
			printf("FAIL: _lwp_create gave %d, the thread is %d\n",
			    (int)new_lid, (int)self);
			return 1;
		}
	}
	printf("%d of %d threads ran before their ID was set\n", early,
	    ROUNDS);
	printf("%s\n", early == 0 ? "PASS" : "FAIL");
	return early != 0;
}
