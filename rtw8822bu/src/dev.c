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

#define ETH_MTU 1500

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
            /* no buffer management needed yet: we never copy packet data */
            ioreq->ios2_BufferManagement = NULL;
        }
        Permit();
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

    Forbid();
    if(unit && unit != (APTR) -1 && unit->unit_OpenCnt)
        unit->unit_OpenCnt--;
    Permit();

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
    Permit();

    /* adapter not present */
    ioreq->ios2_Req.io_Error = S2ERR_OUTOFSERVICE;
    ioreq->ios2_WireError = S2WERR_UNIT_DISCONNECTED;
    if(!(ioreq->ios2_Req.io_Flags & IOF_QUICK))
        ReplyMsg(&ioreq->ios2_Req.io_Message);
}

static LONG devAbortIO(register struct IOSana2Req *ioreq __asm("a1"),
                       register struct RtwDevBase *base __asm("a6"))
{
    struct RtwUnit *u = (struct RtwUnit *) ioreq->ios2_Req.io_Unit;
    struct Node *n;
    BOOL found = FALSE;

    Forbid();
    if(ioreq->ios2_Req.io_Message.mn_Node.ln_Type == NT_MESSAGE)
    {
        /* still queued on the unit port, or parked in the read list */
        for(n = u->ru_Unit.unit_MsgPort.mp_MsgList.lh_Head; n->ln_Succ; n = n->ln_Succ)
            if(n == &ioreq->ios2_Req.io_Message.mn_Node) { found = TRUE; break; }
        if(!found)
            for(n = u->ru_ReadList.lh_Head; n->ln_Succ; n = n->ln_Succ)
                if(n == &ioreq->ios2_Req.io_Message.mn_Node) { found = TRUE; break; }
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
        Forbid();
        RemDevice((struct Device *) db);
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
    S2_GETNETWORKS, S2_GETSIGNALQUALITY,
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

    if(!r || std->io_Length < sizeof(*r))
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

/* S2_GETNETWORKS: ios2_Data = memory pool, ios2_StatData = tags (S2INFO_SSID filter).
   Reply: ios2_StatData = array of tag lists (from the pool), ios2_DataLength = count. */
#define NET_TAGS 10
static BOOL cmd_get_networks(struct RtwUnit *u, struct IOSana2Req *io)
{
    APTR pool = io->ios2_Data;
    struct TagItem *ti, **lists = NULL, *t;
    const char *ssid = NULL;
    ULONG i;

    if(!pool)
    {
        set_err(io, S2ERR_BAD_ARGUMENT, S2WERR_NULL_POINTER);
        return TRUE;
    }
    for(ti = io->ios2_StatData; ti && ti->ti_Tag != TAG_DONE; ti++)
    {
        if(ti->ti_Tag == TAG_MORE) { ti = (struct TagItem *) ti->ti_Data; if(!ti) break; ti--; continue; }
        if(ti->ti_Tag == S2INFO_SSID) ssid = (const char *) ti->ti_Data;
    }

    if(rtw_scan(u, ssid))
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
        struct RtwNet *n = &u->ru_Nets[i];
        UBYTE *bssid, *ies;
        char *s;

        t = lists[i] = AllocPooled(pool, NET_TAGS * sizeof(struct TagItem));
        bssid = AllocPooled(pool, 6);
        s = AllocPooled(pool, 33);
        ies = AllocPooled(pool, 2 + n->ie_len);
        if(!t || !bssid || !s || !ies)
        {
            set_err(io, S2ERR_NO_RESOURCES, S2WERR_GENERIC_ERROR);
            return TRUE;
        }
        CopyMem(n->bssid, bssid, 6);
        CopyMem(n->ssid, s, n->ssid_len + 1);
        *(UWORD *) ies = n->ie_len;
        CopyMem(n->ies, ies + 2, n->ie_len);

        t->ti_Tag = S2INFO_BSSID;          t->ti_Data = (IPTR) bssid;         t++;
        t->ti_Tag = S2INFO_InfoElements;   t->ti_Data = (IPTR) ies;           t++;
        t->ti_Tag = S2INFO_Channel;        t->ti_Data = n->channel;           t++;
        t->ti_Tag = S2INFO_BeaconInterval; t->ti_Data = n->beacon_int;        t++;
        t->ti_Tag = S2INFO_Capabilities;   t->ti_Data = n->capab;             t++;
        t->ti_Tag = S2INFO_Signal;         t->ti_Data = (IPTR) (LONG) n->dbm; t++;
        t->ti_Tag = S2INFO_Noise;          t->ti_Data = (IPTR) (LONG) -95;    t++;
        t->ti_Tag = S2INFO_Band;           t->ti_Data = n->channel > 14 ? S2BAND_A : S2BAND_G; t++;
        t->ti_Tag = S2INFO_SSID;           t->ti_Data = (IPTR) s;             t++;
        t->ti_Tag = TAG_END;
    }
    io->ios2_StatData = lists;
    io->ios2_DataLength = u->ru_NumNets;
    return TRUE;
}

void rtw_dev_process(struct RtwUnit *u, struct IOSana2Req *io)
{
    BOOL reply = TRUE;

    io->ios2_Req.io_Error = 0;
    io->ios2_WireError = 0;

    switch(io->ios2_Req.io_Command)
    {
        case CMD_READ:
        case S2_READORPHAN:
            if(!u->ru_Online)
            {
                set_err(io, S2ERR_OUTOFSERVICE, S2WERR_UNIT_OFFLINE);
                break;
            }
            /* no data path yet: park until aborted/flushed */
            Forbid();
            AddTail(&u->ru_ReadList, &io->ios2_Req.io_Message.mn_Node);
            Permit();
            reply = FALSE;
            break;

        case CMD_WRITE:
        case S2_MULTICAST:
        case S2_BROADCAST:
            set_err(io, S2ERR_OUTOFSERVICE, S2WERR_UNIT_DISCONNECTED);
            break;

        case CMD_FLUSH:
            rtw_dev_abort_all(u, IOERR_ABORTED);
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
            CopyMem(io->ios2_SrcAddr, u->ru_CurAddr, 6);
            u->ru_Configured = TRUE;
            u->ru_Online = TRUE;
            break;

        case S2_ONLINE:
            if(!u->ru_Configured)
            {
                set_err(io, S2ERR_BAD_STATE, S2WERR_NOT_CONFIGURED);
                break;
            }
            u->ru_Online = TRUE;
            break;

        case S2_OFFLINE:
            u->ru_Online = FALSE;
            rtw_dev_abort_all(u, S2ERR_OUTOFSERVICE);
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
                memset(io->ios2_StatData, 0, sizeof(struct Sana2DeviceStats));
            break;

        case S2_ONEVENT:
            /* events not implemented yet */
            set_err(io, S2ERR_NOT_SUPPORTED, S2WERR_BAD_EVENT);
            break;

        case S2_GETNETWORKS:
            cmd_get_networks(u, io);
            break;

        case S2_GETSIGNALQUALITY:
            set_err(io, S2ERR_BAD_STATE, S2WERR_UNIT_DISCONNECTED);
            break;

        default:
            set_err(io, IOERR_NOCMD, S2WERR_GENERIC_ERROR);
            break;
    }

    if(reply)
        ReplyMsg(&io->ios2_Req.io_Message);
}

/* reply all parked reads */
void rtw_dev_abort_all(struct RtwUnit *u, BYTE error)
{
    struct IOSana2Req *io;

    Forbid();
    while((io = (struct IOSana2Req *) RemHead(&u->ru_ReadList)))
    {
        io->ios2_Req.io_Error = error;
        io->ios2_WireError = S2WERR_GENERIC_ERROR;
        ReplyMsg(&io->ios2_Req.io_Message);
    }
    Permit();
}
