#include <sys/cdefs.h>
#include "namespace.h"
#include <lib.h>

#include <string.h>
#include <sys/mount.h>
#include <stdlib.h>
#include <stdio.h>
#include <sys/stat.h>
#include <minix/paths.h>
#include <minix/rs.h>
#include <minix/syslib.h>
#include <unistd.h>
#define OK	0

#define FSDEFAULT "mfs"

static char fspath[] = "/service/:/usr/pkg/service/"; /* Must include trailing '/' */

static int rs_down(char *label)
{
	char cmd[200];
	if(strlen(_PATH_MINIX_SERVICE)+strlen(label)+50 >= sizeof(cmd))
		return -1;
	sprintf(cmd, _PATH_MINIX_SERVICE " down '%s'", label);
	return system(cmd);
}

static char *find_option(const char *args, const char *name);

int minix_mount(char *special, char *name, int mountflags, int srvflags,
	  char *type, char *args)
{
  int r;
  message m;
  struct stat statbuf;
  char label[MNT_LABEL_LEN];
  char path[PATH_MAX];
  char cmd[512];
  char *p;
  char *rslabel, *rsdev;
  const char *rsflag;
  int reuse = 0;
  int use_existing = 0;

  /* Default values. */
  if (type == NULL) type = __UNCONST(FSDEFAULT);
  if (args == NULL) args = __UNCONST("");
  reuse = 0;
  memset(path, '\0', sizeof(path));

  /* Check service flags. */
  if(srvflags & MS_REUSE)
	reuse = 1;
  
  if(srvflags & MS_EXISTING)
	use_existing = 1;

  /* Make a label for the file system process. This label must be unique and
   * may currently not exceed 16 characters including terminating null. For
   * requests with an associated block device, we use the last path component
   * name of the block special file (truncated to 12 characters, which is
   * hopefully enough). For requests with no associated block device, we use
   * the device number and inode of the mount point, in hexadecimal form.
   */
  if (!use_existing) {
	if (special) {
		p = strrchr(special, '/');
		p = p ? p + 1 : special;
		if (strchr(p, '\'')) {
			errno = EINVAL;
			return -1;
		}
		snprintf(label, MNT_LABEL_LEN, "fs_%.12s", p);
	} else {
		/* check for a rslabel option in the arguments and try to use 
		 * that. 
		 */
		rslabel = find_option(args, "rslabel");
		if (rslabel != NULL){
			snprintf(label, MNT_LABEL_LEN, "%s", rslabel);
			free(rslabel);
		} else {
			if (stat(name, &statbuf) < 0) return -1;
			snprintf(label, MNT_LABEL_LEN, "fs_%llx_%llx",
			    (unsigned long long)statbuf.st_dev,
			    (unsigned long long)statbuf.st_ino);
		}
	}
  } else {
		/* label to long? */
		if (strlen(type) < MNT_LABEL_LEN) {
			snprintf(label, MNT_LABEL_LEN, "%s", type);
		} else {
			errno = ENOMEM;
			return -1;
		}
  }

  /* Sanity check on user input. */
  if(strchr(args, '\'')) {
  	errno = EINVAL;
	return -1;
  }
  /* start the fs-server if not using existing one */
  if (!use_existing) {
	/* See if the given type is even remotely valid. */

	char *testpath;
	testpath = strtok(fspath, ":");

	do {
		if (strlen(testpath) + strlen(type) >= sizeof(path)) {
			errno = E2BIG;
			return(-1);
		}

		strcpy(path, testpath);
		strcat(path, type);

		if (access(path, F_OK) == 0) break;

	} while ((testpath = strtok(NULL, ":")) != NULL);

	if (testpath == NULL) {
		/* We were not able to find type somewhere in "fspath" */
		errno = EINVAL;
		return(-1);
	}

	/*
	 * The option rsmajor=N makes the file server also the driver of the
	 * character devices of major N (devman serves /dev/devctl). The
	 * option rsdev=PATH gives the major with a device node.
	 */
	if ((rsdev = find_option(args, "rsmajor")) != NULL)
		rsflag = " -major '";
	else if ((rsdev = find_option(args, "rsdev")) != NULL)
		rsflag = " -dev '";
	else
		rsflag = "";
	r = snprintf(cmd, sizeof(cmd), _PATH_MINIX_SERVICE
		" %sup %s -label '%s'%s%s%s -args '%s %s %s%s'",
		reuse ? "-r ": "", path, label,
		rsflag, rsdev ? rsdev : "", rsdev ? "'" : "",
		special, name, args[0] ? "-o " : "", args);
	free(rsdev);
	if (r < 0 || (size_t)r >= sizeof(cmd)) {
		errno = E2BIG;
		return -1;
	}

	if ((r = system(cmd)) != 0) {
		fprintf(stderr, "mount: couldn't run %s\n", cmd);
		errno = r;
		return -1;
	}
  }
  
  /* Now perform mount(). */
  memset(&m, 0, sizeof(m));
  m.m_lc_vfs_mount.flags = mountflags;
  m.m_lc_vfs_mount.srvflags = srvflags;
  m.m_lc_vfs_mount.devlen = special ? strlen(special) + 1 : 0;
  m.m_lc_vfs_mount.pathlen = strlen(name) + 1;
  m.m_lc_vfs_mount.typelen = strlen(type) + 1;
  m.m_lc_vfs_mount.labellen = strlen(label) + 1;
  m.m_lc_vfs_mount.dev = (vir_bytes)special;
  m.m_lc_vfs_mount.path = (vir_bytes)name;
  m.m_lc_vfs_mount.type = (vir_bytes)type;
  m.m_lc_vfs_mount.label = (vir_bytes)label;
  r = _syscall(VFS_PROC_NR, VFS_MOUNT, &m);

  if (r != OK && !use_existing) {
	/* If mount() failed, tell RS to shutdown FS process.
	 * No error check - won't do anything with this error anyway.
	 */
	rs_down(label);
  }

  return r;
}

int minix_umount(const char *name, int srvflags)
{
  char label[MNT_LABEL_LEN];
  message m;
  int r;

  memset(&m, 0, sizeof(m));
  m.m_lc_vfs_umount.name = (vir_bytes)name;
  m.m_lc_vfs_umount.namelen = strlen(name) + 1;
  m.m_lc_vfs_umount.label = (vir_bytes)label;
  m.m_lc_vfs_umount.labellen = sizeof(label);
  r = _syscall(VFS_PROC_NR, VFS_UMOUNT, &m);

  /* don't shut down the driver when exist flag is set */	
  if (!(srvflags & MS_EXISTING)) {
	  if (r == OK && label[0] != '\0') {
		/* VFS returns the label of the unmounted file system to us,
		 * or no label if the server must keep running. */
		rs_down(label);
	}
  }

  return r;
}

/*
 * Find the value of the option NAME in the mount options ARGS (for example
 * "rw,rslabel=devman,rsmajor=137"). Return a copy that the caller must
 * free, or NULL if the option is not there.
 */
static char *find_option(const char *args, const char *name)
{
  size_t len = strlen(name);
  const char *p, *end;

  for (p = args; p != NULL && *p != '\0'; p = end ? end + 1 : NULL) {
	end = strchr(p, ',');
	if (strncmp(p, name, len) == 0 && p[len] == '=')
		return end ? strndup(p + len + 1, end - (p + len + 1)) :
		    strdup(p + len + 1);
  }
  return NULL;
}

