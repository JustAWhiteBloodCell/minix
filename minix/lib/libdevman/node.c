/*
 * Device nodes for bus drivers: add a node to the device tree of devman,
 * delete it, and set its driver. The functions return an error instead of
 * a panic: a bus driver must continue to work when devman is not there.
 */
#define _SYSTEM 1	/* for OK and the error codes of the system */

#include <minix/config.h>
#include <minix/const.h>
#include <minix/com.h>
#include <minix/devman.h>
#include <minix/ipc.h>
#include <minix/safecopies.h>
#include <minix/sysutil.h>
#include <minix/syslib.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* Send a request to devman, and give the result of the reply. */
static int
node_request(endpoint_t devman, message *m)
{
	int r;

	if ((r = ipc_sendrec(devman, m)) != OK)
		return r;
	if (m->m_type != DEVMAN_REPLY)
		return EIO;
	return m->DEVMAN_RESULT;
}

/*
 * Add the node NAME as a child of the node PARENT (0 for the root), with
 * NATTRS attributes. On success, store the ID of the node in IDP.
 */
int
devman_node_add(endpoint_t devman, int parent, const char *name,
	const struct devman_node_attr *attrs, int nattrs, int *idp)
{
	struct devman_device_info *info;
	struct devman_device_info_entry *entry;
	size_t size, off;
	cp_grant_id_t grant;
	message m;
	char *buf;
	int i, r;

	size = sizeof(*info) + nattrs * sizeof(*entry) + strlen(name) + 1;
	for (i = 0; i < nattrs; i++)
		size += strlen(attrs[i].name) + 1 + strlen(attrs[i].value) + 1;
	if ((buf = calloc(1, size)) == NULL)
		return ENOMEM;

	info = (struct devman_device_info *) buf;
	entry = (struct devman_device_info_entry *) (info + 1);
	off = sizeof(*info) + nattrs * sizeof(*entry);
	info->count = nattrs;
	info->parent_dev_id = parent;
	info->name_offset = off;
	strcpy(buf + off, name);
	off += strlen(name) + 1;
	for (i = 0; i < nattrs; i++) {
		entry[i].type = 0;	/* a static attribute */
		entry[i].name_offset = off;
		strcpy(buf + off, attrs[i].name);
		off += strlen(attrs[i].name) + 1;
		entry[i].data_offset = off;
		strcpy(buf + off, attrs[i].value);
		off += strlen(attrs[i].value) + 1;
	}

	grant = cpf_grant_direct(devman, (vir_bytes) buf, size, CPF_READ);
	if (!GRANT_VALID(grant)) {
		free(buf);
		return ENOMEM;
	}
	memset(&m, 0, sizeof(m));
	m.m_type = DEVMAN_ADD_DEV;
	m.DEVMAN_GRANT_ID = grant;
	m.DEVMAN_GRANT_SIZE = size;
	r = node_request(devman, &m);
	cpf_revoke(grant);
	free(buf);
	if (r == OK)
		*idp = m.DEVMAN_DEVICE_ID;
	return r;
}

/* Delete the node ID, which this process added. */
int
devman_node_del(endpoint_t devman, int id)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_type = DEVMAN_DEL_DEV;
	m.DEVMAN_DEVICE_ID = id;
	return node_request(devman, &m);
}

/*
 * Set the driver of the node ID, which this process added: the endpoint of
 * the process that serves the device, or NONE. The request is asynchronous
 * and devman does not reply. The PCI server sends it while it serves RS (a
 * driver stops), and RS is the signal manager of devman: a synchronous
 * request then waits for ever when devman has a signal that RS did not
 * handle yet, for example the SIGTERM of a shutdown.
 */
int
devman_node_set_driver(endpoint_t devman, int id, endpoint_t driver)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_type = DEVMAN_SET_DRIVER;
	m.DEVMAN_DEVICE_ID = id;
	m.DEVMAN_ENDPOINT = driver;
	return asynsend3(devman, &m, AMF_NOREPLY);
}
