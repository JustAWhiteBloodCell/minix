#!/bin/sh
#
# Make the generated headers of OpenRC in include/ from the sources in
# dist/. Run this script in external/bsd/openrc after an import of a new
# OpenRC release into dist/.

set -e

version=$(sed -n "s/^  version : '\([^']*\)',$/\1/p" dist/meson.build)

sed -e 's,@SYSCONFDIR@,/etc,g' \
    -e 's,@RC_LIBEXECDIR@,/libexec/rc,g' \
    -e 's,@RC_PLUGINDIR@,/usr/lib/rc/plugins,g' \
    -e 's,@LOCAL_PREFIX@,/usr/pkg,g' \
    dist/src/librc/rc.h.in > include/rc.h
sed -e "s,@VCS_TAG@,$version,g" dist/src/shared/version.h.in \
    > include/version.h
echo "$version" > include/version
