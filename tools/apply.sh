#!/usr/bin/env bash
set -euo pipefail
r=$(realpath "$1")
test "$(git -C "$r" rev-parse HEAD)" = 5588e3fe68159d37e795c42c7840e323d06b8dc2
test ! -e "$r/Platforms/Xiaomi/camelliaPkg"
git -C "$r" apply --check "$PWD/core.patch"
git -C "$r" apply "$PWD/core.patch"
cp -R overlay/. "$r/"
mkdir -p work outputs
echo "$r" > work/fresh-build-path
cp tools/{read-camellia-usb-report,send-setup-pe}.py outputs/
git -C "$r" add -N Platforms/Xiaomi/camelliaPkg Resources/Configs/camellia.toml Resources/MuPatches/Camellia-*.patch
aarch64-linux-gnu-gcc -static -Os -s "$r/Platforms/Xiaomi/camelliaPkg/Preboot/preboot-usb-report-init.c" -o work/cpu-init
