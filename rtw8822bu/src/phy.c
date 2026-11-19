/*
 * RTL8822B PHY: table loading, RF register access, BB/RF bring-up.
 * Ported from Linux rtw88/phy.c, rtw8822b.c, bf.c (GPL-2.0 OR BSD-3-Clause,
 * Copyright(c) 2018-2019 Realtek Corporation).
 */

#include "common.h"
#include "rtw.h"
#include "reg.h"
#include "tables_8822b.h"

#define ps u->ru_PsdBase

static const UWORD rf_base_addr[2] = { 0x2800, 0x2c00 };
static const UWORD rf_sipi_addr[2] = { 0xc90, 0xe90 };

static ULONG ffs_shift(ULONG mask)
{
    ULONG shift = 0;
    while(mask && !((mask >> shift) & 1)) shift++;
    return shift;
}

ULONG rtw_read32_mask(struct RtwUnit *u, ULONG addr, ULONG mask)
{
    return (rtw_read32(u, addr) & mask) >> ffs_shift(mask);
}

/* rtw8822b.h rtw_write32s_mask: 0xC00-0xCFF and 0xE00-0xEFF share layout */
static void rtw_write32s_mask(struct RtwUnit *u, ULONG addr, ULONG mask, ULONG data)
{
    rtw_write32_mask(u, addr, mask, data);
    rtw_write32_mask(u, addr + 0x200, mask, data);
}

/* ------------------------------------------------------------------ */
/* RF registers: read direct (rtw_phy_read_rf), write SIPI            */

ULONG rtw_read_rf(struct RtwUnit *u, UBYTE path, ULONG addr, ULONG mask)
{
    ULONG direct;

    if(path >= u->ru_RfPaths)
        return INV_RF_DATA;
    addr &= 0xff;
    direct = rf_base_addr[path] + (addr << 2);
    mask &= RFREG_MASK;
    return rtw_read32_mask(u, direct, mask);
}

BOOL rtw_write_rf(struct RtwUnit *u, UBYTE path, ULONG addr, ULONG mask, ULONG data)
{
    ULONG old, data_and_addr;

    if(path >= u->ru_RfPaths)
        return FALSE;
    addr &= 0xff;
    mask &= RFREG_MASK;

    if(mask != RFREG_MASK)
    {
        old = rtw_read_rf(u, path, addr, RFREG_MASK);
        if(old == INV_RF_DATA)
            return FALSE;
        data = (old & ~mask) | (data << ffs_shift(mask));
    }

    data_and_addr = ((addr << 20) | (data & 0x000fffff)) & 0x0fffffff;
    rtw_write32(u, rf_sipi_addr[path], data_and_addr);
    /* udelay(13): covered by the USB round trip */
    return TRUE;
}

/* ------------------------------------------------------------------ */
/* Condition tables (rtw_parse_tbl_phy_cond)                           */

/* struct rtw_phy_cond packed in the address word (little-endian bitfields) */
#define COND_RFE(x)    ((x) & 0xff)
#define COND_INTF(x)   (((x) >> 8) & 0xf)
#define COND_PKG(x)    (((x) >> 12) & 0xf)
#define COND_CUT(x)    (((x) >> 24) & 0xf)
#define COND_BRANCH(x) (((x) >> 28) & 0x3)
#define COND_NEG(x)    (((x) >> 30) & 0x1)
#define COND_POS(x)    (((x) >> 31) & 0x1)

enum { TBL_MAC, TBL_BB, TBL_AGC, TBL_RF };

static BOOL check_positive(struct RtwUnit *u, ULONG cond)
{
    ULONG drv_cut = u->ru_CutVersion ? u->ru_CutVersion : 15;
    ULONG drv_pkg = 15;           /* pkg_type 0 on 8822B */
    ULONG drv_intf = INTF_USB;

    if(COND_CUT(cond) && COND_CUT(cond) != drv_cut)
        return FALSE;
    if(COND_PKG(cond) && COND_PKG(cond) != drv_pkg)
        return FALSE;
    if(COND_INTF(cond) && COND_INTF(cond) != drv_intf)
        return FALSE;
    if(COND_RFE(cond) != u->ru_RfeOption)
        return FALSE;
    return TRUE;
}

static void do_cfg(struct RtwUnit *u, int type, UBYTE path, ULONG addr, ULONG data)
{
    switch(type)
    {
        case TBL_MAC:
            rtw_write8(u, addr, data);
            break;

        case TBL_AGC:
            rtw_write32(u, addr, data);
            break;

        case TBL_BB:
            if(addr == 0xfe)      psdDelayMS(50);
            else if(addr == 0xfd) psdDelayMS(5);
            else if(addr == 0xfc) psdDelayMS(1);
            else if(addr >= 0xf9 && addr <= 0xfb) ; /* us delays */
            else rtw_write32(u, addr, data);
            break;

        case TBL_RF:
            if(addr == 0xffe)     psdDelayMS(50);
            else if(addr == 0xfe) ; /* ~100us */
            else rtw_write_rf(u, path, addr, RFREG_MASK, data);
            break;
    }
}

static ULONG rtw_parse_tbl_phy_cond(struct RtwUnit *u, const ULONG *tbl, ULONG size,
                                    int type, UBYTE path)
{
    const ULONG *p = tbl, *end = tbl + size;
    ULONG pos_cond = 0, writes = 0;
    BOOL is_matched = TRUE, is_skipped = FALSE;

    for(; p < end; p += 2)
    {
        ULONG a = p[0];

        if(COND_POS(a))
        {
            switch(COND_BRANCH(a))
            {
                case BRANCH_ENDIF:
                    is_matched = TRUE;
                    is_skipped = FALSE;
                    break;
                case BRANCH_ELSE:
                    is_matched = is_skipped ? FALSE : TRUE;
                    break;
                default:    /* IF / ELIF */
                    pos_cond = a;
                    break;
            }
        }
        else if(COND_NEG(a))
        {
            if(!is_skipped)
            {
                if(check_positive(u, pos_cond))
                {
                    is_matched = TRUE;
                    is_skipped = TRUE;
                } else {
                    is_matched = FALSE;
                    is_skipped = FALSE;
                }
            } else {
                is_matched = FALSE;
            }
        }
        else if(is_matched)
        {
            do_cfg(u, type, path, a, p[1]);
            writes++;
        }
        if(u->ru_RegErrors)
            break;
    }
    return writes;
}

static void rtw_phy_load_tables(struct RtwUnit *u)
{
    ULONG n;

    n = rtw_parse_tbl_phy_cond(u, rtw8822b_mac, rtw8822b_mac_size, TBL_MAC, 0);
    psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname, "PHY: mac table %ld writes", n);
    n = rtw_parse_tbl_phy_cond(u, rtw8822b_bb, rtw8822b_bb_size, TBL_BB, 0);
    psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname, "PHY: bb table %ld writes", n);
    n = rtw_parse_tbl_phy_cond(u, rtw8822b_agc, rtw8822b_agc_size, TBL_AGC, 0);
    psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname, "PHY: agc table %ld writes", n);
    n = rtw_parse_tbl_phy_cond(u, rtw8822b_rf_a, rtw8822b_rf_a_size, TBL_RF, RF_PATH_A);
    psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname, "PHY: rf_a table %ld writes", n);
    if(u->ru_RfPaths > 1)
    {
        n = rtw_parse_tbl_phy_cond(u, rtw8822b_rf_b, rtw8822b_rf_b_size, TBL_RF, RF_PATH_B);
        psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname, "PHY: rf_b table %ld writes", n);
    }
}

/* ------------------------------------------------------------------ */
/* RFE type 3/5: IFEM_EXT_CCUT(ifem)                                   */

enum { CCUT_IDX_1R_2G, CCUT_IDX_2R_2G, CCUT_IDX_1R_5G, CCUT_IDX_2R_5G };
static const ULONG cca_ifem_ccut_ext[3][4] =
{
    { 0x75da8010, 0x75da8010, 0x75da8010, 0x75da8010 }, /* Reg82C */
    { 0x79a0eaaa, 0x97A0EAAC, 0x79a0eaaa, 0x79a0eaaa }, /* Reg830 */
    { 0x87765541, 0x86666341, 0x87765561, 0x86666361 }, /* Reg838 */
};

void rtw8822b_set_channel_cca(struct RtwUnit *u, UBYTE channel, UBYTE bw)
{
    UBYTE col;
    ULONG reg82c, reg830, reg838;
    BOOL rx1 = (u->ru_AntennaRx == BB_PATH_A || u->ru_AntennaRx == BB_PATH_B);

    if(IS_CH_2G_BAND(channel))
        col = rx1 ? CCUT_IDX_1R_2G : CCUT_IDX_2R_2G;
    else
        col = rx1 ? CCUT_IDX_1R_5G : CCUT_IDX_2R_5G;

    reg82c = cca_ifem_ccut_ext[0][col];
    reg830 = cca_ifem_ccut_ext[1][col];
    reg838 = cca_ifem_ccut_ext[2][col];

    /* is_ifem_cca, is_rfe_type (ifem_ext) */
    if((u->ru_CutVersion == RTW_CHIP_VER_CUT_B &&
        (col == CCUT_IDX_2R_2G || col == CCUT_IDX_2R_5G) &&
        bw == RTW_CHANNEL_WIDTH_40) ||
       (u->ru_RfeOption == 5 && col == CCUT_IDX_2R_5G))
        reg830 = 0x79a0ea28;

    rtw_write32_mask(u, REG_CCASEL, MASKDWORD, reg82c);
    rtw_write32_mask(u, REG_PDMFTH, MASKDWORD, reg830);
    rtw_write32_mask(u, REG_CCA2ND, MASKDWORD, reg838);

    if(bw == RTW_CHANNEL_WIDTH_20 && IS_CH_5G_BAND_MID(channel))
        rtw_write32_mask(u, REG_CCA2ND, 0xf0, 0x4);
}

void rtw8822b_set_channel_rfe_ifem(struct RtwUnit *u, UBYTE channel)
{
    if(IS_CH_2G_BAND(channel))
    {
        rtw_write32s_mask(u, REG_RFESEL0, 0xffffff, 0x745774);
        rtw_write32s_mask(u, REG_RFESEL8, MASKBYTE1, 0x57);
    } else {
        rtw_write32s_mask(u, REG_RFESEL0, 0xffffff, 0x477547);
        rtw_write32s_mask(u, REG_RFESEL8, MASKBYTE1, 0x75);
    }

    rtw_write32s_mask(u, REG_RFEINV, BIT(11) | BIT(10) | 0x3f, 0x0);

    if(IS_CH_2G_BAND(channel))
    {
        if(u->ru_AntennaRx == BB_PATH_AB || u->ru_AntennaTx == BB_PATH_AB)
            rtw_write32s_mask(u, REG_TRSW, MASKLWORD, 0xa501);
        else if(u->ru_AntennaRx == u->ru_AntennaTx)
            rtw_write32s_mask(u, REG_TRSW, MASKLWORD, 0xa500);
        else
            rtw_write32s_mask(u, REG_TRSW, MASKLWORD, 0xa005);
    } else {
        rtw_write32s_mask(u, REG_TRSW, MASKLWORD, 0xa5a5);
    }
}

void rtw8822b_toggle_igi(struct RtwUnit *u)
{
    ULONG igi = rtw_read32_mask(u, REG_RXIGI_A, 0x7f);

    rtw_write32_mask(u, REG_RXIGI_A, 0x7f, igi - 2);
    rtw_write32_mask(u, REG_RXIGI_A, 0x7f, igi);
    rtw_write32_mask(u, REG_RXIGI_B, 0x7f, igi - 2);
    rtw_write32_mask(u, REG_RXIGI_B, 0x7f, igi);

    rtw_write32_mask(u, REG_RXPSEL, MASKBYTE0, 0x0);
    rtw_write32_mask(u, REG_RXPSEL, MASKBYTE0, u->ru_AntennaRx | (u->ru_AntennaRx << 4));
}

static BOOL rtw8822b_config_trx_mode(struct RtwUnit *u, UBYTE tx_path, UBYTE rx_path, BOOL is_tx2_path)
{
    int counter;

    if((tx_path | rx_path) & BB_PATH_A)
        rtw_write32_mask(u, REG_AGCTR_A, MASKLWORD, 0x3231);
    else
        rtw_write32_mask(u, REG_AGCTR_A, MASKLWORD, 0x1111);

    if((tx_path | rx_path) & BB_PATH_B)
        rtw_write32_mask(u, REG_AGCTR_B, MASKLWORD, 0x3231);
    else
        rtw_write32_mask(u, REG_AGCTR_B, MASKLWORD, 0x1111);

    rtw_write32_mask(u, REG_CDDTXP, BIT(19) | BIT(18), 0x3);
    rtw_write32_mask(u, REG_TXPSEL, BIT(29) | BIT(28), 0x1);
    rtw_write32_mask(u, REG_TXPSEL, BIT(30), 0x1);

    if(tx_path & BB_PATH_A)
    {
        rtw_write32_mask(u, REG_CDDTXP, 0xfff00000, 0x001);
        rtw_write32_mask(u, REG_ADCINI, 0xf0000000, 0x8);
    }
    else if(tx_path & BB_PATH_B)
    {
        rtw_write32_mask(u, REG_CDDTXP, 0xfff00000, 0x002);
        rtw_write32_mask(u, REG_ADCINI, 0xf0000000, 0x4);
    }

    if(tx_path == BB_PATH_A || tx_path == BB_PATH_B)
        rtw_write32_mask(u, REG_TXPSEL1, 0xfff0, 0x01);
    else
        rtw_write32_mask(u, REG_TXPSEL1, 0xfff0, 0x43);

    rtw_write32_mask(u, REG_TXPSEL, MASKBYTE0, (tx_path << 4) | tx_path);

    if(tx_path != BB_PATH_A && tx_path != BB_PATH_B && is_tx2_path)
    {
        rtw_write32_mask(u, REG_CDDTXP, 0xfff00000, 0x043);
        rtw_write32_mask(u, REG_ADCINI, 0xf0000000, 0xc);
    }

    rtw_write32_mask(u, REG_RXDESC, BIT(22), 0x0);
    rtw_write32_mask(u, REG_RXDESC, BIT(18), 0x0);

    if(rx_path & BB_PATH_A)
        rtw_write32_mask(u, REG_ADCINI, 0x0f000000, 0x0);
    else if(rx_path & BB_PATH_B)
        rtw_write32_mask(u, REG_ADCINI, 0x0f000000, 0x5);

    rtw_write32_mask(u, REG_RXPSEL, MASKBYTE0, (rx_path << 4) | rx_path);

    if(rx_path == BB_PATH_A || rx_path == BB_PATH_B)
    {
        rtw_write32_mask(u, REG_ANTWT, BIT(16), 0x0);
        rtw_write32_mask(u, REG_HTSTFWT, BIT(28), 0x0);
        rtw_write32_mask(u, REG_MRC, BIT(23), 0x0);
    } else {
        rtw_write32_mask(u, REG_ANTWT, BIT(16), 0x1);
        rtw_write32_mask(u, REG_HTSTFWT, BIT(28), 0x1);
        rtw_write32_mask(u, REG_MRC, BIT(23), 0x1);
    }

    for(counter = 100; counter > 0; counter--)
    {
        rtw_write_rf(u, RF_PATH_A, RF_LUTWE, RFREG_MASK, 0x80000);
        rtw_write_rf(u, RF_PATH_A, RF_LUTWA, RFREG_MASK, 0x00001);
        if(rtw_read_rf(u, RF_PATH_A, 0x33, RFREG_MASK) == 0x00001)
            break;
    }
    if(counter <= 0)
    {
        psdAddErrorMsg(RETURN_FAIL, (STRPTR) rtw_libname, "Write RF mode table fail.");
        return FALSE;
    }

    rtw_write_rf(u, RF_PATH_A, RF_LUTWE, RFREG_MASK, 0x80000);
    rtw_write_rf(u, RF_PATH_A, RF_LUTWA, RFREG_MASK, 0x00001);
    rtw_write_rf(u, RF_PATH_A, RF_LUTWD1, RFREG_MASK, 0x00034);
    rtw_write_rf(u, RF_PATH_A, RF_LUTWD0, RFREG_MASK, 0x4080c);
    rtw_write_rf(u, RF_PATH_A, RF_LUTWE, RFREG_MASK, 0x00000);
    rtw_write_rf(u, RF_PATH_A, RF_LUTWE, RFREG_MASK, 0x00000);

    rtw8822b_toggle_igi(u);
    rtw8822b_set_channel_cca(u, 1, RTW_CHANNEL_WIDTH_20);
    rtw8822b_set_channel_rfe_ifem(u, u->ru_Channel);
    return TRUE;
}

static void rtw8822b_phy_rfe_init(struct RtwUnit *u)
{
    /* chip top mux */
    rtw_write32_mask(u, 0x64, BIT(29) | BIT(28), 0x3);
    rtw_write32_mask(u, 0x4c, BIT(26) | BIT(25), 0x0);
    rtw_write32_mask(u, 0x40, BIT(2), 0x1);
    /* from s0 or s1 */
    rtw_write32_mask(u, 0x1990, 0x3f, 0x30);
    rtw_write32_mask(u, 0x1990, BIT(11) | BIT(10), 0x3);
    /* input or output */
    rtw_write32_mask(u, 0x974, 0x3f, 0x3f);
    rtw_write32_mask(u, 0x974, BIT(11) | BIT(10), 0x3);
}

static void rtw_bf_phy_init(struct RtwUnit *u)
{
    const UBYTE retry_limit = 0xA, ndpa_rate = 0x10, ack_policy = 3;
    ULONG tmp32;
    UBYTE tmp8;

    tmp32 = rtw_read32(u, REG_MU_TX_CTL);
    tmp32 |= BIT_MU_P1_WAIT_STATE_EN;
    tmp32 &= ~BIT_MASK_R_MU_RL;
    tmp32 |= (retry_limit << BIT_SHIFT_R_MU_RL) & BIT_MASK_R_MU_RL;
    tmp32 &= ~BIT_EN_MU_MIMO;
    tmp32 &= ~BIT_MASK_R_MU_TABLE_VALID;
    rtw_write32(u, REG_MU_TX_CTL, tmp32);

    tmp8 = ack_policy << BIT_SHIFT_WMAC_TXMU_ACKPOLICY;
    tmp8 |= BIT_WMAC_TXMU_ACKPOLICY_EN;
    rtw_write8(u, REG_WMAC_MU_BF_OPTION, tmp8);

    rtw_write16(u, REG_WMAC_MU_BF_CTL, 0);
    rtw_write32_set(u, REG_TXBF_CTRL, BIT_USE_NDPA_PARAMETER);
    rtw_write8(u, REG_NDPA_OPT_CTRL, ndpa_rate);
    rtw_write32_mask(u, REG_BBPSF_CTRL, BIT_MASK_CSI_RATE, DESC_RATE6M);
}

static const UWORD rtw8822b_txscale_tbl[37] =
{
    0x081, 0x088, 0x090, 0x099, 0x0a2, 0x0ac, 0x0b6, 0x0c0, 0x0cc, 0x0d8,
    0x0e5, 0x0f2, 0x101, 0x110, 0x120, 0x131, 0x143, 0x156, 0x16a, 0x180,
    0x197, 0x1af, 0x1c8, 0x1e3, 0x200, 0x21e, 0x23e, 0x261, 0x285, 0x2ab,
    0x2d3, 0x2fe, 0x32b, 0x35c, 0x38e, 0x3c4, 0x3fe
};

static void rtw8822b_pwrtrack_init(struct RtwUnit *u)
{
    ULONG swing = rtw_read32_mask(u, 0xc1c, 0xffe00000);
    UBYTE i;

    for(i = 0; i < 37; i++)
        if(swing == rtw8822b_txscale_tbl[i])
            break;
    u->ru_DefaultOfdmIndex = (i >= 37) ? 24 : i;
}

/* rtw8822b_phy_set_param() */
LONG rtw_phy_set_param(struct RtwUnit *u)
{
    UBYTE crystal_cap;

    u->ru_AntennaTx = u->ru_RfPaths > 1 ? BB_PATH_AB : BB_PATH_A;
    u->ru_AntennaRx = RTW_ONE_STREAM ? BB_PATH_A : u->ru_AntennaTx;

    if(u->ru_RfeOption != 3 && u->ru_RfeOption != 5)
    {
        psdAddErrorMsg(RETURN_FAIL, (STRPTR) rtw_libname,
                       "RFE type %ld not supported yet.", (ULONG) u->ru_RfeOption);
        return RTW_EINVAL;
    }

    /* power on BB/RF domain */
    rtw_write8_set(u, REG_SYS_FUNC_EN, BIT_FEN_BB_RSTB | BIT_FEN_BB_GLB_RST);
    rtw_write8_set(u, REG_RF_CTRL, BIT_RF_EN | BIT_RF_RSTB | BIT_RF_SDM_RSTB);
    rtw_write32_set(u, REG_WLRF1, BIT_WLRF1_BBRF_EN);

    /* pre init before header files config */
    rtw_write32_clr(u, REG_RXPSEL, BIT_RX_PSEL_RST);

    rtw_phy_load_tables(u);
    if(u->ru_RegErrors)
        return RTW_EBUSY;

    crystal_cap = u->ru_XtalCap & 0x3F;
    rtw_write32_mask(u, 0x24, 0x7e000000, crystal_cap);
    rtw_write32_mask(u, 0x28, 0x7e, crystal_cap);

    /* post init after header files config */
    rtw_write32_set(u, REG_RXPSEL, BIT_RX_PSEL_RST);

    if(!rtw8822b_config_trx_mode(u, u->ru_AntennaTx, u->ru_AntennaRx, FALSE))
        return RTW_EBUSY;

    /* rtw_phy_init(): software DM state only for now */
    u->ru_IgiInit = rtw_read32_mask(u, 0xc50, 0x7f);

    rtw8822b_phy_rfe_init(u);
    rtw8822b_pwrtrack_init(u);

    rtw_bf_phy_init(u);
    rtw_write32(u, 0x1C94, 0xAFFFAFFF);   /* grouping bitmap parameters */

    return u->ru_RegErrors ? RTW_EBUSY : RTW_OK;
}
