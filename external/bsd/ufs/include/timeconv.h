/* timeconv.h of FreeBSD: time_t has 64 bits. */
#ifndef _UFS_TIMECONV_H_
#define _UFS_TIMECONV_H_

#define	_time32_to_time(t)	((time_t)(t))
#define	_time64_to_time(t)	((time_t)(t))
#define	_time_to_time32(t)	((int32_t)(t))
#define	_time_to_time64(t)	((int64_t)(t))

#endif /* !_UFS_TIMECONV_H_ */
