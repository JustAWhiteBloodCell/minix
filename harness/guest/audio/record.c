/*
 * Record from an audio device of the NetBSD audio layer.
 *
 * usage: record [device] [frames]
 *
 * The program sets the format of the device to the hardware format with
 * 16-bit signed little-endian samples, reads frames frames, and measures
 * the time. The device gives the frames at the sample rate: the time must
 * be near frames / rate. The program writes the time and the largest
 * absolute sample value.
 */
#include <sys/audioio.h>
#include <sys/ioctl.h>

#include <err.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

static double
now(void)
{
	struct timespec ts;

	if (clock_gettime(CLOCK_MONOTONIC, &ts) < 0)
		err(1, "clock_gettime");
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

int
main(int argc, char **argv)
{
	const char *dev = argc > 1 ? argv[1] : "/dev/sound0";
	long frames = argc > 2 ? atol(argv[2]) : 48000;
	struct audio_info hw, info;
	int16_t *buf;
	size_t size, done;
	double start, time, expected;
	long i, peak = 0;
	ssize_t r;
	int fd;

	if ((fd = open(dev, O_RDONLY)) < 0)
		err(1, "open %s", dev);
	if (ioctl(fd, AUDIO_GETFORMAT, &hw) < 0)
		err(1, "AUDIO_GETFORMAT");
	AUDIO_INITINFO(&info);
	info.record.sample_rate = hw.record.sample_rate;
	info.record.channels = hw.record.channels;
	info.record.precision = 16;
	info.record.encoding = AUDIO_ENCODING_SLINEAR_LE;
	if (ioctl(fd, AUDIO_SETINFO, &info) < 0)
		err(1, "AUDIO_SETINFO");
	if (ioctl(fd, AUDIO_GETINFO, &info) < 0)
		err(1, "AUDIO_GETINFO");
	if (info.record.precision != 16 ||
	    info.record.encoding != AUDIO_ENCODING_SLINEAR_LE)
		errx(1, "the device does not use the format");

	size = (size_t)frames * info.record.channels * sizeof(*buf);
	if ((buf = malloc(size)) == NULL)
		err(1, "malloc");
	start = now();
	for (done = 0; done < size; done += (size_t)r) {
		if ((r = read(fd, (char *)buf + done, size - done)) < 0)
			err(1, "read after %zu bytes", done);
		if (r == 0)
			errx(1, "end of file after %zu bytes", done);
	}
	time = now() - start;
	for (i = 0; i < frames * (long)info.record.channels; i++)
		if (labs(buf[i]) > peak)
			peak = labs(buf[i]);
	if (close(fd) < 0)
		err(1, "close");
	expected = (double)frames / info.record.sample_rate;
	printf("rate %u channels %u frames %ld time %.3f s peak %ld\n",
	    info.record.sample_rate, info.record.channels, frames, time, peak);
	if (time < 0.5 * expected || time > 2.0 * expected + 0.5)
		errx(1, "the time is not near %.3f s", expected);
	return 0;
}
