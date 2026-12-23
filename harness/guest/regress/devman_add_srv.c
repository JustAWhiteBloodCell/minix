/*
 * A test service for the requests of the devman server. It adds a device
 * "mxhtest" below the root of the device tree with a DEVMAN_ADD_DEV request,
 * and writes the result to the file that its first argument gives:
 *
 *   added ID        devman added the device and gave it the ID
 *   bind EPERM      devman refused a DEVMAN_BIND request that does not
 *                   come from RS, and replied
 *   del EPERM       devman refused to delete the device of another
 *                   process (the ID in the second argument)
 *   driver sent     the service sent DEVMAN_SET_DRIVER for that device.
 *                   The request is asynchronous and devman does not reply:
 *                   the script checks that the driver of the device did
 *                   not change
 *   FAIL ...        a request failed
 *
 * Then it waits until RS stops it. Each message that it receives after the
 * reply to the request is an error: devman must send one reply for each
 * request. The service appends "FAIL" lines for these messages to the file.
 * When RS stops the service, it removes the device (DEVMAN_DEL_DEV).
 */
#include <minix/drivers.h>
#include <minix/com.h>
#include <minix/devman.h>
#include <minix/ds.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define DEV_NAME	"mxhtest"
#define ATTR_NAME	"mxhattr"
#define ATTR_DATA	"mxhvalue"

static endpoint_t devman_ep;
static int dev_id = -1;
static const char *out_path;

static void report(const char *text)
{
	int fd;

	if ((fd = open(out_path, O_WRONLY | O_APPEND)) < 0)
		return;
	write(fd, text, strlen(text));
	close(fd);
}

static int add_device(void)
{
	struct {
		struct devman_device_info info;
		struct devman_device_info_entry entry;
		char strings[64];
	} req;
	char *s = req.strings;
	size_t base = offsetof(__typeof__(req), strings);
	cp_grant_id_t gid;
	message m;
	int r;

	memset(&req, 0, sizeof(req));
	req.info.count = 1;
	req.info.parent_dev_id = 0;
	req.info.name_offset = base;
	strcpy(s, DEV_NAME);
	s += strlen(DEV_NAME) + 1;
	req.entry.type = 0;	/* a static attribute */
	req.entry.name_offset = base + (s - req.strings);
	strcpy(s, ATTR_NAME);
	s += strlen(ATTR_NAME) + 1;
	req.entry.data_offset = base + (s - req.strings);
	strcpy(s, ATTR_DATA);

	gid = cpf_grant_direct(devman_ep, (vir_bytes)&req, sizeof(req),
	    CPF_READ);
	if (!GRANT_VALID(gid))
		return ENOMEM;
	memset(&m, 0, sizeof(m));
	m.m_type = DEVMAN_ADD_DEV;
	m.DEVMAN_GRANT_ID = gid;
	m.DEVMAN_GRANT_SIZE = sizeof(req);
	r = ipc_sendrec(devman_ep, &m);
	cpf_revoke(gid);
	if (r != OK)
		return r;
	if (m.m_type != DEVMAN_REPLY)
		return EBADMSG;
	if (m.DEVMAN_RESULT != OK)
		return m.DEVMAN_RESULT;
	dev_id = m.DEVMAN_DEVICE_ID;
	return OK;
}

/* Send a request about the device ID, and return the result. */
static int request(int type, int id)
{
	message m;
	int r;

	memset(&m, 0, sizeof(m));
	m.m_type = type;
	m.DEVMAN_DEVICE_ID = id;
	m.DEVMAN_ENDPOINT = sef_self();
	if ((r = ipc_sendrec(devman_ep, &m)) != OK)
		return r;
	if (m.m_type != DEVMAN_REPLY)
		return EBADMSG;
	return m.DEVMAN_RESULT;
}

static void del_device(void)
{
	message m;

	if (dev_id < 0)
		return;
	memset(&m, 0, sizeof(m));
	m.m_type = DEVMAN_DEL_DEV;
	m.DEVMAN_DEVICE_ID = dev_id;
	ipc_sendrec(devman_ep, &m);
	dev_id = -1;
}

static void sef_cb_signal(int signo)
{
	if (signo != SIGTERM)
		return;
	del_device();
	exit(0);
}

static int sef_cb_init(int type, sef_init_info_t *info)
{
	return OK;
}

int main(int argc, char **argv)
{
	char line[128];
	message m;
	int fd, r, status;

	sef_setcb_init_fresh(sef_cb_init);
	sef_setcb_signal_handler(sef_cb_signal);
	sef_startup();

	if (argc < 2 || (fd = open(argv[1], O_WRONLY | O_TRUNC)) < 0)
		return 1;
	close(fd);
	out_path = argv[1];

	if ((r = ds_retrieve_label_endpt("devman", &devman_ep)) != OK)
		snprintf(line, sizeof(line), "FAIL find devman: %d\n", r);
	else if ((r = add_device()) != OK)
		snprintf(line, sizeof(line), "FAIL DEVMAN_ADD_DEV: %d\n", r);
	else
		snprintf(line, sizeof(line), "added %d\n", dev_id);
	report(line);

	if (dev_id >= 0) {
		r = request(DEVMAN_BIND, dev_id);
		if (r == EPERM)
			report("bind EPERM\n");
		else {
			snprintf(line, sizeof(line),
			    "FAIL DEVMAN_BIND from a service gave %d\n", r);
			report(line);
		}
	}
	if (argc > 2) {
		r = request(DEVMAN_DEL_DEV, atoi(argv[2]));
		if (r == EPERM)
			report("del EPERM\n");
		else {
			snprintf(line, sizeof(line), "FAIL DEVMAN_DEL_DEV of "
			    "the device of another process gave %d\n", r);
			report(line);
		}
		memset(&m, 0, sizeof(m));
		m.m_type = DEVMAN_SET_DRIVER;
		m.DEVMAN_DEVICE_ID = atoi(argv[2]);
		m.DEVMAN_ENDPOINT = sef_self();
		if ((r = asynsend3(devman_ep, &m, AMF_NOREPLY)) == OK)
			report("driver sent\n");
		else {
			snprintf(line, sizeof(line), "FAIL DEVMAN_SET_DRIVER of "
			    "the device of another process gave %d\n", r);
			report(line);
		}
	}

	for (;;) {
		if (sef_receive_status(ANY, &m, &status) != OK)
			continue;
		snprintf(line, sizeof(line),
		    "FAIL message %d from %d after the reply\n",
		    m.m_type, m.m_source);
		report(line);
	}
}
