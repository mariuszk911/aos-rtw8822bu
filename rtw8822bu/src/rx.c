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

void rtw_usb_rx_agg(struct RtwUnit *u, BOOL enable)
{
    UBYTE size = enable ? 0x5 : 0x0, timeout = enable ? 0x20 : 0x1;

    rtw_write8_set(u, REG_TXDMA_PQ_MAP, BIT_RXDMA_AGG_EN);
    rtw_write8_clr(u, REG_RXDMA_AGG_PG_TH + 3, BIT(7));
    rtw_write16(u, REG_RXDMA_AGG_PG_TH, (UWORD) size | ((UWORD) timeout << 8));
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
static void rtw_rx_data(struct RtwUnit *u, UBYTE *hdr, ULONG len)
{
    UBYTE fc0 = hdr[0], fc1 = hdr[1], subtype = fc0 >> 4;
    BOOL qos = (subtype & 0x8) != 0;
    UBYTE da[6], sa[6];
    UBYTE *p, *eth;
    ULONG hdrlen, plen, idx;
    UWORD seqctrl;

    /* first data frames seen, whatever happens to them (bring-up aid) */
    if(++u->ru_RxDataSeen <= 8)
        psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname,
                       "RX data fc=%02lx%02lx len=%ld a1=%02lx:..:%02lx a2=%02lx:..:%02lx a3=%02lx:..:%02lx prot=%ld",
                       (ULONG) fc0, (ULONG) fc1, len,
                       (ULONG) hdr[4], (ULONG) hdr[9], (ULONG) hdr[10], (ULONG) hdr[15],
                       (ULONG) hdr[16], (ULONG) hdr[21], (ULONG) ((fc1 & FC1_PROTECTED) != 0));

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
    /* no A-MSDU deaggregation yet */
    if(qos && (hdr[24] & 0x80))
    {
        u->ru_Stats.BadData++;
        return;
    }
    /* hardware decryption comes with the security code */
    if(fc1 & FC1_PROTECTED)
    {
        u->ru_RxProtected++;
        return;
    }

    CopyMem(hdr + 4, da, 6);
    CopyMem(hdr + 16, sa, 6);
    p = hdr + hdrlen;
    plen = len - 4 - hdrlen;                  /* FCS is appended (BIT_APP_FCS) */

    /* RFC 1042 / bridge-tunnel SNAP header -> Ethernet II */
    if(plen >= 8 && p[0] == 0xaa && p[1] == 0xaa && p[2] == 0x03 &&
       p[3] == 0x00 && p[4] == 0x00 &&
       ((p[5] == 0x00 && !(p[6] == 0x80 && p[7] == 0xf3) && !(p[6] == 0x81 && p[7] == 0x37)) ||
        p[5] == 0xf8))
    {
        eth = p + 8 - ETH_HLEN;
        eth[12] = p[6];
        eth[13] = p[7];
        plen -= 8;
    } else {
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
    CopyMem(da, eth, 6);
    CopyMem(sa, eth + 6, 6);
    rtw_rx_deliver(u, eth, plen + ETH_HLEN);
}

static void rtw_rx_frame(struct RtwUnit *u, UBYTE *hdr, ULONG len, LONG dbm)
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
                rtw_rx_data(u, hdr, len);
            break;
    }
}

/* One bulk IN transfer: several packets when RX aggregation is on,
   each 8-byte aligned (rtw_usb_rx_handler). */
static void rtw_rx_buffer(struct RtwUnit *u, UBYTE *buf, ULONG len)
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
            break;
        }
        if(d + total > buf + len)
        {
            if(++u->ru_RxBad <= 6)
                psdAddErrorMsg(RETURN_WARN, (STRPTR) rtw_libname,
                               "RX bad desc at %ld/%ld: w0=%08lx w2=%08lx total=%ld",
                               (ULONG) (d - buf), len, w0, w2, total);
            break;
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
                else if((phy[0] & 0xf) == 1) dbm = a > b ? a : b;
                if(dbm < -120) dbm = -120;
            }
            u->ru_RxFrames++;
            rtw_rx_frame(u, d + offset, pkt_len, dbm);
        }
        d += (total + 7) & ~7;
    }
}

/* ------------------------------------------------------------------ */
/* Transfers                                                           */

static void rtw_rx_submit(struct RtwUnit *u, UWORD i)
{
    psdSendPipe(u->ru_RxPipe[i], u->ru_RxBuf[i], RTW_RXBUF_SIZE);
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
            psdAbortPipe(u->ru_RxPipe[i]);
            psdWaitPipe(u->ru_RxPipe[i]);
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
        rtw_rx_buffer(u, u->ru_RxBuf[i], psdGetPipeActual(pp));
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
        if(rtw_rx_complete(u, pp))
            n++;
    return n;
}
