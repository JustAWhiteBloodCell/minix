/*
 * calls: more calls of group 2 of a FreeBSD program
 * (docs/freebsd-compat.md). It checks pselect and ppoll with a time-out and
 * a mask; sigtimedwait, sigwaitinfo and sigwait; wait6 with siginfo, also
 * for a child that stops and continues (WIFCONTINUED);
 * setrlimit and getrlimit of RLIMIT_NOFILE; getrusage; clock_getres;
 * time(3), which uses CLOCK_SECOND; flock
 * between two processes, and LOCK_EX of a descriptor open only for
 * reading; mkfifo; closefrom and close_range;
 * posix_fallocate; shm_open with SHM_ANON and with a name, shm_unlink and
 * memfd_create; msync and mlock; FIONBIO, FIOASYNC, FIOCLEX and FIONCLEX
 * on a socket; a semaphore that two processes share; eventfd;
 * posix_spawn (rfork with RFSPAWN), also of an absolute path;
 * getifaddrs; getcwd(3) (__getcwd) in
 * a directory of /compat/freebsd; fdopendir(3) (fcntl F_ISUNIONSTACK);
 * the sysctl kern.vm_guest; sigqueue(2) with a value; procctl(2) with PROC_REAP_*: a reaper gets the
 * orphans below it, PROC_REAP_STATUS counts them and PROC_REAP_KILL
 * signals them; getitimer and setitimer give whole values (the 64-bit
 * tv_usec); nanosleep gives the remaining time after a signal;
 * clock_nanosleep with TIMER_ABSTIME; the errors of dup2 to -1 and of
 * pipe2 with O_ASYNC; socketpair of AF_UNIX datagram sockets;
 * getpriority and setpriority, also with a value out of the range;
 * EFAULT for a bad address that the shim reads or writes itself, a
 * SIGSEGV handler of the program, and the default action of SIGSEGV;
 * getfsstat(2) and getmntinfo(3); getdomainname and setdomainname
 * (kern.domainname); sendfile(2) with headers and trailers, and ENOTCONN;
 * the UTF-8 locales in /compat/freebsd (setlocale and mbtowc); iconv(3);
 * the errors of dup2, dup3, truncate, ftruncate, fsync, poll and socketpair, a
 * negative nanosleep, getgroups with the FreeBSD NGROUPS_MAX, and the
 * remaining time of a sleep that a signal does not interrupt; an absolute
 * symbolic link in /compat/freebsd, chdir into /compat/freebsd and getcwd;
 * System V shared memory (shmget, shmat, shmctl, shmdt) with fork; revoke;
 * setlogin and getlogin; no mapping of the program in the region of the
 * shim, and a system call from a mapping near the shim; poll(2) on a
 * process descriptor of pdfork(2) waits for the exit of the child; no
 * library of MINIX in the library directories; new files, directories and
 * renames in a directory that /compat/freebsd has, also with relative
 * paths from a descriptor of the root directory; the sysctl kern.proc
 * (kinfo_proc), kern.proc.pathname and kern.pid_max; LOCAL_PEERCRED of a
 * local socket; the base of %gs (sysarch AMD64_SET_GSBASE); the CPU clocks
 * of the process and of a thread; seals of memfd_create(2) and a read-only
 * descriptor of cap_rights_limit(2); the real path of /compat/freebsd
 * (realpath(3)) names the FreeBSD root itself; SCM_CREDS of a local socket
 * gives a struct cmsgcred of the sender.
 *
 * Root cause that it shows if it fails: the call in the shim
 * (minix/compat/fbsdshim). For the real path of /compat/freebsd: the shim
 * looked it up in /compat/freebsd first, and a mkdir of /usr/compat made
 * /compat/freebsd/usr/compat. pkg -r then put the files of new packages in
 * /compat/freebsd/usr/compat/freebsd (LXQt had no breeze icons). For
 * SCM_CREDS: UDS did not put credentials in a message for an SCM_CREDS
 * chunk of the sender, and the shim did not translate the chunk; the
 * EXTERNAL authentication of GDBus (GVFS) failed.
 *
 * It writes a FAIL: line for each failure and exits with status 1 if a
 * check fails.
 */
#include <sys/types.h>
#include <sys/uio.h>
#include <sys/ucred.h>
#include <sys/un.h>
#include <sys/user.h>
#include <sys/procctl.h>
#include <sys/procdesc.h>
#include <sys/eventfd.h>
#include <sys/sysctl.h>
#include <sys/file.h>
#include <sys/filio.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/ipc.h>
#include <sys/mman.h>
#include <sys/shm.h>
#include <sys/mount.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <sys/capsicum.h>
#include <sys/stat.h>
#include <machine/sysarch.h>
#include <sys/time.h>
#include <sys/wait.h>

#include <dirent.h>
#include <errno.h>
#include <setjmp.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <limits.h>
#include <iconv.h>
#include <locale.h>
#include <poll.h>
#include <spawn.h>
#include <semaphore.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>

static int fail;

/* The dynamic section: only a dynamic program has it. */
extern int _DYNAMIC __attribute__((weak));

#define CHECK(cond, ...) do {						\
	if (!(cond)) {							\
		printf("FAIL: " __VA_ARGS__);				\
		printf(" (errno %d)\n", errno);				\
		fail = 1;						\
	}								\
} while (0)

static volatile sig_atomic_t got_usr1;

static void
on_usr1(int sig)
{
	(void) sig;
	got_usr1++;
}

static long
ms_since(const struct timespec *t0)
{
	struct timespec t1;

	clock_gettime(CLOCK_MONOTONIC, &t1);
	return (t1.tv_sec - t0->tv_sec) * 1000 +
	    (t1.tv_nsec - t0->tv_nsec) / 1000000;
}

static void
waits(void)
{
	struct timespec ts = { 0, 200000000 }, t0, zero = { 0, 0 };
	struct pollfd pfd;
	sigset_t set, empty;
	siginfo_t si;
	int p[2], sig, status;
	long ms;
	pid_t pid;

	pipe(p);
	clock_gettime(CLOCK_MONOTONIC, &t0);
	pfd.fd = p[0];
	pfd.events = POLLIN;
	CHECK(ppoll(&pfd, 1, &ts, NULL) == 0, "ppoll time-out");
	ms = ms_since(&t0);
	CHECK(ms >= 150 && ms < 2000, "ppoll waited %ld ms", ms);
	write(p[1], "x", 1);
	CHECK(ppoll(&pfd, 1, &ts, NULL) == 1 && (pfd.revents & POLLIN),
	    "ppoll ready");

	/* SIGUSR1 is blocked; pselect with an empty mask takes it. */
	signal(SIGUSR1, on_usr1);
	sigemptyset(&set);
	sigaddset(&set, SIGUSR1);
	sigprocmask(SIG_BLOCK, &set, NULL);
	kill(getpid(), SIGUSR1);
	CHECK(got_usr1 == 0, "SIGUSR1 came while blocked");
	sigemptyset(&empty);
	ts.tv_sec = 2;
	CHECK(pselect(0, NULL, NULL, NULL, &ts, &empty) == -1 &&
	    errno == EINTR && got_usr1 == 1, "pselect with a mask: got %d",
	    (int) got_usr1);

	/* sigtimedwait: a time-out, then a pending signal. */
	ts.tv_sec = 0;
	ts.tv_nsec = 100000000;
	CHECK(sigtimedwait(&set, &si, &ts) == -1 && errno == EAGAIN,
	    "sigtimedwait time-out");
	kill(getpid(), SIGUSR1);
	CHECK(sigtimedwait(&set, &si, &zero) == SIGUSR1 &&
	    si.si_signo == SIGUSR1, "sigtimedwait");
	kill(getpid(), SIGUSR1);
	CHECK(sigwaitinfo(&set, &si) == SIGUSR1, "sigwaitinfo");
	kill(getpid(), SIGUSR1);
	sig = 0;
	CHECK(sigwait(&set, &sig) == 0 && sig == SIGUSR1, "sigwait %d", sig);
	sigprocmask(SIG_UNBLOCK, &set, NULL);

	if ((pid = fork()) == 0)
		_exit(5);
	memset(&si, 0, sizeof(si));
	CHECK(wait6(P_PID, pid, &status, WEXITED, NULL, &si) == pid &&
	    WIFEXITED(status) && WEXITSTATUS(status) == 5 &&
	    si.si_signo == SIGCHLD && si.si_pid == pid &&
	    si.si_code == CLD_EXITED && si.si_status == 5, "wait6");
	if ((pid = fork()) == 0)
		_exit(6);
	CHECK(waitid(P_ALL, 0, &si, WEXITED) == 0 && si.si_pid == pid &&
	    si.si_status == 6, "waitid");

	/* A child that stops and continues: WIFCONTINUED and CLD_CONTINUED. */
	if ((pid = fork()) == 0) {
		alarm(10);
		for (;;)
			pause();
	}
	kill(pid, SIGSTOP);
	CHECK(wait6(P_PID, pid, &status, WSTOPPED, NULL, &si) == pid &&
	    WIFSTOPPED(status) && si.si_code == CLD_STOPPED &&
	    si.si_status == SIGSTOP, "wait6 WSTOPPED: status %#x", status);
	kill(pid, SIGCONT);
	CHECK(waitpid(pid, &status, WCONTINUED) == pid && WIFCONTINUED(status),
	    "waitpid WCONTINUED: status %#x", status);
	kill(pid, SIGSTOP);
	wait6(P_PID, pid, &status, WSTOPPED, NULL, &si);
	kill(pid, SIGCONT);
	CHECK(wait6(P_PID, pid, &status, WCONTINUED, NULL, &si) == pid &&
	    WIFCONTINUED(status) && si.si_code == CLD_CONTINUED &&
	    si.si_status == SIGCONT, "wait6 WCONTINUED: status %#x code %d",
	    status, si.si_code);
	kill(pid, SIGKILL);
	waitpid(pid, &status, 0);
	errno = 0;
	CHECK(wait6(P_ALL, 0, NULL, WTRAPPED | WNOHANG, NULL, NULL) == -1 &&
	    errno == ECHILD, "wait6 WTRAPPED without children");
	close(p[0]);
	close(p[1]);
}

static void
limits(void)
{
	struct rlimit rl, rl2;
	struct rusage ru;
	struct timespec res;
	time_t now;
	volatile unsigned long i, x = 0;

	CHECK(getrlimit(RLIMIT_NOFILE, &rl) == 0, "getrlimit");
	rl2 = rl;
	rl2.rlim_cur = 64;
	CHECK(setrlimit(RLIMIT_NOFILE, &rl2) == 0, "setrlimit");
	CHECK(getrlimit(RLIMIT_NOFILE, &rl2) == 0 && rl2.rlim_cur == 64,
	    "RLIMIT_NOFILE %jd", (intmax_t) rl2.rlim_cur);
	CHECK(setrlimit(RLIMIT_NOFILE, &rl) == 0, "setrlimit back");

	for (i = 0; i < 20000000; i++)
		x += i;
	CHECK(getrusage(RUSAGE_SELF, &ru) == 0 &&
	    ru.ru_utime.tv_sec + ru.ru_utime.tv_usec > 0, "getrusage");
	CHECK(clock_getres(CLOCK_MONOTONIC, &res) == 0 && res.tv_sec == 0 &&
	    res.tv_nsec > 0, "clock_getres");
	clock_gettime(CLOCK_REALTIME, &res);
	now = time(NULL);
	CHECK(now >= res.tv_sec && now <= res.tv_sec + 2, "time() gives %jd",
	    (intmax_t) now);
}

static void
files(void)
{
	struct stat st;
	char buf[8], name[32];
	int fd, fd2, status;
	pid_t pid;
	void *p;

	fd = open("/tmp/calls.lock", O_RDWR | O_CREAT | O_TRUNC, 0600);
	CHECK(flock(fd, LOCK_EX) == 0, "flock");
	if ((pid = fork()) == 0) {
		fd2 = open("/tmp/calls.lock", O_RDWR);
		_exit(flock(fd2, LOCK_EX | LOCK_NB) == -1 &&
		    errno == EWOULDBLOCK ? 0 : 1);
	}
	waitpid(pid, &status, 0);
	CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0,
	    "flock LOCK_NB of a locked file");
	CHECK(flock(fd, LOCK_UN) == 0, "flock LOCK_UN");
	/* pw(8) locks the user database open only for reading. */
	fd2 = open("/tmp/calls.lock", O_RDONLY);
	CHECK(fd2 >= 0 && flock(fd2, LOCK_EX | LOCK_NB) == 0 &&
	    flock(fd2, LOCK_UN) == 0, "flock LOCK_EX of a descriptor open "
	    "for reading");
	close(fd2);

	CHECK(posix_fallocate(fd, 0, 10000) == 0 && fstat(fd, &st) == 0 &&
	    st.st_size == 10000, "posix_fallocate");
	close(fd);
	unlink("/tmp/calls.lock");

	unlink("/tmp/calls.fifo");
	CHECK(mkfifo("/tmp/calls.fifo", 0600) == 0 &&
	    stat("/tmp/calls.fifo", &st) == 0 && S_ISFIFO(st.st_mode),
	    "mkfifo");
	unlink("/tmp/calls.fifo");

	fd = dup2(0, 40);
	dup2(0, 41);
	dup2(0, 50);
	CHECK(close_range(41, 50, CLOSE_RANGE_CLOEXEC) == 0 &&
	    fcntl(41, F_GETFD) == FD_CLOEXEC, "close_range CLOEXEC");
	closefrom(40);
	CHECK(fcntl(40, F_GETFD) == -1 && fcntl(50, F_GETFD) == -1,
	    "closefrom");

	fd = shm_open(SHM_ANON, O_RDWR, 0600);
	CHECK(fd >= 0 && ftruncate(fd, 8192) == 0, "shm_open SHM_ANON");
	p = mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	CHECK(p != MAP_FAILED, "mmap of the shm object");
	if (p != MAP_FAILED) {
		memcpy(p, "shm", 3);
		CHECK(pread(fd, buf, 3, 0) == 3 && memcmp(buf, "shm", 3) == 0,
		    "data of the shm object");
		CHECK(msync(p, 8192, MS_SYNC) == 0, "msync");
		CHECK(mlock(p, 8192) == 0 && munlock(p, 8192) == 0, "mlock");
		munmap(p, 8192);
	}
	close(fd);

	snprintf(name, sizeof(name), "/calls.%d", (int) getpid());
	fd = shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0600);
	CHECK(fd >= 0, "shm_open %s", name);
	fd2 = shm_open(name, O_RDWR, 0);
	CHECK(fd2 >= 0, "shm_open again");
	CHECK(shm_unlink(name) == 0 && shm_open(name, O_RDWR, 0) == -1 &&
	    errno == ENOENT, "shm_unlink");
	close(fd);
	close(fd2);

	fd = memfd_create("calls", MFD_CLOEXEC);
	CHECK(fd >= 0 && fcntl(fd, F_GETFD) == FD_CLOEXEC &&
	    write(fd, "abc", 3) == 3, "memfd_create");
	close(fd);
}

static void
fdflags(void)
{
	char c;
	int sv[2], on = 1, off = 0;

	socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
	CHECK(ioctl(sv[0], FIONBIO, &on) == 0 &&
	    (fcntl(sv[0], F_GETFL) & O_NONBLOCK), "FIONBIO on");
	CHECK(read(sv[0], &c, 1) == -1 && errno == EAGAIN,
	    "read of a FIONBIO socket");
	CHECK(ioctl(sv[0], FIONBIO, &off) == 0 &&
	    !(fcntl(sv[0], F_GETFL) & O_NONBLOCK), "FIONBIO off");
	CHECK(ioctl(sv[0], FIOASYNC, &off) == 0, "FIOASYNC off");
	CHECK(ioctl(sv[0], FIOCLEX) == 0 && fcntl(sv[0], F_GETFD) == FD_CLOEXEC,
	    "FIOCLEX");
	CHECK(ioctl(sv[0], FIONCLEX) == 0 && fcntl(sv[0], F_GETFD) == 0,
	    "FIONCLEX");
	close(sv[0]);
	close(sv[1]);
}

/* A wait in one process that a different process ends: the shim gives
 * the waits on shared objects a time slice (sys_thr.c). A process-shared
 * mutex of libthr needs UMTX_OP_SHM, which waits for the shared kernel
 * wait (docs/freebsd-compat.md).
 */
static void
pshared(void)
{
	struct shm {
		sem_t sem;
		volatile int value;
	} *p;
	struct timespec t0;
	int status;
	pid_t pid;

	p = mmap(NULL, sizeof(*p), PROT_READ | PROT_WRITE,
	    MAP_SHARED | MAP_ANON, -1, 0);
	CHECK(p != MAP_FAILED, "mmap MAP_SHARED|MAP_ANON");
	if (p == MAP_FAILED)
		return;
	CHECK(sem_init(&p->sem, 1, 0) == 0, "sem_init pshared");
	if ((pid = fork()) == 0) {
		alarm(10);
		if (sem_wait(&p->sem) != 0)
			_exit(1);
		_exit(p->value == 1 ? 0 : 2);
	}
	clock_gettime(CLOCK_MONOTONIC, &t0);
	usleep(100000);
	p->value = 1;
	sem_post(&p->sem);
	waitpid(pid, &status, 0);
	CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0,
	    "the child got the shared semaphore (status %#x)", status);
	CHECK(ms_since(&t0) < 2000, "the shared wait took %ld ms",
	    ms_since(&t0));
	sem_destroy(&p->sem);
	munmap(p, sizeof(*p));
}

static void
evfd(void)
{
	eventfd_t v;
	int fd;

	fd = eventfd(1, EFD_NONBLOCK | EFD_CLOEXEC);
	CHECK(fd >= 0 && fcntl(fd, F_GETFD) == FD_CLOEXEC, "eventfd");
	CHECK(eventfd_write(fd, 4) == 0 && eventfd_read(fd, &v) == 0 && v == 5,
	    "eventfd counter %ju", (uintmax_t) v);
	CHECK(eventfd_read(fd, &v) == -1 && errno == EAGAIN,
	    "eventfd EAGAIN");
	close(fd);
}

extern char **environ;

static void
dirs(void)
{
	char buf[1024], guest[32];
	size_t len = sizeof(guest);
	DIR *d;
	int fd, n = 0;

	CHECK(chdir("/compat/freebsd/usr/lib") == 0, "chdir");
	/* /compat/freebsd is the root of a FreeBSD program for getcwd. */
	CHECK(getcwd(buf, sizeof(buf)) != NULL && strcmp(buf, "/usr/lib") == 0,
	    "getcwd in /compat/freebsd/usr/lib: %s (errno %d)", buf, errno);
	CHECK(chdir("/") == 0 && getcwd(buf, sizeof(buf)) != NULL &&
	    strcmp(buf, "/") == 0, "getcwd in /: %s", buf);

	fd = open("/tmp", O_RDONLY | O_DIRECTORY);
	d = fd >= 0 ? fdopendir(fd) : NULL;
	CHECK(d != NULL, "fdopendir: errno %d", errno);
	if (d != NULL) {
		while (readdir(d) != NULL)
			n++;
		closedir(d);
	}
	CHECK(n >= 2, "readdir after fdopendir: %d entries", n);

	CHECK(sysctlbyname("kern.vm_guest", guest, &len, NULL, 0) == 0 &&
	    len > 1, "sysctl kern.vm_guest: errno %d", errno);
}

/* The FreeBSD sh by a path that is not in /compat/freebsd. */
#define SH_OUTSIDE	"/usr/compat/freebsd/bin/sh"

static void
spawn_ifaddrs(void)
{
	char *argv[] = { "/bin/sh", "-c", "exit 7", NULL };
	struct ifaddrs *ifa, *i;
	int status, r, lo = 0;
	pid_t pid;

	r = posix_spawn(&pid, argv[0], NULL, NULL, argv, environ);
	CHECK(r == 0 && waitpid(pid, &status, 0) == pid &&
	    WIFEXITED(status) && WEXITSTATUS(status) == 7, "posix_spawn %d", r);

	/* The child of posix_spawn has a stack of one page: the execve of an
	 * absolute path outside /compat/freebsd, which the shim looks up
	 * there first, needs more stack (the child stopped with SIGSEGV).
	 */
	status = 0;
	r = posix_spawn(&pid, SH_OUTSIDE, NULL, NULL, argv, environ);
	CHECK(r == 0 && waitpid(pid, &status, 0) == pid &&
	    WIFEXITED(status) && WEXITSTATUS(status) == 7,
	    "posix_spawn of " SH_OUTSIDE ": status %#x", status);

	CHECK(getifaddrs(&ifa) == 0, "getifaddrs");
	for (i = ifa; i != NULL; i = i->ifa_next)
		if (strcmp(i->ifa_name, "lo0") == 0 && i->ifa_addr != NULL &&
		    i->ifa_addr->sa_family == AF_INET)
			lo++;
	CHECK(lo == 1, "getifaddrs: %d IPv4 addresses of lo0", lo);
	freeifaddrs(ifa);
}

static volatile sig_atomic_t got_value;
static volatile int got_code;

static void
on_queued(int sig, siginfo_t *si, void *ctx)
{
	(void) sig;
	(void) ctx;
	got_code = si->si_code;
	got_value = si->si_value.sival_int;
}

static void
queued(void)
{
	struct sigaction sa;
	union sigval v;

	memset(&sa, 0, sizeof(sa));
	sa.sa_sigaction = on_queued;
	sa.sa_flags = SA_SIGINFO;
	sigaction(SIGUSR2, &sa, NULL);

	v.sival_int = 4711;
	got_value = 0;
	CHECK(sigqueue(getpid(), SIGUSR2, v) == 0, "sigqueue");
	CHECK(got_value == 4711 && got_code == SI_QUEUE,
	    "sigqueue: value %d code %d", (int) got_value, got_code);
}

static void
timers(void)
{
	struct itimerval it, old;
	struct timespec ts, rm, t0;
	struct sigaction sa;
	char c;
	int fd[2];

	/* alarm(2) of main() armed ITIMER_REAL. */
	memset(&it, 0x5a, sizeof(it));
	CHECK(getitimer(ITIMER_REAL, &it) == 0 && it.it_value.tv_sec > 0 &&
	    it.it_value.tv_usec >= 0 && it.it_value.tv_usec < 1000000 &&
	    it.it_interval.tv_sec == 0 && it.it_interval.tv_usec == 0,
	    "getitimer: %ld s %ld us", (long) it.it_value.tv_sec,
	    (long) it.it_value.tv_usec);
	memset(&it, 0, sizeof(it));
	it.it_value.tv_sec = 4;
	it.it_value.tv_usec = 250000;
	memset(&old, 0x5a, sizeof(old));
	setitimer(ITIMER_REAL, &it, NULL);
	CHECK(setitimer(ITIMER_REAL, &it, &old) == 0 &&
	    old.it_value.tv_sec >= 3 && old.it_value.tv_sec <= 4 &&
	    old.it_value.tv_usec >= 0 && old.it_value.tv_usec < 1000000,
	    "setitimer old value: %ld s %ld us", (long) old.it_value.tv_sec,
	    (long) old.it_value.tv_usec);
	memset(&it, 0, sizeof(it));
	setitimer(ITIMER_REAL, &it, NULL);

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_usr1;
	sigaction(SIGALRM, &sa, NULL);
	it.it_value.tv_usec = 200000;
	setitimer(ITIMER_REAL, &it, NULL);
	ts.tv_sec = 3;
	ts.tv_nsec = 0;
	memset(&rm, 0, sizeof(rm));
	CHECK(nanosleep(&ts, &rm) == -1 && errno == EINTR &&
	    rm.tv_sec >= 2 && rm.tv_sec <= 3,
	    "nanosleep remaining time after a signal: %ld s", (long) rm.tv_sec);
	signal(SIGALRM, SIG_DFL);

	clock_gettime(CLOCK_MONOTONIC, &t0);
	clock_gettime(CLOCK_REALTIME, &ts);
	ts.tv_nsec += 300000000;
	if (ts.tv_nsec >= 1000000000) {
		ts.tv_sec++;
		ts.tv_nsec -= 1000000000;
	}
	CHECK(clock_nanosleep(CLOCK_REALTIME, TIMER_ABSTIME, &ts, NULL) == 0 &&
	    ms_since(&t0) >= 250 && ms_since(&t0) < 2000,
	    "clock_nanosleep with TIMER_ABSTIME: %ld ms", ms_since(&t0));

	errno = 0;
	CHECK(dup2(1, -1) == -1 && errno == EBADF, "dup2 to -1");
	errno = 0;
	CHECK(pipe2(fd, O_ASYNC) == -1 && errno == EINVAL, "pipe2 O_ASYNC");
	CHECK(socketpair(AF_UNIX, SOCK_DGRAM, 0, fd) == 0 &&
	    send(fd[0], "d", 1, 0) == 1 && recv(fd[1], &c, 1, 0) == 1 &&
	    c == 'd', "socketpair of datagram sockets");
	close(fd[0]);
	close(fd[1]);
	alarm(60);

	CHECK(setpriority(PRIO_PROCESS, 0, 3) == 0 &&
	    getpriority(PRIO_PROCESS, 0) == 3, "setpriority and getpriority");
	CHECK(setpriority(PRIO_PROCESS, 0, 99) == 0 &&
	    getpriority(PRIO_PROCESS, 0) == 20,
	    "setpriority out of the range: %d", getpriority(PRIO_PROCESS, 0));
}

static sigjmp_buf segv_jump;

static void
on_segv(int sig)
{
	(void) sig;
	siglongjmp(segv_jump, 1);
}

static void
faults(void)
{
	char *bad = (char *) -1;
	pid_t pid;
	int status;

	errno = 0;
	CHECK(mkdir(bad, 0755) == -1 && errno == EFAULT, "mkdir of a bad path");
	errno = 0;
	CHECK(getitimer(ITIMER_REAL, (void *) bad) == -1 && errno == EFAULT,
	    "getitimer to a bad address");
	errno = 0;
	CHECK(gettimeofday((void *) 16, NULL) == -1 && errno == EFAULT,
	    "gettimeofday to a bad address");

	/* A deep call of the C library (dprintf) leaves the stack of its
	 * write(2) below the stack of a later call with large buffers
	 * (sendfile): the fault in the later call must find its own frame.
	 */
	{
		struct sf_hdtr h = { (void *) bad, 1, NULL, 0 };
		int nul = open("/dev/null", O_WRONLY), sv[2], f;

		dprintf(nul, "%s %d %f\n", "deep", 1, 2.0);
		socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
		f = open("/etc/passwd", O_RDONLY);
		errno = 0;
		CHECK(sendfile(f, sv[0], 0, 0, &h, NULL, 0) == -1 &&
		    errno == EFAULT, "sendfile with bad headers");
		close(f);
		close(sv[0]);
		close(sv[1]);
		close(nul);
	}

	signal(SIGSEGV, on_segv);
	if (sigsetjmp(segv_jump, 1) == 0) {
		*(volatile int *) 16 = 1;
		CHECK(0, "no SIGSEGV for a write to address 16");
	}
	errno = 0;
	CHECK(mkdir(bad, 0755) == -1 && errno == EFAULT,
	    "mkdir of a bad path with a SIGSEGV handler");
	signal(SIGSEGV, SIG_IGN);
	kill(getpid(), SIGSEGV);
	signal(SIGSEGV, SIG_DFL);

	if ((pid = fork()) == 0) {
		struct rlimit rl = { 0, 0 };

		setrlimit(RLIMIT_CORE, &rl);
		*(volatile int *) 16 = 1;
		_exit(0);
	}
	CHECK(waitpid(pid, &status, 0) == pid && WIFSIGNALED(status) &&
	    WTERMSIG(status) == SIGSEGV,
	    "the default action of SIGSEGV: status %#x", status);
}

static void
mounts(void)
{
	struct statfs *mi;
	char old[256], name[256];
	int n, i, root = 0;

	n = getfsstat(NULL, 0, MNT_NOWAIT);
	CHECK(n > 0, "getfsstat count: %d", n);
	n = getmntinfo(&mi, MNT_NOWAIT);
	for (i = 0; i < n; i++)
		if (strcmp(mi[i].f_mntonname, "/") == 0 && mi[i].f_blocks > 0)
			root = 1;
	CHECK(n > 0 && root, "getmntinfo: %d entries, root %d", n, root);
	errno = 0;
	CHECK(getfsstat(NULL, 0, 0) == -1 && errno == EINVAL,
	    "getfsstat with a bad mode");

	CHECK(getdomainname(old, sizeof(old)) == 0, "getdomainname");
	CHECK(setdomainname("fbsd.test", 9) == 0 &&
	    getdomainname(name, sizeof(name)) == 0 &&
	    strcmp(name, "fbsd.test") == 0, "setdomainname");
	setdomainname(old, strlen(old));
}

static void
send_file(void)
{
	struct iovec hd = { "head:", 5 }, tl = { ":tail", 5 };
	struct sf_hdtr h = { &hd, 1, &tl, 1 };
	char buf[64];
	off_t sent = -1;
	int fd, sv[2], s;
	ssize_t n;

	fd = open("/tmp/fbsd_sendfile", O_RDWR | O_CREAT | O_TRUNC, 0600);
	write(fd, "0123456789", 10);
	socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
	CHECK(sendfile(fd, sv[0], 2, 5, &h, &sent, 0) == 0 && sent == 15,
	    "sendfile: sbytes %jd", (intmax_t) sent);
	n = read(sv[1], buf, sizeof(buf) - 1);
	buf[n > 0 ? n : 0] = '\0';
	CHECK(n == 15 && strcmp(buf, "head:23456:tail") == 0,
	    "sendfile data: \"%s\"", buf);
	CHECK(lseek(fd, 0, SEEK_CUR) == 10, "sendfile moved the file offset");
	s = socket(AF_INET, SOCK_STREAM, 0);
	errno = 0;
	CHECK(sendfile(fd, s, 0, 0, NULL, NULL, 0) == -1 && errno == ENOTCONN,
	    "sendfile to a socket that is not connected");
	close(s);
	close(sv[0]);
	close(sv[1]);
	close(fd);
	unlink("/tmp/fbsd_sendfile");
}

static void
locales(void)
{
	char latin[] = "\xe9", utf8[8], *in, *out;
	size_t inleft, outleft;
	wchar_t wc = 0;
	iconv_t cd;

	CHECK(setlocale(LC_ALL, "en_US.UTF-8") != NULL &&
	    mbtowc(&wc, "\xc3\xa9", 2) == 2 && wc == 0xe9 &&
	    MB_CUR_MAX == 4, "the locale en_US.UTF-8: wc %#x",
	    (unsigned int) wc);
	CHECK(setlocale(LC_CTYPE, "C.UTF-8") != NULL, "the locale C.UTF-8");
	setlocale(LC_ALL, "C");

	/* iconv(3) loads its conversion modules from /usr/lib/i18n and its
	 * tables from /usr/share/i18n: GLib could not convert ("can't load
	 * iconv conversion") when the FreeBSD files had neither. A static
	 * program cannot load the modules, also on FreeBSD.
	 */
	if (&_DYNAMIC == NULL)
		return;
	cd = iconv_open("UTF-8", "ISO-8859-1");
	CHECK(cd != (iconv_t) -1, "iconv_open from ISO-8859-1 to UTF-8");
	if (cd != (iconv_t) -1) {
		in = latin;
		inleft = 1;
		out = utf8;
		outleft = sizeof(utf8);
		CHECK(iconv(cd, &in, &inleft, &out, &outleft) == 0 &&
		    outleft == sizeof(utf8) - 2 && memcmp(utf8, "\xc3\xa9",
		    2) == 0, "iconv of an e with an acute accent");
		iconv_close(cd);
	}
}

static void
errors(void)
{
	struct timespec ts = { -1, 0 }, rm = { -1, -1 };
	struct pollfd pfd;
	gid_t groups[1023];
	int fd, p[2], sv[2];

	fd = open("/etc/passwd", O_RDONLY);
	errno = 0;
	CHECK(dup2(-1, fd) == -1 && errno == EBADF && fcntl(fd, F_GETFD) == 0,
	    "dup2 of a bad descriptor keeps the target open");
	errno = 0;
	CHECK(dup3(fd, -1, O_CLOEXEC) == -1 && errno == EBADF, "dup3 EBADF");
	CHECK(dup3(fd, 100, O_CLOEXEC) == 100 &&
	    fcntl(100, F_GETFD) == FD_CLOEXEC, "dup3 with O_CLOEXEC");
	close(100);
	errno = 0;
	CHECK(ftruncate(fd, 1) == -1 && errno == EINVAL,
	    "ftruncate of a read-only descriptor: errno %d", errno);
	close(fd);
	errno = 0;
	CHECK(truncate("/etc", 1) == -1 && errno == EISDIR,
	    "truncate of a directory: errno %d", errno);
	pipe(p);
	errno = 0;
	CHECK(fsync(p[0]) == -1 && errno == EINVAL, "fsync of a pipe");
	pfd.fd = p[0];
	pfd.events = POLLIN;
	errno = 0;
	CHECK(poll(&pfd, 1, -2) == -1 && errno == EINVAL, "poll with -2");
	close(p[0]);
	close(p[1]);
	errno = 0;
	CHECK(socketpair(AF_INET, SOCK_STREAM, 0, sv) == -1 &&
	    errno == EOPNOTSUPP, "socketpair(AF_INET): errno %d", errno);
	fd = open("/", O_RDONLY);
	close(fd);
	errno = 0;
	CHECK(socketpair(AF_UNIX, SOCK_DGRAM, 0, NULL) == -1 &&
	    errno == EFAULT && (p[0] = open("/", O_RDONLY)) == fd,
	    "socketpair with a NULL array makes no sockets");
	close(p[0]);
	CHECK(nanosleep(&ts, NULL) == 0, "nanosleep with a negative time");
	ts.tv_sec = 0;
	CHECK(nanosleep(&ts, &rm) == 0 && rm.tv_sec == -1 && rm.tv_nsec == -1,
	    "nanosleep writes the remaining time only after a signal");
	CHECK(getgroups(1023, groups) >= 0, "getgroups(1023)");
}

static void
compat_links(void)
{
	char cwd[PATH_MAX], here[PATH_MAX];
	int fd;

	/* /compat/freebsd/usr/share/mxh-link -> /usr/share/mxh-dir, a
	 * directory that is only in /compat/freebsd.
	 */
	system("rm -rf /compat/freebsd/usr/share/mxh-dir "
	    "/compat/freebsd/usr/share/mxh-link");
	CHECK(mkdir("/compat/freebsd/usr/share/mxh-dir", 0755) == 0 &&
	    symlink("/usr/share/mxh-dir", "/compat/freebsd/usr/share/mxh-link")
	    == 0 && (fd = open("/compat/freebsd/usr/share/mxh-dir/f",
	    O_CREAT | O_WRONLY, 0644)) >= 0 && close(fd) == 0,
	    "make the absolute link in /compat/freebsd");
	CHECK((fd = open("/usr/share/mxh-link/f", O_RDONLY)) >= 0,
	    "open through an absolute link in /compat/freebsd");
	close(fd);
	CHECK(access("/usr/share/mxh-link", F_OK) == 0,
	    "an absolute link in /compat/freebsd as the last component");
	getcwd(here, sizeof(here));
	CHECK(chdir("/usr/share/mxh-link") == 0 &&
	    getcwd(cwd, sizeof(cwd)) != NULL &&
	    strcmp(cwd, "/usr/share/mxh-dir") == 0 &&
	    access("f", F_OK) == 0, "chdir into /compat/freebsd: cwd %s", cwd);
	chdir(here);
	system("rm -rf /compat/freebsd/usr/share/mxh-dir "
	    "/compat/freebsd/usr/share/mxh-link");
}

static void
sysv_shm(void)
{
	struct shmid_ds ds;
	char name[64];
	int id, status;
	char *p;
	pid_t pid;

	id = shmget(IPC_PRIVATE, 8192, IPC_CREAT | 0600);
	CHECK(id >= 0, "shmget");
	if (id < 0)
		return;
	p = shmat(id, NULL, 0);
	CHECK(p != (char *) -1, "shmat");
	if (p == (char *) -1)
		return;
	strcpy(p, "parent");
	if ((pid = fork()) == 0) {
		char *c = shmat(id, NULL, 0);

		if (c == (char *) -1 || strcmp(c, "parent") != 0)
			_exit(1);
		strcpy(c, "child");
		_exit(0);
	}
	CHECK(waitpid(pid, &status, 0) == pid && status == 0 &&
	    strcmp(p, "child") == 0, "shared memory between two processes");
	memset(&ds, 0, sizeof(ds));
	CHECK(shmctl(id, IPC_STAT, &ds) == 0 && ds.shm_segsz == 8192 &&
	    ds.shm_perm.cuid == getuid() && ds.shm_perm.uid == getuid() &&
	    (ds.shm_perm.mode & 0777) == 0600 && ds.shm_nattch >= 1 &&
	    ds.shm_cpid == getpid(), "shmctl IPC_STAT: size %zu mode %o",
	    ds.shm_segsz, (unsigned int) ds.shm_perm.mode);
	CHECK(shmdt(p) == 0 && shmctl(id, IPC_RMID, NULL) == 0,
	    "shmdt and IPC_RMID");

	errno = 0;
	CHECK(revoke("/etc/passwd") == -1 && errno == EINVAL,
	    "revoke of a file that is not a device");
	CHECK(revoke("/dev/null") == 0, "revoke of /dev/null");
	CHECK(setlogin("mxhuser") == 0 && getlogin_r(name, sizeof(name)) == 0 &&
	    strcmp(name, "mxhuser") == 0, "setlogin and getlogin");
}

static void
reaper(void)
{
	struct procctl_reaper_status rs;
	struct procctl_reaper_kill rk;
	int status, n, fds[2];
	pid_t child, grand = 0, w;
	char c;

	CHECK(procctl(P_PID, getpid(), PROC_REAP_STATUS, &rs) == 0 &&
	    !(rs.rs_flags & REAPER_STATUS_OWNED) &&
	    (rs.rs_flags & REAPER_STATUS_REALINIT) && rs.rs_reaper == 1,
	    "PROC_REAP_STATUS before: flags %#x reaper %d", rs.rs_flags,
	    (int) rs.rs_reaper);
	CHECK(procctl(P_PID, getpid(), PROC_REAP_ACQUIRE, NULL) == 0,
	    "PROC_REAP_ACQUIRE");
	CHECK(procctl(P_PID, getpid(), PROC_REAP_ACQUIRE, NULL) == -1 &&
	    errno == EBUSY, "PROC_REAP_ACQUIRE twice");

	/* A child that waitpid returned is not a child any more, also while
	 * VFS still ends it and its slot in PM is in use.
	 */
	for (n = 0; n < 200; n++) {
		if ((child = fork()) == 0)
			_exit(0);
		if (child < 0 || waitpid(child, &status, 0) != child)
			break;
		if (procctl(P_PID, 0, PROC_REAP_STATUS, &rs) != 0 ||
		    rs.rs_children != 0)
			break;
	}
	CHECK(n == 200, "PROC_REAP_STATUS after waitpid %d: children %u", n,
	    rs.rs_children);

	/* A child starts two grandchildren that wait, and exits: the
	 * grandchildren are orphans, and this process is their parent.
	 */
	if (pipe(fds) != 0) {
		CHECK(0, "pipe");
		return;
	}
	if ((child = fork()) == 0) {
		for (n = 0; n < 2; n++)
			if (fork() == 0) {
				/* Without a reaper, the grandchild must not
				 * keep the output open for long.
				 */
				close(fds[0]);
				dup2(open("/dev/null", O_WRONLY), 1);
				dup2(1, 2);
				alarm(10);
				write(fds[1], "g", 1);
				pause();
				_exit(0);
			}
		_exit(0);
	}
	close(fds[1]);
	CHECK(waitpid(child, &status, 0) == child, "waitpid of the child");
	for (n = 0; n < 2 && read(fds[0], &c, 1) == 1; n++)
		;
	close(fds[0]);

	CHECK(procctl(P_PID, 0, PROC_REAP_STATUS, &rs) == 0 &&
	    (rs.rs_flags & REAPER_STATUS_OWNED) &&
	    !(rs.rs_flags & REAPER_STATUS_REALINIT) &&
	    rs.rs_children == 2 && rs.rs_descendants == 2 &&
	    rs.rs_reaper == getpid() && rs.rs_pid > 0,
	    "PROC_REAP_STATUS: flags %#x children %u descendants %u "
	    "reaper %d pid %d", rs.rs_flags, rs.rs_children,
	    rs.rs_descendants, (int) rs.rs_reaper, (int) rs.rs_pid);

	memset(&rk, 0, sizeof(rk));
	rk.rk_sig = SIGTERM;
	CHECK(procctl(P_PID, 0, PROC_REAP_KILL, &rk) == 0 &&
	    rk.rk_killed == 2 && rk.rk_fpid == -1,
	    "PROC_REAP_KILL: killed %u fpid %d", rk.rk_killed,
	    (int) rk.rk_fpid);
	for (n = 0; n < 2; n++) {
		w = waitpid(-1, &status, 0);
		CHECK(w > 0 && WIFSIGNALED(status) &&
		    WTERMSIG(status) == SIGTERM,
		    "waitpid of an orphan: %d status %#x", (int) w, status);
		if (w > 0)
			grand = w;
	}
	CHECK(grand != 0 && waitpid(-1, &status, WNOHANG) == -1 &&
	    errno == ECHILD, "an orphan is left");

	CHECK(procctl(P_PID, 0, PROC_REAP_RELEASE, NULL) == 0,
	    "PROC_REAP_RELEASE");
	CHECK(procctl(P_PID, 0, PROC_REAP_RELEASE, NULL) == -1 &&
	    errno == EINVAL, "PROC_REAP_RELEASE twice");
}

/*
 * The aligned region of 2 MiB that holds the shim (FBSD_SHIM_BASE and
 * FBSD_SHIM_SIZE in <minix/com.h>). The kernel takes a SYSCALL from that
 * region as a MINIX call, which keeps only some registers. A library that
 * VM mapped into the free part of the region thus lost %r12 to %r15 in its
 * system calls (openbox stopped in its start).
 */
#define SHIM_REGION		0x7EFFFE000000UL
#define SHIM_REGION_SIZE	(2UL << 20)

static void
shim_region(void)
{
	/* mov $SYS_getpid, %eax; syscall; ret */
	static const unsigned char stub[] = {
		0xb8, 20, 0, 0, 0, 0x0f, 0x05, 0xc3
	};
	char *hint = (char *) SHIM_REGION + SHIM_REGION_SIZE / 2;
	long r, r12, r13, r14, r15;
	int status = 0;
	pid_t pid;
	char *p;

	p = mmap(hint, 4096, PROT_READ | PROT_WRITE | PROT_EXEC,
	    MAP_ANON | MAP_PRIVATE, -1, 0);
	CHECK(p != MAP_FAILED, "mmap of a page for a system call");
	if (p == MAP_FAILED)
		return;
	CHECK((unsigned long) p - SHIM_REGION >= SHIM_REGION_SIZE,
	    "mmap with an address in the region of the shim gives %p", p);

	/* The call runs in a child: with lost registers the program can
	 * stop.
	 */
	memcpy(p, stub, sizeof(stub));
	fflush(stdout);
	if ((pid = fork()) == 0) {
		__asm__ volatile(
		    "movq $0x1212, %%r12\n\t"
		    "movq $0x1313, %%r13\n\t"
		    "movq $0x1414, %%r14\n\t"
		    "movq $0x1515, %%r15\n\t"
		    "call *%5\n\t"
		    "movq %%r12, %1\n\t"
		    "movq %%r13, %2\n\t"
		    "movq %%r14, %3\n\t"
		    "movq %%r15, %4"
		    : "=a" (r), "=m" (r12), "=m" (r13), "=m" (r14),
		      "=m" (r15)
		    : "b" (p)
		    : "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "r11",
		      "r12", "r13", "r14", "r15", "memory", "cc");
		_exit(r == getpid() && r12 == 0x1212 && r13 == 0x1313 &&
		    r14 == 0x1414 && r15 == 0x1515 ? 0 : 1);
	}
	CHECK(pid > 0 && waitpid(pid, &status, 0) == pid &&
	    WIFEXITED(status) && WEXITSTATUS(status) == 0,
	    "a system call from %p keeps %%r12 to %%r15 (status %#x)", p,
	    status);
	munmap(p, 4096);

	/* In a child also: if they work, the shim is gone. */
	if ((pid = fork()) == 0) {
		r = mmap(hint, 4096, PROT_READ, MAP_ANON | MAP_PRIVATE |
		    MAP_FIXED, -1, 0) == MAP_FAILED && errno == EINVAL;
		r = r && munmap((void *) SHIM_REGION, 4096) == -1 &&
		    errno == EINVAL;
		_exit(r ? 0 : 1);
	}
	CHECK(pid > 0 && waitpid(pid, &status, 0) == pid &&
	    WIFEXITED(status) && WEXITSTATUS(status) == 0,
	    "MAP_FIXED and munmap in the region of the shim give EINVAL "
	    "(status %#x)", status);
}

/*
 * A process descriptor is readable only after the child exits. Qt starts
 * its children with pdfork, polls the descriptor, and then calls wait4
 * without WNOHANG: a descriptor that was always readable (one of
 * /dev/null) made lxqt-session wait for openbox to exit.
 */
static void
procdesc(void)
{
	struct pollfd pfd;
	int fd, status, n;
	pid_t pid, child;

	child = pdfork(&fd, 0);
	if (child == 0) {
		usleep(1500 * 1000);
		_exit(7);
	}
	CHECK(child > 0, "pdfork");
	if (child < 0)
		return;
	CHECK(pdgetpid(fd, &pid) == 0 && pid == child, "pdgetpid");

	pfd.fd = fd;
	pfd.events = POLLIN;
	pfd.revents = 0;
	n = poll(&pfd, 1, 300);
	CHECK(n == 0, "poll of the descriptor of a child that runs gives %d "
	    "(revents %#x)", n, pfd.revents);
	n = poll(&pfd, 1, 10000);
	CHECK(n == 1 && (pfd.revents & (POLLIN | POLLHUP)),
	    "poll of the descriptor of a child that exited gives %d", n);
	CHECK(waitpid(child, &status, WNOHANG) == child &&
	    WIFEXITED(status) && WEXITSTATUS(status) == 7,
	    "wait for the child of pdfork");
	close(fd);
}

/*
 * The library directories (/lib, /usr/lib, /libexec, /usr/local/lib) come
 * only from /compat/freebsd: the dynamic linker loaded libffi.so.8 of
 * MINIX when the FreeBSD file was missing. New files go to a directory of
 * /compat/freebsd if it has the directory: dbus-uuidgen could not make
 * /var/lib/dbus/machine-id.
 */
#define CREATE_DIR	"/fbsd_calls_create"
#define CREATE_FILE	CREATE_DIR "/fbsd_calls_new"
#define CREATE_FILE2	CREATE_DIR "/fbsd_calls_new2"
#define CREATE_SUBDIR	CREATE_DIR "/fbsd_calls_dir"
#define IN_COMPAT(p)	"/compat/freebsd" p

/*
 * The calls of sched(3): Qt reads the priority range of a policy for the
 * priorities of its threads. The shim had no system calls 327 to 334.
 */
static void
sched_calls(void)
{
	struct sched_param sp = { 0 };
	struct timespec ts = { 1, 1 };

	CHECK(sched_get_priority_min(SCHED_OTHER) == -20 &&
	    sched_get_priority_max(SCHED_OTHER) == 20 &&
	    sched_get_priority_min(SCHED_FIFO) == 0 &&
	    sched_get_priority_max(SCHED_RR) == 31,
	    "sched_get_priority_min and max");
	CHECK(sched_get_priority_max(99) == -1 && errno == EINVAL,
	    "sched_get_priority_max of a bad policy");
	CHECK(sched_getscheduler(0) == SCHED_OTHER, "sched_getscheduler");
	sp.sched_priority = 5;
	CHECK(sched_getparam(0, &sp) == 0 && sp.sched_priority == 0,
	    "sched_getparam");
	CHECK(sched_setscheduler(0, SCHED_OTHER, &sp) == 0,
	    "sched_setscheduler SCHED_OTHER");
	sp.sched_priority = 1;
	CHECK(sched_setscheduler(0, SCHED_FIFO, &sp) == -1 && errno == EPERM,
	    "sched_setscheduler SCHED_FIFO");
	CHECK(sched_rr_get_interval(0, &ts) == 0 && ts.tv_sec == 0 &&
	    ts.tv_nsec > 0, "sched_rr_get_interval");
}

/*
 * pkg -r opens the root directory and makes its files with mkdirat(2),
 * openat(2) and renameat(2) from that descriptor, with relative paths.
 * Such a path is an absolute path: the new file goes to /compat/freebsd as
 * for an absolute path. The shim made it in the directory of MINIX, which
 * does not exist: the bootstrap of FreeBSD pkg failed with "Failed to
 * create temporary directory". pkg then sets the times and the owner of
 * the new file: utimensat(2) and fchownat(2) looked only in the directory
 * of MINIX, also for an absolute path.
 */
static void
root_relative(void)
{
	struct timespec ts[2];
	struct stat st;
	int fd, root;

	root = open("/", O_RDONLY | O_DIRECTORY);
	CHECK(root >= 0, "open /");
	if (root < 0)
		return;
	CHECK(mkdirat(root, CREATE_SUBDIR + 1, 0755) == 0 &&
	    stat(IN_COMPAT(CREATE_SUBDIR), &st) == 0 && S_ISDIR(st.st_mode),
	    "mkdirat from / makes " IN_COMPAT(CREATE_SUBDIR));
	fd = openat(root, CREATE_FILE + 1, O_WRONLY | O_CREAT | O_EXCL, 0644);
	CHECK(fd >= 0 && stat(IN_COMPAT(CREATE_FILE), &st) == 0,
	    "openat O_CREAT from / makes " IN_COMPAT(CREATE_FILE));
	if (fd >= 0)
		close(fd);
	ts[0].tv_sec = ts[1].tv_sec = 1000000000;
	ts[0].tv_nsec = ts[1].tv_nsec = 0;
	CHECK(utimensat(root, CREATE_FILE + 1, ts, 0) == 0 &&
	    stat(IN_COMPAT(CREATE_FILE), &st) == 0 &&
	    st.st_mtime == 1000000000,
	    "utimensat from / sets the time of " IN_COMPAT(CREATE_FILE));
	ts[1].tv_sec = 1100000000;
	CHECK(utimensat(AT_FDCWD, CREATE_FILE, ts, 0) == 0 &&
	    stat(IN_COMPAT(CREATE_FILE), &st) == 0 &&
	    st.st_mtime == 1100000000,
	    "utimensat of " CREATE_FILE " sets the time of the file in "
	    "/compat/freebsd");
	CHECK(fchownat(root, CREATE_FILE + 1, 0, 0, 0) == 0 &&
	    chown(CREATE_FILE, 0, 0) == 0,
	    "fchownat from / and chown of " CREATE_FILE);
	CHECK(renameat(root, CREATE_FILE + 1, root, CREATE_FILE2 + 1) == 0 &&
	    stat(IN_COMPAT(CREATE_FILE2), &st) == 0,
	    "renameat from / to " IN_COMPAT(CREATE_FILE2));
	CHECK(symlinkat("x", root, CREATE_FILE + 1) == 0 &&
	    lstat(IN_COMPAT(CREATE_FILE), &st) == 0 && S_ISLNK(st.st_mode),
	    "symlinkat from / makes " IN_COMPAT(CREATE_FILE));
	(void) unlinkat(root, CREATE_FILE + 1, 0);
	(void) unlinkat(root, CREATE_FILE2 + 1, 0);
	(void) unlinkat(root, CREATE_SUBDIR + 1, AT_REMOVEDIR);
	CHECK(stat(IN_COMPAT(CREATE_FILE2), &st) == -1 &&
	    stat(IN_COMPAT(CREATE_SUBDIR), &st) == -1,
	    "unlinkat from / removes the files in " IN_COMPAT(CREATE_DIR));
	close(root);
}

static void
compat_paths(void)
{
	struct stat st;
	int fd;

	CHECK(access("/usr/lib/libarchive.so.4", F_OK) == -1 &&
	    errno == ENOENT, "a MINIX library in /usr/lib is visible");

	/* The directory is in /compat/freebsd only. */
	(void) unlink(CREATE_FILE);
	(void) unlink(CREATE_FILE2);
	(void) rmdir(CREATE_SUBDIR);
	CHECK((mkdir(IN_COMPAT(CREATE_DIR), 0755) == 0 || errno == EEXIST) &&
	    stat(CREATE_DIR, &st) == 0, "mkdir " IN_COMPAT(CREATE_DIR));
	fd = open(CREATE_FILE, O_WRONLY | O_CREAT | O_EXCL, 0644);
	CHECK(fd >= 0, "create " CREATE_FILE);
	if (fd >= 0)
		close(fd);
	CHECK(stat(IN_COMPAT(CREATE_FILE), &st) == 0,
	    "a new file goes to " IN_COMPAT(CREATE_DIR));
	CHECK(rename(CREATE_FILE, CREATE_FILE2) == 0 &&
	    stat(IN_COMPAT(CREATE_FILE2), &st) == 0,
	    "rename in " IN_COMPAT(CREATE_DIR));
	CHECK(unlink(CREATE_FILE2) == 0 &&
	    stat(IN_COMPAT(CREATE_FILE2), &st) == -1,
	    "unlink in " IN_COMPAT(CREATE_DIR));
	CHECK(mkdir(CREATE_SUBDIR, 0755) == 0 &&
	    stat(IN_COMPAT(CREATE_SUBDIR), &st) == 0 && S_ISDIR(st.st_mode),
	    "mkdir in " IN_COMPAT(CREATE_DIR));
	CHECK(rmdir(CREATE_SUBDIR) == 0, "rmdir in " IN_COMPAT(CREATE_DIR));
	root_relative();
	(void) rmdir(IN_COMPAT(CREATE_DIR));
}

/*
 * kvm_getprocs(3) (ps, Qt) reads the sysctl kern.proc, which gives FreeBSD
 * struct kinfo_proc; the sysctl kern.pid_max gives the largest process ID.
 * Firefox finds its directory with kern.proc.pathname: the path of the file
 * of the program, with no symbolic link in its last component.
 * LOCAL_PEERCRED gives struct xucred of the peer of a local socket: D-Bus
 * refused EXTERNAL authentication without it.
 */
/*
 * sysarch(AMD64_SET_GSBASE) sets the base of %gs: the sandbox of Firefox
 * (wasm2c) puts the memory of WebAssembly there, and stopped with
 * "wasm_rt_syscall_set_segue_base error" when the call failed. The base
 * stays after a system call and a context switch, a child of fork(2) has
 * it, and execve(2) clears it. On a CPU with FSGSBASE, amd64_set_gsbase()
 * of libc is the instruction WRGSBASE, which gives a general protection
 * fault for an address that is not canonical: the check of an address of
 * the kernel uses sysarch(2), which is the system call on all CPUs.
 */
/*
 * Firefox makes its shared memory with memfd_create(MFD_ALLOW_SEALING),
 * seals its size (F_ADD_SEALS), and gives a read-only descriptor to its
 * child processes: a copy limited with cap_rights_limit(CAP_MMAP_R). A
 * child refuses memory without F_SEAL_SHRINK ("Shared memory PlatformHandle
 * is not safe to map"). The shim had no seals and no cap_rights_limit.
 */
static void
shm_seals(void)
{
	cap_rights_t rights;
	char c = 'x';
	void *p;
	int fd, rofd, seals;

	fd = memfd_create("calls", MFD_CLOEXEC);
	CHECK(fd >= 0 && fcntl(fd, F_GET_SEALS) == F_SEAL_SEAL,
	    "memfd_create without MFD_ALLOW_SEALING has F_SEAL_SEAL");
	if (fd >= 0)
		close(fd);
	fd = memfd_create("calls", MFD_CLOEXEC | MFD_ALLOW_SEALING);
	CHECK(fd >= 0 && ftruncate(fd, 4096) == 0 &&
	    fcntl(fd, F_GET_SEALS) == 0, "memfd_create with MFD_ALLOW_SEALING");
	if (fd < 0)
		return;
	CHECK(fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW) == 0 &&
	    (seals = fcntl(fd, F_GET_SEALS)) == (F_SEAL_SHRINK | F_SEAL_GROW),
	    "F_ADD_SEALS and F_GET_SEALS");
	CHECK(ftruncate(fd, 0) == -1 && errno == EPERM,
	    "ftruncate of a file with F_SEAL_SHRINK");

	rofd = fcntl(fd, F_DUPFD_CLOEXEC, 0);
	cap_rights_init(&rights, CAP_FSTAT, CAP_MMAP_R);
	CHECK(rofd >= 0 && cap_rights_limit(rofd, &rights) == 0,
	    "cap_rights_limit(CAP_FSTAT, CAP_MMAP_R)");
	CHECK(write(rofd, &c, 1) == -1, "write to the limited descriptor");
	CHECK(mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, rofd, 0) ==
	    MAP_FAILED, "a writable mapping of the limited descriptor");
	p = mmap(NULL, 4096, PROT_READ, MAP_SHARED, rofd, 0);
	CHECK(p != MAP_FAILED, "a read-only mapping of the limited descriptor");
	CHECK(pwrite(fd, &c, 1, 0) == 1 && p != MAP_FAILED &&
	    *(volatile char *) p == 'x',
	    "the first descriptor keeps the right to write");
	if (p != MAP_FAILED)
		munmap(p, 4096);
	close(rofd);
	close(fd);
}

/*
 * The CPU clocks: CLOCK_THREAD_CPUTIME_ID, CLOCK_PROCESS_CPUTIME_ID, and
 * the clocks of clock_getcpuclockid(3) and of clock_getcpuclockid2(2),
 * which pthread_getcpuclockid(3) uses. Firefox uses the clock of a thread.
 */
static void
cpu_clocks(void)
{
	struct timespec ts;
	clockid_t clk;
	volatile unsigned long n;

	for (n = 0; n < 20000000; n++)
		;
	CHECK(clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) == 0 &&
	    (ts.tv_sec > 0 || ts.tv_nsec > 0), "CLOCK_THREAD_CPUTIME_ID");
	CHECK(clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts) == 0 &&
	    (ts.tv_sec > 0 || ts.tv_nsec > 0), "CLOCK_PROCESS_CPUTIME_ID");
	CHECK(clock_getcpuclockid(0, &clk) == 0 &&
	    clock_gettime(clk, &ts) == 0 && (ts.tv_sec > 0 || ts.tv_nsec > 0),
	    "clock_getcpuclockid of the process");
	CHECK(clock_getcpuclockid(getpid(), &clk) == 0 &&
	    clock_gettime(clk, &ts) == 0, "clock_getcpuclockid of getpid()");
	CHECK(clock_getcpuclockid2(0, CPUCLOCK_WHICH_TID, &clk) == 0 &&
	    clock_gettime(clk, &ts) == 0 && (ts.tv_sec > 0 || ts.tv_nsec > 0),
	    "clock_getcpuclockid2 of the thread");
	CHECK(clock_getcpuclockid(0x3ffffff0, &clk) == ESRCH,
	    "clock_getcpuclockid of a process that does not exist");
}

static void
gs_base(void)
{
	static uint64_t slot[2] = { 0x1122334455667788ULL, 0x99 };
	void *base = NULL;
	void *kernel = (void *) 0x800000000000ULL;
	uint64_t v = 0;
	pid_t pid;
	int status;

	if (amd64_set_gsbase(slot) != 0) {
		CHECK(0, "amd64_set_gsbase");
		return;
	}
	CHECK(amd64_get_gsbase(&base) == 0 && base == slot,
	    "amd64_get_gsbase: %p, not %p", base, (void *) slot);
	(void) getpid();
	usleep(20000);
	__asm__ volatile("movq %%gs:8, %0" : "=r" (v));
	CHECK(v == 0x99, "%%gs:8 after a sleep: %#lx", (unsigned long) v);
	if ((pid = fork()) == 0) {
		__asm__ volatile("movq %%gs:0, %0" : "=r" (v));
		_exit(v == 0x1122334455667788ULL ? 0 : 1);
	}
	CHECK(pid > 0 && waitpid(pid, &status, 0) == pid &&
	    WIFEXITED(status) && WEXITSTATUS(status) == 0,
	    "the child of fork has the base of %%gs");
	CHECK(sysarch(AMD64_SET_GSBASE, &kernel) == -1 && errno == EINVAL,
	    "sysarch(AMD64_SET_GSBASE) of an address of the kernel");
	CHECK(amd64_set_gsbase(NULL) == 0 && amd64_get_gsbase(&base) == 0 &&
	    base == NULL, "amd64_set_gsbase(NULL)");
}

static void
proc_info(const struct stat *prog)
{
	struct kinfo_proc kp;
	struct xucred xu;
	struct stat st;
	char path[PATH_MAX];
	int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PID, 0 };
	int sv[2], pid_max;
	socklen_t len;
	size_t size;

	mib[3] = getpid();
	size = sizeof(kp);
	memset(&kp, 0, sizeof(kp));
	CHECK(sysctl(mib, 4, &kp, &size, NULL, 0) == 0 &&
	    size == sizeof(kp), "kern.proc.pid: size %zu", size);
	CHECK(kp.ki_structsize == sizeof(kp) && kp.ki_pid == getpid() &&
	    kp.ki_ppid == getppid() && kp.ki_uid == geteuid() &&
	    strncmp(kp.ki_comm, "calls", 5) == 0,
	    "kern.proc.pid: pid %d ppid %d comm %s",
	    kp.ki_pid, kp.ki_ppid, kp.ki_comm);
	mib[3] = 0x7fffffff;
	size = sizeof(kp);
	CHECK(sysctl(mib, 4, &kp, &size, NULL, 0) == -1 && errno == ESRCH,
	    "kern.proc.pid of a process that does not exist");

	mib[2] = KERN_PROC_PATHNAME;
	mib[3] = -1;
	size = sizeof(path);
	memset(path, 0, sizeof(path));
	CHECK(sysctl(mib, 4, path, &size, NULL, 0) == 0 &&
	    size == strlen(path) + 1 && path[0] == '/' &&
	    lstat(path, &st) == 0 && S_ISREG(st.st_mode) &&
	    st.st_dev == prog->st_dev && st.st_ino == prog->st_ino,
	    "kern.proc.pathname: \"%s\"", path);
	mib[3] = getpid();
	size = sizeof(path);
	CHECK(sysctl(mib, 4, path, &size, NULL, 0) == 0 &&
	    lstat(path, &st) == 0 && st.st_ino == prog->st_ino,
	    "kern.proc.pathname of the process ID");

	size = sizeof(pid_max);
	CHECK(sysctlbyname("kern.pid_max", &pid_max, &size, NULL, 0) == 0 &&
	    pid_max > getpid(), "kern.pid_max");

	CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0, "socketpair");
	len = sizeof(xu);
	memset(&xu, 0xff, sizeof(xu));
	CHECK(getsockopt(sv[0], SOL_LOCAL, LOCAL_PEERCRED, &xu, &len) == 0 &&
	    len == sizeof(xu) && xu.cr_version == XUCRED_VERSION &&
	    xu.cr_uid == geteuid() && xu.cr_ngroups >= 1 &&
	    xu.cr_groups[0] == getegid() && xu.cr_pid == getpid(),
	    "LOCAL_PEERCRED: uid %d ngroups %d pid %d", (int) xu.cr_uid,
	    (int) xu.cr_ngroups, (int) xu.cr_pid);
	close(sv[0]);
	close(sv[1]);
}

/* The real path of /compat/freebsd (realpath(3), as pkg -r gets it) names
 * the FreeBSD root itself. A mkdir of a directory above it fails with EEXIST
 * and makes no directory in /compat/freebsd; the real path and a new
 * directory in it are the same files as /compat/freebsd and a directory in
 * it.
 */
static void
root_real_path(void)
{
	char real[PATH_MAX], part[PATH_MAX], dir[PATH_MAX], other[PATH_MAX];
	struct stat a, b;
	char *p;

	if (realpath("/compat/freebsd", real) == NULL) {
		CHECK(0, "realpath of /compat/freebsd");
		return;
	}
	if (strcmp(real, "/compat/freebsd") == 0)
		return;		/* /compat/freebsd is not a link */
	for (p = strchr(real + 1, '/'); p != NULL; p = strchr(p + 1, '/')) {
		memcpy(part, real, p - real);
		part[p - real] = '\0';
		CHECK(mkdir(part, 0755) == -1 && errno == EEXIST,
		    "mkdir %s above the real path %s gives EEXIST", part, real);
	}
	CHECK(stat(real, &a) == 0 && stat("/compat/freebsd", &b) == 0 &&
	    a.st_dev == b.st_dev && a.st_ino == b.st_ino,
	    "the real path %s is /compat/freebsd", real);
	snprintf(dir, sizeof(dir), "%s/root_real.%d", real, (int) getpid());
	snprintf(other, sizeof(other), "/compat/freebsd/root_real.%d",
	    (int) getpid());
	CHECK(mkdir(dir, 0755) == 0 && stat(other, &b) == 0 &&
	    S_ISDIR(b.st_mode), "mkdir %s is %s", dir, other);
	rmdir(dir);
}

/* SCM_CREDS: a child sends one byte with an SCM_CREDS chunk, as
 * g_unix_connection_send_credentials() of GLib does. The parent gets a
 * struct cmsgcred with the pid and the user of the child.
 */
static void
scm_creds(void)
{
	union {
		struct cmsghdr h;
		char buf[CMSG_SPACE(sizeof(struct cmsgcred))];
	} sc, rc;
	struct iovec iov, riov;
	struct msghdr m, rm;
	struct cmsghdr *h;
	struct cmsgcred *cc;
	char b = 'c', r = 0;
	int sv[2], st, found = 0;
	pid_t child;

	CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0,
	    "socketpair for SCM_CREDS");
	if ((child = fork()) == 0) {
		memset(&sc, 0, sizeof(sc));
		memset(&m, 0, sizeof(m));
		iov.iov_base = &b;
		iov.iov_len = 1;
		m.msg_iov = &iov;
		m.msg_iovlen = 1;
		m.msg_control = sc.buf;
		m.msg_controllen = sizeof(sc.buf);
		h = CMSG_FIRSTHDR(&m);
		h->cmsg_len = CMSG_LEN(sizeof(struct cmsgcred));
		h->cmsg_level = SOL_SOCKET;
		h->cmsg_type = SCM_CREDS;
		_exit(sendmsg(sv[0], &m, 0) == 1 ? 0 : 1);
	}
	memset(&rc, 0, sizeof(rc));
	memset(&rm, 0, sizeof(rm));
	riov.iov_base = &r;
	riov.iov_len = 1;
	rm.msg_iov = &riov;
	rm.msg_iovlen = 1;
	rm.msg_control = rc.buf;
	rm.msg_controllen = sizeof(rc.buf);
	CHECK(recvmsg(sv[1], &rm, 0) == 1 && r == 'c',
	    "recvmsg of the byte with SCM_CREDS");
	for (h = CMSG_FIRSTHDR(&rm); h != NULL; h = CMSG_NXTHDR(&rm, h)) {
		if (h->cmsg_level != SOL_SOCKET || h->cmsg_type != SCM_CREDS)
			continue;
		found = 1;
		cc = (struct cmsgcred *) CMSG_DATA(h);
		CHECK(h->cmsg_len == CMSG_LEN(sizeof(struct cmsgcred)),
		    "SCM_CREDS has the size of struct cmsgcred (%u)",
		    (unsigned) h->cmsg_len);
		CHECK(cc->cmcred_pid == child && cc->cmcred_uid == getuid() &&
		    cc->cmcred_euid == geteuid() && cc->cmcred_gid == getgid(),
		    "cmsgcred of the sender: pid %d uid %d euid %d gid %d "
		    "(child %d)", (int) cc->cmcred_pid, (int) cc->cmcred_uid,
		    (int) cc->cmcred_euid, (int) cc->cmcred_gid, (int) child);
		CHECK(cc->cmcred_ngroups >= 1 &&
		    cc->cmcred_groups[0] == getegid(),
		    "cmsgcred has the effective group first");
	}
	CHECK(found, "the receiver gets an SCM_CREDS chunk");
	CHECK(waitpid(child, &st, 0) == child && WIFEXITED(st) &&
	    WEXITSTATUS(st) == 0, "sendmsg with SCM_CREDS");
	close(sv[0]);
	close(sv[1]);
}

int
main(int argc, char **argv)
{
	struct stat prog;

	(void) argc;
	alarm(60);
	/* The checks below change the working directory. */
	CHECK(stat(argv[0], &prog) == 0, "stat of the program");
	waits();
	limits();
	files();
	fdflags();
	pshared();
	evfd();
	spawn_ifaddrs();
	dirs();
	queued();
	timers();
	faults();
	mounts();
	send_file();
	locales();
	errors();
	compat_links();
	sysv_shm();
	reaper();
	shim_region();
	procdesc();
	compat_paths();
	proc_info(&prog);
	gs_base();
	cpu_clocks();
	shm_seals();
	sched_calls();
	root_real_path();
	scm_creds();
	printf("%s: %s\n", argv[0], fail ? "FAIL" : "PASS");
	return fail;
}
