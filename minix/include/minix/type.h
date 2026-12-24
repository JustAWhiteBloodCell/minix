#ifndef _TYPE_H
#define _TYPE_H

#include <sys/types.h>
#include <sys/endian.h>

#include <machine/multiboot.h>

#ifndef _MINIX_SYS_CONFIG_H
#include <minix/sys_config.h>
#endif

#include <sys/sigtypes.h>

#include <stdint.h>
#include <stddef.h>

/* Type definitions. */
typedef unsigned int vir_clicks; 	/*  virtual addr/length in clicks */
typedef unsigned long phys_bytes;	/* physical addr/length in bytes */
typedef unsigned int phys_clicks;	/* physical addr/length in clicks */
typedef int endpoint_t;			/* process identifier */
typedef int32_t cp_grant_id_t;		/* A grant ID. */
typedef long unsigned int vir_bytes;	/* virtual addresses/lengths in bytes */

/* Structure for virtual copying by means of a vector with requests. */
struct vir_addr {
  endpoint_t proc_nr_e; /* NONE for phys, otherwise process endpoint */
  vir_bytes offset;
};

#define phys_cp_req vir_cp_req 
struct vir_cp_req {
  struct vir_addr src;
  struct vir_addr dst;
  phys_bytes count;
};

/* Structures for SYS_VUMAP. */
struct vumap_vir {
  union {
	cp_grant_id_t u_grant;	/* grant identifier, for non-SELF endpoint */
	vir_bytes u_addr;	/* local virtual address, for SELF endpoint */
  } vv_u;
  size_t vv_size;		/* size in bytes */
};
#define vv_grant	vv_u.u_grant
#define vv_addr		vv_u.u_addr

struct vumap_phys {
  phys_bytes vp_addr;		/* physical address */
  size_t vp_size;		/* size in bytes */
};

/* I/O vector structures used in protocols between services. */
typedef struct {
  vir_bytes iov_addr;		/* address of an I/O buffer */
  vir_bytes iov_size;		/* sizeof an I/O buffer */
} iovec_t;

/* A driver that gets a request from itself (SELF), for example to read a
 * partition table, gets addresses in the vector, not grants: then it uses
 * iov_addr. The layout is that of iovec_t, so that the two types can
 * describe the same array.
 */
typedef struct {
  union {
	cp_grant_id_t iov_grant;	/* grant ID of an I/O buffer */
	vir_bytes iov_addr;		/* address, for requests from SELF */
  };
  vir_bytes iov_size;		/* sizeof an I/O buffer */
} iovec_s_t;

/* PM passes the address of a structure of this type to KERNEL when
 * sys_sigsend() is invoked as part of the signal catching mechanism.
 * The structure contain all the information that KERNEL needs to build
 * the signal stack.
 */
/* The result of PM_REAPER_STATUS and PM_REAPER_KILL. The reaper of a
 * process is the nearest ancestor that is a reaper, or INIT. The
 * descendants of a reaper are the processes that have it as reaper.
 */
struct pm_reaper_info {
  int ri_owned;			/* STATUS: the caller is a reaper */
  int ri_init;			/* STATUS: the reaper is INIT */
  int ri_children;		/* STATUS: number of children of the reaper */
  int ri_descendants;		/* STATUS: number of its descendants */
  pid_t ri_reaper;		/* STATUS: pid of the reaper */
  pid_t ri_pid;			/* STATUS: pid of a child, or -1 */
  int ri_killed;		/* KILL: number of processes signaled */
  pid_t ri_fpid;		/* KILL: first pid that failed, or -1 */
};

struct sigmsg {
  int sm_signo;			/* signal number being caught */
  sigset_t sm_mask;		/* mask to restore when handler returns */
  vir_bytes sm_sighandler;	/* address of handler */
  vir_bytes sm_sigreturn;	/* address of _sigreturn in C library */
  vir_bytes sm_stkptr;		/* user stack pointer */
  vir_bytes sm_altstack_lo;	/* alternate signal stack (sigaltstack(2)): */
  vir_bytes sm_altstack_hi;	/* from lo to hi, or hi is 0 for none */
  int sm_siginfo;		/* handler of SA_SIGINFO: give a siginfo_t */
  int sm_code;			/* si_code; SI_NOINFO: the kernel can give the
				 * code of a fault */
  pid_t sm_pid;			/* si_pid: sender of kill(), or 0 */
  uid_t sm_uid;			/* si_uid: real user ID of the sender */
  intptr_t sm_value;		/* si_value: value of sigqueue(), or 0 */
};

/* Structure used for computing per-process average CPU utilization. */
struct cpuavg {
	clock_t ca_base;	/* start of current per-second slot, or 0 */
	uint32_t ca_run;	/* running ticks since start of slot, FSCALE */
	uint32_t ca_last;	/* running ticks during last second, FSCALE */
	uint32_t ca_avg;	/* decaying CPU utilization average, FSCALE */
};

/* Load data accounted every this no. of seconds. */
#define _LOAD_UNIT_SECS		 6 	/* Changing this breaks ABI. */

/* Load data history is kept for this long. */
#define _LOAD_HISTORY_MINUTES	15	/* Changing this breaks ABI. */
#define _LOAD_HISTORY_SECONDS	(60*_LOAD_HISTORY_MINUTES)

/* We need this many slots to store the load history. */
#define _LOAD_HISTORY	(_LOAD_HISTORY_SECONDS/_LOAD_UNIT_SECS)

/* Runnable processes and other load-average information. */
struct loadinfo {
  u16_t proc_load_history[_LOAD_HISTORY];	/* history of proc_s_cur */
  u16_t proc_last_slot;
  clock_t last_clock;
};

/*
 * The kernel counts the ticks in 64 bits: the low 32 bits are the clock_t
 * values, which wrap (after 49.7 days at 1000 Hz). The sequence number is
 * odd while the kernel changes a high word: a reader of a 64-bit value reads
 * the sequence number before and after the value, and reads again if it is
 * odd or if it changed (see getuptime64() of libsys).
 */
struct kclockinfo {
  time_t boottime;		/* number of seconds since UNIX epoch */
#if BYTE_ORDER == LITTLE_ENDIAN
  clock_t uptime;		/* number of clock ticks since system boot */
  uint32_t uptime_hi;		/* the high 32 bits of the uptime */
  clock_t realtime;		/* real time in clock ticks since boot */
  uint32_t realtime_hi;		/* the high 32 bits of the real time */
#elif BYTE_ORDER == BIG_ENDIAN
  uint32_t uptime_hi;		/* the high 32 bits of the uptime */
  clock_t uptime;		/* number of clock ticks since system boot */
  uint32_t realtime_hi;		/* the high 32 bits of the real time */
  clock_t realtime;		/* real time in clock ticks since boot */
#else
#error "unknown endianness"
#endif
  uint32_t hz;			/* clock frequency in ticks per second */
  uint32_t seq;			/* sequence number of the high words */
};

struct machine {
  unsigned processors_count;	/* how many cpus are available */
  unsigned bsp_id;		/* id of the bootstrap cpu */
  int padding;			/* used to be protected */
  int apic_enabled; /* does the kernel use APIC or not? */
  phys_bytes	acpi_rsdp; /* where is the acpi RSDP */
  unsigned int board_id;   /* Identifier for the board see   */
                           /* include/minix/board.h for more */
                           /* information.                   */
};

struct io_range
{
	unsigned ior_base;	/* Lowest I/O port in range */
	unsigned ior_limit;	/* Highest I/O port in range */
};

struct minix_mem_range
{
	phys_bytes mr_base;	/* Lowest memory address in range */
	phys_bytes mr_limit;	/* Highest memory address in range */
};

#define PROC_NAME_LEN   16

/* List of boot-time processes set in kernel/table.c. */
struct boot_image {
  int proc_nr;                    	/* process number to use */
  char proc_name[PROC_NAME_LEN];        /* name in process table */
  endpoint_t endpoint;                  /* endpoint number when started */
  phys_bytes start_addr;		/* Where it's in memory */
  phys_bytes len;
};

/* Memory chunks. */
struct memory {
	phys_bytes	base;
	phys_bytes	size;
};

#define STATICINIT(v, n) \
	if(!(v)) {	\
		if(!((v) = alloc_contig(sizeof(*(v)) * (n), 0, NULL))) { \
			panic("allocating " #v " failed: %d", n);	\
		}	\
	}

/* The kernel outputs diagnostic messages in a circular buffer. */
struct kmessages {
  int km_next;                          /* next index to write */
  int km_size;                          /* current size in buffer */
  char km_buf[_KMESS_BUF_SIZE];          /* buffer for messages */
  char kmess_buf[80*25];           /* printable copy of message buffer */
  int blpos;				/* kmess_buf position */
};

#include <minix/config.h>
#include <machine/interrupt.h>

/* randomness struct: random sources after interrupts: */
#define RANDOM_SOURCES			16
#define RANDOM_ELEMENTS			64

typedef unsigned short rand_t;

struct k_randomness {
  int random_elements, random_sources;
  struct k_randomness_bin {
        int r_next;                             /* next index to write */
        int r_size;                             /* number of random elements */
        rand_t r_buf[RANDOM_ELEMENTS]; /* buffer for random info */
  } bin[RANDOM_SOURCES];
};

/* ARM free-running timer information. */
struct arm_frclock {
	u64_t hz;		/* tcrr frequency */
	u32_t tcrr;		/* tcrr address */
};

/* The userland ABI portion of general information exposed by the kernel.
 * This structure may only ever be extended with new fields!
 */
struct kuserinfo {
	size_t kui_size;	/* size of this structure, for ABI testing */
	vir_bytes kui_user_sp;	/* initial stack pointer for exec'd process */
	/* The lwpctl(2) structures of the process slots, indexed by the slot
	 * number of the endpoint. The kernel writes the CPU of each slot at
	 * each context switch. Read-only for processes.
	 */
	struct lwpctl *kui_lwpctl;
};

/* If MINIX_KIF_USERINFO is set, use this to check for a particular field. */
#define KUSERINFO_HAS_FIELD(kui,f) \
	(kui->kui_size >= offsetof(struct kuserinfo, f) + sizeof(kui->f))

struct minix_kerninfo {
	/* Binaries will depend on the offsets etc. in this structure, so it
	 * can't be changed willy-nilly. In other words, it is ABI-restricted.
	 * However, various fields are to be used by services only, and are not
	 * to be used by userland directly. For pointers to non-userland-ABI
	 * structures, these structures themselves may be changed without
	 * breaking the userland ABI.
	 *
	 * There is currently one important legacy exception: the 'kinfo'
	 * structure should not be part of the userland ABI, but one of its
	 * fields, "user_sp" at offset 2440, is used by legacy user binaries.
	 * This field has since been moved into the 'kuserinfo' structure, but
	 * it will take another major release before we can start changing the
	 * layout of the 'kinfo' structure.
	 */
#define KERNINFO_MAGIC 0xfc3b84bf
	u32_t kerninfo_magic;
	u32_t minix_feature_flags;	/* features in minix kernel */
	u32_t ki_flags;			/* what is present in this struct */
	u32_t flags_unused2;
	u32_t flags_unused3;
	u32_t flags_unused4;
	struct kinfo		*kinfo;			/* see note above! */
	struct machine		*machine;		/* NOT userland ABI */
	struct kmessages	*kmessages;		/* NOT userland ABI */
	struct loadinfo		*loadinfo;		/* NOT userland ABI */
	struct minix_ipcvecs	*minix_ipcvecs;		/* userland ABI */
	struct kuserinfo	*kuserinfo;		/* userland ABI */
	struct arm_frclock	*arm_frclock;		/* NOT userland ABI */
	volatile struct kclockinfo	*kclockinfo;	/* NOT userland ABI */
	volatile struct minix_timepage	*timepage;	/* userland ABI */
};

#define MINIX_KIF_IPCVECS	(1L << 0)	/* minix_ipcvecs is valid */
#define MINIX_KIF_USERINFO	(1L << 1)	/* kuserinfo is valid */
#define MINIX_KIF_TIMEPAGE	(1L << 2)	/* timepage is valid */

/*
 * The time page lets a process read the time without a call to PM. The
 * kernel maps it read-only into each process. The format is part of the
 * userland ABI.
 *
 * The time since the boot in nanoseconds is
 *	up = ((TSC - tp_tsc_base) * tp_mult) >> 32
 * The monotonic time is up + tp_mono_base: as in PM, it starts at the boot
 * time in seconds since the UNIX epoch. The real time in nanoseconds since
 * the UNIX epoch is up + tp_real_base. Before the kernel changes the page, it makes
 * tp_seq odd; after the change, it makes tp_seq even again. A reader reads
 * tp_seq, the fields and tp_seq again, and reads again if tp_seq was odd or
 * changed. If a flag is clear, the reader must ask PM for that clock.
 */
struct minix_timepage {
	uint32_t tp_version;		/* MINIX_TIMEPAGE_VERSION */
	uint32_t tp_seq;		/* odd while the kernel changes the page */
	uint32_t tp_flags;		/* MINIX_TP_ flags */
	uint32_t tp_mult;		/* nanoseconds per TSC cycle, times 2^32 */
	uint64_t tp_tsc_base;		/* TSC value at the boot (uptime 0) */
	int64_t tp_mono_base;		/* monotonic time at the boot, in ns */
	int64_t tp_real_base;		/* real time at the boot, in ns */
};

#define MINIX_TIMEPAGE_VERSION	1
#define MINIX_TP_MONOTONIC	0x1	/* the monotonic time is valid */
#define MINIX_TP_REALTIME	0x2	/* the real time is valid */

#endif /* _TYPE_H */
