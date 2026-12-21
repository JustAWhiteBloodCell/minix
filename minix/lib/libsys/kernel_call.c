#define _SYSTEM 1

#include <lib.h>
#include <minix/syslib.h>
#include <minix/sysutil.h>

/* The number of kernel calls of this process that have ended. A server can
 * read it to know that it entered the kernel after an event (VM uses it to
 * end the grace period of freed pages).
 */
unsigned int kernel_call_count;

int _kernel_call(int syscallnr, message *msgptr)
{
  int t, r;
  t = 1;
  while(1) {
      msgptr->m_type = syscallnr;
      do_kernel_call(msgptr);
      kernel_call_count++;
      r = msgptr->m_type;
      if(r != ENOTREADY) {
          break;
      }
      tickdelay(t++);
  }
  return r;
}

