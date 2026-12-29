# rtw8822bu.class — WiFi for the Amiga with RTL8822BU USB adapters

`rtw8822bu.class` is a driver for USB WiFi adapters built on the Realtek RTL8822BU chip
(802.11ac, dual band, 2x2). It runs on AmigaOS 3.x with the Poseidon USB stack (a Neptune
build exists but is untested) and gives
your TCP/IP stack (Roadshow or any other SANA-II stack) a network device,
`rtw8822bu.device`, just like a wired network card.

It includes its own WiFi manager (a settings window in Trident with scan, connect,
auto-connect and reconnect), so you don't need any extra software to get online. It also
works with WirelessManager if you prefer that.

Version 0.9.0 — early release. Download the `.lha` (or `.zip`) from the repository's
**Releases** page, or [build from source](#building-from-source).

---

## Contents

1. [Features](#features)
2. [Requirements](#requirements)
3. [Supported adapters](#supported-adapters)
4. [Installation](#installation)
5. [Setting up WiFi](#setting-up-wifi)
6. [Setting up Roadshow](#setting-up-roadshow)
7. [Everyday use](#everyday-use)
8. [Shell tools](#shell-tools)
9. [Troubleshooting](#troubleshooting)
10. [Frequently asked questions](#frequently-asked-questions)
11. [Known limitations](#known-limitations)
12. [Updating and uninstalling](#updating-and-uninstalling)
13. [For programmers: SANA-II details](#for-programmers-sana-ii-details)
14. [Building from source](#building-from-source)
15. [License and credits](#license-and-credits)

---

## Features

- **Bands and standards:** 2.4 GHz and 5 GHz; 802.11b, g, n and ac.
- **Security:** open networks and WPA2-Personal (WPA2-PSK with AES/CCMP).
- **Built-in WiFi manager:** a settings window in Trident shows the connection status and
  signal, scans for networks, connects, and remembers one network to join automatically.
- **Automatic reconnect:** if the link is lost, the driver tries to connect again by itself.
  Unplugging and replugging the adapter is tested; an access point restart or going out of
  range is not yet.
- **Fast start-up:** the saved network's channel is checked first, so joining at boot
  usually takes about a second.
- **Hot plug:** you can unplug the adapter while Roadshow is running. The interface goes
  offline and comes back on its own when you plug the adapter in again.
- **WirelessManager support:** the SANA-II wireless extensions (scan, join, signal quality)
  are implemented, so external managers work too.
- **Activity LED:** on while the adapter is running, blinking with data traffic.

## Requirements

- An Amiga with a **68020 CPU or better** (accelerator, PiStorm/Emu68, etc.).
- **AmigaOS 3.x** (developed and tested on 3.2).
- **Poseidon** USB stack (tested with Poseidon 6.2) or **Neptune** (6.3 and later; **untested**:
  the driver builds for it but has not been run on it), and a USB
  host controller with a working driver for that stack. A USB 2.0 or USB 3.0 controller is
  recommended; USB 1.1 controllers are far too slow for WiFi. Each stack has its own build of
  the driver and of the tools `RtwSettings`, `RtwLog` and `RtwReload`: `rtw8822bu.class` for
  Poseidon, `rtw8822bu.usbclass` for Neptune.
- A SANA-II **TCP/IP stack**, e.g. Roadshow.
- **MUI 3.8 or later** for the settings window. Without MUI the driver still works; you then
  set up WiFi with the shell tools or WirelessManager.
- The Realtek firmware file **`rtw8822b_fw.bin`** (included in the release archive).

## Supported adapters

Any adapter with the RTL8822BU chip and one of the USB IDs below is recognized
automatically. This is the same list the Linux `rtw88` driver uses.

| Vendor | USB vendor ID | Product IDs |
|---|---|---|
| Realtek (reference designs, many no-name sticks) | 0bda | b812, b82c, 2102, b81a |
| Edimax (EW-7822ULC and others) | 7392 | b822, c822, d822, e822, f822 |
| ASUS | 0b05 | 1841, 184c, 19aa, 1870, 1874 |
| D-Link | 2001 | 331e, 331c, 331f, 3322 |
| Linksys | 13b1 | 0043, 0045 |
| TP-Link | 2357 | 012d, 0138, 0115, 012e, 0116, 0117 |
| Netgear | 0846 | 9055 |
| Others | — | 0e66:0025, 04ca:8602, 20f4:808a, 20f4:805a, 056e:4011, 2c4e:0107, 2c4e:010a, 0411:03d1, 0411:03d0 |

The driver was developed and tested with the **Edimax EW-7822ULC** (7392:b822). Other
adapters on the list use the same chip and should work, but have not been tested.

To find your adapter's ID, plug it in and look at it in Trident's **Devices** list
(**Information** button), or check the label/box for "RTL8822BU" or "AC1200".

## Installation

The release archive unpacks to an `rtw8822bu` drawer:

| Path | What |
|---|---|
| `Poseidon/rtw8822bu.class`, `Poseidon/C/` | driver and shell tools for Poseidon |
| `Neptune/rtw8822bu.usbclass`, `Neptune/C/` | the same for Neptune (untested) |
| `Firmware/` | `rtw8822b_fw.bin` and Realtek's licence for it |
| `README.md`, `LICENSE`, `THIRD-PARTY.md` | documentation |

Make the `rtw8822bu` drawer the current directory for the commands below.

### Step by step

1. **Firmware.** Copy the firmware to `DEVS:Firmware/`:
   ```
   MakeDir DEVS:Firmware
   Copy Firmware/rtw8822b_fw.bin DEVS:Firmware/
   ```
   (`MakeDir` complains if the drawer already exists; that is fine.) The file name must be
   exactly `rtw8822b_fw.bin`.

2. **Driver.** Copy the class to Poseidon's class drawer:
   ```
   Copy Poseidon/rtw8822bu.class SYS:Classes/USB/
   ```

3. **Register the class in Poseidon.** Open **Trident**, go to the **Classes** page and
   press **Class Scan** (or **Add** and choose `SYS:Classes/USB/rtw8822bu.class`). Then press
   **Save** so Poseidon loads the class at every start.

   **Neptune:** copy `Neptune/rtw8822bu.usbclass` to `DEVS:USBClasses/` instead, then press
   **Class Scan** and **Save** on the **Classes** page of **Neptune USB**. Where this guide
   says Trident, use Neptune USB.

4. **Tools (optional but recommended).**
   ```
   Copy Poseidon/C/#? C:
   ```
   (Neptune: `Neptune/C/#?`)

5. **Plug in the adapter.** In Trident's **Devices** page it appears with
   `rtw8822bu.class` in the **Bindings** column. The **Class** column shows "Vendor": that is
   normal for WiFi adapters (see the [FAQ](#frequently-asked-questions)).

6. Continue with [Setting up WiFi](#setting-up-wifi), then
   [Setting up Roadshow](#setting-up-roadshow).

## Setting up WiFi

You can manage the WiFi connection in one of two ways. Use only one of them at a time.

- **Built-in manager** (recommended): the driver itself connects to your network at start-up
  and reconnects when needed. Set up once in the settings window.
- **External manager** (WirelessManager or similar): the driver does nothing on its own and
  waits for the manager's commands.

Out of the box the driver is set to **external manager**. To use the built-in one:

### Using the built-in manager

1. Open the settings window: in Trident, select the adapter on the **Devices** page (or
   `rtw8822bu.class` on the **Classes** page) and press **Settings**. From the shell you can
   also type `RtwSettings`.
2. **Uncheck "Use External WirelessManager".** The rest of the window becomes active.
3. Press **Scan**. After a few seconds (a full scan of both bands takes about 20 seconds)
   the **Available Networks** list shows the networks in range with their channel, signal
   and security.
4. Select your network (or type its name in **SSID**), enter the **passphrase** for WPA2
   networks (leave it empty for open networks) and press **Connect**.
5. When the status line shows **Connected: *your network***, check **Auto-connect on
   startup** and press **Save**.

From now on the adapter connects to this network whenever it starts (at boot or when
plugged in), and reconnects by itself if the link is lost.

Notes:

- **Connect** alone connects only until the adapter is unplugged or the Amiga restarts.
  **Save** makes it permanent.
- Only one network is remembered. Saving another network replaces it.
- The passphrase itself is not stored. The driver stores the key derived from it (the PMK),
  which is enough to join that network. Poseidon's prefs file is not encrypted, so treat it
  as you would a file containing your WiFi password.
- **Save** writes all of Poseidon's prefs, so any other unsaved changes you made in Trident
  are saved too.
- If the passphrase field is empty when you connect to the saved network, the stored key is
  used.

### Using WirelessManager

Leave **Use External WirelessManager** checked (the default) and configure WirelessManager
for `rtw8822bu.device` unit 0 as described in its documentation. The driver reports
connection changes and signal quality to it.

### Without MUI

Use the shell:
```
RtwJoin EXTMGR OFF
RtwJoin "My Network" PASS "my passphrase" SAVE
```
This turns on the built-in manager, connects, and saves the network for auto-connect.

## Setting up Roadshow

Create an interface file, for example `DEVS:NetInterfaces/WIFI`:

```
device=rtw8822bu.device
unit=0
configure=dhcp
```

Roadshow brings up the interfaces in `DEVS:NetInterfaces` when it starts; to start it by
hand use `AddNetInterface WIFI`. With `configure=dhcp`, the address, gateway and DNS servers
come from your router.

For a **static address** instead of DHCP:

```
device=rtw8822bu.device
unit=0
address=192.168.1.50
netmask=255.255.255.0
```

and set the default route in `DEVS:Internet/routes` (`DEFAULT 192.168.1.1`) and the DNS
server in `DEVS:Internet/name_resolution` (`NAMESERVER 192.168.1.1`).

If you also have a wired network card, keep only one interface active at a time unless you
know how to set up routing for two.

With the built-in manager and auto-connect, the adapter usually connects within a few seconds
of start-up. If Roadshow ends up without an address, run `AddNetInterface WIFI` again once
the settings window shows **Connected**.

## Everyday use

- **Booting:** with the built-in manager and auto-connect on, the adapter connects during
  start-up and Roadshow gets its address. Nothing else to do.
- **Status and signal:** open the settings window; it shows the network, the access point
  (BSSID), encryption and signal strength. `RtwJoin` without arguments prints the current
  link in the shell.
- **Unplugging:** safe at any time, also while online. Plug the adapter back in and it
  reconnects; Roadshow's interface comes back online by itself.
- **Switching networks:** select another network in the settings window and press
  **Connect** (and **Save** if it should become the start-up network).
- **Disconnecting:** **Disconnect** in the settings window or `RtwJoin LEAVE`. The built-in
  manager does not reconnect after you disconnected on purpose until the next start or the
  next **Connect**.

## Shell tools

All tools work with `rtw8822bu.device` unit 0 unless you give `DEVICE` and `UNIT`.

### RtwSettings
Opens the WiFi settings window, the same as Trident's **Settings** button.

### RtwScan
```
RtwScan [DEVICE <name>] [UNIT <n>] [SSID <name>]
```
Scans and lists the networks in range: BSSID, channel, signal in dBm, security and name.
`SSID <name>` lists only the access points of that network.

### RtwJoin
```
RtwJoin                          show the current link
RtwJoin <ssid>                   join an open network (or the saved network with its stored key)
RtwJoin <ssid> PASS <passphrase> join a WPA2 network
RtwJoin <ssid> PASS <pp> SAVE    join and save as the start-up network
RtwJoin <ssid> BSSID <mac>       join one particular access point of that network
RtwJoin LEAVE                    disconnect
RtwJoin EXTMGR ON|OFF            use an external manager (ON) or the built-in one (OFF)
RtwJoin DHCP                     test the link: ask for a DHCP offer and print it
```
Put names and passphrases with spaces in quotes. `RtwJoin DHCP` works without a TCP/IP stack
running; it is a quick way to check that the adapter can send and receive.

`HTLIMIT 128` with a join (`RtwJoin <ssid> HTLIMIT 128`) limits that connection to a
20 MHz channel; see [Known limitations](#known-limitations) for when this helps on 5 GHz.

### RtwLog
```
RtwLog [MARK] [ALL] [FULL]
```
Prints the driver's messages from Poseidon's log. `MARK` sets a mark, so the next `RtwLog`
shows only newer lines; `FULL` ignores marks; `ALL` shows messages from all Poseidon
classes. The same messages appear in Trident's message log.

## Troubleshooting

**First, look at the log:** `RtwLog` or Trident's message log. The driver logs warnings and
errors there, plus a few status lines (adapter bound, associated with a network, link lost,
settings saved).

| Problem | What to check |
|---|---|
| Log says **"Cannot load DEVS:Firmware/rtw8822b_fw.bin"** | The firmware file is missing or misnamed. See Installation step 1. |
| Adapter appears in Trident but **no `rtw8822bu.class` binding** | The class is not registered: Trident → Classes → Class Scan, then Save. If it is registered, your adapter's USB ID may not be on the list. |
| **Settings window doesn't open** | MUI 3.8 or later is needed. Use the shell tools instead. |
| **Network not in the list** | Press Scan again; a weak network (below about -80 dBm) may be missed. Move closer or check that the network is not hidden. Hidden networks are not supported. |
| **"Could not connect"** | Wrong passphrase, or the network uses something other than WPA2-PSK/AES (see Known limitations). Check the router's settings: WPA2-Personal with AES. A "WPA2/WPA3" mixed mode should work (untested); WPA3-only does not. |
| **Connected, but Roadshow has no address** | Check the interface file (`device=rtw8822bu.device`, `unit=0`). Make sure only one manager is in charge (built-in *or* WirelessManager). Try `RtwJoin DHCP`: if it gets an offer, the WiFi side works. |
| **5 GHz connection drops after a while** | Known problem with 80 MHz wide channels. Set your router's 5 GHz channel width to 40 or 20 MHz, or join with `HTLIMIT 128`, or use 2.4 GHz. |
| **Doesn't reconnect after a lost link** | Only the built-in manager reconnects by itself, and only after it connected at least once (auto-connect or Connect). After a failed attempt it waits longer each time, up to one minute between attempts. |
| **Slow** | See Known limitations: speed is limited by the CPU time the USB stack needs. A faster CPU helps; a weak signal makes it worse. |

### Debug log for bug reports

For a bug report, turn on the debug log, reproduce the problem, and send the output of
`RtwLog FULL`:

```
SetEnv SAVE rtw8822bu.debug 1
```

The setting takes effect the next time the adapter starts (unplug and replug it, or
restart). Turn it off again with:

```
SetEnv SAVE rtw8822bu.debug 0
```

With the debug log on, the driver logs far more (scans, calibration, transfer statistics),
runs a small CPU-usage sampler, and writes stall reports to `WORK:rtw_stall.txt` if a volume
called `WORK:` exists. Leave it off in normal use.

Please include in a report: your Amiga and accelerator, AmigaOS, Poseidon and host
controller driver versions, the adapter (name and USB ID), the router and its WiFi settings
(band, channel, width, security), and what you did.

## Frequently asked questions

**Why does Trident show "Vendor" in the Class column?**
The Class column shows the USB class the adapter itself reports. WiFi adapters report
"vendor specific" (class 0xFF), because USB has no standard class for WiFi. The "Network"
class is only used by USB Ethernet adapters. What matters is the Bindings column, which shows
`rtw8822bu.class`.

**Can I use 2.4 GHz and 5 GHz?**
Yes. The driver scans both bands and joins the network you choose. 2.4 GHz is currently the
more reliable choice (see Known limitations).

**Do I need WirelessManager?**
No. The built-in manager does everything needed for one network. WirelessManager is
supported if you prefer it or need to switch between many networks.

**Can I use two adapters?**
Each adapter gets its own unit (0, 1, ...). This has not been tested.

**Does it support IPv6?**
Not yet: multicast reception is off, and IPv6 needs it.

**Is my WiFi password stored on disk?**
Not the passphrase itself, but a key derived from it that is enough to join that network
(see [Using the built-in manager](#using-the-built-in-manager)).

**Where do I set the country/region?**
There is no region setting. The driver uses the channels your router uses; making sure your
router follows local regulations is up to you.

## Known limitations

- **Speed:** about 20 Mbit/s download and 11 Mbit/s upload in real use (Roadshow, measured on
  a PiStorm with Raspberry Pi 4 and `xhci.device`, 2.4 GHz). The limit is the CPU time the USB
  stack needs for each transfer, not the WiFi link. Slower CPUs get less.
- **5 GHz with 80 MHz channels** can lose the link after seconds to minutes. 20 and 40 MHz
  channels work better; 2.4 GHz is the most reliable.
- **Weak networks** (below about -80 dBm) may not appear in scans.
- **Security:** WPA2-Personal (PSK) with AES/CCMP and open networks only. Not supported: WPA3
  (SAE), WPA (TKIP), WEP, WPA2-Enterprise (802.1X), protected management frames.
- **Hidden networks** are not supported.
- **Station (client) mode only:** no access point mode, no ad-hoc, no monitor mode.
- **No IPv6** (multicast reception is off).
- **Two transmit streams** are not used reliably on all adapters; the driver negotiates rates
  automatically.
- One adapter at a time is tested.

## Updating and uninstalling

**Updating:** copy the new `rtw8822bu.class` over the old one in `SYS:Classes/USB/`
(Neptune: `rtw8822bu.usbclass` in `DEVS:USBClasses/`) and the new tools to `C:`, then
restart the Amiga. Your saved WiFi settings are kept in the USB stack's prefs; Neptune takes
them over when it imports Poseidon's prefs. If a release notes a new firmware, copy it to
`DEVS:Firmware/` too.

**Uninstalling:** in Trident's **Classes** page select `rtw8822bu.class`, press **Remove**,
then **Save**. Delete `SYS:Classes/USB/rtw8822bu.class`, `DEVS:Firmware/rtw8822b_fw.bin`,
the tools in `C:` (`RtwSettings`, `RtwScan`, `RtwJoin`, `RtwLog`), the Roadshow interface file,
and `ENVARC:rtw8822bu.debug` if you created it.

## For programmers: SANA-II details

`rtw8822bu.device` is a SANA-II (rev. 2-style, new-style device) Ethernet device, MTU 1500,
with the wireless extensions from `devices/sana2wireless.h`
(`S2_GETNETWORKS`, `S2_SETOPTIONS`, `S2_GETNETWORKINFO`, `S2_GETSIGNALQUALITY`, ...).

- **Unplug:** `S2EVENT_OFFLINE` (together with `HARDWARE` and `DISCONNECT`); reads and
  writes fail with `S2WERR_UNIT_OFFLINE`; pending `S2_ONEVENT` requests keep waiting.
  Replugging the same adapter brings back the same unit, online again (`S2EVENT_ONLINE`) if
  it was online before.
- **Link:** `S2EVENT_CONNECT` once data can flow (after the WPA2 key exchange with the
  built-in supplicant, at association when an external supplicant is used),
  `S2EVENT_DISCONNECT` when the link is lost.
- `S2_GETNETWORKINFO` and `S2_GETSIGNALQUALITY` also answer while not associated (all-zero
  BSSID, -100 dBm), like prism2.device.
- Multicast reception is off; broadcast and unicast are received.
- Private `S2_SETOPTIONS` tags for diagnostics are defined in
  `rtw8822bu/include/rtw8822bu.h`.

## Building from source

Building needs Docker and the SDK of each USB stack. `rtw8822bu/build.sh` runs the build in a
container made from `rtw8822bu/tools/amiga/Dockerfile` (GCC 6.5, `sfdc`, MUI SDK): `build.sh [poseidon|neptune|both] [clean]`; without a
stack it builds both. Set `POSEIDON_SDK` to a
[Poseidon](https://github.com/BlitterStudio/poseidon-usb) tree with its generated headers
(`make sdk`) and `NEPTUNE_SDK` to a
[Neptune](https://github.com/mariuszk911/neptune-usb-stack) source tree. The output goes to
`rtw8822bu/build/poseidon/` and `rtw8822bu/build/neptune/`.
`FIRMWARE=/path/to/rtw8822b_fw.bin rtw8822bu/tools/amiga/package.sh` then makes the release
archives in `dist/`. Pushing a `v<version>` tag makes GitHub build and publish them.

The driver in `rtw8822bu/src/` (chip, SANA-II, connection keep-alive in `link.c`, stored
settings in `settings.c`) and the settings window in `rtw8822bu/src/wifimanager/` are
shared; each stack adds only its headers and names in `rtw8822bu/src/<stack>/`. The window
talks to the driver only through `rtw8822bu.device`.

## License and credits

- `rtw8822bu.class` and its tools: **BSD 3-Clause License**, see `LICENSE`.
- The chip support is ported from the Linux **rtw88** driver, Copyright (c) 2018-2019
  Realtek Corporation, dual-licensed GPL-2.0 OR BSD-3-Clause and used here under
  BSD-3-Clause.
- The **firmware** `rtw8822b_fw.bin` is Copyright Realtek Semiconductor Corp., under Realtek's
  licence (`rtw8822bu/firmware/LICENCE.rtlwifi_firmware.txt`).
- Other third-party parts (SANA-II and AROS headers): `THIRD-PARTY.md`.

Thanks to the authors of Poseidon, Neptune, Roadshow, the Linux rtw88 driver, and the AROS
prism2.device, whose behaviour served as the model for the wireless status reporting.
