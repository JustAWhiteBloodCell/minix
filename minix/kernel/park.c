/*
 * The PARK and UNPARK calls: the park and the unpark of the threads of a
 * process, for the mutexes and condition variables of libpthread. The
 * kernel does them, so that a wait and a wake-up do not need a call to PM.
 * See "Park in the kernel" in docs/kernel-threads.md.
 *
 * A thread that parks gets the run flag RTS_PARKED. An unpark of a thread
 * that does not park sets PARK_UNPARKED: the next park of that thread
 * returns EALREADY at once. A stop of a parked thread ends the park with
 * EINTR, so that PM can deliver a signal and do _lwp_wakeup(2).
 *
 * An unpark also ends the wait of a thread of a service in POOLRECV, with
 * EINTR (pool_unpark()): a service such as VFS can wake a thread that waits
 * for requests. An unpark before the POOLRECV makes it return EINTR at once
 * (park_take_unpark()).
 *
 * WAITADDR and WAKEADDR are a park and an unpark by address: the shared
 * waits of _umtx_op of the FreeBSD shim. They work between processes, thus
 * the key of a wait is the physical address of the word, not the virtual
 * address. A waiting thread is parked, and is in the list waitaddr_hash of
 * its key. Spurious ends are possible (an unpark, a signal): the caller
 * examines the word again. ADDRKEY gives a key of a shared address that
 * does not tell the physical address (see addr_key()).
 */

#include "kernel/kernel.h"
#include "kernel/proc.h"
#include "kernel/proto.h"

#include <minix/endpoint.h>
#include <sys/time.h>
#include <assert.h>

/* Bits of p_park_flags. */
#define PARK_UNPARKED	0x1	/* the next park returns EALREADY */

static void park_timeout(int proc_nr);
static void waitaddr_remove(struct proc *rp);

/* The waits of WAITADDR, by the hash of their key. */
#define WAITADDR_HASH	64
static struct proc *waitaddr_hash[WAITADDR_HASH];

/*
 * Return TRUE if 'rp' is a thread of the process of 'caller': the two slots
 * use the same page table.
 */
static int same_process(const struct proc *caller, const struct proc *rp)
{
  return caller->p_seg.p_cr3 != 0 &&
	rp->p_seg.p_cr3 == caller->p_seg.p_cr3;
}

/*
 * End the park of 'rp' with 'result' as the result of the call.
 */
static void park_end(struct proc *rp, int result)
{
  assert(RTS_ISSET(rp, RTS_PARKED));

  if (tmr_is_set(&rp->p_park_timer))
	reset_kernel_timer(&rp->p_park_timer);
  if (rp->p_waitaddr != 0)
	waitaddr_remove(rp);
  rp->p_reg.retreg = result;
  RTS_UNSET(rp, RTS_PARKED);
}

/*
 * Find thread 'e' of the process of 'caller'. Return NULL if 'e' is not a
 * thread of that process.
 */
static struct proc *find_thread(struct proc *caller, endpoint_t e)
{
  struct proc *rp;
  int n;

  if (!isokendpt(e, &n) || iskerneln(n))
	return NULL;
  rp = proc_addr(n);
  if (isemptyp(rp) || !same_process(caller, rp))
	return NULL;
  return rp;
}

/*
 * Unpark thread 'rp'. If it does not park, its next park returns at once.
 * With 'follow', the caller parks in the same call: the thread can take the
 * CPU of the caller.
 */
static void unpark_proc(struct proc *rp, int follow)
{
  if (RTS_ISSET(rp, RTS_PARKED)) {
#ifdef CONFIG_SMP
	if (follow)
		park_follow(rp);
#endif
	park_end(rp, OK);
  } else if (!pool_unpark(rp))
	rp->p_park_flags |= PARK_UNPARKED;
}

/*
 * Return TRUE if an unpark of 'rp' came while it did not park, and clear
 * it. POOLRECV then returns EINTR at once.
 */
int park_take_unpark(struct proc *rp)
{
  if (!(rp->p_park_flags & PARK_UNPARKED))
	return FALSE;
  rp->p_park_flags &= ~PARK_UNPARKED;
  return TRUE;
}

static int unpark_one(struct proc *caller, endpoint_t e)
{
  struct proc *rp;

  if ((rp = find_thread(caller, e)) == NULL)
	return ESRCH;
  unpark_proc(rp, FALSE /*follow*/);
  return OK;
}

/*
 * Change the time-out 'mp' to the clock tick at which the park ends. Return
 * ETIMEDOUT if the time-out has already come. The current tick comes from
 * the TSC, as the tick of clock_gettime(2): kclockinfo.uptime can be behind
 * while the boot CPU is idle.
 */
static int park_ticks(const struct minix_park *mp, clock_t *expp)
{
  int64_t ticks, now;
  clock_t cur;
  uint32_t ns_per_tick;

  if (mp->mp_sec < 0 || mp->mp_nsec < 0 || mp->mp_nsec >= 1000000000)
	return EINVAL;

  /* Round up: the thread must not continue before the time-out. */
  ns_per_tick = 1000000000U / system_hz;
  ticks = mp->mp_sec * system_hz +
	((uint32_t) mp->mp_nsec + ns_per_tick - 1) / ns_per_tick;

  cur = get_current_ticks();
  if (mp->mp_flags & TIMER_ABSTIME) {
	switch (mp->mp_clock) {
	case CLOCK_MONOTONIC:
		now = (int64_t) (get_monotonic64() +
		    (clock_t) (cur - get_monotonic()));
		break;
	case CLOCK_REALTIME:
		now = (int64_t) (get_realtime64() +
		    (clock_t) (cur - get_monotonic()));
		break;
	default:
		return EINVAL;
	}
	ticks -= (int64_t) get_boottime() * system_hz + now;
  } else {
	/* The call came at some time in the current tick: one more tick
	 * makes sure that the time-out does not end early.
	 */
	ticks++;
  }

  if (ticks <= 0)
	return ETIMEDOUT;
  if (ticks > INT32_MAX)
	ticks = INT32_MAX;

  *expp = cur + (clock_t) ticks;
  return OK;
}

/*
 * The PARK call. First unpark thread 'unpark' if it is not NONE. Then wait
 * until an unpark, a stop of the caller, or the time-out at 'mp_addr' (if
 * it is not 0).
 */
int do_park(struct proc *caller, endpoint_t unpark, vir_bytes mp_addr)
{
  struct minix_park mp;
  struct proc *rp = NULL;
  clock_t exp_time;
  int r = OK;

  if (iskernelp(caller))
	return EPERM;

  if (unpark != NONE && (rp = find_thread(caller, unpark)) == NULL)
	return ESRCH;

  if (caller->p_park_flags & PARK_UNPARKED) {
	caller->p_park_flags &= ~PARK_UNPARKED;
	r = EALREADY;
  } else if (mp_addr != 0) {
	if (data_copy(caller->p_endpoint, mp_addr, KERNEL, (vir_bytes) &mp,
	    sizeof(mp)) != OK)
		r = EFAULT;
	else
		r = park_ticks(&mp, &exp_time);
  }

  /* The caller does not park: it continues, and so does the thread that it
   * unparks.
   */
  if (r != OK) {
	if (rp != NULL)
		unpark_proc(rp, FALSE /*follow*/);
	return r;
  }

  if (mp_addr != 0)
	set_kernel_timer(&caller->p_park_timer, exp_time, park_timeout,
	    proc_nr(caller));

  /* The return value of the call goes in the registers of the caller now;
   * park_end() changes it when the park ends.
   */
  RTS_SET(caller, RTS_PARKED);
  if (rp != NULL)
	unpark_proc(rp, TRUE /*follow*/);
  return OK;
}

/*
 * The UNPARK call. With 'lwps_addr' 0, unpark thread 'lwp_or_count'. Else
 * unpark the 'lwp_or_count' threads in the array at 'lwps_addr'; ignore the
 * IDs that are not threads of the process.
 */
int do_unpark(struct proc *caller, endpoint_t lwp_or_count,
	vir_bytes lwps_addr)
{
  endpoint_t lwps[UNPARK_MAX];
  int i, count;

  if (iskernelp(caller))
	return EPERM;

  if (lwps_addr == 0)
	return unpark_one(caller, lwp_or_count);

  count = (int) lwp_or_count;
  if (count < 0 || count > UNPARK_MAX)
	return EINVAL;
  if (data_copy(caller->p_endpoint, lwps_addr, KERNEL, (vir_bytes) lwps,
      count * sizeof(lwps[0])) != OK)
	return EFAULT;

  for (i = 0; i < count; i++)
	(void) unpark_one(caller, lwps[i]);
  return OK;
}

/*
 * The time-out of the park of the process in slot 'proc_nr' came.
 */
static void park_timeout(int proc_nr)
{
  struct proc *rp = proc_addr(proc_nr);

  if (RTS_ISSET(rp, RTS_PARKED))
	park_end(rp, ETIMEDOUT);
}

/*
 * The process 'rp' is stopped. If it parks, end the park with EINTR: PM stops
 * a thread before it delivers a signal and for _lwp_wakeup(2).
 */
void park_stop(struct proc *rp)
{
  if (RTS_ISSET(rp, RTS_PARKED))
	park_end(rp, EINTR);
}

/*
 * The slot 'rp' ends: stop its time-out and clear its park state.
 */
void park_clear(struct proc *rp)
{
  if (tmr_is_set(&rp->p_park_timer))
	reset_kernel_timer(&rp->p_park_timer);
  if (rp->p_waitaddr != 0)
	waitaddr_remove(rp);
  rp->p_park_flags = 0;
}

/*
 * The slot 'rp' is a new copy of another slot (fork): it has no park state.
 */
void park_init(struct proc *rp)
{
  tmr_inittimer(&rp->p_park_timer);
  rp->p_park_flags = 0;
  rp->p_waitaddr = 0;
  rp->p_waitnext = NULL;
}

/*
 * Find the physical address of the 32-bit word at 'addr' of 'caller'. The
 * page must be present, and writable for the user: a page that is not
 * writable can be a copy-on-write page that the process shares with
 * another process for a short time only. Return EFAULT if it is not; the
 * caller then writes to the word (for example an atomic add of 0) and
 * calls again.
 */
static int addr_phys(struct proc *caller, vir_bytes addr, phys_bytes *phys)
{
  u32_t pte;

  if (addr % sizeof(u32_t) != 0)
	return EINVAL;
  if (vm_lookup(caller, addr, phys, &pte) != OK ||
      (pte & (I386_VM_USER | I386_VM_WRITE)) !=
      (I386_VM_USER | I386_VM_WRITE))
	return EFAULT;
  return OK;
}

static unsigned waitaddr_bucket(phys_bytes key)
{
  return (unsigned) ((key >> 2) ^ (key >> 12)) % WAITADDR_HASH;
}

/*
 * Remove the WAITADDR of 'rp' from its list.
 */
static void waitaddr_remove(struct proc *rp)
{
  struct proc **pp;

  for (pp = &waitaddr_hash[waitaddr_bucket(rp->p_waitaddr)]; *pp != NULL;
      pp = &(*pp)->p_waitnext) {
	if (*pp == rp) {
		*pp = rp->p_waitnext;
		break;
	}
  }
  rp->p_waitaddr = 0;
  rp->p_waitnext = NULL;
}

/*
 * The WAITADDR call. If the word at the address has the value of the
 * argument, park until a WAKEADDR of the address, a stop of the caller, an
 * unpark of the caller, or the time-out. Return EAGAIN if the word has a
 * different value. The big kernel lock makes the check and the park one
 * step for WAKEADDR: a thread that changes the word and then calls
 * WAKEADDR finds the waiter, or the waiter sees the new value.
 */
int do_waitaddr(struct proc *caller, vir_bytes mw_addr)
{
  struct minix_waitaddr mw;
  phys_bytes key;
  clock_t exp_time;
  u32_t value;
  unsigned b;
  int r;

  if (iskernelp(caller))
	return EPERM;
  if (data_copy(caller->p_endpoint, mw_addr, KERNEL, (vir_bytes) &mw,
      sizeof(mw)) != OK)
	return EFAULT;
  if ((r = addr_phys(caller, (vir_bytes) mw.mw_addr, &key)) != OK)
	return r;
  if (data_copy(caller->p_endpoint, (vir_bytes) mw.mw_addr, KERNEL,
      (vir_bytes) &value, sizeof(value)) != OK)
	return EFAULT;
  if (value != mw.mw_value)
	return EAGAIN;

  /* An unpark that came before is a wake-up: return at once. */
  if (caller->p_park_flags & PARK_UNPARKED) {
	caller->p_park_flags &= ~PARK_UNPARKED;
	return EALREADY;
  }
  if (mw.mw_flags & MW_TIMEOUT) {
	if ((r = park_ticks(&mw.mw_park, &exp_time)) != OK)
		return r;
	set_kernel_timer(&caller->p_park_timer, exp_time, park_timeout,
	    proc_nr(caller));
  }

  b = waitaddr_bucket(key);
  caller->p_waitaddr = key;
  caller->p_waitnext = waitaddr_hash[b];
  waitaddr_hash[b] = caller;
  RTS_SET(caller, RTS_PARKED);
  return OK;
}

/*
 * The WAKEADDR call. End the WAITADDR of at most 'count' threads that wait
 * on the word at 'addr'. Return the number of threads.
 */
int do_wakeaddr(struct proc *caller, int count, vir_bytes addr)
{
  struct proc *rp, *next;
  phys_bytes key;
  int r, n = 0;

  if (iskernelp(caller))
	return EPERM;
  if ((r = addr_phys(caller, addr, &key)) != OK)
	return r;
  for (rp = waitaddr_hash[waitaddr_bucket(key)]; rp != NULL && n < count;
      rp = next) {
	next = rp->p_waitnext;
	if (rp->p_waitaddr != key)
		continue;
	park_end(rp, OK);
	n++;
  }
  return n;
}

/*
 * SipHash-2-4 of the 64-bit 'm' with the key 'k' (Aumasson and Bernstein).
 */
#define SIP_ROTL(x, b)	(((x) << (b)) | ((x) >> (64 - (b))))
#define SIP_ROUND(v0, v1, v2, v3) do {					\
	v0 += v1; v1 = SIP_ROTL(v1, 13); v1 ^= v0; v0 = SIP_ROTL(v0, 32);	\
	v2 += v3; v3 = SIP_ROTL(v3, 16); v3 ^= v2;			\
	v0 += v3; v3 = SIP_ROTL(v3, 21); v3 ^= v0;			\
	v2 += v1; v1 = SIP_ROTL(v1, 17); v1 ^= v2; v2 = SIP_ROTL(v2, 32);	\
} while (0)

static u64_t siphash64(const u64_t k[2], u64_t m)
{
  u64_t v0 = k[0] ^ 0x736f6d6570736575ULL;
  u64_t v1 = k[1] ^ 0x646f72616e646f6dULL;
  u64_t v2 = k[0] ^ 0x6c7967656e657261ULL;
  u64_t v3 = k[1] ^ 0x7465646279746573ULL;
  u64_t b = (u64_t) 8 << 56;

  v3 ^= m;
  SIP_ROUND(v0, v1, v2, v3);
  SIP_ROUND(v0, v1, v2, v3);
  v0 ^= m;
  v3 ^= b;
  SIP_ROUND(v0, v1, v2, v3);
  SIP_ROUND(v0, v1, v2, v3);
  v0 ^= b;
  v2 ^= 0xff;
  SIP_ROUND(v0, v1, v2, v3);
  SIP_ROUND(v0, v1, v2, v3);
  SIP_ROUND(v0, v1, v2, v3);
  SIP_ROUND(v0, v1, v2, v3);
  return v0 ^ v1 ^ v2 ^ v3;
}

/*
 * The key of the physical address 'phys': a SipHash with a key that the
 * kernel makes from the time stamp counter at the first call. Thus a
 * process cannot find the physical address, or the distance between two
 * physical addresses, from keys.
 */
static u64_t addr_key(phys_bytes phys)
{
  static u64_t k[2];
  u64_t t;

  while (k[0] == 0 && k[1] == 0) {
	read_tsc_64(&t);
	k[0] = siphash64(k, t ^ (u64_t) (vir_bytes) &k);
	read_tsc_64(&t);
	k[1] = siphash64(k, t ^ get_current_ticks());
  }
  return siphash64(k, (u64_t) phys);
}

/*
 * The ADDRKEY call: write the key of the word at ak_addr of the argument
 * to ak_key.
 */
int do_addrkey(struct proc *caller, vir_bytes ak_addr)
{
  struct minix_addrkey ak;
  phys_bytes phys;
  int r;

  if (iskernelp(caller))
	return EPERM;
  if (data_copy(caller->p_endpoint, ak_addr, KERNEL, (vir_bytes) &ak,
      sizeof(ak)) != OK)
	return EFAULT;
  if ((r = addr_phys(caller, (vir_bytes) ak.ak_addr, &phys)) != OK)
	return r;
  ak.ak_key = addr_key(phys);
  if (data_copy(KERNEL, (vir_bytes) &ak, caller->p_endpoint, ak_addr,
      sizeof(ak)) != OK)
	return EFAULT;
  return OK;
}
