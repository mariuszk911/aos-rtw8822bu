/*
 * Channel switching for RTL8822B (RFE type 3/5, iFEM).
 * Ported from Linux rtw88/rtw8822b.c and mac.c (GPL-2.0 OR BSD-3-Clause,
 * Copyright(c) 2018-2019 Realtek Corporation).
 * TX power per channel is not set yet (RX only).
 */

#include "common.h"
#include "rtw.h"
#include "reg.h"

#define ps u->ru_PsdBase

static void rtw_write32s_mask(struct RtwUnit *u, ULONG addr, ULONG mask, ULONG data)
{
    rtw_write32_mask(u, addr, mask, data);
    rtw_write32_mask(u, addr + 0x200, mask, data);
}

/* mac.c rtw_set_channel_mac() */
static void rtw_set_channel_mac(struct RtwUnit *u, UBYTE channel, UBYTE bw, UBYTE primary_ch_idx)
{
    UBYTE txsc40 = 0, txsc20 = primary_ch_idx, v8;
    ULONG v32;

    if(bw == RTW_CHANNEL_WIDTH_80)
        txsc40 = (txsc20 == RTW_SC_20_UPPER || txsc20 == RTW_SC_20_UPMOST) ?
                 RTW_SC_40_UPPER : RTW_SC_40_LOWER;
    rtw_write8(u, REG_DATA_SC, BIT_TXSC_20M(txsc20) | BIT_TXSC_40M(txsc40));

    v32 = rtw_read32(u, REG_WMAC_TRXPTCL_CTL) & ~BIT_RFMOD;
    if(bw == RTW_CHANNEL_WIDTH_80)      v32 |= BIT_RFMOD_80M;
    else if(bw == RTW_CHANNEL_WIDTH_40) v32 |= BIT_RFMOD_40M;
    rtw_write32(u, REG_WMAC_TRXPTCL_CTL, v32);

    v32 = rtw_read32(u, REG_AFE_CTRL1) & ~BIT_MAC_CLK_SEL;
    v32 |= (MAC_CLK_HW_DEF_80M << BIT_SHIFT_MAC_CLK_SEL);
    rtw_write32(u, REG_AFE_CTRL1, v32);

    rtw_write8(u, REG_USTIME_TSF, MAC_CLK_SPEED);
    rtw_write8(u, REG_USTIME_EDCA, MAC_CLK_SPEED);

    v8 = rtw_read8(u, REG_CCK_CHECK) & ~BIT_CHECK_CCK_EN;
    if(IS_CH_5G_BAND(channel))
        v8 |= BIT_CHECK_CCK_EN;
    rtw_write8(u, REG_CCK_CHECK, v8);
}

static void rtw8822b_set_channel_bb(struct RtwUnit *u, UBYTE channel, UBYTE bw, UBYTE primary_ch_idx)
{
    ULONG v32;

    if(IS_CH_2G_BAND(channel))
    {
        rtw_write32_mask(u, REG_RXPSEL, BIT(28), 0x1);
        rtw_write32_mask(u, REG_CCK_CHECK, BIT(7), 0x0);
        rtw_write32_mask(u, REG_ENTXCCK, BIT(18), 0x0);
        rtw_write32_mask(u, REG_RXCCAMSK, 0x0000FC00, 15);
        rtw_write32_mask(u, REG_ACGG2TBL, 0x1f, 0x0);
        rtw_write32_mask(u, REG_CLKTRK, 0x1ffe0000, 0x96a);
        if(channel == 14)
        {
            rtw_write32_mask(u, REG_TXSF2, MASKDWORD, 0x00006577);
            rtw_write32_mask(u, REG_TXSF6, MASKLWORD, 0x0000);
        } else {
            rtw_write32_mask(u, REG_TXSF2, MASKDWORD, 0x384f6577);
            rtw_write32_mask(u, REG_TXSF6, MASKLWORD, 0x1525);
        }
        rtw_write32_mask(u, REG_RFEINV, 0x300, 0x2);
    }
    else if(IS_CH_5G_BAND(channel))
    {
        rtw_write32_mask(u, REG_ENTXCCK, BIT(18), 0x1);
        rtw_write32_mask(u, REG_CCK_CHECK, BIT(7), 0x1);
        rtw_write32_mask(u, REG_RXPSEL, BIT(28), 0x0);
        rtw_write32_mask(u, REG_RXCCAMSK, 0x0000FC00, 34);

        if(IS_CH_5G_BAND_1(channel) || IS_CH_5G_BAND_2(channel))
            rtw_write32_mask(u, REG_ACGG2TBL, 0x1f, 0x1);
        else if(IS_CH_5G_BAND_3(channel))
            rtw_write32_mask(u, REG_ACGG2TBL, 0x1f, 0x2);
        else if(IS_CH_5G_BAND_4(channel))
            rtw_write32_mask(u, REG_ACGG2TBL, 0x1f, 0x3);

        if(IS_CH_5G_BAND_1(channel))
            rtw_write32_mask(u, REG_CLKTRK, 0x1ffe0000, 0x494);
        else if(IS_CH_5G_BAND_2(channel))
            rtw_write32_mask(u, REG_CLKTRK, 0x1ffe0000, 0x453);
        else if(channel >= 100 && channel <= 116)
            rtw_write32_mask(u, REG_CLKTRK, 0x1ffe0000, 0x452);
        else if(channel >= 118 && channel <= 177)
            rtw_write32_mask(u, REG_CLKTRK, 0x1ffe0000, 0x412);

        rtw_write32_mask(u, 0xcbc, 0x300, 0x1);
    }

    switch(bw)
    {
        case RTW_CHANNEL_WIDTH_20:
        default:
            v32 = rtw_read32(u, REG_ADCCLK);
            v32 &= 0xFFCFFC00;
            v32 |= RTW_CHANNEL_WIDTH_20;
            rtw_write32(u, REG_ADCCLK, v32);
            rtw_write32_mask(u, REG_ADC160, BIT(30), 0x1);
            break;
        case RTW_CHANNEL_WIDTH_40:
            if(primary_ch_idx == RTW_SC_20_UPPER)
                rtw_write32_set(u, REG_RXSB, BIT(4));
            else
                rtw_write32_clr(u, REG_RXSB, BIT(4));
            v32 = rtw_read32(u, REG_ADCCLK);
            v32 &= 0xFF3FF300;
            v32 |= ((primary_ch_idx & 0xf) << 2) | RTW_CHANNEL_WIDTH_40;
            rtw_write32(u, REG_ADCCLK, v32);
            rtw_write32_mask(u, REG_ADC160, BIT(30), 0x1);
            break;
        case RTW_CHANNEL_WIDTH_80:
            v32 = rtw_read32(u, REG_ADCCLK);
            v32 &= 0xFCEFCF00;
            v32 |= ((primary_ch_idx & 0xf) << 2) | RTW_CHANNEL_WIDTH_80;
            rtw_write32(u, REG_ADCCLK, v32);
            rtw_write32_mask(u, REG_ADC160, BIT(30), 0x1);
            if(u->ru_RfeOption == 2 || u->ru_RfeOption == 3)
            {
                rtw_write32_mask(u, REG_L1PKWT, 0x0000f000, 0x6);
                rtw_write32_mask(u, REG_ADC40, BIT(10), 0x1);
            }
            break;
    }
}

static const UBYTE low_band[15] = { 0x7, 0x6, 0x6, 0x5, 0x0, 0x0, 0x7, 0xff, 0x6,
                                    0x5, 0x0, 0x0, 0x7, 0x6, 0x6 };
static const UBYTE middle_band[23] = { 0x6, 0x5, 0x0, 0x0, 0x7, 0x6, 0x6, 0xff, 0x0,
                                       0x0, 0x7, 0x6, 0x6, 0x5, 0x0, 0xff, 0x7, 0x6,
                                       0x6, 0x5, 0x0, 0x0, 0x7 };
static const UBYTE high_band[15] = { 0x5, 0x5, 0x0, 0x7, 0x7, 0x6, 0x5, 0xff, 0x0,
                                     0x7, 0x7, 0x6, 0x5, 0x5, 0x0 };

#define RF18_BAND_MASK      (BIT(16) | BIT(9) | BIT(8))
#define RF18_BAND_2G        (0)
#define RF18_BAND_5G        (BIT(16) | BIT(8))
#define RF18_CHANNEL_MASK   (MASKBYTE0)
#define RF18_RFSI_MASK      (BIT(18) | BIT(17))
#define RF18_RFSI_GE_CH80   (BIT(17))
#define RF18_RFSI_GT_CH144  (BIT(18))
#define RF18_BW_MASK        (BIT(11) | BIT(10))
#define RF18_BW_20M         (BIT(11) | BIT(10))
#define RF18_BW_40M         (BIT(11))
#define RF18_BW_80M         (BIT(10))
#define RFBE_MASK           (BIT(17) | BIT(16) | BIT(15))

#define RF_SYN_STAT         0xb0
#define RF_SYN_OK           BIT(17)

static BOOL rtw8822b_set_channel_rf(struct RtwUnit *u, UBYTE channel, UBYTE bw)
{
    ULONG rf_reg18, rf_reg_be;
    UWORD tries;

    rf_reg18 = rtw_read_rf(u, RF_PATH_A, 0x18, RFREG_MASK);
    rf_reg18 &= ~(RF18_BAND_MASK | RF18_CHANNEL_MASK | RF18_RFSI_MASK | RF18_BW_MASK);
    rf_reg18 |= IS_CH_2G_BAND(channel) ? RF18_BAND_2G : RF18_BAND_5G;
    rf_reg18 |= channel & RF18_CHANNEL_MASK;
    if(channel > 144)
        rf_reg18 |= RF18_RFSI_GT_CH144;
    else if(channel >= 80)
        rf_reg18 |= RF18_RFSI_GE_CH80;

    if(bw == RTW_CHANNEL_WIDTH_40)      rf_reg18 |= RF18_BW_40M;
    else if(bw == RTW_CHANNEL_WIDTH_80) rf_reg18 |= RF18_BW_80M;
    else                                rf_reg18 |= RF18_BW_20M;

    if(IS_CH_2G_BAND(channel))
        rf_reg_be = 0x0;
    else if(IS_CH_5G_BAND_1(channel) || IS_CH_5G_BAND_2(channel))
        rf_reg_be = low_band[(channel - 36) >> 1];
    else if(IS_CH_5G_BAND_3(channel))
        rf_reg_be = middle_band[(channel - 100) >> 1];
    else if(IS_CH_5G_BAND_4(channel))
        rf_reg_be = high_band[(channel - 149) >> 1];
    else
        return FALSE;

    rtw_write_rf(u, RF_PATH_A, RF_MALSEL, RFBE_MASK, rf_reg_be);
    rtw_write_rf(u, RF_PATH_A, RF_LUTDBG, BIT(18), channel == 144 ? 1 : 0);

    rtw_write_rf(u, RF_PATH_A, 0x18, RFREG_MASK, rf_reg18);
    if(u->ru_RfPaths > 1)
        rtw_write_rf(u, RF_PATH_B, 0x18, RFREG_MASK, rf_reg18);

    rtw_write_rf(u, RF_PATH_A, RF_XTALX2, BIT(19), 0);
    rtw_write_rf(u, RF_PATH_A, RF_XTALX2, BIT(19), 1);

    /* Not in rtw88: without a pause here about one channel switch in five
       left the synthesizer off (RF 0xb0 bit 17 clear): the RF stayed in
       standby (RF 0x00 mode 1) and the PHY received nothing, not even
       false alarms, until a later switch happened to work. With 1 ms
       before the next register writes it did not happen in 30 switches.
       Should it still happen, rewriting RF18 does not help; toggling
       RF_XTALX2 bit 19 again does. */
    for(tries = 0; tries < 10; tries++)
    {
        psdDelayMS(2);
        if(rtw_read_rf(u, RF_PATH_A, RF_SYN_STAT, RF_SYN_OK))
            break;
        u->ru_SynthRetries++;
        rtw_write_rf(u, RF_PATH_A, RF_XTALX2, BIT(19), 0);
        psdDelayMS(1);
        rtw_write_rf(u, RF_PATH_A, RF_XTALX2, BIT(19), 1);
    }
    if(tries == 10 && !rtw_read_rf(u, RF_PATH_A, RF_SYN_STAT, RF_SYN_OK))
        psdAddErrorMsg(RETURN_WARN, (STRPTR) rtw_libname,
                       "Channel %ld: RF synthesizer did not start.", (ULONG) channel);
    return TRUE;
}

static void rtw8822b_set_channel_rxdfir(struct RtwUnit *u, UBYTE bw)
{
    if(bw == RTW_CHANNEL_WIDTH_40)
    {
        rtw_write32_mask(u, REG_ACBB0, BIT(29) | BIT(28), 0x1);
        rtw_write32_mask(u, REG_ACBBRXFIR, BIT(29) | BIT(28), 0x0);
        rtw_write32s_mask(u, REG_TXDFIR, BIT(31), 0x0);
    }
    else if(bw == RTW_CHANNEL_WIDTH_80)
    {
        rtw_write32_mask(u, REG_ACBB0, BIT(29) | BIT(28), 0x2);
        rtw_write32_mask(u, REG_ACBBRXFIR, BIT(29) | BIT(28), 0x1);
        rtw_write32s_mask(u, REG_TXDFIR, BIT(31), 0x0);
    }
    else
    {
        rtw_write32_mask(u, REG_ACBB0, BIT(29) | BIT(28), 0x2);
        rtw_write32_mask(u, REG_ACBBRXFIR, BIT(29) | BIT(28), 0x2);
        rtw_write32s_mask(u, REG_TXDFIR, BIT(31), 0x1);
    }
}

/* from phy.c (static there) */
extern void rtw8822b_toggle_igi(struct RtwUnit *u);
extern void rtw8822b_set_channel_cca(struct RtwUnit *u, UBYTE channel, UBYTE bw);
extern void rtw8822b_set_channel_rfe_ifem(struct RtwUnit *u, UBYTE channel);

/* rtw8822b_set_channel() at 20 MHz (primary channel index 0) */
void rtw_set_channel(struct RtwUnit *u, UBYTE channel, UBYTE bw)
{
    rtw_set_channel_wide(u, channel, bw, RTW_SC_DONT_CARE);
}

/* rtw8822b_set_channel(): channel is the center channel of the whole
   width, primary_idx where the 20 MHz primary lies in it (RTW_SC_20_*,
   as rtw_update_channel computes it) */
void rtw_set_channel_wide(struct RtwUnit *u, UBYTE channel, UBYTE bw, UBYTE primary_idx)
{
    rtw8822b_set_channel_bb(u, channel, bw, primary_idx);
    rtw_set_channel_mac(u, channel, bw, primary_idx);
    if(!rtw8822b_set_channel_rf(u, channel, bw))
    {
        psdAddErrorMsg(RETURN_WARN, (STRPTR) rtw_libname, "Invalid channel %ld.", (ULONG) channel);
        return;
    }
    rtw8822b_set_channel_rxdfir(u, bw);
    rtw8822b_toggle_igi(u);
    rtw8822b_set_channel_cca(u, channel, bw);
    rtw8822b_set_channel_rfe_ifem(u, channel);
    u->ru_Channel = channel;
    u->ru_ChanBw = bw;
    u->ru_ChanIdx = primary_idx;
    rtw_set_tx_power(u, channel);
}
