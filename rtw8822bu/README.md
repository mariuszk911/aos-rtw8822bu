# rtw8822bu.class

Poseidon class + SANA-II driver for Realtek RTL8822BU USB WLAN (e.g. Edimax EW-7822ULC, 7392:b822),
for AmigaOS 3.2 / Roadshow. Chip logic is ported from Linux rtw88 (GPL-2.0 OR BSD-3-Clause).

One binary: like asixeth.class, the class binds the USB device and registers
`rtw8822bu.device` (SANA-II + wireless extensions from `include/devices/sana2wireless.h`).

## Status

Works with Roadshow every day: boot, auto-connect, DHCP, WPA2-PSK (in-driver supplicant or
WirelessManager), 802.11n 20 MHz with A-MPDU both ways, hot unplug/replug with the stack online
(the unit goes offline and comes back). 802.11ac (VHT 80 MHz) and 40 MHz on 5 GHz join, but the
80 MHz link is not stable yet. Measured on Emu68 (Pi 4), Poseidon 6.2, xhci.device 6.3, AP on
channel 1: **~21 Mbit/s down / ~11-12 up** with AmiSpeedTest; ~38 / ~19-25 Mbit/s with the UDP
harness (`RtwBench`). The limit is the CPU cost of the USB stack. Open work and known limits:
`../TODO.md`; current state, test procedure and history: `../HANDOFF.md`.

## Install

1. Copy `rtw88/rtw8822b_fw.bin` from linux-firmware to `DEVS:Firmware/rtw8822b_fw.bin`.
2. Copy `build/rtw8822bu.class` to `SYS:Classes/USB/`, add it in Trident and save the prefs.
3. Plug the adapter in. Configure WiFi in Trident's Settings window (below) or use
   WirelessManager, then add a Roadshow interface for `rtw8822bu.device` unit 0 with DHCP.

## WiFi settings

Trident's Settings button (on the device binding, or on the class for the first
adapter present) opens a small WiFi manager: status and signal, a network list
(Scan), and Connect / Disconnect / Save.

- **Use External WirelessManager** (default on): the driver never connects by
  itself; WirelessManager or another SANA-II tool is in charge. This also
  disables the rest of the window.
- Off: the built-in manager connects to the saved network at start-up
  (**Auto-connect on startup**) and reconnects after a lost link or a replug. It scans the
  channel the network was on when saved first (~1 s) and the full band only if it moved (~22 s).
- **Connect** joins for this session. **Save** stores both checkboxes and the
  network you are connected to through the built-in manager.
- Settings are kept per adapter in Poseidon's prefs (chunk `RTWC`). For WPA2,
  the PMK is stored instead of the passphrase. The PMK is still enough to join
  that network, and Poseidon's prefs file is not encrypted.
- Save writes all of Poseidon's prefs to disk, so unsaved Trident changes are
  saved with them.
- From the shell: `RtwJoin <ssid> PASS <passphrase> SAVE` and `RtwJoin EXTMGR ON|OFF`.

## For SANA-II clients

- Unplug: `S2EVENT_OFFLINE` (and `HARDWARE`, `DISCONNECT`), reads fail with
  `S2WERR_UNIT_OFFLINE`, `S2_ONEVENT` requests keep waiting; replug of the same adapter:
  the same unit, back online with `S2EVENT_ONLINE` if it was online.
- Link: `S2EVENT_CONNECT` once usable (after the WPA2 keys with the built-in supplicant,
  at association with an external one), `S2EVENT_DISCONNECT` when lost.
- `S2_GETNETWORKINFO` / `S2_GETSIGNALQUALITY` answer while not associated (all-zero BSSID,
  -100 dBm), as prism2.device does.

## Tools

- `RtwReload` (Amiga): swap only this class in Poseidon and rescan. `REMOVE` just unloads.
- `RtwLog` (Amiga): print this class's log lines since the last mark; `MARK` adds a mark
  (it never deletes entries: Trident keeps pointers to them), `ALL` shows every class,
  `FULL` ignores marks.
  Use instead of PsdErrorlog, which holds Poseidon's write lock while printing.
- `RtwSettings` (Amiga): open the WiFi settings window from the shell (same as Trident's
  Settings button on the class). The class must be loaded.
- `RtwScan` (Amiga): list networks via S2_GETNETWORKS. `DEVICE/K,UNIT/K/N,SSID/K`
- `RtwJoin` (Amiga, diagnosis): join a network, show or leave the link, print received frames.
  `SSID,BSSID/K,DEVICE/K,UNIT/K/N,LEAVE/S,LISTEN/S,SECS/K/N,DHCP/S,PASS/K,ARP/K,FROM/K,PING/K,
  COUNT/K/N,SIZE/K/N,SAVE/S,EXTMGR/K,TXRATE/K/N,HTLIMIT/K/N` — e.g. `RtwJoin MyNet LISTEN SECS 20`;
  `RtwJoin DHCP` sends a DHCPDISCOVER and prints the offer (end-to-end test without Roadshow),
  `ARP <ip> FROM <ip>` checks unicast replies, `PING <ip> FROM <ip>` pings (busy-polls: not for
  timing), `PASS <passphrase>` joins WPA2-PSK networks (without it the stored PMK is used),
  `SAVE` stores the joined network as the start-up one, `EXTMGR ON|OFF` sets the external-manager
  flag, `TXRATE` fixes our TX rate, `HTLIMIT` leaves out HT capabilities on the next join.
  `RtwJoin <ssid>` re-joins even when already joined.
- `RtwBench` (Amiga) + `tools/bench_server.py` (PC, UDP 5201): throughput without a TCP/IP
  stack, on the existing association. `PEER/A,FROM/K,MODE/K,SECS/K/N,SIZE/K/N,RATE/K/N,PORT/K/N,
  COUNT/K/N,DEVICE/K,UNIT/K/N,DEPTH/K/N,PRI/K/N`; `MODE UP|DOWN|ECHO`, `RATE` in kbit/s for
  downloads, `DEPTH` writes in flight, `PRI` task priority (`DEPTH 8 PRI 10` imitates Roadshow).
- `RtwReg` (Amiga, debug): read/write chip registers through private S2_SETOPTIONS tags.
  `ADDR,COUNT/N,MASK/K,SET/K,RF/S,PATH/K/N,MON/K/N,SECS/K/N,DEVICE/K,UNIT/K/N,IQK/S,IGI/K/N,
  QUIET/K/N,NORX/S,NOREGS/S,DUMP/S,MOVE/S,CROSS/S` — e.g. `RtwReg 0x800 COUNT 64`,
  `RtwReg 0x808 MASK 0xff SET 0x11` (the value is shifted to the mask's lowest bit),
  `RtwReg 0x18 RF PATH 1`. `MON <ch> SECS <n>` parks on channel `<ch>` (when not associated;
  `MON 0` keeps the channel) and logs the PHY RX counters (`rx2s:` lines) to RtwLog.
  `DUMP` writes a CPU histogram since the last dump to `WORK:rtw_stall.txt`; `QUIET <n>` runs a
  window of n s without a pending bulk IN (`NORX`) and/or register polling (`NOREGS`);
  `MOVE` / `CROSS` move the RX buffers (`CROSS`: across a 64 KB boundary on purpose).
- `tools/test_crypto.c` (host): `cc -DRTW_HOST_TEST -Isrc -o test_crypto tools/test_crypto.c src/crypto.c`
  Run it in the foreground: started with `run` through the bridge it never produced output.
- `tools/usbmon_regs.py`: decode a Linux usbmon capture into register reads/writes.
- `tools/gen_pwrseq.py`, `tools/gen_defs.py`, `tools/gen_tables.py`: regenerate headers from Linux rtw88 sources.

## Build note

`src/class_startup.c` is a copy of the Poseidon SDK's `support/os3/class_startup.c`
without the weak default hooks. With m68k-amigaos-gcc 6.5 the SDK version binds its
calls to its own weak stubs, so a class's init/expunge hooks are silently never run.
