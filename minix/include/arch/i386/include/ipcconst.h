#ifndef _I386_IPCCONST_H_
#define _I386_IPCCONST_H_

#define KERVEC_INTR 32     /* syscall trap to kernel */
#define IPCVEC_INTR 33     /* ipc trap to kernel  */

#define KERVEC_UM 34     /* syscall trap to kernel, user-mapped code */
#define IPCVEC_UM 35     /* ipc trap to kernel, user-mapped code  */

#define IPC_STATUS_REG		bx

/* The size of the payload of a message, after 'm_source' and 'm_type'. */
#define MSG_PAYLOAD_SIZE	56

#endif  /* _I386_IPCCONST_H_ */
