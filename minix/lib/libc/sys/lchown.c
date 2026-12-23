#include <sys/cdefs.h>
#include "namespace.h"
#include <lib.h>

#include <fcntl.h>
#include <string.h>
#include <unistd.h>

#ifdef __weak_alias
__weak_alias(__posix_lchown, lchown)
#endif

/* Change the owner of a file. For a symbolic link, change the link itself. */
int lchown(const char *name, uid_t owner, gid_t grp)
{
  message m;

  memset(&m, 0, sizeof(m));
  m.m_lc_vfs_chown.len = strlen(name) + 1;
  m.m_lc_vfs_chown.owner = owner;
  m.m_lc_vfs_chown.group = grp;
  m.m_lc_vfs_chown.flags = AT_SYMLINK_NOFOLLOW;
  m.m_lc_vfs_chown.name = (vir_bytes)name;
  return(_syscall(VFS_PROC_NR, VFS_CHOWN, &m));
}
