#ifndef _FBTEXT_H
#define _FBTEXT_H

/*
 * Draw text on the frame buffer that the boot loader selected (kinfo.fb). The
 * TTY service uses this for the consoles, and the kernel for its last
 * messages. The font has FB_FONT_CHARS glyphs (fbfont.h, which
 * etc/fonts/Makefile.fbfont makes).
 */

#include <machine/multiboot.h>
#include <minix/param.h>

#define FB_FONT_CHARS	256
#define FB_FONT_WIDTH	8
#define FB_FONT_HEIGHT	16

/* The size of the text on a large screen: one more pixel for each pixel of the
 * font, for each FB_SCALE_HEIGHT lines of the screen.
 */
#define FB_SCALE_HEIGHT	1200
#define FB_SCALE(fb)	(1 + (fb)->height / FB_SCALE_HEIGHT)
#define FB_COLS(fb)	((fb)->width / (FB_FONT_WIDTH * FB_SCALE(fb)))
#define FB_LINES(fb)	((fb)->height / (FB_FONT_HEIGHT * FB_SCALE(fb)))

/* These functions can draw on the frame buffer. */
#define FB_USABLE(fb)	((fb)->addr != 0 && \
			    ((fb)->bpp == 32 || (fb)->bpp == 24) && \
			    FB_COLS(fb) > 0 && FB_LINES(fb) > 0)

/* The value of a pixel with the color 'rgb' (0xRRGGBB). */
static inline u32_t fb_color(const struct kinfo_fb *fb, u32_t rgb)
{
	return ((rgb >> 16) & 0xff) << fb->red_pos |
	    ((rgb >> 8) & 0xff) << fb->green_pos |
	    (rgb & 0xff) << fb->blue_pos;
}

/*
 * Draw a glyph in the character cell (col, line). The last 'underline' lines of
 * the glyph have the foreground color. 'memory' is the mapped frame buffer.
 */
static inline void fb_draw_glyph(volatile u8_t *memory,
	const struct kinfo_fb *fb, unsigned col, unsigned line,
	const u8_t *glyph, u32_t fg, u32_t bg, unsigned underline)
{
	unsigned scale = FB_SCALE(fb), bytes = fb->bpp / 8;
	unsigned x, y, bits;
	volatile u8_t *pixel;
	u32_t color;

	memory += (size_t) line * FB_FONT_HEIGHT * scale * fb->pitch +
	    (size_t) col * FB_FONT_WIDTH * scale * bytes;

	for (y = 0; y < FB_FONT_HEIGHT * scale; y++) {
		bits = glyph[y / scale];
		if (y / scale >= FB_FONT_HEIGHT - underline)
			bits = 0xff;
		pixel = memory + (size_t) y * fb->pitch;
		for (x = 0; x < FB_FONT_WIDTH * scale; x++) {
			color = (bits & (0x80 >> (x / scale))) ? fg : bg;
			if (bytes == 4) {
				*(volatile u32_t *) pixel = color;
			} else {
				pixel[0] = color;
				pixel[1] = color >> 8;
				pixel[2] = color >> 16;
			}
			pixel += bytes;
		}
	}
}

#endif /* _FBTEXT_H */
