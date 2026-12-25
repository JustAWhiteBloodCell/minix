#include "syslib.h"

#include <minix/vm.h>
#include <string.h>

/*===========================================================================*
 *                                vm_lowmem_notify			     *
 *===========================================================================*/
int vm_lowmem_notify(void)
{
/* Ask VM for a notification (ipc_notify() from VM_PROC_NR) when the free
 * memory is low. The caller then gives memory of its caches back to VM.
 */
	message m;

	memset(&m, 0, sizeof(m));
	return _taskcall(VM_PROC_NR, VM_LOWMEM, &m);
}
