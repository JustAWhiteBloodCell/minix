
#include "syslib.h"

#include <string.h>
#include <minix/vm.h>

/*===========================================================================*
 *                                vm_fork				     *
 *===========================================================================*/
int vm_fork(endpoint_t ep, int slot, endpoint_t *childep)
{
    message m;
    int result;

    memset(&m, 0, sizeof(m));
    m.VMF_ENDPOINT = ep;
    m.VMF_SLOTNO = slot;

    result = _taskcall(VM_PROC_NR, VM_FORK, &m);

    *childep = m.VMF_CHILD_ENDPOINT;

    return(result);
}


/*===========================================================================*
 *                                vm_thread				     *
 *===========================================================================*/
int vm_thread(endpoint_t ep, int slot, endpoint_t *childep)
{
/* Make a thread in slot 'slot' that shares the address space of 'ep'. */
    message m;
    int result;

    memset(&m, 0, sizeof(m));
    m.VMF_ENDPOINT = ep;
    m.VMF_SLOTNO = slot;

    result = _taskcall(VM_PROC_NR, VM_THREAD, &m);

    *childep = m.VMF_CHILD_ENDPOINT;

    return(result);
}
