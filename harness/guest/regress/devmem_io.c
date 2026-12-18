/*
 * A process that opens /dev/mem gets access to the I/O ports: the memory
 * driver asks the kernel to set the I/O privilege level of the process
 * (SYS_IOPENABLE). Xorg uses this to program the VGA registers.
 *
 * A child opens /dev/mem and reads I/O port 0x80 (the POST code port, which
 * a read does not change). Without access, the read causes a general
 * protection fault and the child ends with a signal.
 */
#include <sys/types.h>
#include <sys/wait.h>

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static unsigned char
inb(unsigned short port)
{
	unsigned char v;

	__asm__ volatile("inb %w1, %0" : "=a"(v) : "Nd"(port));
	return v;
}

int
main(void)
{
	pid_t pid;
	int status;

	pid = fork();
	if (pid == -1) {
		perror("fork");
		return 1;
	}
	if (pid == 0) {
		if (open("/dev/mem", O_RDWR) == -1) {
			perror("open /dev/mem");
			_exit(2);
		}
		(void)inb(0x80);
		_exit(0);
	}
	if (waitpid(pid, &status, 0) != pid) {
		perror("waitpid");
		return 1;
	}
	if (WIFSIGNALED(status)) {
		printf("FAIL: the read of I/O port 0x80 caused signal %d (%s)\n",
		    WTERMSIG(status), strsignal(WTERMSIG(status)));
		return 1;
	}
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		printf("FAIL: the child ended with status %d\n", status);
		return 1;
	}
	printf("PASS\n");
	return 0;
}
