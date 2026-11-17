#ifndef RTW_REG_H
#define RTW_REG_H

/* Register subset from rtw88/reg.h, main.h, mac.h, fw.h
 * (GPL-2.0 OR BSD-3-Clause, Copyright(c) 2018-2019 Realtek Corporation). */

#include "linux_defs.h"


#define REG_USB_RPWM        0xFE58


/* power sequence commands (rtw88/main.h) */
#define cut_version_to_mask(cut) (0x1 << ((cut) + 1))

struct rtw_pwr_seq_cmd
{
    UWORD offset;
    UBYTE cut_mask;
    UBYTE intf_mask;
    UBYTE base;
    UBYTE cmd;
    UBYTE mask;
    UBYTE value;
};

/* 8822B chip parameters (rtw8822b_hw_spec) */
#define RTW8822B_SYS_FUNC_EN   0xDC
#define RTW8822B_PHY_EFUSE     1024
#define RTW8822B_LOG_EFUSE     768
#define RTW8822B_PTCT_EFUSE    96

/* 8822B logical efuse layout (struct rtw8822b_efuse / rtw8822bu_efuse) */
#define EFUSE_RTL_ID           0x000
#define EFUSE_USB_MODE         0x006
#define EFUSE_TXPWR_IDX        0x010
#define EFUSE_CHANNEL_PLAN     0x0b8
#define EFUSE_XTAL_K           0x0b9
#define EFUSE_THERMAL_METER    0x0ba
#define EFUSE_PA_TYPE          0x0bc
#define EFUSE_LNA_TYPE_2G      0x0bd
#define EFUSE_LNA_TYPE_5G      0x0bf
#define EFUSE_RF_BOARD_OPTION  0x0c1
#define EFUSE_RF_BT_SETTING    0x0c3
#define EFUSE_RFE_OPTION       0x0ca
#define EFUSE_COUNTRY_CODE     0x0cb
#define EFUSE_U_VID            0x100
#define EFUSE_U_PID            0x102
#define EFUSE_U_MAC_ADDR       0x107
#define EFUSE_U_VENDOR_NAME    0x10f
#define EFUSE_U_DEVICE_NAME    0x118

/* firmware download (rtw88/reg.h, mac.h, fw.h) */
#define REG_LTECOEX_CTRL        0x1700
#define REG_LTECOEX_WDATA       0x1704
#define REG_LTECOEX_RDATA       0x1708


#define TX_DESC_SIZE            48

#endif /* RTW_REG_H */
