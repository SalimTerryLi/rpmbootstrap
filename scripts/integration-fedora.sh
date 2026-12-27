#!/bin/sh
# Real-distribution smoke test for rpmbootstrap.
#
# Requires root and outbound network access.  It builds rpmbootstrap
# (including the static libsolv/librpm libraries) and bootstraps a Fedora root
# using only repository URLs and early-included distribution packages.
#
# Usage:
#   sudo scripts/integration-fedora.sh [RELEASE] [ROOTFS]
#
# Set RPMBOOTSTRAP_GPG_KEY to an ASCII-armored signing key file to enable host
# and target Stage 2 GPG verification with that same key; otherwise signature
# verification is skipped for the bootstrap install while repository package
# keys are still imported after Stage 2.

set -eu

RELEASE="${1:-44}"
ROOTFS="${2:-/var/tmp/fedora${RELEASE}}"
CACHE="${RPMBOOTSTRAP_CACHE:-/var/tmp/rpmbootstrap-cache}"
BUILD="${RPMBOOTSTRAP_BUILD:-build}"
ARCH="${RPMBOOTSTRAP_ARCH:-x86_64}"
BASE="https://dl.fedoraproject.org/pub/fedora/linux"

if [ "$(id -u)" -ne 0 ]; then
	echo "error: this test must run as root" >&2
	exit 1
fi

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname "$SCRIPT_DIR")
cd "$PROJECT_DIR"

echo "==> building rpmbootstrap (CMake-managed, static RPM libraries)"
cmake -S . -B "$BUILD"
cmake --build "$BUILD" -j

if [ -e "$ROOTFS" ]; then
	echo "==> removing existing root $ROOTFS"
	rm -rf "$ROOTFS"
fi

if [ -n "${RPMBOOTSTRAP_GPG_KEY:-}" ]; then
	set -- "$BUILD/rpmbootstrap" \
		--early-repo "$BASE/releases/$RELEASE/Everything/$ARCH/os" \
		--early-repo "$BASE/updates/$RELEASE/Everything/$ARCH" \
		--arch "$ARCH" \
		--gpg-key "$RPMBOOTSTRAP_GPG_KEY" \
		--early-include fedora-gpg-keys,fedora-repos,fedora-release,ca-certificates \
		"$ROOTFS"
else
	set -- "$BUILD/rpmbootstrap" \
		--early-repo "$BASE/releases/$RELEASE/Everything/$ARCH/os" \
		--early-repo "$BASE/updates/$RELEASE/Everything/$ARCH" \
		--arch "$ARCH" \
		--early-include fedora-gpg-keys,fedora-repos,fedora-release,ca-certificates \
		"$ROOTFS"
fi

export RPMBOOTSTRAP_CACHE="$CACHE"

echo "==> bootstrapping Fedora $RELEASE into $ROOTFS"
"$@"

echo "==> validating the result"
chroot "$ROOTFS" /usr/bin/rpm -q rpm dnf5 bash glibc
chroot "$ROOTFS" /usr/bin/dnf5 --version
chroot "$ROOTFS" /bin/sh -c 'echo shell-ok'

echo "==> integration test passed"
