#!/bin/sh
# Makes the publishing of packages on the CI computer (docs/packaging.md,
# "Hosting" and "Signatures"). Run it as root, one time; it is idempotent.
#
# - The account mxhsign, with the daily key in /home/mxhsign/keys. The key is
#   made here and never leaves the computer.
# - The checkout of master of mxhsign, and its state directory, in
#   /mnt/ci/mxhsign: all work of the CI is on /mnt/ci.
# - /mnt/ci/pkg: mxhsign can write to it, the other accounts can only read.
# - mxh-publish.timer: each hour, mxhsign publishes the last stable build.
# - mxh-pkg-www.service: the web server of /mnt/ci/pkg on port 8081.
#
# The account mxhsign is not in the groups sudo, lxd and docker. The script
# shows the fingerprint of the daily key at the end: the systems trust it in
# /usr/share/keys/pkg/trusted.
set -eu

[ "$(id -u)" -eq 0 ] || { echo "setup: run as root" >&2; exit 1; }
here=$(cd "$(dirname "$0")" && pwd)
repo=$(git -C "$here" remote get-url origin)

id mxhsign >/dev/null 2>&1 || useradd -m -s /bin/sh -c "MINIX-CS package signer" mxhsign
for group in sudo lxd docker; do
	if id -nG mxhsign | tr ' ' '\n' | grep -qx $group; then
		gpasswd -d mxhsign $group
	fi
done
# Podman without root needs subordinate IDs.
grep -q '^mxhsign:' /etc/subuid || usermod --add-subuids 300000-365535 mxhsign
grep -q '^mxhsign:' /etc/subgid || usermod --add-subgids 300000-365535 mxhsign
loginctl enable-linger mxhsign

install -d -o mxhsign -g mxhsign -m 0755 /mnt/ci/pkg /mnt/ci/mxhsign
install -d -o mxhsign -g mxhsign -m 0700 /home/mxhsign/keys
[ -d /mnt/ci/mxhsign/minix ] ||
    runuser -u mxhsign -- git clone -q "$repo" /mnt/ci/mxhsign/minix
runuser -u mxhsign -- git -C /mnt/ci/mxhsign/minix pull --ff-only -q
[ -f /home/mxhsign/keys/daily.key ] ||
    runuser -u mxhsign -- sh -c 'cd /mnt/ci/mxhsign/minix &&
        harness/bin/mxh publish --make-key /home/mxhsign/keys/daily.key'

install -m 0644 "$here"/mxh-publish.service "$here"/mxh-publish.timer \
    "$here"/mxh-pkg-www.service /etc/systemd/system/
systemctl daemon-reload
systemctl enable --now mxh-pkg-www.service mxh-publish.timer

echo "setup: the fingerprint file of the daily key:"
runuser -u mxhsign -- sh -c 'printf "function: \"sha256\"\nfingerprint: \"%s\"\n" \
    "$(sha256sum /home/mxhsign/keys/daily.key.pub | cut -d" " -f1)"'
