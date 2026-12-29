# Build environment for rtw8822bu: the Bebbo GCC 6.5 toolchain from the
# published :latest tag (with sfdc, the MUI SDK and LHa) plus GNU make, which
# that image lacks. Its apt keyring cannot verify the current Debian
# repositories, so make is copied from a Debian image instead. The Poseidon
# and Neptune SDKs are not baked in: build.sh mounts them read-only.
FROM debian:bookworm-slim AS make
RUN apt-get update && apt-get install -y --no-install-recommends make

FROM amigadev/m68k-amigaos-gcc:latest
USER root
COPY --from=make /usr/bin/make /usr/bin/make
RUN make --version
WORKDIR /work
