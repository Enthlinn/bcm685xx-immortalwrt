#!/bin/bash
# M8 p189 build script (WAN port0 / LPORT port0 netdev generalization, C1-C6).
# Rebuilds xrdp_m3_probe.ko from port/xrdp (out-of-tree M8 tree), strips debug,
# repacks k618p188.elf -> k618p189.elf, copies DTB.  Does NOT touch M9 tree,
# does NOT touch p188/p187 artifacts, does NOT access board/serial/TFTP router.
# Usage: ./p189_build.sh [TAG]   (default TAG=p189)
set -euo pipefail

WS=/home/enthlinn/BGW320
XRDP=$WS/port/xrdp
OT=$WS/port/owrt-test
TAG=${1:-p189}

KDIR=$WS/immortalwrt/build_dir/target-aarch64_cortex-a53_musl/linux-bcm6858_generic/linux-6.18.69
CROSS=$WS/immortalwrt/staging_dir/toolchain-aarch64_cortex-a53_gcc-15.3.0_musl/bin/aarch64-openwrt-linux-musl-
STAGING=$WS/immortalwrt/staging_dir/target-aarch64_cortex-a53_musl
STRIP=${CROSS}strip
BASE_ELF=k618p188.elf
BASE_DTB=k618p188.dtb

cd "$XRDP"
# keep modules.order (17 B, "xrdp_poc_probe.o") intact if present: move aside during build
MO_SAVE="/tmp/modules.order.${TAG}-save"
if [ -e modules.order ]; then mv modules.order "$MO_SAVE"; fi
trap 'if [ -e "$MO_SAVE" ]; then mv "$MO_SAVE" modules.order; fi' EXIT

rm -rf m3-build && mkdir -p m3-build
make -C "$KDIR" M="$PWD" MO="$PWD/m3-build" XRDP_BUILD_M3=1 ARCH=arm64 \
     CROSS_COMPILE="$CROSS" STAGING_DIR="$STAGING" modules \
     > "$OT/logs/${TAG}-m3-build.log" 2>&1
echo "BUILD_RC=$?"

# keep unstripped artifact info for the build record
ls -l m3-build/xrdp_m3_probe.ko
sha256sum m3-build/xrdp_m3_probe.ko

# strip debug info only (keeps .symtab/.strtab so module loads unchanged)
"$STRIP" --strip-debug m3-build/xrdp_m3_probe.ko -o xrdp_m3_probe.ko
ls -l xrdp_m3_probe.ko
sha256sum xrdp_m3_probe.ko

# unresolved symbol list (for build record)
"${CROSS}nm" -u xrdp_m3_probe.ko > "$XRDP/logs/${TAG}-nm-u.txt"
wc -l "$XRDP/logs/${TAG}-nm-u.txt"

cd "$OT"
# DTB unchanged from p188 (7665 B)
cp "$BASE_DTB" "k618$TAG.dtb"
# repack: replace lib/modules/6.18.69/xrdp_m3_probe.ko inside the p188 initramfs
python3 repack_m3.py ../xrdp/xrdp_m3_probe.ko -b "$BASE_ELF" -o "k618$TAG.elf"

md5sum "k618$TAG.elf" "k618$TAG.dtb" ../xrdp/xrdp_m3_probe.ko
sha256sum "k618$TAG.elf" "k618$TAG.dtb" ../xrdp/xrdp_m3_probe.ko
