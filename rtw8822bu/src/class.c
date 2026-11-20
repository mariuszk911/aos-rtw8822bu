/*
 * USB class glue: library init, device binding, per-unit task.
 * Structure follows Chris Hodges' asixeth.class.
 */

#include "common.h"
#include "rtw.h"
#include "rtw8822bu.h"
#include "wifimanager/wifimanager.h"

#include <exec/execbase.h>
#include <devices/timer.h>
#include <proto/timer.h>
#include <proto/dos.h>
#include <dos/var.h>

const char rtw_libname[] = RTW_CLASS_NAME;
UBYTE rtw_debug;            /* RTW_DBG lines on (rtw.h) */

/* ENV:rtw8822bu.debug = 1/ON turns the debug log on for this unit start */
static void rtw_read_debug_env(void)
{
    struct Library *DOSBase;
    char v[8];

    if(!(DOSBase = OpenLibrary("dos.library", 37)))
        return;
    if(GetVar("rtw8822bu.debug", v, sizeof(v), GVF_GLOBAL_ONLY) > 0)
        rtw_debug = v[0] == '1' || v[0] == 'y' || v[0] == 'Y' ||
                    ((v[0] == 'o' || v[0] == 'O') && (v[1] == 'n' || v[1] == 'N'));
    CloseLibrary(DOSBase);
}

struct AutoBindData
{
    UWORD abd_VendID;
    UWORD abd_ProdID;
};

/* IDs from Linux rtw88/rtw8822bu.c */
static const struct AutoBindData ClassBinds[] =
{
    { 0x0bda, 0xb812 }, { 0x0bda, 0xb82c }, { 0x0bda, 0x2102 },
    { 0x7392, 0xb822 }, /* Edimax EW-7822ULC */
    { 0x7392, 0xc822 }, { 0x7392, 0xd822 }, { 0x7392, 0xe822 }, { 0x7392, 0xf822 },
    { 0x0bda, 0xb81a },
    { 0x0b05, 0x1841 }, { 0x0b05, 0x184c }, { 0x0b05, 0x19aa },
    { 0x0b05, 0x1870 }, { 0x0b05, 0x1874 },
    { 0x2001, 0x331e }, { 0x2001, 0x331c }, { 0x2001, 0x331f }, { 0x2001, 0x3322 },
    { 0x13b1, 0x0043 }, { 0x13b1, 0x0045 },
    { 0x2357, 0x012d }, { 0x2357, 0x0138 }, { 0x2357, 0x0115 },
    { 0x2357, 0x012e }, { 0x2357, 0x0116 }, { 0x2357, 0x0117 },
    { 0x0846, 0x9055 }, { 0x0e66, 0x0025 }, { 0x04ca, 0x8602 },
    { 0x20f4, 0x808a }, { 0x20f4, 0x805a }, { 0x056e, 0x4011 },
    { 0x2c4e, 0x0107 }, { 0x2c4e, 0x010a },
    { 0x0411, 0x03d1 }, { 0x0411, 0x03d0 },
    { 0, 0 }
};

/* ------------------------------------------------------------------ */
/* Library init                                                        */

BOOL rtw_lib_init(struct RtwBase *nh)
{
    BOOL taken;

    /* a copy of this class built for the other USB stack owns the device */
    Forbid();
    taken = FindName(&SysBase->DeviceList, RTW_DEVNAME) != NULL;
    Permit();
    if(taken)
        return FALSE;

    NewList(&nh->rb_Units);
    if(!(nh->rb_DevBase = rtw_dev_create(nh)))
        return FALSE;
    /* the class keeps the device open so it is not expunged under us */
    nh->rb_DevBase->db_Library.lib_OpenCnt++;
    return TRUE;
}

BOOL rtw_lib_expunge(struct RtwBase *nh)
{
    struct RtwUnit *u;

    /* refuse while the device is open by someone else or a unit task runs */
    if(nh->rb_DevBase && nh->rb_DevBase->db_Library.lib_OpenCnt > 1)
        return FALSE;
    for(u = (struct RtwUnit *) nh->rb_Units.lh_Head;
        u->ru_Unit.unit_MsgPort.mp_Node.ln_Succ;
        u = (struct RtwUnit *) u->ru_Unit.unit_MsgPort.mp_Node.ln_Succ)
        if(u->ru_Task || u->ru_GUITask)
            return FALSE;

    while((u = (struct RtwUnit *) RemHead(&nh->rb_Units)))
        FreeVec(u);
    rtw_dev_remove(nh);
    return TRUE;
}

/* ------------------------------------------------------------------ */
/* Tag helper (avoids needing utility.library)                         */

struct TagItem *rtw_find_tag(Tag tag, struct TagItem *ti)
{
    while(ti)
    {
        switch(ti->ti_Tag)
        {
            case TAG_DONE:   return NULL;
            case TAG_IGNORE: ti++; break;
            case TAG_MORE:   ti = (struct TagItem *) ti->ti_Data; break;
            case TAG_SKIP:   ti += ti->ti_Data + 1; break;
            default:
                if(ti->ti_Tag == tag)
                    return ti;
                ti++;
        }
    }
    return NULL;
}

/* ------------------------------------------------------------------ */
/* Unit task                                                           */

static void rtwSignalReady(struct RtwUnit *u)
{
    Forbid();
    if(u->ru_ReadySigTask)
        Signal(u->ru_ReadySigTask, 1L << u->ru_ReadySignal);
    Permit();
}

#define ps u->ru_PsdBase

/* len bytes, 64-byte aligned, of which the first dma bytes (what one USB
   transfer uses) lie within one 64 KB block (RTW_DMA_BOUNDARY); *mem gets
   the allocation to FreeVec(). cross (debug, RtwReg QUIET MOVE CROSS):
   put a boundary 8 KB into the buffer on purpose. */
UBYTE *rtw_dma_alloc(ULONG len, ULONG dma, APTR *mem, BOOL cross)
{
    ULONG size = len + (cross ? RTW_DMA_BOUNDARY + 8192 : dma) + RTW_DMA_ALIGN, b;

    if(!(*mem = AllocVec(size, MEMF_PUBLIC | MEMF_CLEAR)))
        return NULL;
    b = ((ULONG) *mem + RTW_DMA_ALIGN - 1) & ~(ULONG) (RTW_DMA_ALIGN - 1);
    if(cross)
        b = ((b + 8192 + RTW_DMA_BOUNDARY - 1) & ~(ULONG) (RTW_DMA_BOUNDARY - 1)) - 8192;
    else if((b ^ (b + dma - 1)) & ~(ULONG) (RTW_DMA_BOUNDARY - 1))
        b = (b + dma - 1) & ~(ULONG) (RTW_DMA_BOUNDARY - 1);     /* start at the boundary */
    return (UBYTE *) b;
}

/* Abort a pending transfer and take it back, but wait at most 2 s. On a
   removed or stuck device xhci.device 6.3 could leave an aborted transfer
   unanswered for good; waiting for it held the unit task, the stack behind
   it and Intuition behind the stack ("mouse moves, nothing can be clicked").
   FALSE: the transfer is abandoned, the caller must not free its pipe or
   buffer, and the reply port stays allocated (rtwUnitCleanup). */
BOOL rtw_pipe_abort(struct RtwUnit *u, struct PsdPipe *pp)
{
    UWORD t;

    psdAbortPipe(pp);
    for(t = 0; t < 200 && !psdCheckPipe(pp); t++)
        psdDelayMS(10);
    if(!psdCheckPipe(pp))
    {
        u->ru_PipesLost++;
        psdAddErrorMsg(RETURN_WARN, (STRPTR) rtw_libname,
                       "An aborted USB transfer did not come back in 2 s; left behind.");
        return FALSE;
    }
    psdWaitPipe(pp);                /* takes its message off the port */
    return TRUE;
}

static BOOL rtwUnitSetup(struct RtwUnit *u)
{
    if(!(u->ru_CtrlBuf = AllocVec(64, MEMF_PUBLIC|MEMF_CLEAR)))
        return FALSE;
    if(!(u->ru_TaskMsgPort = CreateMsgPort()))
        return FALSE;
    if(!(u->ru_EP0Pipe = psdAllocPipe(u->ru_Device, u->ru_TaskMsgPort, NULL)))
    {
        psdAddErrorMsg(RETURN_FAIL, (STRPTR) rtw_libname, "Could not allocate EP0 pipe.");
        return FALSE;
    }
    psdSetAttrs(PGA_PIPE, u->ru_EP0Pipe,
                PPA_NakTimeout, TRUE,
                PPA_NakTimeoutTime, 1000,
                TAG_END);

    if(!(u->ru_TxBuf = rtw_dma_alloc(RTW_TXBUF_SIZE, RTW_TXBUF_SIZE, &u->ru_TxMem, FALSE)))
        return FALSE;

    {
        struct PsdInterface *pif;
        struct PsdEndpoint *pep = NULL;

        if(!(pif = psdFindInterface(u->ru_Device, NULL, TAG_END)))
        {
            psdAddErrorMsg(RETURN_FAIL, (STRPTR) rtw_libname, "No interface?");
            return FALSE;
        }
        u->ru_NumOut = 0;
        while(u->ru_NumOut < 3 &&
              (pep = psdFindEndpoint(pif, pep,
                                     EA_IsIn, FALSE,
                                     EA_TransferType, USEAF_BULK,
                                     TAG_END)))
        {
            u->ru_EPOut[u->ru_NumOut] = pep;
            if(!(u->ru_EPOutPipe[u->ru_NumOut] = psdAllocPipe(u->ru_Device, u->ru_TaskMsgPort, pep)))
                return FALSE;
            psdSetAttrs(PGA_PIPE, u->ru_EPOutPipe[u->ru_NumOut],
                        PPA_NoZeroPktTerm, FALSE,
                        PPA_NakTimeout, TRUE,
                        PPA_NakTimeoutTime, 1000,
                        TAG_END);
            u->ru_NumOut++;
        }
        /* TX slots: pipes on the endpoint data frames use (queue TID 0) */
        {
            UWORD i = 0, ep = u->ru_NumOut > 2 ? 2 : 0;

            for(; RTW_TX_ASYNC && u->ru_NumOut && i < RTW_TX_SLOTS; i++)
            {
                struct RtwTxSlot *ts = &u->ru_TxSlot[i];

                if(!(ts->ts_Pipe = psdAllocPipe(u->ru_Device, u->ru_TaskMsgPort, u->ru_EPOut[ep])))
                    break;
                psdSetAttrs(PGA_PIPE, ts->ts_Pipe,
                            PPA_NoZeroPktTerm, FALSE,
                            PPA_NakTimeout, TRUE,
                            PPA_NakTimeoutTime, 1000,
                            TAG_END);
                if(!(ts->ts_Buf = rtw_dma_alloc(RTW_TXBUF_SIZE, RTW_TXBUF_SIZE, &ts->ts_Mem, FALSE)))
                {
                    psdFreePipe(ts->ts_Pipe);
                    ts->ts_Pipe = NULL;
                    break;
                }
            }
            if(i < RTW_TX_SLOTS && i)            /* all or nothing: no async TX */
                while(i--)
                {
                    psdFreePipe(u->ru_TxSlot[i].ts_Pipe);
                    FreeVec(u->ru_TxSlot[i].ts_Mem);
                    memset(&u->ru_TxSlot[i], 0, sizeof(u->ru_TxSlot[i]));
                }
        }
        if((u->ru_EPIn = psdFindEndpoint(pif, NULL,
                                         EA_IsIn, TRUE,
                                         EA_TransferType, USEAF_BULK,
                                         TAG_END)))
        {
            UWORD i;

            /* several pipes on the one bulk IN endpoint, each with a read
               that stays pending until data arrives (rtw88's RX URBs) */
            for(i = 0; i < RTW_RX_XFERS; i++)
            {
                if(!(u->ru_RxPipe[i] = psdAllocPipe(u->ru_Device, u->ru_TaskMsgPort, u->ru_EPIn)))
                    return FALSE;
                psdSetAttrs(PGA_PIPE, u->ru_RxPipe[i],
                            PPA_NakTimeout, FALSE,
                            PPA_AllowRuntPackets, TRUE,
                            TAG_END);
                /* on a 64-byte cache line: xhci.device (emu68) then DMAs
                   straight into it; up to 6.3 it copied every read into
                   an unaligned buffer through a bounce buffer, whole */
                if(!(u->ru_RxBuf[i] = rtw_dma_alloc(RTW_RXBUF_SIZE, RTW_RX_READ, &u->ru_RxMem[i], FALSE)))
                    return FALSE;
            }
        }
        if(!u->ru_NumOut)
        {
            psdAddErrorMsg(RETURN_FAIL, (STRPTR) rtw_libname, "No bulk OUT endpoint.");
            return FALSE;
        }
    }
    return TRUE;
}

static void rtwUnitCleanup(struct RtwUnit *u)
{
    UWORD i;

    for(i = 0; i < 3; i++)
    {
        if(u->ru_EPOutPipe[i]) { psdFreePipe(u->ru_EPOutPipe[i]); u->ru_EPOutPipe[i] = NULL; }
    }
    for(i = 0; i < RTW_TX_SLOTS; i++)
    {
        if(u->ru_TxSlot[i].ts_Pipe) { psdFreePipe(u->ru_TxSlot[i].ts_Pipe); u->ru_TxSlot[i].ts_Pipe = NULL; }
        if(u->ru_TxSlot[i].ts_Mem)  { FreeVec(u->ru_TxSlot[i].ts_Mem); u->ru_TxSlot[i].ts_Mem = NULL; }
        u->ru_TxSlot[i].ts_Buf = NULL;
        u->ru_TxSlot[i].ts_Pending = FALSE;
    }
    for(i = 0; i < RTW_RX_XFERS; i++)
    {
        if(u->ru_RxPipe[i])   { psdFreePipe(u->ru_RxPipe[i]); u->ru_RxPipe[i] = NULL; }
        if(u->ru_RxMem[i])    { FreeVec(u->ru_RxMem[i]); u->ru_RxMem[i] = NULL; }
        u->ru_RxBuf[i] = NULL;
        u->ru_RxPending[i] = FALSE;
    }
    for(i = 0; i < 8; i++)
        rtw_rx_reorder_stop(u, i, FALSE);
    if(u->ru_EP0Pipe)     { psdFreePipe(u->ru_EP0Pipe); u->ru_EP0Pipe = NULL; }
    if(u->ru_TaskMsgPort)
    {
        if(u->ru_PipesLost)
        {
            /* a transfer we gave up on may still be replied to it */
            Forbid();
            u->ru_TaskMsgPort->mp_Flags = PA_IGNORE;
            u->ru_TaskMsgPort->mp_SigTask = NULL;
            Permit();
        } else
            DeleteMsgPort(u->ru_TaskMsgPort);
        u->ru_TaskMsgPort = NULL;
    }
    if(u->ru_CtrlBuf)     { FreeVec(u->ru_CtrlBuf); u->ru_CtrlBuf = NULL; }
    if(u->ru_EfuseMap)    { FreeVec(u->ru_EfuseMap); u->ru_EfuseMap = NULL; }
    if(u->ru_TxMem)       { FreeVec(u->ru_TxMem); u->ru_TxMem = NULL; }
    u->ru_TxBuf = NULL;
    if(u->ru_Fw)          { FreeVec(u->ru_Fw); u->ru_Fw = NULL; }
    if(u->ru_Nets)        { FreeVec(u->ru_Nets); u->ru_Nets = NULL; }
}

struct Device *TimerBase;

/* E-clock low word (microsecond-ish timing of the send path) */
ULONG rtw_eclock(struct RtwUnit *u)
{
    struct EClockVal ev;

    if(!TimerBase)
        return 0;
    u->ru_EFreq = ReadEClock(&ev);
    return ev.ev_lo;
}

static void rtwUnitTask(void)
{
    struct RtwUnit *u = (struct RtwUnit *) FindTask(NULL)->tc_UserData;

    rtw_read_debug_env();
    if((u->ru_PsdBase = OpenLibrary(RTW_STACK_LIB, RTW_STACK_LIBVER)))
    {
        if(rtwUnitSetup(u))
        {
            struct MsgPort *port = &u->ru_Unit.unit_MsgPort;
            struct IOSana2Req *io;
            struct Message *tm;
            struct timerequest *tr2 = NULL;   /* reorder clock, armed while frames are held */
            BOOL rtick_armed = FALSE;
            ULONG sigs, mask;

            /* the unit port receives SANA-II requests from devBeginIO() */
            port->mp_SigBit = AllocSignal(-1);
            port->mp_Flags = PA_SIGNAL;
            port->mp_Node.ln_Type = NT_MSGPORT;
            Forbid();
            port->mp_SigTask = FindTask(NULL);
            u->ru_Task = FindTask(NULL);
            Permit();
            SetTaskPri(u->ru_Task, RTW_TASK_PRI);
            rtwSignalReady(u);

            u->ru_ChipUp = rtw_probe_chip(u);
            if(!u->ru_Configured)
                CopyMem(u->ru_MacAddr, u->ru_CurAddr, 6);
            RTW_DBG("%s unit %ld %s.",
                           (STRPTR) RTW_DEVNAME, u->ru_UnitNo,
                           u->ru_ChipUp ? (STRPTR) "ready" : (STRPTR) "failed to start");

            u->ru_Associated = FALSE;
            u->ru_JoinState = STA_IDLE;
            u->ru_TxRate = RTWTR_AUTO;
            if(u->ru_ChipUp)
            {
                rtw_led_set(u, TRUE);               /* steady on; blinks with traffic (led.c) */
                rtw_sta_port_init(u);
                /* USB RX aggregation: several frames per bulk IN transfer
                   (one per transfer capped us at ~800 frames/s) */
                rtw_usb_rx_agg(u, RTW_RX_AGG_TH != 0);
#ifndef RTW_NO_RX
                if(!rtw_rx_start(u))
                    psdAddErrorMsg(RETURN_FAIL, (STRPTR) rtw_libname, "Receive path not started.");
#endif
            }
            /* settings; the built-in manager connects from the loop below */
            rtw_link_load(u, TRUE);

            /* the stack had the unit online when the adapter went away */
            if(u->ru_WasOnline && u->ru_Configured && u->ru_ChipUp)
            {
                u->ru_Online = TRUE;
                rtw_dev_event(u, S2EVENT_ONLINE);
                RTW_DBG("Unit %ld back online.", u->ru_UnitNo);
                u->ru_WasOnline = FALSE;
            }

            rtw_diag_start(u);

            /* watchdog tick (rtw88 runs its watchdog every 2 s) */
            struct MsgPort *tport = CreateMsgPort();
            struct timerequest *tr = tport ? (struct timerequest *) CreateIORequest(tport, sizeof(*tr)) : NULL;
            BOOL timer = tr && !OpenDevice("timer.device", UNIT_VBLANK, (struct IORequest *) tr, 0);

            if(timer)
                TimerBase = tr->tr_node.io_Device;

            if(timer && (tr2 = (struct timerequest *) CreateIORequest(tport, sizeof(*tr2))))
            {
                tr2->tr_node.io_Device = tr->tr_node.io_Device;
                tr2->tr_node.io_Unit = tr->tr_node.io_Unit;
            }
            if(timer)
            {
                tr->tr_node.io_Command = TR_ADDREQUEST;
                tr->tr_time.tv_secs = RTW_WATCHDOG_SECS;
                tr->tr_time.tv_micro = 0;
                SendIO((struct IORequest *) tr);
            } else {
                psdAddErrorMsg(RETURN_WARN, (STRPTR) rtw_libname, "No timer, watchdog disabled.");
            }

            /* Bulk IN completions arrive on the task port, SANA-II requests
               on the unit port. Register I/O inside either handler can eat
               the port signals (psdWaitPipe restores them, but be safe):
               only Wait() once both ports are empty. */
            mask = (1L << port->mp_SigBit) | (1L << u->ru_TaskMsgPort->mp_SigBit) | SIGBREAKF_CTRL_C;
            if(timer)
                mask |= 1L << tport->mp_SigBit;
            for(;;)
            {
                BOOL busy = rtw_rx_poll(u) != 0;

                /* its register I/O may eat a TX completion's signal */
                if(rtw_link_poll(u))
                    busy = TRUE;
                if((io = (struct IOSana2Req *) GetMsg(port)))
                {
                    rtw_dev_process(u, io);
                    busy = TRUE;
                } else {
                    rtw_tx_flush(u);        /* nothing queued: what waits in a slot goes out */
                }
                while(timer && (tm = GetMsg(tport)))
                {
                    if(tr2 && tm == &tr2->tr_node.io_Message)
                    {
                        rtick_armed = FALSE;
                        rtw_rx_reorder_tick(u);
                        if(rtw_led_active(u))
                            rtw_led_tick(u);
                    } else {
                        rtw_sta_watchdog(u);
                        rtw_link_tick(u);
                        tr->tr_node.io_Command = TR_ADDREQUEST;
                        tr->tr_time.tv_secs = RTW_WATCHDOG_SECS;
                        tr->tr_time.tv_micro = 0;
                        SendIO((struct IORequest *) tr);
                    }
                    busy = TRUE;
                }
                if(tr2 && !rtick_armed && (rtw_rx_reorder_pending(u) || rtw_led_active(u)))
                {
                    tr2->tr_node.io_Command = TR_ADDREQUEST;
                    tr2->tr_time.tv_secs = 0;
                    tr2->tr_time.tv_micro = RTW_REORDER_TICK_MS * 1000;
                    SendIO((struct IORequest *) tr2);
                    rtick_armed = TRUE;
                }
                if(busy)
                {
                    if(SetSignal(0, SIGBREAKF_CTRL_C) & SIGBREAKF_CTRL_C)
                        break;
                    continue;
                }
                sigs = Wait(mask);
                if(sigs & SIGBREAKF_CTRL_C)
                    break;
            }

            if(rtick_armed)
            {
                AbortIO((struct IORequest *) tr2);
                WaitIO((struct IORequest *) tr2);
            }
            if(tr2)
                DeleteIORequest((struct IORequest *) tr2);
            if(timer)
            {
                AbortIO((struct IORequest *) tr);
                WaitIO((struct IORequest *) tr);
                CloseDevice((struct IORequest *) tr);
            }
            if(tr)
                DeleteIORequest((struct IORequest *) tr);
            if(tport)
                DeleteMsgPort(tport);

            rtw_diag_stop(u);
            if(u->ru_ChipUp && u->ru_Associated)
                rtw_sta_leave(u, TRUE);
            rtw_tx_stop(u);
            rtw_rx_stop(u);

            /* Stop accepting requests: the unit goes offline until the
               adapter is bound again (unplug, RtwReload). Queued requests
               are handled as for an absent adapter; reads fail, event
               requests stay parked for the S2EVENT_ONLINE of the rebind. */
            Forbid();
            port->mp_SigTask = NULL;
            port->mp_Flags = PA_IGNORE;
            u->ru_WasOnline |= u->ru_Online;   /* kept if a rebind failed to bring the chip up */
            u->ru_Online = FALSE;
            while((io = (struct IOSana2Req *) GetMsg(port)))
                rtw_dev_absent(u, io);
            Permit();
            rtw_dev_event(u, S2EVENT_HARDWARE | S2EVENT_DISCONNECT |
                             (u->ru_WasOnline ? S2EVENT_OFFLINE : 0));
            rtw_dev_abort_all(u, S2ERR_OUTOFSERVICE, FALSE);
            FreeSignal(port->mp_SigBit);

            if(u->ru_ChipUp)
            {
                rtw_led_set(u, FALSE);
                rtw_mac_power_off(u);
            }
            u->ru_ChipUp = FALSE;
        }
        rtwUnitCleanup(u);
        CloseLibrary(u->ru_PsdBase);
        u->ru_PsdBase = NULL;
    }

    Forbid();
    u->ru_Task = NULL;
    rtwSignalReady(u);
    /* exit in Forbid() so the releasing task can't free us too early */
}

#undef ps

/* ------------------------------------------------------------------ */
/* Binding                                                             */

static BOOL rtwIsSupported(IPTR vendid, IPTR prodid)
{
    const struct AutoBindData *abd;

    for(abd = ClassBinds; abd->abd_VendID; abd++)
    {
        if(vendid == abd->abd_VendID && prodid == abd->abd_ProdID)
            return TRUE;
    }
    return FALSE;
}

static struct RtwUnit *usbForceDeviceBinding(struct RtwBase *nh, struct PsdDevice *pd)
{
    struct Library *ps;
    struct RtwUnit *u, *t;
    struct Task *subtask;
    IPTR vendid = 0, prodid = 0;
    STRPTR devname = NULL, devidstr = NULL;
    UBYTE taskname[64];
    ULONG unitno;
    BOOL isnew = FALSE;

    if(!(ps = OpenLibrary(RTW_STACK_LIB, RTW_STACK_LIBVER)))
        return NULL;

    psdGetAttrs(PGA_DEVICE, pd,
                DA_VendorID, &vendid,
                DA_ProductID, &prodid,
                DA_ProductName, &devname,
                DA_IDString, &devidstr,
                TAG_END);

    /* Units outlive the binding (SANA-II openers keep pointers to them).
       Re-use the unit of the same adapter, else take the lowest free number. */
    Forbid();
    for(u = (struct RtwUnit *) nh->rb_Units.lh_Head; u->ru_Unit.unit_MsgPort.mp_Node.ln_Succ;
        u = (struct RtwUnit *) u->ru_Unit.unit_MsgPort.mp_Node.ln_Succ)
        if(!u->ru_Task && devidstr && !strcmp(u->ru_DevIDString, devidstr))
            break;
    if(!u->ru_Unit.unit_MsgPort.mp_Node.ln_Succ)
    {
        u = NULL;
        for(u = (struct RtwUnit *) nh->rb_Units.lh_Head; u->ru_Unit.unit_MsgPort.mp_Node.ln_Succ;
            u = (struct RtwUnit *) u->ru_Unit.unit_MsgPort.mp_Node.ln_Succ)
            if(!u->ru_Task && !u->ru_Device)
                break;
        if(!u->ru_Unit.unit_MsgPort.mp_Node.ln_Succ)
            u = NULL;
    }
    Permit();

    if(!u)
    {
        if(!(u = AllocVec(sizeof(struct RtwUnit), MEMF_PUBLIC|MEMF_CLEAR)))
        {
            CloseLibrary(ps);
            return NULL;
        }
        NewList(&u->ru_Unit.unit_MsgPort.mp_MsgList);
        u->ru_Unit.unit_MsgPort.mp_Flags = PA_IGNORE;
        u->ru_Unit.unit_MsgPort.mp_Node.ln_Type = NT_MSGPORT;
        NewList(&u->ru_BufManList);
        NewList(&u->ru_OrphanList);
        NewList(&u->ru_EventList);
        /* lowest free unit number */
        for(unitno = 0;; unitno++)
        {
            for(t = (struct RtwUnit *) nh->rb_Units.lh_Head; t->ru_Unit.unit_MsgPort.mp_Node.ln_Succ;
                t = (struct RtwUnit *) t->ru_Unit.unit_MsgPort.mp_Node.ln_Succ)
                if(t->ru_UnitNo == unitno)
                    break;
            if(!t->ru_Unit.unit_MsgPort.mp_Node.ln_Succ)
                break;
        }
        u->ru_UnitNo = unitno;
        isnew = TRUE;
    }

    u->ru_Base = nh;
    u->ru_Device = pd;
    u->ru_VendorID = vendid;
    u->ru_ProductID = prodid;
    u->ru_RegErrors = 0;
    u->ru_RegConsec = 0;
    u->ru_TxFailRun = 0;
    u->ru_Channel = 0;
    u->ru_H2CBox = 0;
    u->ru_H2CSeq = 0;
    if(devidstr)
        strncpy(u->ru_DevIDString, devidstr, sizeof(u->ru_DevIDString) - 1);
    u->ru_ReadySignal = SIGB_SINGLE;
    u->ru_ReadySigTask = FindTask(NULL);
    SetSignal(0, SIGF_SINGLE);

    if(isnew)
    {
        Forbid();
        AddTail(&nh->rb_Units, &u->ru_Unit.unit_MsgPort.mp_Node);
        Permit();
    }

    psdSafeRawDoFmt(taskname, sizeof(taskname), RTW_CLASS_NAME "<%08lx>", u);
    if((subtask = psdSpawnSubTask(taskname, rtwUnitTask, u)))
        psdBorrowLocksWait(subtask, 1L << u->ru_ReadySignal);
    u->ru_ReadySigTask = NULL;

    if(u->ru_Task)
    {
        psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname,
                       "Bound to '%s' (%04lx:%04lx) as %s unit %ld.",
                       devname, vendid, prodid, (STRPTR) RTW_DEVNAME, u->ru_UnitNo);
    } else {
        psdAddErrorMsg(RETURN_FAIL, (STRPTR) rtw_libname,
                       "Failed to start unit task for '%s'.", devname);
        u->ru_Device = NULL;
        u = NULL;
    }

    CloseLibrary(ps);
    return u;
}

static struct RtwUnit *usbAttemptDeviceBinding(struct RtwBase *nh, struct PsdDevice *pd)
{
    struct Library *ps;
    IPTR vendid = 0, prodid = 0;

    if(!(ps = OpenLibrary(RTW_STACK_LIB, RTW_STACK_LIBVER)))
        return NULL;
    psdGetAttrs(PGA_DEVICE, pd,
                DA_VendorID, &vendid,
                DA_ProductID, &prodid,
                TAG_END);
    CloseLibrary(ps);

    if(rtwIsSupported(vendid, prodid))
        return usbForceDeviceBinding(nh, pd);
    return NULL;
}

static void usbReleaseDeviceBinding(struct RtwBase *nh, struct RtwUnit *u)
{
    struct Library *ps;

    Forbid();
    u->ru_ReadySignal = SIGB_SINGLE;
    u->ru_ReadySigTask = FindTask(NULL);
    if(u->ru_Task)
        Signal(u->ru_Task, SIGBREAKF_CTRL_C);
    Permit();

    while(u->ru_Task)
        Wait(1L << u->ru_ReadySignal);
    u->ru_ReadySigTask = NULL;
    u->ru_Device = NULL;     /* unit stays in the list for its openers */

    if((ps = OpenLibrary(RTW_STACK_LIB, RTW_STACK_LIBVER)))
    {
        psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname, "Released %04lx:%04lx (unit %ld).",
                       (ULONG) u->ru_VendorID, (ULONG) u->ru_ProductID, u->ru_UnitNo);
        CloseLibrary(ps);
    }
}

/* ------------------------------------------------------------------ */
/* Settings window                                                     */

/* TRUE if unit no. unit now belongs to an adapter other than devid */
BOOL rtw_unit_taken(struct RtwBase *nh, ULONG unit, const char *devid)
{
    struct RtwUnit *u;
    BOOL taken = FALSE;

    Forbid();
    for(u = (struct RtwUnit *) nh->rb_Units.lh_Head; u->ru_Unit.unit_MsgPort.mp_Node.ln_Succ;
        u = (struct RtwUnit *) u->ru_Unit.unit_MsgPort.mp_Node.ln_Succ)
        if(u->ru_UnitNo == unit)
        {
            taken = u->ru_DevIDString[0] && strcmp(u->ru_DevIDString, devid);
            break;
        }
    Permit();
    return taken;
}

static void rtwGuiTask(void)
{
    struct RtwUnit *u = (struct RtwUnit *) FindTask(NULL)->tc_UserData;
    struct RtwBase *nh = u->ru_Base;
    struct RtwGuiStart gs;

    Forbid();
    nh->rb_Library.lib_OpenCnt++;
    Permit();

    memset(&gs, 0, sizeof(gs));
    gs.gs_Base = nh;
    gs.gs_Unit = u->ru_UnitNo;
    strncpy(gs.gs_DevID, u->ru_DevIDString, sizeof(gs.gs_DevID) - 1);
    rtw_gui_main(&gs);

    Forbid();
    u->ru_GUITask = NULL;
    nh->rb_Library.lib_OpenCnt--;
    /* exit in Forbid(): the class can't be expunged under our code */
}

/* UCM_OpenBindingCfgWindow / UCM_OpenCfgWindow: one window per unit */
static BOOL rtw_gui_open(struct RtwBase *nh, struct RtwUnit *u)
{
    struct Library *ps;
    BOOL ok = FALSE;

    if(!u)
        return FALSE;
    Forbid();
    if(u->ru_GUITask)
    {
        Signal(u->ru_GUITask, SIGBREAKF_CTRL_F);
        Permit();
        return TRUE;
    }
    Permit();
    if(!(ps = OpenLibrary(RTW_STACK_LIB, RTW_STACK_LIBVER)))
        return FALSE;
    Forbid();
    if(!u->ru_GUITask && (u->ru_GUITask = psdSpawnSubTask(RTW_CLASS_NAME " GUI", rtwGuiTask, u)))
        ok = TRUE;
    Permit();
    CloseLibrary(ps);
    return ok;
}

/* ------------------------------------------------------------------ */
/* Library vectors                                                     */

LONG usbGetAttrsA(register ULONG type __asm("d0"), register APTR usbstruct __asm("a0"),
                  register struct TagItem *tags __asm("a1"), register struct RtwBase *nh __asm("a6"))
{
    struct TagItem *ti;
    LONG count = 0;

    if(type == UGA_CLASS)
    {
        if((ti = rtw_find_tag(UCCA_Priority, tags)))
        {
            *((SIPTR *) ti->ti_Data) = 0;
            count++;
        }
        if((ti = rtw_find_tag(UCCA_Description, tags)))
        {
            *((STRPTR *) ti->ti_Data) = "Realtek RTL8822BU 802.11ac WLAN (SANA-II)";
            count++;
        }
        if((ti = rtw_find_tag(UCCA_HasClassCfgGUI, tags)))
        {
            *((IPTR *) ti->ti_Data) = TRUE;
            count++;
        }
        if((ti = rtw_find_tag(UCCA_HasBindingCfgGUI, tags)))
        {
            *((IPTR *) ti->ti_Data) = TRUE;
            count++;
        }
        if((ti = rtw_find_tag(UCCA_AfterDOSRestart, tags)))
        {
            *((IPTR *) ti->ti_Data) = FALSE;
            count++;
        }
        if((ti = rtw_find_tag(UCCA_UsingDefaultCfg, tags)))
        {
            *((IPTR *) ti->ti_Data) = TRUE;
            count++;
        }
    }
    else if(type == UGA_BINDING)
    {
        if((ti = rtw_find_tag(UCBA_UsingDefaultCfg, tags)))
        {
            *((IPTR *) ti->ti_Data) = !usbstruct || !rtw_link_found((struct RtwUnit *) usbstruct);
            count++;
        }
    }
    return count;
}

LONG usbSetAttrsA(register ULONG type __asm("d0"), register APTR usbstruct __asm("a0"),
                  register struct TagItem *tags __asm("a1"), register struct RtwBase *nh __asm("a6"))
{
    return 0;
}

IPTR usbDoMethodA(register ULONG methodid __asm("d0"), register IPTR *methoddata __asm("a1"),
                  register struct RtwBase *nh __asm("a6"))
{
    switch(methodid)
    {
        case UCM_AttemptDeviceBinding:
            return (IPTR) usbAttemptDeviceBinding(nh, (struct PsdDevice *) methoddata[0]);

        case UCM_ForceDeviceBinding:
            return (IPTR) usbForceDeviceBinding(nh, (struct PsdDevice *) methoddata[0]);

        case UCM_ReleaseDeviceBinding:
            usbReleaseDeviceBinding(nh, (struct RtwUnit *) methoddata[0]);
            return TRUE;

        case UCM_OpenBindingCfgWindow:
            return rtw_gui_open(nh, (struct RtwUnit *) methoddata[0]);

        case UCM_OpenCfgWindow:
        {
            /* class settings: the window of the first adapter present */
            struct RtwUnit *u;

            for(u = (struct RtwUnit *) nh->rb_Units.lh_Head;
                u->ru_Unit.unit_MsgPort.mp_Node.ln_Succ;
                u = (struct RtwUnit *) u->ru_Unit.unit_MsgPort.mp_Node.ln_Succ)
                if(u->ru_Device)
                    return rtw_gui_open(nh, u);
            return FALSE;
        }

        case UCM_ConfigChangedEvent:
        {
            /* called from the stack's event task: the unit tasks re-read
               the prefs themselves */
            struct RtwUnit *u;

            Forbid();
            for(u = (struct RtwUnit *) nh->rb_Units.lh_Head;
                u->ru_Unit.unit_MsgPort.mp_Node.ln_Succ;
                u = (struct RtwUnit *) u->ru_Unit.unit_MsgPort.mp_Node.ln_Succ)
            {
                if(u->ru_Task)
                {
                    rtw_link_changed(u);
                    Signal(u->ru_Task, 1L << u->ru_Unit.unit_MsgPort.mp_SigBit);
                }
            }
            Permit();
            return TRUE;
        }

        default:
            break;
    }
    return 0;
}
