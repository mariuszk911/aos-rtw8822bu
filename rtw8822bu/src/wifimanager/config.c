/*
 * Per-device settings in the USB stack's prefs (chunk 'RTWC', stored with
 * psdSetUsbDevCfg under the adapter's ID string, as cdceth.class does)
 * and the built-in connection manager: connect at start-up, reconnect
 * after a lost link with a growing delay.
 *
 * With "Use External WirelessManager" set (the default) none of this
 * acts: the driver only joins when a SANA-II client asks it to.
 */

#include "common.h"
#include "rtw.h"
#include "rtw8822bu.h"

/* also used by the settings window, with its own stack library base */
BOOL rtw_cfg_read_prefs(struct Library *ps, const char *devid, struct RtwCfg *c)
{
    APTR pic;
    struct RtwCfg *chunk;
    BOOL found = FALSE;

    memset(c, 0, sizeof(*c));
    c->rc_ChunkID = AROS_LONG2BE(RTW_CFG_ID);
    c->rc_Length = AROS_LONG2BE(sizeof(*c) - 8);
    c->rc_Version = RTW_CFG_VERSION;
    c->rc_Flags = RTWCF_EXTERNAL | RTWCF_AUTOCONNECT;
    if(!devid || !devid[0])
        return FALSE;
    /* Forbid() as in cdceth.class; the stack library takes its config
       lock inside, so it is not airtight against a prefs reload */
    Forbid();
    if((pic = psdGetUsbDevCfg((STRPTR) rtw_libname, (STRPTR) devid, NULL)))
    {
        if((chunk = psdGetCfgChunk(pic, RTW_CFG_ID)))
        {
            ULONG len = AROS_LONG2BE(chunk->rc_Length);

            if(len > sizeof(*c) - 8)
                len = sizeof(*c) - 8;
            CopyMem(((UBYTE *) chunk) + 8, ((UBYTE *) c) + 8, len);
            memset(chunk, 0, len + 8);              /* holds the PMK */
            psdFreeVec(chunk);
            found = TRUE;
        }
    }
    Permit();
    if(c->rc_SsidLen > 32)
        c->rc_SsidLen = 0;
    return found;
}

#define ps u->ru_PsdBase

#define AUTO_MAX_DELAY  30          /* watchdog ticks: 60 s between attempts at most */

static BOOL cfg_read(struct RtwUnit *u, struct RtwCfg *c)
{
    return rtw_cfg_read_prefs(ps, u->ru_DevIDString, c);
}

BOOL rtw_cfg_save(struct RtwUnit *u, const struct RtwCfg *c)
{
    APTR pic;
    BOOL ok = FALSE;

    if(!u->ru_DevIDString[0])
        return FALSE;
    if(!(pic = psdGetUsbDevCfg((STRPTR) rtw_libname, u->ru_DevIDString, NULL)))
    {
        psdSetUsbDevCfg((STRPTR) rtw_libname, u->ru_DevIDString, NULL, NULL);
        pic = psdGetUsbDevCfg((STRPTR) rtw_libname, u->ru_DevIDString, NULL);
    }
    /* note: this writes all of the stack's prefs, so other unsaved prefs
       editor changes are saved too (cdceth.class does the same) */
    if(pic && psdAddCfgEntry(pic, (APTR) c))
    {
        /* the prefs change comes back as UCM_ConfigChangedEvent: with
           ru_Wm.wm_Cfg already equal to it, the reload does nothing */
        CopyMem((APTR) c, &u->ru_Wm.wm_Cfg, sizeof(*c));
        u->ru_Wm.wm_CfgFound = TRUE;
        ok = rtw_stack_save_prefs();
    }
    if(!ok)
        psdAddErrorMsg(RETURN_WARN, (STRPTR) rtw_libname, "Could not save the settings.");
    return ok;
}

static void auto_start(struct RtwUnit *u)
{
    u->ru_Wm.wm_AutoActive = TRUE;
    u->ru_Wm.wm_AutoHold = FALSE;
    u->ru_Wm.wm_AutoWait = 0;
    u->ru_Wm.wm_AutoDelay = 1;
}

static BOOL connected_to(struct RtwUnit *u, const char *ssid)
{
    return u->ru_Associated && !strcmp(u->ru_CurNet.ssid, ssid);
}

/* Point the connection manager at the stored network (if auto-connect) */
static void aim_at_cfg(struct RtwUnit *u, const struct RtwCfg *c)
{
    if(!(c->rc_Flags & RTWCF_AUTOCONNECT) || !c->rc_SsidLen)
        return;
    CopyMem((APTR) c->rc_Ssid, u->ru_Wm.wm_AutoSsid, c->rc_SsidLen);
    u->ru_Wm.wm_AutoSsid[c->rc_SsidLen] = 0;
    u->ru_Wm.wm_AutoHasBssid = (c->rc_Flags & RTWCF_BSSID) != 0;
    CopyMem((APTR) c->rc_Bssid, u->ru_Wm.wm_AutoBssid, 6);
    u->ru_Wm.wm_AutoUsePmk = (c->rc_Flags & RTWCF_PMK) != 0;
    CopyMem((APTR) c->rc_Pmk, u->ru_Wm.wm_AutoPmk, 32);
    auto_start(u);
    if(connected_to(u, u->ru_Wm.wm_AutoSsid))
        u->ru_Wm.wm_AutoWait = 1;                         /* already there: just keep it */
}

/* Read the prefs. At start-up, or when they changed, aim the connection
   manager at the stored network. */
void rtw_cfg_load(struct RtwUnit *u, BOOL startup)
{
    struct RtwCfg c;
    BOOL found, changed;

    if(startup)
    {
        u->ru_Wm.wm_AutoActive = FALSE;
        u->ru_Wm.wm_AutoHold = FALSE;
        u->ru_Wm.wm_CfgDirty = FALSE;
    }
    found = cfg_read(u, &c);
    changed = memcmp(((UBYTE *) &c) + 8, ((UBYTE *) &u->ru_Wm.wm_Cfg) + 8, sizeof(c) - 8) != 0;

    CopyMem(&c, &u->ru_Wm.wm_Cfg, sizeof(c));
    memset(&c, 0, sizeof(c));
    u->ru_Wm.wm_CfgFound = found;
    if(!startup && !changed)
        return;

    if(u->ru_Wm.wm_Cfg.rc_Flags & RTWCF_EXTERNAL)
    {
        if(u->ru_Wm.wm_AutoActive)
            RTW_DBG(
                           "External WirelessManager in charge, built-in manager off.");
        u->ru_Wm.wm_AutoActive = FALSE;
        return;
    }
    aim_at_cfg(u, &u->ru_Wm.wm_Cfg);
}

/* the prefs changed (UCM_ConfigChangedEvent, any task): rtw_cfg_poll()
   re-reads them on the unit task */
void rtw_cfg_changed(struct RtwUnit *u)
{
    u->ru_Wm.wm_CfgDirty = TRUE;
}

BOOL rtw_cfg_found(const struct RtwUnit *u)
{
    return u->ru_Wm.wm_CfgFound;
}

BOOL rtw_cfg_external(const struct RtwUnit *u)
{
    return (u->ru_Wm.wm_Cfg.rc_Flags & RTWCF_EXTERNAL) != 0;
}

/* channel the stored network was on, 0 if ssid is not the stored one */
UBYTE rtw_cfg_channel_hint(const struct RtwUnit *u, const char *ssid)
{
    const struct RtwCfg *c = &u->ru_Wm.wm_Cfg;
    ULONG sl = strlen(ssid);

    if(c->rc_Channel && c->rc_SsidLen == sl && !memcmp(c->rc_Ssid, ssid, sl))
        return c->rc_Channel;
    return 0;
}

/* every RTW_WATCHDOG_SECS */
void rtw_cfg_tick(struct RtwUnit *u)
{
    if(!u->ru_Wm.wm_AutoActive || u->ru_Wm.wm_AutoHold)
        return;
    if(u->ru_Associated)
    {
        if(u->ru_PortOpen)
            u->ru_Wm.wm_AutoDelay = 1;                    /* link fully up: retry at once next time */
        return;
    }
    if(u->ru_Wm.wm_AutoWait)
        u->ru_Wm.wm_AutoWait--;
}

/* From the unit task loop: join when the manager wants to. Blocks like
   S2_SETOPTIONS does. TRUE if an attempt was made. */
BOOL rtw_cfg_poll(struct RtwUnit *u)
{
    const UBYTE *bssid;
    LONG err;

    if(u->ru_Wm.wm_CfgDirty)
    {
        u->ru_Wm.wm_CfgDirty = FALSE;
        rtw_cfg_load(u, FALSE);
        return TRUE;
    }
    if(!u->ru_Wm.wm_AutoActive || u->ru_Wm.wm_AutoHold || u->ru_Wm.wm_AutoWait ||
       u->ru_Associated || !u->ru_ChipUp || !u->ru_RxRunning ||
       (u->ru_Wm.wm_Cfg.rc_Flags & RTWCF_EXTERNAL))
        return FALSE;

    if(u->ru_Wm.wm_AutoUsePmk)
    {
        /* the stored PMK stands in for the passphrase (wpa.c's cache) */
        CopyMem(u->ru_Wm.wm_AutoPmk, u->ru_Pmk, 32);
        strcpy((char *) u->ru_PmkSsid, u->ru_Wm.wm_AutoSsid);
        u->ru_PmkPass[0] = 0;
        memset(u->ru_Passphrase, 0, sizeof(u->ru_Passphrase));
        u->ru_PmkValid = TRUE;
    }
    u->ru_ExtSupp = FALSE;
    u->ru_ExtIeLen = 0;
    bssid = u->ru_Wm.wm_AutoHasBssid ? u->ru_Wm.wm_AutoBssid : NULL;

    RTW_DBG("Auto-connecting to '%s'...", (STRPTR) u->ru_Wm.wm_AutoSsid);
    u->ru_Stats.Reconfigurations++;
    err = rtw_sta_join(u, u->ru_Wm.wm_AutoSsid, bssid);

    /* next attempt (also after a link that drops before the handshake
       completes); rtw_cfg_tick() resets the delay once the port is open */
    u->ru_Wm.wm_AutoWait = u->ru_Wm.wm_AutoDelay;
    if(u->ru_Wm.wm_AutoDelay < AUTO_MAX_DELAY)
        u->ru_Wm.wm_AutoDelay = u->ru_Wm.wm_AutoDelay * 2 > AUTO_MAX_DELAY ? AUTO_MAX_DELAY : u->ru_Wm.wm_AutoDelay * 2;
    if(err)
        psdAddErrorMsg(RETURN_WARN, (STRPTR) rtw_libname, "Auto-connect to '%s' failed (%ld), next try in %ld s.",
                       (STRPTR) u->ru_Wm.wm_AutoSsid, err, (ULONG) u->ru_Wm.wm_AutoWait * RTW_WATCHDOG_SECS);
    return TRUE;
}

/* After a join asked for through S2_SETOPTIONS: in built-in mode, keep
   that network connected with the credentials it was joined with. */
void rtw_cfg_joined(struct RtwUnit *u, LONG err, const char *ssid, const UBYTE *bssid)
{
    if(u->ru_ExtSupp || (u->ru_Wm.wm_Cfg.rc_Flags & RTWCF_EXTERNAL))
    {
        u->ru_Wm.wm_AutoActive = FALSE;
        return;
    }
    if(err)
    {
        /* the join already dropped the old link: go back to the stored
           network (if auto-connect), not to nothing */
        u->ru_Wm.wm_AutoActive = FALSE;
        aim_at_cfg(u, &u->ru_Wm.wm_Cfg);
        if(u->ru_Wm.wm_AutoActive)
            u->ru_Wm.wm_AutoWait = 1;
        return;
    }
    strncpy(u->ru_Wm.wm_AutoSsid, ssid, 32);
    u->ru_Wm.wm_AutoSsid[32] = 0;
    u->ru_Wm.wm_AutoHasBssid = bssid != NULL;
    if(bssid)
        CopyMem((APTR) bssid, u->ru_Wm.wm_AutoBssid, 6);
    u->ru_Wm.wm_AutoUsePmk = FALSE;                       /* ru_Passphrase stays as given */
    auto_start(u);
    u->ru_Wm.wm_AutoWait = 1;
}

/* S2INFO_Disassociate: the user wants the link down */
void rtw_cfg_left(struct RtwUnit *u)
{
    u->ru_Wm.wm_AutoHold = TRUE;
}

/* RTWINFO_ExternalMgr */
LONG rtw_cfg_set_external(struct RtwUnit *u, BOOL external)
{
    struct RtwCfg c;

    CopyMem(&u->ru_Wm.wm_Cfg, &c, sizeof(c));
    if(external)
        c.rc_Flags |= RTWCF_EXTERNAL;
    else
        c.rc_Flags &= ~RTWCF_EXTERNAL;
    BOOL ok = rtw_cfg_save(u, &c);

    memset(&c, 0, sizeof(c));
    if(!ok)
        return RTW_EINVAL;
    if(external)
        u->ru_Wm.wm_AutoActive = FALSE;
    else if(!u->ru_Wm.wm_AutoActive)
        aim_at_cfg(u, &u->ru_Wm.wm_Cfg);
    psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname, "Use External WirelessManager: %s.",
                   external ? (STRPTR) "on" : (STRPTR) "off");
    return RTW_OK;
}

/* RTWINFO_SaveConfig: store the network just joined (built-in supplicant
   or open) as the start-up network, built-in mode on */
LONG rtw_cfg_save_current(struct RtwUnit *u, const UBYTE *bssid)
{
    struct RtwCfg c;
    const struct RtwNet *net = &u->ru_CurNet;

    if(!u->ru_Associated || u->ru_ExtSupp)
    {
        psdAddErrorMsg(RETURN_WARN, (STRPTR) rtw_libname,
                       "Nothing to save: not joined through the built-in supplicant.");
        return RTW_EINVAL;
    }
    if(u->ru_Wpa && !(u->ru_PmkValid && !strcmp((char *) u->ru_PmkSsid, net->ssid)))
        return RTW_EINVAL;

    CopyMem(&u->ru_Wm.wm_Cfg, &c, sizeof(c));
    c.rc_ChunkID = AROS_LONG2BE(RTW_CFG_ID);
    c.rc_Length = AROS_LONG2BE(sizeof(c) - 8);
    c.rc_Version = RTW_CFG_VERSION;
    c.rc_Flags = (c.rc_Flags & ~(RTWCF_EXTERNAL | RTWCF_BSSID | RTWCF_PMK)) | RTWCF_AUTOCONNECT;
    c.rc_SsidLen = net->ssid_len;
    memset(c.rc_Ssid, 0, sizeof(c.rc_Ssid));
    CopyMem((APTR) net->ssid, c.rc_Ssid, net->ssid_len);
    c.rc_Channel = net->channel;
    memset(c.rc_Bssid, 0, 6);
    if(bssid)
    {
        CopyMem((APTR) bssid, c.rc_Bssid, 6);
        c.rc_Flags |= RTWCF_BSSID;
    }
    memset(c.rc_Pmk, 0, 32);
    if(u->ru_Wpa)
    {
        CopyMem(u->ru_Pmk, c.rc_Pmk, 32);
        c.rc_Flags |= RTWCF_PMK;
    }
    if(!rtw_cfg_save(u, &c))
    {
        memset(&c, 0, sizeof(c));
        return RTW_EINVAL;
    }
    memset(&c, 0, sizeof(c));
    /* built-in mode is on now: keep this network up (rtw_cfg_joined ran
       before the save, while the external flag was still set) */
    rtw_cfg_joined(u, RTW_OK, net->ssid, bssid);
    psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname, "Saved '%s' as the start-up network.", (STRPTR) net->ssid);
    return RTW_OK;
}

/* Before a join through S2_SETOPTIONS with no passphrase set (none given
   now or earlier, or an empty one to clear it): the stored PMK of that
   network, if there is one, stands in for it */
void rtw_cfg_use_saved_key(struct RtwUnit *u, const char *ssid)
{
    const struct RtwCfg *c = &u->ru_Wm.wm_Cfg;
    ULONG n = strlen(ssid);

    if(u->ru_Passphrase[0] || !(c->rc_Flags & RTWCF_PMK) || c->rc_SsidLen != n || memcmp(c->rc_Ssid, ssid, n))
        return;
    CopyMem((APTR) c->rc_Pmk, u->ru_Pmk, 32);
    strcpy((char *) u->ru_PmkSsid, ssid);
    u->ru_PmkPass[0] = 0;
    memset(u->ru_Passphrase, 0, sizeof(u->ru_Passphrase));
    u->ru_PmkValid = TRUE;
}

/* RTWINFO_SaveSettings (the settings window's Save) */
LONG rtw_cfg_save_settings(struct RtwUnit *u, ULONG flags)
{
    struct RtwCfg c;
    const struct RtwNet *net = &u->ru_CurNet;

    CopyMem(&u->ru_Wm.wm_Cfg, &c, sizeof(c));
    c.rc_ChunkID = AROS_LONG2BE(RTW_CFG_ID);
    c.rc_Length = AROS_LONG2BE(sizeof(c) - 8);
    c.rc_Version = RTW_CFG_VERSION;
    c.rc_Flags &= ~(RTWCF_EXTERNAL | RTWCF_AUTOCONNECT);
    if(flags & RTWSS_EXTERNAL)
        c.rc_Flags |= RTWCF_EXTERNAL;
    if(flags & RTWSS_AUTOCONNECT)
        c.rc_Flags |= RTWCF_AUTOCONNECT;

    /* the network in use, if the built-in supplicant joined it (not in
       external mode: then whatever the external manager joined stays out) */
    if(!(flags & RTWSS_EXTERNAL) && u->ru_Associated && !u->ru_ExtSupp &&
       (!u->ru_Wpa || (u->ru_PmkValid && !strcmp((char *) u->ru_PmkSsid, net->ssid))))
    {
        c.rc_Flags &= ~(RTWCF_BSSID | RTWCF_PMK);
        c.rc_SsidLen = net->ssid_len;
        memset(c.rc_Ssid, 0, sizeof(c.rc_Ssid));
        CopyMem((APTR) net->ssid, c.rc_Ssid, net->ssid_len);
        c.rc_Channel = net->channel;
        memset(c.rc_Bssid, 0, 6);
        memset(c.rc_Pmk, 0, 32);
        if(u->ru_Wpa)
        {
            CopyMem(u->ru_Pmk, c.rc_Pmk, 32);
            c.rc_Flags |= RTWCF_PMK;
        }
    }
    if(!rtw_cfg_save(u, &c))
    {
        memset(&c, 0, sizeof(c));
        return RTW_EINVAL;
    }
    memset(&c, 0, sizeof(c));                       /* ru_Wm.wm_Cfg has it now */
    if(flags & RTWSS_EXTERNAL)
        u->ru_Wm.wm_AutoActive = FALSE;
    else if(!u->ru_Wm.wm_AutoActive)
        aim_at_cfg(u, &u->ru_Wm.wm_Cfg);                  /* built-in mode switched on */
    psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname, "Settings saved (external manager %s, auto-connect %s%s).",
                   (flags & RTWSS_EXTERNAL) ? (STRPTR) "on" : (STRPTR) "off",
                   (flags & RTWSS_AUTOCONNECT) ? (STRPTR) "on" : (STRPTR) "off",
                   u->ru_Wm.wm_Cfg.rc_SsidLen ? (STRPTR) ", network stored" : (STRPTR) "");
    return RTW_OK;
}
