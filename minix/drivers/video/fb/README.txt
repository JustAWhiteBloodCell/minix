Frame Buffer Driver
===================

Overview
--------

This is the driver for the frame buffer. It supports these devices:

	earm: the DM37XX (BeagleBoard-xM).
	i386: the Bochs display interface (PCI 1234:1111). QEMU ("-vga std"
	      and "-device bochs-display") and Bochs supply this device.

The common code is in fb.c. The code for each architecture is in
arch/<arch>/fb_arch.c.

Testing the Code
----------------

Starting up an instance:

minix-service up /service/fb -dev /dev/fb0 -args edid.0=cat24c256.3.50

The arguments take the following form:

	edid.X=L where X is the frame buffer device (usually 0) and L is
	the service label of the service to perform the EDID reading. In
	the example above, it's the EEPROM with slave address 0x50 on
	the 3rd I2C bus. If you want to use the defaults and skip EDID
	reading, you may omit the arguments.

On i386, there is no EDID reading. The driver sets a 32-bit mode with the
size from the "mode" argument, or 1024x768 if there is no argument:

minix-service up /service/fb -dev /dev/fb0 -args mode=1280x800

The FBIOGET_FSCREENINFO request gives the physical address of the
framebuffer in mmio_start. A client such as an X server can map it with the
PCI_IOC_MAP request on /dev/pci.
