/*
 * Transmit: 48-byte TX descriptor (tx.c rtw_tx_fill_tx_desc,
 * rtw8822b_fill_txdesc_checksum) and the bulk OUT endpoint chosen from the
 * queue select like usb.c rtw_usb_parse() does with rqpn_table_8822b[3].
 * Frames go out synchronously from the unit task.
 */

#include "common.h"
#include "rtw.h"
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

LONG rtw_tx_frame(struct RtwUnit *u, const struct RtwTxInfo *ti, const UBYTE *frame, ULONG len)
{
    UBYTE *d = u->ru_TxBuf;
    UWORD csum = 0;
    ULONG i;
    LONG ioerr;
    UBYTE ep;

    if(len + TX_DESC_SIZE > RTW_TXBUF_SIZE)
        return RTW_EINVAL;
    ep = qsel_to_ep(u, ti->qsel);
    if(!u->ru_EPOutPipe[ep])
        return RTW_EINVAL;

    memset(d, 0, TX_DESC_SIZE);
    put_le32(d + 0, (len & 0xffff) | ((ULONG) TX_DESC_SIZE << 16) |
                    (ti->bmc ? BIT(24) : 0) | BIT(26) |            /* LS */
                    (ti->en_hwseq ? BIT(31) : 0));                 /* DISQSELSEQ */
    put_le32(d + 4, (ULONG) ti->macid | ((ULONG) (ti->qsel & 0x1f) << 8) |
                    ((ULONG) (ti->rate_id & 0x1f) << 16) |
                    ((ULONG) (ti->sec_type & 3) << 22));
    put_le32(d + 8, ti->report ? BIT(19) : 0);                    /* SPE_RPT */
    put_le32(d + 12, (ti->use_rate ? BIT(8) : 0) | (ti->use_rate ? BIT(10) : 0));
    put_le32(d + 16, ti->rate & 0x7f);
    put_le32(d + 24, ti->sn);                                     /* SW_DEFINE */
    put_le32(d + 28, 1UL << 24);                                  /* DMA_TXAGG_NUM */
    put_le32(d + 32, ti->en_hwseq ? BIT(15) : 0);
    put_le32(d + 36, ((ULONG) ti->seq & 0xfff) << 12);
    for(i = 0; i < 32; i += 2)
        csum ^= (UWORD) d[i] | ((UWORD) d[i + 1] << 8);
    d[28] = csum;
    d[29] = csum >> 8;

    if(frame != d + TX_DESC_SIZE)            /* data frames are built in place */
        CopyMem((APTR) frame, d + TX_DESC_SIZE, len);

    /* the pipe sends a zero-length packet after a multiple of the
       max packet size (URB_ZERO_PACKET in rtw88) */
    if((ioerr = psdDoPipe(u->ru_EPOutPipe[ep], d, TX_DESC_SIZE + len)))
    {
        u->ru_Stats.Overruns++;
        psdAddErrorMsg(RETURN_WARN, (STRPTR) rtw_libname, "Bulk OUT %ld failed: %s (%ld)",
                       (ULONG) ep, psdNumToStr(NTS_IOERR, ioerr, "unknown"), ioerr);
        return RTW_EBUSY;
    }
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
#define SNAP_LEN     8

/* Where the caller copies the payload of an Ethernet frame with this type
   (802.11 header and, for Ethernet II, the RFC 1042 SNAP header go before). */
UBYTE *rtw_tx_data_buf(struct RtwUnit *u, UWORD type)
{
    return u->ru_TxBuf + TX_DESC_SIZE + WLAN_HDR_LEN + (type > ETH_DATA_MAX ? SNAP_LEN : 0);
}

ULONG rtw_tx_data_max(void)
{
    return RTW_TXBUF_SIZE - TX_DESC_SIZE - WLAN_HDR_LEN - SNAP_LEN;
}

/* Send the payload placed at rtw_tx_data_buf(u, type) as a data frame to
   the AP: ToDS, addr1 = BSSID, addr2 = us, addr3 = Ethernet destination. */
LONG rtw_tx_data(struct RtwUnit *u, const UBYTE *da, UWORD type, ULONG plen)
{
    struct RtwTxInfo ti;
    UBYTE *f = u->ru_TxBuf + TX_DESC_SIZE;
    ULONG len = WLAN_HDR_LEN + plen;

    if(!u->ru_Associated)
        return RTW_EINVAL;

    memset(f, 0, WLAN_HDR_LEN);
    f[0] = 0x08;                          /* data */
    f[1] = 0x01;                          /* ToDS */
    CopyMem(u->ru_Bssid, f + 4, 6);
    CopyMem(u->ru_CurAddr, f + 10, 6);
    CopyMem((APTR) da, f + 16, 6);
    if(type > ETH_DATA_MAX)
    {
        UBYTE *snap = f + WLAN_HDR_LEN;
        snap[0] = 0xaa; snap[1] = 0xaa; snap[2] = 0x03;
        snap[3] = snap[4] = snap[5] = 0;
        snap[6] = type >> 8; snap[7] = type;
        len += SNAP_LEN;
    }

    /* rate adaptation by the firmware for MAC ID 0 (rtw_tx_data_pkt_info_update) */
    memset(&ti, 0, sizeof(ti));
    ti.qsel = TX_DESC_QSEL_TID0;          /* best effort */
    ti.macid = 0;
    ti.rate_id = u->ru_RateId;
    ti.rate = DESC_RATE6M;
    ti.en_hwseq = TRUE;
    /* CCX TX reports (ti.report, C2H 0x03, logged by rx.c) did not arrive
       on hardware with SPE_RPT alone; not requested until that is solved */
    if(rtw_tx_frame(u, &ti, f, len))
        return RTW_EBUSY;
    u->ru_Stats.PacketsSent++;
    return RTW_OK;
}
