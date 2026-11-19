/*
 * DIG: dynamic initial gain (rtw_phy_dig in phy.c) and the false-alarm
 * statistics it runs on (rtw8822b_false_alarm_statistics), ported from
 * Linux rtw88 (GPL-2.0 OR BSD-3-Clause, Copyright(c) 2018-2019 Realtek
 * Corporation).
 *
 * The initial gain index (IGI) sets the receiver's sensitivity. At the
 * power-on value 0x20 the OFDM detector triggers on noise ~15000 times a
 * second next to our AP, stays busy and misses real frames (beacons, ACKs).
 * Every watchdog tick the IGI moves up when false alarms are high and down
 * when they are low, bounded by the AP's signal strength.
 */

#include "common.h"
#include "rtw.h"
#include "reg.h"

#define ps u->ru_PsdBase

#define DIG_PERF_FA_TH_LOW        250
#define DIG_PERF_FA_TH_HIGH       500
#define DIG_PERF_FA_TH_EXTRA_HIGH 750
#define DIG_PERF_MAX              0x5a
#define DIG_PERF_MID              0x40
#define DIG_CVRG_FA_TH_LOW        2000
#define DIG_CVRG_FA_TH_HIGH       4000
#define DIG_CVRG_FA_TH_EXTRA_HIGH 5000
#define DIG_CVRG_MAX              0x2a
#define DIG_CVRG_MID              0x26
#define DIG_CVRG_MIN              0x1c
#define DIG_SCAN_MAX              0x3e     /* not rtw88: see rtw_dig_scan_channel() */
#define DIG_RSSI_GAIN_OFFSET      15
#define DIG_MIN_8822B             0x1c     /* rtw8822b_hw_spec.dig_min */

/* MAC RX report (REG_RXERR_RPT, as rtl8xxxu): counter type in bits 31:28 */
#define REG_RXERR_RPT      0x0664
#define RXERR_RPT_RST      BIT(27)
#define RXERR_RX_FULL_DROP 15

static ULONG clamp_ul(ULONG v, ULONG lo, ULONG hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

static void dig_write(struct RtwUnit *u, UBYTE igi)
{
    rtw_write32_mask(u, REG_RXIGI_A, 0x7f, igi);
    if(u->ru_RfPaths > 1)
        rtw_write32_mask(u, REG_RXIGI_B, 0x7f, igi);
}

static void dig_init(struct RtwUnit *u)
{
    UBYTE i;

    for(i = 0; i < 4; i++)
    {
        u->ru_IgiHist[i] = u->ru_IgiInit ? u->ru_IgiInit : 0x20;
        u->ru_FaHist[i] = 0;
    }
    u->ru_IgiBitmap = 0;
    u->ru_Damping = FALSE;
    u->ru_DigReady = TRUE;
}

/* scan: lowest IGI for the widest coverage; afterwards back to the last one */
void rtw_dig_max_coverage(struct RtwUnit *u)
{
    UBYTE now = u->ru_DigReady ? u->ru_IgiHist[0] : DIG_CVRG_MIN;

    /* scan IGI per band: the home channel's band starts a little below
       where the DIG is now, the other band at the minimum */
    u->ru_ScanIgi[0] = u->ru_ScanIgi[1] = DIG_CVRG_MIN;
    u->ru_ScanIgi[IS_CH_2G_BAND(u->ru_Channel) ? 0 : 1] =
        now >= DIG_CVRG_MIN + 4 ? now - 4 : DIG_CVRG_MIN;
    if(u->ru_IgiFixed)
        return;
    dig_write(u, DIG_CVRG_MIN);
}

/* Not in rtw88, which scans at DIG_CVRG_MIN: where the band is noisy
   (2.4 GHz here: 15000 OFDM false alarms a second at 0x1c) the detector
   then hears almost nothing (6 frames in a 22 s scan). Each channel
   starts a little below where the last one in the same band ended, and
   rtw_dig_scan_track() raises the IGI while the false alarms are high. */
#define SCAN_FA_HIGH       250      /* per check (~100 ms) = DIG_CVRG_FA_TH_EXTRA_HIGH / 2 s */
#define SCAN_FA_LOW        100      /* = DIG_CVRG_FA_TH_LOW / 2 s */
void rtw_dig_scan_channel(struct RtwUnit *u, UBYTE channel)
{
    UBYTE band = IS_CH_2G_BAND(channel) ? 0 : 1;

    u->ru_ScanBand = band;
    if(!u->ru_IgiFixed)
        dig_write(u, u->ru_ScanIgi[band]);
    rtw_rx_stats(u, FALSE);                    /* count from here */
}

void rtw_dig_scan_track(struct RtwUnit *u)
{
    ULONG fa = rtw_rx_stats(u, FALSE);
    UBYTE *igi = &u->ru_ScanIgi[u->ru_ScanBand];
    UBYTE next = *igi;

    if(u->ru_IgiFixed)
        return;
    if(fa > SCAN_FA_HIGH)
        next += 4;
    else if(fa > SCAN_FA_LOW)
        next += 2;
    if(next > DIG_SCAN_MAX)
        next = DIG_SCAN_MAX;
    if(next != *igi)
        dig_write(u, next);
    *igi = next;
}

/* the next channel of this band starts 4 below where this one got to */
void rtw_dig_scan_next(struct RtwUnit *u)
{
    UBYTE *igi = &u->ru_ScanIgi[u->ru_ScanBand];

    *igi = *igi >= DIG_CVRG_MIN + 4 ? *igi - 4 : DIG_CVRG_MIN;
}

void rtw_dig_reset(struct RtwUnit *u)
{
    if(!u->ru_DigReady)
        dig_init(u);
    dig_write(u, u->ru_IgiFixed ? u->ru_IgiFixed : u->ru_IgiHist[0]);
}

/* Read and clear the PHY/MAC receive counters; returns the false alarms
   since the last call. Logs them for a while after a join (bring-up aid). */
ULONG rtw_rx_stats(struct RtwUnit *u, BOOL log)
{
    BOOL cck_on = (rtw_read32(u, 0x808) & BIT(28)) != 0;
    ULONG fa_cck = rtw_read16(u, 0xa5c), fa_ofdm = rtw_read16(u, 0xf48);
    ULONG fa = fa_ofdm + (cck_on ? fa_cck : 0);

    if(log)
    {
        ULONG cck = rtw_read32(u, 0xf04), ofdm = rtw_read32(u, 0xf14), ht = rtw_read32(u, 0xf10);
        ULONG drop, frames = u->ru_RxFrames - u->ru_WdFrames;

        rtw_write32(u, REG_RXERR_RPT, (ULONG) RXERR_RX_FULL_DROP << 28);
        drop = rtw_read32(u, REG_RXERR_RPT) & 0xfffff;
        psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname,
                       "rx2s: igi %02lx fa %ld/%ld ok/err cck %ld/%ld ofdm %ld/%ld ht %ld/%ld fulldrop %ld usb %ld bcn %ld pwr A/B %ld/%ld (%ld) syn %ld | dup %ld replay %ld undec %ld crc %ld deliv %ld unclaimed %ld | from AP cck %ld ofdm %ld mcs0-7 %ld mcs8-15 %ld other %ld max %ld",
                       (ULONG) u->ru_IgiHist[0], fa_cck, fa_ofdm,
                       cck & 0xffff, cck >> 16, ofdm & 0xffff, ofdm >> 16, ht & 0xffff, ht >> 16,
                       drop, frames, (ULONG) u->ru_BcnSeen,
                       u->ru_PwrCnt ? u->ru_PwrSum[0] / u->ru_PwrCnt : 0,
                       u->ru_PwrCnt ? u->ru_PwrSum[1] / u->ru_PwrCnt : 0, u->ru_PwrCnt, u->ru_SynthRetries, u->ru_RxDup, u->ru_RxReplays,
                       u->ru_RxUndecrypted, u->ru_RxCrc, u->ru_Stats.PacketsReceived,
                       u->ru_Stats.UnknownTypesReceived,
                       u->ru_ApRates[0], u->ru_ApRates[1], u->ru_ApRates[2], u->ru_ApRates[3],
                       u->ru_ApRates[4], (ULONG) u->ru_ApRateMax);
        psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname,
                       "rx2s reorder: late %ld timeouts %ld longest hold %ld ms | frames stitched %ld bad desc %ld | tx async %ld waited %ld failed %ld (totals, not reset)",
                       u->ru_RxReorderOld, u->ru_RxReorderTimeout,
                       u->ru_RxReorderHoldMax * RTW_REORDER_TICK_MS,
                       u->ru_RxStitched, u->ru_RxBadDesc,
                       u->ru_TxAsync, u->ru_TxWaits, u->ru_TxErrs);
        psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname,
                       "rx2s frames: mgmt %ld ctrl %ld data-to-us %ld data-group %ld data-others %ld null %ld short %ld",
                       u->ru_RxCls[0], u->ru_RxCls[1], u->ru_RxCls[2], u->ru_RxCls[3],
                       u->ru_RxCls[4], u->ru_RxCls[5], u->ru_RxCls[6]);
        rtw_write32(u, REG_RXERR_RPT, ((ULONG) RXERR_RX_FULL_DROP << 28) | RXERR_RPT_RST);
        rtw_write32(u, REG_RXERR_RPT, (ULONG) RXERR_RX_FULL_DROP << 28);
    }
    u->ru_WdFrames = u->ru_RxFrames;
    u->ru_PwrSum[0] = u->ru_PwrSum[1] = u->ru_PwrCnt = 0;
    memset(u->ru_ApRates, 0, sizeof(u->ru_ApRates));
    memset(u->ru_RxCls, 0, sizeof(u->ru_RxCls));
    u->ru_ApRateMax = 0;

    /* reset the counters */
    rtw_write32_set(u, 0x9a4, BIT(17));
    rtw_write32_clr(u, 0x9a4, BIT(17));
    rtw_write32_clr(u, 0xa2c, BIT(15));
    rtw_write32_set(u, 0xa2c, BIT(15));
    rtw_write32_set(u, 0xb58, BIT(0));
    rtw_write32_clr(u, 0xb58, BIT(0));
    return fa;
}

/* rtw_phy_dig_check_damping(): stop oscillating between two levels */
static BOOL check_damping(struct RtwUnit *u)
{
    const UBYTE *ih = u->ru_IgiHist;
    const UWORD *fh = u->ru_FaHist;
    BOOL damping = FALSE;

    if(u->ru_Damping)
    {
        UBYTE diff = u->ru_MinRssi > u->ru_DampingRssi ? u->ru_MinRssi - u->ru_DampingRssi
                                                       : u->ru_DampingRssi - u->ru_MinRssi;
        if(diff > 3 || u->ru_DampingCnt++ > 20)
        {
            u->ru_Damping = FALSE;
            return FALSE;
        }
        return TRUE;
    }

    switch(u->ru_IgiBitmap & 0xf)
    {
        case 5:                                         /* down, up, down, up */
            damping = ih[0] > ih[1] && ih[2] > ih[3] &&
                      ih[0] - ih[1] >= 2 && ih[2] - ih[3] >= 2 &&
                      fh[0] > DIG_PERF_FA_TH_HIGH && fh[1] < DIG_PERF_FA_TH_LOW &&
                      fh[2] > DIG_PERF_FA_TH_HIGH && fh[3] < DIG_PERF_FA_TH_LOW;
            break;
        case 9:                                         /* up, down, down, up */
            damping = ih[0] > ih[1] && ih[3] > ih[2] &&
                      ih[0] - ih[1] >= 4 && ih[3] - ih[2] >= 2 &&
                      fh[0] > DIG_PERF_FA_TH_HIGH && fh[1] < DIG_PERF_FA_TH_LOW &&
                      fh[2] < DIG_PERF_FA_TH_LOW && fh[3] > DIG_PERF_FA_TH_HIGH;
            break;
    }
    if(damping)
    {
        u->ru_Damping = TRUE;
        u->ru_DampingCnt = 0;
        u->ru_DampingRssi = u->ru_MinRssi;
    }
    return damping;
}

/* One DIG step per watchdog tick (rtw_phy_dig) */
void rtw_dig(struct RtwUnit *u)
{
    BOOL linked = u->ru_Associated;
    ULONG fa, fa_th[3], step[3], level, lower, upper, dig_max, dig_mid, dig_min, rssi;
    LONG cur;
    UBYTE pre;

    if(!u->ru_DigReady)
        dig_init(u);
    fa = rtw_rx_stats(u, u->ru_PhyLog != 0);
    if(u->ru_PhyLog)
        u->ru_PhyLog--;

    /* RSSI 0..100 as rtw88 (dBm + 100), from the beacon average */
    u->ru_PreMinRssi = u->ru_MinRssi;
    u->ru_MinRssi = linked ? (UBYTE) clamp_ul((ULONG) ((LONG) u->ru_CurNet.dbm + 100 > 0 ?
                                                       (LONG) u->ru_CurNet.dbm + 100 : 0), 0, 100) : 0;
    if(u->ru_IgiFixed)
    {
        u->ru_IgiHist[0] = u->ru_IgiFixed;
        return;
    }
    if(check_damping(u))
        return;

    pre = u->ru_IgiHist[0];
    step[0] = 4; step[1] = 3; step[2] = 2;
    if(linked)
    {
        fa_th[0] = DIG_PERF_FA_TH_EXTRA_HIGH;
        fa_th[1] = DIG_PERF_FA_TH_HIGH;
        fa_th[2] = DIG_PERF_FA_TH_LOW;
        if(u->ru_PreMinRssi > u->ru_MinRssi)
        {
            step[0] = 6; step[1] = 4; step[2] = 2;
        }
    } else {
        fa_th[0] = DIG_CVRG_FA_TH_EXTRA_HIGH;
        fa_th[1] = DIG_CVRG_FA_TH_HIGH;
        fa_th[2] = DIG_CVRG_FA_TH_LOW;
    }

    /* highest threshold first; the steps are offset by -2 */
    cur = pre;
    for(level = 0; level < 3; level++)
    {
        if(fa > fa_th[level])
        {
            cur += step[level];
            break;
        }
    }
    cur -= 2;

    /* rtw_phy_dig_get_boundary() */
    if(linked)
    {
        dig_max = DIG_PERF_MAX;
        dig_mid = DIG_PERF_MID;
        dig_min = DIG_MIN_8822B;
        rssi = u->ru_MinRssi > dig_min ? u->ru_MinRssi : dig_min;
    } else {
        dig_max = DIG_CVRG_MAX;
        dig_mid = DIG_CVRG_MID;
        dig_min = DIG_CVRG_MIN;
        rssi = dig_min;
    }
    if(dig_max > rssi + DIG_RSSI_GAIN_OFFSET)
        dig_max = rssi + DIG_RSSI_GAIN_OFFSET;
    lower = clamp_ul(rssi, dig_min, dig_mid);
    upper = clamp_ul(lower + DIG_RSSI_GAIN_OFFSET, dig_min, dig_max);
    cur = clamp_ul(cur < 0 ? 0 : (ULONG) cur, lower, upper);

    /* rtw_phy_dig_recorder() */
    u->ru_IgiBitmap = (UBYTE) (((u->ru_IgiBitmap << 1) & 0xfe) | (cur > u->ru_IgiHist[0]));
    u->ru_IgiHist[3] = u->ru_IgiHist[2];
    u->ru_IgiHist[2] = u->ru_IgiHist[1];
    u->ru_IgiHist[1] = u->ru_IgiHist[0];
    u->ru_IgiHist[0] = (UBYTE) cur;
    u->ru_FaHist[3] = u->ru_FaHist[2];
    u->ru_FaHist[2] = u->ru_FaHist[1];
    u->ru_FaHist[1] = u->ru_FaHist[0];
    u->ru_FaHist[0] = fa > 0xffff ? 0xffff : (UWORD) fa;

    if(cur != pre)
        dig_write(u, (UBYTE) cur);
}
