/*
 * libarchive(3) writes and reads archives in the way that pkg(8) uses it: a
 * pax archive with each compression of the base (zstd, xz, bzip2, gzip and
 * none). It extracts files, hard links and symbolic links to the disk, with
 * their owners, modes and times.
 *
 * Root cause that the check protects from: the base had no zstd, and its
 * libarchive did not know zstd. The packages of MINIX-CS have the zstd
 * compression, thus no program of the base could read them. The restore of
 * the owner of a symbolic link also needs lchown(2).
 */
#include <sys/stat.h>

#include <archive.h>
#include <archive_entry.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define TOP	"/tmp/libarchive"
#define SIZE	300000

static char data[SIZE], back[SIZE + 1];
static int fail;

static void
check(int ok, const char *filter, const char *what)
{
	if (!ok) {
		printf("FAIL: %s: %s\n", filter, what);
		fail = 1;
	}
}

static int
add(struct archive *a, const char *name, int type, const char *target,
    size_t size)
{
	struct archive_entry *e = archive_entry_new();
	int r;

	archive_entry_set_pathname(e, name);
	archive_entry_set_filetype(e, type);
	archive_entry_set_perm(e, 0640);
	archive_entry_set_uid(e, 3);
	archive_entry_set_gid(e, 4);
	archive_entry_set_mtime(e, 1000000, 0);
	archive_entry_set_size(e, size);
	if (type == AE_IFLNK)
		archive_entry_set_symlink(e, target);
	else if (target != NULL)
		archive_entry_set_hardlink(e, target);
	r = archive_write_header(a, e) == ARCHIVE_OK &&
	    (size == 0 || archive_write_data(a, data, size) == (la_ssize_t)size);
	if (!r)
		printf("%s: %s\n", name, archive_error_string(a));
	archive_entry_free(e);
	return r;
}

static void
test(const char *filter)
{
	struct archive *a, *d;
	struct archive_entry *e;
	struct stat st, hl, sl;
	FILE *f;
	int r, n = 0;

	system("rm -rf " TOP);
	if (mkdir(TOP, 0755) != 0 || chdir(TOP) != 0) {
		perror(TOP);
		exit(1);
	}

	a = archive_write_new();
	r = strcmp(filter, "none") == 0 ? archive_write_add_filter_none(a) :
	    archive_write_add_filter_by_name(a, filter);
	check(r == ARCHIVE_OK, filter, "the library has the compression");
	check(archive_write_set_format_pax_restricted(a) == ARCHIVE_OK &&
	    archive_write_open_filename(a, "a.pkg") == ARCHIVE_OK, filter,
	    "open the archive to write");
	check(add(a, "file", AE_IFREG, NULL, SIZE), filter, "write a file");
	check(add(a, "hard", AE_IFREG, "file", 0), filter,
	    "write a hard link");
	check(add(a, "link", AE_IFLNK, "file", 0), filter,
	    "write a symbolic link");
	check(archive_write_close(a) == ARCHIVE_OK, filter,
	    "close the archive");
	archive_write_free(a);

	a = archive_read_new();
	archive_read_support_filter_all(a);
	archive_read_support_format_all(a);
	d = archive_write_disk_new();
	archive_write_disk_set_options(d, ARCHIVE_EXTRACT_OWNER |
	    ARCHIVE_EXTRACT_PERM | ARCHIVE_EXTRACT_TIME);
	check(archive_read_open_filename(a, "a.pkg", 65536) == ARCHIVE_OK,
	    filter, "open the archive to read");
	while ((r = archive_read_next_header(a, &e)) == ARCHIVE_OK) {
		n++;
		r = archive_read_extract2(a, e, d);
		if (r != ARCHIVE_OK) {
			printf("%s: %s\n", archive_entry_pathname(e),
			    archive_error_string(a));
			check(0, filter, "extract an entry");
		}
	}
	check(r == ARCHIVE_EOF && n == 3, filter, "read three entries");
	archive_read_free(a);
	archive_write_free(d);

	check(stat("file", &st) == 0 && st.st_size == SIZE &&
	    (st.st_mode & 07777) == 0640 && st.st_uid == 3 && st.st_gid == 4 &&
	    st.st_mtime == 1000000, filter, "the attributes of the file");
	check(stat("hard", &hl) == 0 && hl.st_ino == st.st_ino, filter,
	    "the hard link");
	check(lstat("link", &sl) == 0 && S_ISLNK(sl.st_mode) &&
	    sl.st_uid == 3 && sl.st_gid == 4, filter,
	    "the symbolic link and its owner");
	check((f = fopen("file", "r")) != NULL &&
	    fread(back, 1, sizeof(back), f) == SIZE &&
	    memcmp(back, data, SIZE) == 0, filter, "the data");
	if (f != NULL)
		fclose(f);
	chdir("/");
	system("rm -rf " TOP);
}

int
main(void)
{
	static const char *filters[] = { "zstd", "xz", "bzip2", "gzip",
	    "none" };
	unsigned int i;

	alarm(120);
	/* Text that compresses, but not to nothing. */
	for (i = 0; i < SIZE; i++)
		data[i] = "MINIX-CS package"[i % 16] ^ (random() % 7 == 0);
	for (i = 0; i < sizeof(filters) / sizeof(filters[0]); i++)
		test(filters[i]);
	if (!fail)
		printf("libarchive: OK\n");
	return fail;
}
