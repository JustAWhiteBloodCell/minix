#include "syslib.h"
#include <lib.h>
#include <assert.h>
#include <minix/sysutil.h>
#include <minix/rs.h>
#include <minix/timers.h>
#include <minix/endpoint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>

/* Self variables. */
#define SEF_SELF_NAME_MAXLEN 20
char sef_self_name[SEF_SELF_NAME_MAXLEN];
endpoint_t sef_self_endpoint = NONE;
endpoint_t sef_self_proc_nr;
int sef_self_priv_flags;
int sef_self_init_flags;
int sef_self_receiving;
static sef_cb_handled_t sef_cb_handled;
int sef_controlled_crash;

/* Extern variables. */
EXTERN int sef_lu_state;
EXTERN int __sef_st_before_receive_enabled;
EXTERN __attribute__((weak)) int __vm_init_fresh;

/* Debug. */
#if SEF_INIT_DEBUG || SEF_LU_DEBUG || SEF_PING_DEBUG || SEF_SIGNAL_DEBUG
#define SEF_DEBUG_HEADER_MAXLEN 50
static int sef_debug_init = 0;
static time_t sef_debug_boottime = 0;
static u32_t sef_debug_system_hz = 0;
static time_t sef_debug_time_sec = 0;
static time_t sef_debug_time_us = 0;
static char sef_debug_header_buff[SEF_DEBUG_HEADER_MAXLEN];
static void sef_debug_refresh_params(void);
char* sef_debug_header(void);
#endif

/* SEF Init prototypes. */
EXTERN int do_sef_rs_init(endpoint_t old_endpoint);
EXTERN int do_sef_init_request(message *m_ptr);

/* SEF Ping prototypes. */
EXTERN int do_sef_ping_request(message *m_ptr);

/* SEF Live update prototypes. */
EXTERN void do_sef_lu_before_receive(void);
EXTERN int do_sef_lu_request(message *m_ptr);

/* SEF Signal prototypes. */
EXTERN int do_sef_signal_request(message *m_ptr);

/* State transfer prototypes. */
EXTERN void do_sef_st_before_receive(void);

/* SEF GCOV prototypes. */
#ifdef USE_COVERAGE
EXTERN int do_sef_gcov_request(message *m_ptr);
#endif

/* SEF Fault Injection prototypes. */
EXTERN int do_sef_fi_request(message *m_ptr);

/*===========================================================================*
 *				sef_startup				     *
 *===========================================================================*/
void sef_startup()
{
/* SEF startup interface for system services. */
  int r, status;
  endpoint_t old_endpoint;
  int priv_flags;
  int init_flags;
  int sys_upd_flags = 0;

  /* Get information about self. */
  r = sys_whoami(&sef_self_endpoint, sef_self_name, SEF_SELF_NAME_MAXLEN,
      &priv_flags, &init_flags);
  if ( r != OK) {
      panic("sef_startup: sys_whoami failed: %d\n", r);
  }

  sef_self_proc_nr = _ENDPOINT_P(sef_self_endpoint);
  sef_self_priv_flags = priv_flags;
  sef_self_init_flags = init_flags;
  sef_lu_state = SEF_LU_STATE_NULL;
  sef_controlled_crash = FALSE;
  old_endpoint = NONE;
  if(init_flags & SEF_LU_NOMMAP) {
      sys_upd_flags |= SF_VM_NOMMAP;
  }

#if USE_LIVEUPDATE
  /* RS may wake up with the wrong endpoint, perfom the update in that case. */
  if((sef_self_priv_flags & ROOT_SYS_PROC) && sef_self_endpoint != RS_PROC_NR) {
      r = vm_update(RS_PROC_NR, sef_self_endpoint, sys_upd_flags);
      if(r != OK) {
          panic("unable to update RS from instance %d to %d: %d",
              RS_PROC_NR, sef_self_endpoint, r);
      }
      old_endpoint = sef_self_endpoint;
      sef_self_endpoint = RS_PROC_NR;
  }
#endif /* USE_LIVEUPDATE */

#if INTERCEPT_SEF_INIT_REQUESTS
  /* Intercept SEF Init requests. */
  if(sef_self_priv_flags & ROOT_SYS_PROC) {
      /* RS initialization is special. */
      if((r = do_sef_rs_init(old_endpoint)) != OK) {
          panic("RS unable to complete init: %d", r);
      }
  }
  else if(sef_self_endpoint == VM_PROC_NR && __vm_init_fresh) {
      /* VM handles fresh initialization by RS later */
  } else {
      message m;

      /* Wait for an initialization message from RS. We need this to learn the
       * initialization type and parameters. When restarting after a crash, we
       * may get some spurious IPC messages from RS (e.g. update request) that
       * were originally meant to be delivered to the old instance. We discard
       * these messages and block till a proper initialization request arrives.
       */
      do {
          r = ipc_receive(RS_PROC_NR, &m, &status);
          if(r != OK) {
              panic("unable to ipc_receive from RS: %d", r);
          }
      } while(!IS_SEF_INIT_REQUEST(&m, status));

      /* Process initialization request for this system service. */
      if((r = do_sef_init_request(&m)) != OK) {
          panic("unable to process init request: %d", r);
      }
  }
#endif

  /* (Re)initialize SEF variables. */
  sef_self_priv_flags = priv_flags;
  sef_self_init_flags = init_flags;
  sef_lu_state = SEF_LU_STATE_NULL;
  sef_controlled_crash = FALSE;
}

/*===========================================================================*
 *				sef_handle_message			     *
 *===========================================================================*/
int sef_handle_message(message *m_ptr, int status)
{
/* Handle the message in 'm_ptr' if it is a SEF request (a ping, a signal, a
 * live update, and others), and return TRUE. Return FALSE for a message
 * that the service must handle. sef_receive_status() calls this function
 * for each message. A thread that receives with POOLRECV calls it too.
 */
  int m_type;

  m_type = m_ptr->m_type;
  if (is_ipc_notify(status)) {
      switch (m_ptr->m_source) {
          case SYSTEM:
              m_type = SEF_SIGNAL_REQUEST_TYPE;
          break;
          case RS_PROC_NR:
              m_type = SEF_PING_REQUEST_TYPE;
          break;
      }
  }
  switch(m_type) {

#if INTERCEPT_SEF_INIT_REQUESTS
  case SEF_INIT_REQUEST_TYPE:
      /* Intercept SEF Init requests. */
      if(IS_SEF_INIT_REQUEST(m_ptr, status)) {
          /* Ignore spurious init requests. */
          if (m_ptr->m_rs_init.type != SEF_INIT_FRESH
              || sef_self_endpoint != VM_PROC_NR)
          return TRUE;
      }
  break;
#endif

#if INTERCEPT_SEF_PING_REQUESTS
  case SEF_PING_REQUEST_TYPE:
      /* Intercept SEF Ping requests. */
      if(IS_SEF_PING_REQUEST(m_ptr, status)) {
          if(do_sef_ping_request(m_ptr) == OK) {
              return TRUE;
          }
      }
  break;
#endif

#if INTERCEPT_SEF_LU_REQUESTS
  case SEF_LU_REQUEST_TYPE:
      /* Intercept SEF Live update requests. */
      if(IS_SEF_LU_REQUEST(m_ptr, status)) {
          if(do_sef_lu_request(m_ptr) == OK) {
              return TRUE;
          }
      }
  break;
#endif

#if INTERCEPT_SEF_SIGNAL_REQUESTS
  case SEF_SIGNAL_REQUEST_TYPE:
      /* Intercept SEF Signal requests. */
      if(IS_SEF_SIGNAL_REQUEST(m_ptr, status)) {
          if(do_sef_signal_request(m_ptr) == OK) {
              return TRUE;
          }
      }
  break;
#endif

#if INTERCEPT_SEF_GCOV_REQUESTS && USE_COVERAGE
  case SEF_GCOV_REQUEST_TYPE:
      /* Intercept GCOV data requests (sent by VFS in vfs/gcov.c). */
      if(IS_SEF_GCOV_REQUEST(m_ptr, status)) {
          if(do_sef_gcov_request(m_ptr) == OK) {
              return TRUE;
          }
      }
  break;
#endif

#if INTERCEPT_SEF_FI_REQUESTS
  case SEF_FI_REQUEST_TYPE:
      /* Intercept SEF Fault Injection requests. */
      if(IS_SEF_FI_REQUEST(m_ptr, status)) {
          if(do_sef_fi_request(m_ptr) == OK) {
              return TRUE;
          }
      }
  break;
#endif

  default:
  break;
  }

  return FALSE;
}

/*===========================================================================*
 *				sef_receive_status			     *
 *===========================================================================*/
int sef_receive_status(endpoint_t src, message *m_ptr, int *status_ptr)
{
/* SEF receive() interface for system services. */
  return sef_reply_receive_status(NONE, NULL, NULL, src, m_ptr, status_ptr);
}

/*===========================================================================*
 *				sef_setcb_handled			     *
 *===========================================================================*/
void sef_setcb_handled(sef_cb_handled_t cb)
{
  sef_cb_handled = cb;
}

/* The work that the first kernel call of receive_after() does before the
 * receive.
 */
#define AFTER_NOTHING	0
#define AFTER_REPLY	1	/* send a reply without blocking (REPLYREC) */
#define AFTER_FAULT	2	/* VM: end a page fault (FAULTREC) */

/*===========================================================================*
 *				receive_after				     *
 *===========================================================================*/
static int receive_after(int after, endpoint_t dest, message *reply,
	int *reply_r, endpoint_t src, message *m_ptr, int *status_ptr)
{
/* Do the work 'after' for 'dest', then receive the next message from 'src',
 * as sef_receive_status(). *reply_r gets the result of the work.
 *
 * If 'src' is ANY, one kernel call does the work and receives the first
 * message. A live update or a state transfer can replace the process
 * before the receive, thus the function then does the work first.
 */
  int r, status;

  if (after != AFTER_NOTHING && (src != ANY ||
      (after == AFTER_FAULT && _minix_ipcvecs.faultrec == NULL)
#if INTERCEPT_SEF_LU_REQUESTS
      || sef_lu_state != SEF_LU_STATE_NULL || __sef_st_before_receive_enabled
#endif
      )) {
      /* No FAULTREC in the kernel, or the receive can come later. */
      if (after == AFTER_REPLY)
          *reply_r = ipc_sendnb(dest, reply);
      else
          *reply_r = sys_vmctl(dest, VMCTL_CLEAR_PAGEFAULT, 0);
      after = AFTER_NOTHING;
  }

  sef_self_receiving = TRUE;

  while(TRUE) {
      /* If the caller indicated that it no longer wants to receive a message,
       * return now.
       */
      if (!sef_self_receiving)
          return EINTR;

#if INTERCEPT_SEF_LU_REQUESTS
      /* Handle SEF Live update before receive events. */
      if(sef_lu_state != SEF_LU_STATE_NULL) {
          do_sef_lu_before_receive();
      }

      /* Handle State transfer before receive events. */
      if(__sef_st_before_receive_enabled) {
          do_sef_st_before_receive();
      }
#endif

      /* Receive and return in case of error. REPLYREC and FAULTREC return
       * an error only if their first work fails.
       */
      if (after == AFTER_REPLY) {
          *m_ptr = *reply;
          *reply_r = ipc_replyrec(dest, m_ptr, &status);
          r = *reply_r == OK ? OK : ipc_receive(src, m_ptr, &status);
      } else if (after == AFTER_FAULT) {
          *reply_r = _ipc_faultrec(dest, m_ptr, &status);
          r = *reply_r == OK ? OK : ipc_receive(src, m_ptr, &status);
      } else
          r = ipc_receive(src, m_ptr, &status);
      after = AFTER_NOTHING;
      if(status_ptr) *status_ptr = status;
      if(r != OK) {
          return r;
      }

      /* SEF handles its own requests. */
      if (sef_handle_message(m_ptr, status)) {
          if (sef_cb_handled != NULL)
              sef_cb_handled(status);
          continue;
      }

      /* If we get this far, this is not a valid SEF request, return and
       * let the caller deal with that.
       */
      break;
  }

  return r;
}

/*===========================================================================*
 *				sef_reply_receive_status		     *
 *===========================================================================*/
int sef_reply_receive_status(endpoint_t dest, message *reply,
	int *reply_r, endpoint_t src, message *m_ptr, int *status_ptr)
{
/* Send the reply in 'reply' to 'dest' without blocking, then receive the next
 * message from 'src', as sef_receive_status(). *reply_r gets the result of the
 * send. With 'dest' NONE, the function only receives.
 */
  return receive_after(dest != NONE ? AFTER_REPLY : AFTER_NOTHING, dest,
      reply, reply_r, src, m_ptr, status_ptr);
}

/*===========================================================================*
 *				sef_fault_receive_status		     *
 *===========================================================================*/
int sef_fault_receive_status(endpoint_t proc, int *fault_r, endpoint_t src,
	message *m_ptr, int *status_ptr)
{
/* VM only: end the page fault of 'proc' (as VMCTL_CLEAR_PAGEFAULT), then
 * receive the next message from 'src', as sef_receive_status(). *fault_r
 * gets the result of the end of the page fault.
 */
  return receive_after(AFTER_FAULT, proc, NULL, fault_r, src, m_ptr,
      status_ptr);
}

/*===========================================================================*
 *				sef_self				     *
 *===========================================================================*/
endpoint_t sef_self(void)
{
/* Return the process's own endpoint number. */

  if (sef_self_endpoint == NONE)
	panic("sef_self called before initialization");

  return sef_self_endpoint;
}

/*===========================================================================*
 *				sef_cancel				     *
 *===========================================================================*/
void sef_cancel(void)
{
/* Cancel receiving a message. This function be called from a callback invoked
 * from within sef_receive_status(), which will then return an EINTR error
 * code. In particular, this function can be used to exit from the main receive
 * loop when a signal handler causes the process to want to shut down.
 */

  sef_self_receiving = FALSE;
}

/*===========================================================================*
 *                              sef_getrndseed              		     *
 *===========================================================================*/
int sef_getrndseed(void)
{
    return (int)getticks();
}

/*===========================================================================*
 *      	                  sef_exit                                   *
 *===========================================================================*/
void sef_exit(int status)
{
/* System services use a special version of exit() that generates a
 * self-termination signal. A program that links with libsys but is not a
 * system service cannot make the kernel call: it exits through PM, as with
 * the _exit() of libc.
 */
  message m;

  /* Ask the kernel to exit. */
  sys_exit();

  memset(&m, 0, sizeof(m));
  m.m_lc_pm_exit.status = status;
  _syscall(PM_PROC_NR, PM_EXIT, &m);

  /* If everything else fails, hang. */
  printf("Warning: system service %d couldn't exit\n", sef_self_endpoint);
  for(;;) { }
}

#ifdef __weak_alias
__weak_alias(_exit, sef_exit);
__weak_alias(__exit, sef_exit);
#endif

/*===========================================================================*
 *                                sef_munmap                                 *
 *===========================================================================*/
int sef_munmap(void *addrstart, vir_bytes len, int type)
{
/* System services use a special version of munmap() to control implicit
 * munmaps as startup and allow for asynchronous mnmap for VM.
 */
  message m;
  m.m_type = type;
  m.VMUM_ADDR = addrstart;
  m.VMUM_LEN = len;
  if(sef_self_endpoint == VM_PROC_NR) {
      return asynsend3(SELF, &m, AMF_NOREPLY);
  }
  return _syscall(VM_PROC_NR, type, &m);
}

#if SEF_INIT_DEBUG || SEF_LU_DEBUG || SEF_PING_DEBUG || SEF_SIGNAL_DEBUG
/*===========================================================================*
 *                         sef_debug_refresh_params              	     *
 *===========================================================================*/
static void sef_debug_refresh_params(void)
{
/* Refresh SEF debug params. */
  clock_t uptime;

  /* Get boottime and system hz the first time. */
  if(!sef_debug_init) {
      if (sys_times(NONE, NULL, NULL, NULL, &sef_debug_boottime) != OK)
	  sef_debug_init = -1;
      else if (sys_getinfo(GET_HZ, &sef_debug_system_hz,
        sizeof(sef_debug_system_hz), 0, 0) != OK)
	  sef_debug_init = -1;
      else
	  sef_debug_init = 1;
  }

  /* Get uptime. */
  uptime = -1;
  if (sef_debug_init < 1 || sys_times(NONE, NULL, NULL, &uptime, NULL) != OK) {
      sef_debug_time_sec = 0;
      sef_debug_time_us = 0;
  }
  else {
      /* Compute current time. */
      sef_debug_time_sec = (time_t) (sef_debug_boottime
          + (uptime/sef_debug_system_hz));
      sef_debug_time_us = (uptime%sef_debug_system_hz)
          * 1000000/sef_debug_system_hz;
  }
}

/*===========================================================================*
 *                              sef_debug_header              		     *
 *===========================================================================*/
char* sef_debug_header(void)
{
/* Build and return a SEF debug header. */
  sef_debug_refresh_params();
  snprintf(sef_debug_header_buff, sizeof(sef_debug_header_buff),
      "%s: time = %ds %06dus", sef_self_name, (int) sef_debug_time_sec,
      (int) sef_debug_time_us);

  return sef_debug_header_buff;
}
#endif /*SEF_INIT_DEBUG || SEF_LU_DEBUG || SEF_PING_DEBUG || SEF_SIGNAL_DEBUG*/

