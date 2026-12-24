/*
 * xinputread: print the key, button and motion events that the X server
 * gives, for some seconds.
 *
 * Usage: xinputread SECONDS
 *
 * The program grabs the keyboard and the pointer on the root window, writes
 * "ready", then a line for each event: "key 38 down", "button 1 up",
 * "motion 512 384". The harness sends input through QMP and compares the
 * lines (the xorg suite in harness/mxh/suites.py).
 */
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#include <X11/Xlib.h>

int
main(int argc, char *argv[])
{
	Display *dpy;
	Window root;
	XEvent ev;
	time_t end;
	int seconds;

	seconds = argc > 1 ? atoi(argv[1]) : 10;
	alarm(seconds + 10);
	if ((dpy = XOpenDisplay(NULL)) == NULL) {
		printf("cannot open the display\n");
		return 1;
	}
	root = DefaultRootWindow(dpy);
	if (XGrabKeyboard(dpy, root, False, GrabModeAsync, GrabModeAsync,
	    CurrentTime) != GrabSuccess) {
		printf("cannot grab the keyboard\n");
		return 1;
	}
	if (XGrabPointer(dpy, root, False, ButtonPressMask | ButtonReleaseMask |
	    PointerMotionMask, GrabModeAsync, GrabModeAsync, None, None,
	    CurrentTime) != GrabSuccess) {
		printf("cannot grab the pointer\n");
		return 1;
	}
	XSync(dpy, False);
	printf("ready\n");
	fflush(stdout);

	end = time(NULL) + seconds;
	while (time(NULL) < end) {
		if (!XPending(dpy)) {
			usleep(20000);
			continue;
		}
		XNextEvent(dpy, &ev);
		switch (ev.type) {
		case KeyPress:
		case KeyRelease:
			printf("key %u %s\n", ev.xkey.keycode,
			    ev.type == KeyPress ? "down" : "up");
			break;
		case ButtonPress:
		case ButtonRelease:
			printf("button %u %s\n", ev.xbutton.button,
			    ev.type == ButtonPress ? "down" : "up");
			break;
		case MotionNotify:
			printf("motion %d %d\n", ev.xmotion.x_root,
			    ev.xmotion.y_root);
			break;
		}
		fflush(stdout);
	}
	return 0;
}
