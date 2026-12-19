/*
 * The parts of LinuxKPI that MINIX-CS does not have: debugfs (lindebugfs of
 * FreeBSD is on pseudofs) and the ACPI notifiers (the ACPI events of
 * FreeBSD).
 *
 * A debugfs function that gives a dentry gives ERR_PTR(-ENODEV), as Linux
 * does without debugfs: the drivers continue without their debugfs files.
 * An ACPI notifier is accepted, but it gets no events.
 */
#include <linux/debugfs.h>
#include <linux/err.h>
#include <linux/notifier.h>

#include <linux/acpi.h>

struct dentry *
debugfs_create_file(const char *name __unused, umode_t mode __unused,
    struct dentry *parent __unused, void *data __unused,
    const struct file_operations *fops __unused)
{

	return (ERR_PTR(-ENODEV));
}

struct dentry *
debugfs_create_file_unsafe(const char *name, umode_t mode,
    struct dentry *parent, void *data, const struct file_operations *fops)
{

	return (debugfs_create_file(name, mode, parent, data, fops));
}

struct dentry *
debugfs_create_dir(const char *name __unused, struct dentry *parent __unused)
{

	return (ERR_PTR(-ENODEV));
}

void
debugfs_remove(struct dentry *dentry __unused)
{
}

void
debugfs_create_bool(const char *name __unused, umode_t mode __unused,
    struct dentry *parent __unused, bool *value __unused)
{
}

void
debugfs_create_atomic_t(const char *name __unused, umode_t mode __unused,
    struct dentry *parent __unused, atomic_t *value __unused)
{
}

int
register_acpi_notifier(struct notifier_block *nb __unused)
{

	return (0);
}

int
unregister_acpi_notifier(struct notifier_block *nb __unused)
{

	return (0);
}
