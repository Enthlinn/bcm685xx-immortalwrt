#!/bin/bash
# M8 p184 build script (m8l1w1 C phase: LAN1-5G read-only probe).
# Rebuilds xrdp_m3_probe.ko from port/xrdp (out-of-tree M8 tree), strips it,
# repacks k618p182.elf -> k618p184.elf, copies DTB.  Does NOT touch M9 tree.
# Usage: ./p184_build.sh [TAG]   (default TAG=p184)
set -euo pipefail

WS=/home/enthlinn/BGW320
XRDP=$WS/port/xrdp
OT=$WS/port/owrt-test
TAG=${1:-p184}

KDIR=$WS/immortalwrt/build_dir/target-aarch64_cortex-a53_musl/linux-bcm6858_generic/linux-6.18.69
CROSS=$WS/immortalwrt/staging_dir/toolchain-aarch64_cortex-a53_gcc-15.3.0_musl/bin/aarch64-openwrt-linux-musl-
STAGING=$WS/immortalwrt/staging_dir/target-aarch64_cortex-a53_musl
STRIP=${CROSS}strip
BASE_ELF=k618p182.elf
BASE_DTB=k618p182.dtb

cd "$XRDP"
# keep modules.order (17 B, "xrdp_poc_probe.o") intact: move aside during build
if [ -e modules.order ]; then mv modules.order /tmp/modules.order.p184-save; fi
trap '[ -e /tmp/modules.order.p184-save ] && mv /tmp/modules.order.p184-save modules.order' EXIT

rm -rf m3-build && mkdir -p m3-build
make -C "$KDIR" M="$PWD" MO="$PWD/m3-build" XRDP_BUILD_M3=1 ARCH=arm64 \
     CROSS_COMPILE="$CROSS" STAGING_DIR="$STAGING" modules \
     > "$OT/logs/${TAG}-m3-build.log" 2>&1
echo "BUILD_RC=$?"

# strip debug info only (keeps .symtab/.strtab so module loads unchanged);
# this is the exact artifact embedded in the p184 image
"$STRIP" --strip-debug m3-build/xrdp_m3_probe.ko -o xrdp_m3_probe.ko

cd "$OT"
# DTB is unchanged from p182 (sha256 910816d4...): copy
cp "$BASE_DTB" "k618$TAG.dtb"
# repack: replace lib/modules/6.18.69/xrdp_m3_probe.ko inside the p182 initramfs
python3 repack_m3.py ../xrdp/xrdp_m3_probe.ko -b "$BASE_ELF" -o "k618$TAG.elf"

md5sum "k618$TAG.elf" "k618$TAG.dtb" ../xrdp/xrdp_m3_probe.ko
sha256sum "k618$TAG.elf" "k618$TAG.dtb" ../xrdp/xrdp_m3_probe.ko
