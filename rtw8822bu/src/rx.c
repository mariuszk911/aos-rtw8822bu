/*
 * Receive path: bulk IN transfers that stay pending all the time
 * (rtw_usb_rx_handler / rtw_usb_rx_resubmit), RX descriptor parsing
 * (rtw_rx_query_rx_desc), and conversion of 802.11 data frames from
 * our AP into Ethernet frames for the SANA-II readers (dev.c).
 *
 * Completions arrive on u->ru_TaskMsgPort. The unit task drains them in
 * its main loop; a blocking scan drains them through rtw_rx_poll().
 */

#include "common.h"
#include "rtw.h"
#include "reg.h"

#define ps u->ru_PsdBase

#define RX_DESC_SZ    24
#define RX_ERR_LIMIT  50     /* consecutive bulk IN errors before RX stops */
#define ETH_HLEN      14
#define ETH_MAXFRAME  1514

/* 802.11 frame control, second byte */
#define FC1_TODS      0x01
#define FC1_FROMDS    0x02
#define FC1_MOREFRAG  0x04
#define FC1_RETRY     0x08
#define FC1_PROTECTED 0x40
#define FC1_ORDER     0x80

static inline ULONG le32(const UBYTE *p)
{
    return (ULONG) p[0] | ((ULONG) p[1] << 8) | ((ULONG) p[2] << 16) | ((ULONG) p[3] << 24);
}

/* ------------------------------------------------------------------ */
/* USB RX aggregation (usb.c rtw_usb_dynamic_rx_agg_v1)                 */

/* Timeout unit ~32 us. 0x20 (~1 ms, rtw88) adds ~0 to a lone frame but closes
   a transfer between TCP frames that arrive ~0.8 ms apart: ~1.4 frames per
   transfer, and at ~1200 frames/s the USB stack used the whole CPU (Roadshow
   download 13.9 Mbit/s). 0x80 (~4 ms): 5 frames per transfer, 19.1 Mbit/s,
   but +4 ms on every lone frame (ping 3.9 -> 8.0 ms). So the long one is
   used only while frames come fast (rtw_usb_rx_agg_dynamic). */
#define RX_AGG_TO_SHORT  0x20
#define RX_AGG_TO_LONG   0x80
#define RX_AGG_LONG_ON   600     /* frames per watchdog tick (2 s) */
#define RX_AGG_LONG_OFF  200

void rtw_usb_rx_agg(struct RtwUnit *u, BOOL enable)
{
    /* size: RTW_RX_AGG_TH (unit ~2 KB, see rtw.h) */
    UBYTE size = enable ? RTW_RX_AGG_TH : 0x0, timeout = enable ? RX_AGG_TO_SHORT : 0x1;

    rtw_write8_set(u, REG_TXDMA_PQ_MAP, BIT_RXDMA_AGG_EN);
    rtw_write8_clr(u, REG_RXDMA_AGG_PG_TH + 3, BIT(7));
    rtw_write16(u, REG_RXDMA_AGG_PG_TH, (UWORD) size | ((UWORD) timeout << 8));
    u->ru_AggLong = FALSE;
    u->ru_AggFrames = u->ru_RxFrames;
}

/* every watchdog tick: the long timeout under load only (rtw88's
   dynamic_rx_agg does the same by traffic level) */
void rtw_usb_rx_agg_dynamic(struct RtwUnit *u)
{
    ULONG n = u->ru_RxFrames - u->ru_AggFrames;
    BOOL want = u->ru_AggLong ? n >= RX_AGG_LONG_OFF : n >= RX_AGG_LONG_ON;

    u->ru_AggFrames = u->ru_RxFrames;
    if(RTW_RX_AGG_TH == 0 || want == u->ru_AggLong || !u->ru_ChipUp || u->ru_RegErrors)
        return;
    rtw_write8(u, REG_RXDMA_AGG_PG_TH + 1, want ? RX_AGG_TO_LONG : RX_AGG_TO_SHORT);
    u->ru_AggLong = want;
}

void rtw_rx_reset_seq(struct RtwUnit *u)
{
    UWORD i;

    for(i = 0; i < 17; i++)
        u->ru_RxSeq[i] = 0xffff;
}

/* ------------------------------------------------------------------ */
/* Frame handling                                                      */

static void rtw_rx_c2h(struct RtwUnit *u, const UBYTE *c2h, ULONG len)
{
    u->ru_RxC2H++;
    /* CCX TX report (rtw_tx_report_handle, V0): status 0 = acked */
    if(c2h[0] == 0x03 && len >= 2 + 7)
    {
        const UBYTE *pl = c2h + 2;
        BOOL ok = (pl[0] & 0xc0) == 0;

        u->ru_TxReports++;
        if(ok)
            u->ru_TxAcked++;
        if(u->ru_TxReports <= 10)
            psdAddErrorMsg(ok ? RETURN_OK : RETURN_WARN, (STRPTR) rtw_libname,
                           "TX report sn=%02lx %s (%02lx %02lx %02lx %02lx %02lx %02lx %02lx)",
                           (ULONG) (pl[6] & 0xfc), ok ? (STRPTR) "acked" : (STRPTR) "FAILED",
                           (ULONG) pl[0], (ULONG) pl[1], (ULONG) pl[2], (ULONG) pl[3],
                           (ULONG) pl[4], (ULONG) pl[5], (ULONG) pl[6]);
        return;
    }
    /* other firmware reports (RA info, ...) are not used yet */
    if(u->ru_RxC2H <= 4)
        psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname, "C2H id 0x%02lx, %ld bytes",
                       (ULONG) c2h[0], len);
}

/* Data frame from the AP (FromDS) -> Ethernet II / 802.3 frame. */
/* One MSDU (LLC payload at p) from DA/SA: SNAP -> Ethernet II, EAPOL to the
   handshake, port control, then to the readers. Needs ETH_HLEN bytes of
   scratch space in front of p; da/sa must not live there. */
static void rx_msdu(struct RtwUnit *u, const UBYTE *da, const UBYTE *sa, UBYTE *p, ULONG plen)
{
    UBYTE *eth;

    /* RFC 1042 / bridge-tunnel SNAP header -> Ethernet II */
    if(plen >= 8 && p[0] == 0xaa && p[1] == 0xaa && p[2] == 0x03 &&
       p[3] == 0x00 && p[4] == 0x00 &&
       ((p[5] == 0x00 && !(p[6] == 0x80 && p[7] == 0xf3) && !(p[6] == 0x81 && p[7] == 0x37)) ||
        p[5] == 0xf8))
    {
        /* 802.1X: EAPOL goes to the handshake, nothing else passes until
           the keys are installed */
        if(p[6] == 0x88 && p[7] == 0x8e)
        {
            /* our own supplicant, or pass it on to WirelessManager */
            if(!u->ru_ExtSupp)
            {
                rtw_wpa_rx_eapol(u, p + 8, plen - 8);
                return;
            }
        }
        else if(!u->ru_PortOpen)
            return;
        eth = p + 8 - ETH_HLEN;
        eth[12] = p[6];
        eth[13] = p[7];
        plen -= 8;
    } else {
        if(!u->ru_PortOpen)
            return;
        /* anything else is passed on as 802.3 with a length field */
        eth = p - ETH_HLEN;
        eth[12] = plen >> 8;
        eth[13] = plen;
    }
    if(plen + ETH_HLEN > ETH_MAXFRAME)
    {
        u->ru_Stats.BadData++;
        return;
    }
    /* eth[] overlaps the 802.11 header, which is why DA/SA were saved */
    CopyMem((APTR) da, eth, 6);
    CopyMem((APTR) sa, eth + 6, 6);
    rtw_rx_deliver(u, eth, plen + ETH_HLEN);
}

/* One MPDU that passed the checks of rtw_rx_data(), in sequence order:
   replay check, then its MSDU(s) to the readers. hdr is writable (the
   RX buffer or a reorder slot); hdrlen covers the QoS/HT control. */
static void rx_mpdu(struct RtwUnit *u, UBYTE *hdr, ULONG len, ULONG hdrlen)
{
    UBYTE fc1 = hdr[1];
    BOOL qos = ((hdr[0] >> 4) & 0x8) != 0;
    ULONG idx = qos ? (hdr[24] & 0xf) : 16, plen, tail = 0;
    UBYTE da[6], sa[6];
    UBYTE *p;

    if(fc1 & FC1_PROTECTED)
    {
        /* decrypted by the hardware: the CCMP header follows the 802.11
           header and the MIC sits before the FCS (RCR APP_MIC/APP_ICV) */
        const UBYTE *iv = hdr + hdrlen;
        UBYTE pn[6], *last;
        int i;

        pn[0] = iv[0]; pn[1] = iv[1];
        pn[2] = iv[4]; pn[3] = iv[5]; pn[4] = iv[6]; pn[5] = iv[7];
        /* replay protection: PN must grow, per group key / pairwise TID.
           After reordering, so a late block-ack retry is not a "replay" */
        last = u->ru_RxPn[(hdr[4] & 1) ? RX_PN_GROUP : idx];
        for(i = 5; i >= 0 && pn[i] == last[i]; i--)
            ;
        if(i < 0 || pn[i] < last[i])
        {
            u->ru_RxReplays++;
            return;
        }
        CopyMem(pn, last, 6);
        hdrlen += 8;
        tail = 8;
    }

    p = hdr + hdrlen;
    if(len < hdrlen + tail + 4)
        return;
    plen = len - 4 - tail - hdrlen;           /* FCS is appended (BIT_APP_FCS) */

    if(qos && (hdr[24] & 0x80))
    {
        /* A-MSDU: subframes of DA, SA, length, LLC payload, padded to 4.
           Each is delivered before the next one's header gets overwritten.
           The A-MSDU bit is not covered by the CCMP MIC (no SPP A-MSDU), so
           drop what an attacker could build by flipping it (FragAttacks,
           CVE-2020-24588, as ieee80211_amsdu_to_8023s): group-addressed
           A-MSDUs, a first subframe DA that is really an LLC/SNAP header,
           and subframes not addressed to us. */
        static const UBYTE snap_da[6] = { 0xaa, 0xaa, 0x03, 0x00, 0x00, 0x00 };

        if((hdr[4] & 1) || (plen >= 6 && !memcmp(p, snap_da, 6)))
        {
            u->ru_Stats.BadData++;
            return;
        }
        while(plen >= ETH_HLEN)
        {
            ULONG sub = ((ULONG) p[12] << 8) | p[13], step;

            if(sub + ETH_HLEN > plen)
            {
                u->ru_Stats.BadData++;
                break;
            }
            if(!(p[0] & 1) && memcmp(p, u->ru_CurAddr, 6))
            {
                u->ru_Stats.BadData++;
                break;
            }
            CopyMem(p, da, 6);
            CopyMem(p + 6, sa, 6);
            rx_msdu(u, da, sa, p + ETH_HLEN, sub);
            step = (ETH_HLEN + sub + 3) & ~3UL;
            if(step >= plen)
                break;
            p += step;
            plen -= step;
        }
        return;
    }
    CopyMem(hdr + 4, da, 6);
    CopyMem(hdr + 16, sa, 6);
    rx_msdu(u, da, sa, p, plen);
}

/* ------------------------------------------------------------------ */
/* Block-ack reordering                                                */

/* a before b, modulo 4096 (ieee80211_sn_less) */
static BOOL sn_less(UWORD a, UWORD b)
{
    return ((a - b) & 0xfff) > 0x800;
}

BOOL rtw_rx_reorder_start(struct RtwUnit *u, UBYTE tid, UWORD size, UWORD ssn)
{
    struct RtwReorder *r;

    rtw_rx_reorder_stop(u, tid, TRUE);
    if(!size || size > RTW_REORDER_MAX)
        size = RTW_REORDER_MAX;
    if(!(r = AllocVec(sizeof(*r), MEMF_PUBLIC|MEMF_CLEAR)))
        return FALSE;
    if(!(r->rr_Buf = AllocVec((ULONG) size * RTW_REORDER_SLOT, MEMF_PUBLIC)))
    {
        FreeVec(r);
        return FALSE;
    }
    r->rr_Size = size;
    r->rr_Head = ssn & 0xfff;
    u->ru_Reorder[tid] = r;
    return TRUE;
}

/* deliver: hand what is held to the readers (DELBA), else drop it (leave) */
void rtw_rx_reorder_stop(struct RtwUnit *u, UBYTE tid, BOOL deliver)
{
    struct RtwReorder *r = u->ru_Reorder[tid & 7];
    UWORD i, slot;

    if(!r)
        return;
    u->ru_Reorder[tid & 7] = NULL;
    for(i = 0; deliver && r->rr_Stored && i < r->rr_Size; i++)
    {
        slot = (r->rr_Head + i) % r->rr_Size;
        if(r->rr_Len[slot])
        {
            r->rr_Stored--;
            rx_mpdu(u, r->rr_Buf + (ULONG) slot * RTW_REORDER_SLOT, r->rr_Len[slot], r->rr_HdrLen[slot]);
        }
    }
    FreeVec(r->rr_Buf);
    FreeVec(r);
}

/* deliver the held MPDUs from the head on, up to the first gap */
static void reorder_release_ready(struct RtwUnit *u, struct RtwReorder *r)
{
    UWORD slot;

    while(r->rr_Stored && r->rr_Len[slot = r->rr_Head % r->rr_Size])
    {
        ULONG len = r->rr_Len[slot];

        r->rr_Len[slot] = 0;
        r->rr_Stored--;
        r->rr_Head = (r->rr_Head + 1) & 0xfff;
        rx_mpdu(u, r->rr_Buf + (ULONG) slot * RTW_REORDER_SLOT, len, r->rr_HdrLen[slot]);
    }
}

/* move the head to sn, delivering what is held before it (gaps skipped) */
static void reorder_release_to(struct RtwUnit *u, struct RtwReorder *r, UWORD sn)
{
    while(sn_less(r->rr_Head, sn))
    {
        UWORD slot = r->rr_Head % r->rr_Size;
        ULONG len = r->rr_Len[slot];

        r->rr_Head = (r->rr_Head + 1) & 0xfff;
        if(len)
        {
            r->rr_Len[slot] = 0;
            r->rr_Stored--;
            rx_mpdu(u, r->rr_Buf + (ULONG) slot * RTW_REORDER_SLOT, len, r->rr_HdrLen[slot]);
        }
    }
}

/* An MPDU of a block-ack session: delivered in order, held for the
   frames before it, or dropped (old, duplicate, too long to hold). */
static void reorder_mpdu(struct RtwUnit *u, struct RtwReorder *r, UBYTE *hdr, ULONG len,
                         ULONG hdrlen, UWORD sn)
{
    UWORD slot;

    if(sn_less(sn, r->rr_Head))
    {
        u->ru_RxReorderOld++;                 /* already delivered or given up */
        return;
    }
    /* beyond the window: move it so sn is its last slot */
    if(!sn_less(sn, (r->rr_Head + r->rr_Size) & 0xfff))
        reorder_release_to(u, r, (sn - r->rr_Size + 1) & 0xfff);

    if(sn == r->rr_Head && !r->rr_Stored)
    {
        /* the usual case: in order, nothing held */
        r->rr_Head = (r->rr_Head + 1) & 0xfff;
        rx_mpdu(u, hdr, len, hdrlen);
        return;
    }
    slot = sn % r->rr_Size;
    if(len > RTW_REORDER_SLOT)
    {
        u->ru_Stats.BadData++;
        return;
    }
    if(r->rr_Len[slot])
    {
        u->ru_RxDup++;
        return;
    }
    CopyMem(hdr, r->rr_Buf + (ULONG) slot * RTW_REORDER_SLOT, len);
    r->rr_Len[slot] = len;
    r->rr_HdrLen[slot] = hdrlen;
    if(!r->rr_Stored++)
        r->rr_TickMark = u->ru_ReorderTick;
    reorder_release_ready(u, r);
}

/* Anything held? The unit task runs the reorder clock only meanwhile. */
BOOL rtw_rx_reorder_pending(struct RtwUnit *u)
{
    UBYTE tid;

    for(tid = 0; tid < 8; tid++)
        if(u->ru_Reorder[tid] && u->ru_Reorder[tid]->rr_Stored)
            return TRUE;
    return FALSE;
}

/* Reorder clock tick. Gaps the AP gave up on (retry limit, no BAR seen
   here) are skipped after RTW_REORDER_TIMEOUT_TICKS: deliver what is held.
   Returns TRUE while something is still held. */
BOOL rtw_rx_reorder_tick(struct RtwUnit *u)
{
    UBYTE tid;
    BOOL more = FALSE;

    u->ru_ReorderTick++;
    for(tid = 0; tid < 8; tid++)
    {
        struct RtwReorder *r = u->ru_Reorder[tid];
        ULONG held;

        if(!r || !r->rr_Stored)
            continue;
        held = u->ru_ReorderTick - r->rr_TickMark;
        if(held < RTW_REORDER_TIMEOUT_TICKS)
        {
            more = TRUE;
            continue;
        }
        if(held > u->ru_RxReorderHoldMax)
            u->ru_RxReorderHoldMax = held;
        while(r->rr_Stored && !r->rr_Len[r->rr_Head % r->rr_Size])
            r->rr_Head = (r->rr_Head + 1) & 0xfff;
        u->ru_RxReorderTimeout++;
        reorder_release_ready(u, r);
        if(r->rr_Stored)
        {
            r->rr_TickMark = u->ru_ReorderTick;
            more = TRUE;
        }
    }
    return more;
}

static void rtw_rx_data(struct RtwUnit *u, UBYTE *hdr, ULONG len, BOOL decrypted)
{
    UBYTE fc0 = hdr[0], fc1 = hdr[1], subtype = fc0 >> 4;
    BOOL qos = (subtype & 0x8) != 0;
    ULONG hdrlen, idx;
    UWORD seqctrl;
    struct RtwReorder *r;

    if(subtype & 0x4)                         /* null / CF frames carry no data */
        return;
    if((fc1 & (FC1_TODS | FC1_FROMDS)) != FC1_FROMDS)
        return;
    if(!u->ru_Associated || memcmp(hdr + 10, u->ru_Bssid, 6))
        return;
    /* addr1 = DA: ours, or group addressed */
    if(!(hdr[4] & 1) && memcmp(hdr + 4, u->ru_CurAddr, 6))
        return;
    /* our own broadcasts relayed back by the AP */
    if((hdr[4] & 1) && !memcmp(hdr + 16, u->ru_CurAddr, 6))
        return;

    hdrlen = 24;
    if(qos)
    {
        hdrlen += 2;
        if(fc1 & FC1_ORDER)
            hdrlen += 4;                      /* HT control */
    }
    if(len < hdrlen + 4)
    {
        u->ru_Stats.BadData++;
        return;
    }

    /* duplicates: retransmission with the same sequence control */
    seqctrl = hdr[22] | ((UWORD) hdr[23] << 8);
    idx = qos ? (hdr[24] & 0xf) : 16;
    if((fc1 & FC1_RETRY) && u->ru_RxSeq[idx] == seqctrl)
    {
        u->ru_RxDup++;
        return;
    }
    u->ru_RxSeq[idx] = seqctrl;

    /* no fragment reassembly yet */
    if((fc1 & FC1_MOREFRAG) || (seqctrl & 0xf))
    {
        u->ru_RxFrag++;
        return;
    }
    if(fc1 & FC1_PROTECTED)
    {
        const UBYTE *iv = hdr + hdrlen;

        if(!decrypted)
        {
            u->ru_RxUndecrypted++;
            return;
        }
        if(len < hdrlen + 8 + 8 + 4 || !(iv[3] & 0x20))
        {
            u->ru_Stats.BadData++;
            return;
        }
    }
    else if(u->ru_Wpa && u->ru_TxKey)
    {
        /* keys are installed: unprotected data is not accepted any more */
        u->ru_RxUndecrypted++;
        return;
    }

    /* unicast QoS data of a TID with a block-ack session: in sequence */
    if(qos && !(hdr[4] & 1) && idx < 8 && (r = u->ru_Reorder[idx]))
    {
        reorder_mpdu(u, r, hdr, len, hdrlen, seqctrl >> 4);
        return;
    }
    rx_mpdu(u, hdr, len, hdrlen);
}

static void rtw_rx_frame(struct RtwUnit *u, UBYTE *hdr, ULONG len, LONG dbm, BOOL decrypted)
{
    if(len < 24 + 4)
        return;
    switch((hdr[0] >> 2) & 3)
    {
        case 0:                                /* management */
            if(u->ru_Scanning)
                rtw_scan_rx_mgmt(u, hdr, len, dbm);
            else
                rtw_sta_rx_mgmt(u, hdr, len, dbm);
            break;
        case 2:                                /* data */
            if(!u->ru_Scanning)
                rtw_rx_data(u, hdr, len, decrypted);
            break;
    }
}

/* One bulk IN transfer: several packets when RX aggregation is on,
   each 8-byte aligned (rtw_usb_rx_handler). */
static BOOL rtw_rx_parse(struct RtwUnit *u, UBYTE *buf, ULONG len, ULONG *tail)
{
    UBYTE *d = buf;

    while(d + RX_DESC_SZ <= buf + len)
    {
        ULONG w0 = le32(d), w2 = le32(d + 8);
        ULONG pkt_len  = w0 & 0x3fff;
        ULONG drv_info = ((w0 >> 16) & 0xf) * 8;
        ULONG shift    = (w0 >> 24) & 0x3;
        ULONG offset   = RX_DESC_SZ + drv_info + shift;
        ULONG total    = offset + pkt_len;

        /* The BCM2711 xHCI driver of Poseidon 6.2 can report a longer
           transfer than was received; the rest of the buffer is then
           whatever was there before. A zero-length descriptor ends it. */
        if(pkt_len == 0)
        {
            u->ru_RxShort++;
            return FALSE;
        }
        if(d + total > buf + len)
        {
            /* the frame goes on in the next transfer */
            if(tail && total <= RTW_RX_CARRY_MAX)
            {
                *tail = (ULONG) (d - buf);
                return TRUE;
            }
            u->ru_RxBadDesc++;
            if(++u->ru_RxBad <= 6)
                psdAddErrorMsg(RETURN_WARN, (STRPTR) rtw_libname,
                               "RX bad desc at %ld/%ld: w0=%08lx w2=%08lx total=%ld",
                               (ULONG) (d - buf), len, w0, w2, total);
            return FALSE;
        }
        if(w2 & BIT(28))
            rtw_rx_c2h(u, d + offset, pkt_len);
        else if(w0 & BIT(14))
            u->ru_RxCrc++;
        else
        {
            /* PHY status (rtw8822b query_phy_status): page 0 = CCK, 1 = OFDM */
            LONG dbm = -128;
            if((w0 & BIT(26)) && drv_info >= 8)
            {
                const UBYTE *phy = d + RX_DESC_SZ + shift;
                LONG a = (LONG) phy[1] - 110, b = (LONG) phy[2] - 110;
                if((phy[0] & 0xf) == 0)      dbm = a;
                else if((phy[0] & 0xf) == 1)
                {
                    dbm = a > b ? a : b;
                    u->ru_PwrSum[0] += phy[1];
                    u->ru_PwrSum[1] += phy[2];
                    u->ru_PwrCnt++;
                }
                if(dbm < -120) dbm = -120;
            }
            u->ru_RxFrames++;
            if(pkt_len < 24)
            {
                const UBYTE *p = d + offset;
                ULONG q[6], k;

                u->ru_RxCls[6]++;
                if(u->ru_ShortLogged < 8 && u->ru_Stats.PacketsSent > 300)   /* those that come with our traffic */
                {
                    u->ru_ShortLogged++;
                    for(k = 0; k < 6; k++)      /* first 24 bytes, zero padded */
                        q[k] = (k * 4 + 0 < pkt_len ? (ULONG) p[k * 4] << 24 : 0) |
                               (k * 4 + 1 < pkt_len ? (ULONG) p[k * 4 + 1] << 16 : 0) |
                               (k * 4 + 2 < pkt_len ? (ULONG) p[k * 4 + 2] << 8 : 0) |
                               (k * 4 + 3 < pkt_len ? (ULONG) p[k * 4 + 3] : 0);
                    psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname,
                                   "short RX: len %ld w0 %08lx w2 %08lx data %08lx %08lx %08lx %08lx %08lx %08lx",
                                   pkt_len, w0, w2, q[0], q[1], q[2], q[3], q[4], q[5]);
                }
            }
            else
            {
                UBYTE ftype = (d[offset] >> 2) & 3;

                if(ftype == 0)      u->ru_RxCls[0]++;
                else if(ftype == 1) u->ru_RxCls[1]++;
                else if(d[offset] & 0x40) u->ru_RxCls[5]++;
                else if(d[offset + 4] & 1) u->ru_RxCls[3]++;
                else if(!memcmp(d + offset + 4, u->ru_CurAddr, 6)) u->ru_RxCls[2]++;
                else u->ru_RxCls[4]++;
            }
            /* data frames from our AP: which rate it chose for us (desc w3 RX_RATE) */
            if(u->ru_Associated && pkt_len >= 24 && ((d[offset] >> 2) & 3) == 2 &&
               !memcmp(d + offset + 10, u->ru_Bssid, 6))
            {
                UBYTE rate = le32(d + 12) & 0x7f;

                u->ru_ApRates[rate < 4 ? 0 : rate < 12 ? 1 : rate < 20 ? 2 : rate < 28 ? 3 : 4]++;
                if(rate > u->ru_ApRateMax)
                    u->ru_ApRateMax = rate;
            }
            /* ENC_TYPE set, not left for software, no ICV error */
            rtw_rx_frame(u, d + offset, pkt_len, dbm,
                         ((w0 >> 20) & 7) && !(w0 & BIT(27)) && !(w0 & BIT(15)));
        }
        d += (total + 7) & ~7;
    }
    /* a few bytes of the next descriptor at the end (the buffer is zeroed
       past the data, so zeros are just padding) */
    if(tail && d < buf + len)
    {
        UBYTE *p;

        for(p = d; p < buf + len; p++)
            if(*p)
            {
                *tail = (ULONG) (d - buf);
                return TRUE;
            }
    }
    return FALSE;
}

/* Finish the frame left over from the previous transfer with the start of
   this one. Returns where parsing of the buffer goes on. */
static ULONG rtw_rx_stitch(struct RtwUnit *u, UBYTE *buf, ULONG len)
{
    ULONG have = u->ru_RxCarryLen, pos = 0, n, w0, total;
    UBYTE *c = u->ru_RxCarry;

    u->ru_RxCarryLen = 0;
    if(have < RX_DESC_SZ)
    {
        n = RX_DESC_SZ - have;
        if(n > len)
            n = len;
        CopyMem(buf, c + have, n);
        have += n;
        pos = n;
        if(have < RX_DESC_SZ)
        {
            u->ru_RxCarryLen = have;
            return len;
        }
    }
    w0 = le32(c);
    total = RX_DESC_SZ + ((w0 >> 16) & 0xf) * 8 + ((w0 >> 24) & 3) + (w0 & 0x3fff);
    if(!(w0 & 0x3fff) || total > RTW_RX_CARRY_MAX || total < have)
    {
        u->ru_RxBadDesc++;                   /* out of step: parse as it comes */
        return 0;
    }
    n = total - have;
    if(n > len - pos)
        n = len - pos;
    CopyMem(buf + pos, c + have, n);
    have += n;
    pos += n;
    if(have < total)
    {
        u->ru_RxCarryLen = have;
        return len;
    }
    rtw_rx_parse(u, c, total, NULL);
    u->ru_RxStitched++;
    pos += ((total + 7) & ~7UL) - total;     /* the next descriptor is 8-aligned */
    return pos > len ? len : pos;
}

static void rtw_rx_buffer(struct RtwUnit *u, UBYTE *buf, ULONG len)
{
    ULONG pos = 0, tail;

    if(u->ru_RxCarryLen)
        pos = rtw_rx_stitch(u, buf, len);
    if(pos < len && rtw_rx_parse(u, buf + pos, len - pos, &tail))
    {
        tail += pos;
        u->ru_RxCarryLen = len - tail;
        CopyMem(buf + tail, u->ru_RxCarry, u->ru_RxCarryLen);
    }
}

/* ------------------------------------------------------------------ */
/* Transfers                                                           */

static void rtw_rx_submit(struct RtwUnit *u, UWORD i)
{
    psdSendPipe(u->ru_RxPipe[i], u->ru_RxBuf[i], RTW_RX_READ);
    u->ru_RxPending[i] = TRUE;
}

BOOL rtw_rx_start(struct RtwUnit *u)
{
    UWORD i;

    if(u->ru_RxRunning)
        return TRUE;
    for(i = 0; i < RTW_RX_XFERS; i++)
        if(!u->ru_RxPipe[i] || !u->ru_RxBuf[i])
            return FALSE;
    rtw_rx_reset_seq(u);
    u->ru_RxCarryLen = 0;
    u->ru_RxErrRun = 0;
    u->ru_RxRunning = TRUE;
    for(i = 0; i < RTW_RX_XFERS; i++)
        if(!u->ru_RxPending[i])
            rtw_rx_submit(u, i);
    return TRUE;
}

void rtw_rx_stop(struct RtwUnit *u)
{
    UWORD i;

    u->ru_RxRunning = FALSE;
    for(i = 0; i < RTW_RX_XFERS; i++)
    {
        if(u->ru_RxPending[i])
        {
            /* also takes a completed but not yet fetched message off the port */
            if(!rtw_pipe_abort(u, u->ru_RxPipe[i]))
            {
                u->ru_RxPipe[i] = NULL; /* leaked with its buffer: the device may still write it */
                u->ru_RxMem[i] = NULL;
                u->ru_RxBuf[i] = NULL;
            }
            u->ru_RxPending[i] = FALSE;
        }
    }
}

/* Handle a message from the task port. FALSE if it is not one of ours. */
BOOL rtw_rx_complete(struct RtwUnit *u, struct PsdPipe *pp)
{
    LONG ioerr;
    UWORD i;

    for(i = 0; i < RTW_RX_XFERS; i++)
        if(u->ru_RxPipe[i] == pp)
            break;
    if(i == RTW_RX_XFERS || !u->ru_RxPending[i])
        return FALSE;
    u->ru_RxPending[i] = FALSE;

    if(!(ioerr = psdGetPipeError(pp)))
    {
        u->ru_RxErrRun = 0;
        u->ru_RxXfers++;
        ULONG actual = psdGetPipeActual(pp);

        /* the xHCI driver can report more than was received; never parse
           (and write into) anything past the buffer */
        if(actual > RTW_RXBUF_SIZE)
        {
            if(++u->ru_RxBad <= 6)
                psdAddErrorMsg(RETURN_WARN, (STRPTR) rtw_libname,
                               "Bulk IN reported %ld bytes for a %ld byte buffer.",
                               actual, (ULONG) RTW_RXBUF_SIZE);
            actual = RTW_RXBUF_SIZE;
        }
        if(actual)
        {
            u->ru_RxEmptyRun = 0;
            rtw_rx_buffer(u, u->ru_RxBuf[i], actual);
            /* what is past the real data on the next, shorter transfer must
               not parse as the frames of this one */
            memset(u->ru_RxBuf[i], 0, actual);
        } else {
            /* empty completions can come back to back from the host
               controller; resubmitting at once would starve the system */
            u->ru_RxEmpty++;
            if(++u->ru_RxEmptyRun > 4)
                psdDelayMS(2);
        }
    }
    else if(u->ru_RxRunning)
    {
        u->ru_Stats.Overruns++;
        if(++u->ru_RxErrRun <= 3)
            psdAddErrorMsg(RETURN_WARN, (STRPTR) rtw_libname, "Bulk IN error %s (%ld)",
                           psdNumToStr(NTS_IOERR, ioerr, "unknown"), ioerr);
        if(u->ru_RxErrRun >= RX_ERR_LIMIT)
        {
            psdAddErrorMsg(RETURN_FAIL, (STRPTR) rtw_libname,
                           "Receive stopped after %ld bulk IN errors.", (ULONG) u->ru_RxErrRun);
            u->ru_RxRunning = FALSE;
        } else {
            psdDelayMS(10);
        }
    }

    if(u->ru_RxRunning)
        rtw_rx_submit(u, i);
    return TRUE;
}

/* Process every finished transfer; returns how many there were. */
ULONG rtw_rx_poll(struct RtwUnit *u)
{
    struct PsdPipe *pp;
    ULONG n = 0;

    while((pp = (struct PsdPipe *) GetMsg(u->ru_TaskMsgPort)))
        if(rtw_rx_complete(u, pp) || rtw_tx_complete(u, pp))
            n++;
    return n;
}
