/*
 * The statistics of ZFS, with the interface of Solaris. The header of
 * OpenZFS for the FreeBSD kernel has the GPL: this one replaces it.
 *
 * The service keeps the numbers, but there is no interface yet that shows
 * them to a program.
 */
#ifndef ZFS_MINIX_SYS_KSTAT_H
#define ZFS_MINIX_SYS_KSTAT_H

#include <sys/types.h>
#include <sys/param.h>
#include <sys/lock.h>
#include <sys/mutex.h>
#include <sys/sysctl.h>

#define KSTAT_STRLEN		255

/* The types of ks_data. */
#define KSTAT_TYPE_RAW		0
#define KSTAT_TYPE_NAMED	1
#define KSTAT_TYPE_INTR		2
#define KSTAT_TYPE_IO		3
#define KSTAT_TYPE_TIMER	4

#define KSTAT_FLAG_VIRTUAL	0x01	/* the caller has the data */
#define KSTAT_FLAG_WRITABLE	0x04
#define KSTAT_FLAG_NO_HEADERS	0x80

/* The second argument of ks_update. */
#define KSTAT_READ		0
#define KSTAT_WRITE		1

/* The types of a named value. */
#define KSTAT_DATA_CHAR		0
#define KSTAT_DATA_INT32	1
#define KSTAT_DATA_UINT32	2
#define KSTAT_DATA_INT64	3
#define KSTAT_DATA_UINT64	4
#define KSTAT_DATA_LONG		5
#define KSTAT_DATA_ULONG	6
#define KSTAT_DATA_STRING	7

typedef struct kstat kstat_t;

struct kstat {
	char		ks_module[KSTAT_STRLEN + 1];
	char		ks_name[KSTAT_STRLEN + 1];
	int		ks_type;
	int		ks_flags;
	void		*ks_data;
	uint32_t	ks_ndata;	/* the number of records in ks_data */
	size_t		ks_data_size;
	int		(*ks_update)(kstat_t *, int);
	void		*ks_private;	/* for the caller */
	void		*ks_private1;
	void		*ks_lock;
};

typedef struct kstat_named {
	char		name[KSTAT_STRLEN];
	unsigned char	data_type;
	union {
		char		c[16];
		int32_t		i32;
		uint32_t	ui32;
		int64_t		i64;
		uint64_t	ui64;
		long		l;
		unsigned long	ul;
		struct {
			union {
				char		*ptr;
				char		pad[8];
			} addr;
			uint32_t	len;
		} str;
	} value;
} kstat_named_t;

#define KSTAT_NAMED_STR_PTR(k)		((k)->value.str.addr.ptr)
#define KSTAT_NAMED_STR_BUFLEN(k)	((k)->value.str.len)

typedef struct kstat_io {
	uint64_t	nread, nwritten;	/* bytes */
	unsigned int	reads, writes;		/* operations */
	int64_t		wtime, wlentime, wlastupdate;	/* waiting */
	int64_t		rtime, rlentime, rlastupdate;	/* running */
	unsigned int	wcnt, rcnt;
} kstat_io_t;

/* The text of one record of a raw statistic. */
struct seq_file {
	char	*sf_buf;
	size_t	sf_size;
};
void	seq_printf(struct seq_file *, const char *, ...);

kstat_t	*kstat_create(const char *module, int instance, const char *name,
	    const char *cls, unsigned char type, unsigned int ndata,
	    unsigned char flags);
void	kstat_install(kstat_t *);
void	kstat_delete(kstat_t *);
void	kstat_set_raw_ops(kstat_t *, int (*headers)(char *, size_t),
	    int (*data)(char *, size_t, void *),
	    void *(*addr)(kstat_t *, loff_t));
void	kstat_set_seq_raw_ops(kstat_t *, int (*headers)(struct seq_file *),
	    int (*data)(char *, size_t, void *),
	    void *(*addr)(kstat_t *, loff_t));

#endif
