#!/bin/sh
# Build rtw8822bu.class in the Amiga toolchain container.
# POSEIDON_SDK must point at a Poseidon SDK tree whose build/sdk headers are generated.
set -eu
cd "$(dirname "$0")"
IMAGE="${IMAGE:-amigadev/m68k-amigaos-gcc:with-make}"
POSEIDON_SDK="${POSEIDON_SDK:-$(cd ../sdk/poseidon-usb-main && pwd)}"

# Runs as root because the image keeps the MUI SDK under /root; output is chowned back.
docker run --rm \
  -v "$PWD:/work" -v "$POSEIDON_SDK:/sdk:ro" -w /work "$IMAGE" \
  sh -c "export PATH=/opt/amiga/bin:\$PATH; make \"\$@\"; s=\$?; [ -d build ] && chown -R $(id -u):$(id -g) build; exit \$s" sh "$@"
