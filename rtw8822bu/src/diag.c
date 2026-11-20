/*
 * Stall diagnostics that survive a reset: a CPU sampler and a dump to
 * WORK:rtw_stall.txt.
 *
 * The sampler is a task at priority 31 that wakes every 10 ms and notes
 * which task is first on the ready list, i.e. who was using the CPU when
 * it got in. The histogram answers "what keeps the machine busy" when the
 * Amiga lags (bridge gone, logs in RAM lost at the next reset).
 *
 * The dump is written by the unit task when
 *   - a bulk OUT transfer failed (first time and then every watchdog tick),
 *   - no bulk IN transfer completed for 3 watchdog ticks while associated,
 *   - the watchdog tick came more than 3.5 s after the previous one
 *     (the unit task was starved or blocked),
 * at most RTW_DIAG_MAX_DUMPS times per class load.
 *
 * Both run only while the debug log is on (rtw_debug: ENV:rtw8822bu.debug,
 * RtwReg DEBUG ON|OFF, followed at the next watchdog tick). A quiet window
 * or dump asked for with RtwReg QUIET starts the sampler regardless.
 */
#include "common.h"
#include "rtw.h"
#include "reg.h"
#include "rtw8822bu.h"

#include <dos/dos.h>
#include <dos/dosextens.h>
#include <proto/dos.h>
#include <devices/timer.h>
#include <proto/timer.h>
#include <exec/execbase.h>

#define ps u->ru_PsdBase

#define RTW_DIAG_FILE       "WORK:rtw_stall.txt"
#define RTW_DIAG_MAX_DUMPS  15
#define SAMPLE_US           10000
#define CRUMB(n) RTW_DBG("diag step %ld", (ULONG) (n))
#ifndef RTW_DIAG_SAMPLER
#define RTW_DIAG_SAMPLER    1       /* the CPU sampler task; 0 = off */
#endif

extern struct ExecBase *SysBase;

AROS_UFH0(void, rtwSamplerTask)
{
    AROS_USERFUNC_INIT

    struct RtwUnit *u = (struct RtwUnit *) FindTask(NULL)->tc_UserData;
    struct MsgPort *port = CreateMsgPort();
    struct timerequest *tr = port ? (struct timerequest *) CreateIORequest(port, sizeof(*tr)) : NULL;

    if(tr && !OpenDevice("timer.device", UNIT_MICROHZ, (struct IORequest *) tr, 0))
    {
        while(!u->ru_SampStop)
        {
            struct Node *n;
            const char *name = NULL;
            BYTE pri = 0;
            UWORD i;

            tr->tr_node.io_Command = TR_ADDREQUEST;
            tr->tr_time.tv_secs = 0;
            tr->tr_time.tv_micro = SAMPLE_US;
            DoIO((struct IORequest *) tr);

            Disable();
            n = SysBase->TaskReady.lh_Head;
            if(n->ln_Succ)
            {
                name = n->ln_Name;
                pri = n->ln_Pri;
            }
            Enable();

            if(!name)
            {
                name = "(idle)";
                u->ru_SampIdle++;
            }
            else if(!strncmp(name, "brcm-xhci.device task", 21))
            {
                /* saved context of the preempted xhci task: 15 registers, then SR and PC */
                struct Task *t = (struct Task *) n;
                UBYTE *sp = (UBYTE *) t->tc_SPReg;

                if(sp >= (UBYTE *) t->tc_SPLower && sp + 120 <= (UBYTE *) t->tc_SPUpper && !((ULONG) sp & 1))
                {
                    ULONG pc = *(ULONG *) (sp + 62), key = pc >> 4, k;

                    CopyMem(sp, u->ru_PcSnap, sizeof(u->ru_PcSnap));
                    u->ru_PcTotal++;
                    for(k = 0; k < RTW_PCS; k++)
                    {
                        if(u->ru_Pc[k].n && u->ru_Pc[k].key == key)
                        {
                            u->ru_Pc[k].n++;
                            break;
                        }
                        if(!u->ru_Pc[k].n)
                        {
                            u->ru_Pc[k].key = key;
                            u->ru_Pc[k].n = 1;
                            break;
                        }
                    }
                }
            }
            u->ru_SampTotal++;
            for(i = 0; i < RTW_SAMPLES; i++)
            {
                struct RtwSamp *s = &u->ru_Samp[i];

                if(s->n && s->pri == pri && !strncmp(s->name, name, sizeof(s->name) - 1))
                {
                    s->n++;
                    break;
                }
                if(!s->n)
                {
                    strncpy(s->name, name, sizeof(s->name) - 1);
                    s->name[sizeof(s->name) - 1] = 0;
                    s->pri = pri;
                    s->n = 1;
                    break;
                }
            }
        }
        CloseDevice((struct IORequest *) tr);
    }
    if(tr)
        DeleteIORequest((struct IORequest *) tr);
    if(port)
        DeleteMsgPort(port);

    Forbid();
    u->ru_SampTask = NULL;
    /* exit in Forbid() so the stopper can't free us too early */

    AROS_USERFUNC_EXIT
}

/* the sampler runs only while the debug log is on (or for a quiet window) */
static void sampler_start(struct RtwUnit *u)
{
    if(!RTW_DIAG_SAMPLER || u->ru_SampTask)
        return;
    Forbid();
    memset(u->ru_Samp, 0, sizeof(u->ru_Samp));
    memset(u->ru_Pc, 0, sizeof(u->ru_Pc));
    u->ru_PcTotal = 0;
    u->ru_SampTotal = 0;
    u->ru_SampIdle = 0;
    u->ru_SampStop = FALSE;
    u->ru_SampTask = (struct Task *) 1;      /* running until it clears this */
    Permit();
    {
        struct Task *t = psdSpawnSubTask("rtw8822bu sampler", rtwSamplerTask, u);

        if(t)
            SetTaskPri(t, 31);          /* above everything it should observe */
        else
            u->ru_SampTask = NULL;
    }
}

static void sampler_stop(struct RtwUnit *u)
{
    UWORD guard = 0;

    u->ru_SampStop = TRUE;
    while(u->ru_SampTask && guard++ < 100)      /* up to ~2 s */
        psdDelayMS(20);                         /* not Delay(): this class has no global DOSBase */
}

void rtw_diag_start(struct RtwUnit *u)
{
    u->ru_SampTask = NULL;
    u->ru_SampTotal = 0;
    u->ru_SampIdle = 0;
    u->ru_DiagDumps = 0;
    u->ru_DiagTicks = 0;
    u->ru_DiagBusyX = u->ru_RxXfers;
    u->ru_RxDeadTicks = 0;
    u->ru_WdLastE = 0;
    u->ru_WdPrevXfers = u->ru_RxXfers;
    u->ru_DiagTxErrs = u->ru_TxErrs;
    if(rtw_debug)
        sampler_start(u);
}

void rtw_diag_stop(struct RtwUnit *u)
{
    sampler_stop(u);
}

static void put(BPTR fh, struct RtwUnit *u, const char *fmt, ...)
{
    char buf[220];
    ULONG len;

    psdSafeRawDoFmt(buf, sizeof(buf), (STRPTR) fmt, *(((ULONG *) &fmt) + 1), *(((ULONG *) &fmt) + 2),
                    *(((ULONG *) &fmt) + 3), *(((ULONG *) &fmt) + 4), *(((ULONG *) &fmt) + 5),
                    *(((ULONG *) &fmt) + 6), *(((ULONG *) &fmt) + 7), *(((ULONG *) &fmt) + 8),
                    *(((ULONG *) &fmt) + 9), *(((ULONG *) &fmt) + 10));
    len = strlen(buf);
    Write(fh, buf, len);
}

static void diag_write(struct RtwUnit *u, const char *why);

/* microseconds that CachePreDMA + CachePostDMA take over len bytes at buf,
   the pair xhci.device runs on every bulk IN buffer. Nothing may DMA
   into buf meanwhile. */
ULONG rtw_dma_probe_us(struct RtwUnit *u, APTR buf, ULONG len)
{
    ULONG t0, t1, l = len;

    if(!TimerBase || !(t0 = rtw_eclock(u)) || !u->ru_EFreq)
        return 0;
    CachePreDMA(buf, &l, 0);
    l = len;
    CachePostDMA(buf, &l, 0);
    t1 = rtw_eclock(u);
    return (t1 - t0) * 1000 / (u->ru_EFreq / 1000 ? u->ru_EFreq / 1000 : 1);
}

void rtw_diag_dump(struct RtwUnit *u, const char *why)
{
    if(u->ru_DiagDumps >= RTW_DIAG_MAX_DUMPS)
        return;
    diag_write(u, why);
}

/* asked for (RtwReg QUIET): not counted against RTW_DIAG_MAX_DUMPS */
void rtw_diag_mark(struct RtwUnit *u, const char *why)
{
    UWORD n = u->ru_DiagDumps;

    diag_write(u, why);
    u->ru_DiagDumps = n;
}

static void diag_write(struct RtwUnit *u, const char *why)
{
    struct Library *dos;
    struct DateStamp ds;
    struct RtwSamp samp[RTW_SAMPLES];
    struct RtwPcSamp pcs[RTW_PCS];
    ULONG snap[24], pctotal;
    ULONG total, i;
    BPTR fh;

    u->ru_DiagDumps++;
    CRUMB(1);

    /* take the histogram and start the next interval */
    Forbid();
    CopyMem(u->ru_Samp, samp, sizeof(samp));
    CopyMem(u->ru_Pc, pcs, sizeof(pcs));
    CopyMem(u->ru_PcSnap, snap, sizeof(snap));
    pctotal = u->ru_PcTotal;
    memset(u->ru_Pc, 0, sizeof(u->ru_Pc));
    u->ru_PcTotal = 0;
    total = u->ru_SampTotal;
    memset(u->ru_Samp, 0, sizeof(u->ru_Samp));
    u->ru_SampTotal = 0;
    u->ru_SampIdle = 0;
    Permit();
    CRUMB(2);

    if(!(dos = OpenLibrary("dos.library", 39)))
        return;
    CRUMB(3);
    DOSBase = (void *) dos;               /* the global one: put() calls Write() through it */
    {
        /* no "please insert volume WORK" requester on machines without it */
        struct Process *pr = (struct Process *) FindTask(NULL);
        APTR win = NULL;

        if(pr->pr_Task.tc_Node.ln_Type == NT_PROCESS)
        {
            win = pr->pr_WindowPtr;
            pr->pr_WindowPtr = (APTR) -1;
        }
        fh = Open((STRPTR) RTW_DIAG_FILE, MODE_READWRITE);
        if(pr->pr_Task.tc_Node.ln_Type == NT_PROCESS)
            pr->pr_WindowPtr = win;
    }
    if(fh)
    {
        CRUMB(4);
        Seek(fh, 0, OFFSET_END);
        CRUMB(5);
        DateStamp(&ds);
        CRUMB(6);
        put(fh, u, "---- %s (dump %ld, time %ld:%02ld)\n", (ULONG) why, (ULONG) u->ru_DiagDumps,
            (ULONG) (ds.ds_Minute / 60), (ULONG) (ds.ds_Minute % 60));
        put(fh, u, "class: rx xfers %ld empty %ld frames %ld | tx submits %ld async %ld errors %ld | "
                   "associated %ld ba %ld\n",
            u->ru_RxXfers, u->ru_RxEmpty, u->ru_RxFrames, u->ru_TxSubmits, u->ru_TxAsync,
            u->ru_TxErrs, (ULONG) u->ru_Associated, (ULONG) u->ru_BaState);
        {
            BOOL was = u->ru_RxRunning;
            ULONG rx_us, fresh_us = 0;
            APTR fresh;

            if(was)
                rtw_rx_stop(u);
            rx_us = u->ru_RxBuf[0] ? rtw_dma_probe_us(u, u->ru_RxBuf[0], RTW_RX_READ) : 0;
            if(was)
                rtw_rx_start(u);
            if((fresh = AllocVec(RTW_RXBUF_SIZE, MEMF_PUBLIC)))
            {
                fresh_us = rtw_dma_probe_us(u, fresh, RTW_RX_READ);
                FreeVec(fresh);
            }
            put(fh, u, "rx buffer %08lx (allocation %08lx): CachePreDMA+PostDMA %ld us; "
                       "on a fresh block %08lx: %ld us\n",
                (ULONG) u->ru_RxBuf[0], (ULONG) u->ru_RxMem[0], rx_us, (ULONG) fresh, fresh_us);
        }
        put(fh, u, "tx buffers: sync %08lx, slots %08lx %08lx %08lx %08lx\n", (ULONG) u->ru_TxBuf,
            (ULONG) u->ru_TxSlot[0].ts_Buf, (ULONG) u->ru_TxSlot[1].ts_Buf,
            (ULONG) u->ru_TxSlot[2].ts_Buf, (ULONG) u->ru_TxSlot[3].ts_Buf);
        CRUMB(7);
        put(fh, u, "cpu samples (every 10 ms, first task on the ready list): %ld\n", total);
        for(i = 0; i < RTW_SAMPLES; i++)
            if(samp[i].n)
                put(fh, u, "  %3ld pct  pri %3ld  %s\n", total ? samp[i].n * 100 / total : 0,
                    (ULONG) (LONG) samp[i].pri, (ULONG) samp[i].name);
        if(pctotal)
        {
            put(fh, u, "xhci task PC samples: %ld (16-byte buckets, top 8)\n", pctotal);
            for(i = 0; i < 8; i++)
            {
                ULONG best = 0, bi = 0, k;

                for(k = 0; k < RTW_PCS; k++)
                    if(pcs[k].n > best)
                    {
                        best = pcs[k].n;
                        bi = k;
                    }
                if(!best)
                    break;
                put(fh, u, "  %08lx  %ld\n", pcs[bi].key << 4, best);
                pcs[bi].n = 0;
            }
            put(fh, u, "xhci stack %08lx %08lx %08lx %08lx %08lx %08lx\n", snap[0], snap[14], snap[15], snap[16], snap[17], snap[18]);
        }
        CRUMB(8);
        if(u->ru_ChipUp && !u->ru_RegErrors)
            put(fh, u, "regs: CR %08lx TXDMA_STATUS %08lx FIFOPAGE %08lx %08lx %08lx %08lx %08lx "
                       "TXPKT_EMPTY %08lx RCR %08lx\n",
                rtw_read32(u, 0x100), rtw_read32(u, REG_TXDMA_STATUS),
                rtw_read32(u, REG_FIFOPAGE_INFO_1), rtw_read32(u, REG_FIFOPAGE_INFO_2),
                rtw_read32(u, REG_FIFOPAGE_INFO_3), rtw_read32(u, REG_FIFOPAGE_INFO_4),
                rtw_read32(u, REG_FIFOPAGE_INFO_5), rtw_read32(u, REG_TXPKT_EMPTY),
                rtw_read32(u, REG_RCR));
        CRUMB(9);
        for(i = 0; i < 4 && i < u->ru_TxHistN; i++)
        {
            UWORD h = (u->ru_TxHistN - 1 - i) & 7;

            put(fh, u, "tx -%ld: len %ld w0 %08lx w1 %08lx\n", i, u->ru_TxHistLen[h],
                u->ru_TxHistW0[h], u->ru_TxHistW1[h]);
        }
        CRUMB(10);
        Close(fh);
    }
    CRUMB(11);
    DOSBase = NULL;
    CloseLibrary(dos);
}

/* from the watchdog tick: what makes a dump necessary */
void rtw_diag_tick(struct RtwUnit *u)
{
    ULONG now = rtw_eclock(u);

    if(u->ru_QuietTicks)
    {
        /* a quiet window: its histogram is the measurement, no automatic
           dump may cut it, and missing RX is the point of it */
        u->ru_WdLastE = now;
        u->ru_WdPrevXfers = u->ru_RxXfers;
        u->ru_DiagBusyX = u->ru_RxXfers;
        u->ru_RxDeadTicks = 0;
        return;
    }

    /* RtwReg DEBUG ON|OFF takes effect here */
    if(rtw_debug && !u->ru_SampTask)
        sampler_start(u);
    else if(!rtw_debug && u->ru_SampTask)
        sampler_stop(u);
    if(!rtw_debug)
    {
        u->ru_WdLastE = now;
        u->ru_WdPrevXfers = u->ru_RxXfers;
        u->ru_DiagBusyX = u->ru_RxXfers;
        u->ru_DiagTxErrs = u->ru_TxErrs;
        u->ru_RxDeadTicks = 0;
        return;
    }

    if(u->ru_DiagTicks >= 13 && u->ru_DiagTicks <= 16)
        CRUMB(100 + u->ru_DiagTicks);

    if(u->ru_WdLastE && u->ru_EFreq &&
       (now - u->ru_WdLastE) > u->ru_EFreq * 7 / 2)         /* > 3.5 s between 2 s ticks */
        rtw_diag_dump(u, "watchdog tick late: the unit task was starved or blocked");
    u->ru_WdLastE = now;
    if(++u->ru_DiagTicks == 15)         /* a healthy reference for the histograms of a stall */
        rtw_diag_dump(u, "baseline 30 s after start");

    if(u->ru_DiagTicks > 16 && u->ru_DiagTicks % 5 == 0 && u->ru_SampTotal > 500 &&
       u->ru_SampIdle * 100 / u->ru_SampTotal < 50)             /* the machine is busy: say with what */
        rtw_diag_dump(u, "cpu busy: idle below 50%");
    if(u->ru_DiagTicks > 15 && u->ru_DiagTicks % 10 == 0)    /* load profile: every 20 s while busy */
    {
        if(u->ru_RxXfers - u->ru_DiagBusyX > 5000)
            rtw_diag_dump(u, "busy interval (20 s with many bulk IN transfers)");
        u->ru_DiagBusyX = u->ru_RxXfers;
    }

    if(u->ru_Associated && u->ru_RxXfers == u->ru_WdPrevXfers)
    {
        if(++u->ru_RxDeadTicks == 3)
            rtw_diag_dump(u, "no bulk IN transfer for 3 watchdog ticks while associated");
    } else {
        u->ru_RxDeadTicks = 0;
    }
    u->ru_WdPrevXfers = u->ru_RxXfers;

    if(u->ru_TxErrs && u->ru_TxErrs != u->ru_DiagTxErrs)
    {
        u->ru_DiagTxErrs = u->ru_TxErrs;
        rtw_diag_dump(u, "bulk OUT failed");
    }
}

/* ------------------------------------------------------------------ */
/* Quiet windows (RTWINFO_Quiet): what of ours keeps the xHCI busy?   */

void rtw_quiet_start(struct RtwUnit *u, ULONG flags, ULONG secs)
{
    ULONG ticks = (secs + RTW_WATCHDOG_SECS - 1) / RTW_WATCHDOG_SECS;

    if(u->ru_QuietTicks)
        rtw_quiet_end(u);
    sampler_start(u);
    rtw_diag_mark(u, (flags & RTWQ_DUMP) ? "asked for" : "before a quiet window (since the last dump)");
    if(flags & RTWQ_DUMP)
        return;
    if(flags & RTWQ_MOVE)
    {
        BOOL was = u->ru_RxRunning;
        UWORD i;

        if(was)
            rtw_rx_stop(u);
        for(i = 0; i < RTW_RX_XFERS; i++)
        {
            /* allocated before the old one is freed: a different address */
            APTR mem;
            UBYTE *buf = rtw_dma_alloc(RTW_RXBUF_SIZE, RTW_RX_READ, &mem, (flags & RTWQ_CROSS) != 0);

            if(!buf)
                break;
            psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname, "RX buffer %ld moved from %08lx to %08lx",
                           (ULONG) i, (ULONG) u->ru_RxBuf[i], (ULONG) buf);
            FreeVec(u->ru_RxMem[i]);
            u->ru_RxMem[i] = mem;
            u->ru_RxBuf[i] = buf;
        }
        if(was)
            rtw_rx_start(u);
        flags &= ~(RTWQ_MOVE | RTWQ_CROSS);
    }
    if(!ticks)
        ticks = 1;
    u->ru_QuietTicks = ticks > 60 ? 60 : (UBYTE) ticks;
    u->ru_QuietFlags = (UWORD) flags;
    if((flags & RTWQ_RX) && u->ru_RxRunning)
        rtw_rx_stop(u);
    psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname, "Quiet window: %ld s, %s%s%s",
                   (ULONG) u->ru_QuietTicks * RTW_WATCHDOG_SECS,
                   (flags & RTWQ_RX) ? (STRPTR) "no RX " : (STRPTR) "",
                   (flags & RTWQ_REGS) ? (STRPTR) "no register polling " : (STRPTR) "",
                   (flags & (RTWQ_RX | RTWQ_REGS)) ? (STRPTR) "" : (STRPTR) "normal (reference)");
}

void rtw_quiet_end(struct RtwUnit *u)
{
    char why[80];
    UWORD flags = u->ru_QuietFlags;

    psdSafeRawDoFmt(why, sizeof(why), "quiet window: %s%s%s", (ULONG)
                    ((flags & RTWQ_RX) ? "no RX " : ""), (ULONG) ((flags & RTWQ_REGS) ? "no register polling " : ""),
                    (ULONG) ((flags & (RTWQ_RX | RTWQ_REGS)) ? "" : "normal (reference)"));
    u->ru_QuietTicks = 0;
    u->ru_QuietFlags = 0;
    rtw_diag_mark(u, why);
    if((flags & RTWQ_RX) && u->ru_ChipUp && !u->ru_RxRunning)
        rtw_rx_start(u);
    u->ru_BcnMiss = 0;
    u->ru_BcnSeen = 1;      /* no link loss for the beacons we did not read */
}
