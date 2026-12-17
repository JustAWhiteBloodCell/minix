/*
 * madvise(2) and posix_madvise(3) accept each advice of <sys/mman.h> and
 * keep the data of the pages. They refuse an address that is not at a page
 * boundary and an unknown advice with EINVAL. audioplay(1) calls madvise.
 */
#include <sys/mman.h>

#include <err.h>
#include <errno.h>
#include <string.h>
#include <unistd.h>

int
main(void)
{
	size_t len = 4 * (size_t)getpagesize();
	unsigned char *p;
	size_t i;
	int advice, r;

	p = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE,
	    -1, 0);
	if (p == MAP_FAILED)
		err(1, "mmap");
	for (i = 0; i < len; i++)
		p[i] = (unsigned char)(i * 7);
	for (advice = MADV_NORMAL; advice <= MADV_SPACEAVAIL; advice++) {
		if (madvise(p, len, advice) != 0)
			err(1, "madvise advice %d", advice);
		if (advice <= POSIX_MADV_DONTNEED &&
		    (r = posix_madvise(p, len, advice)) != 0)
			errc(1, r, "posix_madvise advice %d", advice);
	}
	for (i = 0; i < len; i++)
		if (p[i] != (unsigned char)(i * 7))
			errx(1, "byte %zu changed after the advice", i);
	if (madvise(p, len, MADV_FREE) != 0)
		err(1, "madvise MADV_FREE");
	errno = 0;
	if (madvise(p + 1, len - 1, MADV_NORMAL) != -1 || errno != EINVAL)
		errx(1, "madvise accepts an address in a page");
	errno = 0;
	if (madvise(p, len, 99) != -1 || errno != EINVAL)
		errx(1, "madvise accepts an unknown advice");
	if (posix_madvise(p, len, 99) != EINVAL)
		errx(1, "posix_madvise accepts an unknown advice");
	return 0;
}
