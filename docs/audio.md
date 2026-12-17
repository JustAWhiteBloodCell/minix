# Sound

This document gives the design of sound in MINIX-CS: the NetBSD HD Audio
driver and the NetBSD audio layer, in one MINIX-CS driver process.

## Goals

* Sound on the HD Audio controllers of PCs: the ThinkPad T480 (Realtek
  ALC257 and Intel HDMI/DP codecs) and QEMU (`ich9-intel-hda`,
  `hda-duplex`), which the harness uses for the tests.
* The audio interface of NetBSD (`audio(4)`, `sys/audioio.h`) for programs.
  The MINIX-CS userland is NetBSD, and the NetBSD audio programs and the
  NetBSD ports (`audioplay`, `audioctl`, `mixerctl`, SDL, OpenAL, mpv)
  use this interface. OSS programs use `libossaudio` of NetBSD, which
  changes the OSS calls into `audio(4)` calls.

## Decisions

### A1. NetBSD drivers, not FreeBSD drivers

The sound part of `device-model.md` used `snd_hda` and the pcm layer of
FreeBSD. MINIX-CS uses the NetBSD code instead:

* `sys/dev/hdaudio` (`hdaudio.c`: the controller, the command ring and the
  streams; `hdafg.c`: the audio function group, the widget tree, the
  mixer and the pin configuration) and `sys/dev/pci/hdaudio_pci.c`.
* `sys/dev/audio` (`audio.c`: the audio layer with the format conversion,
  the mixing of more than one process, and the `audio(4)` device files).

The userland and the system headers of MINIX-CS come from NetBSD, thus
the NetBSD code needs fewer changes, and the interface for programs is the
NetBSD interface. The NetBSD sources are from the `netbsd-10` branch; the
files stay at their NetBSD paths in `sys/`, without changes where possible.

The i915 driver stays on the FreeBSD shim and LinuxKPI (`device-model.md`).

### A2. One process for each controller

The driver process `hdaudio` has the PCI attachment, the controller, the
function groups of all codecs of the controller, and the audio layer for
each function group. The NetBSD code calls between these parts with
function calls, as in the NetBSD kernel. If the process fails, RS starts
it again; the programs get an error on their open files.

### A3. A NetBSD kernel shim

The library `libnbkpi` gives the NetBSD kernel functions that the drivers
use, on MINIX-CS:

| NetBSD kernel function | MINIX-CS implementation |
|---|---|
| autoconf (`config_found`, `device_t`, `cfattach`) | A small device list in the process. The attachment order is the NetBSD order: PCI, controller, codecs, function groups, audio. |
| `bus_space` (memory mapped registers) | `vm_map_phys` of the BAR from the PCI server. |
| `bus_dma` | Contiguous memory below 4 GB (`alloc_contig`), with its physical address. |
| PCI (`pci_conf_read`, `pci_intr_establish`) | libpci; the interrupt through `sys_irqsetpolicy`. The interrupt notification starts the interrupt thread, which calls the handler. |
| `kmem_alloc`, `kmem_zalloc` | `malloc` of the process. |
| `mutex`, `condvar`, `kthread` | libmthread threads. A thread runs until it waits; then the next thread runs. Each request of VFS gets a worker thread, thus a request can wait in `cv_wait_sig`. A cancel request stops the wait with `EINTR`. |
| `callout`, `softint` | The soft interrupt thread. The callouts use one timer of libsys. |
| `aprint_*` | `printf` to the log. |
| Device files (`cdevsw`, `fd_clone`) | libchardriver. Each open of an audio device makes a new minor number (`CDEV_CLONED`), as `fd_clone` makes a new file in NetBSD. |
| `select`, `kqueue` | The select requests of libchardriver. |

### A4. Device files

| File | Use |
|---|---|
| `/dev/audio0` | Play and record, with the default format (mu-law, 8000 Hz) at each open. |
| `/dev/sound0` | Play and record; the format stays from the last open. |
| `/dev/audioctl0` | Control: format and device information, no data. |
| `/dev/mixer0` | Mixer: volume and input selection. |

The major number is `NBAUDIO_MAJOR` (138). The minor numbers are those of
NetBSD: `sound` 0, `mixer` 16, `audio` 128 and `audioctl` 192, plus the
unit. `MAKEDEV audio0` makes the files. The open files get the minor
numbers 32 to 127 (`fd_clone`).

The older MINIX audio drivers (`es1370`, `es1371`, `sb16`) keep their
interface and the names `/dev/audio` and `/dev/mixer`.

## Order of work

1. Import the NetBSD sources. `libnbkpi` with autoconf, `bus_space`,
   `bus_dma`, PCI, interrupts, `kmem` and locks. The `hdaudio` process
   attaches the controller and the function groups. Test: on a node with
   `ich9-intel-hda` and `hda-duplex`, the process finds the codec of QEMU
   and its output and input pins.
2. The audio layer (`audio.c`) and the device files. Import `audioplay`,
   `audiorecord`, `audioctl`, `mixerctl` and `libossaudio`. Test: a
   program plays a known signal; the harness reads the WAV file of the QEMU
   audio back end and compares the samples.
3. Record, the mixer, more than one process at a time, `select`. The
   volume controls are tested on the T480 (step 4).
4. The T480: the ALC257 pin configuration and the HDMI codec, with the
   audio component of i915 (`device-model.md` D4).

## Status

Steps 1, 2 and 3 are done, except the mixer: the codec of QEMU in the
tests has no amplifiers, thus the volume controls are not tested. Programs
record at the sample rate, two programs can play at the same time (the
audio layer adds the samples), and `select` works for play and record. The `hdaudio` driver
(`minix/drivers/audio/hdaudio`) has the audio layer `audio.c`, and programs
play sound on `/dev/sound0` in QEMU. The NetBSD programs `audioplay`,
`audiorecord`, `audioctl` and `mixerctl` (`usr.bin/audio`,
`usr.bin/mixerctl`) and `libossaudio` are in the system. The programs open
`/dev/sound`, `/dev/audioctl` and `/dev/mixer` first, then the files of
unit 0.

Start the driver with `minix-service up /service/hdaudio -dev /dev/audio0`.

`libnbkpi` (`minix/lib/libnbkpi`) has these limits:

* The driver cannot send signals to processes, thus `FIOASYNC` has no
  effect.
* `sysctl` nodes are not available.
* The names of the codec vendors and products are not available:
  `hdaudio_verbose.c` uses the device tables of NetBSD 10, and
  `sys/dev/dev_verbose.c` reads the older tables of `pcidevs`.
* The control device `/dev/hdaudio0` is not available. Its `ioctl`
  requests give property lists in other memory of the caller, and an
  `ioctl` request of MINIX copies only the structure of the request.
* The driver links `libprop`. `libprop` uses some functions of `libc` that
  `libminc` does not have. The driver links `libc` after `libminc`.

## Tests

* The `audio` suite starts a node with the HD Audio controller of QEMU
  and the `wav` audio back end.
* Each step adds a check: the attachment, the played samples, the recorded
  samples, the mixer values, two programs at the same time.
