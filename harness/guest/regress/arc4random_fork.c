/*
 * Check that arc4random(3) gives other numbers in the child of fork(2) than
 * in the parent. arc4random keeps its state in the process. fork(2) must run
 * the pthread_atfork(3) handler of arc4random, which makes the child get a
 * new key. If the handler does not run, the child and the parent give the
 * same numbers.
 */
#include <sys/wait.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#define COUNT 8

int
main(void)
{
	uint32_t parent[COUNT], child[COUNT];
	int fds[2], i, same = 1, status;
	pid_t pid;

	(void)arc4random();	/* make the state before the fork */
	if (pipe(fds) != 0)
		return 2;
	if ((pid = fork()) == 0) {
		for (i = 0; i < COUNT; i++)
			child[i] = arc4random();
		_exit(write(fds[1], child, sizeof(child)) == sizeof(child) ?
		    0 : 1);
	}
	for (i = 0; i < COUNT; i++)
		parent[i] = arc4random();
	if (read(fds[0], child, sizeof(child)) != sizeof(child))
		return 2;
	waitpid(pid, &status, 0);
	for (i = 0; i < COUNT; i++)
		if (parent[i] != child[i])
			same = 0;
	printf("%s  the child of fork gets other random numbers\n",
	    same ? "FAIL" : "PASS");
	return same;
}
