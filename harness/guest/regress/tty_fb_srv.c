/*
 * A test service for the TTY_FB_SET request of TTY: the request of a display
 * driver (i915) that gives its frame buffer to the consoles.
 *
 * Root cause: a KMS driver programs the display itself. After that, neither
 * the VGA text mode nor the frame buffer of the firmware is on the screen,
 * and TTY had no way to draw the consoles on the frame buffer of the
 * driver: the screen stayed black after X stopped.
 *
 * The service makes a frame buffer of 640x480 pixels (32 bits) in
 * physically contiguous memory, fills it with a pattern, and gives it to
 * TTY. Then it writes "sent" to the file of its first argument. TTY must
 * change the consoles to 80x30 characters and draw them on the frame
 * buffer. The script writes to the console and stops the service. On
 * SIGTERM the service checks the frame buffer:
 *
 *   ok cleared     no pixel has the pattern: TTY drew all of the screen
 *   ok text        pixels have the color of the text (0xaaaaaa)
 *
 * Then it tells TTY to stop the use of the frame buffer (an address of 0),
 * fills it with the pattern again, and waits one second while the script
 * writes to the console:
 *
 *   ok stopped     TTY did not draw on the frame buffer after the stop
 *
 * TTY must also send the service a notification after it draws: a display
 * driver such as i915 does not see the writes of TTY (panel self refresh,
 * compression of the frame buffer), and the screen kept its old image.
 *
 *   ok notified    a notification from TTY came after the request
 *
 * Each failure is a "FAIL" line.
 */
#include <minix/drivers.h>
#include <minix/com.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define FB_WIDTH	640
#define FB_HEIGHT	480
#define FB_PITCH	(FB_WIDTH * 4)
#define FB_SIZE		(FB_PITCH * FB_HEIGHT)
#define PATTERN		0x5a5a5a5aU
#define TEXT_COLOR	0x00aaaaaaU

static const char *out_path;
static volatile uint32_t *fb;
static phys_bytes fb_phys;
static volatile unsigned notified;	/* notifications from TTY */

static void report(const char *text)
{
	int fd;

	if ((fd = open(out_path, O_WRONLY | O_APPEND)) < 0)
		return;
	write(fd, text, strlen(text));
	close(fd);
}

static int fb_set(phys_bytes addr)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_type = TTY_FB_SET;
	if (addr != 0) {
		m.m_tty_fb_set.addr = addr;
		m.m_tty_fb_set.pitch = FB_PITCH;
		m.m_tty_fb_set.width = FB_WIDTH;
		m.m_tty_fb_set.height = FB_HEIGHT;
		m.m_tty_fb_set.bpp = 32;
		m.m_tty_fb_set.red_pos = 16;
		m.m_tty_fb_set.green_pos = 8;
		m.m_tty_fb_set.blue_pos = 0;
	}
	return asynsend3(TTY_PROC_NR, &m, AMF_NOREPLY);
}

static void fill(void)
{
	unsigned i;

	for (i = 0; i < FB_SIZE / 4; i++)
		fb[i] = PATTERN;
}

/* The number of pixels with the value 'v'. */
static unsigned count(uint32_t v)
{
	unsigned i, n = 0;

	for (i = 0; i < FB_SIZE / 4; i++)
		if ((fb[i] & 0x00ffffffU) == (v & 0x00ffffffU))
			n++;
	return n;
}

static void check(void)
{
	char line[128];
	unsigned n;

	if (notified == 0)
		report("FAIL TTY drew, but sent no notification\n");
	else
		report("ok notified\n");

	if ((n = count(PATTERN)) != 0) {
		snprintf(line, sizeof(line), "FAIL %u pixels still have the "
		    "pattern: TTY did not draw the screen\n", n);
		report(line);
	} else
		report("ok cleared\n");
	if ((n = count(TEXT_COLOR)) < 100) {
		snprintf(line, sizeof(line), "FAIL %u pixels have the color "
		    "of the text\n", n);
		report(line);
	} else
		report("ok text\n");

	if (fb_set(0) != OK) {
		report("FAIL the stop request cannot be sent\n");
		return;
	}
	/* Let TTY take the stop request before the pattern is new. */
	tickdelay(sys_hz() / 10);
	fill();
	tickdelay(sys_hz());
	if ((n = count(PATTERN)) != FB_SIZE / 4) {
		snprintf(line, sizeof(line), "FAIL TTY drew %u pixels after "
		    "the stop\n", FB_SIZE / 4 - n);
		report(line);
	} else
		report("ok stopped\n");
}

static void sef_cb_signal(int signo)
{
	if (signo != SIGTERM)
		return;
	check();
	exit(0);
}

static int sef_cb_init(int type, sef_init_info_t *info)
{
	return OK;
}

int main(int argc, char **argv)
{
	message m;
	int status;

	env_setargs(argc, argv);
	if (argc < 2)
		return 1;
	out_path = argv[1];
	sef_setcb_init_fresh(sef_cb_init);
	sef_setcb_signal_handler(sef_cb_signal);
	sef_startup();

	fb = alloc_contig(FB_SIZE, AC_ALIGN4K, &fb_phys);
	if (fb == NULL) {
		report("FAIL no memory for the frame buffer\n");
	} else {
		fill();
		if (fb_set(fb_phys) != OK)
			report("FAIL TTY_FB_SET cannot be sent\n");
		else
			report("sent\n");
	}
	for (;;) {
		if (sef_receive_status(ANY, &m, &status) == OK &&
		    is_ipc_notify(status) && m.m_source == TTY_PROC_NR)
			notified++;
	}
}
