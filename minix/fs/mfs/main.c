#include "fs.h"
#include "buf.h"
#include "inode.h"
#include <stdlib.h>


/* SEF functions and variables. */
static void sef_local_startup(void);
static int sef_cb_init_fresh(int type, sef_init_info_t *info);
static void sef_cb_signal_handler(int signo);

/*===========================================================================*
 *				main                                         *
 *===========================================================================*/
int main(int argc, char *argv[])
{
/* This is the main routine of this service. */

  /* SEF local startup. */
  env_setargs(argc, argv);
  sef_local_startup();

  /* The fsdriver library does the actual work here. MFS of the boot image starts
   * before PM and VFS can make threads, and is in use only during the boot.
   */
  if (sef_self() == MFS_PROC_NR)
	fsdriver_task(&mfs_table);
  else
	fsdriver_task_threads(&mfs_table, NR_THREADS);

  return(0);
}

/*===========================================================================*
 *			       sef_local_startup			     *
 *===========================================================================*/
static void sef_local_startup()
{
  /* Register init callbacks. */
  sef_setcb_init_fresh(sef_cb_init_fresh);
  sef_setcb_init_restart(SEF_CB_INIT_RESTART_STATEFUL);

  /* Register signal callbacks. */
  sef_setcb_signal_handler(sef_cb_signal_handler);

  /* Let SEF perform startup. */
  sef_startup();
}

/*===========================================================================*
 *		            sef_cb_init_fresh                                *
 *===========================================================================*/
static int sef_cb_init_fresh(int UNUSED(type), sef_init_info_t *UNUSED(info))
{
/* Initialize the Minix file server. */
  lmfs_may_use_vmcache(1);

  /* Allocate the inode table. */
  nr_inodes = env_table_size(INODES_PARAM, INODES_DEFAULT, INODES_MIN,
	INODES_MAX, TRUE);
  if ((inode = calloc(nr_inodes, sizeof(inode[0]))) == NULL)
	panic("MFS: no memory for %u inodes", nr_inodes);

  init_inode_cache();

  lmfs_buf_pool(DEFAULT_NR_BUFS);

  return(OK);
}

/*===========================================================================*
 *		           sef_cb_signal_handler                             *
 *===========================================================================*/
static void sef_cb_signal_handler(int signo)
{
  /* Only check for termination signal, ignore anything else. */
  if (signo != SIGTERM) return;

  mfs_table.fdr_sync();

  fsdriver_terminate();
}


