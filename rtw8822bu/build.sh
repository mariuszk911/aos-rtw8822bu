#!/bin/sh
# Build the class and tools in the Amiga toolchain container.
#   ./build.sh [poseidon|neptune|both] [make arguments]
#   ./build.sh                     both stacks
#   ./build.sh neptune             build/neptune/rtw8822bu.usbclass and tools
#   ./build.sh poseidon clean      remove build/poseidon/
#   ./build.sh both EXTRA_CFLAGS="-D..."
# POSEIDON_SDK must point at a Poseidon SDK tree whose build/sdk headers are generated;
# NEPTUNE_SDK at a Neptune source tree (its library headers are generated from the .sfd).
set -eu
cd "$(dirname "$0")"
IMAGE="${IMAGE:-rtw8822bu/amiga-toolchain:latest}"
POSEIDON_SDK="${POSEIDON_SDK:-$(cd ../sdk/poseidon-usb-main && pwd)}"
NEPTUNE_SDK="${NEPTUNE_SDK:-$(cd ../sdk/neptune-usb-stack-main && pwd)}"

case "${1:-both}" in
    poseidon|neptune) STACK=$1; shift ;;
    both)             STACK=; [ $# -gt 0 ] && shift ;;
    *)                STACK= ;;
esac

docker image inspect "$IMAGE" >/dev/null 2>&1 ||
    docker build -t "$IMAGE" -f tools/amiga/Dockerfile tools/amiga

# Runs as root because the image keeps the MUI SDK under /root; output is chowned back.
docker run --rm \
  -v "$PWD:/work" -v "$POSEIDON_SDK:/sdk/poseidon:ro" -v "$NEPTUNE_SDK:/sdk/neptune:ro" \
  -w /work "$IMAGE" \
  sh -c "export PATH=/opt/amiga/bin:\$PATH; make ${STACK:+STACK=$STACK} \"\$@\"; s=\$?; [ -d build ] && chown -R $(id -u):$(id -g) build; exit \$s" sh "$@"
