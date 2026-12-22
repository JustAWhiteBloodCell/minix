/*
 * A test service for the publish requests of DS (minix/servers/ds/store.c).
 * It writes "ok" and "FAIL" lines to the file that its first argument gives,
 * and then the line "done". Then it waits until RS stops it.
 *
 * 1. A publish that fails must not change the entry. Root cause of the
 *    issue: do_publish() freed the data of an entry that it could not
 *    overwrite, but the entry stayed in use with the pointer to the free
 *    memory. The next entry of the same size got this memory. The service
 *    publishes the entry A, tries to overwrite it with a grant that is not
 *    valid, and publishes the entry B. A must have its first data.
 * 2. A string with the length 0 has no null character. do_publish() writes
 *    the null character to data[length - 1], thus it must refuse this length
 *    itself: only the error of the kernel for a copy of 0 bytes (EDOM) kept
 *    it from the byte before the buffer. DS must give EINVAL.
 * 3. A key without a null character. Root cause of the issue:
 *    get_key_name() put the null character at the end of its buffer, so the
 *    key got old bytes of the stack. DS must give EINVAL.
 */
#include <minix/drivers.h>
#include <minix/com.h>
#include <minix/ds.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define KEY_A	"mxhds.a"
#define KEY_B	"mxhds.b"
#define SIZE	1000

static const char *out_path;

static void report(const char *fmt, ...)
{
	char line[160];
	va_list ap;
	int fd;

	va_start(ap, fmt);
	vsnprintf(line, sizeof(line), fmt, ap);
	va_end(ap);
	if ((fd = open(out_path, O_WRONLY | O_APPEND)) < 0)
		return;
	write(fd, line, strlen(line));
	close(fd);
}

/*
 * Send a publish request. The first KEY_LEN bytes of KEY are the key, and
 * GRANT and LEN give the data.
 */
static int publish(const char *key, size_t key_len, cp_grant_id_t grant,
	size_t len, int flags)
{
	cp_grant_id_t key_grant;
	message m;
	int r;

	key_grant = cpf_grant_direct(DS_PROC_NR, (vir_bytes)key, key_len,
	    CPF_READ);
	if (!GRANT_VALID(key_grant))
		return ENOMEM;
	memset(&m, 0, sizeof(m));
	m.m_type = DS_PUBLISH;
	m.m_ds_req.key_grant = key_grant;
	m.m_ds_req.key_len = key_len;
	m.m_ds_req.val_in.grant = grant;
	m.m_ds_req.val_len = len;
	m.m_ds_req.flags = flags;
	r = ipc_sendrec(DS_PROC_NR, &m);
	cpf_revoke(key_grant);
	return r != OK ? r : m.m_type;
}

static void check_failed_publish(void)
{
	static char a[SIZE], b[SIZE], got[SIZE];
	size_t len = sizeof(got);
	int r;

	memset(a, 'A', sizeof(a));
	memset(b, 'B', sizeof(b));
	if ((r = ds_publish_mem(KEY_A, a, sizeof(a), 0)) != OK) {
		report("FAIL publish of A: %d\n", r);
		return;
	}
	r = publish(KEY_A, sizeof(KEY_A), GRANT_INVALID, SIZE,
	    DSF_TYPE_MEM | DSF_OVERWRITE);
	if (r == OK)
		report("FAIL a publish with a bad grant gave OK\n");
	if ((r = ds_publish_mem(KEY_B, b, sizeof(b), 0)) != OK)
		report("FAIL publish of B: %d\n", r);

	if ((r = ds_retrieve_mem(KEY_A, got, &len)) != OK) {
		report("FAIL retrieve of A: %d\n", r);
		return;
	}
	if (len != sizeof(a) || memcmp(got, a, sizeof(a)) != 0) {
		/* DS can have the same memory in two entries: do not delete
		 * them, because a second free can stop DS.
		 */
		report("FAIL A has other data after a publish that failed "
		    "(%zu bytes, the first is '%c')\n", len, got[0]);
		return;
	}
	report("ok a publish that fails does not change the entry\n");

	/* A publish that succeeds changes the entry, also to a new size. */
	len = sizeof(got);
	if ((r = ds_publish_mem(KEY_A, b, SIZE / 2, DSF_OVERWRITE)) != OK ||
	    (r = ds_retrieve_mem(KEY_A, got, &len)) != OK)
		report("FAIL overwrite of A: %d\n", r);
	else if (len != SIZE / 2 || memcmp(got, b, len) != 0)
		report("FAIL A does not have the data of the overwrite\n");
	else
		report("ok a publish overwrites the entry\n");
	ds_delete_mem(KEY_A);
	ds_delete_mem(KEY_B);
}

static void check_empty_string(void)
{
	static char data[1];
	cp_grant_id_t grant;
	int r;

	grant = cpf_grant_direct(DS_PROC_NR, (vir_bytes)data, sizeof(data),
	    CPF_READ);
	r = publish(KEY_A, sizeof(KEY_A), grant, 0, DSF_TYPE_STR);
	cpf_revoke(grant);
	if (r == EINVAL)
		report("ok a string with the length 0 gives EINVAL\n");
	else
		report("FAIL a string with the length 0 gave %d\n", r);
}

static void check_key(void)
{
	int r;

	/* The value is the number in the grant field (DSF_TYPE_U32). */
	r = publish(KEY_A, sizeof(KEY_A) - 1, 1, 0, DSF_TYPE_U32);
	if (r == EINVAL)
		report("ok a key without a null character gives EINVAL\n");
	else
		report("FAIL a key without a null character gave %d\n", r);
}

static void sef_cb_signal(int signo)
{
	if (signo == SIGTERM)
		exit(0);
}

static int sef_cb_init(int type, sef_init_info_t *info)
{
	return OK;
}

int main(int argc, char **argv)
{
	message m;
	int status;

	sef_setcb_init_fresh(sef_cb_init);
	sef_setcb_signal_handler(sef_cb_signal);
	sef_startup();

	if (argc < 2)
		return 1;
	out_path = argv[1];

	check_key();
	check_empty_string();
	check_failed_publish();
	report("done\n");

	for (;;)
		(void)sef_receive_status(ANY, &m, &status);
}
