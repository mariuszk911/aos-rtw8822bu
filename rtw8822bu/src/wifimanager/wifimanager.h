#ifndef RTW_WIFIMANAGER_H
#define RTW_WIFIMANAGER_H

/* Built-in WiFi manager: per-device settings, auto-connect, settings window.
   The driver calls in through these hooks only. */

#include <exec/types.h>
#include <exec/libraries.h>

struct RtwBase;
struct RtwUnit;

/* per-device settings: IFF chunk in the USB stack's prefs (config.c).
   Bytes only after the header, so the layout is the same everywhere. */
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

/* config.c */
void rtw_cfg_load(struct RtwUnit *u, BOOL startup);
BOOL rtw_cfg_save(struct RtwUnit *u, const struct RtwCfg *c);
void rtw_cfg_tick(struct RtwUnit *u);
BOOL rtw_cfg_poll(struct RtwUnit *u);
void rtw_cfg_joined(struct RtwUnit *u, LONG err, const char *ssid, const UBYTE *bssid);
void rtw_cfg_left(struct RtwUnit *u);
LONG rtw_cfg_set_external(struct RtwUnit *u, BOOL external);
LONG rtw_cfg_save_current(struct RtwUnit *u, const UBYTE *bssid);
LONG rtw_cfg_save_settings(struct RtwUnit *u, ULONG flags);
void rtw_cfg_use_saved_key(struct RtwUnit *u, const char *ssid);
BOOL rtw_cfg_read_prefs(struct Library *psbase, const char *devid, struct RtwCfg *c);

/* gui.c */
BOOL rtw_gui_open(struct RtwBase *nh, struct RtwUnit *u);

#endif /* RTW_WIFIMANAGER_H */
