#!/bin/sh
# Set up or update the CI server of MINIX-CS on a Debian 13 computer.
# Run it as the user that runs the builds, from a checkout of the repository:
#
#   harness/ci/setup.sh
#
# The user must have sudo. The script is idempotent: run it again after a
# change of jenkins.yaml or plugins.txt. See "CI" in harness/README.md.
#
# CI_HOME is the directory for Jenkins, its builds and the artifacts
# (default /mnt/ci). CI_WORK is the directory for the workspaces, with the
# checkouts and the build objects (default /var/lib/minix-ci). Put CI_WORK
# on a local disk: the build writes many small files.

set -eu

CI_HOME=${CI_HOME:-/mnt/ci}
CI_WORK=${CI_WORK:-/var/lib/minix-ci}
CI_USER=$(id -un)
CI_UID=$(id -u)
PLUGIN_MANAGER_VERSION=2.17.0
HERE=$(cd "$(dirname "$0")" && pwd)
JENKINS_HOME=$CI_HOME/jenkins

echo "setup: packages"
sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq \
    git curl ca-certificates python3 podman uidmap passt slirp4netns \
    fuse-overlayfs qemu-system-x86 qemu-utils fuse3 virtiofsd xorriso \
    mtools grub-common grub-efi-amd64-bin ovmf zstd \
    openjdk-21-jre-headless >/dev/null

if [ ! -f /etc/apt/sources.list.d/jenkins.list ]; then
    echo "setup: the Jenkins package repository"
    sudo curl -fsSL -o /etc/apt/keyrings/jenkins-keyring.asc \
        https://pkg.jenkins.io/debian-stable/jenkins.io-2026.key
    echo "deb [signed-by=/etc/apt/keyrings/jenkins-keyring.asc]" \
        "https://pkg.jenkins.io/debian-stable binary/" |
        sudo tee /etc/apt/sources.list.d/jenkins.list >/dev/null
    sudo apt-get update -qq
fi
if ! dpkg -s jenkins >/dev/null 2>&1; then
    echo "setup: Jenkins"
    sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq jenkins >/dev/null
    sudo systemctl stop jenkins
fi

# The harness runs QEMU with KVM, and Podman without root. The user
# services must run when nobody is logged in.
sudo usermod -aG kvm "$CI_USER"
sudo loginctl enable-linger "$CI_USER"

# The GRUB modules for BIOS, for the images. The package grub-pc-bin cannot
# be installed beside the GRUB for UEFI of the computer: unpack it.
if [ ! -f "$CI_HOME/grub/root/usr/lib/grub/i386-pc/boot.img" ]; then
    echo "setup: GRUB for BIOS"
    tmp=$(mktemp -d)
    (cd "$tmp" && apt-get download grub-pc-bin >/dev/null)
    mkdir -p "$CI_HOME/grub/root"
    dpkg-deb -x "$tmp"/grub-pc-bin_*.deb "$CI_HOME/grub/root"
    rm -rf "$tmp"
fi

sudo mkdir -p "$CI_WORK"
sudo chown "$CI_USER:" "$CI_WORK"
mkdir -p "$JENKINS_HOME/plugins" "$CI_WORK/workspace"
# The workspaces are on CI_WORK.
if [ ! -L "$JENKINS_HOME/workspace" ]; then
    rm -rf "$JENKINS_HOME/workspace"
    ln -s "$CI_WORK/workspace" "$JENKINS_HOME/workspace"
fi

jar=$CI_HOME/jenkins-plugin-manager-$PLUGIN_MANAGER_VERSION.jar
if [ ! -f "$jar" ]; then
    echo "setup: the Jenkins plugin manager"
    url=https://github.com/jenkinsci/plugin-installation-manager-tool/releases/download
    curl -fsSL -o "$jar.tmp" "$url/$PLUGIN_MANAGER_VERSION/$(basename "$jar")"
    curl -fsSL -o "$jar.sha256" "$url/$PLUGIN_MANAGER_VERSION/$(basename "$jar").sha256"
    echo "$(cat "$jar.sha256")  $jar.tmp" | sha256sum -c --quiet
    mv "$jar.tmp" "$jar"
fi
echo "setup: Jenkins plugins"
java -jar "$jar" --war /usr/share/java/jenkins.war \
    --plugin-download-directory "$JENKINS_HOME/plugins" \
    --plugin-file "$HERE/plugins.txt" >/dev/null

cp "$HERE/jenkins.yaml" "$JENKINS_HOME/casc.yaml"

echo "setup: the Jenkins service"
sudo mkdir -p /etc/systemd/system/jenkins.service.d
sudo tee /etc/systemd/system/jenkins.service.d/minix-ci.conf >/dev/null <<UNIT
[Service]
User=$CI_USER
Group=$(id -gn)
SupplementaryGroups=kvm
Environment="JENKINS_HOME=$JENKINS_HOME"
Environment="CASC_JENKINS_CONFIG=$JENKINS_HOME/casc.yaml"
Environment="JENKINS_WEBROOT=$CI_WORK/war"
Environment="JAVA_OPTS=-Djava.awt.headless=true -Djenkins.install.runSetupWizard=false"
Environment="XDG_RUNTIME_DIR=/run/user/$CI_UID"
Environment="DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/$CI_UID/bus"
Environment="MXH_CACHE=$CI_WORK/cache"
UNIT
sudo systemctl daemon-reload
sudo systemctl enable jenkins >/dev/null 2>&1
sudo systemctl reset-failed jenkins
sudo systemctl restart jenkins

echo "setup: done. Jenkins is at http://$(hostname -I | cut -d' ' -f1):8080/"
