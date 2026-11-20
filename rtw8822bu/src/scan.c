/*
 * Passive scan: tune each channel and collect beacons / probe responses
 * that the receive path (rx.c) hands over into u->ru_Nets.
 */

#include "common.h"
#include "rtw.h"
#include "reg.h"

#include <proto/dos.h>

#define ps u->ru_PsdBase

static const UBYTE scan_channels[] =
{
    1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13,
    36, 40, 44, 48, 52, 56, 60, 64,
    100, 104, 108, 112, 116, 120, 124, 128, 132, 136, 140,
    149, 153, 157, 161, 165
};

/* Beacon / probe response seen while scanning (called from rx.c). */
void rtw_scan_rx_mgmt(struct RtwUnit *u, const UBYTE *hdr, ULONG len, LONG dbm)
{
    const UBYTE *body, *ie, *end;
    struct RtwNet *n = NULL;
    UBYTE subtype, ssid_len = 0, ds = 0;
    const UBYTE *ssid = NULL;
    const char *filter = u->ru_ScanSsid;
    ULONG i;

    if(len < 24 + 12 + 4 || !u->ru_Nets)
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

    if(filter && filter[0])
    {
        ULONG fl = strlen(filter);
        if(!ssid || fl != ssid_len || memcmp(ssid, filter, fl))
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
        n->ie_full = ie_len;
        if(ie_len > RTW_MAX_IES)
            ie_len = RTW_MAX_IES;
        n->ie_len = ie_len;
        CopyMem((APTR) (body + 12), n->ies, ie_len);
    }
    n->count++;
    if(dbm > n->dbm)
        n->dbm = dbm;
}

static ULONG now_ticks(struct Library *DOSBase)
{
    struct DateStamp ds;
    DateStamp(&ds);
    return (ULONG) ds.ds_Minute * 60 * TICKS_PER_SECOND + ds.ds_Tick;
}

#define SCAN_DIG_TICKS (TICKS_PER_SECOND / 10)    /* scan IGI check every ~100 ms */

/* Full passive sweep; results in u->ru_Nets / u->ru_NumNets.
   Blocks the unit task for the whole sweep (~22 s). */
LONG rtw_scan(struct RtwUnit *u, const char *ssid_filter)
{
    return rtw_scan_channels(u, ssid_filter, scan_channels, sizeof(scan_channels));
}

/* Passive sweep of the given channels (the results replace the last ones). */
LONG rtw_scan_channels(struct RtwUnit *u, const char *ssid_filter, const UBYTE *chans, ULONG n)
{
    struct Library *DOSBase;
    ULONG c, t_start, frames0;
    UBYTE home = u->ru_Channel, home_bw = u->ru_ChanBw, home_idx = u->ru_ChanIdx;

    if(!u->ru_ChipUp || !u->ru_RxRunning)
        return RTW_EINVAL;
    if(!u->ru_Nets && !(u->ru_Nets = AllocVec(sizeof(struct RtwNet) * RTW_MAX_NETS, MEMF_PUBLIC|MEMF_CLEAR)))
        return RTW_ENOMEM;
    if(!(DOSBase = OpenLibrary("dos.library", 39)))
        return RTW_EINVAL;

    /* drop what was received on the home channel before the sweep */
    rtw_rx_poll(u);
    u->ru_ScanSsid = ssid_filter;
    u->ru_NumNets = 0;
    u->ru_Scanning = TRUE;
    rtw_dig_max_coverage(u);                   /* rtw_ops_sw_scan_start */
    if(u->ru_Associated)
        rtw_write32_clr(u, REG_RCR, BIT(7));   /* CBSSID_BCN: beacons of all BSSes; CBSSID_DATA stays */
    frames0 = u->ru_RxFrames;
    t_start = now_ticks(DOSBase);

    for(c = 0; c < n && u->ru_RxRunning; c++)
    {
        ULONG t0, t, t_dig, dwell;

        rtw_set_channel(u, chans[c], RTW_CHANNEL_WIDTH_20);
        if(u->ru_RegErrors)
            break;
        /* frames still in flight were received on the previous channel */
        rtw_rx_poll(u);
        rtw_dig_scan_channel(u, chans[c]);

        /* dwell 1 s on 2.4 GHz (500 ms missed weak APs on a busy channel 1),
           250 ms on 5 GHz (beacon interval ~102 ms) */
        dwell = IS_CH_2G_BAND(chans[c]) ? TICKS_PER_SECOND : (TICKS_PER_SECOND / 4);
        t0 = now_ticks(DOSBase);
        t_dig = t0;
        while((t = now_ticks(DOSBase)) - t0 < dwell)
        {
            if(t - t_dig >= SCAN_DIG_TICKS)
            {
                t_dig = t;
                rtw_dig_scan_track(u);
            }
            rtw_rx_poll(u);
            psdDelayMS(2);              /* always sleep: with frames flowing the loop used to spin
                                           at priority 5 and starve the system for the whole sweep */
        }
        rtw_dig_scan_next(u);
    }

    u->ru_Scanning = FALSE;
    u->ru_ScanSsid = NULL;
    rtw_dig_reset(u);                          /* rtw_ops_sw_scan_complete */

    if(home)
        rtw_set_channel_wide(u, home, home_bw, home_idx);
    if(u->ru_Associated)
        rtw_write32_set(u, REG_RCR, BIT(7));

    psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname,
                   "Scan (%ld ch): %ld ms, %ld frames, %ld networks (total %ld xfers, %ld empty, %ld CRC, %ld C2H, %ld short, %ld bad)",
                   n, (now_ticks(DOSBase) - t_start) * 1000 / TICKS_PER_SECOND,
                   u->ru_RxFrames - frames0, u->ru_NumNets,
                   u->ru_RxXfers, u->ru_RxEmpty, u->ru_RxCrc, u->ru_RxC2H, u->ru_RxShort, u->ru_RxBad);
    CloseLibrary(DOSBase);
    return RTW_OK;
}
