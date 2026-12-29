#!/bin/sh
# Archives both builds as dist/rtw8822bu-<version>.lha and .zip, with
# everything inside a top-level rtw8822bu/ drawer. The version is read from
# the class's $VER string. Run build.sh first.
#
#   FIRMWARE  path of rtw8822b_fw.bin from linux-firmware (required)
#   IMAGE     toolchain image, as in build.sh; its LHa can create archives
set -eu

SRC=$(cd "$(dirname "$0")/../.." && pwd)
REPO=$(cd "$SRC/.." && pwd)
IMAGE=${IMAGE:-rtw8822bu/amiga-toolchain:latest}

fail() { printf 'package.sh: %s\n' "$1" >&2; exit 1; }

[ -f "${FIRMWARE:-}" ] || fail "set FIRMWARE to rtw8822b_fw.bin"
for f in poseidon/rtw8822bu.class neptune/rtw8822bu.usbclass; do
    [ -f "$SRC/build/$f" ] || fail "missing build/$f; run build.sh"
done

version=$(strings "$SRC/build/poseidon/rtw8822bu.class" |
    sed -n 's/^\$VER: rtw8822bu\.class \([0-9][0-9.]*\) .*/\1/p' | head -n 1)
[ -n "$version" ] || fail "no \$VER string in the class"

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
top="$work/rtw8822bu"
mkdir -p "$top/Poseidon/C" "$top/Neptune/C" "$top/Firmware"
cp "$SRC/build/poseidon/rtw8822bu.class" "$top/Poseidon/"
cp "$SRC/build/neptune/rtw8822bu.usbclass" "$top/Neptune/"
for tool in RtwSettings RtwScan RtwJoin RtwLog; do
    cp "$SRC/build/poseidon/$tool" "$top/Poseidon/C/"
    cp "$SRC/build/neptune/$tool" "$top/Neptune/C/"
done
cp "$FIRMWARE" "$top/Firmware/rtw8822b_fw.bin"
cp "$SRC/firmware/LICENCE.rtlwifi_firmware.txt" "$top/Firmware/"
cp "$REPO/README.md" "$REPO/LICENSE" "$REPO/THIRD-PARTY.md" "$top/"

lha="rtw8822bu-$version.lha"
zip="rtw8822bu-$version.zip"
docker run --rm --user "$(id -u):$(id -g)" -v "$work":/w -w /w "$IMAGE" \
    sh -c "lha ao5q '$lha' rtw8822bu && lha t '$lha' >/dev/null" || fail "lha failed"
(cd "$work" && python3 -I -m zipfile -c "$zip" rtw8822bu) || fail "zip failed"
mkdir -p "$REPO/dist"
cp "$work/$lha" "$work/$zip" "$REPO/dist/"
printf 'package.sh: dist/%s, dist/%s\n' "$lha" "$zip"
