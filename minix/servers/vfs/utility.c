/* This file contains a few general purpose utility routines.
 *
 * The entry points into this file are
 *   copy_path:	  copy a path name from a path request from userland
 *   fetch_name:  go get a path name from user space
 *   panic:       something awful has occurred;  MINIX cannot continue
 *   in_group:    determines if group 'grp' is in rfp->fp_sgroups[]
 */

#include "fs.h"
#include <minix/callnr.h>
#include <minix/endpoint.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include <time.h>
#include "file.h"
#include "vmnt.h"

/*===========================================================================*
 *				copy_path				     *
 *===========================================================================*/
int copy_path(char *dest, size_t size)
{
/* Go get the path for a path request. Put the result in in 'dest', which
 * should be at least PATH_MAX in size.
 */
  vir_bytes name;
  size_t len;

  assert(size >= PATH_MAX);

  name = job_m_in.m_lc_vfs_path.name;
  len = job_m_in.m_lc_vfs_path.len;

  if (len > size) {	/* 'len' includes terminating-nul */
	err_code = ENAMETOOLONG;
	return(EGENERIC);
  }

  /* The path has at least the terminating nul. */
  if (len == 0) {
	err_code = EINVAL;
	return(EGENERIC);
  }

  /* Is the string contained in the message? If not, perform a normal copy. */
  if (len > M_PATH_STRING_MAX)
	return fetch_name(name, len, dest);

  /* Just copy the path from the message */
  strncpy(dest, job_m_in.m_lc_vfs_path.buf, len);

  if (dest[len - 1] != '\0') {
	err_code = ENAMETOOLONG;
	return(EGENERIC);
  }

  return(OK);
}

/*===========================================================================*
 *				fetch_name				     *
 *===========================================================================*/
int fetch_name(vir_bytes path, size_t len, char *dest)
{
/* Go get path and put it in 'dest'.  */
  int r;

  if (len > PATH_MAX) {	/* 'len' includes terminating-nul */
	err_code = ENAMETOOLONG;
	return(EGENERIC);
  }

  /* Check name length for validity. The name has at least the nul. */
  if (len == 0 || len > SSIZE_MAX) {
	err_code = EINVAL;
	return(EGENERIC);
  }

  /* String is not contained in the message.  Get it from user space. */
  r = sys_datacopy_wrapper(who_e, path, VFS_PROC_NR, (vir_bytes) dest, len);
  if (r != OK) {
	err_code = EINVAL;
	return(r);
  }

  if (dest[len - 1] != '\0') {
	err_code = ENAMETOOLONG;
	return(EGENERIC);
  }

  return(OK);
}

/*===========================================================================*
 *				isokendpt_f				     *
 *===========================================================================*/
int isokendpt_f(const char *file, int line, endpoint_t endpoint, int *proc,
       int fatal)
{
  int failed = 0;
  endpoint_t ke;
  *proc = _ENDPOINT_P(endpoint);
  if (endpoint == NONE) {
	printf("VFS %s:%d: endpoint is NONE\n", file, line);
	failed = 1;
  } else if (*proc < 0 || *proc >= NR_PROCS) {
	printf("VFS %s:%d: proc (%d) from endpoint (%d) out of range\n",
		file, line, *proc, endpoint);
	failed = 1;
  } else if ((ke = fproc[*proc].fp_endpoint) != endpoint) {
	if(ke == NONE) {
		assert(fproc[*proc].fp_pid == PID_FREE);
	} else {
		printf("VFS %s:%d: proc (%d) from endpoint (%d) doesn't match "
			"known endpoint (%d)\n", file, line, *proc, endpoint,
			fproc[*proc].fp_endpoint);
		assert(fproc[*proc].fp_pid != PID_FREE);
	}
	failed = 1;
  }

  if(failed && fatal)
	panic("isokendpt_f failed");

  return(failed ? EDEADEPT : OK);
}

/*===========================================================================*
 *                              in_group                                     *
 *===========================================================================*/
int in_group(struct fproc *rfp, gid_t grp)
{
  int i;

  for (i = 0; i < rfp->fp_ngroups; i++)
	if (rfp->fp_sgroups[i] == grp)
		return(OK);

  return(EINVAL);
}

/*===========================================================================*
 *				vfs_broken				     *
 *===========================================================================*/
void vfs_broken(struct fproc *rfp, const char *check, const char *file,
	int line)
{
/* A check of VFS_CHECK() failed: VFS has a defect, and the state that the
 * calls of process 'rfp' change is not correct. VFS does not stop for this:
 * a VFS that stops cannot start again, and the system stops with it. Tell
 * about the defect, and end the process with SIGKILL, so that the defect
 * stays in that process. The caller does not use the incorrect state. If
 * 'rfp' is NULL, no process is known: only tell about the defect.
 */
  static int count;

  if (count++ >= 20)	/* do not fill the log */
	return;
  if (rfp == NULL || rfp->fp_pid == PID_FREE || rfp->fp_endpoint == NONE) {
	printf("VFS: %s:%d: check \"%s\" failed\n", file, line, check);
	return;
  }
  printf("VFS: %s:%d: check \"%s\" failed: process %d (%s) ends\n", file,
	line, check, rfp->fp_pid, rfp->fp_name);
  if (!(rfp->fp_flags & FP_SRV_PROC))
	(void) sys_kill(rfp->fp_endpoint, SIGKILL);
}

/*===========================================================================*
 *                              sys_datacopy_wrapper                         *
 *===========================================================================*/
int sys_datacopy_wrapper(endpoint_t src, vir_bytes srcv,
	endpoint_t dst, vir_bytes dstv, size_t len)
{
	/* Safe function to copy data from or to a user buffer.
	 * VFS has to be a bit more careful as a regular copy
	 * might trigger VFS action needed by VM while it's
	 * blocked on the kernel call. This wrapper tries the
	 * copy, invokes VM itself asynchronously if necessary,
	 * then tries the copy again. A different thread of the
	 * process can fork between the answer of VM and the copy:
	 * then the page is read-only again, and VFS asks again.
	 *
	 * This function assumes it's between VFS and a user process,
	 * and therefore one of the endpoints is SELF (VFS).
	 */
	int r;
	endpoint_t them = NONE;
	vir_bytes themv = -1;
	int writable = -1;

	const endpoint_t copy_src = src, copy_dst = dst;

	if(src == VFS_PROC_NR) src = SELF;
	if(dst == VFS_PROC_NR) dst = SELF;

	assert(src == SELF || dst == SELF);

	if(src == SELF) { them = dst; themv = dstv; writable = 1; }
	if(dst == SELF) { them = src; themv = srcv; writable = 0; }

	assert(writable >= 0);
	assert(them != SELF);

	while ((r = sys_datacopy_try(copy_src, srcv, copy_dst, dstv, len)) ==
	    EFAULT) {
		/* The copy has failed with EFAULT, this means the kernel has
		 * given up but it might not be a legitimate error. Ask VM.
		 */
		if((r=vm_vfs_procctl_handlemem(them, themv, len, writable)) != OK) {
			return r;
		}
	}

	return r;
}


/*===========================================================================*
 *				table_size				     *
 *===========================================================================*/
int table_size(const char *param, int def, int min, int max)
{
/* Give the number of entries of a table that VFS allocates at the start: the
 * value of the boot parameter 'param', or 'def' if it is not set. VFS uses
 * 'def' for a value that is not a number, and the nearest limit for a value
 * that is not between 'min' and 'max'.
 */
  char buf[32], *end;
  long value;

  if (env_get_param(param, buf, sizeof(buf)) != OK)
	return(def);
  value = strtol(buf, &end, 10);
  if (end == buf || *end != '\0') {
	printf("VFS: boot parameter %s=%s is not a number\n", param, buf);
	return(def);
  }
  if (value < min || value > max) {
	value = (value < min) ? min : max;
	printf("VFS: boot parameter %s must be between %d and %d; VFS uses "
		"%ld\n", param, min, max, value);
  }
  return((int) value);
}
