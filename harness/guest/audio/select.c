/*
 * select(2) on an audio device of the NetBSD audio layer.
 *
 * usage: select [device]
 *
 * Play: the program writes to the device without blocking until the
 * buffer is full (EAGAIN). select() must then wait until the device plays
 * a block, and give the file as ready to write. Record: select() must
 * give the file as ready to read when the device has recorded a block,
 * and read() must then give data at once.
 */
#include <sys/audioio.h>
#include <sys/ioctl.h>
#include <sys/select.h>

#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static void
wait_ready(int fd, int write)
{
	struct timeval tv = { 5, 0 };
	fd_set set;
	int r;

	FD_ZERO(&set);
	FD_SET(fd, &set);
	r = select(fd + 1, write ? NULL : &set, write ? &set : NULL, NULL, &tv);
	if (r < 0)
		err(1, "select");
	if (r == 0 || !FD_ISSET(fd, &set))
		errx(1, "select: the file is not ready to %s after 5 s",
		    write ? "write" : "read");
}

int
main(int argc, char **argv)
{
	const char *dev = argc > 1 ? argv[1] : "/dev/sound0";
	static char buf[4096];
	size_t total = 0;
	ssize_t r;
	int fd;

	/* Play. */
	if ((fd = open(dev, O_WRONLY | O_NONBLOCK)) < 0)
		err(1, "open %s", dev);
	for (;;) {
		if ((r = write(fd, buf, sizeof(buf))) < 0) {
			if (errno != EAGAIN)
				err(1, "write");
			break;
		}
		total += (size_t)r;
		if (total > 64 * 1024 * 1024)
			errx(1, "write does not stop with EAGAIN");
	}
	wait_ready(fd, 1);
	if ((r = write(fd, buf, sizeof(buf))) <= 0)
		err(1, "write after select");
	if (close(fd) < 0)
		err(1, "close");
	printf("play: %zu bytes before EAGAIN\n", total);

	/* Record. */
	if ((fd = open(dev, O_RDONLY | O_NONBLOCK)) < 0)
		err(1, "open %s", dev);
	wait_ready(fd, 0);
	if ((r = read(fd, buf, sizeof(buf))) <= 0)
		err(1, "read after select");
	if (close(fd) < 0)
		err(1, "close");
	printf("record: %zd bytes after select\n", r);
	return 0;
}
