/*
 * The frame buffer of the consoles: a request to the TTY service (see
 * fbsdkpi_tty_fb() in fbsdkpi.h).
 */
#include <minix/drivers.h>
#include <string.h>

#include "include/fbsdkpi.h"

int
fbsdkpi_tty_fb(unsigned long long addr, unsigned int pitch,
    unsigned int width, unsigned int height, unsigned int bpp,
    unsigned int red_pos, unsigned int green_pos, unsigned int blue_pos)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_type = TTY_FB_SET;
	m.m_tty_fb_set.addr = addr;
	m.m_tty_fb_set.pitch = pitch;
	m.m_tty_fb_set.width = width;
	m.m_tty_fb_set.height = height;
	m.m_tty_fb_set.bpp = bpp;
	m.m_tty_fb_set.red_pos = red_pos;
	m.m_tty_fb_set.green_pos = green_pos;
	m.m_tty_fb_set.blue_pos = blue_pos;
	/* TTY sends no reply: TTY does not wait for the driver. */
	return asynsend3(TTY_PROC_NR, &m, AMF_NOREPLY) == OK ? 0 : -1;
}
