/*
 * eFuse reading for RTL8822BU.
 * Ported from Linux rtw88/efuse.c and rtw8822b.c (GPL-2.0 OR BSD-3-Clause,
 * Copyright(c) 2018-2019 Realtek Corporation).
 */

#include "common.h"
#include "rtw.h"
#include "reg.h"

#define ps u->ru_PsdBase

#define invalid_efuse_header(hdr1, hdr2) \
    ((hdr1) == 0xff || (((hdr1) & 0x1f) == 0xf && (hdr2) == 0xff))
#define invalid_efuse_content(word_en, i) \
    (((word_en) & BIT(i)) != 0x0)
#define get_efuse_blk_idx_2_byte(hdr1, hdr2) \
    ((((hdr2) & 0xf0) >> 1) | (((hdr1) >> 5) & 0x07))
#define get_efuse_blk_idx_1_byte(hdr1) \
    (((hdr1) & 0xf0) >> 4)
#define block_idx_to_logical_idx(blk_idx, i) \
    (((blk_idx) << 3) + ((i) << 1))

static LONG rtw_dump_logical_efuse_map(const UBYTE *phy_map, UBYTE *log_map)
{
    const ULONG physical_size = RTW8822B_PHY_EFUSE;
    const ULONG protect_size  = RTW8822B_PTCT_EFUSE;
    const ULONG logical_size  = RTW8822B_LOG_EFUSE;
    ULONG phy_idx, log_idx;
    UBYTE hdr1, hdr2, blk_idx, word_en;
    int i;

    for(phy_idx = 0; phy_idx < physical_size - protect_size;)
    {
        hdr1 = phy_map[phy_idx];
        hdr2 = phy_map[phy_idx + 1];
        if(invalid_efuse_header(hdr1, hdr2))
            break;

        if((hdr1 & 0x1f) == 0xf)
        {
            /* 2-byte header format */
            blk_idx = get_efuse_blk_idx_2_byte(hdr1, hdr2);
            word_en = hdr2 & 0xf;
            phy_idx += 2;
        } else {
            /* 1-byte header format */
            blk_idx = get_efuse_blk_idx_1_byte(hdr1);
            word_en = hdr1 & 0xf;
            phy_idx += 1;
        }

        for(i = 0; i < 4; i++)
        {
            if(invalid_efuse_content(word_en, i))
                continue;

            log_idx = block_idx_to_logical_idx(blk_idx, i);
            if(phy_idx + 1 > physical_size - protect_size ||
               log_idx + 1 > logical_size)
                return RTW_EINVAL;

            log_map[log_idx] = phy_map[phy_idx];
            log_map[log_idx + 1] = phy_map[phy_idx + 1];
            phy_idx += 2;
        }
    }
    return RTW_OK;
}

static LONG rtw_dump_physical_efuse_map(struct RtwUnit *u, UBYTE *map)
{
    ULONG efuse_ctl, addr, cnt;
    UBYTE ldo;

    /* 8822B has no efuse_grant op */

    /* switch_efuse_bank: WiFi bank */
    rtw_write32_mask(u, REG_LDO_EFUSE_CTRL, BIT_MASK_EFUSE_BANK_SEL, 0);

    /* disable 2.5V LDO (rtw8822b_cfg_ldo25) */
    ldo = rtw_read8(u, REG_LDO_EFUSE_CTRL + 3);
    rtw_write8(u, REG_LDO_EFUSE_CTRL + 3, ldo & ~BIT_LDO25_EN);

    efuse_ctl = rtw_read32(u, REG_EFUSE_CTRL);

    for(addr = 0; addr < RTW8822B_PHY_EFUSE; addr++)
    {
        efuse_ctl &= ~(BIT_MASK_EF_DATA | BITS_EF_ADDR);
        efuse_ctl |= (addr & BIT_MASK_EF_ADDR) << BIT_SHIFT_EF_ADDR;
        rtw_write32(u, REG_EFUSE_CTRL, efuse_ctl & ~BIT_EF_FLAG);

        cnt = 0;
        do {
            efuse_ctl = rtw_read32(u, REG_EFUSE_CTRL);
            if(++cnt > 1000)
            {
                psdAddErrorMsg(RETURN_FAIL, (STRPTR) rtw_libname,
                               "eFuse read timeout at 0x%03lx", addr);
                return RTW_EBUSY;
            }
            if(u->ru_RegErrors)
                return RTW_EBUSY;
        } while(!(efuse_ctl & BIT_EF_FLAG));

        map[addr] = (UBYTE) (efuse_ctl & BIT_MASK_EF_DATA);
    }
    return RTW_OK;
}

static void rtw8822b_read_efuse(struct RtwUnit *u, const UBYTE *m)
{
    u->ru_UsbModeSwitch = (m[EFUSE_USB_MODE] >> 7) & 1;
    u->ru_RfeOption     = m[EFUSE_RFE_OPTION];
    u->ru_RfBoardOption = m[EFUSE_RF_BOARD_OPTION];
    u->ru_XtalCap       = m[EFUSE_XTAL_K];
    u->ru_PaType        = m[EFUSE_PA_TYPE];
    u->ru_LnaType2g     = m[EFUSE_LNA_TYPE_2G];
    u->ru_LnaType5g     = m[EFUSE_LNA_TYPE_5G];
    u->ru_ChannelPlan   = m[EFUSE_CHANNEL_PLAN];
    u->ru_CountryCode[0] = m[EFUSE_COUNTRY_CODE];
    u->ru_CountryCode[1] = m[EFUSE_COUNTRY_CODE + 1];
    u->ru_BtSetting     = m[EFUSE_RF_BT_SETTING];
    u->ru_ThermalMeter  = m[EFUSE_THERMAL_METER];
    CopyMem((APTR) &m[EFUSE_U_MAC_ADDR], u->ru_MacAddr, 6);

    /* defaults applied by rtw_chip_efuse_info_setup() */
    if(u->ru_XtalCap == 0xff)       u->ru_XtalCap = 0;
    if(u->ru_PaType == 0xff)        u->ru_PaType = 0;
    if(u->ru_LnaType2g == 0xff)     u->ru_LnaType2g = 0;
    if(u->ru_LnaType5g == 0xff)     u->ru_LnaType5g = 0;
    if(u->ru_ChannelPlan == 0xff)   u->ru_ChannelPlan = 0x7f;
    if(u->ru_RfBoardOption == 0xff) u->ru_RfBoardOption = 0;
}

LONG rtw_parse_efuse_map(struct RtwUnit *u)
{
    UBYTE *phy_map;
    LONG ret;

    if(!u->ru_EfuseMap &&
       !(u->ru_EfuseMap = AllocVec(RTW8822B_LOG_EFUSE, MEMF_PUBLIC)))
        return RTW_ENOMEM;
    if(!(phy_map = AllocVec(RTW8822B_PHY_EFUSE, MEMF_PUBLIC)))
        return RTW_ENOMEM;

    if((ret = rtw_dump_physical_efuse_map(u, phy_map)))
    {
        psdAddErrorMsg(RETURN_FAIL, (STRPTR) rtw_libname, "Failed to dump eFuse physical map.");
        goto out;
    }

    memset(u->ru_EfuseMap, 0xff, RTW8822B_LOG_EFUSE);
    if((ret = rtw_dump_logical_efuse_map(phy_map, u->ru_EfuseMap)))
    {
        psdAddErrorMsg(RETURN_FAIL, (STRPTR) rtw_libname, "Failed to build eFuse logical map.");
        goto out;
    }

    rtw8822b_read_efuse(u, u->ru_EfuseMap);

out:
    FreeVec(phy_map);
    return ret;
}

/* Reads the report requested by writing C2H_HW_FEATURE_DUMP after power on. */
void rtw_read_hw_feature(struct RtwUnit *u)
{
    UBYTE id;
    int i;

    u->ru_HwFeatureValid = FALSE;
    id = rtw_read8(u, REG_C2HEVT);
    if(id != C2H_HW_FEATURE_REPORT)
    {
        psdAddErrorMsg(RETURN_WARN, (STRPTR) rtw_libname,
                       "No HW feature report (C2HEVT=0x%02lx).", (ULONG) id);
        return;
    }
    for(i = 0; i < HW_FEATURE_LEN; i++)
        u->ru_HwFeature[i] = rtw_read8(u, REG_C2HEVT + 2 + i);
    rtw_write8(u, REG_C2HEVT, 0);
    u->ru_HwFeatureValid = TRUE;
}
