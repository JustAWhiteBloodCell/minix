/*
 * libxkbcommon 0.5.0 (external/mit/xorg/lib/libxkbcommon): keyboard maps
 * for Qt 5.15 and the X11 platform plugin.
 *
 * The check compiles the keymap of the rules "evdev", model "pc105" and
 * layout "us" from the XKB data of the system (xkeyboard-config), then
 * translates key codes: the key A gives "a", and "A" with Shift. The
 * library finds the data in the directory that the build gives
 * (DFLT_XKB_CONFIG_ROOT).
 */
#include <stdio.h>
#include <string.h>

#include <xkbcommon/xkbcommon.h>
#include <xkbcommon/xkbcommon-x11.h>

/* The evdev key code of A. X adds 8 to the evdev code. */
#define KEY_A	(30 + 8)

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
	struct xkb_rule_names names = { "evdev", "pc105", "us", NULL, NULL };
	struct xkb_context *ctx;
	struct xkb_keymap *keymap;
	struct xkb_state *state;
	xkb_keycode_t shift;
	char buf[8];

	ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
	check("xkb_context_new", ctx != NULL);
	if (ctx == NULL)
		return 1;

	keymap = xkb_keymap_new_from_names(ctx, &names,
	    XKB_KEYMAP_COMPILE_NO_FLAGS);
	check("compile the keymap evdev/pc105/us", keymap != NULL);
	if (keymap == NULL)
		return 1;

	state = xkb_state_new(keymap);
	xkb_state_key_get_utf8(state, KEY_A, buf, sizeof(buf));
	check("the key A gives \"a\"", strcmp(buf, "a") == 0);

	/* Left Shift has the evdev code 42. */
	shift = 42 + 8;
	xkb_state_update_key(state, shift, XKB_KEY_DOWN);
	xkb_state_key_get_utf8(state, KEY_A, buf, sizeof(buf));
	check("Shift and the key A give \"A\"", strcmp(buf, "A") == 0);

	check("keysym name of A", xkb_keysym_from_name("A",
	    XKB_KEYSYM_NO_FLAGS) == XKB_KEY_A);

	/* The program links with libxkbcommon-x11. Its functions need an X
	 * server; this check does not use one. */
	{
		void *f = (void *)xkb_x11_keymap_new_from_device;

		check("libxkbcommon-x11", f != NULL);
	}

	xkb_state_unref(state);
	xkb_keymap_unref(keymap);
	xkb_context_unref(ctx);
	return failures != 0;
}
