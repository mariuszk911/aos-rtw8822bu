#!/bin/sh
# Build the class and tools in the Amiga toolchain container.
#   ./build.sh                 both stacks
#   ./build.sh poseidon        Poseidon only (build/poseidon/rtw8822bu.class)
#   ./build.sh neptune         Neptune only (build/neptune/rtw8822bu.usbclass)
# POSEIDON_SDK must point at a Poseidon SDK tree whose build/sdk headers are generated;
# NEPTUNE_SDK at a Neptune source tree (its library headers are generated from the .sfd).
set -eu
cd "$(dirname "$0")"
IMAGE="${IMAGE:-amigadev/m68k-amigaos-gcc:with-make}"
POSEIDON_SDK="${POSEIDON_SDK:-$(cd ../sdk/poseidon-usb-main && pwd)}"
NEPTUNE_SDK="${NEPTUNE_SDK:-$(cd ../sdk/neptune-usb-stack-main && pwd)}"

# Runs as root because the image keeps the MUI SDK under /root; output is chowned back.
docker run --rm \
  -v "$PWD:/work" -v "$POSEIDON_SDK:/sdk/poseidon:ro" -v "$NEPTUNE_SDK:/sdk/neptune:ro" \
  -w /work "$IMAGE" \
  sh -c "export PATH=/opt/amiga/bin:\$PATH; make \"\$@\"; s=\$?; [ -d build ] && chown -R $(id -u):$(id -g) build; exit \$s" sh "$@"
