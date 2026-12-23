#!/bin/sh
#
# pkg(8) makes a package and a repository, installs the package, finds a
# changed file, upgrades the package and removes it.
#
# The package has a directory, a hard link and a symbolic link with an owner
# of its own. Root causes of the issues that the check found: lchown(2) did
# not change a symbolic link, thus pkg could not install a package that has
# one (see open_types.c), and open(2) ignored O_DIRECTORY, thus
# "pkg create -M FILE" took the manifest for a directory.

top=/tmp/pkg_test
root=$top/system
fail=0

check() {
	what=$1
	shift
	if ! "$@" > $top/log 2>&1; then
		echo "FAIL: $what"
		sed 's/^/  /' $top/log | tail -5
		fail=1
	fi
}

# The configuration and the database of the test, not those of the system.
p() {
	pkg -o PKG_DBDIR=$root/var/db/pkg -o PKG_CACHEDIR=$top/cache \
	    -o REPOS_DIR=$top/repos -o ASSUME_ALWAYS_YES=yes -r $root "$@"
}

# Make version $1 of the package in the repository.
make_version() {
	stage=$top/stage
	rm -rf $stage $top/repo
	mkdir -p $stage/usr/share/hello $top/repo
	echo "hello $1" > $stage/usr/share/hello/file
	ln $stage/usr/share/hello/file $stage/usr/share/hello/hard
	ln -s file $stage/usr/share/hello/link
	[ $1 = 1 ] && echo old > $stage/usr/share/hello/old
	cat > $top/manifest <<EOF
name: hello
version: "$1"
origin: test/hello
comment: test
desc: test
maintainer: test@example.org
www: http://example.org
prefix: /
EOF
	{
		echo '@owner daemon'
		(cd $stage && find usr ! -type d | sed 's,^,/,')
	} > $top/plist
	pkg create -M $top/manifest -p $top/plist -r $stage -o $top/repo &&
	    pkg repo $top/repo
}

owner() {
	[ "$(ls -ld "$1" | awk '{ print $3 }')" = "$2" ]
}

not() {
	! "$@"
}

rm -rf $top
mkdir -p $top/repos $root/etc
# pkg reads the owners from the system in $root.
cp /etc/master.passwd /etc/passwd /etc/pwd.db /etc/spwd.db /etc/group $root/etc
cat > $top/repos/test.conf <<EOF
test: { url: "file://$top/repo", signature_type: "none", enabled: yes }
EOF
dir=$root/usr/share/hello

check "make version 1 and the repository" make_version 1
check "install" p install hello
check "the file of version 1" grep -q "hello 1" $dir/file
check "the hard link" [ $dir/file -ef $dir/hard ]
check "the symbolic link" [ "$(readlink $dir/link)" = file ]
check "the owner of the file" owner $dir/file daemon
check "the owner of the symbolic link" owner $dir/link daemon
check "no changed file after the installation" p check -s hello
echo change >> $dir/file
check "pkg finds the changed file" not p check -s hello
check "make version 2 and the repository" make_version 2
check "read the new catalogue" p update -f
check "upgrade" p upgrade
check "the file of version 2" grep -q "hello 2" $dir/file
check "the upgrade removes the file that version 2 does not have" \
    not [ -e $dir/old ]
check "version 2 in the database" [ "$(p query %v hello)" = 2 ]
check "remove" p delete hello
check "no file after the removal" not [ -e $dir/file ]
check "no link after the removal" not [ -L $dir/link ]

rm -rf $top
[ $fail = 0 ] && echo "pkg: OK"
exit $fail
