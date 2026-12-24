/*
 * A process can be a member of 1000 supplemental groups. VFS and the file
 * servers use all of the groups for the access checks, and a credential
 * message of a UNIX domain socket holds the first groups.
 *
 * Root cause: NGROUPS_MAX was 16, the value of NetBSD. setgroups(2) refused
 * more groups, thus a user in more than 16 groups (common with LDAP) got
 * EINVAL at login. FreeBSD has 1023 and Linux has 65536. VFS sends to the
 * file server only the groups in use, and UDS sends at most 16 groups in a
 * credential message, as CMGROUP_MAX of FreeBSD. PM keeps the groups out of
 * the process table, because MIB copies that table: MIB asks PM for the
 * groups of a process. PM and VFS keep one copy of each distinct list, with a
 * reference count.
 */
#include <sys/param.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/un.h>
#include <sys/wait.h>

#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define NGRP		1000	/* supplemental groups of the test */
#define FIRST_GID	3000	/* the first supplemental group */
#define TEST_UID	4321	/* a user that is not root */
#define DIR		"/tmp/groups_many.d"
#define ROUND		100	/* processes with distinct lists at a time */
#define ROUNDS		4

static int failures;

static void
fail(const char *what)
{
	printf("FAIL: %s (errno %d)\n", what, errno);
	failures++;
}

static gid_t groups[NGRP];

/* Checks in a child that is not root and has the groups. */
static int
child_checks(void)
{
	struct msghdr msg;
	struct iovec iov;
	struct sockcred *sc;
	char cbuf[CMSG_SPACE(SOCKCREDSIZE(NGROUPS_MAX))];
	struct cmsghdr *cmsg;
	struct kinfo_proc2 kp;
	size_t len;
	int mib[6];
	char c = 'x';
	int fd, sv[2], on = 1, bad = 0;

	if (setgroups(NGRP, groups) != 0 || setgid(TEST_UID) != 0 ||
	    setuid(TEST_UID) != 0) {
		printf("FAIL: child setgroups/setgid/setuid (errno %d)\n",
		    errno);
		return 1;
	}

	/*
	 * The directory has only group permissions for the last group. The
	 * lookup through it uses the credentials that VFS sends to the file
	 * server.
	 */
	if ((fd = open(DIR "/file", O_RDWR)) < 0) {
		printf("FAIL: open through a directory of the last group "
		    "(errno %d)\n", errno);
		bad++;
	} else
		close(fd);

	/* The access check of VFS for a file of a group in the middle. */
	if ((fd = open("/tmp/groups_many.mid", O_RDWR)) < 0) {
		printf("FAIL: open of a file of a group in the middle "
		    "(errno %d)\n", errno);
		bad++;
	} else
		close(fd);

	/* A group that is not in the list gives no access. */
	if ((fd = open("/tmp/groups_many.none", O_RDWR)) >= 0 ||
	    errno != EACCES) {
		printf("FAIL: open of a file of another group: fd %d "
		    "errno %d\n", fd, errno);
		bad++;
		if (fd >= 0)
			close(fd);
	}

	/* MIB gives the first KI_NGROUPS groups of the process. */
	mib[0] = CTL_KERN;
	mib[1] = KERN_PROC2;
	mib[2] = KERN_PROC_PID;
	mib[3] = getpid();
	mib[4] = sizeof(kp);
	mib[5] = 1;
	len = sizeof(kp);
	if (sysctl(mib, 6, &kp, &len, NULL, 0) != 0 || len != sizeof(kp)) {
		printf("FAIL: sysctl KERN_PROC2 (errno %d)\n", errno);
		bad++;
	} else if (kp.p_ngroups != KI_NGROUPS ||
	    kp.p_groups[0] != FIRST_GID ||
	    kp.p_groups[KI_NGROUPS - 1] != FIRST_GID + KI_NGROUPS - 1) {
		printf("FAIL: KERN_PROC2 gives %d groups, first %u\n",
		    (int)kp.p_ngroups, (unsigned)kp.p_groups[0]);
		bad++;
	}

	/* A credential message holds the first groups. */
	if (socketpair(AF_UNIX, SOCK_DGRAM, 0, sv) != 0 ||
	    setsockopt(sv[1], 0, LOCAL_CREDS, &on, sizeof(on)) != 0) {
		printf("FAIL: socketpair/LOCAL_CREDS (errno %d)\n", errno);
		return 1;
	}
	if (send(sv[0], &c, 1, 0) != 1) {
		printf("FAIL: send with credentials (errno %d)\n", errno);
		return 1;
	}
	memset(&msg, 0, sizeof(msg));
	iov.iov_base = &c;
	iov.iov_len = 1;
	msg.msg_iov = &iov;
	msg.msg_iovlen = 1;
	msg.msg_control = cbuf;
	msg.msg_controllen = sizeof(cbuf);
	if (recvmsg(sv[1], &msg, 0) != 1) {
		printf("FAIL: recvmsg with credentials (errno %d)\n", errno);
		return 1;
	}
	cmsg = CMSG_FIRSTHDR(&msg);
	if (cmsg == NULL || cmsg->cmsg_type != SCM_CREDS) {
		printf("FAIL: no SCM_CREDS message\n");
		bad++;
	} else {
		sc = (struct sockcred *)CMSG_DATA(cmsg);
		if (sc->sc_euid != TEST_UID || sc->sc_ngroups != 16 ||
		    sc->sc_groups[0] != FIRST_GID ||
		    sc->sc_groups[15] != FIRST_GID + 15) {
			printf("FAIL: credentials: euid %d ngroups %d\n",
			    (int)sc->sc_euid, sc->sc_ngroups);
			bad++;
		}
	}

	return bad ? 1 : 0;
}

/*
 * Processes with distinct group lists at the same time, in rounds. PM and VFS
 * keep one set for each distinct list: the sets of the processes of a round
 * must come back at their exit, or a later round finds no free set.
 */
static void
distinct_lists(void)
{
	gid_t list[4];
	pid_t pids[ROUND];
	int round, i, n, status, fds[2], bad = 0;
	char c;

	for (round = 0; round < ROUNDS; round++) {
		if (pipe(fds) != 0) {
			fail("pipe");
			return;
		}
		for (n = 0; n < ROUND; n++) {
			pids[n] = fork();
			if (pids[n] == 0) {
				close(fds[1]);
				for (i = 0; i < 4; i++)
					list[i] = 10000 + round * ROUND * 4 +
					    n * 4 + i;
				if (setgroups(4, list) != 0 ||
				    getgroups(4, list) != 4 ||
				    list[3] != (gid_t)(10000 +
				    round * ROUND * 4 + n * 4 + 3))
					_exit(1);
				/* Wait until all processes have the groups. */
				(void)read(fds[0], &c, 1);
				_exit(0);
			}
			if (pids[n] < 0)
				break;
		}
		close(fds[0]);
		close(fds[1]);
		for (i = 0; i < n; i++) {
			if (waitpid(pids[i], &status, 0) != pids[i] ||
			    !WIFEXITED(status) || WEXITSTATUS(status) != 0)
				bad++;
		}
		if (n < ROUND || bad > 0) {
			printf("FAIL: round %d: %d of %d processes, %d without "
			    "their groups\n", round, n, ROUND, bad);
			failures++;
			return;
		}
	}
}

int
main(void)
{
	gid_t got[NGRP];
	long max;
	pid_t pid;
	int i, n, status, fd;

	alarm(60);

	if ((max = sysconf(_SC_NGROUPS_MAX)) < 1000) {
		printf("FAIL: _SC_NGROUPS_MAX is %ld, less than 1000\n", max);
		failures++;
	}
	if (NGROUPS_MAX < 1000) {
		printf("FAIL: NGROUPS_MAX is %d\n", NGROUPS_MAX);
		failures++;
	}

	for (i = 0; i < NGRP; i++)
		groups[i] = FIRST_GID + i;

	/* The parent keeps its groups: the check runs in a child. */
	pid = fork();
	if (pid == 0) {
		if (setgroups(NGRP, groups) != 0) {
			printf("FAIL: setgroups of %d groups (errno %d)\n",
			    NGRP, errno);
			_exit(1);
		}
		n = getgroups(NGRP, got);
		if (n != NGRP || memcmp(got, groups, sizeof(groups)) != 0) {
			printf("FAIL: getgroups gives %d groups\n", n);
			_exit(1);
		}
		_exit(0);
	}
	if (pid < 0 || waitpid(pid, &status, 0) != pid ||
	    !WIFEXITED(status) || WEXITSTATUS(status) != 0)
		fail("setgroups and getgroups of 1000 groups");

	/* Make the files for the access checks. */
	(void)unlink(DIR "/file");
	(void)rmdir(DIR);
	if (mkdir(DIR, 0700) != 0 ||
	    chown(DIR, 0, FIRST_GID + NGRP - 1) != 0 ||
	    (fd = open(DIR "/file", O_CREAT | O_RDWR, 0666)) < 0) {
		fail("make the test directory");
		return 1;
	}
	close(fd);
	if (chmod(DIR, 0070) != 0 || chmod(DIR "/file", 0666) != 0)
		fail("chmod of the test directory");

	if ((fd = open("/tmp/groups_many.mid", O_CREAT | O_RDWR, 0060)) < 0 ||
	    fchown(fd, 0, FIRST_GID + NGRP / 2) != 0 || fchmod(fd, 0060) != 0)
		fail("make the file of a group in the middle");
	if (fd >= 0)
		close(fd);
	if ((fd = open("/tmp/groups_many.none", O_CREAT | O_RDWR, 0060)) < 0 ||
	    fchown(fd, 0, FIRST_GID + NGRP) != 0 || fchmod(fd, 0060) != 0)
		fail("make the file of another group");
	if (fd >= 0)
		close(fd);

	pid = fork();
	if (pid == 0)
		_exit(child_checks());
	if (pid < 0 || waitpid(pid, &status, 0) != pid ||
	    !WIFEXITED(status) || WEXITSTATUS(status) != 0)
		fail("access checks with 1000 groups");

	distinct_lists();

	(void)unlink(DIR "/file");
	(void)rmdir(DIR);
	(void)unlink("/tmp/groups_many.mid");
	(void)unlink("/tmp/groups_many.none");

	if (failures == 0)
		printf("groups_many: all checks pass\n");
	return failures ? 1 : 0;
}
