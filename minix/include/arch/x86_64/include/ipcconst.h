#ifndef _X86_64_IPCCONST_H_
#define _X86_64_IPCCONST_H_

#define KERVEC_INTR 32     /* syscall trap to kernel */
#define IPCVEC_INTR 33     /* ipc trap to kernel  */

#define KERVEC_UM 34     /* syscall trap to kernel, user-mapped code */
#define IPCVEC_UM 35     /* ipc trap to kernel, user-mapped code  */

#define IPC_STATUS_REG		bx

/* A message has 128 bytes: m_source, m_type and the payload. */
#define MSG_PAYLOAD_SIZE	120

#endif  /* _X86_64_IPCCONST_H_ */
