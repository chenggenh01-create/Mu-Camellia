set -eu
here=$PWD
t=$(mktemp -d)
iso=$(realpath "$1")
cd "$t"
7z x -y "$iso" efi boot sources/boot.wim > extract.log
wiminfo sources/boot.wim | grep -Ei 'Architecture|Boot Index|Build:|Name:|Installation Type'
wimverify sources/boot.wim >verify.log
truncate -s 736M setup.img
mkfs.fat -F32 -s 8 -n SETUPPE setup.img
mcopy -i setup.img -s efi boot sources ::/
fsck.fat -n setup.img
for f in efi/microsoft/boot/bcd boot/boot.sdi sources/boot.wim; do mshowfat -i setup.img ::/$f; done
mv setup.img "$here/outputs/setup.img"
echo "Extracted files remain in $t"
