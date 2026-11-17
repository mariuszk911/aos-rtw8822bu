/*
 * MAC power on/off for RTL8822BU.
 * Ported from Linux rtw88/mac.c (GPL-2.0 OR BSD-3-Clause,
 * Copyright(c) 2018-2019 Realtek Corporation).
 */

#include "common.h"
#include "rtw.h"
#include "reg.h"
#include "pwrseq_8822b.h"

#define ps u->ru_PsdBase

/* Each vendor request already costs >=125us (one microframe), so short
 * delays are covered by the USB round trip; longer ones use psdDelayMS. */
void rtw_delay_us(struct RtwUnit *u, ULONG us)
{
    if(us >= 1000)
        psdDelayMS((us + 999) / 1000);
}

static LONG rtw_mac_pre_system_cfg(struct RtwUnit *u)
{
    ULONG value32;
    UBYTE value8;

    rtw_write8(u, REG_RSV_CTRL, 0);

    /* USB: no HCI-specific step */

    /* config PIN Mux */
    value32 = rtw_read32(u, REG_PAD_CTRL1);
    value32 |= BIT_PAPE_WLBT_SEL | BIT_LNAON_WLBT_SEL;
    rtw_write32(u, REG_PAD_CTRL1, value32);

    value32 = rtw_read32(u, REG_LED_CFG);
    value32 &= ~(BIT_PAPE_SEL_EN | BIT_LNAON_SEL_EN);
    rtw_write32(u, REG_LED_CFG, value32);

    value32 = rtw_read32(u, REG_GPIO_MUXCFG);
    value32 |= BIT_WLRFE_4_5_EN;
    rtw_write32(u, REG_GPIO_MUXCFG, value32);

    /* disable BB/RF */
    value8 = rtw_read8(u, REG_SYS_FUNC_EN);
    value8 &= ~(BIT_FEN_BB_RSTB | BIT_FEN_BB_GLB_RST);
    rtw_write8(u, REG_SYS_FUNC_EN, value8);

    value8 = rtw_read8(u, REG_RF_CTRL);
    value8 &= ~(BIT_RF_SDM_RSTB | BIT_RF_RSTB | BIT_RF_EN);
    rtw_write8(u, REG_RF_CTRL, value8);

    value32 = rtw_read32(u, REG_WLRF1);
    value32 &= ~BIT_WLRF1_BBRF_EN;
    rtw_write32(u, REG_WLRF1, value32);

    return RTW_OK;
}

static BOOL rtw_pwr_poll(struct RtwUnit *u, ULONG addr, UBYTE mask, UBYTE target)
{
    ULONG tries;

    target &= mask;
    /* Linux: 20000 x 50us = 1s. Here: fast polls first, then 1ms steps. */
    for(tries = 0; tries < 1100; tries++)
    {
        if((rtw_read8(u, addr) & mask) == target)
            return TRUE;
        if(tries >= 100)
            psdDelayMS(1);
    }
    return FALSE;
}

static LONG rtw_sub_pwr_seq_parser(struct RtwUnit *u, UBYTE intf_mask, UBYTE cut_mask,
                                   const struct rtw_pwr_seq_cmd *cmd)
{
    const struct rtw_pwr_seq_cmd *c;
    UBYTE value;

    for(c = cmd; c->cmd != RTW_PWR_CMD_END; c++)
    {
        if(!(c->intf_mask & intf_mask) || !(c->cut_mask & cut_mask))
            continue;

        switch(c->cmd)
        {
            case RTW_PWR_CMD_WRITE:
                value = rtw_read8(u, c->offset);
                value &= ~c->mask;
                value |= (c->value & c->mask);
                rtw_write8(u, c->offset, value);
                break;

            case RTW_PWR_CMD_POLLING:
                if(!rtw_pwr_poll(u, c->offset, c->mask, c->value))
                {
                    psdAddErrorMsg(RETURN_FAIL, (STRPTR) rtw_libname,
                                   "Power seq: poll timeout reg=0x%04lx mask=0x%02lx value=0x%02lx",
                                   (ULONG) c->offset, (ULONG) c->mask, (ULONG) c->value);
                    return RTW_EBUSY;
                }
                break;

            case RTW_PWR_CMD_DELAY:
                if(c->value == RTW_PWR_DELAY_US)
                    rtw_delay_us(u, c->offset);
                else
                    psdDelayMS(c->offset);
                break;

            case RTW_PWR_CMD_READ:
                break;

            default:
                return RTW_EINVAL;
        }
    }
    return RTW_OK;
}

static LONG rtw_pwr_seq_parser(struct RtwUnit *u, const struct rtw_pwr_seq_cmd * const *seq)
{
    UBYTE cut_mask = cut_version_to_mask(u->ru_CutVersion);
    LONG ret;

    for(; *seq; seq++)
    {
        if((ret = rtw_sub_pwr_seq_parser(u, RTW_PWR_INTF_USB_MSK, cut_mask, *seq)))
            return ret;
    }
    return RTW_OK;
}

static LONG rtw_mac_power_switch(struct RtwUnit *u, BOOL pwr_on)
{
    UBYTE rpwm;
    BOOL cur_pwr;
    LONG ret;

    /* 8822B has a 3081 WCPU */
    rpwm = rtw_read8(u, REG_USB_RPWM);
    /* Check FW still exist or not */
    if(rtw_read16(u, REG_MCUFW_CTRL) == 0xC078)
    {
        rpwm = (rpwm ^ BIT_RPWM_TOGGLE) & BIT_RPWM_TOGGLE;
        rtw_write8(u, REG_USB_RPWM, rpwm);
    }

    if(rtw_read8(u, REG_CR) == 0xea)
        cur_pwr = FALSE;
    else if(rtw_read8(u, REG_SYS_STATUS1 + 1) & BIT(0))
        cur_pwr = FALSE;
    else
        cur_pwr = TRUE;

    if(pwr_on == cur_pwr)
        return RTW_EALREADY;

    if(!pwr_on)
        u->ru_PowerOn = FALSE;

    ret = rtw_pwr_seq_parser(u, pwr_on ? card_enable_flow_8822b : card_disable_flow_8822b);

    if(pwr_on)
        rtw_write8_clr(u, REG_SYS_STATUS1 + 1, BIT(0));

    if(!ret && pwr_on)
        u->ru_PowerOn = TRUE;

    return ret;
}

static LONG rtw_mac_init_system_cfg(struct RtwUnit *u)
{
    ULONG value, tmp;
    UBYTE value8;

    value = rtw_read32(u, REG_CPU_DMEM_CON);
    value |= BIT_WL_PLATFORM_RST | BIT_DDMA_EN;
    rtw_write32(u, REG_CPU_DMEM_CON, value);

    rtw_write8_set(u, REG_SYS_FUNC_EN + 1, RTW8822B_SYS_FUNC_EN);
    value8 = (rtw_read8(u, REG_CR_EXT + 3) & 0xF0) | 0x0C;
    rtw_write8(u, REG_CR_EXT + 3, value8);

    /* disable boot-from-flash for driver's DL FW */
    tmp = rtw_read32(u, REG_MCUFW_CTRL);
    if(tmp & BIT_BOOT_FSPI_EN)
    {
        rtw_write32(u, REG_MCUFW_CTRL, tmp & ~BIT_BOOT_FSPI_EN);
        value = rtw_read32(u, REG_GPIO_MUXCFG) & ~BIT_FSPI_EN;
        rtw_write32(u, REG_GPIO_MUXCFG, value);
    }
    return RTW_OK;
}

LONG rtw_mac_power_on(struct RtwUnit *u)
{
    LONG ret;

    if((ret = rtw_mac_pre_system_cfg(u)))
        goto err;

    ret = rtw_mac_power_switch(u, TRUE);
    if(ret == RTW_EALREADY)
    {
        rtw_mac_power_switch(u, FALSE);
        if((ret = rtw_mac_pre_system_cfg(u)))
            goto err;
        if((ret = rtw_mac_power_switch(u, TRUE)))
            goto err;
    }
    else if(ret)
    {
        goto err;
    }

    if((ret = rtw_mac_init_system_cfg(u)))
        goto err;

    return RTW_OK;

err:
    psdAddErrorMsg(RETURN_FAIL, (STRPTR) rtw_libname, "MAC power on failed (%ld).", ret);
    return ret;
}

void rtw_mac_power_off(struct RtwUnit *u)
{
    rtw_mac_power_switch(u, FALSE);
}
