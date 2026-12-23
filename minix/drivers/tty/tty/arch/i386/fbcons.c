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
#include <sys/mman.h>
#include <sys/termios.h>
#include <stdlib.h>
#include <termios.h>
#include "minix/kernel/fbtext.h"
#include "tty.h"
#include "fbcons.h"

#define CURSOR_LINES	2	/* the cursor is a line below the character */

/* A font file has the glyphs of 16 lines first. The font memory of a VGA has
 * room for 32 lines for each character (con_loadfont()).
 */
#define VGA_FONT_HEIGHT	32

/* A value that no cell has: draw the cell. */
#define CELL_NONE	0x10000

/* The font of the start of the system. */
static u8_t font[FB_FONT_CHARS * FB_FONT_HEIGHT] = {
#include "fbfont.h"
};

/* The 16 colors of the VGA text mode (0xRRGGBB). */
static const u32_t vga_colors[16] = {
	0x000000, 0x0000aa, 0x00aa00, 0x00aaaa,
	0xaa0000, 0xaa00aa, 0xaa5500, 0xaaaaaa,
	0x555555, 0x5555ff, 0x55ff55, 0x55ffff,
	0xff5555, 0xff55ff, 0xffff55, 0xffffff,
};

static volatile u8_t *fb_memory;
static struct kinfo_fb fb;
static u32_t palette[16];
static unsigned fb_cols, fb_lines;
static u32_t *drawn;		/* the cells on the screen */
static int drawn_cursor;	/* the cell with the cursor, or -1 */

/*===========================================================================*
 *				fbcons_stop				     *
 *===========================================================================*/
void fbcons_stop(void)
{
/* Stop the use of the frame buffer: unmap it. */
  if (fb_memory == NULL) return;

  vm_unmap_phys(SELF, (void *) (uintptr_t) fb_memory,
	(size_t) fb.pitch * fb.height);
  fb_memory = NULL;
  free(drawn);
  drawn = NULL;
}

/*===========================================================================*
 *				fbcons_init				     *
 *===========================================================================*/
int fbcons_init(const struct kinfo_fb *info, unsigned *cols, unsigned *lines)
{
/* Map the frame buffer 'info', and give the size of the screen in characters.
 * Return FALSE if there is no frame buffer, or one that this file cannot use.
 * The frame buffer replaces the frame buffer that is in use, if there is one.
 */
  volatile u8_t *memory;
  int i;

  if (!FB_USABLE(info)) return FALSE;

  memory = vm_map_phys_cache(SELF, (void *) info->addr,
	(size_t) info->pitch * info->height, MEMOBJ_CACHE_WC);
  if (memory == MAP_FAILED) return FALSE;

  fbcons_stop();
  fb_memory = memory;
  fb = *info;

  fb_cols = FB_COLS(&fb);
  fb_lines = FB_LINES(&fb);

  if ((drawn = malloc(fb_cols * fb_lines * sizeof(drawn[0]))) == NULL)
	panic("no memory for the text of the screen");

  for (i = 0; i < 16; i++)
	palette[i] = fb_color(&fb, vga_colors[i]);

  /* The loader can leave its text at the edges of the screen. */
  memset((void *) (uintptr_t) fb_memory, 0, (size_t) fb.pitch * fb.height);

  fbcons_invalidate();
  *cols = fb_cols;
  *lines = fb_lines;
  return TRUE;
}

/*===========================================================================*
 *				fbcons_update				     *
 *===========================================================================*/
int fbcons_update(const volatile u16_t *cells, int cursor)
{
/* Show the screen 'cells', with the cursor on the cell with the given number,
 * or with no cursor if the number is not on the screen. Return TRUE if a
 * pixel can have changed.
 */
  int i, size = fb_cols * fb_lines, changed = FALSE;

  if (cursor < 0 || cursor >= size) cursor = -1;

  for (i = 0; i < size; i++) {
	if (drawn[i] == cells[i] &&
	    (cursor == drawn_cursor || (i != cursor && i != drawn_cursor)))
		continue;
	drawn[i] = cells[i];
	/* The low byte is the character, the high byte is the attribute. */
	fb_draw_glyph(fb_memory, &fb, i % fb_cols, i / fb_cols,
	    &font[(drawn[i] & BYTE) * FB_FONT_HEIGHT],
	    palette[(drawn[i] >> 8) & 0xf], palette[(drawn[i] >> 12) & 0x7],
	    i == cursor ? CURSOR_LINES : 0);
	changed = TRUE;
  }
  drawn_cursor = cursor;
  return changed;
}

/*===========================================================================*
 *				fbcons_invalidate			     *
 *===========================================================================*/
void fbcons_invalidate(void)
{
/* A different program used the screen: draw all cells at the next update. */
  int i;

  if (drawn == NULL) return;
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

  for (c = 0; c < FB_FONT_CHARS; c++)
	memcpy(&font[c * FB_FONT_HEIGHT], &vga_font[c * VGA_FONT_HEIGHT],
	    FB_FONT_HEIGHT);
  fbcons_invalidate();
}
