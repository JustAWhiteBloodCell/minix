/*
 * The screen for the last messages of the kernel (direct_tty_utils.c) on a
 * computer with UEFI, which has no VGA text mode. The text is in memory, in
 * the format of the VGA text mode, and direct_fb_update() draws it on the
 * frame buffer of the boot loader.
 */

#include "kernel/kernel.h"
#include "kernel/fbtext.h"
#include "direct_utils.h"
#include "string.h"

/* The largest text on the screen. A larger screen has free space. */
#define MAX_COLS	160
#define MAX_LINES	64

#define FOREGROUND	0xaaaaaa
#define BACKGROUND	0x000000

static const u8_t font[FB_FONT_CHARS * FB_FONT_HEIGHT] = {
#include "fbfont.h"
};

/* A character and an attribute for each cell. */
static char text[MAX_COLS * MAX_LINES * 2];
static int text_cols, text_lines;
static volatile u8_t *fb_memory;	/* NULL: do not draw */

/*
 * If the computer has UEFI, clear its screen, and give the memory for the
 * text and its size. Return FALSE on a computer with a BIOS.
 */
int direct_fb_init(char **memory, int *cols, int *lines)
{
	const struct kinfo_fb *fb = &kinfo.fb;
	phys_bytes size = (phys_bytes) fb->pitch * fb->height;

	if (kinfo.efi_systab == 0)
		return FALSE;

	text_cols = MULTIBOOT_CONSOLE_COLS;
	text_lines = MULTIBOOT_CONSOLE_LINES;
	fb_memory = pg_framebuffer();

	if (!FB_USABLE(fb))
		fb_memory = NULL;
	if (fb_memory != NULL) {
		memset((void *) (vir_bytes) fb_memory, 0, size);
		text_cols = MIN(FB_COLS(fb), MAX_COLS);
		text_lines = MIN(FB_LINES(fb), MAX_LINES);
	}

	*memory = text;
	*cols = text_cols;
	*lines = text_lines;
	return TRUE;
}

/* Draw the text on the frame buffer. */
void direct_fb_update(void)
{
	const struct kinfo_fb *fb = &kinfo.fb;
	u32_t fg = fb_color(fb, FOREGROUND), bg = fb_color(fb, BACKGROUND);
	int line, col;
	u8_t c;

	if (fb_memory == NULL)
		return;

	for (line = 0; line < text_lines; line++) {
		for (col = 0; col < text_cols; col++) {
			c = text[(line * text_cols + col) * 2];
			fb_draw_glyph(fb_memory, fb, col, line,
			    &font[c * FB_FONT_HEIGHT], fg, bg, 0);
		}
	}
}
