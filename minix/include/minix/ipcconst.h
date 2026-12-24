#ifndef _IPC_CONST_H
#define _IPC_CONST_H

#include <machine/ipcconst.h>

 /* System call numbers that are passed when trapping to the kernel. */
#define SEND		   1	/* blocking send */
#define RECEIVE		   2	/* blocking receive */
#define SENDREC	 	   3  	/* SEND + RECEIVE */
#define NOTIFY		   4	/* asynchronous notify */
#define SENDNB             5    /* nonblocking send */
#define MINIX_KERNINFO     6    /* request kernel info structure */
#define REPLYREC	   7	/* SENDNB, then RECEIVE from ANY */
#define PARK		   8	/* wait for an unpark (threads) */
#define UNPARK		   9	/* unpark one thread or an array */
#define POOLRECV	  10	/* RECEIVE, also for the leader (pool) */
#define POOLSENDNB	  11	/* SENDNB with the leader as source */
#define POOLREPLYREC	  12	/* SENDNB, then POOLRECV */
#define FAULTREC	  13	/* VM: end a page fault, then RECEIVE */
#define WAITADDR	  14	/* park until a WAKEADDR of the address */
#define WAKEADDR	  15	/* end the WAITADDR of an address */
#define SENDA		   16	/* asynchronous send */
#define ADDRKEY		  17	/* give the key of a shared address */
#define IPCNO_HIGHEST	ADDRKEY

/* The most threads that one UNPARK call unparks. */
#define UNPARK_MAX	64
/* Check at compile time that a payload type fits in the payload of a message
 * (MSG_PAYLOAD_SIZE, a constant of each architecture). The union of the
 * message sets the size of the message; the payload types need no padding.
 */
#define _ASSERT_MSG_SIZE(msg_type) \
    typedef int _ASSERT_##msg_type[ \
	/* CONSTCOND */sizeof(msg_type) <= MSG_PAYLOAD_SIZE ? 1 : -1]

/* Macros for IPC status code manipulation. */
#define IPC_STATUS_CALL_SHIFT	0
#define IPC_STATUS_CALL_MASK	0x3F
#define IPC_STATUS_CALL(status)	\
	(((status) >> IPC_STATUS_CALL_SHIFT) & IPC_STATUS_CALL_MASK)
#define IPC_STATUS_CALL_TO(call) \
	(((call) & IPC_STATUS_CALL_MASK) << IPC_STATUS_CALL_SHIFT)

#define IPC_FLG_MSG_FROM_KERNEL	1 /* this message originated in the kernel on
				     behalf of a process, this is a trusted
				     message, never reply to the sender
				 */
#define IPC_STATUS_FLAGS_SHIFT	6
#define IPC_STATUS_FLAGS_MASK	0xF
#define IPC_STATUS_FLAGS(flgs)	\
	(((flgs) & IPC_STATUS_FLAGS_MASK) << IPC_STATUS_FLAGS_SHIFT)
#define IPC_STATUS_FLAGS_TEST(status, flgs)	\
	(((status) >> IPC_STATUS_FLAGS_SHIFT) & (flgs) & IPC_STATUS_FLAGS_MASK)

/* The delivery number of a message for a service with LEADER_IPC (VFS): the
 * kernel counts the messages from ANY that it gives to the leader and to the
 * threads of its receive pool. The service handles them in this order. A
 * notification is not counted: it has the number of the message before it. The
 * number uses all other bits of the status: a service can continue with many
 * later messages while the thread with one message does not run.
 */
#define IPC_STATUS_SEQ_SHIFT	10
#define IPC_STATUS_SEQ_MASK	0x3FFFFF
#define IPC_STATUS_SEQ(status)	\
	(((unsigned) (status) >> IPC_STATUS_SEQ_SHIFT) & IPC_STATUS_SEQ_MASK)
#define IPC_STATUS_SEQ_TO(seq)	\
	(((unsigned) (seq) & IPC_STATUS_SEQ_MASK) << IPC_STATUS_SEQ_SHIFT)

#endif /* IPC_CONST_H */
