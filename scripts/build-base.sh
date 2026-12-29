#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# The base layer (base/README.md): the official U-Boot release of base/u-boot.version with
# base/patches and base/files. Runs in the image of docker/Dockerfile.base.
#
#   scripts/build-base.sh BUILD...    out/base/BUILD/u-boot.bin (and .config, u-boot.map)
#
#   trial      ntx_imx6sl_defconfig: starts from memory only, storage writes compiled out
#   installed  the same and ntx_release.config
#   emulator   qemu_arm_defconfig and glassine_qemu.config, for base/test/run.py
#   plain      qemu_arm_defconfig of the untouched release, for `make test ARCH=armv7`
#   source     no build: out/base/base-ntx-imx6sl-source.tar.xz, the source as patched
#
# The source and the objects are always at the same path, the date is the release's:
# two builds are the same byte for byte.
set -eu
P=$(cd "$(dirname "$0")/.." && pwd)
read -r TAG COMMIT < "$P/base/u-boot.version"
SRC=$P/.cache/u-boot-$TAG
if [ "$(git -C "$SRC" rev-parse HEAD 2>/dev/null)" != "$COMMIT" ]; then
	rm -rf "${SRC:?}"
	mkdir -p "$P/.cache"
	git -c advice.detachedHead=false clone -q --depth 1 -b "$TAG" https://github.com/u-boot/u-boot.git "$SRC"
	[ "$(git -C "$SRC" rev-parse HEAD)" = "$COMMIT" ] || { echo "build-base: $TAG is not $COMMIT" >&2; exit 1; }
fi
SOURCE_DATE_EPOCH=$(git -C "$SRC" log -1 --format=%ct)
export SOURCE_DATE_EPOCH KBUILD_BUILD_USER=glassine KBUILD_BUILD_HOST=glassine
W=$(mktemp -d /tmp/base.XXXXXX)
trap 'rm -rf "$W" /tmp/u-boot' EXIT
tree() { # the source at its fixed path: tree patched|plain
	rm -rf /tmp/u-boot
	mkdir /tmp/u-boot
	git -C "$SRC" archive HEAD | tar -x -C /tmp/u-boot
	[ "$1" = plain ] && return
	for p in "$P"/base/patches/*.patch; do patch -s -p1 -d /tmp/u-boot < "$p"; done
	cp -r "$P/base/files/." /tmp/u-boot/
}
for b in "$@"; do
	case $b in
	trial) t=patched def=ntx_imx6sl_defconfig add='' ;;
	installed) t=patched def=ntx_imx6sl_defconfig add=ntx_release.config ;;
	emulator) t=patched def=qemu_arm_defconfig add=glassine_qemu.config ;;
	plain) t=plain def=qemu_arm_defconfig add='' ;;
	source) ;;
	*) echo "build-base: no build '$b'" >&2; exit 2 ;;
	esac
	if [ "$b" = source ]; then
		tree patched
		cp "$P/scripts/build-base.sh" "$P/base/u-boot.version" /tmp/u-boot/
		mkdir -p "$P/out/base"
		tar -C /tmp --sort=name --owner=0 --group=0 --numeric-owner --mtime="@$SOURCE_DATE_EPOCH" -c u-boot |
			xz -T0 > "$P/out/base/base-ntx-imx6sl-source.tar.xz"
		continue
	fi
	tree $t
	m() { make -s -C /tmp/u-boot O=/tmp/u-boot/o CROSS_COMPILE=arm-none-eabi- "$@"; }
	m $def
	if [ -n "$add" ]; then
		cat "/tmp/u-boot/configs/$add" >> /tmp/u-boot/o/.config
		m olddefconfig 2> "$W/reassign" || { cat "$W/reassign" >&2; exit 1; }
		# every line of the addition must have been taken
		grep -E '^(CONFIG_|# CONFIG_)' "/tmp/u-boot/configs/$add" | while read -r l; do
			grep -qxF "$l" /tmp/u-boot/o/.config && continue
			case $l in '# '*) n=${l#\# }; grep -q "^${n%% *}=" /tmp/u-boot/o/.config || continue ;; esac
			echo "build-base: $b: not taken: $l" >&2; exit 1
		done
	fi
	m -j"$(nproc)" u-boot.bin 2> "$W/log" || { cat "$W/log" >&2; exit 1; }
	mkdir -p "$P/out/base/$b"
	cp /tmp/u-boot/o/u-boot.bin /tmp/u-boot/o/u-boot.map /tmp/u-boot/o/.config "$P/out/base/$b/"
	(cd "$P" && sha256sum "out/base/$b/u-boot.bin")
done
