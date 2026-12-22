/*
 * sys/disklabel.h of FreeBSD. The disk label of NetBSD has the same form on
 * the disk; the functions of geom_bsd_enc.c read it.
 */
#ifndef _UFS_SYS_DISKLABEL_H_
#define _UFS_SYS_DISKLABEL_H_

#include_next <sys/disklabel.h>
#include <disktab.h>

#define	BBSIZE	8192		/* the size of the boot area with the label */

int	bsd_disklabel_le_dec(u_char *ptr, struct disklabel *d, int maxpart);

#endif /* !_UFS_SYS_DISKLABEL_H_ */
