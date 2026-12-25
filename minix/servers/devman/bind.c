#include "devman.h"
#include "proto.h"

/*****************************************************************************
 *    do_bind_device                                                         *
 ****************************************************************************/
int do_bind_device(message *m)
{
	struct devman_device *dev;
	int res;
	endpoint_t src = m->m_source;

	/* check if msg comes from RS */
	if (src != RS_PROC_NR) {
		printf("[W] devman: bind request from %d, not from RS\n", src);
		m->m_type = DEVMAN_REPLY;
		m->DEVMAN_RESULT = EPERM;
		ipc_send(src, m);
		return 0;
	} else {
		/* get the device */
		dev = devman_find_device(m->DEVMAN_DEVICE_ID);
		/* bind device at device provider*/
		if (dev != NULL && !dev->removed) {
			m->m_type = DEVMAN_BIND;
			/* ...device ID and endpoint is still set */

#ifdef DEBUG
			printf("devman: bind call to %d for dev %d\n",
			    dev->owner, m->DEVMAN_DEVICE_ID);
#endif
			
			res = ipc_sendrec(dev->owner, m);
			if (res != OK) {
				printf("[W] devman.do_bind_device(): could not send "
				       "message to device owner (%d)\n", res);
				m->DEVMAN_RESULT= res;
			} else if (m->DEVMAN_RESULT != OK) {
				printf("[W] devman.do_bind_device(): driver could"
				       " not bind device (%ld)\n", m->DEVMAN_RESULT);
			} else {
				dev->state = DEVMAN_DEVICE_BOUND;
				devman_get_device(dev);
			}
		} else {
			m->DEVMAN_RESULT = ENODEV;
		}
		m->m_type = DEVMAN_REPLY;
		ipc_send(RS_PROC_NR, m);
	}
	return 0;
}

/*****************************************************************************
 *    do_unbind_device                                                       *
 ****************************************************************************/
int do_unbind_device(message *m)
{
	struct devman_device *dev;
	int res;
	endpoint_t src = m->m_source;

	/* check if msg comes from RS */
	if (src != RS_PROC_NR) {
		printf("devman: unbind request from %d, not from RS\n", src);
		return 0;
	} else {
		/* get the device */
		dev = devman_find_device(m->DEVMAN_DEVICE_ID);
		/* bind device at device provider*/
		if (dev != NULL) {

			m->m_type = DEVMAN_UNBIND;
			/* ...device ID and endpoint is still set */
#ifdef DEBUG
			printf("devman: unbind call to %d for dev %d\n",
			    dev->owner, m->DEVMAN_DEVICE_ID);
#endif
			/* RS unbinds the driver because the driver stops:
			 * the binding goes, and the owner gets a notice that
			 * it does not answer. The owner can wait for RS, for
			 * example while it stops, so devman does not wait for
			 * it. RS does not wait for devman either.
			 */
			if (!dev->removed &&
			    (res = asynsend3(dev->owner, m, AMF_NOREPLY)) != OK)
				printf("devman: unbind of device %d: owner %d: "
				    "%d\n", dev->dev_id, dev->owner, res);
			/* The binding has a reference (do_bind_device()). */
			if (dev->state == DEVMAN_DEVICE_BOUND) {
				dev->state = DEVMAN_DEVICE_UNBOUND;
				devman_put_device(dev);
			} else if (dev->state == DEVMAN_DEVICE_ZOMBIE)
				devman_put_device(dev);	/* the last one */
		} else {
			printf("devman: unbind of device %ld that is not there\n",
			    m->DEVMAN_DEVICE_ID);
		}
	}
	return 0;
}
