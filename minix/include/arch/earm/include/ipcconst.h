#ifndef _ARM_IPCCONST_H_
#define _ARM_IPCCONST_H_

#define KERVEC_INTR 32	/* syscall trap to kernel */
#define IPCVEC_INTR 33	/* ipc trap to kernel  */

#define IPC_STATUS_REG		r1

/* The size of the payload of a message, after 'm_source' and 'm_type'. */
#define MSG_PAYLOAD_SIZE	56

#endif  /* _ARM_IPCCONST_H_ */
