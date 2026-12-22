/* libutil.h of FreeBSD: the functions that the UFS utilities use. */
#ifndef _UFS_LIBUTIL_H_
#define _UFS_LIBUTIL_H_

#include <stdint.h>
#include <util.h>

int	expand_number(const char *_buf, int64_t *_num);
int	expand_unsigned(const char *_buf, uint64_t *_num);

#endif /* !_UFS_LIBUTIL_H_ */
