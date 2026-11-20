# Third-party code and data

## Linux rtw88 driver (Realtek)

Copyright (c) 2018-2019 Realtek Corporation. License: GPL-2.0 OR BSD-3-Clause; this
project uses it under **BSD-3-Clause** (see `LICENSE`).

Ported or generated from rtw88 (each file names its sources in its header):
`rtw8822bu/src/channel.c`, `dig.c`, `efuse.c`, `fw.c`, `h2c.c`, `mac.c`, `macinit.c`, `phy.c`,
`power.c`, `sec.c`, and parts of `hal_usb.c`, `probe.c`, `rx.c`, `tx.c`, `led.c`,
`station.c`, `scan.c`;
generated tables and definitions `rtw8822bu/src/tables_8822b.c`, `tables_8822b.h`, `linux_defs.h`,
`pwrseq_8822b.h`, `reg.h`; the USB ID list in `rtw8822bu/src/class.c`.

## Poseidon SDK class startup code

`rtw8822bu/src/class_startup.c` is a modified copy of the Poseidon SDK's
`support/os3/class_startup.c`. License: **AROS Public License 1.1** (APL-1.1,
https://www.aros.org/license.html). The modification removes the weak default hooks.

## SANA-II and device headers (`rtw8822bu/include/devices/`)

- `sana2.h`, `sana2specialstats.h`: SANA-II standard headers, (C) Copyright 1991-2003
  Amiga, Inc., as distributed in the SANA-II / Roadshow developer material.
- `newstyle.h`: Copyright 1995-2011 The AROS Development Team, APL-1.1.
- `sana2wireless.h`: Copyright 2011-2013 Neil Cafferkey, as distributed with AROS (APL-1.1).

These headers are only needed to build from source; the binaries contain no code from them.

## Realtek firmware (`Firmware/rtw8822b_fw.bin`, release archive only)

From the linux-firmware repository (`rtw88/rtw8822b_fw.bin`). Copyright Realtek
Semiconductor Corp. Redistributed unmodified under Realtek's firmware licence,
included as `Firmware/LICENCE.rtlwifi_firmware.txt` (in this repository: `rtw8822bu/firmware/`). Not part of the source tree.
