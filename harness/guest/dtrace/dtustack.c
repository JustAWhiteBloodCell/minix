/*
 * Make one getpid(2) call from a known call chain: main, level1, level2,
 * level3. The program then returns from the chain and exits at once. The
 * dtrace driver reads the probe records later, thus the stack of ustack()
 * must come from the record that the kernel wrote when the probe fired.
 *
 * Compile with frame pointers: cc -O1 -fno-omit-frame-pointer.
 */
#include <stdio.h>
#include <unistd.h>

static volatile int sink;

static __attribute__((noinline)) void
level3(void)
{
	sink += getpid();
}

static __attribute__((noinline)) void
level2(void)
{
	level3();
	sink++;
}

static __attribute__((noinline)) void
level1(void)
{
	level2();
	sink++;
}

int
main(void)
{
	level1();
	return sink == 0;
}
