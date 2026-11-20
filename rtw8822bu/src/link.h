#ifndef RTW_LINK_H
#define RTW_LINK_H

/* Connection keep-alive of a unit (link.c), embedded in struct RtwUnit */

#include <exec/types.h>
#include "settings.h"

struct RtwUnit;

struct RtwLink
{
    struct RtwCfg      lk_Cfg;          /* the adapter's stored settings, as last read or written */
    BOOL               lk_CfgFound;     /* lk_Cfg came from the prefs, not defaults */
    volatile BOOL      lk_CfgDirty;     /* prefs changed: re-read them (rtw_link_changed) */
    BOOL               lk_Active;       /* keep lk_Ssid connected */
    BOOL               lk_Hold;         /* the user disconnected: don't reconnect */
    BOOL               lk_UsePmk;       /* join with lk_Pmk instead of ru_Passphrase */
    BOOL               lk_HasBssid;
    char               lk_Ssid[33];
    UBYTE              lk_Bssid[6];
    UBYTE              lk_Pmk[32];
    UWORD              lk_Wait;         /* watchdog ticks until the next attempt */
    UWORD              lk_Delay;        /* backoff in ticks, doubled per attempt */
};

/* unit task */
void  rtw_link_load(struct RtwUnit *u, BOOL startup);
BOOL  rtw_link_poll(struct RtwUnit *u);
void  rtw_link_tick(struct RtwUnit *u);
void  rtw_link_joined(struct RtwUnit *u, LONG err, const char *ssid, const UBYTE *bssid);
void  rtw_link_left(struct RtwUnit *u);
void  rtw_link_use_saved_key(struct RtwUnit *u, const char *ssid);
LONG  rtw_link_set_external(struct RtwUnit *u, BOOL external);
LONG  rtw_link_save_current(struct RtwUnit *u, const UBYTE *bssid);
LONG  rtw_link_save_settings(struct RtwUnit *u, ULONG flags);
BOOL  rtw_link_external(const struct RtwUnit *u);
UBYTE rtw_link_channel_hint(const struct RtwUnit *u, const char *ssid);

/* any task */
void  rtw_link_changed(struct RtwUnit *u);
BOOL  rtw_link_found(const struct RtwUnit *u);

#endif /* RTW_LINK_H */
