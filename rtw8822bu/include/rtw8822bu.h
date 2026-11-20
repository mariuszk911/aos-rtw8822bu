#ifndef RTW8822BU_H
#define RTW8822BU_H

/*
 * rtw8822bu.device private S2_SETOPTIONS tags. Other SANA-II drivers
 * ignore tags they don't know, so tools may always pass them.
 */

#include <utility/tagitem.h>

#define RTWINFO_Dummy       (TAG_USER | 0x52540000)

/* BOOL: after a successful join (built-in supplicant or open network),
   store that network in the USB stack prefs as the one to connect to at
   start-up, clear "Use External WirelessManager" and save the prefs */
#define RTWINFO_SaveConfig  (RTWINFO_Dummy + 1)

/* BOOL: set or clear "Use External WirelessManager" in the prefs and save
   them. While set, the driver never connects on its own. */
#define RTWINFO_ExternalMgr (RTWINFO_Dummy + 2)

/* ULONG: save the settings window's state. Bit 0 = "Use External
   WirelessManager", bit 1 = "Auto-connect on startup". When connected
   through the built-in supplicant, that network (and its PMK) becomes
   the start-up network; otherwise the stored one is kept. */
#define RTWINFO_SaveSettings (RTWINFO_Dummy + 3)
#define RTWSS_EXTERNAL      0x01
#define RTWSS_AUTOCONNECT   0x02

/* BOOL, in S2_GETNETWORKS' ios2_StatData: return the last scan's
   results instead of scanning (a scan interrupts an existing link) */
#define RTWINFO_NoScan      (RTWINFO_Dummy + 4)

/* Debug aids (RtwReg). */

/* ULONG (channel << 16) | seconds: log the PHY RX counters (rx2s lines)
   for that long. With a channel and no link, park on that channel
   (20 MHz) first. */
#define RTWINFO_PhyMonitor  (RTWINFO_Dummy + 5)

/* struct RtwRegAccess *: optional masked write, then read ra_Count
   registers into ra_Buf. RTWRA_RF in ra_Addr addresses RF registers:
   bit 8 = path, bits 7..0 = RF address (20-bit values). */
#define RTWINFO_RegAccess   (RTWINFO_Dummy + 6)
#define RTWRA_RF            0x80000000UL
/* BOOL: run the firmware IQK on the current channel (logged) */
#define RTWINFO_DoIqk       (RTWINFO_Dummy + 7)

/* ULONG: hold the IGI (initial gain index) at this value, DIG off;
   0 = normal DIG */
#define RTWINFO_FixIgi      (RTWINFO_Dummy + 8)

/* ULONG: send data frames at this fixed descriptor rate (0-3 CCK 1/2/5.5/11,
   4-11 OFDM 6..54, 12-27 HT MCS 0-15), no fallback; RTWTR_AUTO = rate
   adaptation by the firmware (the default). Debug aid. */
#define RTWINFO_TxRate      (RTWINFO_Dummy + 9)
#define RTWTR_AUTO          0xff

/* ULONG: leave out HT features in our next association request (debug):
   RTWHT_NO_STBC, RTWHT_NO_SGI, RTWHT_1SS (RX MCS 0-7 only), RTWHT_OFF */
#define RTWINFO_HtLimit     (RTWINFO_Dummy + 10)
#define RTWHT_NO_STBC       0x01
#define RTWHT_NO_SGI        0x02
#define RTWHT_1SS           0x04
#define RTWHT_OFF           0x08
#define RTWHT_NO_CCK        0x10    /* OFDM rates only in supported rates (as Linux sends) */
#define RTWHT_DECLINE_BA    0x20    /* decline the AP's ADDBA (no RX A-MPDU), the old behaviour */
#define RTWHT_NO_VHT        0x40    /* no VHT (802.11ac) on 5 GHz: HT only */
#define RTWHT_20MHZ         0x80    /* 20 MHz only: no 40/80 MHz on 5 GHz */

/* ULONG (flags << 16) | seconds: debug, find what costs CPU while idle.
   Writes a diag dump (WORK:rtw_stall.txt) that closes the CPU histogram
   since the last dump, leaves out what the flags name for that many
   seconds, then dumps the histogram of that window and resumes.
   Flags 0 = a window of normal operation to compare against. */
#define RTWINFO_Quiet       (RTWINFO_Dummy + 11)
/* BOOL: debug log lines on/off (also ENV:rtw8822bu.debug at unit start) */
#define RTWINFO_Debug       (RTWINFO_Dummy + 12)
#define RTWQ_RX             0x0001  /* no bulk IN pending (the link may drop) */
#define RTWQ_REGS           0x0002  /* no periodic register access (DIG, PHY counters) */
#define RTWQ_MOVE           0x0004  /* first move the RX buffers to a new allocation */
#define RTWQ_CROSS          0x0008  /* with RTWQ_MOVE: across a 64 KB boundary on purpose */
#define RTWQ_DUMP           0x8000  /* only write a dump now, start no window */

struct RtwRegAccess
{
    ULONG  ra_Addr;
    ULONG  ra_Mask;      /* 0: no write */
    ULONG  ra_Value;     /* written under ra_Mask (shifted to its lowest bit) */
    ULONG  ra_Count;     /* registers to read (32-bit steps, or RF addresses) */
    ULONG *ra_Buf;
};

#endif
