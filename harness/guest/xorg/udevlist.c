/*
 * List the devices that libudev finds in the subsystems "input" and "drm",
 * with the properties that the X server and libinput read: the device
 * node, ID_INPUT_KEYBOARD, ID_INPUT_MOUSE, ID_INPUT_TOUCHPAD and the other
 * ID_INPUT_* properties, and ID_PATH of a DRM device.
 *
 * Output: one line for each device: "SUBSYSTEM DEVNODE NAME=VALUE ...".
 */
#include <stdio.h>
#include <string.h>

#include <libudev.h>

static void
list(struct udev *udev, const char *subsystem)
{
	struct udev_enumerate *e;
	struct udev_list_entry *dev, *prop;

	if ((e = udev_enumerate_new(udev)) == NULL)
		return;
	udev_enumerate_add_match_subsystem(e, subsystem);
	udev_enumerate_scan_devices(e);
	udev_list_entry_foreach(dev, udev_enumerate_get_list_entry(e)) {
		struct udev_device *d;
		const char *node;

		d = udev_device_new_from_syspath(udev,
		    udev_list_entry_get_name(dev));
		if (d == NULL)
			continue;
		node = udev_device_get_devnode(d);
		printf("%s %s", subsystem, node != NULL ? node : "-");
		udev_list_entry_foreach(prop,
		    udev_device_get_properties_list_entry(d)) {
			const char *name = udev_list_entry_get_name(prop);

			if (strncmp(name, "ID_", 3) == 0)
				printf(" %s=%s", name,
				    udev_list_entry_get_value(prop));
		}
		printf("\n");
		udev_device_unref(d);
	}
	udev_enumerate_unref(e);
}

int
main(void)
{
	struct udev *udev;

	if ((udev = udev_new()) == NULL) {
		printf("FAIL: udev_new\n");
		return 1;
	}
	list(udev, "input");
	list(udev, "drm");
	udev_unref(udev);
	return 0;
}
