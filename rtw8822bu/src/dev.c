/*
 * rtw8822bu.device - SANA-II device created by rtw8822bu.class.
 * Device vectors run in the caller's context and queue requests to the
 * unit task, which processes them in rtw_dev_process().
 * Wireless extensions follow Neil Cafferkey's sana2wireless.h.
 */

#include "common.h"
#include "rtw.h"
#include "reg.h"

#include <devices/newstyle.h>
#include <devices/sana2wireless.h>
#include "rtw8822bu.h"

/* amiga.lib (the SDK include path hides its prototype) */
extern ULONG CallHookPkt(struct Hook *hook, APTR object, APTR message);

#define ETH_MTU   1500
#define ETH_HLEN  14

/* ------------------------------------------------------------------ */
/* Device vectors                                                      */

static struct RtwDevBase *devInit(register struct RtwDevBase *base __asm("d0"),
                                  register BPTR seglist __asm("a0"),
                                  register struct ExecBase *sysbase __asm("a6"))
{
    base->db_Library.lib_Node.ln_Type = NT_DEVICE;
    base->db_Library.lib_Node.ln_Name = (char *) RTW_DEVNAME;
    base->db_Library.lib_Flags        = LIBF_SUMUSED | LIBF_CHANGED;
    base->db_Library.lib_Version      = VERSION_NUMBER;
    base->db_Library.lib_Revision     = REVISION_NUMBER;
    base->db_Library.lib_IdString     = (char *) VERSION_STRING;
    return base;
}

static void devOpen(register struct IOSana2Req *ioreq __asm("a1"),
                    register ULONG unitnum __asm("d0"),
                    register ULONG flags __asm("d1"),
                    register struct RtwDevBase *base __asm("a6"))
{
    struct RtwUnit *u, *found = NULL;

    base->db_Library.lib_OpenCnt++;
    base->db_Library.lib_Flags &= ~LIBF_DELEXP;

    ioreq->ios2_Req.io_Error = IOERR_OPENFAIL;
    if(ioreq->ios2_Req.io_Message.mn_Length &&
       ioreq->ios2_Req.io_Message.mn_Length < sizeof(struct IOSana2Req))
    {
        ioreq->ios2_Req.io_Error = IOERR_BADLENGTH;
    } else {
        Forbid();
        for(u = (struct RtwUnit *) base->db_ClsBase->rb_Units.lh_Head;
            u->ru_Unit.unit_MsgPort.mp_Node.ln_Succ;
            u = (struct RtwUnit *) u->ru_Unit.unit_MsgPort.mp_Node.ln_Succ)
        {
            if(u->ru_UnitNo == unitnum)
            {
                found = u;
                break;
            }
        }
        if(found)
        {
            found->ru_Unit.unit_OpenCnt++;
            ioreq->ios2_Req.io_Unit = &found->ru_Unit;
            ioreq->ios2_Req.io_Message.mn_Node.ln_Type = NT_REPLYMSG;
            ioreq->ios2_Req.io_Error = 0;
        }
        Permit();

        if(found)
        {
            /* buffer management tags; without them the opener can't read */
            struct TagItem *tags = (struct TagItem *) ioreq->ios2_BufferManagement, *ti;
            struct RtwBufMan *bm = NULL;

            if(tags && (bm = AllocVec(sizeof(*bm), MEMF_PUBLIC|MEMF_CLEAR)))
            {
                if((ti = rtw_find_tag(S2_CopyToBuff, tags)))   bm->bm_CopyToBuf = (APTR) ti->ti_Data;
                if((ti = rtw_find_tag(S2_CopyFromBuff, tags))) bm->bm_CopyFromBuf = (APTR) ti->ti_Data;
                if((ti = rtw_find_tag(S2_PacketFilter, tags))) bm->bm_PacketFilter = (struct Hook *) ti->ti_Data;
                NewList(&bm->bm_RxQueue);
                Forbid();
                AddTail(&found->ru_BufManList, &bm->bm_Node);
                Permit();
            }
            ioreq->ios2_BufferManagement = bm;
        }
    }

    if(ioreq->ios2_Req.io_Error)
    {
        ioreq->ios2_Req.io_Unit = (APTR) -1;
        ioreq->ios2_Req.io_Device = (APTR) -1;
        base->db_Library.lib_OpenCnt--;
    }
}

static BPTR devClose(register struct IOSana2Req *ioreq __asm("a1"),
                     register struct RtwDevBase *base __asm("a6"))
{
    struct Unit *unit = ioreq->ios2_Req.io_Unit;
    struct RtwBufMan *bm = ioreq->ios2_BufferManagement;
    struct IOSana2Req *io;

    Forbid();
    if(unit && unit != (APTR) -1 && unit->unit_OpenCnt)
        unit->unit_OpenCnt--;
    if(bm)
    {
        /* reads the opener left behind */
        while((io = (struct IOSana2Req *) RemHead(&bm->bm_RxQueue)))
        {
            io->ios2_Req.io_Error = IOERR_ABORTED;
            io->ios2_WireError = S2WERR_GENERIC_ERROR;
            ReplyMsg(&io->ios2_Req.io_Message);
        }
        Remove(&bm->bm_Node);
    }
    Permit();
    if(bm)
    {
        FreeVec(bm);
        ioreq->ios2_BufferManagement = NULL;
    }

    ioreq->ios2_Req.io_Unit = (APTR) -1;
    ioreq->ios2_Req.io_Device = (APTR) -1;
    base->db_Library.lib_OpenCnt--;
    return 0;
}

static BPTR devExpunge(register struct RtwDevBase *base __asm("a6"))
{
    /* the class owns the device and removes it in its own expunge */
    return 0;
}

static ULONG devReserved(void)
{
    return 0;
}

static void devBeginIO(register struct IOSana2Req *ioreq __asm("a1"),
                       register struct RtwDevBase *base __asm("a6"))
{
    struct RtwUnit *u = (struct RtwUnit *) ioreq->ios2_Req.io_Unit;

    ioreq->ios2_Req.io_Message.mn_Node.ln_Type = NT_MESSAGE;
    ioreq->ios2_Req.io_Error = 0;

    Forbid();
    if(u->ru_Task && u->ru_Unit.unit_MsgPort.mp_SigTask)
    {
        ioreq->ios2_Req.io_Flags &= ~IOF_QUICK;
        PutMsg(&u->ru_Unit.unit_MsgPort, &ioreq->ios2_Req.io_Message);
        Permit();
        return;
    }
    /* adapter not present (unplugged, or between release and rebind) */
    rtw_dev_absent(u, ioreq);
    Permit();
}

static BOOL in_list(struct List *l, struct IOSana2Req *io)
{
    struct Node *n;

    for(n = l->lh_Head; n->ln_Succ; n = n->ln_Succ)
        if(n == &io->ios2_Req.io_Message.mn_Node)
            return TRUE;
    return FALSE;
}

static LONG devAbortIO(register struct IOSana2Req *ioreq __asm("a1"),
                       register struct RtwDevBase *base __asm("a6"))
{
    struct RtwUnit *u = (struct RtwUnit *) ioreq->ios2_Req.io_Unit;
    struct RtwBufMan *bm;
    BOOL found = FALSE;

    Forbid();
    if(ioreq->ios2_Req.io_Message.mn_Node.ln_Type == NT_MESSAGE)
    {
        /* still queued on the unit port, or parked in a read list */
        found = in_list(&u->ru_Unit.unit_MsgPort.mp_MsgList, ioreq) ||
                in_list(&u->ru_OrphanList, ioreq) ||
                in_list(&u->ru_EventList, ioreq);
        for(bm = (struct RtwBufMan *) u->ru_BufManList.lh_Head;
            !found && bm->bm_Node.ln_Succ;
            bm = (struct RtwBufMan *) bm->bm_Node.ln_Succ)
            found = in_list(&bm->bm_RxQueue, ioreq);
        if(found)
        {
            Remove(&ioreq->ios2_Req.io_Message.mn_Node);
            ioreq->ios2_Req.io_Error = IOERR_ABORTED;
            ioreq->ios2_WireError = S2WERR_GENERIC_ERROR;
            ReplyMsg(&ioreq->ios2_Req.io_Message);
        }
    }
    Permit();
    return found ? 0 : -1;
}

static const APTR DevFuncTable[] =
{
    (APTR) devOpen,
    (APTR) devClose,
    (APTR) devExpunge,
    (APTR) devReserved,
    (APTR) devBeginIO,
    (APTR) devAbortIO,
    (APTR) -1
};

struct RtwDevBase *rtw_dev_create(struct RtwBase *nh)
{
    struct RtwDevBase *db;

    if((db = (struct RtwDevBase *) MakeLibrary((APTR) DevFuncTable, NULL, (APTR) devInit,
                                               sizeof(struct RtwDevBase), 0)))
    {
        db->db_ClsBase = nh;
        AddDevice((struct Device *) db);
    }
    return db;
}

void rtw_dev_remove(struct RtwBase *nh)
{
    struct RtwDevBase *db = nh->rb_DevBase;

    if(db)
    {
        /* RemDevice() only calls our Expunge vector, which leaves the node
           in place (the class owns the device). Unlink it ourselves, or
           exec's device list keeps a node in freed memory and the next
           OpenDevice() jumps into it. */
        Forbid();
        Remove(&db->db_Library.lib_Node);
        Permit();
        FreeMem((UBYTE *) db - db->db_Library.lib_NegSize,
                db->db_Library.lib_NegSize + db->db_Library.lib_PosSize);
        nh->rb_DevBase = NULL;
    }
}

/* ------------------------------------------------------------------ */
/* Request processing (unit task)                                      */

#define ps u->ru_PsdBase

static const UWORD supported_commands[] =
{
    CMD_READ, CMD_WRITE, CMD_FLUSH,
    S2_DEVICEQUERY, S2_GETSTATIONADDRESS, S2_CONFIGINTERFACE,
    S2_ADDMULTICASTADDRESS, S2_DELMULTICASTADDRESS, S2_MULTICAST, S2_BROADCAST,
    S2_TRACKTYPE, S2_UNTRACKTYPE, S2_GETGLOBALSTATS, S2_ONEVENT, S2_READORPHAN,
    S2_ONLINE, S2_OFFLINE, NSCMD_DEVICEQUERY,
    S2_ADDMULTICASTADDRESSES, S2_DELMULTICASTADDRESSES,
    S2_GETNETWORKS, S2_GETSIGNALQUALITY, S2_SETOPTIONS, S2_GETNETWORKINFO,
    S2_SETKEY, S2_GETCRYPTTYPES,
    0
};

static void set_err(struct IOSana2Req *io, BYTE err, ULONG wire)
{
    io->ios2_Req.io_Error = err;
    io->ios2_WireError = wire;
}

static BOOL cmd_device_query(struct RtwUnit *u, struct IOSana2Req *io)
{
    struct Sana2DeviceQuery *q = io->ios2_StatData;
    ULONG avail;

    if(!q)
    {
        set_err(io, S2ERR_BAD_ARGUMENT, S2WERR_NULL_POINTER);
        return TRUE;
    }
    avail = q->SizeAvailable;
    q->DevQueryFormat = 0;
    q->DeviceLevel = 0;
    if(avail >= offsetof(struct Sana2DeviceQuery, MTU) + sizeof(ULONG))
    {
        q->AddrFieldSize = 48;
        q->MTU = ETH_MTU;
    }
    if(avail >= offsetof(struct Sana2DeviceQuery, BPS) + sizeof(ULONG))
        q->BPS = 54000000;
    if(avail >= offsetof(struct Sana2DeviceQuery, HardwareType) + sizeof(ULONG))
        q->HardwareType = S2WireType_Ethernet;
    if(avail >= offsetof(struct Sana2DeviceQuery, RawMTU) + sizeof(ULONG))
        q->RawMTU = ETH_MTU + 14;
    q->SizeSupplied = avail < sizeof(*q) ? avail : sizeof(*q);
    return TRUE;
}

static BOOL cmd_ns_device_query(struct RtwUnit *u, struct IOSana2Req *io)
{
    struct IOStdReq *std = (struct IOStdReq *) io;
    struct NSDeviceQueryResult *r = std->io_Data;

    /* WirelessManager sets only io_Data, not io_Length (which overlays
       ios2_PacketType in an IOSana2Req): don't insist on it */
    if(!r)
    {
        set_err(io, IOERR_BADLENGTH, 0);
        return TRUE;
    }
    r->DevQueryFormat = 0;
    r->SizeAvailable = sizeof(*r);
    r->DeviceType = NSDEVTYPE_SANA2;
    r->DeviceSubType = 0;
    r->SupportedCommands = (UWORD *) supported_commands;
    std->io_Actual = sizeof(*r);
    return TRUE;
}

/* One network as a tag list allocated from the caller's pool
   (prism2-compatible tags incl. the raw IEs). NULL when out of memory. */
#define NET_TAGS 12
static struct TagItem *net_tags(APTR pool, const struct RtwNet *n, UWORD aid,
                                const UBYTE *wpa_ie)
{
    struct TagItem *list, *t;
    UBYTE *bssid, *ies;
    char *s;

    t = list = AllocPooled(pool, NET_TAGS * sizeof(struct TagItem));
    bssid = AllocPooled(pool, 6);
    s = AllocPooled(pool, 33);
    ies = AllocPooled(pool, 2 + n->ie_len);
    if(!t || !bssid || !s || !ies)
        return NULL;
    CopyMem((APTR) n->bssid, bssid, 6);
    CopyMem((APTR) n->ssid, s, n->ssid_len + 1);
    *(UWORD *) ies = n->ie_len;
    CopyMem((APTR) n->ies, ies + 2, n->ie_len);

    t->ti_Tag = S2INFO_BSSID;          t->ti_Data = (IPTR) bssid;         t++;
    t->ti_Tag = S2INFO_InfoElements;   t->ti_Data = (IPTR) ies;           t++;
    t->ti_Tag = S2INFO_Channel;        t->ti_Data = n->channel;           t++;
    t->ti_Tag = S2INFO_BeaconInterval; t->ti_Data = n->beacon_int;        t++;
    t->ti_Tag = S2INFO_Capabilities;   t->ti_Data = n->capab;             t++;
    t->ti_Tag = S2INFO_Signal;         t->ti_Data = (IPTR) (LONG) n->dbm; t++;
    t->ti_Tag = S2INFO_Noise;          t->ti_Data = (IPTR) (LONG) -95;    t++;
    t->ti_Tag = S2INFO_Band;           t->ti_Data = n->channel > 14 ? S2BAND_A : S2BAND_G; t++;
    t->ti_Tag = S2INFO_SSID;           t->ti_Data = (IPTR) s;             t++;
    if(aid)
    {
        t->ti_Tag = S2INFO_AssocID;    t->ti_Data = aid;                  t++;
    }
    if(wpa_ie)
    {
        /* RSN IE of our association request (WirelessManager reads it) */
        UBYTE *ie = AllocPooled(pool, wpa_ie[1] + 2);
        if(!ie)
            return NULL;
        CopyMem((APTR) wpa_ie, ie, wpa_ie[1] + 2);
        t->ti_Tag = S2INFO_WPAInfo;    t->ti_Data = (IPTR) ie;            t++;
    }
    t->ti_Tag = TAG_END;
    return list;
}

/* S2_GETNETWORKS: ios2_Data = memory pool, ios2_StatData = tags (S2INFO_SSID filter).
   Reply: ios2_StatData = array of tag lists (from the pool), ios2_DataLength = count. */
static BOOL cmd_get_networks(struct RtwUnit *u, struct IOSana2Req *io)
{
    APTR pool = io->ios2_Data;
    struct TagItem *ti, **lists = NULL;
    const char *ssid = NULL;
    ULONG i;

    if(!pool)
    {
        set_err(io, S2ERR_BAD_ARGUMENT, S2WERR_NULL_POINTER);
        return TRUE;
    }
    if((ti = rtw_find_tag(S2INFO_SSID, io->ios2_StatData)))
        ssid = (const char *) ti->ti_Data;

    /* RTWINFO_NoScan: the last results as they are (none before a scan) */
    ti = rtw_find_tag(RTWINFO_NoScan, io->ios2_StatData);
    if(!(ti && ti->ti_Data) && rtw_scan(u, ssid))
    {
        set_err(io, S2ERR_OUTOFSERVICE, S2WERR_UNIT_OFFLINE);
        return TRUE;
    }

    if(u->ru_NumNets && !(lists = AllocPooled(pool, u->ru_NumNets * sizeof(APTR))))
    {
        set_err(io, S2ERR_NO_RESOURCES, S2WERR_GENERIC_ERROR);
        return TRUE;
    }
    for(i = 0; i < u->ru_NumNets; i++)
    {
        if(!(lists[i] = net_tags(pool, &u->ru_Nets[i], 0, NULL)))
        {
            set_err(io, S2ERR_NO_RESOURCES, S2WERR_GENERIC_ERROR);
            return TRUE;
        }
    }
    io->ios2_StatData = lists;
    io->ios2_DataLength = u->ru_NumNets;
    return TRUE;
}

/* RTWINFO_RegAccess (RtwReg debug aid) */
static void reg_access(struct RtwUnit *u, struct RtwRegAccess *ra)
{
    ULONG i, addr = ra->ra_Addr & ~RTWRA_RF;

    if(ra->ra_Addr & RTWRA_RF)
    {
        UBYTE path = (addr >> 8) & 1;

        if(ra->ra_Mask)
            rtw_write_rf(u, path, addr & 0xff, ra->ra_Mask, ra->ra_Value);
        for(i = 0; ra->ra_Buf && i < ra->ra_Count; i++)
            ra->ra_Buf[i] = rtw_read_rf(u, path, (addr + i) & 0xff, RFREG_MASK);
    } else {
        if(ra->ra_Mask)
            rtw_write32_mask(u, addr, ra->ra_Mask, ra->ra_Value);
        for(i = 0; ra->ra_Buf && i < ra->ra_Count; i++)
            ra->ra_Buf[i] = rtw_read32(u, addr + i * 4);
    }
}

/* S2_SETOPTIONS: ios2_Data = tag list. S2INFO_SSID (+ optional S2INFO_BSSID)
   joins that network before the request is replied; S2INFO_Disassociate
   leaves. S2EVENT_CONNECT / S2EVENT_DISCONNECT report the outcome too. */
static void cmd_set_options(struct RtwUnit *u, struct IOSana2Req *io)
{
    struct TagItem *tags = io->ios2_Data, *ti;
    const UBYTE *bssid = NULL;
    LONG err;

    if((ti = rtw_find_tag(S2INFO_PortType, tags)) && ti->ti_Data != S2PORT_MANAGED)
    {
        set_err(io, S2ERR_NOT_SUPPORTED, S2WERR_INVALID_OPTION);
        return;
    }
    if((ti = rtw_find_tag(S2INFO_Encryption, tags)) &&
       ti->ti_Data != S2ENC_NONE && ti->ti_Data != S2ENC_CCMP)
    {
        set_err(io, S2ERR_NOT_SUPPORTED, S2WERR_INVALID_OPTION);
        return;
    }
    /* WPA2-PSK passphrase (8..63 characters), used by the next join */
    if((ti = rtw_find_tag(S2INFO_Passphrase, tags)))
    {
        const char *pw = (const char *) ti->ti_Data;
        ULONG n = pw ? strlen(pw) : 0;

        if(n && (n < 8 || n > 63))
        {
            set_err(io, S2ERR_BAD_ARGUMENT, S2WERR_INVALID_OPTION);
            return;
        }
        memset(u->ru_Passphrase, 0, sizeof(u->ru_Passphrase));
        if(n)
            CopyMem((APTR) pw, u->ru_Passphrase, n);
    }
    /* private: "Use External WirelessManager" in the prefs */
    if((ti = rtw_find_tag(RTWINFO_ExternalMgr, tags)) &&
       rtw_cfg_set_external(u, ti->ti_Data != 0))
    {
        set_err(io, S2ERR_SOFTWARE, S2WERR_GENERIC_ERROR);
        return;
    }
    if((ti = rtw_find_tag(RTWINFO_SaveSettings, tags)) &&
       rtw_cfg_save_settings(u, ti->ti_Data))
    {
        set_err(io, S2ERR_SOFTWARE, S2WERR_GENERIC_ERROR);
        return;
    }
    if((ti = rtw_find_tag(RTWINFO_RegAccess, tags)) && ti->ti_Data && u->ru_ChipUp)
        reg_access(u, (struct RtwRegAccess *) ti->ti_Data);
    if((ti = rtw_find_tag(RTWINFO_FixIgi, tags)))
    {
        u->ru_IgiFixed = (UBYTE) (ti->ti_Data & 0x7f);
        if(u->ru_IgiFixed && u->ru_ChipUp)
        {
            rtw_write32_mask(u, REG_RXIGI_A, 0x7f, u->ru_IgiFixed);
            rtw_write32_mask(u, REG_RXIGI_B, 0x7f, u->ru_IgiFixed);
        }
    }
    if((ti = rtw_find_tag(RTWINFO_HtLimit, tags)))
    {
        u->ru_HtLimit = (UBYTE) ti->ti_Data;
        psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname, "HT limits for the next join: 0x%02lx",
                       (ULONG) u->ru_HtLimit);
    }
    if((ti = rtw_find_tag(RTWINFO_TxRate, tags)))
    {
        u->ru_TxRate = ti->ti_Data > 27 ? RTWTR_AUTO : (UBYTE) ti->ti_Data;
        psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname, "TX data rate: %s %ld",
                       u->ru_TxRate == RTWTR_AUTO ? (STRPTR) "auto" : (STRPTR) "fixed desc rate",
                       (ULONG) u->ru_TxRate);
    }
    if((ti = rtw_find_tag(RTWINFO_Debug, tags)))
    {
        rtw_debug = ti->ti_Data != 0;
        psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname, "Debug log %s.",
                       rtw_debug ? (STRPTR) "on" : (STRPTR) "off");
    }
    if((ti = rtw_find_tag(RTWINFO_Quiet, tags)))
        rtw_quiet_start(u, ti->ti_Data >> 16, ti->ti_Data & 0xffff);
    if((ti = rtw_find_tag(RTWINFO_DoIqk, tags)) && ti->ti_Data && u->ru_ChipUp)
        rtw_do_iqk(u);
    if((ti = rtw_find_tag(RTWINFO_PhyMonitor, tags)) && u->ru_ChipUp)
    {
        UBYTE ch = (UBYTE) (ti->ti_Data >> 16);
        ULONG ticks = ((ti->ti_Data & 0xffff) + RTW_WATCHDOG_SECS - 1) / RTW_WATCHDOG_SECS;

        if(ch && !u->ru_Associated && !u->ru_Scanning)
        {
            rtw_set_channel(u, ch, RTW_CHANNEL_WIDTH_20);
            rtw_dig_reset(u);
        }
        rtw_rx_stats(u, FALSE);                         /* start from zero */
        u->ru_PhyLog = ticks > 255 ? 255 : (UBYTE) ticks;
        psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname, "PHY monitor: channel %ld, %ld s",
                       (ULONG) u->ru_Channel, (ULONG) u->ru_PhyLog * RTW_WATCHDOG_SECS);
    }
    if(rtw_find_tag(S2INFO_Disassociate, tags))
    {
        rtw_cfg_left(u);
        rtw_sta_leave(u, TRUE);
        u->ru_Stats.Reconfigurations++;
        return;
    }
    if(!(ti = rtw_find_tag(S2INFO_SSID, tags)))
        return;                                         /* nothing we act on */
    if(!ti->ti_Data)
    {
        set_err(io, S2ERR_BAD_ARGUMENT, S2WERR_NULL_POINTER);
        return;
    }
    {
        struct TagItem *bt = rtw_find_tag(S2INFO_BSSID, tags);
        if(bt && bt->ti_Data)
            bssid = (const UBYTE *) bt->ti_Data;
    }
    {
        /* An RSN IE without a passphrase: an external supplicant
           (WirelessManager) runs the handshake and sets the keys */
        struct TagItem *wt = rtw_find_tag(S2INFO_WPAInfo, tags);
        struct TagItem *pt = rtw_find_tag(S2INFO_Passphrase, tags);
        const UBYTE *ie = wt ? (const UBYTE *) wt->ti_Data : NULL;

        u->ru_ExtSupp = FALSE;
        u->ru_ExtIeLen = 0;
        if(ie && ie[1] + 2 <= sizeof(u->ru_ExtIe) && !(pt && pt->ti_Data))
        {
            CopyMem((APTR) ie, u->ru_ExtIe, ie[1] + 2);
            u->ru_ExtIeLen = ie[1] + 2;
            u->ru_ExtSupp = TRUE;
            if(!(u->ru_Cfg.rc_Flags & RTWCF_EXTERNAL))
                psdAddErrorMsg(RETURN_WARN, (STRPTR) rtw_libname,
                               "External supplicant while the built-in manager is active "
                               "(\"Use External WirelessManager\" is off).");
        }
    }

    /* no passphrase set: the stored PMK of this network, if any */
    if(!u->ru_ExtSupp)
        rtw_cfg_use_saved_key(u, (const char *) ti->ti_Data);
    u->ru_Stats.Reconfigurations++;
    err = rtw_sta_join(u, (const char *) ti->ti_Data, bssid);
    rtw_cfg_joined(u, err, (const char *) ti->ti_Data, bssid);
    if(!err && (ti = rtw_find_tag(RTWINFO_SaveConfig, tags)) && ti->ti_Data &&
       rtw_cfg_save_current(u, bssid))
    {
        set_err(io, S2ERR_SOFTWARE, S2WERR_GENERIC_ERROR);
        return;
    }
    switch(err)
    {
        case RTW_OK:
            break;
        case RTW_ENOENT:
            set_err(io, S2ERR_BAD_ARGUMENT, S2WERR_GENERIC_ERROR);
            break;
        case RTW_ENOTSUP:
            set_err(io, S2ERR_NOT_SUPPORTED, S2WERR_INVALID_OPTION);
            break;
        case RTW_EAUTH:
        case RTW_ETIMEOUT:
            set_err(io, S2ERR_OUTOFSERVICE, S2WERR_AUTHENTICATION_FAILED);
            break;
        default:
            set_err(io, S2ERR_OUTOFSERVICE, S2WERR_UNIT_OFFLINE);
            break;
    }
}

#define KNOWN_EVENTS (S2EVENT_ERROR | S2EVENT_TX | S2EVENT_RX | S2EVENT_ONLINE | \
                      S2EVENT_OFFLINE | S2EVENT_BUFF | S2EVENT_HARDWARE | S2EVENT_SOFTWARE | \
                      S2EVENT_CONNECT | S2EVENT_DISCONNECT)

/* S2_ONEVENT: ios2_WireError = wanted events. Replied at once only for the
   current online/offline state (like prism2), else parked. */
static BOOL cmd_on_event(struct RtwUnit *u, struct IOSana2Req *io, ULONG wanted)
{
    ULONG now;

    if(wanted & ~KNOWN_EVENTS)
    {
        set_err(io, S2ERR_NOT_SUPPORTED, S2WERR_BAD_EVENT);
        return TRUE;
    }
    now = (u->ru_Online ? S2EVENT_ONLINE : S2EVENT_OFFLINE) & wanted;
    io->ios2_WireError = wanted;
    if(now)
    {
        io->ios2_WireError = now;
        return TRUE;
    }
    Forbid();
    AddTail(&u->ru_EventList, &io->ios2_Req.io_Message.mn_Node);
    Permit();
    return FALSE;
}

/* A request while the adapter is not there; caller holds Forbid(). The unit
   is offline: S2_ONEVENT waits (S2EVENT_ONLINE comes when the adapter is
   back, rtwUnitTask), S2_OFFLINE keeps the unit offline after the rebind,
   everything else fails. Runs in the caller's task (BeginIO) or the
   exiting unit task. */
void rtw_dev_absent(struct RtwUnit *u, struct IOSana2Req *io)
{
    ULONG wanted = io->ios2_WireError;

    io->ios2_Req.io_Error = 0;
    io->ios2_WireError = 0;
    switch(io->ios2_Req.io_Command)
    {
        case S2_ONEVENT:
            if(wanted & ~KNOWN_EVENTS)
            {
                set_err(io, S2ERR_NOT_SUPPORTED, S2WERR_BAD_EVENT);
                break;
            }
            if(wanted & S2EVENT_OFFLINE)
            {
                io->ios2_WireError = S2EVENT_OFFLINE;
                break;
            }
            io->ios2_WireError = wanted;
            io->ios2_Req.io_Flags &= ~IOF_QUICK;
            AddTail(&u->ru_EventList, &io->ios2_Req.io_Message.mn_Node);
            return;
        case S2_OFFLINE:
            u->ru_WasOnline = FALSE;
            break;
        case S2_ONLINE:                 /* as prism2 without its card */
            set_err(io, S2ERR_OUTOFSERVICE, S2WERR_RCVREL_HDW_ERR);
            break;
        case S2_DEVICEQUERY:            /* status from memory, no hardware access */
        case NSCMD_DEVICEQUERY:
        case S2_GETSTATIONADDRESS:
        case S2_GETGLOBALSTATS:
        case S2_GETCRYPTTYPES:
            io->ios2_WireError = wanted;
            io->ios2_Req.io_Flags &= ~IOF_QUICK;
            rtw_dev_process(u, io);     /* replies */
            return;
        default:
            set_err(io, S2ERR_OUTOFSERVICE, S2WERR_UNIT_OFFLINE);
            break;
    }
    if(!(io->ios2_Req.io_Flags & IOF_QUICK))
        ReplyMsg(&io->ios2_Req.io_Message);
}

/* reply every S2_ONEVENT request waiting for one of these events */
void rtw_dev_event(struct RtwUnit *u, ULONG events)
{
    struct IOSana2Req *io, *next;

    Forbid();
    for(io = (struct IOSana2Req *) u->ru_EventList.lh_Head;
        (next = (struct IOSana2Req *) io->ios2_Req.io_Message.mn_Node.ln_Succ);
        io = next)
    {
        if(io->ios2_WireError & events)
        {
            io->ios2_WireError &= events;
            Remove(&io->ios2_Req.io_Message.mn_Node);
            ReplyMsg(&io->ios2_Req.io_Message);
        }
    }
    Permit();
}

static void cmd_write(struct RtwUnit *u, struct IOSana2Req *io);

void rtw_dev_process(struct RtwUnit *u, struct IOSana2Req *io)
{
    BOOL reply = TRUE;
    /* ios2_WireError is an input for S2_ONEVENT (event mask) and
       S2_SETKEY (key index): keep it before clearing the result fields */
    ULONG wire_in = io->ios2_WireError;

    io->ios2_Req.io_Error = 0;
    io->ios2_WireError = 0;

    switch(io->ios2_Req.io_Command)
    {
        case CMD_READ:
        case S2_READORPHAN:
        {
            struct RtwBufMan *bm = io->ios2_BufferManagement;

            if(!u->ru_Online)
            {
                set_err(io, S2ERR_OUTOFSERVICE, S2WERR_UNIT_OFFLINE);
                break;
            }
            if(!bm || !bm->bm_CopyToBuf)
            {
                set_err(io, S2ERR_BAD_ARGUMENT, S2WERR_NULL_POINTER);
                break;
            }
            /* parked until a matching frame arrives (rtw_rx_deliver) */
            Forbid();
            AddTail(io->ios2_Req.io_Command == CMD_READ ? &bm->bm_RxQueue : &u->ru_OrphanList,
                    &io->ios2_Req.io_Message.mn_Node);
            Permit();
            reply = FALSE;
            break;
        }

        case CMD_WRITE:
        case S2_MULTICAST:
        case S2_BROADCAST:
            {
                ULONG c0 = rtw_eclock(u);

                u->ru_TxBatchOK = TRUE;         /* may wait in a slot for more frames */
                cmd_write(u, io);
                u->ru_TxBatchOK = FALSE;
                u->ru_TxCmdT += rtw_eclock(u) - c0;
                u->ru_TxCmdN++;
            }
            break;

        case CMD_FLUSH:
            rtw_dev_abort_all(u, IOERR_ABORTED, TRUE);
            break;

        case S2_DEVICEQUERY:
            cmd_device_query(u, io);
            break;

        case NSCMD_DEVICEQUERY:
            cmd_ns_device_query(u, io);
            break;

        case S2_GETSTATIONADDRESS:
            memset(io->ios2_SrcAddr, 0, SANA2_MAX_ADDR_BYTES);
            memset(io->ios2_DstAddr, 0, SANA2_MAX_ADDR_BYTES);
            CopyMem(u->ru_CurAddr, io->ios2_SrcAddr, 6);
            CopyMem(u->ru_MacAddr, io->ios2_DstAddr, 6);
            break;

        case S2_CONFIGINTERFACE:
            if(u->ru_Configured)
            {
                set_err(io, S2ERR_BAD_STATE, S2WERR_IS_CONFIGURED);
                break;
            }
            /* an all-zero or group address means "use the factory one" */
            if((io->ios2_SrcAddr[0] & 1) ||
               !(io->ios2_SrcAddr[0] | io->ios2_SrcAddr[1] | io->ios2_SrcAddr[2] |
                 io->ios2_SrcAddr[3] | io->ios2_SrcAddr[4] | io->ios2_SrcAddr[5]))
                CopyMem(u->ru_MacAddr, u->ru_CurAddr, 6);
            else
                CopyMem(io->ios2_SrcAddr, u->ru_CurAddr, 6);
            if(u->ru_ChipUp)
                rtw_sta_set_addr(u);
            u->ru_Configured = TRUE;
            u->ru_Online = TRUE;
            rtw_dev_event(u, S2EVENT_ONLINE);
            break;

        case S2_ONLINE:
            if(!u->ru_Configured)
            {
                set_err(io, S2ERR_BAD_STATE, S2WERR_NOT_CONFIGURED);
                break;
            }
            if(!u->ru_Online)
            {
                u->ru_Online = TRUE;
                rtw_dev_event(u, S2EVENT_ONLINE);
            }
            break;

        case S2_OFFLINE:
            if(u->ru_Online)
            {
                u->ru_Online = FALSE;
                rtw_dev_abort_all(u, S2ERR_OUTOFSERVICE, FALSE);
                rtw_dev_event(u, S2EVENT_OFFLINE);
            }
            break;

        case S2_ADDMULTICASTADDRESS:
        case S2_DELMULTICASTADDRESS:
        case S2_ADDMULTICASTADDRESSES:
        case S2_DELMULTICASTADDRESSES:
        case S2_TRACKTYPE:
        case S2_UNTRACKTYPE:
            break;

        case S2_GETGLOBALSTATS:
            if(io->ios2_StatData)
                CopyMem(&u->ru_Stats, io->ios2_StatData, sizeof(struct Sana2DeviceStats));
            else
                set_err(io, S2ERR_BAD_ARGUMENT, S2WERR_NULL_POINTER);
            break;

        case S2_ONEVENT:
            reply = cmd_on_event(u, io, wire_in);
            break;

        case S2_SETOPTIONS:
            cmd_set_options(u, io);
            break;

        case S2_SETKEY:
            /* WirelessManager: ios2_WireError = key index (0 = pairwise),
               ios2_PacketType = S2ENC_*, ios2_Data/DataLength = key,
               ios2_StatData = receive sequence counter */
            switch(rtw_wpa_setkey(u, wire_in, io->ios2_PacketType,
                                  io->ios2_Data, io->ios2_DataLength, io->ios2_StatData))
            {
                case RTW_OK:
                    io->ios2_WireError = 0;
                    break;
                case RTW_ENOTSUP:
                    set_err(io, S2ERR_NOT_SUPPORTED, S2WERR_INVALID_OPTION);
                    break;
                default:
                    set_err(io, S2ERR_BAD_ARGUMENT, S2WERR_INVALID_OPTION);
                    break;
            }
            break;

        case S2_GETCRYPTTYPES:
        {
            /* ios2_Data = pool; reply: byte array of S2ENC_* in ios2_StatData */
            UBYTE *list = io->ios2_Data ? AllocPooled(io->ios2_Data, 2) : NULL;

            if(!list)
            {
                set_err(io, S2ERR_NO_RESOURCES, S2WERR_GENERIC_ERROR);
                break;
            }
            list[0] = S2ENC_NONE;
            list[1] = S2ENC_CCMP;
            io->ios2_StatData = list;
            io->ios2_DataLength = 2;
            break;
        }

        case S2_GETNETWORKINFO:
            /* as prism2: the current network, an all-zero BSSID (and no
               SSID) while not associated; an error only without the adapter */
            if(!io->ios2_Data)
                set_err(io, S2ERR_BAD_ARGUMENT, S2WERR_NULL_POINTER);
            else
            {
                static const struct RtwNet none;    /* zero BSSID, empty SSID */

                if(!(io->ios2_StatData = u->ru_Associated
                     ? net_tags(io->ios2_Data, &u->ru_CurNet, u->ru_Aid, u->ru_RsnIeLen ? u->ru_RsnIe : NULL)
                     : net_tags(io->ios2_Data, &none, 0, NULL)))
                    set_err(io, S2ERR_NO_RESOURCES, S2WERR_GENERIC_ERROR);
            }
            break;

        case S2_GETNETWORKS:
            cmd_get_networks(u, io);
            break;

        case S2_GETSIGNALQUALITY:
        {
            struct Sana2SignalQuality *q = io->ios2_StatData;

            if(!q)
                set_err(io, S2ERR_BAD_ARGUMENT, S2WERR_NULL_POINTER);
            else
            {
                /* as prism2: answered while not associated too (no signal) */
                q->SignalLevel = u->ru_Associated ? u->ru_CurNet.dbm : -100;
                q->NoiseLevel = -95;
            }
            break;
        }

        default:
            set_err(io, IOERR_NOCMD, S2WERR_GENERIC_ERROR);
            break;
    }

    if(reply)
        ReplyMsg(&io->ios2_Req.io_Message);
}

static void abort_list(struct List *l, BYTE error)
{
    struct IOSana2Req *io;

    while((io = (struct IOSana2Req *) RemHead(l)))
    {
        io->ios2_Req.io_Error = error;
        io->ios2_WireError = S2WERR_GENERIC_ERROR;
        ReplyMsg(&io->ios2_Req.io_Message);
    }
}

/* reply all parked reads (and event requests if 'events') */
void rtw_dev_abort_all(struct RtwUnit *u, BYTE error, BOOL events)
{
    struct RtwBufMan *bm;

    Forbid();
    for(bm = (struct RtwBufMan *) u->ru_BufManList.lh_Head; bm->bm_Node.ln_Succ;
        bm = (struct RtwBufMan *) bm->bm_Node.ln_Succ)
        abort_list(&bm->bm_RxQueue, error);
    abort_list(&u->ru_OrphanList, error);
    if(events)
        abort_list(&u->ru_EventList, error);
    Permit();
}

/* ------------------------------------------------------------------ */
/* Receive delivery                                                    */

/* SANA-II buffer management call: BOOL fn(to:a0, from:a1, n:d0) */
static BOOL call_copy(APTR fn, APTR to, APTR from, ULONG n)
{
    register APTR  a0 __asm("a0") = to;
    register APTR  a1 __asm("a1") = from;
    register ULONG d0 __asm("d0") = n;

    __asm volatile("jsr (%3)"
                   : "+r" (d0), "+r" (a0), "+r" (a1)
                   : "a" (fn)
                   : "d1", "cc", "memory");
    return d0 != 0;
}

/* Fill one read request from an Ethernet frame and reply it.
   FALSE if its packet filter rejected the frame (request stays queued). */
static BOOL read_ioreq(struct RtwUnit *u, struct IOSana2Req *io, UBYTE *eth, ULONG len, BOOL filter)
{
    struct RtwBufMan *bm = io->ios2_BufferManagement;
    UBYTE *data;
    ULONG dlen;

    if(io->ios2_Req.io_Flags & SANA2IOF_RAW)
    {
        /* raw readers expect the FCS length included (ShapeShifter);
           the 4 bytes after the frame are the 802.11 FCS, still in the buffer */
        data = eth;
        dlen = len + 4;
    } else {
        data = eth + ETH_HLEN;
        dlen = len - ETH_HLEN;
    }

    io->ios2_PacketType = ((ULONG) eth[12] << 8) | eth[13];
    memset(io->ios2_SrcAddr, 0, SANA2_MAX_ADDR_BYTES);
    memset(io->ios2_DstAddr, 0, SANA2_MAX_ADDR_BYTES);
    CopyMem(eth + 6, io->ios2_SrcAddr, 6);
    CopyMem(eth, io->ios2_DstAddr, 6);
    io->ios2_DataLength = dlen;

    if(filter && bm->bm_PacketFilter && !CallHookPkt(bm->bm_PacketFilter, io, data))
        return FALSE;

    io->ios2_Req.io_Flags &= ~(SANA2IOF_BCAST | SANA2IOF_MCAST);
    if(eth[0] & 1)
    {
        static const UBYTE bcast[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
        io->ios2_Req.io_Flags |= memcmp(eth, bcast, 6) ? SANA2IOF_MCAST : SANA2IOF_BCAST;
    }

    if(!call_copy(bm->bm_CopyToBuf, io->ios2_Data, data, dlen))
    {
        io->ios2_DataLength = 0;
        set_err(io, S2ERR_NO_RESOURCES, S2WERR_BUFF_ERROR);
    }
    Remove(&io->ios2_Req.io_Message.mn_Node);
    ReplyMsg(&io->ios2_Req.io_Message);
    return TRUE;
}

/* Offer an Ethernet frame (header + data) to every opener's first matching
   CMD_READ (SANA-II V2: every opener gets a copy), else to one orphan read. */
void rtw_rx_deliver(struct RtwUnit *u, UBYTE *eth, ULONG len)
{
    struct RtwBufMan *bm;
    struct IOSana2Req *io, *next;
    UWORD type = ((UWORD) eth[12] << 8) | eth[13];
    BOOL taken = FALSE;

    if(len < ETH_HLEN || !u->ru_Online)
        return;
    u->ru_Stats.PacketsReceived++;

    Forbid();
    for(bm = (struct RtwBufMan *) u->ru_BufManList.lh_Head; bm->bm_Node.ln_Succ;
        bm = (struct RtwBufMan *) bm->bm_Node.ln_Succ)
    {
        for(io = (struct IOSana2Req *) bm->bm_RxQueue.lh_Head;
            (next = (struct IOSana2Req *) io->ios2_Req.io_Message.mn_Node.ln_Succ);
            io = next)
        {
            /* 802.3 frames (length field) match any 802.3 type request */
            if(io->ios2_PacketType == type ||
               (type <= ETH_MTU && io->ios2_PacketType <= ETH_MTU))
            {
                if(read_ioreq(u, io, eth, len, TRUE))
                    taken = TRUE;
                break;
            }
        }
    }
    if(!taken && (io = (struct IOSana2Req *) u->ru_OrphanList.lh_Head)->ios2_Req.io_Message.mn_Node.ln_Succ)
    {
        read_ioreq(u, io, eth, len, FALSE);
        taken = TRUE;
    }
    Permit();

    if(!taken)
        u->ru_Stats.UnknownTypesReceived++;
}

/* ------------------------------------------------------------------ */
/* Transmit                                                            */

/* CMD_WRITE / S2_BROADCAST / S2_MULTICAST: the payload is copied straight
   into the USB buffer behind the 802.11 (+ SNAP) header (tx.c). */
static void cmd_write(struct RtwUnit *u, struct IOSana2Req *io)
{
    static const UBYTE bcast[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
    struct RtwBufMan *bm = io->ios2_BufferManagement;
    ULONG len = io->ios2_DataLength, plen;
    UBYTE da[6];
    UWORD type;

    if(!bm || !bm->bm_CopyFromBuf)
    {
        set_err(io, S2ERR_BAD_ARGUMENT, S2WERR_NULL_POINTER);
        return;
    }
    if(!u->ru_Online)
    {
        set_err(io, S2ERR_OUTOFSERVICE, S2WERR_UNIT_OFFLINE);
        return;
    }
    if(!u->ru_Associated)
    {
        set_err(io, S2ERR_OUTOFSERVICE, S2WERR_UNIT_DISCONNECTED);
        return;
    }

    if(io->ios2_Req.io_Flags & SANA2IOF_RAW)
    {
        /* a whole Ethernet frame: copy it so that an Ethernet II payload
           already sits where tx.c wants it, then take DA/type from it */
        UBYTE *base = rtw_tx_data_buf(u, ETH_MTU + 1) - ETH_HLEN;

        if(len < ETH_HLEN || len > ETH_MTU + ETH_HLEN)
        {
            set_err(io, S2ERR_MTU_EXCEEDED, S2WERR_GENERIC_ERROR);
            return;
        }
        if(!call_copy(bm->bm_CopyFromBuf, base, io->ios2_Data, len))
        {
            set_err(io, S2ERR_NO_RESOURCES, S2WERR_BUFF_ERROR);
            return;
        }
        CopyMem(base, da, 6);
        type = ((UWORD) base[12] << 8) | base[13];
        plen = len - ETH_HLEN;
        if(type <= ETH_MTU)                   /* 802.3: no SNAP, move down */
            memmove(rtw_tx_data_buf(u, type), base + ETH_HLEN, plen);
    } else {
        if(len > ETH_MTU)
        {
            set_err(io, S2ERR_MTU_EXCEEDED, S2WERR_GENERIC_ERROR);
            return;
        }
        type = io->ios2_PacketType;
        if(io->ios2_Req.io_Command == S2_BROADCAST)
            CopyMem((APTR) bcast, da, 6);
        else
            CopyMem(io->ios2_DstAddr, da, 6);
        if(io->ios2_Req.io_Command == S2_MULTICAST && !(da[0] & 1))
        {
            set_err(io, S2ERR_BAD_ADDRESS, S2WERR_BAD_MULTICAST);
            return;
        }
        if(!call_copy(bm->bm_CopyFromBuf, rtw_tx_data_buf(u, type), io->ios2_Data, len))
        {
            set_err(io, S2ERR_NO_RESOURCES, S2WERR_BUFF_ERROR);
            return;
        }
        plen = len;
    }

    /* until the keys are installed only EAPOL may go out (802.1X port) */
    if(!u->ru_PortOpen && type != 0x888e)
    {
        set_err(io, S2ERR_OUTOFSERVICE, S2WERR_UNIT_DISCONNECTED);
        return;
    }
    if(rtw_tx_data(u, da, type, plen))
    {
        set_err(io, S2ERR_TX_FAILURE, S2WERR_GENERIC_ERROR);
        rtw_dev_event(u, S2EVENT_ERROR | S2EVENT_TX);
    }
}
