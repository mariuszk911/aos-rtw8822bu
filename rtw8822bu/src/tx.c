/*
 * Transmit: 48-byte TX descriptor (tx.c rtw_tx_fill_tx_desc,
 * rtw8822b_fill_txdesc_checksum) and the bulk OUT endpoint chosen from the
 * queue select like usb.c rtw_usb_parse() does with rqpn_table_8822b[3].
 * Frames go out synchronously from the unit task.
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

LONG rtw_tx_frame(struct RtwUnit *u, const struct RtwTxInfo *ti, const UBYTE *frame, ULONG len)
{
    /* frames built inside ru_TxBuf get their descriptor right in front */
    BOOL inplace = frame >= u->ru_TxBuf + TX_DESC_SIZE && frame < u->ru_TxBuf + RTW_TXBUF_SIZE;
    UBYTE *d = inplace ? (UBYTE *) frame - TX_DESC_SIZE : u->ru_TxBuf;
    UWORD csum = 0;
    ULONG i;
    LONG ioerr;
    UBYTE ep;

    if(d + TX_DESC_SIZE + len > u->ru_TxBuf + RTW_TXBUF_SIZE)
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
    put_le32(d + 8, (ti->report ? BIT(19) : 0) |                  /* SPE_RPT */
                    (ti->ampdu_en ? BIT(12) : 0) |                 /* AGG_EN */
                    ((ULONG) (ti->ampdu_density & 7) << 20));      /* AMPDU_DEN */
    put_le32(d + 12, (ti->use_rate ? BIT(8) : 0) | (ti->use_rate ? BIT(10) : 0) |
                     ((ULONG) (ti->ampdu_factor & 0x1f) << 17));   /* MAX_AGG_NUM */
    put_le32(d + 16, ti->rate & 0x7f);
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
#define QOS_HDR_LEN  26                    /* + QoS control */
#define CCMP_HDR_LEN 8
#define SNAP_LEN     8

/* Layout in ru_TxBuf: [desc 48][802.11 header 24/26][CCMP header 8][SNAP 8][payload].
   A shorter header (no QoS control, no encryption) and its descriptor
   start later, so the payload is always at the same place.
   Where the caller copies the payload of an Ethernet frame with this type: */
UBYTE *rtw_tx_data_buf(struct RtwUnit *u, UWORD type)
{
    return u->ru_TxBuf + TX_DESC_SIZE + QOS_HDR_LEN + CCMP_HDR_LEN +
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
    UBYTE *body = u->ru_TxBuf + TX_DESC_SIZE + QOS_HDR_LEN + CCMP_HDR_LEN;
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
    if(u->ru_BaState == BA_ON)
    {
        ti.ampdu_en = TRUE;
        ti.ampdu_factor = u->ru_AmpduFactor;
        ti.ampdu_density = u->ru_AmpduDensity;
    }
    /* CCX TX reports (ti.report, C2H 0x03, logged by rx.c) did not arrive
       on hardware with SPE_RPT alone; not requested until that is solved */
    /* without QoS control the descriptor would start 2 bytes off a 4-byte
       boundary; keep the USB buffer aligned as it always was */
    if((ULONG) (f - u->ru_TxBuf) & 3)
    {
        memmove(f - 2, f, len);
        f -= 2;
    }
    if(rtw_tx_frame(u, &ti, f, len))
        return RTW_EBUSY;
    u->ru_Stats.PacketsSent++;
    return RTW_OK;
}
