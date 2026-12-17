/*
 * Autoconfiguration of the NetBSD kernel programming interface: the
 * devices of the driver process, and the attachment of drivers to them.
 *
 * The driver process gives the configuration in the table nbkpi_cfdata,
 * as ioconf.c does in the NetBSD kernel. The table ends with an entry
 * that has a cf_name of NULL.
 */
#include <nbkpi.h>

extern struct cfdata nbkpi_cfdata[];

static device_t alldevs;

static device_t
device_create(struct cfdriver *cd, struct cfattach *ca, device_t parent)
{
	device_t dev, *devs;

	dev = kmem_zalloc(sizeof(*dev), KM_SLEEP);
	dev->dv_cfdriver = cd;
	dev->dv_cfattach = ca;
	dev->dv_parent = parent;
	if (ca != NULL && ca->ca_devsize > 0)
		dev->dv_private = kmem_zalloc(ca->ca_devsize, KM_SLEEP);
	dev->dv_properties = prop_dictionary_create();

	for (dev->dv_unit = 0; dev->dv_unit < cd->cd_nunits; dev->dv_unit++)
		if (cd->cd_devs[dev->dv_unit] == NULL)
			break;
	if (dev->dv_unit == cd->cd_nunits) {
		devs = realloc(cd->cd_devs, (cd->cd_nunits + 1) * sizeof(*devs));
		if (devs == NULL)
			panic("device_create: no memory");
		cd->cd_devs = devs;
		cd->cd_nunits++;
	}
	cd->cd_devs[dev->dv_unit] = dev;
	snprintf(dev->dv_xname, sizeof(dev->dv_xname), "%s%d", cd->cd_name,
	    dev->dv_unit);

	dev->dv_next = alldevs;
	alldevs = dev;
	return dev;
}

static void
device_destroy(device_t dev)
{
	device_t *dp;

	for (dp = &alldevs; *dp != NULL; dp = &(*dp)->dv_next) {
		if (*dp == dev) {
			*dp = dev->dv_next;
			break;
		}
	}
	dev->dv_cfdriver->cd_devs[dev->dv_unit] = NULL;
	prop_object_release(dev->dv_properties);
	if (dev->dv_private != NULL)
		kmem_free(dev->dv_private, dev->dv_cfattach->ca_devsize);
	kmem_free(dev, sizeof(*dev));
}

/* Make a root device, for example "pci0", that has no driver code. */
device_t
config_attach_root(struct cfdriver *cd, struct cfattach *ca, int unit)
{
	device_t dev;

	if (unit < cd->cd_nunits && cd->cd_devs[unit] != NULL)
		return cd->cd_devs[unit];
	dev = device_create(cd, ca, NULL);
	dev->dv_active = true;
	return dev;
}

int
config_match(device_t parent, cfdata_t cf, void *aux)
{
	return cf->cf_attach->ca_match(parent, cf, aux);
}

int
config_stdsubmatch(device_t parent, cfdata_t cf, const int *locs, void *aux)
{
	(void)locs;	/* The configuration has no locators. */
	return config_match(parent, cf, aux);
}

device_t
config_found(device_t parent, void *aux, cfprint_t print,
    const struct cfargs *args)
{
	cfdata_t cf, best = NULL;
	int pri, bestpri = 0;
	const int *locs = args != NULL ? args->locators : NULL;

	for (cf = nbkpi_cfdata; cf->cf_name != NULL; cf++) {
		if (strcmp(cf->cf_pname, parent->dv_cfdriver->cd_name) != 0)
			continue;
		if (args != NULL && args->submatch != NULL)
			pri = args->submatch(parent, cf, locs, aux);
		else
			pri = config_match(parent, cf, aux);
		if (pri > bestpri) {
			best = cf;
			bestpri = pri;
		}
	}

	if (best == NULL) {
		if (print != NULL && print(aux, device_xname(parent)) == UNCONF)
			aprint_normal(" not configured\n");
		return NULL;
	}

	return config_attach(parent, best, aux, print, args);
}

/* Call the search function of args for each line of the parent. */
void
config_search(device_t parent, void *aux, const struct cfargs *args)
{
	cfdata_t cf;

	for (cf = nbkpi_cfdata; cf->cf_name != NULL; cf++) {
		if (strcmp(cf->cf_pname, parent->dv_cfdriver->cd_name) != 0)
			continue;
		if (args != NULL && args->search != NULL)
			(void)args->search(parent, cf, NULL, aux);
		else if (config_probe(parent, cf, aux))
			(void)config_attach(parent, cf, aux, NULL, CFARGS_NONE);
	}
}

bool
config_probe(device_t parent, cfdata_t cf, void *aux)
{
	return config_match(parent, cf, aux) > 0;
}

device_t
config_attach(device_t parent, cfdata_t cf, void *aux, cfprint_t print,
    const struct cfargs *args)
{
	device_t dev;

	(void)args;
	dev = device_create(cf->cf_driver, cf->cf_attach, parent);
	aprint_normal("%s at %s", device_xname(dev), device_xname(parent));
	if (print != NULL)
		(void)print(aux, NULL);
	dev->dv_active = true;
	cf->cf_attach->ca_attach(parent, dev, aux);
	return dev;
}

int
config_detach_children(device_t parent, int flags)
{
	device_t dev;
	int error;

again:
	for (dev = alldevs; dev != NULL; dev = dev->dv_next) {
		if (dev->dv_parent == parent) {
			if ((error = config_detach(dev, flags)) != 0)
				return error;
			goto again;
		}
	}
	return 0;
}

int
config_detach(device_t dev, int flags)
{
	struct cfattach *ca = dev->dv_cfattach;
	device_t parent = dev->dv_parent;
	int error;

	if (ca != NULL && ca->ca_detach != NULL &&
	    (error = ca->ca_detach(dev, flags)) != 0)
		return error;
	if ((error = config_detach_children(dev, flags | DETACH_FORCE)) != 0)
		return error;
	dev->dv_active = false;
	if (parent != NULL && parent->dv_cfattach != NULL &&
	    parent->dv_cfattach->ca_childdetached != NULL)
		parent->dv_cfattach->ca_childdetached(parent, dev);
	if ((flags & DETACH_QUIET) == 0)
		aprint_normal("%s detached\n", device_xname(dev));
	device_destroy(dev);
	return 0;
}

void *
device_private(device_t dev)
{
	return dev->dv_private;
}

const char *
device_xname(device_t dev)
{
	return dev->dv_xname;
}

int
device_unit(device_t dev)
{
	return dev->dv_unit;
}

device_t
device_parent(device_t dev)
{
	return dev->dv_parent;
}

bool
device_is_active(device_t dev)
{
	return dev->dv_active;
}

bool
device_is_a(device_t dev, const char *name)
{
	return dev != NULL && strcmp(dev->dv_cfdriver->cd_name, name) == 0;
}

prop_dictionary_t
device_properties(device_t dev)
{
	return dev->dv_properties;
}

device_t
device_lookup(struct cfdriver *cd, int unit)
{
	if (unit < 0 || unit >= cd->cd_nunits)
		return NULL;
	return cd->cd_devs[unit];
}

void *
device_lookup_private(struct cfdriver *cd, int unit)
{
	device_t dev = device_lookup(cd, unit);

	return dev != NULL ? device_private(dev) : NULL;
}
