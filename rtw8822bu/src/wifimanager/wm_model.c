#include "common.h"
#include "rtw.h"
#include "rtw8822bu.h"
#include "settings.h"
#include "wm_model.h"

#include <devices/sana2wireless.h>

struct WmModel
{
    struct Library    *psbase;
    struct RtwBase    *nh;
    ULONG              unit;
    char               devid[128];      /* adapter the window was opened for */
    const struct WmModelEvents *ev;
    void              *listener;

    struct MsgPort    *port;
    struct IOSana2Req *io_cmd, *io_info;
    BOOL               dev_open;
    UBYTE              cmd;             /* WM_CMD_* in flight on io_cmd */
    BOOL               info_busy;
    APTR               cmd_pool, info_pool;
    struct TagItem     cmd_tags[4], scan_tags[2];
    char               cmd_ssid[33], cmd_pass[64];

    BOOL               present;         /* the unit answers */
    BOOL               stale;           /* the unit now belongs to another adapter */
    BOOL               associated;
    char               cur_ssid[33];
    UBYTE              cur_bssid[6];
    UBYTE              cur_channel;
    BYTE               cur_dbm;

    struct RtwCfg      cfg;
    struct WmNetwork   nets[WM_MAX_NETS];
    ULONG              num_nets;
};

#define ps m->psbase

static ULONG tag_data(struct TagItem *t, Tag tag, ULONG def)
{
    struct TagItem *ti = rtw_find_tag(tag, t);
    return ti ? ti->ti_Data : def;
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
static void net_security(struct WmNetwork *n, const UBYTE *ies, ULONG len, ULONG capab)
{
    static const UBYTE wpa1_oui[4] = { 0x00, 0x50, 0xf2, 0x01 };
    const UBYTE *rsn = find_ie(ies, len, 48, NULL);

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
        if(psk && sae)      n->sec = WM_SEC_WPA2_WPA3;
        else if(psk)        n->sec = WM_SEC_WPA2_PSK;
        else if(sae)        n->sec = WM_SEC_WPA3_SAE;
        else if(eap)        n->sec = WM_SEC_WPA2_EAP;
        else                n->sec = WM_SEC_WPA2;
        n->supported = psk && ccmp && ccmp_group;
        if(psk && !(ccmp && ccmp_group))
            n->sec = WM_SEC_WPA2_TKIP;
    }
    else if(find_ie(ies, len, 221, wpa1_oui))
        n->sec = WM_SEC_WPA;
    else if(capab & 0x0010)
        n->sec = WM_SEC_WEP;
    else
    {
        n->sec = WM_SEC_OPEN;
        n->supported = TRUE;
    }
}

const struct WmNetwork *wm_model_find(const struct WmModel *m, const char *ssid)
{
    ULONG i;

    for(i = 0; i < m->num_nets; i++)
        if(!strcmp(m->nets[i].ssid, ssid))
            return &m->nets[i];
    return NULL;
}

/* S2_GETNETWORKS result: one entry per SSID (strongest BSS), strongest first */
static void take_networks(struct WmModel *m, struct TagItem **lists, ULONG count)
{
    ULONG i, j;

    m->num_nets = 0;
    for(i = 0; i < count; i++)
    {
        struct TagItem *t = lists[i];
        const char *ssid = (const char *) tag_data(t, S2INFO_SSID, 0);
        const UBYTE *ies = (const UBYTE *) tag_data(t, S2INFO_InfoElements, 0);
        LONG dbm = (LONG) tag_data(t, S2INFO_Signal, (ULONG) -100);
        struct WmNetwork *n;

        if(!ssid || !ssid[0])
            continue;                               /* hidden network */
        if((n = (struct WmNetwork *) wm_model_find(m, ssid)))
        {
            if(dbm <= n->dbm)
                continue;                           /* keep the strongest AP */
        } else {
            if(m->num_nets >= WM_MAX_NETS)
                continue;
            n = &m->nets[m->num_nets++];
            strncpy(n->ssid, ssid, 32);
            n->ssid[32] = 0;
        }
        n->dbm = dbm;
        n->channel = tag_data(t, S2INFO_Channel, 0);
        net_security(n, ies ? ies + 2 : (const UBYTE *) "", ies ? *(const UWORD *) ies : 0,
                     tag_data(t, S2INFO_Capabilities, 0));
    }
    /* insertion sort, at most WM_MAX_NETS */
    for(i = 1; i < m->num_nets; i++)
    {
        struct WmNetwork tmp = m->nets[i];

        for(j = i; j > 0 && m->nets[j - 1].dbm < tmp.dbm; j--)
            m->nets[j] = m->nets[j - 1];
        m->nets[j] = tmp;
    }
}

static WmResult join_result(const struct IOSana2Req *io)
{
    switch(io->ios2_WireError)
    {
        case S2WERR_AUTHENTICATION_FAILED: return WM_E_AUTH;
        case S2WERR_INVALID_OPTION:        return WM_E_UNSUPPORTED;
        case S2WERR_UNIT_OFFLINE:          return WM_E_NOT_READY;
    }
    if(io->ios2_Req.io_Error == S2ERR_BAD_ARGUMENT)
        return WM_E_NOT_FOUND;
    if(io->ios2_Req.io_Error == S2ERR_OUTOFSERVICE)
        return WM_E_ABSENT;
    return WM_E_FAILED;
}

static void cmd_done(struct WmModel *m)
{
    struct IOSana2Req *io = m->io_cmd;
    UBYTE cmd = m->cmd;
    WmResult r = WM_OK;

    m->cmd = WM_CMD_NONE;
    memset(m->cmd_pass, 0, sizeof(m->cmd_pass));
    switch(cmd)
    {
        case WM_CMD_CACHED:
        case WM_CMD_SCAN:
            if(!io->ios2_Req.io_Error)
                take_networks(m, io->ios2_StatData, io->ios2_DataLength);
            else
                r = io->ios2_Req.io_Error == S2ERR_OUTOFSERVICE ? WM_E_ABSENT : WM_E_BUSY;
            if(m->cmd_pool)
            {
                DeletePool(m->cmd_pool);
                m->cmd_pool = NULL;
            }
            break;

        case WM_CMD_CONNECT:
            if(io->ios2_Req.io_Error)
                r = join_result(io);
            break;

        case WM_CMD_SAVE:
            if(io->ios2_Req.io_Error)
                r = WM_E_FAILED;
            rtw_settings_read(ps, m->devid, &m->cfg);
            break;
    }
    m->ev->done(m->listener, cmd, r);
}

static void info_done(struct WmModel *m)
{
    struct IOSana2Req *io = m->io_info;

    m->info_busy = FALSE;
    /* units outlive bindings: another adapter may have taken this one */
    if(rtw_unit_taken(m->nh, m->unit, m->devid))
        m->stale = TRUE;
    m->present = !m->stale && io->ios2_Req.io_Error != S2ERR_OUTOFSERVICE;
    m->associated = m->present && !io->ios2_Req.io_Error && io->ios2_StatData;
    if(m->associated)       /* not associated: all-zero BSSID */
    {
        const UBYTE *b = (const UBYTE *) tag_data(io->ios2_StatData, S2INFO_BSSID, 0);

        m->associated = b && (b[0] | b[1] | b[2] | b[3] | b[4] | b[5]);
    }
    if(m->associated)
    {
        struct TagItem *t = io->ios2_StatData;
        const char *ssid = (const char *) tag_data(t, S2INFO_SSID, (ULONG) "");
        const UBYTE *bssid = (const UBYTE *) tag_data(t, S2INFO_BSSID, 0);

        strncpy(m->cur_ssid, ssid, 32);
        m->cur_ssid[32] = 0;
        if(bssid)
            CopyMem((APTR) bssid, m->cur_bssid, 6);
        m->cur_channel = tag_data(t, S2INFO_Channel, 0);
        m->cur_dbm = (LONG) tag_data(t, S2INFO_Signal, (ULONG) -100);
    }
    if(m->info_pool)
    {
        DeletePool(m->info_pool);
        m->info_pool = NULL;
    }
    m->ev->status(m->listener);
}

static BOOL send_cmd(struct WmModel *m, UBYTE cmd)
{
    struct IOSana2Req *io = m->io_cmd;

    if(!m->dev_open || m->stale || m->cmd != WM_CMD_NONE)
        return FALSE;
    io->ios2_Req.io_Error = 0;
    io->ios2_WireError = 0;
    if(cmd == WM_CMD_CACHED || cmd == WM_CMD_SCAN)
    {
        if(!(m->cmd_pool = CreatePool(MEMF_PUBLIC, 4096, 2048)))
            return FALSE;
        m->scan_tags[0].ti_Tag = cmd == WM_CMD_CACHED ? RTWINFO_NoScan : TAG_IGNORE;
        m->scan_tags[0].ti_Data = TRUE;
        m->scan_tags[1].ti_Tag = TAG_END;
        io->ios2_Req.io_Command = S2_GETNETWORKS;
        io->ios2_Data = m->cmd_pool;
        io->ios2_StatData = m->scan_tags;
        io->ios2_DataLength = 0;
    } else {
        io->ios2_Req.io_Command = S2_SETOPTIONS;
        io->ios2_Data = m->cmd_tags;
    }
    m->cmd = cmd;
    SendIO((struct IORequest *) io);
    return TRUE;
}

BOOL wm_model_scan(struct WmModel *m, BOOL cached)
{
    return send_cmd(m, cached ? WM_CMD_CACHED : WM_CMD_SCAN);
}

BOOL wm_model_connect(struct WmModel *m, const char *ssid, const char *pass)
{
    ULONG i = 0;

    if(m->cmd != WM_CMD_NONE)
        return FALSE;
    strncpy(m->cmd_ssid, ssid, 32);
    m->cmd_ssid[32] = 0;
    strncpy(m->cmd_pass, pass, sizeof(m->cmd_pass) - 1);
    m->cmd_tags[i].ti_Tag = S2INFO_SSID;       m->cmd_tags[i++].ti_Data = (IPTR) m->cmd_ssid;
    /* always given: an empty one clears an older passphrase, so the
       stored key of this network (if any) is used */
    m->cmd_tags[i].ti_Tag = S2INFO_Passphrase; m->cmd_tags[i++].ti_Data = (IPTR) m->cmd_pass;
    if(m->cmd_pass[0])
    {
        m->cmd_tags[i].ti_Tag = S2INFO_Encryption; m->cmd_tags[i++].ti_Data = S2ENC_CCMP;
    }
    m->cmd_tags[i].ti_Tag = TAG_END;
    if(send_cmd(m, WM_CMD_CONNECT))
        return TRUE;
    memset(m->cmd_pass, 0, sizeof(m->cmd_pass));
    return FALSE;
}

BOOL wm_model_disconnect(struct WmModel *m)
{
    if(m->cmd != WM_CMD_NONE)
        return FALSE;
    m->cmd_tags[0].ti_Tag = S2INFO_Disassociate; m->cmd_tags[0].ti_Data = TRUE;
    m->cmd_tags[1].ti_Tag = TAG_END;
    return send_cmd(m, WM_CMD_DISCONNECT);
}

BOOL wm_model_save(struct WmModel *m, BOOL external, BOOL autoconnect)
{
    ULONG flags = 0;

    if(m->cmd != WM_CMD_NONE)
        return FALSE;
    if(external)    flags |= RTWSS_EXTERNAL;
    if(autoconnect) flags |= RTWSS_AUTOCONNECT;
    m->cmd_tags[0].ti_Tag = RTWINFO_SaveSettings; m->cmd_tags[0].ti_Data = flags;
    m->cmd_tags[1].ti_Tag = TAG_END;
    return send_cmd(m, WM_CMD_SAVE);
}

void wm_model_query(struct WmModel *m)
{
    struct IOSana2Req *io = m->io_info;

    if(!m->dev_open || m->info_busy)
        return;
    if(!(m->info_pool = CreatePool(MEMF_PUBLIC, 1024, 512)))
        return;
    io->ios2_Req.io_Command = S2_GETNETWORKINFO;
    io->ios2_Req.io_Error = 0;
    io->ios2_Data = m->info_pool;
    io->ios2_StatData = NULL;
    m->info_busy = TRUE;
    SendIO((struct IORequest *) io);
}

ULONG wm_model_sigmask(const struct WmModel *m)
{
    return 1L << m->port->mp_SigBit;
}

void wm_model_handle(struct WmModel *m)
{
    struct Message *msg;

    while((msg = GetMsg(m->port)))
    {
        if(msg == &m->io_cmd->ios2_Req.io_Message)
            cmd_done(m);
        else if(msg == &m->io_info->ios2_Req.io_Message)
            info_done(m);
    }
}

UBYTE wm_model_cmd(const struct WmModel *m)        { return m->cmd; }
BOOL wm_model_present(const struct WmModel *m)     { return m->present; }
BOOL wm_model_stale(const struct WmModel *m)       { return m->stale; }
BOOL wm_model_associated(const struct WmModel *m)  { return m->associated; }

void wm_model_link(const struct WmModel *m, struct WmStatus *s)
{
    s->associated = m->associated;
    strcpy(s->ssid, m->cur_ssid);
    CopyMem((APTR) m->cur_bssid, s->bssid, 6);
    s->channel = m->cur_channel;
    s->dbm = m->cur_dbm;
}

const struct WmNetwork *wm_model_networks(const struct WmModel *m, ULONG *count)
{
    *count = m->num_nets;
    return m->nets;
}

BOOL wm_model_external(const struct WmModel *m)
{
    return (m->cfg.rc_Flags & RTWCF_EXTERNAL) != 0;
}

BOOL wm_model_autoconnect(const struct WmModel *m)
{
    return (m->cfg.rc_Flags & RTWCF_AUTOCONNECT) != 0;
}

void wm_model_saved_ssid(const struct WmModel *m, char *buf)
{
    CopyMem((APTR) m->cfg.rc_Ssid, buf, m->cfg.rc_SsidLen);
    buf[m->cfg.rc_SsidLen] = 0;
}

BOOL wm_model_key_saved(const struct WmModel *m, const char *ssid)
{
    return rtw_settings_has_key(&m->cfg, ssid);
}

struct WmModel *wm_model_create(struct Library *psbase, struct RtwBase *nh, ULONG unit, const char *devid,
                                const struct WmModelEvents *ev, void *listener)
{
    struct WmModel *m;

    if(!(m = AllocVec(sizeof(*m), MEMF_PUBLIC | MEMF_CLEAR)))
        return NULL;
    m->psbase = psbase;
    m->nh = nh;
    m->unit = unit;
    strncpy(m->devid, devid, sizeof(m->devid) - 1);
    m->ev = ev;
    m->listener = listener;
    rtw_settings_read(ps, m->devid, &m->cfg);

    if(!(m->port = CreateMsgPort()) ||
       !(m->io_cmd = (struct IOSana2Req *) CreateIORequest(m->port, sizeof(struct IOSana2Req))) ||
       !(m->io_info = (struct IOSana2Req *) CreateIORequest(m->port, sizeof(struct IOSana2Req))))
    {
        wm_model_delete(m);
        return NULL;
    }
    m->io_cmd->ios2_BufferManagement = NULL;
    if(!OpenDevice(RTW_DEVNAME, unit, (struct IORequest *) m->io_cmd, 0))
    {
        m->dev_open = TRUE;
        m->present = TRUE;
        m->io_info->ios2_Req.io_Device = m->io_cmd->ios2_Req.io_Device;
        m->io_info->ios2_Req.io_Unit = m->io_cmd->ios2_Req.io_Unit;
        m->io_info->ios2_BufferManagement = m->io_cmd->ios2_BufferManagement;
    } else {
        psdAddErrorMsg(RETURN_WARN, (STRPTR) rtw_libname,
                       "Settings window: %s unit %ld did not open (%ld).", (STRPTR) RTW_DEVNAME,
                       unit, (LONG) m->io_cmd->ios2_Req.io_Error);
    }
    return m;
}

void wm_model_delete(struct WmModel *m)
{
    if(!m)
        return;
    if(m->dev_open)
    {
        /* a scan or join can't be cut short: let it finish */
        if(m->cmd != WM_CMD_NONE)
            WaitIO((struct IORequest *) m->io_cmd);
        if(m->info_busy)
            WaitIO((struct IORequest *) m->io_info);
        CloseDevice((struct IORequest *) m->io_cmd);
    }
    if(m->cmd_pool)
        DeletePool(m->cmd_pool);
    if(m->info_pool)
        DeletePool(m->info_pool);
    if(m->io_info)
        DeleteIORequest((struct IORequest *) m->io_info);
    if(m->io_cmd)
        DeleteIORequest((struct IORequest *) m->io_cmd);
    if(m->port)
        DeleteMsgPort(m->port);
    memset(m, 0, sizeof(*m));           /* the stored PMK (cfg), the passphrase */
    FreeVec(m);
}
