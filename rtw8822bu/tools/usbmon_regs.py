#!/usr/bin/env python3
"""Decode rtw88 vendor register accesses (bRequest 0x05) from a usbmon text capture.

Usage: usbmon_regs.py CAPTURE [--dev 3:011] [--skip-regsec] [--from N] [--count N]

Prints one line per access:  <seq> R|W <len> <addr> <value>
Values are shown as the little-endian integer the driver sees.
Bulk transfers are summarized as  <seq> BULK <ep> <dir> <len>.
"""
import argparse
import sys


def le(hexwords):
    data = bytes.fromhex("".join(hexwords))
    return int.from_bytes(data, "little"), len(data)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("capture")
    ap.add_argument("--dev", default="3:011", help="bus:device as in usbmon (default 3:011)")
    ap.add_argument("--skip-regsec", action="store_true", help="hide the 0x4e0 quirk writes")
    ap.add_argument("--from", dest="start", type=int, default=0)
    ap.add_argument("--count", type=int, default=0)
    ap.add_argument("--no-bulk", action="store_true")
    a = ap.parse_args()

    pending = {}
    seq = 0
    shown = 0
    for line in open(a.capture, errors="replace"):
        f = line.split()
        if len(f) < 4:
            continue
        urb, ev, addr = f[0], f[2], f[3]
        parts = addr.split(":")
        if len(parts) < 4 or f"{parts[1]}:{parts[2]}" != a.dev:
            continue
        kind = parts[0]

        out = None
        if kind in ("Ci", "Co"):
            if ev == "S" and f[4] == "s":
                bm, req, wval, widx, wlen = f[5], f[6], f[7], f[8], f[9]
                if req != "05":
                    pending[urb] = None
                    continue
                reg = int(wval, 16)
                n = int(wlen, 16)
                if kind == "Co":
                    words = f[f.index("=") + 1:] if "=" in f else []
                    val, _ = le(words) if words else (0, 0)
                    if a.skip_regsec and reg == 0x4E0:
                        pending[urb] = None
                        continue
                    out = f"W {n} {reg:04x} {val:0{n*2}x}"
                    pending[urb] = None
                else:
                    pending[urb] = (reg, n)
            elif ev == "C" and kind == "Ci":
                info = pending.pop(urb, None)
                if info:
                    reg, n = info
                    if "=" in f:
                        val, _ = le(f[f.index("=") + 1:])
                        out = f"R {n} {reg:04x} {val:0{n*2}x}"
                    else:
                        out = f"R {n} {reg:04x} <err {f[4]}>"
            elif ev == "C" and kind == "Co":
                pending.pop(urb, None)
        elif kind in ("Bi", "Bo") and ev == "S" and not a.no_bulk:
            ln = f[5] if f[4] in ("0", "-115") else f[4]
            out = f"BULK ep{parts[3]} {'IN ' if kind == 'Bi' else 'OUT'} {ln}"

        if out:
            seq += 1
            if seq < a.start:
                continue
            print(f"{seq:7d} {out}")
            shown += 1
            if a.count and shown >= a.count:
                break


if __name__ == "__main__":
    sys.exit(main())
