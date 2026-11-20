/*
 * Settings window (the prefs editor's class "Settings" button): a small WiFi manager.
 *
 * Runs as its own process per adapter and talks to the unit only through
 * rtw8822bu.device (SANA-II plus the private tags in rtw8822bu.h), all
 * requests asynchronous, so the window stays responsive while the unit
 * scans or joins. Layout and task handling follow cdceth.class.
 */

#include "common.h"
#include "rtw.h"
#include "rtw8822bu.h"

#include <devices/sana2wireless.h>
#include <devices/timer.h>
#include <intuition/intuition.h>
#include <proto/intuition.h>
#include <clib/alib_protos.h>
#include "mui_glue.h"

struct IntuitionBase *IntuitionBase;

#define GUI_MAX_NETS RTW_MAX_NETS

/* MUI 3.8 (muimaster V19) has all we use; the toolchain's mui.h says 20 */
#define GUI_MUI_VMIN 19

/* one row of the network list (one per SSID, strongest BSS) */
struct GuiNet
{
    char  ssid[33];                 /* as broadcast: used to join */
    char  disp[33];                 /* control codes replaced: shown */
    char  sig[8];
    char  ch[8];
    char  sec[28];
    BYTE  dbm;
    UBYTE channel;
    BOOL  supported;
};

enum { CMD_NONE, CMD_CACHED, CMD_SCAN, CMD_CONNECT, CMD_DISCONNECT, CMD_SAVE };

enum
{
    ID_EXT = 1, ID_SCAN, ID_SELECT, ID_DOUBLE, ID_SSID, ID_SHOW,
    ID_CONNECT, ID_DISCONNECT, ID_SAVE
};

struct RtwGui
{
    struct RtwUnit    *u;
    struct Library    *ps;

    struct MsgPort    *port;
    struct IOSana2Req *io_cmd, *io_info;
    BOOL               dev_open;
    UBYTE              cmd;             /* CMD_* in flight on io_cmd */
    BOOL               info_busy;
    APTR               cmd_pool, info_pool;
    struct TagItem     cmd_tags[6], scan_tags[2];
    char               cmd_ssid[33], cmd_pass[64];

    struct MsgPort    *tport;
    struct timerequest *treq;
    BOOL               timer_open, timer_pending;
    char               devid[128];      /* adapter this window was opened for */
    BOOL               stale;           /* the unit now belongs to another adapter */
    UBYTE              dis[8];          /* last MUIA_Disabled per object (2 = unset) */

    /* state from the unit */
    BOOL               present;         /* the unit answers */
    BOOL               associated;
    char               cur_ssid[33];
    UBYTE              cur_bssid[6];
    ULONG              cur_channel;
    LONG               cur_dbm;
    struct RtwCfg      cfg;

    struct GuiNet      nets[GUI_MAX_NETS];
    ULONG              num_nets;
    BOOL               scanned;

    Object *app, *win;
    Object *ext_check, *dev_text, *status_text, *net_text, *gauge;
    Object *net_group, *list, *listview, *count_text, *scan_btn;
    Object *conn_group, *ssid_str, *enc_text, *pass_page, *pass_secret, *pass_plain, *saved_text, *show_btn, *auto_check;
    Object *connect_btn, *disconnect_btn, *save_btn, *quit_btn;
    struct Hook        disp_hook;

    char dev_buf[48], status_buf[96], net_buf[80], gauge_buf[40], count_buf[64], tmp_ssid[33];
};

#define ps g->ps

/* ------------------------------------------------------------------ */
/* helpers                                                             */

static LONG signal_pct(LONG dbm)
{
    LONG p = 2 * (dbm + 100);
    return p < 0 ? 0 : p > 100 ? 100 : p;
}

/* SSIDs are raw bytes from the air: no MUI text engine escapes (\33...)
   or other control codes may reach a Text, List or requester */
static void safe_str(char *dst, const char *src, ULONG size)
{
    ULONG i;

    for(i = 0; i + 1 < size && src[i]; i++)
    {
        UBYTE c = src[i];
        dst[i] = (c < 0x20 || (c >= 0x7f && c < 0xa0)) ? '?' : c;
    }
    dst[i] = 0;
}

static const UBYTE *find_ie(const UBYTE *ies, ULONG len, UBYTE id, const UBYTE *oui4)
{
    const UBYTE *p = ies, *end = ies + len;

    for(; p + 2 <= end && p + 2 + p[1] <= end; p += 2 + p[1])
        if(p[0] == id && (!oui4 || (p[1] >= 4 && !memcmp(p + 2, oui4, 4))))
            return p;
    return NULL;
}

/* security from the beacon IEs; supported = what the driver can join
   (open, or RSN with PSK and CCMP, like rtw_wpa_prepare) */
static void net_security(struct RtwGui *g, struct GuiNet *n, const UBYTE *ies, ULONG len, ULONG capab)
{
    static const UBYTE wpa1_oui[4] = { 0x00, 0x50, 0xf2, 0x01 };
    const UBYTE *rsn = find_ie(ies, len, 48, NULL);
    const char *s;

    n->supported = FALSE;
    if(rsn && rsn[1] >= 2 + 4)
    {
        const UBYTE *p = rsn + 2 + 2, *end = rsn + 2 + rsn[1];
        BOOL ccmp_group = p[3] == 4, ccmp = FALSE, psk = FALSE, sae = FALSE, eap = FALSE;
        UWORD i, cnt;

        p += 4;
        if(p + 2 <= end)
        {
            cnt = p[0] | (p[1] << 8);
            for(p += 2, i = 0; i < cnt && p + 4 <= end; i++, p += 4)
                if(p[3] == 4)
                    ccmp = TRUE;
        }
        if(p + 2 <= end)
        {
            cnt = p[0] | (p[1] << 8);
            for(p += 2, i = 0; i < cnt && p + 4 <= end; i++, p += 4)
            {
                if(p[3] == 2) psk = TRUE;
                else if(p[3] == 8) sae = TRUE;
                else if(p[3] == 1 || p[3] == 5) eap = TRUE;
            }
        }
        if(psk && sae)      s = "WPA2/WPA3";
        else if(psk)        s = "WPA2-PSK";
        else if(sae)        s = "WPA3-SAE";
        else if(eap)        s = "WPA2-Enterprise";
        else                s = "WPA2";
        n->supported = psk && ccmp && ccmp_group;
        if(psk && !(ccmp && ccmp_group))
            s = "WPA2-TKIP";
    }
    else if(find_ie(ies, len, 221, wpa1_oui))
        s = "WPA";
    else if(capab & 0x0010)
        s = "WEP";
    else
    {
        s = "Open";
        n->supported = TRUE;
    }
    if(n->supported)
        strcpy(n->sec, s);
    else
        psdSafeRawDoFmt(n->sec, sizeof(n->sec), "\33i%s (n/a)", (STRPTR) s);
}

static struct GuiNet *find_gui_net(struct RtwGui *g, const char *ssid)
{
    ULONG i;

    for(i = 0; i < g->num_nets; i++)
        if(!strcmp(g->nets[i].ssid, ssid))
            return &g->nets[i];
    return NULL;
}

static ULONG tag_data(struct TagItem *t, Tag tag, ULONG def)
{
    struct TagItem *ti = rtw_find_tag(tag, t);
    return ti ? ti->ti_Data : def;
}

/* list display hook: a2 = column strings, a1 = entry (NULL: title) */
static LONG disp_func(register struct Hook *h __asm("a0"),
                      register char **array __asm("a2"),
                      register struct GuiNet *n __asm("a1"))
{
    if(!n)
    {
        array[0] = "\33bSSID";
        array[1] = "\33bSignal";
        array[2] = "\33bCh";
        array[3] = "\33bSecurity";
    } else {
        array[0] = n->disp;
        array[1] = n->sig;
        array[2] = n->ch;
        array[3] = n->sec;
    }
    return 0;
}

static BOOL saved_key_for(struct RtwGui *g, const char *ssid)
{
    ULONG n = strlen(ssid);

    return (g->cfg.rc_Flags & RTWCF_PMK) && g->cfg.rc_SsidLen == n && n &&
           !memcmp(g->cfg.rc_Ssid, ssid, n);
}

static STRPTR get_str(Object *o)
{
    STRPTR s = NULL;
    get(o, MUIA_String_Contents, &s);
    return s ? s : (STRPTR) "";
}

static BOOL get_bool(Object *o)
{
    IPTR v = 0;
    get(o, MUIA_Selected, &v);
    return v != 0;
}

/* ------------------------------------------------------------------ */
/* window state                                                        */

/* MUIA_Disabled only on change: re-setting a group's state every second
   would re-enable its children for a moment */
static void set_disabled(struct RtwGui *g, UBYTE slot, Object *o, BOOL dis)
{
    if(g->dis[slot] != (UBYTE) dis)
    {
        g->dis[slot] = dis;
        set(o, MUIA_Disabled, dis);
    }
}

static void update_ui(struct RtwGui *g)
{
    BOOL ext = get_bool(g->ext_check);
    BOOL busy = g->cmd != CMD_NONE;

    if(g->stale)
        strcpy(g->status_buf, "\33iAnother adapter took this unit, reopen Settings");
    else if(!g->present)
        strcpy(g->status_buf, "\33iAdapter not present");
    else if(g->cmd == CMD_SCAN)
        strcpy(g->status_buf, "Scanning...");
    else if(g->cmd == CMD_CONNECT)
    {
        safe_str(g->tmp_ssid, g->cmd_ssid, sizeof(g->tmp_ssid));
        psdSafeRawDoFmt(g->status_buf, sizeof(g->status_buf), "Connecting to '%s'...", (STRPTR) g->tmp_ssid);
    }
    else if(g->associated)
    {
        safe_str(g->tmp_ssid, g->cur_ssid, sizeof(g->tmp_ssid));
        psdSafeRawDoFmt(g->status_buf, sizeof(g->status_buf), "Connected: %s", (STRPTR) g->tmp_ssid);
    }
    else
        strcpy(g->status_buf, "Not connected");
    set(g->status_text, MUIA_Text_Contents, (IPTR) g->status_buf);

    if(g->associated)
    {
        LONG pct = signal_pct(g->cur_dbm);

        psdSafeRawDoFmt(g->net_buf, sizeof(g->net_buf), "%02lx:%02lx:%02lx:%02lx:%02lx:%02lx, channel %ld (%s)",
                 (ULONG) g->cur_bssid[0], (ULONG) g->cur_bssid[1], (ULONG) g->cur_bssid[2],
                 (ULONG) g->cur_bssid[3], (ULONG) g->cur_bssid[4], (ULONG) g->cur_bssid[5],
                 g->cur_channel, g->cur_channel > 14 ? (STRPTR) "5 GHz" : (STRPTR) "2.4 GHz");
        psdSafeRawDoFmt(g->gauge_buf, sizeof(g->gauge_buf), "%ld%%%% (%ld dBm)", pct, g->cur_dbm);
        set(g->gauge, MUIA_Gauge_Current, pct);
    } else {
        strcpy(g->net_buf, "-");
        strcpy(g->gauge_buf, "-");
        set(g->gauge, MUIA_Gauge_Current, 0);
    }
    set(g->net_text, MUIA_Text_Contents, (IPTR) g->net_buf);
    set(g->gauge, MUIA_Gauge_InfoText, (IPTR) g->gauge_buf);

    /* "Use External WirelessManager" locks the built-in manager's part */
    if(g->dis[0] != (UBYTE) ext)
        g->dis[2] = 2;                  /* the group change touched the button too */
    set_disabled(g, 0, g->net_group, ext);
    set_disabled(g, 1, g->conn_group, ext);
    if(!ext)
        set_disabled(g, 2, g->scan_btn, busy || !g->present);
    set_disabled(g, 3, g->connect_btn, ext || busy || !g->present);
    set_disabled(g, 4, g->disconnect_btn, ext || busy || !g->associated);
    set_disabled(g, 5, g->save_btn, busy || !g->present);
}

static void update_selection(struct RtwGui *g)
{
    STRPTR ssid = get_str(g->ssid_str);
    struct GuiNet *n = find_gui_net(g, ssid);

    set(g->enc_text, MUIA_Text_Contents, (IPTR) (n ? n->sec : ssid[0] ? "\33iunknown (not in the list)" : "-"));
    set(g->saved_text, MUIA_ShowMe, saved_key_for(g, ssid));
}

static int cmp_net(const struct GuiNet *a, const struct GuiNet *b)
{
    return b->dbm - a->dbm;
}

static void fill_list(struct RtwGui *g, struct TagItem **lists, ULONG count)
{
    ULONG i, j, bands = 0;

    g->num_nets = 0;
    for(i = 0; i < count; i++)
    {
        struct TagItem *t = lists[i];
        const char *ssid = (const char *) tag_data(t, S2INFO_SSID, 0);
        const UBYTE *ies = (const UBYTE *) tag_data(t, S2INFO_InfoElements, 0);
        LONG dbm = (LONG) tag_data(t, S2INFO_Signal, (ULONG) -100);
        ULONG ch = tag_data(t, S2INFO_Channel, 0);
        struct GuiNet *n;

        if(!ssid || !ssid[0])
            continue;                               /* hidden network */
        if((n = find_gui_net(g, ssid)))
        {
            if(dbm <= n->dbm)
                continue;                           /* keep the strongest AP */
        } else {
            if(g->num_nets >= GUI_MAX_NETS)
                continue;
            n = &g->nets[g->num_nets++];
            strncpy(n->ssid, ssid, 32);
            n->ssid[32] = 0;
            safe_str(n->disp, n->ssid, sizeof(n->disp));
        }
        n->dbm = dbm;
        n->channel = ch;
        psdSafeRawDoFmt(n->sig, sizeof(n->sig), "%ld%%", signal_pct(dbm));
        psdSafeRawDoFmt(n->ch, sizeof(n->ch), "%ld", ch);
        net_security(g, n, ies ? ies + 2 : (const UBYTE *) "", ies ? *(const UWORD *) ies : 0,
                     tag_data(t, S2INFO_Capabilities, 0));
    }
    /* strongest first (insertion sort, at most RTW_MAX_NETS) */
    for(i = 1; i < g->num_nets; i++)
    {
        struct GuiNet tmp = g->nets[i];
        for(j = i; j > 0 && cmp_net(&g->nets[j - 1], &tmp) > 0; j--)
            g->nets[j] = g->nets[j - 1];
        g->nets[j] = tmp;
    }

    set(g->list, MUIA_List_Quiet, TRUE);
    DoMethod(g->list, MUIM_List_Clear);
    for(i = 0; i < g->num_nets; i++)
    {
        DoMethod(g->list, MUIM_List_InsertSingle, &g->nets[i], MUIV_List_Insert_Bottom);
        bands |= g->nets[i].channel > 14 ? 2 : 1;
    }
    set(g->list, MUIA_List_Quiet, FALSE);
    psdSafeRawDoFmt(g->count_buf, sizeof(g->count_buf), "%ld network%s found%s", g->num_nets,
                    g->num_nets == 1 ? (STRPTR) "" : (STRPTR) "s",
                    bands == 3 ? (STRPTR) " on 2.4/5 GHz" : bands == 2 ? (STRPTR) " on 5 GHz" :
                    bands == 1 ? (STRPTR) " on 2.4 GHz" : (STRPTR) "");
    set(g->count_text, MUIA_Text_Contents, (IPTR) g->count_buf);

    /* keep the connected network selected */
    for(i = 0; i < g->num_nets; i++)
        if(g->associated && !strcmp(g->nets[i].ssid, g->cur_ssid))
            set(g->list, MUIA_List_Active, i);
    update_selection(g);
}

/* ------------------------------------------------------------------ */
/* requests to the unit                                                */

static void send_cmd(struct RtwGui *g, UBYTE cmd)
{
    struct IOSana2Req *io = g->io_cmd;

    if(!g->dev_open || g->stale || g->cmd != CMD_NONE)
        return;
    io->ios2_Req.io_Error = 0;
    io->ios2_WireError = 0;
    switch(cmd)
    {
        case CMD_CACHED:
        case CMD_SCAN:
            if(!(g->cmd_pool = CreatePool(MEMF_PUBLIC, 4096, 2048)))
                return;
            g->scan_tags[0].ti_Tag = cmd == CMD_CACHED ? RTWINFO_NoScan : TAG_IGNORE;
            g->scan_tags[0].ti_Data = TRUE;
            g->scan_tags[1].ti_Tag = TAG_END;
            io->ios2_Req.io_Command = S2_GETNETWORKS;
            io->ios2_Data = g->cmd_pool;
            io->ios2_StatData = g->scan_tags;
            io->ios2_DataLength = 0;
            break;

        case CMD_CONNECT:
        case CMD_DISCONNECT:
        case CMD_SAVE:
            io->ios2_Req.io_Command = S2_SETOPTIONS;
            io->ios2_Data = g->cmd_tags;
            break;
    }
    g->cmd = cmd;
    SendIO((struct IORequest *) io);
    update_ui(g);
}

static void send_info(struct RtwGui *g)
{
    struct IOSana2Req *io = g->io_info;

    if(!g->dev_open || g->info_busy)
        return;
    if(!(g->info_pool = CreatePool(MEMF_PUBLIC, 1024, 512)))
        return;
    io->ios2_Req.io_Command = S2_GETNETWORKINFO;
    io->ios2_Req.io_Error = 0;
    io->ios2_Data = g->info_pool;
    io->ios2_StatData = NULL;
    g->info_busy = TRUE;
    SendIO((struct IORequest *) io);
}

static void info_done(struct RtwGui *g)
{
    struct IOSana2Req *io = g->io_info;

    g->info_busy = FALSE;
    /* units outlive bindings: another adapter may have taken this one */
    if(g->u->ru_DevIDString[0] && strcmp(g->u->ru_DevIDString, g->devid))
        g->stale = TRUE;
    g->present = !g->stale && io->ios2_Req.io_Error != S2ERR_OUTOFSERVICE;
    g->associated = g->present && !io->ios2_Req.io_Error && io->ios2_StatData;
    if(g->associated)       /* not associated: all-zero BSSID */
    {
        const UBYTE *b = (const UBYTE *) tag_data(io->ios2_StatData, S2INFO_BSSID, 0);

        g->associated = b && (b[0] | b[1] | b[2] | b[3] | b[4] | b[5]);
    }
    if(g->associated)
    {
        struct TagItem *t = io->ios2_StatData;
        const char *ssid = (const char *) tag_data(t, S2INFO_SSID, (ULONG) "");
        const UBYTE *bssid = (const UBYTE *) tag_data(t, S2INFO_BSSID, 0);

        strncpy(g->cur_ssid, ssid, 32);
        g->cur_ssid[32] = 0;
        if(bssid)
            CopyMem((APTR) bssid, g->cur_bssid, 6);
        g->cur_channel = tag_data(t, S2INFO_Channel, 0);
        g->cur_dbm = (LONG) tag_data(t, S2INFO_Signal, (ULONG) -100);
    }
    if(g->info_pool)
    {
        DeletePool(g->info_pool);
        g->info_pool = NULL;
    }
    update_ui(g);
}

static const char *join_error(struct IOSana2Req *io)
{
    switch(io->ios2_WireError)
    {
        case S2WERR_AUTHENTICATION_FAILED:
            return "The access point refused us or the WPA2 handshake failed.\nIs the passphrase right?";
        case S2WERR_INVALID_OPTION:
            return "This network's security is not supported.\nOpen and WPA2-PSK (CCMP) networks work.";
        case S2WERR_UNIT_OFFLINE:
            return "The adapter is not ready.";
    }
    if(io->ios2_Req.io_Error == S2ERR_BAD_ARGUMENT)
        return "The network was not found.";
    if(io->ios2_Req.io_Error == S2ERR_OUTOFSERVICE)
        return "The adapter is not present.";
    return "The join failed, see the " RTW_STACK_NAME " log.";
}

static void cmd_done(struct RtwGui *g)
{
    struct IOSana2Req *io = g->io_cmd;
    UBYTE cmd = g->cmd;

    g->cmd = CMD_NONE;
    memset(g->cmd_pass, 0, sizeof(g->cmd_pass));
    switch(cmd)
    {
        case CMD_CACHED:
        case CMD_SCAN:
            if(!io->ios2_Req.io_Error)
            {
                fill_list(g, io->ios2_StatData, io->ios2_DataLength);
                g->scanned = TRUE;
            }
            else if(cmd == CMD_SCAN)
                MUI_Request(g->app, g->win, 0, "rtw8822bu", "_OK", "Scan failed (%s).",
                            (IPTR) (io->ios2_Req.io_Error == S2ERR_OUTOFSERVICE ? "adapter not present" : "adapter busy"));
            if(g->cmd_pool)
            {
                DeletePool(g->cmd_pool);
                g->cmd_pool = NULL;
            }
            /* on opening (info came back first): scan right away when
               that costs no link */
            if(cmd == CMD_CACHED && g->present && !g->associated && !g->num_nets &&
               !get_bool(g->ext_check))
                send_cmd(g, CMD_SCAN);
            break;

        case CMD_CONNECT:
            if(io->ios2_Req.io_Error)
            {
                safe_str(g->tmp_ssid, g->cmd_ssid, sizeof(g->tmp_ssid));
                MUI_Request(g->app, g->win, 0, "rtw8822bu", "_OK", "Could not connect to '%s'.\n\n%s",
                            (IPTR) g->tmp_ssid, (IPTR) join_error(io));
            } else {
                /* joined: the passphrase is not needed on screen any more */
                set(g->pass_secret, MUIA_String_Contents, (IPTR) "");
                set(g->pass_plain, MUIA_String_Contents, (IPTR) "");
            }
            break;

        case CMD_SAVE:
            if(io->ios2_Req.io_Error)
                MUI_Request(g->app, g->win, 0, "rtw8822bu", "_OK", "%s",
                            (IPTR) "Could not save the settings.\nIs the adapter present?");
            rtw_cfg_read_prefs(ps, g->u->ru_DevIDString, &g->cfg);
            update_selection(g);
            break;
    }
    update_ui(g);
    send_info(g);
}

/* ------------------------------------------------------------------ */
/* buttons                                                             */

static void do_scan(struct RtwGui *g)
{
    safe_str(g->tmp_ssid, g->cur_ssid, sizeof(g->tmp_ssid));
    if(g->associated &&
       !MUI_Request(g->app, g->win, 0, "rtw8822bu", "_Scan|_Cancel",
                    "Scanning visits every channel and interrupts\nthe connection to '%s' for about 20 seconds.",
                    (IPTR) g->tmp_ssid))
        return;
    send_cmd(g, CMD_SCAN);
}

static void do_connect(struct RtwGui *g)
{
    STRPTR ssid = get_str(g->ssid_str);
    STRPTR pass = get_str(g->pass_secret);
    struct GuiNet *n;
    ULONG plen, i = 0;
    IPTR page = 0;

    get(g->pass_page, MUIA_Group_ActivePage, &page);
    if(page)
        pass = get_str(g->pass_plain);
    plen = strlen(pass);
    n = find_gui_net(g, ssid);
    safe_str(g->tmp_ssid, ssid, sizeof(g->tmp_ssid));

    if(!ssid[0])
    {
        MUI_Request(g->app, g->win, 0, "rtw8822bu", "_OK", "%s", (IPTR) "Choose a network or type its SSID.");
        return;
    }
    if(n && !n->supported)
    {
        MUI_Request(g->app, g->win, 0, "rtw8822bu", "_OK", "'%s' uses security this driver cannot do.\n"
                    "Open and WPA2-PSK (CCMP) networks work.", (IPTR) g->tmp_ssid);
        return;
    }
    if(plen && (plen < 8 || plen > 63))
    {
        MUI_Request(g->app, g->win, 0, "rtw8822bu", "_OK", "%s", (IPTR) "A WPA2 passphrase has 8 to 63 characters.");
        return;
    }
    if(n && strcmp(n->sec, "Open") && !plen && !saved_key_for(g, ssid))
    {
        MUI_Request(g->app, g->win, 0, "rtw8822bu", "_OK", "'%s' needs a passphrase.", (IPTR) g->tmp_ssid);
        set(g->win, MUIA_Window_ActiveObject, (IPTR) (page ? g->pass_plain : g->pass_secret));
        return;
    }

    strncpy(g->cmd_ssid, ssid, 32);
    g->cmd_ssid[32] = 0;
    strcpy(g->cmd_pass, pass);
    g->cmd_tags[i].ti_Tag = S2INFO_SSID;       g->cmd_tags[i++].ti_Data = (IPTR) g->cmd_ssid;
    /* always given: an empty one clears an older passphrase, so the
       stored key of this network (if any) is used */
    g->cmd_tags[i].ti_Tag = S2INFO_Passphrase; g->cmd_tags[i++].ti_Data = (IPTR) g->cmd_pass;
    if(plen)
    {
        g->cmd_tags[i].ti_Tag = S2INFO_Encryption; g->cmd_tags[i++].ti_Data = S2ENC_CCMP;
    }
    g->cmd_tags[i].ti_Tag = TAG_END;
    send_cmd(g, CMD_CONNECT);
}

static void do_disconnect(struct RtwGui *g)
{
    g->cmd_tags[0].ti_Tag = S2INFO_Disassociate; g->cmd_tags[0].ti_Data = TRUE;
    g->cmd_tags[1].ti_Tag = TAG_END;
    send_cmd(g, CMD_DISCONNECT);
}

static void do_save(struct RtwGui *g)
{
    ULONG flags = 0;

    if(get_bool(g->ext_check))  flags |= RTWSS_EXTERNAL;
    if(get_bool(g->auto_check)) flags |= RTWSS_AUTOCONNECT;
    g->cmd_tags[0].ti_Tag = RTWINFO_SaveSettings; g->cmd_tags[0].ti_Data = flags;
    g->cmd_tags[1].ti_Tag = TAG_END;
    send_cmd(g, CMD_SAVE);
}

static void do_show(struct RtwGui *g)
{
    BOOL show = get_bool(g->show_btn);

    /* MUIA_String_Secret is init-only: two strings in a page group */
    set(show ? g->pass_plain : g->pass_secret, MUIA_String_Contents,
        (IPTR) get_str(show ? g->pass_secret : g->pass_plain));
    set(g->pass_page, MUIA_Group_ActivePage, show ? 1 : 0);
}

/* ------------------------------------------------------------------ */
/* window                                                              */

static Object *button(const char *label)
{
    return MUI_MakeObject(MUIO_Button, (IPTR) label);
}

static Object *text_field(void)
{
    return TextObject, TextFrame, MUIA_Background, MUII_TextBack, MUIA_Text_Contents, (IPTR) "", End;
}

static BOOL build_window(struct RtwGui *g)
{
    static const char *list_format = "BAR W=60,BAR P=\33r W=10,BAR P=\33r W=8,W=22";
    BOOL ext = (g->cfg.rc_Flags & RTWCF_EXTERNAL) != 0;
    BOOL autoc = (g->cfg.rc_Flags & RTWCF_AUTOCONNECT) != 0;
    char *ssid0 = g->tmp_ssid;               /* MUI copies it */

    memset(ssid0, 0, sizeof(g->tmp_ssid));
    CopyMem(g->cfg.rc_Ssid, ssid0, g->cfg.rc_SsidLen);
    psdSafeRawDoFmt(g->dev_buf, sizeof(g->dev_buf), "%s (unit %ld)", (STRPTR) RTW_DEVNAME, g->u->ru_UnitNo);

    g->disp_hook.h_Entry = (HOOKFUNC) disp_func;

    g->app = ApplicationObject,
        MUIA_Application_Title,       (IPTR) "rtw8822bu",
        MUIA_Application_Version,     (IPTR) rtw_idstring,
        MUIA_Application_Description, (IPTR) "WiFi settings for " RTW_CLASS_NAME,
        MUIA_Application_Base,        (IPTR) "RTW8822BU",
        SubWindow, (IPTR) (g->win = WindowObject,
            MUIA_Window_ID,    MAKE_ID('R','T','W','G'),
            MUIA_Window_Title, (IPTR) "rtw8822bu WiFi Settings",
            WindowContents, (IPTR) VGroup,

                Child, (IPTR) ColGroup(2), GroupFrameT((IPTR) "Interface & Status"),
                    Child, (IPTR) HSpace(0),
                    Child, (IPTR) HGroup,
                        Child, (IPTR) (g->ext_check = MUI_MakeObject(MUIO_Checkmark, (IPTR) "_Use External WirelessManager")),
                        Child, (IPTR) MUI_MakeObject(MUIO_Label, (IPTR) "_Use External WirelessManager", MUIO_Label_SingleFrame),
                        Child, (IPTR) HSpace(0),
                        End,
                    Child, (IPTR) MUI_MakeObject(MUIO_Label, (IPTR) "Device:", MUIO_Label_DoubleFrame),
                    Child, (IPTR) (g->dev_text = text_field()),
                    Child, (IPTR) MUI_MakeObject(MUIO_Label, (IPTR) "Status:", MUIO_Label_DoubleFrame),
                    Child, (IPTR) (g->status_text = text_field()),
                    Child, (IPTR) MUI_MakeObject(MUIO_Label, (IPTR) "BSSID:", MUIO_Label_DoubleFrame),
                    Child, (IPTR) (g->net_text = text_field()),
                    Child, (IPTR) MUI_MakeObject(MUIO_Label, (IPTR) "Signal:", MUIO_Label_DoubleFrame),
                    Child, (IPTR) (g->gauge = GaugeObject, GaugeFrame,
                        MUIA_Gauge_Horiz, TRUE,
                        MUIA_Gauge_Max, 100,
                        MUIA_Gauge_InfoText, (IPTR) "-",
                        End),
                    End,

                Child, (IPTR) (g->net_group = VGroup, GroupFrameT((IPTR) "Available Networks"),
                    Child, (IPTR) (g->listview = ListviewObject,
                        MUIA_CycleChain, 1,
                        MUIA_Listview_List, (IPTR) (g->list = ListObject, InputListFrame,
                            MUIA_List_Format, (IPTR) list_format,
                            MUIA_List_Title, TRUE,
                            MUIA_List_DisplayHook, (IPTR) &g->disp_hook,
                            End),
                        End),
                    Child, (IPTR) HGroup,
                        /* sized for the longest text it shows (its width is fixed
                           from the contents at creation otherwise) */
                        Child, (IPTR) (g->count_text = TextObject,
                            MUIA_Text_Contents, (IPTR) "",
                            MUIA_FixWidthTxt, (IPTR) "48 networks found on 2.4/5 GHz",
                            End),
                        Child, (IPTR) (g->scan_btn = button("_Scan")),
                        End,
                    End),

                Child, (IPTR) (g->conn_group = ColGroup(2), GroupFrameT((IPTR) "Connection"),
                    Child, (IPTR) MUI_MakeObject(MUIO_Label, (IPTR) "SS_ID:", MUIO_Label_DoubleFrame),
                    Child, (IPTR) (g->ssid_str = StringObject, StringFrame,
                        MUIA_CycleChain, 1,
                        MUIA_ControlChar, 'i',
                        MUIA_String_MaxLen, 33,
                        MUIA_String_Contents, (IPTR) ssid0,
                        End),
                    Child, (IPTR) MUI_MakeObject(MUIO_Label, (IPTR) "Encryption:", MUIO_Label_DoubleFrame),
                    Child, (IPTR) (g->enc_text = text_field()),
                    Child, (IPTR) MUI_MakeObject(MUIO_Label, (IPTR) "_Passphrase:", MUIO_Label_DoubleFrame),
                    Child, (IPTR) HGroup,
                        Child, (IPTR) (g->pass_page = PageGroup,
                            Child, (IPTR) (g->pass_secret = StringObject, StringFrame,
                                MUIA_CycleChain, 1,
                                MUIA_ControlChar, 'p',
                                MUIA_String_MaxLen, 64,
                                MUIA_String_Secret, TRUE,
                                End),
                            Child, (IPTR) (g->pass_plain = StringObject, StringFrame,
                                MUIA_CycleChain, 1,
                                MUIA_String_MaxLen, 64,
                                End),
                            End),
                        Child, (IPTR) (g->saved_text = TextObject,
                            MUIA_Text_Contents, (IPTR) "\33i(saved)",
                            MUIA_Text_SetMax, TRUE,
                            MUIA_ShortHelp, (IPTR) "The stored key is used when the passphrase is empty.",
                            MUIA_ShowMe, FALSE,
                            End),
                        Child, (IPTR) (g->show_btn = TextObject, ButtonFrame,
                            MUIA_Background, MUII_ButtonBack,
                            MUIA_CycleChain, 1,
                            MUIA_InputMode, MUIV_InputMode_Toggle,
                            MUIA_Text_Contents, (IPTR) "\33cShow",
                            MUIA_Text_SetMax, TRUE,
                            End),
                        End,
                    Child, (IPTR) HSpace(0),
                    Child, (IPTR) HGroup,
                        Child, (IPTR) (g->auto_check = MUI_MakeObject(MUIO_Checkmark, (IPTR) "_Auto-connect on startup")),
                        Child, (IPTR) MUI_MakeObject(MUIO_Label, (IPTR) "_Auto-connect on startup", MUIO_Label_SingleFrame),
                        Child, (IPTR) HSpace(0),
                        End,
                    End),

                Child, (IPTR) HGroup,
                    MUIA_Group_SameSize, TRUE,
                    Child, (IPTR) (g->connect_btn = button("_Connect")),
                    Child, (IPTR) (g->disconnect_btn = button("_Disconnect")),
                    Child, (IPTR) (g->save_btn = button("Sa_ve")),
                    Child, (IPTR) (g->quit_btn = button("_Quit")),
                    End,
                End,
            End),
        End;

    if(!g->app)
    {
        psdAddErrorMsg(RETURN_FAIL, (STRPTR) rtw_libname, "Settings window: MUI could not create it.");
        return FALSE;
    }

    set(g->dev_text, MUIA_Text_Contents, (IPTR) g->dev_buf);
    set(g->ext_check, MUIA_Selected, ext);
    set(g->auto_check, MUIA_Selected, autoc);
    set(g->ssid_str, MUIA_ShortHelp, (IPTR) "Network name; pick one from the list or type it.");
    set(g->ext_check, MUIA_ShortHelp,
        (IPTR) "When set, the driver never connects on its own:\nWirelessManager (or another tool) is in charge.");
    set(g->auto_check, MUIA_ShortHelp, (IPTR) "Connect to the saved network when the adapter starts.");
    set(g->save_btn, MUIA_ShortHelp,
        (IPTR) "Store these settings. The network you are connected to\nthrough the built-in manager becomes the saved one.");
    set(g->connect_btn, MUIA_ShortHelp, (IPTR) "Connect now (until the adapter is unplugged).");

    DoMethod(g->win, MUIM_Notify, MUIA_Window_CloseRequest, TRUE,
             g->app, 2, MUIM_Application_ReturnID, MUIV_Application_ReturnID_Quit);
    DoMethod(g->quit_btn, MUIM_Notify, MUIA_Pressed, FALSE,
             g->app, 2, MUIM_Application_ReturnID, MUIV_Application_ReturnID_Quit);
    DoMethod(g->ext_check, MUIM_Notify, MUIA_Selected, MUIV_EveryTime,
             g->app, 2, MUIM_Application_ReturnID, ID_EXT);
    DoMethod(g->scan_btn, MUIM_Notify, MUIA_Pressed, FALSE,
             g->app, 2, MUIM_Application_ReturnID, ID_SCAN);
    DoMethod(g->list, MUIM_Notify, MUIA_List_Active, MUIV_EveryTime,
             g->app, 2, MUIM_Application_ReturnID, ID_SELECT);
    DoMethod(g->listview, MUIM_Notify, MUIA_Listview_DoubleClick, TRUE,
             g->app, 2, MUIM_Application_ReturnID, ID_DOUBLE);
    DoMethod(g->ssid_str, MUIM_Notify, MUIA_String_Contents, MUIV_EveryTime,
             g->app, 2, MUIM_Application_ReturnID, ID_SSID);
    DoMethod(g->show_btn, MUIM_Notify, MUIA_Selected, MUIV_EveryTime,
             g->app, 2, MUIM_Application_ReturnID, ID_SHOW);
    DoMethod(g->connect_btn, MUIM_Notify, MUIA_Pressed, FALSE,
             g->app, 2, MUIM_Application_ReturnID, ID_CONNECT);
    DoMethod(g->disconnect_btn, MUIM_Notify, MUIA_Pressed, FALSE,
             g->app, 2, MUIM_Application_ReturnID, ID_DISCONNECT);
    DoMethod(g->save_btn, MUIM_Notify, MUIA_Pressed, FALSE,
             g->app, 2, MUIM_Application_ReturnID, ID_SAVE);
    /* Return in a passphrase field connects */
    DoMethod(g->pass_secret, MUIM_Notify, MUIA_String_Acknowledge, MUIV_EveryTime,
             g->app, 2, MUIM_Application_ReturnID, ID_CONNECT);
    DoMethod(g->pass_plain, MUIM_Notify, MUIA_String_Acknowledge, MUIV_EveryTime,
             g->app, 2, MUIM_Application_ReturnID, ID_CONNECT);
    return TRUE;
}

/* ------------------------------------------------------------------ */
/* process                                                             */

static void timer_arm(struct RtwGui *g)
{
    g->treq->tr_node.io_Command = TR_ADDREQUEST;
    g->treq->tr_time.tv_secs = 1;
    g->treq->tr_time.tv_micro = 0;
    SendIO((struct IORequest *) g->treq);
    g->timer_pending = TRUE;
}

static void gui_run(struct RtwGui *g)
{
    ULONG sigs = 0, extra;
    BOOL quit = FALSE;
    IPTR open = 0;

    update_ui(g);
    update_selection(g);
    set(g->win, MUIA_Window_Open, TRUE);
    get(g->win, MUIA_Window_Open, &open);
    if(!open)
    {
        psdAddErrorMsg(RETURN_FAIL, (STRPTR) rtw_libname, "Settings window: could not open it.");
        return;
    }

    send_info(g);
    send_cmd(g, CMD_CACHED);
    if(g->timer_open)
        timer_arm(g);

    extra = SIGBREAKF_CTRL_C | SIGBREAKF_CTRL_F | (1L << g->port->mp_SigBit);
    if(g->timer_open)
        extra |= 1L << g->tport->mp_SigBit;

    while(!quit)
    {
        struct Message *m;
        LONG id = DoMethod(g->app, MUIM_Application_NewInput, &sigs);

        switch(id)
        {
            case MUIV_Application_ReturnID_Quit: quit = TRUE; break;
            case ID_EXT:        update_ui(g); break;
            case ID_SCAN:       do_scan(g); break;
            case ID_SELECT:
            {
                struct GuiNet *n = NULL;
                DoMethod(g->list, MUIM_List_GetEntry, MUIV_List_GetEntry_Active, &n);
                if(n)
                    set(g->ssid_str, MUIA_String_Contents, (IPTR) n->ssid);
                update_selection(g);
                break;
            }
            case ID_DOUBLE:
                if(g->cmd == CMD_NONE && !get_bool(g->ext_check))
                    do_connect(g);
                break;
            case ID_SSID:       update_selection(g); break;
            case ID_SHOW:       do_show(g); break;
            case ID_CONNECT:
                if(g->cmd == CMD_NONE && !get_bool(g->ext_check))
                    do_connect(g);
                break;
            case ID_DISCONNECT: do_disconnect(g); break;
            case ID_SAVE:       do_save(g); break;
        }
        if(quit)
            break;

        while((m = GetMsg(g->port)))
        {
            if(m == &g->io_cmd->ios2_Req.io_Message)
                cmd_done(g);
            else if(m == &g->io_info->ios2_Req.io_Message)
                info_done(g);
        }
        if(g->timer_open && GetMsg(g->tport))
        {
            g->timer_pending = FALSE;
            send_info(g);
            timer_arm(g);
        }
        if(sigs)
        {
            ULONG got = Wait(sigs | extra);

            if(got & SIGBREAKF_CTRL_C)
                break;
            if(got & SIGBREAKF_CTRL_F)
            {
                /* Settings pressed again: bring the window up */
                DoMethod(g->win, MUIM_Window_ToFront);
                set(g->win, MUIA_Window_Activate, TRUE);
            }
            sigs = got & ~extra;
        }
    }
    set(g->win, MUIA_Window_Open, FALSE);
}

static void gui_cleanup(struct RtwGui *g)
{
    if(g->app)
        MUI_DisposeObject(g->app);
    if(g->timer_open)
    {
        /* only a request that was sent may be aborted and waited for
           (the window may have failed to open before the first one) */
        if(g->timer_pending)
        {
            if(!CheckIO((struct IORequest *) g->treq))
                AbortIO((struct IORequest *) g->treq);
            WaitIO((struct IORequest *) g->treq);
        }
        CloseDevice((struct IORequest *) g->treq);
    }
    if(g->treq)
        DeleteIORequest((struct IORequest *) g->treq);
    if(g->tport)
        DeleteMsgPort(g->tport);
    if(g->dev_open)
    {
        /* a scan or join can't be cut short: let it finish (the window
           is already closed) */
        if(g->cmd != CMD_NONE)
            WaitIO((struct IORequest *) g->io_cmd);
        if(g->info_busy)
            WaitIO((struct IORequest *) g->io_info);
        CloseDevice((struct IORequest *) g->io_cmd);
    }
    if(g->cmd_pool)
        DeletePool(g->cmd_pool);
    if(g->info_pool)
        DeletePool(g->info_pool);
    if(g->io_info)
        DeleteIORequest((struct IORequest *) g->io_info);
    if(g->io_cmd)
        DeleteIORequest((struct IORequest *) g->io_cmd);
    if(g->port)
        DeleteMsgPort(g->port);
    memset(g->cmd_pass, 0, sizeof(g->cmd_pass));
}

#undef ps

static void rtwGuiTask(void)
{
    struct RtwUnit *u = (struct RtwUnit *) FindTask(NULL)->tc_UserData;
    struct RtwBase *nh = u->ru_Base;
    struct RtwGui *g;

    Forbid();
    nh->rb_Library.lib_OpenCnt++;
    Permit();

    if((g = AllocVec(sizeof(*g), MEMF_PUBLIC|MEMF_CLEAR)))
    {
        g->u = u;
        strncpy(g->devid, u->ru_DevIDString, sizeof(g->devid) - 1);
        memset(g->dis, 2, sizeof(g->dis));
        if((MUIMasterBase = OpenLibrary(MUIMASTER_NAME, GUI_MUI_VMIN)))
        {
            if((IntuitionBase = (struct IntuitionBase *) OpenLibrary("intuition.library", 39)))
            {
                if((g->ps = OpenLibrary(RTW_STACK_LIB, RTW_STACK_LIBVER)))
                {
                    rtw_cfg_read_prefs(g->ps, u->ru_DevIDString, &g->cfg);

                    if((g->port = CreateMsgPort()) &&
                       (g->io_cmd = (struct IOSana2Req *) CreateIORequest(g->port, sizeof(struct IOSana2Req))) &&
                       (g->io_info = (struct IOSana2Req *) CreateIORequest(g->port, sizeof(struct IOSana2Req))))
                    {
                        g->io_cmd->ios2_BufferManagement = NULL;
                        if(!OpenDevice(RTW_DEVNAME, u->ru_UnitNo, (struct IORequest *) g->io_cmd, 0))
                        {
                            g->dev_open = TRUE;
                            g->present = TRUE;
                            g->io_info->ios2_Req.io_Device = g->io_cmd->ios2_Req.io_Device;
                            g->io_info->ios2_Req.io_Unit = g->io_cmd->ios2_Req.io_Unit;
                            g->io_info->ios2_BufferManagement = g->io_cmd->ios2_BufferManagement;
                        } else {
                            struct Library *ps = g->ps;
                            psdAddErrorMsg(RETURN_WARN, (STRPTR) rtw_libname,
                                           "Settings window: %s unit %ld did not open (%ld).", (STRPTR) RTW_DEVNAME,
                                           u->ru_UnitNo, (LONG) g->io_cmd->ios2_Req.io_Error);
                        }
                        if((g->tport = CreateMsgPort()) &&
                           (g->treq = (struct timerequest *) CreateIORequest(g->tport, sizeof(struct timerequest))) &&
                           !OpenDevice("timer.device", UNIT_VBLANK, (struct IORequest *) g->treq, 0))
                            g->timer_open = TRUE;

                        if(build_window(g))
                            gui_run(g);
                    }
                    gui_cleanup(g);
                    CloseLibrary(g->ps);
                }
                CloseLibrary((struct Library *) IntuitionBase);
            }
            CloseLibrary(MUIMasterBase);
        } else {
            struct Library *ps = OpenLibrary(RTW_STACK_LIB, RTW_STACK_LIBVER);

            if(ps)
            {
                psdAddErrorMsg(RETURN_FAIL, (STRPTR) rtw_libname,
                               "Settings window needs muimaster.library V%ld.", (ULONG) GUI_MUI_VMIN);
                CloseLibrary(ps);
            }
        }
        memset(g, 0, sizeof(*g));       /* the stored PMK (g->cfg) */
        FreeVec(g);
    }

    Forbid();
    u->ru_Wm.wm_GUITask = NULL;
    nh->rb_Library.lib_OpenCnt--;
    /* exit in Forbid(): the class can't be expunged under our code */
}

BOOL rtw_gui_running(const struct RtwUnit *u)
{
    return u->ru_Wm.wm_GUITask != NULL;
}

/* UCM_OpenBindingCfgWindow / UCM_OpenCfgWindow */
BOOL rtw_gui_open(struct RtwBase *nh, struct RtwUnit *u)
{
    struct Library *ps;
    BOOL ok = FALSE;

    if(!u)
        return FALSE;
    Forbid();
    if(u->ru_Wm.wm_GUITask)
    {
        Signal(u->ru_Wm.wm_GUITask, SIGBREAKF_CTRL_F);
        Permit();
        return TRUE;
    }
    Permit();
    if(!(ps = OpenLibrary(RTW_STACK_LIB, RTW_STACK_LIBVER)))
        return FALSE;
    Forbid();
    if(!u->ru_Wm.wm_GUITask && (u->ru_Wm.wm_GUITask = psdSpawnSubTask(RTW_CLASS_NAME " GUI", rtwGuiTask, u)))
        ok = TRUE;
    Permit();
    CloseLibrary(ps);
    return ok;
}
