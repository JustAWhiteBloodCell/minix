/*
 * Play a known signal on an audio device of the NetBSD audio layer.
 *
 * usage: play [device] [frames] [value]
 *
 * The program sets the format of the device to the hardware format with
 * 16-bit signed little-endian samples, plays frames frames of a pseudo-
 * random signal and then SILENCE frames of silence, and closes the device,
 * which plays the rest of the buffer. The QEMU codec keeps some of the
 * stream in a buffer, and it drops that buffer when the driver stops the
 * stream after the close: the silence goes there. The harness reads the output of the QEMU HD Audio codec and
 * compares the samples with the same signal (harness/mxh/suites.py).
 *
 * The signal: x(0) = SEED; x(n + 1) = x(n) * 1103515245 + 12345 (mod
 * 2^32); sample n is bits 16 to 31 of x(n + 1). The samples of a frame
 * follow each other. If value is given, each sample of the signal is value.
 */
#include <sys/audioio.h>
#include <sys/ioctl.h>

#include <err.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#define SEED	0x4d58u
#define SILENCE	4800

int
main(int argc, char **argv)
{
	const char *dev = argc > 1 ? argv[1] : "/dev/sound0";
	long frames = argc > 2 ? atol(argv[2]) : 48000;
	int constant = argc > 3;
	int16_t value = argc > 3 ? (int16_t)atoi(argv[3]) : 0;
	struct audio_info hw, info;
	int16_t *buf;
	uint32_t x = SEED;
	long i, n;
	ssize_t r;
	int fd;

	if ((fd = open(dev, O_WRONLY)) < 0)
		err(1, "open %s", dev);
	if (ioctl(fd, AUDIO_GETFORMAT, &hw) < 0)
		err(1, "AUDIO_GETFORMAT");
	AUDIO_INITINFO(&info);
	info.play.sample_rate = hw.play.sample_rate;
	info.play.channels = hw.play.channels;
	info.play.precision = 16;
	info.play.encoding = AUDIO_ENCODING_SLINEAR_LE;
	if (ioctl(fd, AUDIO_SETINFO, &info) < 0)
		err(1, "AUDIO_SETINFO");
	if (ioctl(fd, AUDIO_GETINFO, &info) < 0)
		err(1, "AUDIO_GETINFO");
	if (info.play.precision != 16 ||
	    info.play.encoding != AUDIO_ENCODING_SLINEAR_LE)
		errx(1, "the device does not use the format");

	n = (frames + SILENCE) * info.play.channels;
	if ((buf = calloc(n, sizeof(*buf))) == NULL)
		err(1, "calloc");
	for (i = 0; i < frames * info.play.channels; i++) {
		x = x * 1103515245u + 12345u;
		buf[i] = constant ? value : (int16_t)(x >> 16);
	}
	if ((r = write(fd, buf, n * sizeof(*buf))) != (ssize_t)(n * sizeof(*buf)))
		err(1, "write: %zd of %zu bytes", r, (size_t)n * sizeof(*buf));
	if (close(fd) < 0)
		err(1, "close");
	printf("rate %u channels %u frames %ld\n", info.play.sample_rate,
	    info.play.channels, frames);
	return 0;
}
