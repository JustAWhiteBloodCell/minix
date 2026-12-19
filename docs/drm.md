# DRM: graphics with direct rendering

This document gives the design of the graphics stack of MINIX-CS: the Direct
Rendering Manager (DRM) and its first driver, virtio-gpu. The stack must
support X11 (LXQt) and Wayland compositors, with 3D acceleration.

## Goals

* The DRM interface of Linux and FreeBSD at the `ioctl` level, so that
  libdrm, Mesa, the X server (modesetting driver), wlroots, Weston and
  KWin run without MINIX changes.
* Kernel mode setting (KMS), with the atomic interface.
* GEM buffer objects, PRIME (dma-buf) sharing between processes and
  devices, and fences.
* Render nodes (`/dev/dri/renderD128`) for clients that draw but do not set
  modes.
* virtio-gpu on QEMU: 2D first, then 3D through virgl, then Vulkan through
  Venus.
* Later: drivers for real hardware (Intel i915) through the FreeBSD driver
  shim (see the device model design).

## What Wayland needs from MINIX-CS

Wayland compositors and clients use these capabilities. The DRM server alone
is not sufficient.

| Capability | Status | Note |
|---|---|---|
| DRM KMS, GEM, PRIME, sync objects | Missing | This design. |
| `SCM_RIGHTS` | Works | Clients send buffer descriptors to the compositor. |
| Shared memory: `shm_open`, `memfd_create` | Missing | `wl_shm` buffers. A memory object of VM (below). |
| `epoll`, `eventfd`, `timerfd`, `signalfd` | Missing | On top of `kqueue`, in VFS, as FreeBSD 13 does. |
| evdev input devices (`/dev/input/event*`) | Missing | libinput reads evdev. |
| Device discovery and hot plug (udev) | Missing | A `devd` event channel and libudev-devd, as on FreeBSD. |
| Seat management | Missing | seatd: it needs `VT_*` ioctls and DRM master transfer. |

## Architecture

```
  client (Mesa, libdrm)          compositor (wlroots, X server)
        |  ioctl, mmap                  |  ioctl, mmap, poll
        v                               v
  /dev/dri/renderD128           /dev/dri/card0
        \                             /
         +---- VFS (character device) +
                      |
               drm server: one process for each GPU
               +-------------------------------+
               | DRM core (libdrmcore)         |  ioctl decoder, GEM handles,
               |                               |  KMS objects, events, PRIME
               +-------------------------------+
               | device part: virtio-gpu       |  virtqueues, resources,
               |                               |  scanout, virgl contexts
               +-------------------------------+
                      |
               VM (memory objects), PCI, kernel (IRQ, grants)
```

* One server process for each GPU. The DRM state (GEM objects, CRTCs,
  planes, contexts) belongs to the device, so it stays in one process with
  the device driver. A failure of a driver does not stop other GPUs or the
  system. RS can restart the server; the clients get errors and open the
  device again.
* `libdrmcore` holds the code that all DRM servers share: the decoder of the
  DRM `ioctl` numbers and structures, the GEM handle table of each open file,
  the KMS object model and the atomic check, the event queue, PRIME.
  The drivers of drm-kmod (i915) use the DRM core of drm-kmod in its place
  (`libdrmkpi`, see `device-model.md`), with the same `ioctl` interface.
* A driver supplies a table of functions, as a `drm_driver` does in Linux.
* The server is a character driver of `libchardriver`, with `select` support,
  so that `poll`, `select` and `kqueue` work on the descriptors.

### Device nodes

| Node | Use |
|---|---|
| `/dev/dri/card0` | Primary node: KMS, DRM master. |
| `/dev/dri/renderD128` | Render node: GEM and command submission. No KMS. |
| `/dev/dri/controlD64` | Not supplied (Linux removed it). |

The minor number tells the server which node a descriptor uses. The DRM
master is the first open of the primary node, or the caller of
`DRM_IOCTL_SET_MASTER`. seatd gives the master to the compositor of the
active seat.

### ioctl transport

DRM structures contain user pointers (for example the array of connectors in
`drm_mode_get_resources`). The server must copy these arrays from and to the
caller. VFS already gives a character driver a grant for the main structure
of an `ioctl`. For the pointers in the structure, the server needs access to
the address space of the caller:

* VFS gives the driver a grant for the whole address space of the caller
  for the duration of the call (`CPF_INDIRECT` with the caller endpoint, as
  for `sys_safecopy` of a magic grant), or
* the server uses `sys_vircopy` with the caller endpoint. This needs a
  privilege for the DRM servers only.

The first choice keeps the privilege model of MINIX: the server gets access
only during a call of the caller.

## Memory: GEM objects and dma-buf

A GEM object is memory that the GPU and one or more processes use. The
copies of the previous design discussion apply: control messages are small
and copied, buffers are mapped once and then only their handles move.

VM gets a new capability: **memory objects**.

* A memory object is a set of pages with an owner and a reference count.
  Its pages can be normal memory, contiguous memory, memory below 4 GB, or
  device memory (a PCI BAR, for VRAM on real hardware).
* The owner can map the object into another process at an address that VM
  selects, with read or read-write access. VM keeps the object while a
  mapping or a reference exists.
* The owner can give the physical addresses of the pages to a device
  (for DMA), and can lock the pages.
* A holder can set the pages of an object:
  * `vm_memobj_link()` (`VM_MEMOBJ_LINK`): the pages of a different object
    that the holder holds. Thus a driver can map a buffer that it made
    into a user process, and a driver can put the pages of many buffers
    together in one object (as `vmap`).
  * `vm_memobj_setphys()` (`VM_MEMOBJ_SETPHYS`): device memory (a BAR or
    an aperture). The kernel must let the holder use the memory (the
    memory ranges of its privilege structure, as for `vm_map_phys()`).
    VM does not free device memory.

  * `vm_memobj_alloc()` (`VM_MEMOBJ_ALLOC`): new, clear pages at once.
    The pages can be contiguous (`MAP_CONTIG`), aligned to 64 KB
    (`MAP_ALIGNMENT_64KB`), below 4 GB (`MAP_LOWER4G`), and at or below a
    physical address that the holder gives (the DMA limit of a device).

  A process that maps a page already keeps its old page. The test is
  `harness/guest/fbsdkpi/memobj_phys.c` (`fbsdkpi` suite).
* A holder is a process: all threads of the process act for it.
* For `mmap(2)` of a character device, the driver gives an object and an
  offset in it (`CDEV_MMAP`). The driver can give a hold to the process
  that maps (`vm_memobj_give()`, `VM_MEMOBJ_GIVE`): the mapping takes the
  place of that hold. Thus the driver can release the object before VM
  maps it. The test is `harness/guest/regress/memobj_dev.c` (`regress`
  suite).

### Revoke and page faults of the driver

A GPU driver moves buffers: i915 evicts a buffer from the aperture, TTM
moves a buffer between VRAM and system memory. Then the mappings of the
old pages must go, and the next access of a process must get the new
pages from the driver. Linux does this with `unmap_mapping_range()` and
the fault handler of the mapping; LinuxKPI calls
`cdev_mgtdev_pager_free_pages()`, which removes the pages from all
mappings (`pmap_remove_all()`). VM gives two calls for this:

* `vm_memobj_revoke()` (`MEMOBJ_REVOKE`): a holder removes a range of
  pages from the object and from all mappings of the object. VM keeps a
  list of the regions that map each object, thus it finds the mappings
  without a walk of all processes. A process keeps a page that it copied
  (a written page of a private mapping).
* `vm_memobj_pager()` (`MEMOBJ_PAGER`): a holder becomes the pager of the
  object. A page fault on a page that the object does not have then goes
  to the pager: VM sends an asynchronous request (`VM_MEMOBJ_FAULT`, the
  object and the page) and suspends the process, as for a page of a file
  (`vfs_request()`). The pager sets the page (`MEMOBJ_SETPHYS`,
  `MEMOBJ_LINK` or `MEMOBJ_ALLOC`) and replies, or replies with an error:
  then the process gets `SIGSEGV`. An object without a pager gets a new
  clear page. The pager is a process: the requests go to the process of
  the thread that became the pager. When the object has no mappings and
  no holds for the next `mmap` (`vm_memobj_give()`), VM tells the pager
  (`VM_MEMOBJ_UNMAPPED`); the message can come late, thus the pager asks
  for the count (`vm_memobj_maps()`) before it drops its state. VM does not wait for the pager:
  a pager that does not reply stops only the processes that touch its
  pages.

The shim uses them as follows: `pmap_remove_all()` and
`cdev_mgtdev_pager_free_pages()` revoke the pages; the shim is the pager
of the objects of a device pager, and a fault request calls the fault
handler of the pager (`cdev_pg_fault`, `vm_operations_struct`) in a worker
thread. Thus the shim can also map a buffer without all of its pages, and
the pages come at the first access.

DRM uses memory objects as follows:

* `DRM_IOCTL_MODE_CREATE_DUMB`, `DRM_IOCTL_VIRTGPU_RESOURCE_CREATE` and the
  other create calls make a memory object. The handle in the open file
  refers to it.
* `mmap` of the DRM descriptor at the offset of `DRM_IOCTL_MODE_MAP_DUMB`
  maps the object into the caller. VFS sends `mmap` of a character device to
  the driver (the `CDEV_MMAP` request, `cdr_mmap` of libchardriver). The
  driver replies with an object that it holds and the offset in it. VM
  checks that the driver holds the object, and maps it into the caller.
* PRIME export (`DRM_IOCTL_PRIME_HANDLE_TO_FD`) gives a **dma-buf
  descriptor**: a VFS file that refers to the memory object. It can go to
  other processes through `SCM_RIGHTS`, and `mmap` of it maps the object.
  PRIME import gives a handle in another open file or another GPU.
* `memfd_create` and `shm_open` use the same memory objects. Then `wl_shm`
  and dma-buf use one mechanism.

### Cache mode of the mappings

A GPU reads many buffers directly from memory, not through the cache of
the CPU. Thus a driver maps such a buffer, or the aperture of the GPU,
with write-combining: the CPU collects the writes and sends them to
memory in large bursts, and does not keep the data in its cache.

* The kernel sets the page attribute table (PAT) of each CPU. Entry 1 (a
  page table entry with PWT and without PCD) is write-combining. The
  other entries have their values after a reset.
* A holder sets the cache mode of the mappings of a memory object
  (`vm_memobj_cache()`): write-back (the default), write-combining or
  uncached. VM puts it in the page table entries of all mappings of the
  object. The mode can change only while the object has no mappings and
  no holds for the next `mmap`.
* The shim gives VM the memory attribute of the VM object at each `mmap`
  (`vm_object_set_memattr()`). LinuxKPI sets it from `vm_page_prot` of
  the mapping (`pgprot_writecombine()`, `pgprot_noncached()`).

On i386, the kernel does not set the PAT: a write-combining mapping is
uncached.


* Implicit sync first: a GPU command that writes an object finishes before
  a scanout or a CPU map of the object. The server keeps a fence for each
  object.
* Then explicit sync: `drm_syncobj` and `sync_file` descriptors. A
  `sync_file` is a VFS file that becomes readable when its fence signals.
  `poll` and `kqueue` work on it (VFS `select` support of the DRM server).
* Page-flip and vblank events: `read` of the primary node gives
  `drm_event` records; the descriptor becomes readable when an event comes.

## virtio-gpu driver

The device part uses `libvirtio`, with two virtqueues (control and cursor).

### Stage A: 2D (no acceleration)

* Device commands: `GET_DISPLAY_INFO`, `RESOURCE_CREATE_2D`,
  `RESOURCE_ATTACH_BACKING`, `TRANSFER_TO_HOST_2D`, `SET_SCANOUT`,
  `RESOURCE_FLUSH`, `UPDATE_CURSOR`, `MOVE_CURSOR`, EDID.
* KMS: one CRTC, one primary plane and one cursor plane for each scanout,
  connectors from the display information, hot plug from the config change
  interrupt.
* Dumb buffers. The X server modesetting driver (with glamor off) and
  Weston with the pixman renderer work at this stage.

### Stage B: 3D through virgl

* The feature `VIRTIO_GPU_F_VIRGL`, and the commands `CTX_CREATE`,
  `CTX_ATTACH_RESOURCE`, `RESOURCE_CREATE_3D`, `TRANSFER_TO_HOST_3D`,
  `TRANSFER_FROM_HOST_3D`, `SUBMIT_3D`, `GET_CAPSET`.
* The `ioctl` interface of Linux virtio-gpu (`DRM_IOCTL_VIRTGPU_*`), so that
  the virgl Gallium driver of Mesa works without changes. Mesa makes the
  command stream; the server sends it to the host, and virglrenderer on the
  host draws with the GPU of the host.
* Fences on the control queue give the fences of the submissions.
* QEMU needs `-device virtio-vga-gl` (or `virtio-gpu-gl-pci`) and a display
  with OpenGL. The harness gets an option for it.

### Stage C: Vulkan through Venus, and blob resources

* `VIRTIO_GPU_F_RESOURCE_BLOB` and host-visible memory (a shared memory
  region in a PCI BAR) for zero-copy maps of host buffers.
* Venus capsets and contexts, for the Vulkan driver of Mesa.

## Order of work

1. VM memory objects, `CDEV_MMAP`, dma-buf descriptors, `memfd_create`.
   These help also LXQt (shared memory of Qt and X11 MIT-SHM).
2. `libdrmcore` with dumb buffers and legacy and atomic KMS, and the
   virtio-gpu 2D driver. Test: `modetest` and `kmscube` (software) from
   libdrm; the X server modesetting driver.
3. Mesa with the virgl driver, the `DRM_IOCTL_VIRTGPU_*` calls, fences.
   Test: `glxgears`, `kmscube`, piglit subsets.
4. The Wayland capabilities of the table above: `epoll` family, evdev,
   devd and libudev-devd, seatd. Test: Weston, then a wlroots compositor.
5. Venus and blob resources.
6. Real hardware drivers through the FreeBSD shim.

## Tests

* The harness starts QEMU with virtio-gpu and reads the scanout through the
  QEMU monitor (`screendump`), as the framebuffer smoke test does.
* libdrm tests (`modetest`, `drmdevice`), kmscube, and a guest program for
  each memory object and PRIME case: map, share through `SCM_RIGHTS`, close
  in any order, failure of the server.
