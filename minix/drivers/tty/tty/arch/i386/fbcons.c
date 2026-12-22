/*
 * Text on the frame buffer that the boot loader selected. A computer with
 * UEFI has no VGA text mode: the console (console.c) keeps its text in memory,
 * in the format of the VGA text mode, and this file draws it.
 *
 * A read of the frame buffer is slow, thus this file only writes to it. It
 * keeps a copy of the cells that are on the screen, and draws only the cells
 * that changed.
 */

#include <minix/drivers.h>
#include <minix/vm.h>
#include <machine/multiboot.h>
#include <minix/param.h>
#include <sys/mman.h>
#include <sys/termios.h>
#include <stdlib.h>
#include <termios.h>
#include "tty.h"
#include "fbcons.h"

#define FONT_CHARS	256
#define FONT_WIDTH	8
#define FONT_HEIGHT	16
#define CURSOR_LINES	2	/* the cursor is a line below the character */

/* A font file has the glyphs of 16 lines first. The font memory of a VGA has
 * room for 32 lines for each character (con_loadfont()).
 */
#define VGA_FONT_HEIGHT	32

/* The size of the text on a large screen: one more pixel for each pixel of the
 * font, for each SCALE_HEIGHT lines of the screen.
 */
#define SCALE_HEIGHT	1200

/* A value that no cell has: draw the cell. */
#define CELL_NONE	0x10000

/* The font cp437 (etc/fonts), as data (fbcons_font.h, see Makefile.inc). */
static u8_t font[FONT_CHARS * FONT_HEIGHT] = {
#include "fbcons_font.h"
};

/* The 16 colors of the VGA text mode: red, green, blue. */
static const u8_t vga_colors[16][3] = {
	{ 0x00, 0x00, 0x00 }, { 0x00, 0x00, 0xaa },
	{ 0x00, 0xaa, 0x00 }, { 0x00, 0xaa, 0xaa },
	{ 0xaa, 0x00, 0x00 }, { 0xaa, 0x00, 0xaa },
	{ 0xaa, 0x55, 0x00 }, { 0xaa, 0xaa, 0xaa },
	{ 0x55, 0x55, 0x55 }, { 0x55, 0x55, 0xff },
	{ 0x55, 0xff, 0x55 }, { 0x55, 0xff, 0xff },
	{ 0xff, 0x55, 0x55 }, { 0xff, 0x55, 0xff },
	{ 0xff, 0xff, 0x55 }, { 0xff, 0xff, 0xff },
};

static volatile u8_t *fb_memory;
static struct kinfo_fb fb;
static u32_t palette[16];
static unsigned fb_cols, fb_lines, scale;
static u32_t *drawn;		/* the cells on the screen */
static int drawn_cursor;	/* the cell with the cursor, or -1 */

/*===========================================================================*
 *				fbcons_init				     *
 *===========================================================================*/
int fbcons_init(const struct kinfo_fb *info, unsigned *cols, unsigned *lines)
{
/* Map the frame buffer 'info', and give the size of the screen in characters.
 * Return FALSE if there is no frame buffer, or one that this file cannot use.
 */
  int i;

  fb = *info;
  if (fb.addr == 0 || (fb.bpp != 32 && fb.bpp != 24)) return FALSE;

  scale = 1 + fb.height / SCALE_HEIGHT;
  fb_cols = fb.width / (FONT_WIDTH * scale);
  fb_lines = fb.height / (FONT_HEIGHT * scale);
  if (fb_cols == 0 || fb_lines == 0) return FALSE;

  fb_memory = vm_map_phys_cache(SELF, (void *) fb.addr,
	(size_t) fb.pitch * fb.height, MEMOBJ_CACHE_WC);
  if (fb_memory == MAP_FAILED) return FALSE;

  if ((drawn = malloc(fb_cols * fb_lines * sizeof(drawn[0]))) == NULL)
	panic("no memory for the text of the screen");

  for (i = 0; i < 16; i++)
	palette[i] = (u32_t) vga_colors[i][0] << fb.red_pos |
	    (u32_t) vga_colors[i][1] << fb.green_pos |
	    (u32_t) vga_colors[i][2] << fb.blue_pos;

  /* The loader can leave its text at the edges of the screen. */
  memset((void *) (uintptr_t) fb_memory, 0, (size_t) fb.pitch * fb.height);

  fbcons_invalidate();
  *cols = fb_cols;
  *lines = fb_lines;
  return TRUE;
}

/*===========================================================================*
 *				draw_cell				     *
 *===========================================================================*/
static void draw_cell(unsigned cell, u16_t value, int cursor)
{
/* Draw the character and the attribute 'value' of the VGA text mode. */
  const u8_t *glyph = &font[(value & BYTE) * FONT_HEIGHT];
  u32_t fg = palette[(value >> 8) & 0xf], bg = palette[(value >> 12) & 0x7];
  unsigned x = cell % fb_cols * FONT_WIDTH * scale;
  unsigned y = cell / fb_cols * FONT_HEIGHT * scale;
  volatile u8_t *pixel;
  unsigned line, column, bits;
  u32_t color;

  for (line = 0; line < FONT_HEIGHT * scale; line++) {
	bits = glyph[line / scale];
	if (cursor && line / scale >= FONT_HEIGHT - CURSOR_LINES) bits = 0xff;
	pixel = fb_memory + (y + line) * fb.pitch + x * (fb.bpp / 8);
	for (column = 0; column < FONT_WIDTH * scale; column++) {
		color = (bits & (0x80 >> (column / scale))) ? fg : bg;
		if (fb.bpp == 32) {
			*(volatile u32_t *) pixel = color;
		} else {
			pixel[0] = color;
			pixel[1] = color >> 8;
			pixel[2] = color >> 16;
		}
		pixel += fb.bpp / 8;
	}
  }
}

/*===========================================================================*
 *				fbcons_update				     *
 *===========================================================================*/
void fbcons_update(const volatile u16_t *cells, int cursor)
{
/* Show the screen 'cells', with the cursor on the cell with the given number,
 * or with no cursor if the number is not on the screen.
 */
  int i, size = fb_cols * fb_lines;

  if (cursor < 0 || cursor >= size) cursor = -1;

  for (i = 0; i < size; i++) {
	if (drawn[i] == cells[i] &&
	    (cursor == drawn_cursor || (i != cursor && i != drawn_cursor)))
		continue;
	drawn[i] = cells[i];
	draw_cell(i, cells[i], i == cursor);
  }
  drawn_cursor = cursor;
}

/*===========================================================================*
 *				fbcons_invalidate			     *
 *===========================================================================*/
void fbcons_invalidate(void)
{
/* A different program used the screen: draw all cells at the next update. */
  int i;

  for (i = 0; i < fb_cols * fb_lines; i++) drawn[i] = CELL_NONE;
  drawn_cursor = -1;
}

/*===========================================================================*
 *				fbcons_loadfont				     *
 *===========================================================================*/
void fbcons_loadfont(const u8_t *vga_font)
{
/* Use the font 'vga_font', in the format of the font memory of a VGA. */
  int c;

  for (c = 0; c < FONT_CHARS; c++)
	memcpy(&font[c * FONT_HEIGHT], &vga_font[c * VGA_FONT_HEIGHT],
	    FONT_HEIGHT);
  fbcons_invalidate();
}
