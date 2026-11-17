/*
 * Passive scan: tune each channel, keep one bulk IN read pending, parse RX
 * descriptors (rtw_rx_query_rx_desc / rtw_usb_rx_handler) and collect
 * beacons / probe responses into u->ru_Nets.
 */

#include "common.h"
#include "rtw.h"
#include "reg.h"

#include <proto/dos.h>

#define ps u->ru_PsdBase

#define RX_DESC_SZ 24

static inline ULONG le32(const UBYTE *p)
{
    return (ULONG) p[0] | ((ULONG) p[1] << 8) | ((ULONG) p[2] << 16) | ((ULONG) p[3] << 24);
}

static const UBYTE scan_channels[] =
{
    1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13,
    36, 40, 44, 48, 52, 56, 60, 64,
    100, 104, 108, 112, 116, 120, 124, 128, 132, 136, 140,
    149, 153, 157, 161, 165
};

struct ScanCtx
{
    const char *ssid_filter;
    ULONG frames, c2h, bad, xfers;
};

static void handle_frame(struct RtwUnit *u, struct ScanCtx *ctx, const UBYTE *hdr, ULONG len, LONG dbm)
{
    const UBYTE *body, *ie, *end;
    struct RtwNet *n = NULL;
    UBYTE subtype, ssid_len = 0, ds = 0;
    const UBYTE *ssid = NULL;
    ULONG i;

    if(len < 24 + 12 + 4)
        return;
    if(((hdr[0] >> 2) & 3) != 0)     /* management only */
        return;
    subtype = hdr[0] >> 4;
    if(subtype != 8 && subtype != 5) /* beacon, probe response */
        return;

    body = hdr + 24;
    end = hdr + len - 4;             /* strip FCS */
    for(ie = body + 12; ie + 2 <= end && ie + 2 + ie[1] <= end; ie += 2 + ie[1])
    {
        if(ie[0] == 0 && ie[1] <= 32) { ssid = ie + 2; ssid_len = ie[1]; }
        else if(ie[0] == 3 && ie[1] == 1) ds = ie[2];
    }

    if(ctx->ssid_filter && ctx->ssid_filter[0])
    {
        ULONG fl = strlen(ctx->ssid_filter);
        if(!ssid || fl != ssid_len || memcmp(ssid, ctx->ssid_filter, fl))
            return;
    }

    for(i = 0; i < u->ru_NumNets; i++)
    {
        if(!memcmp(u->ru_Nets[i].bssid, hdr + 16, 6))
        {
            n = &u->ru_Nets[i];
            break;
        }
    }
    if(!n)
    {
        ULONG ie_len = end - (body + 12);

        if(u->ru_NumNets >= RTW_MAX_NETS)
            return;
        n = &u->ru_Nets[u->ru_NumNets++];
        memset(n, 0, sizeof(*n) - RTW_MAX_IES);
        CopyMem((APTR) (hdr + 16), n->bssid, 6);
        n->dbm = -128;
        n->beacon_int = body[8] | (body[9] << 8);
        n->capab = body[10] | (body[11] << 8);
        n->channel = ds ? ds : u->ru_Channel;
        n->ssid_len = ssid_len;
        if(ssid)
            CopyMem((APTR) ssid, n->ssid, ssid_len);
        n->ssid[ssid_len] = 0;
        if(ie_len > RTW_MAX_IES)
            ie_len = RTW_MAX_IES;
        n->ie_len = ie_len;
        CopyMem((APTR) (body + 12), n->ies, ie_len);
    }
    n->count++;
    if(dbm > n->dbm)
        n->dbm = dbm;
}

static void parse_rx_buffer(struct RtwUnit *u, struct ScanCtx *ctx, const UBYTE *buf, ULONG len)
{
    const UBYTE *d = buf;

    while(d + RX_DESC_SZ <= buf + len)
    {
        ULONG w0 = le32(d), w2 = le32(d + 8);
        ULONG pkt_len  = w0 & 0x3fff;
        ULONG drv_info = ((w0 >> 16) & 0xf) * 8;
        ULONG shift    = (w0 >> 24) & 0x3;
        ULONG offset   = RX_DESC_SZ + drv_info + shift;
        ULONG total    = offset + pkt_len;

        if(pkt_len == 0 || d + total > buf + len)
        {
            ctx->bad++;
            break;
        }
        if(w2 & BIT(28))
            ctx->c2h++;
        else if(!(w0 & BIT(14)))       /* skip CRC errors */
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
            handle_frame(u, ctx, d + offset, pkt_len, dbm);
            ctx->frames++;
        }
        d += (total + 7) & ~7;
    }
}

static ULONG now_ticks(struct Library *DOSBase)
{
    struct DateStamp ds;
    DateStamp(&ds);
    return (ULONG) ds.ds_Minute * 60 * TICKS_PER_SECOND + ds.ds_Tick;
}

/* Full passive sweep; results in u->ru_Nets / u->ru_NumNets. */
LONG rtw_scan(struct RtwUnit *u, const char *ssid_filter)
{
    struct Library *DOSBase;
    struct ScanCtx ctx;
    ULONG c, t_start;
    UBYTE home = u->ru_Channel;
    LONG ioerr;

    if(!u->ru_EPInPipe || !u->ru_ChipUp)
        return RTW_EINVAL;
    if(!u->ru_Nets && !(u->ru_Nets = AllocVec(sizeof(struct RtwNet) * RTW_MAX_NETS, MEMF_PUBLIC|MEMF_CLEAR)))
        return RTW_ENOMEM;
    if(!(DOSBase = OpenLibrary("dos.library", 39)))
        return RTW_EINVAL;

    memset(&ctx, 0, sizeof(ctx));
    ctx.ssid_filter = ssid_filter;
    u->ru_NumNets = 0;
    t_start = now_ticks(DOSBase);

    /* one read always pending on the bulk IN pipe; completions arrive on
       the task message port, register I/O (psdDoPipe) is unaffected */
    psdSendPipe(u->ru_EPInPipe, u->ru_RxBuf, RTW_RXBUF_SIZE);

    for(c = 0; c < sizeof(scan_channels); c++)
    {
        ULONG t0, dwell;
        struct PsdPipe *pp;

        rtw_set_channel(u, scan_channels[c], RTW_CHANNEL_WIDTH_20);
        if(u->ru_RegErrors)
            break;

        /* dwell 500 ms on 2.4 GHz, 250 ms on 5 GHz (beacon interval ~102 ms) */
        dwell = IS_CH_2G_BAND(scan_channels[c]) ? (TICKS_PER_SECOND / 2) : (TICKS_PER_SECOND / 4);
        t0 = now_ticks(DOSBase);
        while(now_ticks(DOSBase) - t0 < dwell)
        {
            if(!(pp = (struct PsdPipe *) GetMsg(u->ru_TaskMsgPort)))
            {
                psdDelayMS(2);
                continue;
            }
            if(pp != u->ru_EPInPipe)
                continue;

            if(!(ioerr = psdGetPipeError(pp)))
            {
                ctx.xfers++;
                parse_rx_buffer(u, &ctx, u->ru_RxBuf, psdGetPipeActual(pp));
            } else {
                psdAddErrorMsg(RETURN_WARN, (STRPTR) rtw_libname, "Bulk IN error %s (%ld)",
                               psdNumToStr(NTS_IOERR, ioerr, "unknown"), ioerr);
                psdDelayMS(10);
            }
            psdSendPipe(u->ru_EPInPipe, u->ru_RxBuf, RTW_RXBUF_SIZE);
        }
    }

    psdAbortPipe(u->ru_EPInPipe);
    psdWaitPipe(u->ru_EPInPipe);

    if(home)
        rtw_set_channel(u, home, RTW_CHANNEL_WIDTH_20);

    psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname,
                   "Scan: %ld ms, %ld frames, %ld networks",
                   (now_ticks(DOSBase) - t_start) * 1000 / TICKS_PER_SECOND,
                   ctx.frames, u->ru_NumNets);
    CloseLibrary(DOSBase);
    return RTW_OK;
}
