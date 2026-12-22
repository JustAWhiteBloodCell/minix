/*
 * Change the link target in a Rock Ridge ISO image, for isofs_link.sh.
 *
 * makefs writes an SL entry for a symbolic link. The entry has a header of
 * 5 bytes ("SL", length, version, flags) and components. A component has 2
 * bytes (flags, length) and the name, without a null character. For the link
 * target "mxhlinkabcd" this program makes the SL entry 4 bytes shorter, and
 * writes a padding entry ("PD", length 4, version 1) in these 4 bytes. The
 * SL entry then has 7 bytes for the name ("mxhlink"). The second argument
 * is the length that the component gives.
 *
 * Usage: isofs_link IMAGE LENGTH
 */
#include <err.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TARGET		"mxhlinkabcd"
#define TARGET_LEN	(sizeof(TARGET) - 1)
#define PAD_LEN		4
#define SL_LEN		(5 + 2 + TARGET_LEN)

int
main(int argc, char **argv)
{
	unsigned char *image, *p;
	FILE *fp;
	long i, size;
	int found = 0;

	if (argc != 3)
		errx(1, "usage: isofs_link IMAGE LENGTH");
	if ((fp = fopen(argv[1], "r+")) == NULL)
		err(1, "%s", argv[1]);
	if (fseek(fp, 0, SEEK_END) != 0 || (size = ftell(fp)) <= 0)
		err(1, "size of %s", argv[1]);
	if ((image = malloc(size)) == NULL)
		err(1, "malloc");
	rewind(fp);
	if (fread(image, 1, size, fp) != (size_t)size)
		err(1, "read %s", argv[1]);

	for (i = 0; i + (long)SL_LEN <= size; i++) {
		p = image + i;
		if (p[0] != 'S' || p[1] != 'L' || p[2] != SL_LEN ||
		    p[6] != TARGET_LEN || memcmp(p + 7, TARGET, TARGET_LEN))
			continue;
		p[2] = SL_LEN - PAD_LEN;
		p[6] = atoi(argv[2]);
		memcpy(p + SL_LEN - PAD_LEN, "PD\004\001", PAD_LEN);
		found++;
	}
	if (found == 0)
		errx(1, "no SL entry for " TARGET " in %s", argv[1]);

	rewind(fp);
	if (fwrite(image, 1, size, fp) != (size_t)size || fclose(fp) != 0)
		err(1, "write %s", argv[1]);
	return 0;
}
