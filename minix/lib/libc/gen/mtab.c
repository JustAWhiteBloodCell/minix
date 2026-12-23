/*
 * Read the table of the mounts, /etc/mtab. Each line of the table is
 *
 *	special on mounted_on type type (flags)
 *
 *	load_mtab(prog_name)		read the table into memory
 *	get_mtab_entry(s1, s2, s3, s4)	give the next entry of the table
 *
 * load_mtab() gives 0, or writes an error message and gives -1. After the last
 * entry, get_mtab_entry() makes the first string empty and gives -1.
 */

#include <sys/types.h>
#include <lib.h>
#include <minix/minlib.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdio.h>

#define READ_SIZE  4096		  /* the table can have any size */

const char *etc_mtab = "/etc/mtab";	  /* name of the /etc/mtab file */
static char *mtab_in;		  /* the table */
static char *iptr;		  /* the next line to give */

int load_mtab(char *prog_name);
int get_mtab_entry(char dev[PATH_MAX], char mount_point[PATH_MAX],
	char type[MNTNAMELEN], char flags[MNTFLAGLEN]);
static void err(char *prog_name, const char *str);


int load_mtab(char *prog_name)
{
  char *buf = NULL, *p;
  size_t len = 0;
  ssize_t n;
  int fd;

  fd = open(etc_mtab, O_RDONLY);
  if (fd < 0) {
	err(prog_name, ": cannot open ");
	return(-1);
  }

  do {
	if ((p = realloc(buf, len + READ_SIZE + 1)) == NULL) {
		n = -1;
		break;
	}
	buf = p;
	n = read(fd, buf + len, READ_SIZE);
	if (n > 0) len += n;
  } while (n > 0);

  if (n < 0 || len == 0) {
	err(prog_name, ": cannot read ");
	free(buf);
	close(fd);
	return(-1);
  }
  close(fd);
  buf[len] = '\0';

  free(mtab_in);
  mtab_in = buf;
  iptr = buf;

  return(0);
}

int get_mtab_entry(char dev[PATH_MAX], char mount_point[PATH_MAX],
			char type[MNTNAMELEN], char flags[MNTFLAGLEN])
{
/* Return the next entry from mtab_in. */

  int r;

  if (iptr == NULL) {
	dev[0] = '\0';
	return(-1);
  }

  r = sscanf(iptr, "%s on %s type %s (%[^)]s\n",
		dev, mount_point, type, flags);
  if (r != 4) {
	dev[0] = '\0';
	return(-1);
  }

  iptr = strchr(iptr, '\n');	/* Find end of line */
  if (iptr != NULL) iptr++; 	/* Move to next line */
  return(0);
  
}

static void err(char *prog_name, const char *str)
{
  std_err(prog_name); 
  std_err(str);
  std_err(etc_mtab);
  perror(" ");
}
