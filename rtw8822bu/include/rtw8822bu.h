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

#endif
