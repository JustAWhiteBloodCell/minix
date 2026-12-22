# bhyve: design

This document tells how MINIX-CS gets bhyve, the hypervisor of FreeBSD. With
bhyve, MINIX-CS runs other operating systems in virtual machines. This is the
base of the Linux driver domains (`roadmap.md`, north star 2). The port is not
started. The section "Decisions" lists what the owner of the project must
select.

## Goals

* `bhyve` runs a Linux or FreeBSD guest with UEFI, virtio disks, a virtio
  network, a serial console and a frame buffer with VNC.
* More than one virtual CPU, and more than one virtual machine at the same
  time.
* Intel VT-x with EPT, and AMD-V with NPT.
* A PCI device of the computer goes to a guest through the IOMMU (VT-d,
  AMD-Vi). The device cannot write to memory outside the guest.
* The virtual CPUs are not tied to CPUs of the host (design principle 1 of
  `roadmap.md`).

Snapshots, live migration, nested virtualization and the `bhyveload` loader
of FreeBSD come later, or not at all.

## Source

FreeBSD 15.2, the same version as `sys/external/freebsd/VERSION`. UFS, the
drivers, ZFS and bhyve then have one version of the kernel interface, and
one import updates all of them.

| Part | Path in FreeBSD | Files | Lines |
|---|---|---|---|
| `vmm`, the kernel module for amd64: VT-x, AMD-V, the virtual local APIC, I/O APIC, HPET, PIT, PIC and RTC, the instruction emulation, the IOMMU and the PCI pass-through | `sys/amd64/vmm` | 65 | 31,000 |
| `vmm`, the part for all architectures: the device `/dev/vmm`, guest memory, statistics | `sys/dev/vmm` | 10 | 3,100 |
| `libvmmapi`: the library for the ioctls of `/dev/vmm` | `lib/libvmmapi` | 8 | 3,000 |
| `bhyve`: the device models and the loop of each virtual CPU | `usr.sbin/bhyve` | 161 | 65,300 |
| `bhyvectl` | `usr.sbin/bhyvectl` | | |

All parts have the BSD license. The code goes into the tree without changes,
as for UFS: `sys/external/freebsd` for the kernel parts, `external/bsd/bhyve`
for the programs and the library. The import script and the file list select
the files.

## How bhyve works on FreeBSD

* `bhyve` makes a virtual machine with `/dev/vmmctl`, and opens
  `/dev/vmm/NAME`. It maps the memory of the guest into its address space
  with `mmap(2)` of that device.
* `bhyve` starts one thread for each virtual CPU. The thread calls the ioctl
  `VM_RUN` in a loop. The kernel module enters the guest on the CPU of the
  thread, and handles most exits itself: the local APIC, the timers, the
  interrupt controllers and the MSRs. It returns from `VM_RUN` only for an
  exit that it cannot handle: a port or MMIO access of a device of `bhyve`,
  a halt, a shutdown.
* `bhyve` emulates the device, and calls `VM_RUN` again.
* Other threads of `bhyve` (the disk, network and VNC threads) put
  interrupts into the guest with ioctls (`VM_IOAPIC_ASSERT_IRQ`,
  `VM_LAPIC_MSI`). The module then stops the virtual CPU with an IPI if it
  runs on a different CPU.

## Structure on MINIX-CS

    bhyve process
      bhyve (device models)        threads: one per virtual CPU, disk, net, VNC
      libvmmapi (function calls, no ioctls)
      libvmm: sys/amd64/vmm, sys/dev/vmm on libfbsdkpi
          |  SYS_VMRUN, SYS_VCPU_KICK          |  open, mmap
          v                                    v
      kernel: VM and VCPU objects          VFS --> service vmm (/dev/vmmctl)
          |  nested page faults                     |
          v                                         v
      VM: guest spaces (EPT, NPT), guest memory as memory objects

    service iommu (later): VT-d and AMD-Vi, pass-through of PCI devices

| Part | Work |
|---|---|
| Kernel | Turns on VT-x or AMD-V on each CPU. Keeps a VM object and a VCPU object for each virtual CPU. Enters the guest and handles the exits that only the kernel can handle. Owns all state that protects the host. |
| VM | Keeps a guest space for each virtual machine: its nested page table (EPT or NPT) and the memory objects that give its memory. |
| Service `vmm` | Gives `/dev/vmmctl`. Makes and destroys virtual machines, keeps their names, and gives the right to use them to the process that opened the device. Small, one thread. |
| `bhyve` process | `bhyve`, `libvmmapi` and `libvmm`. Does all other work of the hypervisor. |
| Service `iommu` | The DMA remapping hardware, for the pass-through of PCI devices. |

### The `vmm` code runs in the process of `bhyve`

On FreeBSD, `vmm` is a part of the kernel. On MINIX-CS, it is a library
(`libvmm`) on `libfbsdkpi`, and `bhyve` links it. There are three places for
it:

| Place | Path of an exit that `bhyve` handles | Path of an exit of the local APIC | Parallel |
|---|---|---|---|
| In the kernel, as on FreeBSD | Kernel to `bhyve` | In the kernel | Yes |
| A service `vmm`, `bhyve` calls it with ioctls through VFS | Kernel to `vmm`, `vmm` to VFS, VFS to `bhyve`, and back | Kernel to `vmm` | Only with a thread of `vmm` for each virtual CPU |
| A library in `bhyve` | Kernel to the same thread of `bhyve` | Kernel to the same thread of `bhyve` | Yes |

The library is the selection:

* The 34,000 lines of `vmm` do not go into the kernel. A fault in the
  instruction emulation or in the emulated devices stops one virtual machine,
  not the system.
* An exit goes back to the thread that called `SYS_VMRUN`, on the same CPU,
  without IPC. This is design principle 1: the caller runs the code of the
  server on its own CPU.
* An exit of the local APIC costs a return to user mode, which `vmm` in the
  kernel does not need. The kernel handles the most frequent exits itself
  (see "The kernel"), and posted interrupts remove most exits of the local
  APIC on new CPUs.
* `bhyve` can already do everything with its own virtual machine on FreeBSD.
  Thus `vmm` in the same process gives `bhyve` no more rights. The kernel and
  VM keep the host safe from both.

`libvmmapi` keeps its functions. Its ioctls become calls into `libvmm`. Only
`vm_create`, `vm_open` and `vm_destroy` go to the service `vmm`. `bhyvectl`
can list and destroy virtual machines. Its other options need the state of a
different process, and come later.

### Separate from DRM and the drivers

`libvmm` uses only the core of `libfbsdkpi`: locks, threads, `callout(9)`,
`malloc(9)`, `uma(9)` and `kobj`. It does not use `liblinuxkpi`, `libdrmkpi`,
the PCI bus or the character devices of the shim.

* `libvmm` is in the `bhyve` process only. It is not in `i915` or in other
  drivers, and they are not in `bhyve`. A fault in DRM does not stop a
  virtual machine, and a fault in a virtual machine does not stop DRM.
* `bhyve` links `libfbsdkpi` as a static library, thus it gets only the
  object files that it uses.
* The build of `bhyve` fails if it needs a symbol of `liblinuxkpi`,
  `libdrmkpi` or of the PCI part of `libfbsdkpi`. This keeps the two apart.
* The core of `libfbsdkpi` becomes its own library (`libfbsdkpi_core`) if
  the static link does not keep them apart.

## The kernel

### VM and VCPU objects

| Call | Caller | Work |
|---|---|---|
| `SYS_VMCTL` (create, destroy) | Service `vmm` | Makes a VM object for an owner process, with the guest space that VM made. |
| `SYS_VCPU` (create, destroy) | Owner | Makes a VCPU object and a state page, which the kernel maps into the owner. |
| `SYS_VMRUN` | A thread of the owner | Enters the guest of a VCPU. Returns at an exit that user mode must handle. |
| `SYS_VCPU_KICK` | A thread of the owner | Stops a VCPU that runs on a different CPU, or sends the notification of a posted interrupt. |

The state page has the registers of the guest, the control fields that user
mode can change, the information of the last exit, and the descriptor of
posted interrupts.

### Hardware state

* **AMD-V.** The VMCB is memory. The kernel keeps the VMCB that the CPU uses.
  `libvmm` writes a copy in the state page. At `SYS_VMRUN`, the kernel copies
  the fields that changed, and keeps its own value in each field that
  protects the host.
* **VT-x.** The VMCS is not memory: only `VMREAD` and `VMWRITE` in kernel mode
  can change it. `vmx.c` calls `vmcs_read()` and `vmcs_write()` approximately
  100 times. A MINIX-CS version of `vmcs.h` and `vmx_cpufunc.h` keeps the
  fields in the state page: a write goes into a list, a read takes the value
  from the page. At `SYS_VMRUN`, the kernel writes the list into the VMCS. At
  the exit, it copies the exit fields and the guest registers to the page.
* The kernel accepts only the guest fields and the controls of a table. It
  sets the host state, the EPT or NPT pointer, the VPID or ASID, and the bits
  of the MSR and I/O bitmaps that protect the host. A bit that `libvmm` clears
  in a bitmap cannot let the guest use a port or an MSR of the host.

### Exits that the kernel handles

| Exit | Work |
|---|---|
| External interrupt | The kernel handles the interrupt of the host. If the scheduler selects a different process, the VCPU waits in `SYS_VMRUN`. It does not go back to user mode. |
| NMI, machine check | The kernel handles them as on the host. |
| Nested page fault in a memory region | VM gives the page, and the kernel enters the guest again (see "Guest memory"). |
| Nested page fault outside the memory regions | Goes to user mode: an MMIO access for `vmm` or `bhyve`. |
| `SYS_VCPU_KICK` | Goes to user mode, which then puts the pending interrupts into the guest. |
| All other exits | Go to user mode, to `vmx.c` or `svm.c`. |

Later, the kernel can handle more exits itself, for example `CPUID` and the
timer of the local APIC, if measurements show that they cost too much.

### State that the kernel saves

* The MSRs that the guest changes (`LSTAR`, `STAR`, `SF_MASK`,
  `KERNEL_GS_BASE`, `PAT`). `vmx_msr.c` does this with `rdmsr` and `wrmsr`. On
  MINIX-CS the kernel does it, and the shim versions of `rdmsr` and `wrmsr`
  read and write values in the state page.
* The FPU state of the guest. A VCPU object has its own FPU area, separate
  from the area of the thread. The kernel saves the FPU state with `FXSAVE`
  (`zfs.md`, section 5), thus the guest gets no `XSAVE` and no AVX in `CPUID`.
  `XSAVE` in the kernel is a separate work item.
* `VMXON` on each CPU at the first `SYS_VMRUN` on that CPU. The boot option
  `vmm=0` turns off the support.

### Threads and CPUs

A VCPU is a thread of `bhyve`. It is a normal thread, and the scheduler can
move it to any CPU.

* VT-x: a VMCS is active on one CPU. When the thread moves to a different
  CPU, the kernel does `VMCLEAR` on the old CPU first (an IPI if necessary),
  as it does for the FPU state. This is rare: the scheduler keeps a thread on
  its CPU when it can.
* AMD-V: the VMCB has no such rule. The kernel sets a new ASID or flushes the
  TLB of the guest after a move.
* The big kernel lock: the kernel releases it before it enters the guest, as
  before a return to user mode. A guest that runs does not stop the kernel
  on other CPUs.
* `bhyve -p` ties a VCPU to a CPU. It stays an option for tests. It is not the
  default.

## Guest memory

* The memory of a guest is a memory object of VM (`memobj.c`). `bhyve` maps it
  into its own address space for the device models. VM maps it into the guest
  space at the guest physical address.
* VM writes the nested page table of the guest space. The NPT of AMD-V has the
  format of a normal page table. The EPT of VT-x has a different format: VM
  gets a second set of `pt_*` functions for it.
* The kernel keeps a short list of the memory regions of each guest. A nested
  page fault in a region goes to VM, as a page fault of a process. A fault
  outside the regions goes to user mode at once, without VM. MMIO is
  frequent, thus this path must be short.
* First step: VM gives all pages of the guest at the start, as `bhyve -S`
  does on FreeBSD. A guest then has no nested page faults for its memory.
  The pass-through of PCI devices also needs this.
* When VM removes a page from a guest space, the kernel does `INVEPT` or a
  flush of the ASID on all CPUs that ran the guest.
* `vmm_mem.c` and `ept.c` / `npt.c` use the VM system of FreeBSD (`vmspace`,
  `vm_object`, `pmap`). They stay out of the import. `vmm_mem_minix.c`
  takes their place, as `vdev_minix.c` does for `vdev_geom.c` in ZFS.
  `vm_gpa_hold()` gives an address in the mapping of the `bhyve` process.

## Timers

The clock of MINIX-CS has a resolution of 1 ms (`hz` 1000). The local APIC
timer of `vmm` uses `callout(9)`, thus the timer interrupts of a guest are
late by up to 1 ms. Linux works with this, but it is slow for a guest that
waits for short times.

* First step: `callout(9)` of `libfbsdkpi`.
* Next step: the state page gets the deadline of the guest timer. The kernel
  sets its one-shot timer of the local APIC (as for the tickless idle), or
  the VMX preemption timer, and makes an exit at the deadline. A VCPU that
  halts waits in `SYS_VMRUN` until an interrupt, a kick or its deadline.

## The `bhyve` program

| Need | MINIX-CS |
|---|---|
| `kqueue` (`EVFILT_READ`, `WRITE`, `TIMER`, `SIGNAL`, `VNODE`) in `mevent.c` | VFS has `kqueue` (`event.c`). Make sure all five filters work |
| `libmd`, `libnv`, `libz`, `libutil`, `libsbuf`, `libcam`, `lib9p`, OpenSSL | Port `libnv`, `libsbuf`, `lib9p`. Leave out `libcam` (SCSI pass-through, `pci_virtio_scsi.c`) |
| Capsicum (approximately 30 places) | MINIX-CS has no Capsicum. The calls do nothing. `safe-c-calls.md` decides a limit later |
| `pthread_set_name_np`, `cpuset_setaffinity` | `cpuset_setaffinity` only for `-p` |
| Network | `bhyve` has `tap`, `netmap`, `netgraph` and `slirp`. MINIX-CS has none of them (see "Decisions") |
| Firmware | `BHYVE_UEFI.fd` of EDK2 (`OvmfPkg/Bhyve`). The build host makes it, as it makes GRUB for the disk images |
| Snapshots (`MK_BHYVE_SNAPSHOT`), the GDB stub | Leave out |

## Pass-through of PCI devices

This is for the Linux driver domains. It comes after a guest runs.

* The service `iommu` drives VT-d (`vtd.c`) and AMD-Vi (`amdvi_hw.c`,
  `ivrs_drv.c`) on `libfbsdkpi`. It reads the DMAR or IVRS table from the
  `acpi` service. It takes the place of the old `amddev` driver.
* A domain of the IOMMU maps guest physical addresses to the pages of the
  memory object of the guest. VM gives the physical pages, and keeps them in
  memory while the domain exists.
* `devman` gives the PCI device to the `bhyve` process, as to a driver
  (`device-model.md`). `ppt.c` maps the BARs into the guest space: a memory
  object with the device memory (`MEMOBJ_SETPHYS`).
* An MSI of the device goes to the kernel, then as a notification to a thread
  of `bhyve`, which puts it into the guest. Later: the interrupt remapping of
  the IOMMU sends it to the guest directly (posted interrupts).
* Without an IOMMU, `bhyve` refuses pass-through.
* The devices that stay with MINIX-CS keep the identity map at first. A
  domain for each driver of MINIX-CS also protects the host from its own
  drivers. That is a separate work item.

## Tests

The build host (framework) has an AMD CPU, and KVM lets guests use AMD-V
(`kvm_amd` with `nested=1`). The nodes already use `-cpu host`. Thus:

* AMD-V: a node runs `bhyve` with a small Linux guest in nested
  virtualization. A new suite `bhyve` starts the guest, checks its console
  output, its disk and its network, and stops it. Each step has regression
  checks in the `regress` suite (kernel calls, guest memory, VMCB fields
  that the kernel refuses).
* VT-x: QEMU on AMD cannot give VT-x to a node. The NUC (Skylake) tests VT-x,
  with the USB image and the JetKVM (`harness/README.md`).
* IOMMU: QEMU gives an emulated VT-d (`-device intel-iommu`, machine `q35`).
  The node passes an emulated network adapter to the guest.
* A check that the host stays safe: a guest that writes everywhere in its
  memory, and a `bhyve` that writes bad values into the state page. The host
  must not stop.

## Steps

Each step ends with a test in the harness, and is of use without the next one.

| Step | Work | Test |
|---|---|---|
| 1 | Import `vmm`, `libvmmapi` and `bhyve`. Compile `libvmm` on `libfbsdkpi`, and count the symbols that are missing, as for ZFS | All files compile; a list of the missing symbols |
| 2 | Kernel: the VCPU object and `SYS_VMRUN`, for AMD-V and VT-x, with a guest of a few instructions in real mode | A regress check runs a guest that does `out` and `hlt`: exits for the port and the halt. On a node (AMD-V) and on the NUC (VT-x) |
| 3 | VM: guest spaces with NPT and EPT, guest memory as a memory object | A guest in long mode writes all of its memory; `bhyve` reads the same data. On a node and on the NUC |
| 4 | `libvmm` and `bhyve` with a serial console and virtio disks. `BHYVE_UEFI.fd` | A Linux guest starts to a shell on the serial console, with 1 and 4 VCPUs, on a node and on the NUC |
| 5 | Network and VNC | The guest gets an address and downloads a file; a VNC client sees the frame buffer |
| 6 | Timers in the kernel, posted interrupts | Latency of a timer in the guest; speed of a disk and a network in the guest |
| 7 | The service `iommu` (AMD-Vi and VT-d) and pass-through | An emulated network adapter in the guest of a node; then a device of the NUC |

AMD-V and VT-x come in the same steps. Each step is complete only when it
passes on both. The node tests AMD-V on each change; the NUC tests VT-x at
the end of each step.

Step 1 does not depend on the others. Steps 2 and 3 touch the kernel and VM:
agree with the agents that work there (`ipc-without-bkl.md`, `vm-threads.md`).

## Risks

* The largest unknown is VT-x: `vmx.c` assumes that it runs in the kernel
  with interrupts off. The shim versions of `vmcs.h`, `vmx_cpufunc.h`,
  `rdmsr` and `wrmsr` must catch all such places. If they cannot, VT-x needs
  a MINIX-CS version of `vmx.c`, which is more work to keep in step with
  FreeBSD.
* An error in the kernel part can let a guest change the host. The table of
  fields that the kernel accepts is the security boundary. Keep it small,
  and test it with bad values.
* A guest with much memory takes all of it from VM at the start (step 3). VM
  must refuse a guest that does not fit, and not stop other processes.
* Speed: each exit that the kernel does not handle is a return to user mode.
  Step 6 measures this before more exits go into the kernel.

## Decisions

Selected by the owner of the project:

* AMD-V and VT-x both, in the same steps.
* `vmm` stays separate from DRM and the drivers (see "Separate from DRM and
  the drivers").

The owner of the project selects:

1. **Network of the guest.** Recommendation: a `tap` device in the `lwip`
   service, as FreeBSD has. `slirp` needs `libslirp` and GLib, and gives
   only NAT.
2. **Who can run a virtual machine.** Recommendation: root and the members of
   the group `vmm` (the mode of `/dev/vmmctl`).
