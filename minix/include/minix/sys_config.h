#ifndef _MINIX_SYS_CONFIG_H
#define _MINIX_SYS_CONFIG_H 1

/*===========================================================================*
 *		This section contains user-settable parameters		     *
 *===========================================================================*/

/* The slots for all processes and for all threads of all processes. The kernel
 * and the servers have tables of this size.
 */
#define _NR_PROCS	4096
/* The system processes: the boot processes, the services and each thread
 * of a service (the kernel gives each a privilege structure). The bitmaps
 * of the privilege table have one bit for each system process, thus the
 * size of the table grows as the square of this value.
 */
#define _NR_SYS_PROCS	1024

/* The services that RS can manage. A thread of a service uses none of these. */
#define _NR_SERVICES	256

/* Set the FP_FORMAT type based on the machine selected, either hw or sw    */
#define _FP_NONE		  0	/* no floating point support                */
#define _FP_IEEE		  1	/* conform IEEE floating point standard     */

#ifndef _MINIX_FP_FORMAT
#define _MINIX_FP_FORMAT   _FP_NONE
#endif

/* Kernel debug checks */
#define DEBUG_LOCK_CHECK 1	/* Interrupt Lock/unlock sanity checking. */

#define _KMESS_BUF_SIZE  10000

/* Default stack size (limit) */
#define DEFAULT_STACK_LIMIT (8 * 1024 * 1024)

#endif /* _MINIX_SYS_CONFIG_H */
