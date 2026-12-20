#include "kernel/kernel.h"
#include "arch_proto.h"

/*
 * The IPC routines that the kernel maps into each process (see
 * usermapped_glo_ipc.S). arch_phys_map_reply() selects one set.
 */
struct minix_ipcvecs minix_ipcvecs_softint __section(".usermapped") = {
	.send		= usermapped_send_softint,
	.receive	= usermapped_receive_softint,
	.sendrec	= usermapped_sendrec_softint,
	.sendnb		= usermapped_sendnb_softint,
	.replyrec	= usermapped_replyrec_softint,
	.notify		= usermapped_notify_softint,
	.do_kernel_call	= usermapped_do_kernel_call_softint,
	.senda		= usermapped_senda_softint,
	.park		= usermapped_park_softint,
	.unpark		= usermapped_unpark_softint
};

struct minix_ipcvecs minix_ipcvecs_syscall __section(".usermapped") = {
	.send		= usermapped_send_syscall,
	.receive	= usermapped_receive_syscall,
	.sendrec	= usermapped_sendrec_syscall,
	.sendnb		= usermapped_sendnb_syscall,
	.replyrec	= usermapped_replyrec_syscall,
	.notify		= usermapped_notify_syscall,
	.do_kernel_call	= usermapped_do_kernel_call_syscall,
	.senda		= usermapped_senda_syscall,
	.park		= usermapped_park_syscall,
	.unpark		= usermapped_unpark_syscall
};
