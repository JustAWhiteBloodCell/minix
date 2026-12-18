/*
 * xcb-util 0.4 (external/mit/xorg/lib/xcb-util): the libraries that the
 * XCB platform plugin of Qt 5.15 uses.
 *
 * The check links with libxcb-util, libxcb-image, libxcb-keysyms,
 * libxcb-render-util, libxcb-icccm and libxcb-ewmh, and calls functions
 * that do not need a connection to an X server: event names, an image
 * in memory, and ICCCM size hints.
 */
#include <stdio.h>
#include <string.h>

#include <xcb/xcb.h>
#include <xcb/xcb_util.h>
#include <xcb/xcb_image.h>
#include <xcb/xcb_keysyms.h>
#include <xcb/xcb_renderutil.h>
#include <xcb/xcb_icccm.h>
#include <xcb/xcb_ewmh.h>

static int failures;

static void
check(const char *what, int ok)
{
	printf("%s: %s\n", ok ? "ok" : "FAIL", what);
	failures += !ok;
}

int
main(void)
{
	xcb_size_hints_t hints;
	xcb_image_t *image;
	const char *label;

	/* xcb-util: the name of an event type. */
	label = xcb_event_get_label(XCB_KEY_PRESS);
	check("xcb_event_get_label", label != NULL &&
	    strcmp(label, "KeyPress") == 0);

	/* xcb-image: an image of 32 bits per pixel in memory. */
	image = xcb_image_create(4, 4, XCB_IMAGE_FORMAT_Z_PIXMAP, 32, 24, 32,
	    32, XCB_IMAGE_ORDER_LSB_FIRST, XCB_IMAGE_ORDER_LSB_FIRST,
	    NULL, 0, NULL);
	check("xcb_image_create", image != NULL);
	if (image != NULL) {
		xcb_image_put_pixel(image, 2, 3, 0x123456);
		check("xcb_image put and get pixel",
		    xcb_image_get_pixel(image, 2, 3) == 0x123456);
		xcb_image_destroy(image);
	}

	/* xcb-icccm: size hints. */
	memset(&hints, 0, sizeof(hints));
	xcb_icccm_size_hints_set_min_size(&hints, 100, 50);
	check("xcb_icccm_size_hints_set_min_size",
	    (hints.flags & XCB_ICCCM_SIZE_HINT_P_MIN_SIZE) &&
	    hints.min_width == 100 && hints.min_height == 50);

	/* The other libraries: the program links with a function of each. */
	{
		void *functions[] = { (void *)xcb_key_symbols_alloc,
		    (void *)xcb_render_util_query_formats,
		    (void *)xcb_ewmh_init_atoms };
		size_t i;
		int found = 0;

		for (i = 0; i < sizeof(functions) / sizeof(functions[0]); i++)
			found += functions[i] != NULL;
		check("xcb-keysyms, xcb-render-util and xcb-ewmh", found == 3);
	}

	return failures != 0;
}
