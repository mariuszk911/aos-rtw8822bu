# rtw8822bu.class

Poseidon class + SANA-II driver for Realtek RTL8822BU USB WLAN (e.g. Edimax EW-7822ULC, 7392:b822),
for AmigaOS 3.2 / Roadshow. Chip logic is ported from Linux rtw88 (GPL-2.0 OR BSD-3-Clause).

Design: one binary. Like asixeth.class, the class binds the USB device and will register
`rtw8822bu.device` (SANA-II + wireless extensions from `include/devices/sana2wireless.h`).

## Build

    ./build.sh            # uses amigadev/m68k-amigaos-gcc:with-make, output build/rtw8822bu.class
    POSEIDON_SDK=/path/to/poseidon-usb-main ./build.sh   # SDK needs build/sdk headers generated

## Milestones

1. [x] Bind device, vendor register access, chip ID dump to Poseidon error log
2. [x] Power-on sequence, efuse read (MAC address)
3. [x] Firmware download (rtw8822b_fw.bin from `DEVS:Firmware/`), MAC init (queues, H2C)
   [x] PHY: MAC/BB/AGC/RF tables (verified write-for-write against Linux), TRX mode, RFE, BF init
   [x] H2C general/phydm info, WiFi-only BT-coex settings
4. [x] Channel switching (2.4/5 GHz, 20/40/80 MHz), bulk IN RX, passive scan test (beacons parsed)
   [x] Always-pending async bulk IN, timed dwell (500/250 ms), RSSI from PHY status
   [x] DIG (dynamic IGI from false-alarm counters)
   [ ] Weak APs (< -80 dBm) sometimes missed: needs active probe requests
   [x] S2_GETNETWORKS (prism2-compatible tag lists incl. IEs), tested with RtwScan
   [x] TX power per channel (eFuse calibration; by-rate/limit tables not yet)
5. [x] SANA-II device skeleton: open/close/BeginIO/AbortIO, DEVICEQUERY, GETSTATIONADDRESS,
       CONFIGINTERFACE, ONLINE/OFFLINE, NSCMD_DEVICEQUERY; units survive unplug
   [ ] Scan without blocking the unit; S2_ONEVENT
   [x] RX data path: bulk IN always pending in the unit task, RX aggregation,
       802.11 → Ethernet, CMD_READ/S2_READORPHAN with buffer management (untested
       until association works)
   [x] Open-network association (auth/assoc, port/BSSID/AID, media status + RA H2C),
       S2_SETOPTIONS / S2_GETNETWORKINFO / S2_ONEVENT (untested on hardware)
   [x] TX data path (CMD_WRITE/S2_BROADCAST/S2_MULTICAST, RAW), beacon-loss watchdog;
       tested: DHCPDISCOVER/OFFER with a phone hotspot (`RtwJoin DHCP`)
   [ ] Roadshow: AddNetInterface + DHCP
6. [x] WPA2-PSK (EAPOL 4-way in driver, hardware CCMP), tested with a phone hotspot
   [x] WirelessManager (C:WirelessManager DEVICE rtw8822bu.device) does the handshake
       itself and sets the keys with S2_SETKEY, like with wifipi.device
   [ ] Roadshow / lwip-amiga end-to-end (lwip-amiga allows one interface at a time)

## WiFi settings

Trident's Settings button (on the device binding, or on the class for the first
adapter present) opens a small WiFi manager: status and signal, a network list
(Scan), and Connect / Disconnect / Save.

- **Use External WirelessManager** (default on): the driver never connects by
  itself; WirelessManager or another SANA-II tool is in charge. This also
  disables the rest of the window.
- Off: the built-in manager connects to the saved network at start-up
  (**Auto-connect on startup**) and reconnects after a lost link.
- **Connect** joins for this session. **Save** stores both checkboxes and the
  network you are connected to through the built-in manager.
- Settings are kept per adapter in Poseidon's prefs (chunk `RTWC`). For WPA2,
  the PMK is stored instead of the passphrase. The PMK is still enough to join
  that network, and Poseidon's prefs file is not encrypted.
- Save writes all of Poseidon's prefs to disk, so unsaved Trident changes are
  saved with them.
- From the shell: `RtwJoin <ssid> PASS <passphrase> SAVE` and `RtwJoin EXTMGR ON|OFF`.

## Tools

- `RtwReload` (Amiga): swap only this class in Poseidon and rescan. `REMOVE` just unloads.
- `RtwLog` (Amiga): print this class's log lines since the last mark; `MARK` adds a mark
  (it never deletes entries: Trident keeps pointers to them), `ALL` shows every class,
  `FULL` ignores marks.
  Use instead of PsdErrorlog, which holds Poseidon's write lock while printing.
- `RtwSettings` (Amiga): open the WiFi settings window from the shell (same as Trident's
  Settings button on the class). The class must be loaded.
- `RtwScan` (Amiga): list networks via S2_GETNETWORKS. `DEVICE/K,UNIT/K/N,SSID/K`
- `RtwJoin` (Amiga): join an open network, show or leave the link, print received frames.
  `SSID,BSSID/K,DEVICE/K,UNIT/K/N,LEAVE/S,LISTEN/S,SECS/K/N,DHCP/S` — e.g. `RtwJoin MyNet LISTEN SECS 20`;
  `RtwJoin DHCP` sends a DHCPDISCOVER and prints the offer (end-to-end test without Roadshow),
  `ARP <ip> FROM <ip>` checks unicast replies, `PASS <passphrase>` joins WPA2-PSK networks,
  `SAVE` stores the joined network as the start-up one, `EXTMGR ON|OFF` sets the external-manager flag.
- `RtwReg` (Amiga, debug): read/write chip registers through private S2_SETOPTIONS tags.
  `ADDR,COUNT/N,MASK/K,SET/K,RF/S,PATH/K/N,MON/K/N,SECS/K/N` — e.g. `RtwReg 0x800 COUNT 64`,
  `RtwReg 0x808 MASK 0xff SET 0x11`, `RtwReg 0x18 RF PATH 1`. `MON <ch> SECS <n>` parks on
  channel `<ch>` (when not associated; `MON 0` keeps the channel) and logs the PHY RX
  counters (`rx2s:` lines, CCK/OFDM/HT ok/err of every frame on the channel) to RtwLog.
- `tools/test_crypto.c` (host): `cc -DRTW_HOST_TEST -Isrc -o test_crypto tools/test_crypto.c src/crypto.c`
  Run it in the foreground: started with `run` through the bridge it never produced output.
- `tools/usbmon_regs.py`: decode a Linux usbmon capture into register reads/writes.
- `tools/gen_pwrseq.py`, `tools/gen_defs.py`, `tools/gen_tables.py`: regenerate headers from Linux rtw88 sources.

## Testing milestone 1

Copy `build/rtw8822bu.class` to `SYS:Classes/USB/`, run `AddUSBClasses` (or add it in Trident),
plug the card in, then run `PsdErrorlog`. Expected lines: `Bound to ...`, `Chip: SYS_CFG1=...`,
and nine `reg[...]` values.

## Build note

`src/class_startup.c` is a copy of the Poseidon SDK's `support/os3/class_startup.c`
without the weak default hooks. With m68k-amigaos-gcc 6.5 the SDK version binds its
calls to its own weak stubs, so a class's init/expunge hooks are silently never run.
