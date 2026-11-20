#ifndef RTW_SETTINGS_H
#define RTW_SETTINGS_H

/* Per-adapter settings record in the USB stack's prefs: chunk 'RTWC', stored
   with psdSetUsbDevCfg under the adapter's ID string (as cdceth.class does).
   Plain helpers: no unit state, usable from any task with its own stack base. */

#include <exec/types.h>
#include <exec/libraries.h>

/* Bytes only after the header, so the layout is the same everywhere. */
#define RTW_CFG_ID        MAKE_ID('R','T','W','C')
#define RTW_CFG_VERSION   1
#define RTWCF_EXTERNAL    0x01  /* "Use External WirelessManager": never connect on our own */
#define RTWCF_AUTOCONNECT 0x02  /* connect to rc_Ssid when the adapter starts */
#define RTWCF_BSSID       0x04  /* rc_Bssid valid: only that AP */
#define RTWCF_PMK         0x08  /* rc_Pmk valid (WPA2-PSK); the passphrase is never stored */

struct RtwCfg
{
    ULONG rc_ChunkID;           /* IFF chunk header */
    ULONG rc_Length;
    UBYTE rc_Version;
    UBYTE rc_Flags;
    UBYTE rc_SsidLen;
    UBYTE rc_Channel;           /* where rc_Ssid was when stored: scanned first (0 = none) */
    UBYTE rc_Ssid[32];
    UBYTE rc_Bssid[6];
    UBYTE rc_Reserved2[2];
    UBYTE rc_Pmk[32];
};

/* header and defaults (external manager, auto-connect, no network) */
void  rtw_settings_init(struct RtwCfg *c);
/* FALSE: nothing stored, c holds the defaults */
BOOL  rtw_settings_read(struct Library *ps, const char *devid, struct RtwCfg *c);
/* stores c and writes the stack's prefs to disk */
BOOL  rtw_settings_write(struct Library *ps, const char *devid, const struct RtwCfg *c);
BOOL  rtw_settings_is_net(const struct RtwCfg *c, const char *ssid);
BOOL  rtw_settings_has_key(const struct RtwCfg *c, const char *ssid);

#endif /* RTW_SETTINGS_H */
