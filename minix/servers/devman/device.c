#include "devman.h"
#include "proto.h"


static struct devman_device*devman_dev_add_child(struct devman_device
	*parent, struct devman_device_info *devinf);
static struct devman_device *_find_dev(struct devman_device *dev, int
	dev_id);
static struct devman_static_info_inode *devman_dev_add_static_info(struct
	devman_device *dev, char *name, char *data);
static int devman_dev_add_info(struct devman_device *dev, struct
	devman_device_info_entry *entry, char *buf);

static int devman_del_device(struct devman_device *dev);
static void devman_remove(struct devman_device *dev);

static int next_device_id = 1;

static struct inode_stat default_dir_stat = {
	/* .mode  = */ S_IFDIR | S_IRUSR | S_IRGRP | S_IROTH,
	/* .uid   = */ 0,
	/* .gid   = */ 0,
	/* .size  = */ 0,
	/* .dev   = */ NO_DEV,
};

static struct inode_stat default_file_stat = {
	/* .mode  = */ S_IFREG | S_IRUSR | S_IRGRP | S_IROTH,
	/* .uid   = */ 0,
	/* .gid   = */ 0,
	/* .size  = */ 0x1000,
	/* .dev   = */ NO_DEV,
};


static struct devman_device root_dev; 

/*===========================================================================*
 *           devman_dev_name                                                 *
 *===========================================================================*/
static const char *
devman_dev_name(struct devman_device *dev)
{
	/* The name stays after the device leaves the tree (devman_remove()). */
	if (dev->info != NULL)
		return (const char *) dev->info + dev->info->name_offset;
	return get_inode_name(dev->inode.inode);
}

/*===========================================================================*
 *           devman_generate_path                                            *
 *===========================================================================*/
static int 
devman_generate_path(char* buf, int len, struct devman_device *dev)
{
	int res =0;
 	const char * name = ".";
	const char * sep = "/";
	
	if (dev != NULL) {
		res = devman_generate_path(buf, len, dev->parent);
		if (res != 0) {
			return res;
		}
		name = devman_dev_name(dev);
	}
	
	/* does it fit? */
	if (strlen(buf) + strlen(name) + strlen(sep) + 1 > len) {
		return ENOMEM;
	}

	strcat(buf, name);
	strcat(buf, sep);
	
	return 0;		
}

/*===========================================================================*
 *          devman_device_event                                              *
 *===========================================================================*/
static void
devman_device_event(const char *what, struct devman_device *dev)
{
	char text[DEVMAN_STRING_LEN];
	char id[12]; /* this fits the device ID " 0xXXXXXXXX" */
	int res;

	strlcpy(text, what, sizeof(text));
	res = devman_generate_path(text, sizeof(text) - sizeof(id) + 1, dev);
	if (res)
		panic("devman_device_event: devman_generate_path failed: %d",
		    res);
	snprintf(id, sizeof(id), " 0x%08x", dev->dev_id);
	strlcat(text, id, sizeof(text));
	if (dev->driver != NONE) {
		strlcat(text, " ", sizeof(text));
		strlcat(text, dev->driver_info->data, sizeof(text));
	}

	devctl_post(text);
}

/*===========================================================================*
 *          devman_static_info_read                                          *
 *===========================================================================*/
static ssize_t
devman_static_info_read(char *ptr, size_t len, off_t offset, void *data)
{
	struct devman_static_info_inode *n;

	n = (struct devman_static_info_inode *) data;

	buf_init(ptr, len, offset);
	buf_printf("%s\n", n->data);
	return buf_result();
}

/*===========================================================================*
 *           devman_init_devices                                             *
 *===========================================================================*/
void devman_init_devices() 
{

	root_dev.dev_id =    0;
	root_dev.major  =   -1;
	root_dev.owner  =    0;
	root_dev.driver =  NONE;
	root_dev.parent = NULL;

	root_dev.inode.inode= 
		add_inode(get_root_inode(), "devices",
		    NO_INDEX, &default_dir_stat, 0, &root_dev.inode);


	TAILQ_INIT(&root_dev.children);
	TAILQ_INIT(&root_dev.infos);
}


/*===========================================================================*
 *           do_reply                                                        *
 *===========================================================================*/
static void do_reply(message *msg, int res)
{
	msg->m_type = DEVMAN_REPLY;
	msg->DEVMAN_RESULT = res;
	ipc_send(msg->m_source, msg);
}

/*===========================================================================*
 *           do_add_device                                                   *
 *===========================================================================*/
int do_add_device(message *msg)
{
	endpoint_t ep = msg->m_source;
	int res;
	struct devman_device *dev;
	struct devman_device *parent;
	struct devman_device_info *devinf = NULL;
	char label[DS_MAX_KEYLEN];
	size_t len;

	/* The tree exists after the mount of the file system. */
	if (root_dev.inode.inode == NULL) {
		do_reply(msg, EAGAIN);
		return 0;
	}
	
	devinf = malloc(msg->DEVMAN_GRANT_SIZE);

	if (devinf == NULL) {
		res = ENOMEM;
		do_reply(msg, res);
		return 0;
	}
	
	res = sys_safecopyfrom(ep, msg->DEVMAN_GRANT_ID,
	          0, (vir_bytes) devinf, msg->DEVMAN_GRANT_SIZE);

	if (res != OK) {
		res = EINVAL;
		free(devinf);
		do_reply(msg, res);
		return 0;
	}

	if ((parent = _find_dev(&root_dev, devinf->parent_dev_id))
		 == NULL || parent->removed) {
		res = ENODEV;
		free(devinf);
		do_reply(msg, res);
		return 0;
	}

	/* The name must end in the buffer and fit in a directory entry. */
	if (devinf->name_offset >= msg->DEVMAN_GRANT_SIZE ||
	    (len = strnlen((char *) devinf + devinf->name_offset,
	    msg->DEVMAN_GRANT_SIZE - devinf->name_offset)) ==
	    msg->DEVMAN_GRANT_SIZE - devinf->name_offset || len > NAME_MAX) {
		free(devinf);
		do_reply(msg, EINVAL);
		return 0;
	}

	/* A device of the same name that a process added before: */
	TAILQ_FOREACH(dev, &parent->children, siblings) {
		if (dev->removed || strcmp(devman_dev_name(dev),
		    (char *) devinf + devinf->name_offset) != 0)
			continue;
		/* A driver that started again does not know its old devices,
		 * and a driver that stopped cannot remove its devices. The
		 * device of a different service that runs stays. RS gives
		 * the label to the new process of a service that starts
		 * again, before its initialization: an owner without a label
		 * stopped, also if PM did not yet release it.
		 */
		if (dev->owner != ep &&
		    ds_retrieve_label_name(label, dev->owner) == OK &&
		    getnpid(dev->owner) >= 0) {
			free(devinf);
			do_reply(msg, EEXIST);
			return 0;
		}
		devman_remove(dev);
		break;
	}

	dev = devman_dev_add_child(parent, devinf);

	if (dev == NULL) {
		res = ENODEV;
		free(devinf);
		do_reply(msg, res);
		return 0;
	}

	dev->state = DEVMAN_DEVICE_UNBOUND;
	
	dev->owner = msg->m_source;

	msg->DEVMAN_DEVICE_ID = dev->dev_id;
		
	devman_device_event(ADD_STRING, dev);

	do_reply(msg, res);
	return 0;
}


/*===========================================================================*
 *           _find_dev                                                       *
 *===========================================================================*/
static struct devman_device *
_find_dev(struct devman_device *dev, int dev_id)
{
	struct devman_device *_dev;

	if(dev->dev_id == dev_id)
		return dev;

	TAILQ_FOREACH(_dev, &dev->children, siblings) {

		struct devman_device *t = _find_dev(_dev, dev_id);

		if (t !=NULL) {
			return t;
		}
	}

	return NULL;
}

/*===========================================================================*
 *           devman_find_dev                                                 *
 *===========================================================================*/
struct devman_device *devman_find_device(int dev_id)
{
	return _find_dev(&root_dev, dev_id);
}

/*===========================================================================*
 *           devman_dev_add_static_info                                      *
 *===========================================================================*/
static struct devman_static_info_inode *
devman_dev_add_static_info
(struct devman_device *dev, char * name, char *data)
{
	struct devman_inode *inode;
	struct devman_static_info_inode *st_inode;
	
	
	st_inode          = malloc(sizeof(struct devman_static_info_inode));
	if (st_inode == NULL)
		panic("devman_dev_add_static_info: out of memory");
	st_inode->dev     = dev;
	
	strncpy(st_inode->data, data, DEVMAN_STRING_LEN);
	/* if string is longer it's truncated */
	st_inode->data[DEVMAN_STRING_LEN-1] = 0;

	inode          = malloc (sizeof(struct devman_inode));
	if (inode == NULL)
		panic("devman_dev_add_static_info: out of memory");
	inode->data    = st_inode;
	inode->read_fn = devman_static_info_read;
	
	inode->inode = add_inode(dev->inode.inode, name,
			NO_INDEX, &default_file_stat, 0, inode);
	
	/* add info to info_list */
	TAILQ_INSERT_HEAD(&dev->infos, inode, inode_list);

	return st_inode;
}

/*===========================================================================*
 *           devman_dev_add_child                                            *
 *===========================================================================*/
static struct devman_device* 
devman_dev_add_child
(struct devman_device *parent, struct devman_device_info *devinf)
{
	int i;
	char * buffer = (char *) (devinf);
	char tmp_buf[128];
	struct devman_device_info_entry *entries;

	/* create device */
	struct devman_device * dev = malloc(sizeof(struct devman_device));
	if (dev == NULL) {
		panic("devman_dev_add_child: out of memory\n");
	}


	if (parent == NULL) {
		free(dev);
		return NULL;
	}
	
	dev->ref_count = 1;
	dev->removed = FALSE;

	/* set dev_info */
	dev->parent   = parent;
	dev->info = devinf;
    
    dev->dev_id = next_device_id++;

	dev->inode.inode = 
		add_inode(parent->inode.inode, buffer + devinf->name_offset,
		    NO_INDEX, &default_dir_stat, 0, &dev->inode);
		
	TAILQ_INIT(&dev->children);
	TAILQ_INIT(&dev->infos);

	/* create information inodes */
	entries = (struct devman_device_info_entry *) 
		(buffer + sizeof(struct devman_device_info));
	
	for (i = 0; i < devinf->count ; i++) {
		devman_dev_add_info(dev, &entries[i], buffer);
	}

	/* make device ID accessible to user land */
	snprintf(tmp_buf, DEVMAN_STRING_LEN, "%d",dev->dev_id);
	devman_dev_add_static_info(dev, "devman_id", tmp_buf);

	/* the label of the driver; empty while the device has no driver */
	dev->driver = NONE;
	dev->driver_info = devman_dev_add_static_info(dev, "driver", "");

	TAILQ_INSERT_HEAD(&parent->children, dev, siblings);
	
	devman_get_device(parent);

	/* FUTURE TODO: create links(BUS, etc) */
	return dev;
}

/*===========================================================================*
 *           devman_dev_add_info                                             *
 *===========================================================================*/
static int 
devman_dev_add_info
(struct devman_device *dev, struct devman_device_info_entry *entry, char *buf)
{
	switch(entry->type) {
	
	case DEVMAN_DEVINFO_STATIC:
			devman_dev_add_static_info(dev,
			    buf + entry->name_offset, buf + entry->data_offset);
			return 0;

	case DEVMAN_DEVINFO_DYNAMIC:
		/* TODO */
		/* fall through */
	default:
		return -1;
	}
}

/*===========================================================================*
 *           do_del_device                                                   *
 *===========================================================================*/
int do_del_device(message *msg)
{
	int dev_id = msg->DEVMAN_DEVICE_ID;
	
	int res=0;
	
	struct devman_device *dev = _find_dev(&root_dev, dev_id);
	
	if (dev == NULL )  {
		printf("devman: no dev with id %d\n",dev_id);
		res = ENODEV;
	}

	/* only the process that added the device can delete it */
	if (dev != NULL && dev->owner != msg->m_source)
		res = EPERM;
	else if (dev != NULL && dev->removed)
		res = ENODEV;

	if (!res)
		devman_remove(dev);

	do_reply(msg, res);

	return 0;
}

/*===========================================================================*
 *           devman_unlink                                                   *
 *===========================================================================*/
static void
devman_unlink(struct devman_device *dev)
{
/* The inodes of the device and of its children are deleted: forget them. */
	struct devman_device *child;
	struct devman_inode *inode;

	TAILQ_FOREACH(inode, &dev->infos, inode_list)
		inode->inode = NULL;
	dev->inode.inode = NULL;
	TAILQ_FOREACH(child, &dev->children, siblings)
		devman_unlink(child);
}

/*===========================================================================*
 *           devman_remove                                                   *
 *===========================================================================*/
static void
devman_remove(struct devman_device *dev)
{
/* Remove the device and its children for the process that added it. The
 * names leave the tree at once, so that a process can add a device of the
 * same name. The memory stays until the last reference goes: a driver that
 * RS bound to the device keeps a reference until RS unbinds it.
 */
	struct devman_device *child, *next;

	if (dev->removed)
		return;

	TAILQ_FOREACH_SAFE(child, &dev->children, siblings, next)
		devman_remove(child);

	if (dev->driver != NONE)
		devman_device_event(DETACH_STRING, dev);
	devman_device_event(REMOVE_STRING, dev);
	if (dev->state == DEVMAN_DEVICE_BOUND)
		dev->state = DEVMAN_DEVICE_ZOMBIE;
	dev->removed = TRUE;

	if (dev->inode.inode != NULL) {
		delete_inode(dev->inode.inode);	/* also of the children */
		devman_unlink(dev);
	}

	devman_put_device(dev);
}

/*===========================================================================*
 *           devman_get_device                                               *
 *===========================================================================*/
void devman_get_device(struct devman_device *dev)
{
	if (dev == NULL || dev == &root_dev) {
		return;
	}
	dev->ref_count++;
}

/*===========================================================================*
 *           devman_put_device                                               *
 *===========================================================================*/
void devman_put_device(struct devman_device *dev)
{
	if (dev == NULL || dev == &root_dev ) {
		return;
	}
	dev->ref_count--;
	if (dev->ref_count == 0) {
		devman_del_device(dev);
	}
}

/*===========================================================================*
 *           devman_del_device                                               *
 *===========================================================================*/
static int devman_del_device(struct devman_device *dev)
{
	/* does device have children -> error */
	/* evtl. remove links */

	/* free devinfo inodes */
	struct devman_inode *inode, *_inode;
	
	TAILQ_FOREACH_SAFE(inode, &dev->infos, inode_list, _inode) {

		if (inode->inode != NULL)
			delete_inode(inode->inode);
		
		TAILQ_REMOVE(&dev->infos, inode, inode_list);
		
		if (inode->data) {
			free(inode->data);
		}
		
		free(inode);
	}

	/* free device inode */
	if (dev->inode.inode != NULL)
		delete_inode(dev->inode.inode);

	/* remove from parent */
	TAILQ_REMOVE(&dev->parent->children, dev, siblings);

	devman_put_device(dev->parent);

	/* free devinfo */
	free(dev->info);
		
	/* free device */
	free(dev);
	return 0;
}

/*===========================================================================*
 *           do_set_driver                                                   *
 *===========================================================================*/
/*
 * Set the driver of a device: the process that serves the device, or NONE.
 * The bus driver that added the device sends this request when a driver
 * takes the device or lets it go (for example the PCI server, when a driver
 * reserves a PCI function). The request is asynchronous: devman does not
 * reply, and writes an error on the console. The registry gives the label
 * of the driver in the "driver" file of the device, and sends an ATTACH or
 * DETACH event.
 */
int do_set_driver(message *msg)
{
	struct devman_device *dev;
	endpoint_t driver = msg->DEVMAN_ENDPOINT;
	char label[DS_MAX_KEYLEN];
	int res = OK;

	dev = _find_dev(&root_dev, msg->DEVMAN_DEVICE_ID);
	if (dev == NULL || dev == &root_dev || dev->removed)
		res = ENODEV;
	else if (dev->owner != msg->m_source)
		res = EPERM;
	if (res != OK) {
		printf("devman: DEVMAN_SET_DRIVER from %d for device %ld: %d\n",
		    msg->m_source, msg->DEVMAN_DEVICE_ID, res);
		return res;
	}
	if (driver != dev->driver) {
		if (dev->driver != NONE) {
			devman_device_event(DETACH_STRING, dev);
			dev->driver = NONE;
			dev->driver_info->data[0] = '\0';
		}
		if (driver != NONE) {
			if (ds_retrieve_label_name(label, driver) != OK)
				snprintf(label, sizeof(label), "%d", driver);
			strlcpy(dev->driver_info->data, label,
			    sizeof(dev->driver_info->data));
			dev->driver = driver;
			devman_device_event(ATTACH_STRING, dev);
		}
	}
	return OK;
}
