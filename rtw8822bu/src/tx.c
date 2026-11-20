/*
 * Transmit: 48-byte TX descriptor (tx.c rtw_tx_fill_tx_desc,
 * rtw8822b_fill_txdesc_checksum) and the bulk OUT endpoint chosen from the
 * queue select like usb.c rtw_usb_parse() does with rqpn_table_8822b[3].
 * Management frames go out synchronously from the unit task, data frames
 * asynchronously through a ring of slots (RTW_TX_SLOTS).
 *
 * A slot's life: filled (ru_TxCur, up to TX_AGG_MAX frames) -> closed
 * (ts_Ready) -> sent (ts_Pending) -> done. Closed slots go out in ring order
 * while fewer than RTW_TX_INFLIGHT transfers are queued; a completion sends
 * the next one. When the unit task runs out of requests it closes the slot
 * being filled only if a transfer may go out now: with one in flight the
 * frames wait and gather more (TCP sends in ACK-clocked bursts that the old
 * "flush when the port is empty" sent one frame per transfer), and the unit
 * task never blocks on a transfer unless the whole ring is in use.
 */

#include "common.h"
#include "rtw.h"
#include "rtw8822bu.h"
#include "reg.h"

#define ps u->ru_PsdBase

static inline void put_le32(UBYTE *p, ULONG v)
{
    p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24;
}

/* rqpn_table_8822b[3]: HI/MG -> HIGH (ep 0), BE/BK -> LOW (ep 2),
   VI/VO -> NORMAL (ep 1); fewer endpoints fall back to the first */
static UBYTE qsel_to_ep(struct RtwUnit *u, UBYTE qsel)
{
    UBYTE ep;

    switch(qsel)
    {
        case TX_DESC_QSEL_TID0: case TX_DESC_QSEL_TID1:
        case TX_DESC_QSEL_TID2: case TX_DESC_QSEL_TID3:
            ep = 2;
            break;
        case TX_DESC_QSEL_TID4: case TX_DESC_QSEL_TID5:
        case TX_DESC_QSEL_TID6: case TX_DESC_QSEL_TID7:
            ep = 1;
            break;
        default:
            ep = 0;
            break;
    }
    return ep < u->ru_NumOut ? ep : 0;
}

/* Descriptor in front of the frame. The frame is already inside buf
   (the descriptor goes right before it) or is copied to its start.
   Returns the start of the USB packet. */
static UBYTE *tx_prepare(const struct RtwTxInfo *ti, UBYTE *buf, const UBYTE *frame, ULONG len)
{
    BOOL inplace = frame >= buf + TX_DESC_SIZE && frame < buf + RTW_TXBUF_SIZE;
    UBYTE *d = inplace ? (UBYTE *) frame - TX_DESC_SIZE : buf;
    UWORD csum = 0;
    ULONG i;

    memset(d, 0, TX_DESC_SIZE);
    put_le32(d + 0, (len & 0xffff) | ((ULONG) TX_DESC_SIZE << 16) |
                    (ti->bmc ? BIT(24) : 0) | BIT(26) |            /* LS */
                    (ti->en_hwseq ? BIT(31) : 0));                 /* DISQSELSEQ */
    put_le32(d + 4, (ULONG) ti->macid | ((ULONG) (ti->qsel & 0x1f) << 8) |
                    ((ULONG) (ti->rate_id & 0x1f) << 16) |
                    ((ULONG) (ti->sec_type & 3) << 22));
    put_le32(d + 8, (ti->report ? BIT(19) : 0) |                  /* SPE_RPT */
                    (ti->ampdu_en ? BIT(12) : 0) |                 /* AGG_EN */
                    ((ULONG) (ti->ampdu_density & 7) << 20));      /* AMPDU_DEN */
    put_le32(d + 12, (ti->use_rate ? BIT(8) : 0) | (ti->use_rate ? BIT(10) : 0) |
                     ((ULONG) (ti->ampdu_factor & 0x1f) << 17));   /* MAX_AGG_NUM */
    put_le32(d + 16, ti->rate & 0x7f);
    put_le32(d + 20, (ULONG) (ti->bw & 3) << 5);                  /* DATA_BW */
    put_le32(d + 24, ti->sn);                                     /* SW_DEFINE */
    put_le32(d + 28, 1UL << 24);                                  /* DMA_TXAGG_NUM */
    put_le32(d + 32, ti->en_hwseq ? BIT(15) : 0);
    put_le32(d + 36, ((ULONG) ti->seq & 0xfff) << 12);
    for(i = 0; i < 32; i += 2)
        csum ^= (UWORD) d[i] | ((UWORD) d[i + 1] << 8);
    d[28] = csum;
    d[29] = csum >> 8;

    if(!inplace)
        CopyMem((APTR) frame, d + TX_DESC_SIZE, len);
    return d;
}

static void tx_finish(struct RtwUnit *u, struct RtwTxSlot *ts);
static void tx_close(struct RtwUnit *u, struct RtwTxSlot *ts);

/* Slots in ring order, oldest first: the one at ru_TxHead is the next to
   fill (or being filled, then it is ru_TxCur), the ones after it were
   filled before. */
static struct RtwTxSlot *tx_ring(struct RtwUnit *u, UWORD i)
{
    return &u->ru_TxSlot[(u->ru_TxHead + i) % RTW_TX_SLOTS];
}

static UWORD tx_inflight(struct RtwUnit *u)
{
    UWORD i, n = 0;

    for(i = 0; i < RTW_TX_SLOTS; i++)
        if(u->ru_TxSlot[i].ts_Pending)
            n++;
    return n;
}

static void tx_send(struct RtwUnit *u, struct RtwTxSlot *ts)
{
    ULONG s0;
    UWORD h = u->ru_TxHistN++ & 7;

    u->ru_TxHistLen[h] = ts->ts_Len;
    u->ru_TxHistW0[h] = *(ULONG *) ts->ts_Buf;
    u->ru_TxHistW1[h] = *(ULONG *) (ts->ts_Buf + 4);
    ts->ts_Ready = FALSE;
    ts->ts_Pending = TRUE;
    s0 = rtw_eclock(u);
    psdSendPipe(ts->ts_Pipe, ts->ts_Buf, ts->ts_Len);
    u->ru_TxSendT += rtw_eclock(u) - s0;
    u->ru_TxAsync += ts->ts_Num;
    u->ru_TxSubmits++;
    ts->ts_Num = 0;
    ts->ts_Off = ts->ts_Len = 0;
}

/* Send closed slots, oldest first, while there is room in flight. */
static void tx_kick(struct RtwUnit *u)
{
    UWORD i, n = tx_inflight(u);

    for(i = 0; i < RTW_TX_SLOTS && n < RTW_TX_INFLIGHT; i++)
    {
        struct RtwTxSlot *ts = tx_ring(u, i);

        if(ts != u->ru_TxCur && ts->ts_Ready)
        {
            tx_send(u, ts);
            n++;
        }
    }
}

/* Wait for the oldest transfer in flight; FALSE if there is none. */
static BOOL tx_wait_oldest(struct RtwUnit *u)
{
    UWORD i;

    for(i = 0; i < RTW_TX_SLOTS; i++)
    {
        struct RtwTxSlot *ts = tx_ring(u, i);

        if(ts->ts_Pending)
        {
            ULONG w0 = rtw_eclock(u);

            psdWaitPipe(ts->ts_Pipe);   /* also takes its message off the port */
            tx_finish(u, ts);
            u->ru_TxWaitT += rtw_eclock(u) - w0;
            u->ru_TxWaitN++;
            return TRUE;
        }
    }
    return FALSE;
}

/* Everything queued goes out and is finished (before a frame that does not
   use the slots, to keep the order and one transfer in flight). */
static void tx_drain(struct RtwUnit *u)
{
    if(u->ru_TxCur && u->ru_TxCur->ts_Num)
        tx_close(u, u->ru_TxCur);
    while(tx_wait_oldest(u))
        tx_kick(u);
}

/* Synchronous: management frames and what has no slot. */
LONG rtw_tx_frame(struct RtwUnit *u, const struct RtwTxInfo *ti, const UBYTE *frame, ULONG len)
{
    UBYTE *d;
    LONG ioerr;
    UBYTE ep;

    if(frame >= u->ru_TxBuf + TX_DESC_SIZE && frame < u->ru_TxBuf + RTW_TXBUF_SIZE
       ? (UBYTE *) frame - TX_DESC_SIZE + TX_DESC_SIZE + len > u->ru_TxBuf + RTW_TXBUF_SIZE
       : TX_DESC_SIZE + len > RTW_TXBUF_SIZE)
        return RTW_EINVAL;
    ep = qsel_to_ep(u, ti->qsel);
    if(!u->ru_EPOutPipe[ep])
        return RTW_EINVAL;
    if(u->ru_TxFailRun >= 2 && u->ru_EFreq &&
       rtw_eclock(u) - u->ru_TxBlockT0 < u->ru_EFreq * RTW_TX_BLOCK_SECS)
        return RTW_EBUSY;               /* the chip is not taking data: do not queue NAK timeouts */
    tx_drain(u);                        /* keep the order; never a second transfer next to a slot's */
    d = tx_prepare(ti, u->ru_TxBuf, frame, len);

    /* the pipe sends a zero-length packet after a multiple of the
       max packet size (URB_ZERO_PACKET in rtw88) */
    if((ioerr = psdDoPipe(u->ru_EPOutPipe[ep], d, TX_DESC_SIZE + len)))
    {
        if(++u->ru_TxFailRun >= 2)
            u->ru_TxBlockT0 = rtw_eclock(u);
        u->ru_Stats.Overruns++;
        psdAddErrorMsg(RETURN_WARN, (STRPTR) rtw_libname, "Bulk OUT %ld failed: %s (%ld)",
                       (ULONG) ep, psdNumToStr(NTS_IOERR, ioerr, "unknown"), ioerr);
        return RTW_EBUSY;
    }
    u->ru_TxFailRun = 0;
    return RTW_OK;
}

/* A finished (or aborted) async transfer. */
static void tx_finish(struct RtwUnit *u, struct RtwTxSlot *ts)
{
    LONG ioerr = psdGetPipeError(ts->ts_Pipe);

    ts->ts_Pending = FALSE;
    if(ioerr)
    {
        u->ru_TxErrs++;
        u->ru_Stats.Overruns++;
        if(u->ru_TxErrs <= 4)
            psdAddErrorMsg(RETURN_WARN, (STRPTR) rtw_libname, "Bulk OUT (async) failed: %s (%ld)",
                           psdNumToStr(NTS_IOERR, ioerr, "unknown"), ioerr);
        if(u->ru_TxErrs == 1)           /* why does the chip stop taking data? */
            psdAddErrorMsg(RETURN_WARN, (STRPTR) rtw_libname,
                           "TX stuck: CR %08lx TXDMA_STATUS %08lx FIFOPAGE %08lx %08lx %08lx %08lx %08lx TXPKT_EMPTY %08lx",
                           rtw_read32(u, 0x100), rtw_read32(u, REG_TXDMA_STATUS),
                           rtw_read32(u, REG_FIFOPAGE_INFO_1), rtw_read32(u, REG_FIFOPAGE_INFO_2),
                           rtw_read32(u, REG_FIFOPAGE_INFO_3), rtw_read32(u, REG_FIFOPAGE_INFO_4),
                           rtw_read32(u, REG_FIFOPAGE_INFO_5), rtw_read32(u, REG_TXPKT_EMPTY));
        if(u->ru_TxErrs == 1)           /* the transfers before it: length, descriptor words 0/1 (little endian) */
        {
            UWORD k;

            for(k = 0; k < 6 && k < u->ru_TxHistN; k++)
            {
                UWORD h = (u->ru_TxHistN - 1 - k) & 7;

                psdAddErrorMsg(RETURN_WARN, (STRPTR) rtw_libname, "TX -%ld: len %ld (mod512 %ld) w0 %08lx w1 %08lx",
                               (ULONG) k, u->ru_TxHistLen[h], u->ru_TxHistLen[h] & 511,
                               u->ru_TxHistW0[h], u->ru_TxHistW1[h]);
            }
        }
    }
}

BOOL rtw_tx_complete(struct RtwUnit *u, struct PsdPipe *pp)
{
    UWORD i;

    for(i = 0; i < RTW_TX_SLOTS; i++)
        if(u->ru_TxSlot[i].ts_Pipe == pp)
        {
            if(u->ru_TxSlot[i].ts_Pending)
            {
                tx_finish(u, &u->ru_TxSlot[i]);
                tx_kick(u);             /* the next closed slot goes out */
            }
            return TRUE;
        }
    return FALSE;
}

void rtw_tx_stop(struct RtwUnit *u)
{
    UWORD i;

    u->ru_TxCur = NULL;
    for(i = 0; i < RTW_TX_SLOTS; i++)
    {
        struct RtwTxSlot *ts = &u->ru_TxSlot[i];

        ts->ts_Num = 0;
        ts->ts_Off = ts->ts_Len = 0;
        ts->ts_Ready = FALSE;
        if(ts->ts_Pending)
        {
            if(!rtw_pipe_abort(u, ts->ts_Pipe))
            {
                ts->ts_Pipe = NULL;     /* leaked with its buffer: the device may still read it */
                ts->ts_Mem = NULL;
                ts->ts_Buf = NULL;
            }
            ts->ts_Pending = FALSE;
        }
    }
}

/* Up to TX_AGG_MAX frames go out in one bulk transfer (rtw_usb_tx_agg_skb,
   usb_tx_agg_desc_num = 3 for the 8822B): each starts 8-aligned, the first
   descriptor carries the count (DMA_TXAGG_NUM) and its checksum. */
#ifndef TX_AGG_MAX
#define TX_AGG_MAX    3               /* as rtw88 (usb_tx_agg_desc_num); 3.0 frames per transfer under load */
#endif
#define TX_FRAME_MAX  1800              /* descriptor + header + SNAP + 1500 payload, with margin */

static BOOL tx_slot_room(const struct RtwTxSlot *ts)
{
    return ts->ts_Num < TX_AGG_MAX && ts->ts_Off + TX_FRAME_MAX <= RTW_TXBUF_SIZE;
}

static UBYTE *tx_base(const struct RtwTxSlot *ts)
{
    return ts->ts_Buf + ts->ts_Off;
}

/* DMA_TXAGG_NUM (byte 31 of the descriptor) and the checksum over the first 32 bytes */
static void tx_set_agg(UBYTE *d, UBYTE n)
{
    UWORD csum = 0;
    ULONG i;

    d[28] = d[29] = 0;
    d[31] = n;
    for(i = 0; i < 32; i += 2)
        csum ^= (UWORD) d[i] | ((UWORD) d[i + 1] << 8);
    d[28] = csum;
    d[29] = csum >> 8;
}

/* The slot is complete: it goes out now if a transfer may, else after the
   ones before it. */
static void tx_close(struct RtwUnit *u, struct RtwTxSlot *ts)
{
    if(!ts->ts_Num)
        return;
    if(ts->ts_Num > 1)
        tx_set_agg(ts->ts_Buf, (UBYTE) ts->ts_Num);
    ts->ts_Ready = TRUE;
    if(u->ru_TxCur == ts)
    {
        u->ru_TxCur = NULL;
        u->ru_TxHead = (u->ru_TxHead + 1) % RTW_TX_SLOTS;
    }
    tx_kick(u);
}

/* The unit task has no more requests: close the slot being filled if it
   can go out at once. With a transfer in flight its frames wait for more;
   that transfer's completion wakes the unit task and brings us back here. */
void rtw_tx_flush(struct RtwUnit *u)
{
    if(u->ru_TxCur && u->ru_TxCur->ts_Num && tx_inflight(u) < RTW_TX_INFLIGHT)
        tx_close(u, u->ru_TxCur);
}

/* The slot a data frame is built in: the one being filled if it has room,
   else the next of the ring, waiting for its last transfer if that is
   still out. NULL without slots (then the frame goes out synchronously
   through ru_TxBuf). */
static struct RtwTxSlot *tx_acquire(struct RtwUnit *u)
{
    struct RtwTxSlot *ts;

    if(u->ru_TxCur)
    {
        if(tx_slot_room(u->ru_TxCur))
            return u->ru_TxCur;
        tx_close(u, u->ru_TxCur);
    }
    ts = &u->ru_TxSlot[u->ru_TxHead];
    if(!ts->ts_Pipe)
        return NULL;
    if(ts->ts_Pending || ts->ts_Ready)  /* the whole ring is in use */
    {
        u->ru_TxWaits++;
        while((ts->ts_Pending || ts->ts_Ready) && tx_wait_oldest(u))
            tx_kick(u);
        if(ts->ts_Pending || ts->ts_Ready)
            return NULL;                /* cannot happen: ready slots wait only behind a pending one */
    }
    u->ru_TxCur = ts;
    return ts;
}

/* The frame is built inside the slot: add it, send now or wait for more. */
static LONG tx_commit(struct RtwUnit *u, struct RtwTxSlot *ts, const struct RtwTxInfo *ti,
                      const UBYTE *frame, ULONG len, BOOL flush_now)
{
    UBYTE *base = tx_base(ts), *d;
    ULONG total = TX_DESC_SIZE + len;

    if(frame < base + TX_DESC_SIZE || frame + len > ts->ts_Buf + RTW_TXBUF_SIZE)
        return RTW_EINVAL;
    d = tx_prepare(ti, base, frame, len);
    if(d != base)
        memmove(base, d, total);        /* shorter header: close up to the slot position */
    if(ts->ts_Num)
        tx_set_agg(base, 0);            /* only the first descriptor carries the count */
    ts->ts_Num++;
    ts->ts_Len = ts->ts_Off + total;
    ts->ts_Off = (ts->ts_Len + 7) & ~7UL;
    if(flush_now || !tx_slot_room(ts))
        tx_close(u, ts);
    return RTW_OK;
}

/* Management / null frames: lowest basic rate, no fallback, HW sequence
   numbers (rtw_tx_mgmt_pkt_info_update). */
LONG rtw_tx_mgmt(struct RtwUnit *u, const UBYTE *frame, ULONG len)
{
    struct RtwTxInfo ti;

    memset(&ti, 0, sizeof(ti));
    ti.qsel = TX_DESC_QSEL_MGMT;
    ti.macid = 0;
    if(IS_CH_2G_BAND(u->ru_Channel))
    {
        ti.rate_id = RTW_RATEID_B_20M;
        ti.rate = DESC_RATE1M;
    } else {
        ti.rate_id = RTW_RATEID_G;
        ti.rate = DESC_RATE6M;
    }
    ti.use_rate = TRUE;
    ti.en_hwseq = TRUE;
    ti.bmc = (frame[4] & 1) != 0;
    return rtw_tx_frame(u, &ti, frame, len);
}

/* ------------------------------------------------------------------ */
/* Data frames                                                         */

#define WLAN_HDR_LEN 24
#define QOS_HDR_LEN  26                    /* + QoS control */
#define CCMP_HDR_LEN 8
#define SNAP_LEN     8

/* Layout in ru_TxBuf: [desc 48][802.11 header 24/26][CCMP header 8][SNAP 8][payload].
   A shorter header (no QoS control, no encryption) and its descriptor
   start later, so the payload is always at the same place.
   Where the caller copies the payload of an Ethernet frame with this type: */
UBYTE *rtw_tx_data_buf(struct RtwUnit *u, UWORD type)
{
    struct RtwTxSlot *ts = tx_acquire(u);
    UBYTE *buf = ts ? tx_base(ts) : u->ru_TxBuf;

    return buf + TX_DESC_SIZE + QOS_HDR_LEN + CCMP_HDR_LEN +
           (type > ETH_DATA_MAX ? SNAP_LEN : 0);
}

ULONG rtw_tx_data_max(void)
{
    return RTW_TXBUF_SIZE - TX_DESC_SIZE - QOS_HDR_LEN - CCMP_HDR_LEN - SNAP_LEN;
}

/* Send the payload placed at rtw_tx_data_buf(u, type) as a data frame to
   the AP: ToDS, addr1 = BSSID, addr2 = us, addr3 = Ethernet destination. */
LONG rtw_tx_data(struct RtwUnit *u, const UBYTE *da, UWORD type, ULONG plen)
{
    struct RtwTxInfo ti;
    BOOL enc = u->ru_TxKey, qos = u->ru_Qos;
    ULONG hdrlen = qos ? QOS_HDR_LEN : WLAN_HDR_LEN;
    struct RtwTxSlot *ts = tx_acquire(u);
    UBYTE *buf = ts ? tx_base(ts) : u->ru_TxBuf;
    UBYTE *body = buf + TX_DESC_SIZE + QOS_HDR_LEN + CCMP_HDR_LEN;
    UBYTE *f = body - (enc ? CCMP_HDR_LEN : 0) - hdrlen;
    ULONG len = hdrlen + (enc ? CCMP_HDR_LEN : 0) + plen;

    if(!u->ru_Associated)
        return RTW_EINVAL;

    memset(f, 0, hdrlen);
    f[0] = qos ? 0x88 : 0x08;             /* (QoS) data; QoS control: TID 0, normal ack */
    f[1] = 0x01 | (enc ? 0x40 : 0);       /* ToDS, Protected */
    CopyMem(u->ru_Bssid, f + 4, 6);
    CopyMem(u->ru_CurAddr, f + 10, 6);
    CopyMem((APTR) da, f + 16, 6);
    if(type > ETH_DATA_MAX)
    {
        body[0] = 0xaa; body[1] = 0xaa; body[2] = 0x03;
        body[3] = body[4] = body[5] = 0;
        body[6] = type >> 8; body[7] = type;
        len += SNAP_LEN;
    }
    if(enc)
    {
        /* CCMP header with the next packet number (rtw88 lets mac80211
           generate the IV; the hardware encrypts and appends the MIC) */
        UBYTE *pn = u->ru_TxPn, *iv = f + hdrlen;
        int i;

        for(i = 0; i < 6 && !++pn[i]; i++)
            ;
        iv[0] = pn[0]; iv[1] = pn[1]; iv[2] = 0; iv[3] = 0x20;   /* ExtIV, key 0 */
        iv[4] = pn[2]; iv[5] = pn[3]; iv[6] = pn[4]; iv[7] = pn[5];
    }

    /* rate adaptation by the firmware for MAC ID 0 (rtw_tx_data_pkt_info_update) */
    memset(&ti, 0, sizeof(ti));
    ti.qsel = TX_DESC_QSEL_TID0;          /* best effort */
    ti.macid = 0;
    ti.rate_id = u->ru_RateId;
    ti.rate = DESC_RATE6M;
    ti.bw = u->ru_BwMode;
    if(u->ru_TxRate != RTWTR_AUTO)              /* debug: fixed rate, no fallback */
    {
        ti.use_rate = TRUE;
        ti.rate = u->ru_TxRate;
    }
    /* software sequence number in header and descriptor (w9), EN_HWSEQ
       off: what rtw88 sends for data frames in a usbmon capture. Suspected
       reason why the AP ignored our CCMP frames with the hardware counter.
       Everything goes on TID 0, so one counter serves QoS data too. */
    u->ru_TxSeq = (u->ru_TxSeq + 1) & 0xfff;
    ti.seq = u->ru_TxSeq;
    f[22] = (UBYTE) (u->ru_TxSeq << 4);
    f[23] = (UBYTE) (u->ru_TxSeq >> 4);
    ti.sec_type = enc ? 3 : 0;            /* 3 = AES (rtw_tx_pkt_info_update_sec) */
    /* with a block-ack session the MAC aggregates and handles the BA window
       and BAR itself (rtw_tx_data_pkt_info_update, IEEE80211_TX_CTL_AMPDU) */
    if(RTW_TX_AMPDU && u->ru_BaState == BA_ON)
    {
        ti.ampdu_en = TRUE;
        ti.ampdu_factor = u->ru_AmpduFactor;
        ti.ampdu_density = u->ru_AmpduDensity;
    }
    /* CCX TX reports (ti.report, C2H 0x03, logged by rx.c) did not arrive
       on hardware with SPE_RPT alone; not requested until that is solved */
    /* without QoS control the descriptor would start 2 bytes off a 4-byte
       boundary; keep the USB buffer aligned as it always was */
    if((ULONG) (f - buf) & 3)
    {
        memmove(f - 2, f, len);
        f -= 2;
    }
    if(ts ? tx_commit(u, ts, &ti, f, len, !u->ru_TxBatchOK) : rtw_tx_frame(u, &ti, f, len))
        return RTW_EBUSY;
    u->ru_Stats.PacketsSent++;
    return RTW_OK;
}
