# Device model and the FreeBSD driver shim

This document gives the design of the device model of MINIX-CS, and of a
shim that runs FreeBSD drivers (and, through the FreeBSD LinuxKPI, the Linux
DRM drivers of drm-kmod) in MINIX-CS driver processes. The first user is
the graphics (i915) of a ThinkPad T480. The sound of the T480 uses the
NetBSD drivers (`audio.md`); the device tree below shows the HDA devices
with their FreeBSD names as an example of a tree.

## The example: FreeBSD newbus

FreeBSD keeps all devices in one tree (newbus):

* A **device** (`device_t`) has a parent bus, a name and unit (`pcm0`), a
  driver, a softc (the state of the driver), and the instance variables that
  the parent gives (`ivars`: the PCI location, the HDA codec address).
* A **driver** has a method table (kobj). `device_probe`, `device_attach`,
  `device_detach`, `device_suspend` and `device_resume` come from
  `device_if.m`. A driver that is a bus also has the `bus_if.m` methods:
  `bus_alloc_resource`, `bus_setup_intr`, `bus_read_ivar`, and the
  methods that let children use the resources of the bus.
* A driver of a **multi-function device** adds a child device for each
  function, and newbus attaches drivers to the children. For example:

  ```
  pci0
   +- hdac0          (HDA controller, PCI 00:1f.3)
   |   +- hdacc0     (codec 0: Realtek ALC257)
   |   |   +- hdaa0  (audio function group)
   |   |       +- pcm0 (speakers, headphones)  -> /dev/dsp0
   |   |       +- pcm1 (microphone)
   |   +- hdacc2     (codec 2: Intel HDMI/DP)
   |       +- hdaa1
   |           +- pcm2 (HDMI audio)            -> /dev/dsp2
   +- vgapci0        (graphics, PCI 00:02.0)
       +- drmn0      (i915 through LinuxKPI)   -> /dev/dri/card0
       +- (backlight, i2c buses of the display connectors)
  ```

* A device gives its functions to the system through **subsystems**: a
  character device (`make_dev`), sound (`pcm_register`), network
  (`ifnet`), input (`evdev`), disk (GEOM), backlight. One device can
  register with several subsystems.
* Devices that are not in a parent and child relation can depend on each
  other. The HDMI codec needs the display power wells of i915; Linux and
  drm-kmod use the component framework (`i915_audio_component`) for this.

## The MINIX-CS model

MINIX-CS keeps the same concepts. The difference is that drivers are
processes, and a failure of one process must not stop the others.

### D1. A device tree in a registry server

The registry is the `devman` server, extended. It keeps the system device
tree:

* a node for each device: the parent, the name and unit, the bus location
  and the PnP information (`vendor=0x8086 device=0x5917 class=0x030000`),
  the state (not attached, attached, failed), the driver process that owns
  the node;
* the **capabilities** of each node: a type (`drm`, `pcm`, `mixer`,
  `input`, `net`, `disk`, `backlight`, `i2c`), the device node or socket
  that gives it, and properties.

Users of the registry:

* RS: it starts the driver process for a device node that has no driver
  (the `pci_match` lines of the service configuration).
* `devinfo` and `devctl` (FreeBSD tools) for the tree.
* The `devd` event channel: an event for each change of the tree or of a
  capability. libudev-devd (as on FreeBSD) gives libudev to libinput,
  wlroots, Mesa and the X server. This is the hot plug for Wayland.
* A file system view in `/sys/devices`-style form through vtreefs (devman
  already uses vtreefs).

Status: in work. Done:

* The event channel `/dev/devctl` (major 137), which devman serves. One
  process reads it (devmand). A read waits until an event comes. The
  events are lines: `ADD PATH ID`, `REMOVE PATH ID`, `ATTACH PATH ID
  LABEL` and `DETACH PATH ID LABEL`.
* The PCI functions in the tree. devman publishes the DS key
  `devman.tree` when its tree exists. The PCI server subscribes to it, and
  adds the node `pci0` and a child node for each function
  (`pci0:BUS:SLOT:FUNCTION`), with the files `vendor`, `device`,
  `subvendor`, `subdevice`, `class`, `location` and `description`. When a
  driver reserves a function, the PCI server sends `DEVMAN_SET_DRIVER`:
  the file `driver` gives the label of the driver, and devman sends an
  `ATTACH` event. When the driver stops, devman sends a `DETACH` event.
* `DEVMAN_SET_DRIVER` is asynchronous, and devman does not reply. The PCI
  server sends it while it serves RS, and RS is the signal manager of
  devman. A synchronous request waits for ever if devman has a signal that
  RS did not handle yet (for example the SIGTERM of a shutdown).
* Only the process that added a node can delete it or set its driver.
* libdevman has functions for bus drivers that give an error and do not
  stop the process when devman does not answer: `devman_node_add()`,
  `devman_node_del()` and `devman_node_set_driver()`.

To do: the capabilities, the events in the format of the FreeBSD `devd`,
`devinfo`, and RS starts the drivers from the tree.

### D2. A driver process hosts a subtree

A **device host** is a driver process that owns one node of the bus (for
example one PCI function) and all the children that its driver adds.

* The children of a device share its hardware: registers, interrupts,
  DMA memory. In FreeBSD they call the parent through `bus_*` methods, which
  are function calls. In MINIX-CS these calls stay function calls in the
  same process: the newbus code runs in the device host.
* The device host tells the registry about each node that it adds, and
  about each capability.
* If the device host fails, RS restarts it; the registry removes the nodes
  of the subtree and their capabilities, and sends `devd` events. The rest
  of the system continues.
* A device host gets the resources of its node only: the PCI server gives
  access to the BARs and the configuration space of the function, the
  kernel gives the interrupt (`sys_irqsetpolicy`), VM maps the registers
  (`vm_map_phys`) and gives DMA memory (memory objects, see `amd64.md` D8).
  Later, the IOMMU limits the DMA of the device to its memory objects.

### D3. Capabilities go through the MINIX subsystems

A device host gives each capability through the normal interface of its
type, so that programs need no change:

| Capability | MINIX-CS interface | Library |
|---|---|---|
| Graphics | Character device `/dev/dri/*`, DRM `ioctl` (`drm.md`) | libdrmcore |
| Sound | Character devices `/dev/audio*`, `/dev/sound*`, `/dev/mixer*`, NetBSD `audio(4)` (`audio.md`) | libnbkpi, the NetBSD audio layer |
| Input | Character device `/dev/input/event*`, evdev | libinputdriver (evdev) |
| Network | Socket driver interface (`libnetdriver`) | libnetdriver |
| Disk | Block device (`libblockdriver`) | libblockdriver |
| Backlight | Character device, FreeBSD `backlight(9)` `ioctl` | |

One device host can register several types. VFS sends each request to the
host by the major and minor number that the host published (as the drivers
do now through DS and `mapdriver`).

### D4. Dependencies between device hosts

A dependency that is not a parent and child relation uses a small IPC
protocol between the two hosts. The registry tells each host the endpoint of
the other when both are attached.

The first case is the audio component of i915: the HDA host calls the i915
host for `get_power`, `put_power`, `get_eld` and `sync_audio_rate`. The shim
gives `component_add` and `component_bind_all` of LinuxKPI on top of this
protocol. If the i915 host fails, the HDA host gets an error from the
protocol, and the HDMI output stops; the speakers continue.

## The FreeBSD driver shim

The shim is a library (`libfbsdkpi`) that a device host links. It gives the
FreeBSD kernel programming interface on MINIX-CS:

| FreeBSD KPI | MINIX-CS implementation |
|---|---|
| newbus, kobj, devclass (`subr_bus.c`, `subr_kobj.c`) | The FreeBSD code, nearly without changes, in the process. Each node goes to the registry. |
| `bus_space` (MMIO, I/O ports) | Memory mapped by `vm_map_phys`; `sys_in*` and `sys_out*` for ports. |
| `bus_dma` | Memory objects of VM: contiguous, below 4 GB, with the physical addresses of the pages. |
| PCI (`pci_read_config`, MSI) | The PCI server; MSI through the kernel when it supports MSI. |
| Interrupts (`bus_setup_intr`, ithreads) | A thread that receives the interrupt notifications and runs the handlers. |
| `malloc(9)`, `uma(9)` | Wired memory of the process; `uma` zones on `malloc(9)`. |
| `mtx`, `sx`, `rwlock`, `condvar`, `sleep`/`wakeup` | POSIX threads (kernel threads of MINIX-CS). |
| `callout`, `taskqueue`, `kthread` | Threads and timers of the process. |
| `sysctl` | A tree in the process, published through the MIB server. |
| `make_dev`, `cdevsw` | libchardriver; `d_ioctl`, `d_read`, `d_write`, `d_poll`, `d_mmap_single` map to the requests of VFS. |
| Firmware (`firmware(9)`) | Files in `/lib/firmware` (the directory of Linux), read by the host. |

**The implementation.** `minix/lib/libfbsdkpi` has two parts:

* The FreeBSD part: the FreeBSD files (`subr_kobj.c`, `subr_bus.c`,
  `subr_taskqueue.c`, `subr_rman.c`, `subr_sbuf.c`, `subr_hints.c`,
  `subr_eventhandler.c`) and the files of the shim that use the FreeBSD
  kernel headers (`kern.c`, `lock.c`, `thread.c`, `callout.c`, `stubs.c`).
  They are compiled as a FreeBSD kernel module (`_KERNEL`, `KLD_MODULE`,
  `__FreeBSD__`) with the FreeBSD headers only (`-nostdinc`). The FreeBSD
  files do not change.
* The host part (`host.c`, `host_pci.c`): memory, output, POSIX threads,
  wait queues, the PCI server, physical memory and interrupts, with the
  headers of MINIX-CS. `fbsdkpi_host.h` is the interface
  between the two parts. It uses only the basic C types.

Some FreeBSD kernel functions have the name of a libc function with
different arguments, for example `malloc(9)` and `printf`. The compiler
includes `fbsdkpi_rename.h` before each FreeBSD file. It gives these
functions a different symbol name (`#pragma redefine_extname`), thus libc
keeps its own functions in the same process.

The FreeBSD files are in `sys/external/freebsd/sys`, with the same paths
as in FreeBSD. `sys/external/freebsd/FILES` lists them, and `import.sh`
copies them from a FreeBSD source tree (`VERSION` gives the version).
The library installs the headers in `/usr/include/fbsdkpi`, with the paths
that FreeBSD code uses (`machine/` for `amd64/include`). A program calls
`fbsdkpi_init()` first: it runs the `SYSINIT` functions in their order.
`harness/mxh/suites.py` (`FBSDKPI_CC`) gives the compiler flags.

The parts that work now:

| Part | How |
|---|---|
| kobj, newbus, devclass, `rman`, `sbuf`, `eventhandler` | The FreeBSD files. `DRIVER_MODULE` registers the driver at once (no kernel linker). |
| `curthread`, the process (`proc.c`) | Each POSIX thread gets a `struct thread`. All threads are in the thread list of one `struct proc` (`proc0`) with the process ID of the process; `allproc` has only `proc0`. `pfind()` and `tdfind()` find the process and its threads, thus LinuxKPI finds the task of a thread ID. A `struct thread` stays in the list when its thread ends, with the state `TDS_INACTIVE`. |
| `ticks`, `jiffies` (`clock.c`) | The FreeBSD file `kern/subr_ticks.S` gives `ticks`, `ticksl` and the Linux `jiffies` (one variable). A clock thread sets the counter from the uptime of the process at each tick (`hz` is 1000). |
| Machine values (`machdep.c`) | `cpu_vendor_id`, `cpu_id`, `cpu_feature` and `cpu_clflush_line_size` come from `cpuid`; `physmem` comes from `sysconf()`. `fpu_kern_enter()` does nothing: the kernel saves the FPU state of each thread. |
| Atomic operations | The FreeBSD `machine/atomic.h`, included without `_KERNEL` (the shim replaces `machine/atomic.h`): the store-load barrier of `atomic_thread_fence_seq_cst()` then writes the red zone of the stack, not the per-CPU data at `%gs`. |
| The virtual CPU: `PCPU`, `DPCPU`, critical sections, spin mutexes | A process has no per-CPU area (`%gs`). The shim shows FreeBSD code one CPU: `mp_ncpus` is 1, `curcpu` is 0, and `PCPU_GET()` and `DPCPU_GET()` address one static `struct pcpu` (the shim replaces `machine/pcpu_aux.h`). A critical section holds the CPU lock of the host part, thus critical sections exclude each other, as on a kernel with one CPU. A spin mutex enters a critical section, as in FreeBSD. A thread must not sleep in a critical section: the sleep queues stop the program (panic). `mi_switch()` releases the thread lock. `sched_bind()` accepts CPU 0 only. The other threads of the process run in parallel on all CPUs. |
| Epochs (`ck_epoch`), `pctrie`, group taskqueues | The FreeBSD files `contrib/ck/src/ck_epoch.c`, `kern/subr_pctrie.c` and `kern/subr_gtaskqueue.c`. The RCU of LinuxKPI uses one epoch record for the virtual CPU. |
| `mutex(9)` | The owner and the flags are in `mtx_lock`, as in FreeBSD. A thread that finds the mutex owned waits in a wait queue of the host part. The owner can destroy the mutex, as in FreeBSD. |
| Sleep queues (`sys/sleepqueue.h`), `sleep(9)`, `wakeup(9)`, `pause(9)`, `condvar(9)` | A wait channel has a queue of threads in a chain; the lock of the chain is a wait queue of the host part. `sleepq_signal()` and `sleepq_broadcast()` remove threads from the queue, thus `wakeup_one()` wakes up one thread. `sleep(9)` and `condvar(9)` use the sleep queues, as in FreeBSD. The threads get no signals. An interruptible sleep (`PCATCH`, `cv_wait_sig()`) also ends with `EINTR` when the character driver interrupts the worker of a request that VFS cancels (the `TDA_SIG` bit of `td_ast`). |
| `sx(9)`, `rwlock(9)` | The lock word is as in FreeBSD (the owner, or the number of shared owners). A thread that cannot take the lock sets the waiters bit and waits in the wait queue of the lock word. Shared owners do not wait for exclusive waiters. |
| `kthread(9)`, `taskqueue(9)`, software interrupts | A POSIX thread for each kernel thread; the FreeBSD `subr_taskqueue.c`. |
| `callout(9)` | One callout thread, with the rules of FreeBSD for the lock of a callout, `callout_stop` and `callout_drain`. |
| `malloc(9)`, `contigmalloc(9)`, `kmem(9)` (`host_mem.c`) | Kernel memory is wired: it comes from `mmap()` with `MAP_PREALLOC`, thus `vtophys()` (`pmap_kextract()`, `sys_vumap()`) of a new buffer works. A block of at most one page has a size class (a power of two) and is in one page, thus it is physically contiguous. A larger block has its own pages. `contigmalloc()` uses `MAP_CONTIG` with the lowest physical limit of VM (1 MiB, 16 MiB, 4 GiB) that is not above `high`; the alignment can be a page or 64 KiB. A table of pages gives the kind of each block, thus `free()` frees all kinds of blocks and `malloc_usable_size()` works. The cache mode of `kmem_alloc_attr()` has no effect. `kmem_alloc_contig()` and `kmem_alloc_attr()` give wired pages of the direct map of the shim (`vmpage.c`), thus `virt_to_page()` and `free_pages()` of LinuxKPI work for the memory of `__get_free_pages()`. Only memory below a limit under 4 GiB comes from `contigmalloc()`. |
| UMA zones (`uma.c`) | A zone has no cache: each allocation comes from `malloc(9)` and calls the init and ctor functions; each free calls dtor and fini. `uma_zone_set_max()` limits the items. Cache zones use their import and release functions. Per-CPU zones and SMR zones are not available. |
| `counter(9)` | One 64-bit value; an addition is an atomic operation. The shim replaces `machine/counter.h`. |
| `make_dev(9)` (`cdev.c`) | The shim keeps the devices of the process in a list by name, with references (`dev_ref()`, `dev_rel()`). `fbsdkpi_cdev_find()` finds a device. Each device has a minor (the order of `make_dev()`, from 0; `fbsdkpi_cdev_minor()`) and a vnode. The device nodes are not made yet: a program makes them with `mknod`. |
| Character driver (`host_cdev.c`, `cdev.c`) | `fbsdkpi_cdev_task()` runs the character driver of the process (libchardriver) on the calling thread. Each open makes a `struct file` and a clone device (`CDEV_CLONED`) with a minor of its own, as devfs makes a file: `d_fdopen()` can replace the file operations (LinuxKPI does), else the file operations call the `cdevsw`. `devfs_set_cdevpriv()` keeps private data for each open; the last reference of the file calls `fo_close()` (`d_close()` at the last close of the device, or at each close with `D_TRACKCLOSE`) and the destructor. Four worker threads run the opens, closes, reads, writes and ioctls, because a request can wait; the leader sends the replies (VFS accepts replies only from the endpoint of the driver). For read and write, `uiomove(9)` copies with the grant of VFS. For ioctl, the data goes through the grant as in FreeBSD, and `copyin(9)` and `copyout(9)` of the addresses in the data copy from the user process (`sys_datacopy()`; the service needs `VIRCOPY`). A cancel of VFS interrupts the sleep of the worker. `select(2)` calls `fo_poll()` on the leader; `selrecord(9)` records the file, and `selwakeup(9)` sends the late select reply. |
| `qsort_r()`, `sglist(9)` | The FreeBSD files `libkern/qsort_r.c` and `kern/subr_sglist.c`. |
| `unr(9)` unit numbers, `backlight(9)` | The FreeBSD files `kern/subr_unit.c` and `dev/backlight/backlight.c`. A backlight device (LinuxKPI `backlight_device_register()`, i915 for the panel of an eDP output) is a character device `backlight/backlightN` with the ioctls of `backlight(9)`. |
| Kernel virtual addresses: `kva_alloc(9)`, `pmap_qenter(9)` (`vmpage.c`) | `kva_alloc()` reserves an address range with no access. `pmap_qenter()` puts the pages into a new memory object of VM and maps the object over the range; `pmap_qremove()` reserves the range again. LinuxKPI `vmap()` and `vmap_pfn()` use them. |
| PCI bus (`pci.c`) | A bus driver `pci` on the root bus. `fbsdkpi_pci_init()` attaches it. Its children are the devices that the PCI server gives to the service (the `pci device` lines of its configuration): the shim reserves each device. The `pci_if.m` methods read and write the configuration space through the PCI server. The PCI server configures the BARs and the IRQ lines. The ivars of a device are a `struct pci_devinfo`, as in FreeBSD: `cfg` has the configuration, and the resource list has an entry for each memory BAR and for the IRQ line. `pci_reserve_map()` reserves an entry in the `rman` of the bus; `bus_alloc_resource()` reserves the entry first and then takes it from the resource list, thus LinuxKPI (which reads the resource list) and FreeBSD drivers use the same resources. `PCI_GET_ID()` gives the routing ID (bus, slot, function). `pci_find_bsf()`, `pci_find_dbsf()`, `pci_find_class_from()` and `pci_find_base_class_from()` find the devices of the service; `pci_find_bar()` gives the BARs. The PCI server does not give the bridges: `pci_find_pcie_root_port()` gives `NULL`. |
| Host bridge (`hostb.c`) | The FreeBSD driver `hostb` (`dev/pci/hostb_pci.c`) attaches to each host bridge (class 6/0) of the PCI bus. LinuxKPI names a `struct pci_dev` with the name of its device, thus a device that a Linux driver finds with `pci_get_domain_bus_and_slot()` must have a driver: i915 reads the configuration registers of the host bridge 0:0.0. The shim does not reserve a bridge in the PCI server: other services can use it also. `pci.c` refers to the driver, thus each program with the PCI bus has it. |
| vgapci bus (`vgapci.c`) | The FreeBSD driver `vgapci` (`dev/pci/vga_pci.c`) attaches to each display device of the PCI bus, and gives the PCI interfaces of the device to its children. LinuxKPI registers a DRM driver (the PCI driver name `drmn`, for example i915) with the devclass `vgapci`: the DRM driver attaches to the vgapci device. Its ivars are the ivars of the PCI device, thus `is_pci_device()` accepts it. `pci.c` refers to the driver, thus each program with the PCI bus has it (no kernel linker). The shim has no BIOS emulator: the stubs of `x86bios` do not run the option ROM again. `pmap_mapbios()` maps the BIOS area through VM, if the service may use it. |
| `bus_space(9)` for memory | `bus_alloc_resource()` of a memory BAR maps it into the process (`vm_map_phys()`). The tag is `X86_BUS_SPACE_MEM` and the handle is the virtual address, thus the FreeBSD `bus_space` functions of `machine/bus.h` work. |
| `bus_dma(9)` (`busdma.c`) | The FreeBSD files `x86/x86/busdma_machdep.c` and `kern/subr_bus_dma.c`, with a back end of the shim. There is no IOMMU: a bus address is a physical address. `bus_dmamem_alloc()` gives contiguous memory below the `lowaddr` of the tag (`alloc_contig()`). A load finds the physical address of each page (`sys_vumap()`). A part of a buffer that does not agree with the tag (above `lowaddr`, or not aligned) goes through a bounce buffer of the map; `bus_dmamap_sync()` copies it. A load does not wait for bounce memory. |
| `firmware(9)` (`firmware.c`) | `firmware_get()` gives an image that a driver registered, else it reads the file of the image from `/lib/firmware`, the directory of Linux. The names of `request_firmware()` of LinuxKPI (for example `i915/kbl_dmc_ver1_04.bin`) are paths in it. Two requests of an image share the data. A name with `..` or an absolute name gives an error. |
| Interrupts | `bus_setup_intr()` starts an interrupt thread. The thread sets the IRQ policy: the kernel sends the notifications of the hook to the thread. For each interrupt the thread runs the filter and the handler, then enables the IRQ line again. `bus_teardown_intr()` stops the thread. |

These parts are not done yet: `sysctl(9)` nodes are not published, the
kernel environment and the device hints are empty, `devctl` events and
`make_dev(9)` devices are not published in `/dev`, vnodes other than
those of devices and of shmem files, `knote(9)` and `backlight(9)` are
not available (a call of a function of `notyet.c` stops the program),
the file descriptors are only those of the user process of an ioctl
(L6.1), `epoch(9)` sections have no
effect, I/O port BARs and MSI are not available, and the extended
capabilities of PCI Express are not read. The `fbsdkpi` suite of the harness checks the parts that work.

**LinuxKPI.** The i915 driver of drm-kmod is Linux code. FreeBSD runs it on
LinuxKPI (`sys/compat/linuxkpi`), which is written on top of the FreeBSD KPI.
The shim builds LinuxKPI from the FreeBSD sources on top of `libfbsdkpi`.
Then drm-kmod builds without changes to i915:

```
 i915 (drm-kmod)  ->  DRM core (drm-kmod)  ->  LinuxKPI  ->  libfbsdkpi  ->  MINIX-CS
```

The DRM core of drm-kmod replaces `libdrmcore` of `drm.md` for these hosts.
The `ioctl` interface is the same, so libdrm and Mesa see no difference
between virtio-gpu and i915.

The core of LinuxKPI is `linux_compat.c`: the other files need it (the
root device, the lists of PCI drivers, `current`, completions). It uses
many FreeBSD kernel services: locks, sleep queues, UMA zones, pages and
`pmap`, character devices and files. The work has these steps:

| Step | Work | Test |
|---|---|---|
| L1 | The kernel services in `libfbsdkpi` that the core of LinuxKPI uses: `sx(9)`, `rwlock(9)`, `condvar(9)`, sleep queues, UMA zones on `malloc(3)`, `contigmalloc(9)`, `pmap_kextract()`, `counter(9)`, epochs (`ck_epoch`), `pctrie`, group taskqueues, and the `pci_find_*` functions of the PCI bus. | `fbsdkpi` suite |
| L2 | `liblinuxkpi` (`minix/lib/liblinuxkpi`): the core files of LinuxKPI, compiled as a FreeBSD kernel module on `libfbsdkpi`. The headers are in `/usr/include/fbsdkpi/compat/linuxkpi`; `LINUXKPI_CC` in `harness/mxh/suites.py` gives the flags. A program links statically with `-llinuxkpi -lfbsdkpi -lsys -lpthread`. Character devices, files and the mapping of pages stop the program until L4 and L5. | `fbsdkpi` suite (`lkpi.c`) |
| L3 | A Linux PCI driver for the `edu` device in a service (`harness/guest/fbsdkpi/lkpi_edu.c`): `pci_register_driver()` with `module_init()`, `pci_enable_device()`, `pci_request_regions()`, `pci_iomap()`, `request_irq()` with work from the handler, completions, `dma_set_mask_and_coherent()` and `dma_alloc_coherent()` with the DMA engine of the device, and the remove at `pci_unregister_driver()`. | `fbsdkpi` suite |
| L4 | Character devices: a `make_dev(9)` device of the process is a device of a MINIX-CS character driver; `open`, `close`, `read`, `write`, `ioctl` and `select` go to the file operations and the `cdevsw` of the driver (`harness/guest/fbsdkpi/cdev_drv.c`). `mmap` goes with L5. | `fbsdkpi` suite (`cdev.sh`) |
| L5 | Pages and VM objects for the buffers of DRM (GEM), and their `mmap` through memory objects of VM (`CDEV_MMAP`). Done in VM: a driver sets the pages of an object to RAM pages of a different object or to device memory (`VM_MEMOBJ_LINK`, `VM_MEMOBJ_SETPHYS`, `VM_MEMOBJ_ALLOC`, see `drm.md`). Done in `libfbsdkpi` (`vmpage.c`): `vm_page` structures for pages that VM allocates in chunks, a direct map of these pages, VM objects with pages, the device pager (`cdev_pager_allocate`, `d_mmap`) and `mmap` of a `cdevsw` device (`d_mmap_single`, `d_mmap`). A page that a process maps stays with the process when the driver frees it. Done in LinuxKPI: `mmap` of a Linux character device with a fault handler (`vm_operations_struct`, `vmf_insert_pfn`, the `OBJT_MGTDEVICE` pager), device memory as fictitious pages of a registered range (`vm_phys_fictitious_reg_range`), and `io_remap_pfn_range` (the scatter/gather pager). The shim gets all the pages of a mapping when the process maps it: it calls the fault handler for each page then. The shim is the pager of each memory object that it maps (`vm_memobj_pager()`, see `drm.md`): `pmap_remove_all()` and `cdev_mgtdev_pager_free_pages()` (thus `unmap_mapping_range()` and `zap_vma_ptes()` of LinuxKPI) revoke the pages in VM, and the next access of a process goes to the fault handler of the VM object in a worker thread. The memory object keeps a reference of the VM object while it has mappings, as a map entry of FreeBSD does; VM tells the shim when the last mapping goes (`VM_MEMOBJ_UNMAPPED`). The memory attribute of the VM object (`vm_object_set_memattr()`, thus `pgprot_writecombine()` and `pgprot_noncached()` of LinuxKPI) gives the cache mode of the mappings in VM (`vm_memobj_cache()`): write-back, write-combining or uncached. To do: memory attributes in the mappings of the driver (`pmap_mapdev_attr()`, `ioremap_wc()`). | A mapped buffer (`memobj_phys.sh`, `vmmap.sh`, `lkmmap.sh`) |
| L6.1 | `libdrmkpi` (`minix/lib/libdrmkpi`): the DRM core of drm-kmod (`sys/external/drm-kmod`, branch 6.12-lts), with the scheduler, the display helpers, dma-buf and the video helpers, compiled on LinuxKPI. The headers are in `/usr/include/fbsdkpi/drm-kmod`; `DRMKPI_CC` in `harness/mxh/suites.py` gives the flags. A program links statically with `-ldrmkpi -llinuxkpi -lfbsdkpi -lchardriver -lsys -lpthread`. The test driver `drmtest_drv.c` is a DRM driver on the `edu` device with KMS (a plane, a CRTC, a virtual encoder and connector), atomic mode setting and dumb buffers in shmem pages. The DRM devices have the major `DRM_MAJOR` (140). The shim keeps the minors 0 to 255 for the devices `drm/0` to `drm/255` that the DRM core makes (`fbsdkpi_cdev_fixed_minors()`), thus the MINIX-CS minor of a device is its DRM minor: MAKEDEV makes `/dev/dri/card0` (minor 0) and `/dev/dri/renderD128` (minor 128). The shim also gives each alias (`make_dev_alias`) a minor of its own. The descriptors of dma-buf and `sync_file` are files of the DRM major in the user process: `finstall()` of the shim makes them with `copyfd(2)` (`COPYFD_NEWCDEV`), and `fget()` finds the file of a descriptor with `COPYFD_CDEVMINOR`. `select(2)` of a dma-buf descriptor waits for the fences of the buffer, as in Linux: the descriptor is readable when the write fences have signaled, and writable when all fences have signaled. An `mmap` of a dma-buf descriptor maps nothing, as in FreeBSD: a program imports the descriptor (`DRM_IOCTL_PRIME_FD_TO_HANDLE`) and maps the GEM object. `drm_minix_init()` (`fbsdkpi/drm-kmod/drmkpi.h`) sets the fixed minors and changes `O_CLOEXEC` of MINIX-CS in the DRM ioctls to the value of FreeBSD. | `fbsdkpi` suite (`drmtest.sh`) |
| L6.2 | `libi915kpi` (`minix/lib/libi915kpi`): the i915 driver of drm-kmod (the files of the `i915kms` module without debugfs, fbdev emulation, PXP, the error capture and the 32-bit ioctls), on `libdrmkpi` with TTM and the buddy allocator. The shim finds the stolen memory of the GPU with the PCI quirks of FreeBSD (`pci_early_quirks.c` on `pci_cfgregread()`). MINIX-CS has no debugfs and no ACPI notifiers (`liblinuxkpi/linux_nofs.c`). The legacy GEM mmap ioctl (`DRM_IOCTL_I915_GEM_MMAP`, which the intel driver of Xorg uses) maps the object into the process that makes the ioctl: the shim's `vm_map_find()` gives the memory object to VM, and VM maps it into that process. For the GTT mmap, the i915 process registers the mappable GTT aperture as fictitious write-combining pages after the attach (`i915_aperture.c`): FreeBSD does this in the fbdev emulation, which MINIX-CS does not have. The GTT of gen2 to gen5 GPUs (the AGP driver of FreeBSD) is not available. The service `i915` (`minix/drivers/video/i915`, amd64) runs the driver on the display controllers (PCI class 3) and serves `/dev/dri`. The program is in `/usr/service`, because the root file system is small. Start it with `minix-service up /usr/service/i915 -dev /dev/dri/card0`, or set `i915=YES` in `/etc/rc.conf`: then `/usr/etc/rc` starts it at boot time if `/proc/pci` has an Intel display controller. The driver reads the DMC, GuC and HuC images from `/lib/firmware/i915`; the system does not have these files yet. To do: the firmware files and the tests on the T480. | `fbsdkpi` suite (`i915.sh`: the driver starts with no Intel GPU, and an open of `/dev/dri/card0` fails; `xintel.sh`: Xorg with the intel driver, and `i915gtt.c`: a GTT map, on a computer with an Intel GPU), then the T480 |

**Sound.** Sound does not use this shim. The HDA host runs the NetBSD HD
Audio driver and the NetBSD audio layer on a NetBSD kernel shim
(`libnbkpi`), and gives the NetBSD `audio(4)` interface. See `audio.md`.

## Order of work

1. The registry: extend devman with the device tree, the capabilities and
   the `devd` events.
2. `libfbsdkpi`: newbus, kobj, locks, malloc, `bus_space`, `bus_dma` (needs
   the VM memory objects), interrupts, `cdevsw`.
3. The HDA host with the NetBSD drivers (`audio.md`). QEMU has an HDA
   controller (`-device ich9-intel-hda -device hda-duplex`), so the
   harness can test it: play a file into the QEMU audio back end (a WAV
   file) and compare.
4. LinuxKPI and drm-kmod with i915 for the T480 (Kaby Lake, UHD Graphics
   620, PCI `8086:5917`). QEMU does not emulate i915, so the first tests are
   build tests and the tests of LinuxKPI parts in a guest program. The tests
   on the T480 come when the hardware harness (JetKVM and a power switch) is
   available.
5. The audio component between the i915 and HDA hosts (HDMI audio).

## Tests

* Registry: a guest program reads the tree, starts and stops a driver, and
  checks the `devd` events.
* Shim: guest programs for the locks, the callouts and taskqueues, and
  `bus_dma` on memory objects.
* HDA: the QEMU HDA device with a WAV back end.
* i915: build tests in the harness; hardware tests on the T480 later.
