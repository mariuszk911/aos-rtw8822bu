#ifndef RTW8822BU_H
#define RTW8822BU_H

/*
 * rtw8822bu.device private S2_SETOPTIONS tags. Other SANA-II drivers
 * ignore tags they don't know, so tools may always pass them.
 */

#include <utility/tagitem.h>

#define RTWINFO_Dummy       (TAG_USER | 0x52540000)

/* BOOL: after a successful join (built-in supplicant or open network),
   store that network in the Poseidon prefs as the one to connect to at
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

#endif
