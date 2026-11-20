/*
 * TX power per channel (rtw_phy_set_tx_power_level, rtw8822b_set_tx_power_index)
 * and IQK calibration (rtw8822b_do_iqk), ported from Linux rtw88
 * (GPL-2.0 OR BSD-3-Clause, Copyright(c) 2018-2019 Realtek Corporation).
 *
 * The power index comes from the per-adapter calibration in the eFuse
 * (struct rtw_txpwr_idx at 0x10, 42 bytes per RF path). By-rate offsets
 * and regulatory limits (bb_pg_type3 / txpwr_lmt_type0) are not applied
 * yet; for the legacy rates in use the base value is what matters.
 */

#include "common.h"
#include "rtw.h"
#include "reg.h"

#define ps u->ru_PsdBase

#define EFUSE_TXPWR       0x10
#define EFUSE_TXPWR_PATH  42
#define TXPWR_2G_CCK      0      /* cck_base[6] */
#define TXPWR_2G_BW40     6      /* bw40_base[5] */
#define TXPWR_2G_HT1S     11     /* ofdm:4 (low) bw20:4 (high), signed */
#define TXPWR_5G_BW40     18     /* bw40_base[14] */
#define TXPWR_5G_HT1S     32
#define MAX_POWER_INDEX   0x3f
#define DEFAULT_POWER     0x20   /* erased eFuse */
#define NUM_RATES         84     /* CCK 0-3, OFDM 4-11, MCS 12-43, VHT 44-83 */

static const ULONG txagc_base[2] = { 0x1d00, 0x1d80 };

static LONG nibble(UBYTE v)
{
    return (v & 8) ? (LONG) (v & 0xf) - 16 : (LONG) (v & 0xf);
}

/* rtw_get_channel_group() */
static UBYTE channel_group(UBYTE ch)
{
    if(ch <= 14)
        return ch <= 2 ? 0 : ch <= 5 ? 1 : ch <= 8 ? 2 : ch <= 11 ? 3 : ch <= 13 ? 4 : 5;
    if(ch <= 42)  return 0;
    if(ch <= 50)  return 1;
    if(ch <= 58)  return 2;
    if(ch <= 64)  return 3;
    if(ch <= 106) return 4;
    if(ch <= 114) return 5;
    if(ch <= 122) return 6;
    if(ch <= 130) return 7;
    if(ch <= 138) return 8;
    if(ch <= 144) return 9;
    if(ch <= 155) return 10;
    if(ch <= 161) return 11;
    if(ch <= 171) return 12;
    return 13;
}

static UBYTE power_index(struct RtwUnit *u, UBYTE path, UBYTE ch, UBYTE rate)
{
    const UBYTE *t = u->ru_EfuseMap + EFUSE_TXPWR + path * EFUSE_TXPWR_PATH;
    UBYTE group = channel_group(ch), base;
    LONG p;

    if(ch <= 14)
    {
        if(rate <= 3)
            base = t[TXPWR_2G_CCK + (ch == 14 ? 5 : group)];
        else
            base = t[TXPWR_2G_BW40 + (group > 4 ? 4 : group)];
        if(base == 0xff)
            return DEFAULT_POWER;
        p = base;
        if(rate >= 4)                               /* OFDM (and HT as OFDM) */
            p += nibble(t[TXPWR_2G_HT1S]);
    } else {
        base = t[TXPWR_5G_BW40 + group];
        if(base == 0xff)
            return DEFAULT_POWER;
        p = base + nibble(t[TXPWR_5G_HT1S]);
    }
    if(p < 0)
        p = 0;
    if(p > MAX_POWER_INDEX)
        p = MAX_POWER_INDEX;
    return (UBYTE) p;
}

void rtw_set_tx_power(struct RtwUnit *u, UBYTE ch)
{
    UBYTE path, rate;
    ULONG word = 0;

    if(!u->ru_EfuseMap)
        return;
    for(path = 0; path < 2; path++)
    {
        /* CCK only exists on 2.4 GHz; four rates per 32-bit register */
        for(rate = (ch <= 14) ? 0 : 4; rate < NUM_RATES; rate++)
        {
            word |= (ULONG) power_index(u, path, ch, rate) << ((rate & 3) * 8);
            if((rate & 3) == 3)
            {
                rtw_write32(u, txagc_base[path] + (rate & 0xfc), word);
                word = 0;
            }
        }
    }
    /* once per operating channel (not for every scan channel) */
    if(u->ru_PowerLogged != ch && !u->ru_Scanning)
    {
        const UBYTE *t = u->ru_EfuseMap + EFUSE_TXPWR;

        u->ru_PowerLogged = ch;
        psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname,
                       "TX power ch %ld: A cck %ld ofdm %ld, B cck %ld ofdm %ld",
                       (ULONG) ch, (ULONG) power_index(u, 0, ch, 0), (ULONG) power_index(u, 0, ch, 4),
                       (ULONG) power_index(u, 1, ch, 0), (ULONG) power_index(u, 1, ch, 4));
        if(ch > 14)
        {
            UBYTE path;

            /* the 5 GHz part of the calibration: bw40_base[14], ht_1s, ht_2s-4s,
               ofdm_ns(2), vht_1s-4s */
            for(path = 0; path < 2; path++, t += EFUSE_TXPWR_PATH)
                psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname,
                               "eFuse 5G path %lc: %02lx %02lx %02lx %02lx %02lx %02lx %02lx %02lx %02lx %02lx %02lx %02lx %02lx %02lx | "
                               "%02lx %02lx %02lx %02lx %02lx %02lx %02lx %02lx %02lx %02lx",
                               (ULONG) ('A' + path),
                               (ULONG) t[18], (ULONG) t[19], (ULONG) t[20], (ULONG) t[21], (ULONG) t[22],
                               (ULONG) t[23], (ULONG) t[24], (ULONG) t[25], (ULONG) t[26], (ULONG) t[27],
                               (ULONG) t[28], (ULONG) t[29], (ULONG) t[30], (ULONG) t[31],
                               (ULONG) t[32], (ULONG) t[33], (ULONG) t[34], (ULONG) t[35], (ULONG) t[36],
                               (ULONG) t[37], (ULONG) t[38], (ULONG) t[39], (ULONG) t[40], (ULONG) t[41]);
        }
    }
}

/* rtw8822b_do_iqk(): the firmware runs IQK and leaves 0xabcde in RF A 0x08 */
void rtw_do_iqk(struct RtwUnit *u)
{
    UWORD n;
    ULONG fail;

    rtw_fw_do_iqk(u);
    for(n = 0; n < 300; n++)
    {
        if(rtw_read_rf(u, RF_PATH_A, 0x08, RFREG_MASK) == 0xabcde)
            break;
        psdDelayMS(20);
    }
    rtw_write_rf(u, RF_PATH_A, 0x08, RFREG_MASK, 0);
    fail = rtw_read32(u, 0x1bf0);                    /* REG_IQKFAILMSK */
    psdAddErrorMsg(n < 300 ? RETURN_OK : RETURN_WARN, (STRPTR) rtw_libname,
                   "IQK on channel %ld: %ld ms, fail mask 0x%02lx%s",
                   (ULONG) u->ru_Channel, (ULONG) n * 20, fail & 0xff,
                   n < 300 ? (STRPTR) "" : (STRPTR) " (timeout)");
}
