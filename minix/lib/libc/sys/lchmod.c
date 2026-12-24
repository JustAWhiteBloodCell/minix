#include <sys/cdefs.h>
#include "namespace.h"
#include <lib.h>

#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>

/* Change the mode of a file. For a symbolic link, change the link itself. */
int lchmod(const char *name, mode_t mode)
{
  message m;

  memset(&m, 0, sizeof(m));
  m.m_lc_vfs_path.flags = AT_SYMLINK_NOFOLLOW;
  m.m_lc_vfs_path.mode = mode;
  _loadname(name, &m);
  return(_syscall(VFS_PROC_NR, VFS_CHMOD, &m));
}
