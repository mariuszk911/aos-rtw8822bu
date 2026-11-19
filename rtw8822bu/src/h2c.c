/*
 * Host-to-card commands, WiFi-only coexistence setup, start config.
 * Ported from Linux rtw88/fw.c, coex.c, sec.c (GPL-2.0 OR BSD-3-Clause,
 * Copyright(c) 2018-2019 Realtek Corporation).
 */

#include "common.h"
#include "rtw.h"
#include "reg.h"

#define ps u->ru_PsdBase

static inline void put_le32(UBYTE *p, ULONG v)
{
    p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24;
}

/* ------------------------------------------------------------------ */
/* H2C mailbox (rtw_fw_send_h2c_command)                               */

LONG rtw_h2c_mailbox(struct RtwUnit *u, ULONG w0, ULONG w1)
{
    static const UWORD box_reg[4]    = { REG_HMEBOX0, REG_HMEBOX1, REG_HMEBOX2, REG_HMEBOX3 };
    static const UWORD box_ex_reg[4] = { REG_HMEBOX0_EX, REG_HMEBOX1_EX, REG_HMEBOX2_EX, REG_HMEBOX3_EX };
    UBYTE box = u->ru_H2CBox;
    ULONG tries;

    for(tries = 0; tries < 30; tries++)
    {
        if(!((rtw_read8(u, REG_HMETFR) >> box) & 1))
            break;
        psdDelayMS(1);
    }
    if(tries == 30)
    {
        psdAddErrorMsg(RETURN_FAIL, (STRPTR) rtw_libname, "H2C mailbox %ld busy.", (ULONG) box);
        return RTW_EBUSY;
    }

    rtw_write32(u, box_ex_reg[box], w1);
    rtw_write32(u, box_reg[box], w0);
    u->ru_H2CBox = (box + 1) & 3;
    return RTW_OK;
}

/* ------------------------------------------------------------------ */
/* H2C packets (rtw_fw_send_h2c_packet via the H2C queue)              */

static void h2c_pkt_set_header(UBYTE *pkt, UBYTE sub_id, UWORD total_len)
{
    /* category 0x01 [6:0], cmd id 0xff [15:8], sub cmd id [31:16] */
    put_le32(pkt + 0, H2C_PKT_CATEGORY | (H2C_PKT_CMD_ID << 8) | ((ULONG) sub_id << 16));
    /* total len [15:0], seq [31:16] filled at send time */
    put_le32(pkt + 4, total_len);
}

static void rtw_fw_send_h2c_packet(struct RtwUnit *u, UBYTE *pkt)
{
    pkt[6] = u->ru_H2CSeq;
    pkt[7] = u->ru_H2CSeq >> 8;
    if(rtw_usb_write_data(u, TX_DESC_QSEL_H2C, 0, FALSE, pkt, H2C_PKT_SIZE))
        psdAddErrorMsg(RETURN_FAIL, (STRPTR) rtw_libname, "Failed to send H2C packet.");
    u->ru_H2CSeq++;
}

/* rtw_fw_do_iqk(): H2C_PKT_IQK, clear = 0, segment_iqk = 0 */
void rtw_fw_do_iqk(struct RtwUnit *u)
{
    UBYTE pkt[H2C_PKT_SIZE];

    memset(pkt, 0, sizeof(pkt));
    h2c_pkt_set_header(pkt, 0x0e, H2C_PKT_HDR_SIZE + 1);
    rtw_fw_send_h2c_packet(u, pkt);
}

void rtw_fw_send_general_info(struct RtwUnit *u)
{
    UBYTE pkt[H2C_PKT_SIZE];

    memset(pkt, 0, sizeof(pkt));
    h2c_pkt_set_header(pkt, H2C_PKT_GENERAL_INFO, H2C_PKT_HDR_SIZE + 4);
    /* FW TX boundary [23:16] of word 2 */
    pkt[10] = (UBYTE) (u->ru_Fifo.rsvd_fw_txbuf_addr - u->ru_Fifo.rsvd_boundary);
    rtw_fw_send_h2c_packet(u, pkt);
}

void rtw_fw_send_phydm_info(struct RtwUnit *u)
{
    UBYTE pkt[H2C_PKT_SIZE];

    memset(pkt, 0, sizeof(pkt));
    h2c_pkt_set_header(pkt, H2C_PKT_PHYDM_INFO, H2C_PKT_HDR_SIZE + 8);
    pkt[8]  = u->ru_RfeOption;
    pkt[9]  = u->ru_RfPaths > 1 ? FW_RF_2T2R : FW_RF_1T1R;
    pkt[10] = u->ru_CutVersion;
    pkt[11] = (u->ru_AntennaTx & 0xf) | (u->ru_AntennaRx << 4);   /* rx ant [27:24], tx ant [31:28] */
    rtw_fw_send_h2c_packet(u, pkt);
}

/* ------------------------------------------------------------------ */
/* BT coexistence for a board without Bluetooth (efuse btcoex = 0).
 * rtw_coex_power_on_setting() + rtw_coex_init_hw_config(wifi_only=true),
 * reduced to the register writes they produce for RFE type 3 / 2T2R.
 * Verified against a Linux usbmon trace of the same card. */

void rtw_coex_wifi_only_init(struct RtwUnit *u)
{
    /* --- rtw_coex_power_on_setting --- */
    rtw_write8_set(u, REG_SYS_FUNC_EN, BIT_FEN_BB_GLB_RST | BIT_FEN_BB_RSTB);

    /* rtw_coex_set_rfe_type / set_ant_path(POWERON): antenna switch to BT side */
    rtw_write8(u, 0x0974, 0xff);
    rtw_write8(u, 0x1991, 0x0c);
    rtw_write8(u, 0x0cbe, 0x00);
    ltecoex_reg_write(u, 0x38, 0x0000dd03);     /* GNT_BT/GNT_WL by SW */
    ltecoex_reg_write(u, 0xa0, 0x0000ffff);     /* coex break table WL */
    ltecoex_reg_write(u, 0xa4, 0x0000ffff);     /* coex break table BT */
    rtw_write8(u, 0x0073, 0x06);
    rtw_write8(u, 0x004e, 0x20);
    rtw_write8(u, 0x004f, 0x01);
    rtw_write8(u, 0x0cb4, 0x77);
    rtw_write8(u, 0x0cbd, 0x01);

    /* rtw_coex_table(case 1) */
    rtw_write32(u, 0x06c0, 0x55555555);
    rtw_write32(u, 0x06c4, 0x55555555);
    rtw_write32(u, 0x06c8, 0xf0ffffff);

    rtw_write8(u, 0xff1a, 0x00);                /* red x issue */

    /* rtw_coex_set_gnt_debug */
    rtw_write8(u, 0x0066, 0x27);
    rtw_write8(u, 0x0067, 0x36);
    rtw_write8(u, 0x0042, 0x00);
    rtw_write8(u, 0x0065, 0x20);
    rtw_write8(u, 0x0073, 0x06);

    /* --- __rtw_coex_init_hw_config(wifi_only) --- */
    rtw_h2c_mailbox(u, 0x00010c69, 0);          /* BT info query / monitor enable */
    rtw_write8_set(u, REG_BCN_CTRL, BIT_EN_BCN_FUNCTION);
    rtw_write16(u, REG_WIFI_BT_INFO, 0x8002);

    rtw_write8(u, 0x0974, 0xff);
    rtw_write8(u, 0x1991, 0x0c);
    rtw_write8(u, 0x0cbe, 0x00);
    ltecoex_reg_write(u, 0x38, 0x0000dd03);
    ltecoex_reg_write(u, 0xa0, 0x0000ffff);
    ltecoex_reg_write(u, 0xa4, 0x0000ffff);

    /* rtw_coex_set_init */
    rtw_write8(u, 0x0790, 0x05);
    rtw_write8(u, 0x0778, 0x01);
    rtw_write8(u, 0x04c6, 0x14);                /* WL priority: TX rsp, beacon, beacon queue */
    rtw_write16(u, 0x0762, 0x1000);
    rtw_write8(u, 0x06cc, 0x18);
    rtw_write8(u, 0x06cf, 0x08);

    /* set_ant_path(WONLY): GNT_WL = 1, GNT_BT = 0 */
    ltecoex_reg_write(u, 0x38, 0x00005d03);
    ltecoex_reg_write(u, 0x38, 0x00005503);
    ltecoex_reg_write(u, 0x38, 0x00007503);
    ltecoex_reg_write(u, 0x38, 0x00007703);
    rtw_write8(u, 0x0073, 0x06);
    rtw_write8(u, 0x004e, 0x20);
    rtw_write8(u, 0x004f, 0x01);
    rtw_write8(u, 0x0cb4, 0x77);
    rtw_write8(u, 0x0cbd, 0x02);

    rtw_write16(u, REG_WIFI_BT_INFO, 0x8003);   /* scoreboard: active | on/off */
    rtw_write32(u, 0x06c0, 0x55555555);
    rtw_write32(u, 0x06c4, 0x55555555);
    rtw_write32(u, 0x06c8, 0xf0ffffff);

    rtw_h2c_mailbox(u, 0x00000060, 0);          /* WL channel info: off */
}

/* rtw_core_start(): security engine on, RX filter (as mac80211 configured it in the trace) */
void rtw_core_start_cfg(struct RtwUnit *u)
{
    rtw_write16(u, REG_CR, rtw_read16(u, REG_CR) | RTW_SEC_ENGINE_EN);
    /* TX encryption + RX decryption, default key search (0xcf), exactly
       what Linux rtw88 writes (checked in a usbmon capture) */
    rtw_write16(u, RTW_SEC_CONFIG, rtw_read16(u, RTW_SEC_CONFIG) | 0x00cf);
    /* scanning value from the trace: CBSSID_BCN off so beacons of all BSSes pass */
    rtw_write32(u, REG_RCR, RTW_RX_MULTICAST ? 0xf410400e : (0xf410400e & ~BIT(2)));   /* BIT(2) = AM */
}
