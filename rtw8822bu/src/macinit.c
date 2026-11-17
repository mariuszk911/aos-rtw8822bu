/*
 * MAC init after firmware download: TX/RX FIFO, queues, H2C queue,
 * 8822B protocol/EDCA/WMAC registers, RX driver info, USB burst config.
 * Ported from Linux rtw88/mac.c, rtw8822b.c, usb.c (GPL-2.0 OR BSD-3-Clause,
 * Copyright(c) 2018-2019 Realtek Corporation).
 */

#include "common.h"
#include "rtw.h"
#include "reg.h"

#define ps u->ru_PsdBase

/* rtw8822b_hw_spec */
#define CHIP_TXFF_SIZE          262144
#define CHIP_RXFF_SIZE          24576
#define CHIP_RSVD_DRV_PG_NUM    8
#define CHIP_CSI_BUF_PG_NUM     0
#define CHIP_USB_TX_AGG_DESC    3

/* page_table_8822b[3] / rqpn_table_8822b[3]: USB with 3 bulk OUT endpoints */
static const UWORD pg_tbl_usb3[5] = { 64, 64, 64, 0, 1 };   /* hq, nq, lq, exq, gapq */
enum { DMA_EXTRA = 0, DMA_LOW = 1, DMA_NORMAL = 2, DMA_HIGH = 3 };
static const UBYTE rqpn_usb3[6] = { DMA_NORMAL, DMA_NORMAL, DMA_LOW, DMA_LOW, DMA_HIGH, DMA_HIGH };
#define RQ_VO 0
#define RQ_VI 1
#define RQ_BE 2
#define RQ_BK 3
#define RQ_MG 4
#define RQ_HI 5

static void rtw_write8_mask(struct RtwUnit *u, ULONG addr, ULONG mask, UBYTE data)
{
    ULONG shift = 0;
    UBYTE orig;

    mask &= 0xff;
    while(mask && !((mask >> shift) & 1)) shift++;
    orig = rtw_read8(u, addr);
    rtw_write8(u, addr, (orig & ~mask) | ((data << shift) & mask));
}

static LONG txdma_queue_mapping(struct RtwUnit *u)
{
    UWORD map = 0;

    if(u->ru_NumOut != 3)
    {
        psdAddErrorMsg(RETURN_FAIL, (STRPTR) rtw_libname,
                       "Unsupported bulk OUT count %ld.", (ULONG) u->ru_NumOut);
        return RTW_EINVAL;
    }

    map |= BIT_TXDMA_HIQ_MAP(rqpn_usb3[RQ_HI]);
    map |= BIT_TXDMA_MGQ_MAP(rqpn_usb3[RQ_MG]);
    map |= BIT_TXDMA_BKQ_MAP(rqpn_usb3[RQ_BK]);
    map |= BIT_TXDMA_BEQ_MAP(rqpn_usb3[RQ_BE]);
    map |= BIT_TXDMA_VIQ_MAP(rqpn_usb3[RQ_VI]);
    map |= BIT_TXDMA_VOQ_MAP(rqpn_usb3[RQ_VO]);
    rtw_write16(u, REG_TXDMA_PQ_MAP, map);

    rtw_write8(u, REG_CR, 0);
    rtw_write8(u, REG_CR, MAC_TRX_ENABLE);
    rtw_write32(u, REG_H2CQ_CSR, BIT_H2CQ_FULL);

    rtw_write8_set(u, REG_TXDMA_PQ_MAP, BIT_RXDMA_ARBBW_EN);
    return RTW_OK;
}

static LONG rtw_set_trx_fifo_info(struct RtwUnit *u)
{
    struct RtwFifo *f = &u->ru_Fifo;
    UWORD cur;

    f->rsvd_drv_pg_num = CHIP_RSVD_DRV_PG_NUM;
    f->txff_pg_num = CHIP_TXFF_SIZE / TX_PAGE_SIZE;
    f->rsvd_pg_num = f->rsvd_drv_pg_num + RSVD_PG_H2C_EXTRAINFO_NUM +
                     RSVD_PG_H2C_STATICINFO_NUM + RSVD_PG_H2CQ_NUM +
                     RSVD_PG_CPU_INSTRUCTION_NUM + RSVD_PG_FW_TXBUF_NUM +
                     CHIP_CSI_BUF_PG_NUM;
    if(f->rsvd_pg_num > f->txff_pg_num)
        return RTW_ENOMEM;

    f->acq_pg_num = f->txff_pg_num - f->rsvd_pg_num;
    f->rsvd_boundary = f->txff_pg_num - f->rsvd_pg_num;

    cur = f->txff_pg_num;
    cur -= CHIP_CSI_BUF_PG_NUM;          f->rsvd_csibuf_addr = cur;
    cur -= RSVD_PG_FW_TXBUF_NUM;         f->rsvd_fw_txbuf_addr = cur;
    cur -= RSVD_PG_CPU_INSTRUCTION_NUM;  f->rsvd_cpu_instr_addr = cur;
    cur -= RSVD_PG_H2CQ_NUM;             f->rsvd_h2cq_addr = cur;
    cur -= RSVD_PG_H2C_STATICINFO_NUM;   f->rsvd_h2c_sta_info_addr = cur;
    cur -= RSVD_PG_H2C_EXTRAINFO_NUM;    f->rsvd_h2c_info_addr = cur;
    cur -= f->rsvd_drv_pg_num;           f->rsvd_drv_addr = cur;

    if(f->rsvd_boundary != f->rsvd_drv_addr)
    {
        psdAddErrorMsg(RETURN_FAIL, (STRPTR) rtw_libname, "Wrong rsvd driver address.");
        return RTW_EINVAL;
    }
    return RTW_OK;
}

static LONG priority_queue_cfg(struct RtwUnit *u)
{
    struct RtwFifo *f = &u->ru_Fifo;
    UWORD pubq_num;
    LONG ret;

    if((ret = rtw_set_trx_fifo_info(u)))
        return ret;

    pubq_num = f->acq_pg_num - pg_tbl_usb3[0] - pg_tbl_usb3[2] -
               pg_tbl_usb3[1] - pg_tbl_usb3[3] - pg_tbl_usb3[4];

    rtw_write16(u, REG_FIFOPAGE_INFO_1, pg_tbl_usb3[0]);   /* hq */
    rtw_write16(u, REG_FIFOPAGE_INFO_2, pg_tbl_usb3[2]);   /* lq */
    rtw_write16(u, REG_FIFOPAGE_INFO_3, pg_tbl_usb3[1]);   /* nq */
    rtw_write16(u, REG_FIFOPAGE_INFO_4, pg_tbl_usb3[3]);   /* exq */
    rtw_write16(u, REG_FIFOPAGE_INFO_5, pubq_num);
    rtw_write32_set(u, REG_RQPN_CTRL_2, BIT_LD_RQPN);

    rtw_write16(u, REG_FIFOPAGE_CTRL_2, f->rsvd_boundary);
    rtw_write8_set(u, REG_FWHW_TXQ_CTRL + 2, BIT_EN_WR_FREE_TAIL >> 16);

    rtw_write16(u, REG_BCNQ_BDNY_V1, f->rsvd_boundary);
    rtw_write16(u, REG_FIFOPAGE_CTRL_2 + 2, f->rsvd_boundary);
    rtw_write16(u, REG_BCNQ1_BDNY_V1, f->rsvd_boundary);
    rtw_write32(u, REG_RXFF_BNDY, CHIP_RXFF_SIZE - C2H_PKT_BUF - 1);

    /* USB */
    rtw_write8_mask(u, REG_AUTO_LLT_V1, BIT_MASK_BLK_DESC_NUM, CHIP_USB_TX_AGG_DESC);
    rtw_write8(u, REG_AUTO_LLT_V1 + 3, CHIP_USB_TX_AGG_DESC);
    rtw_write8_set(u, REG_TXDMA_OFFSET_CHK + 1, BIT(1));

    rtw_write8_set(u, REG_AUTO_LLT_V1, BIT_AUTO_INIT_LLT_V1);
    if(!rtw_check_hw_ready(u, REG_AUTO_LLT_V1, BIT_AUTO_INIT_LLT_V1, 0))
    {
        psdAddErrorMsg(RETURN_FAIL, (STRPTR) rtw_libname, "Auto LLT init timeout.");
        return RTW_EBUSY;
    }

    rtw_write8(u, REG_CR + 3, 0);
    return RTW_OK;
}

static LONG init_h2c(struct RtwUnit *u)
{
    struct RtwFifo *f = &u->ru_Fifo;
    ULONG v32, addr, size, h2cq_free, wp, rp;
    UBYTE v8;

    addr = (ULONG) f->rsvd_h2cq_addr << TX_PAGE_SIZE_SHIFT;
    size = RSVD_PG_H2CQ_NUM << TX_PAGE_SIZE_SHIFT;

    v32 = rtw_read32(u, REG_H2C_HEAD);
    rtw_write32(u, REG_H2C_HEAD, (v32 & 0xFFFC0000) | addr);
    v32 = rtw_read32(u, REG_H2C_READ_ADDR);
    rtw_write32(u, REG_H2C_READ_ADDR, (v32 & 0xFFFC0000) | addr);
    v32 = rtw_read32(u, REG_H2C_TAIL);
    rtw_write32(u, REG_H2C_TAIL, (v32 & 0xFFFC0000) | (addr + size));

    v8 = rtw_read8(u, REG_H2C_INFO);
    rtw_write8(u, REG_H2C_INFO, (v8 & 0xFC) | 0x01);
    v8 = rtw_read8(u, REG_H2C_INFO);
    rtw_write8(u, REG_H2C_INFO, (v8 & 0xFB) | 0x04);
    v8 = rtw_read8(u, REG_TXDMA_OFFSET_CHK + 1);
    rtw_write8(u, REG_TXDMA_OFFSET_CHK + 1, (v8 & 0x7f) | 0x80);

    wp = rtw_read32(u, REG_H2C_PKT_WRITEADDR) & 0x3FFFF;
    rp = rtw_read32(u, REG_H2C_PKT_READADDR) & 0x3FFFF;
    h2cq_free = wp >= rp ? size - (wp - rp) : rp - wp;
    if(size != h2cq_free)
    {
        psdAddErrorMsg(RETURN_FAIL, (STRPTR) rtw_libname,
                       "H2C queue mismatch (size %ld free %ld).", size, h2cq_free);
        return RTW_EINVAL;
    }
    return RTW_OK;
}

static LONG rtw8822b_mac_init(struct RtwUnit *u)
{
    ULONG v32;

    /* protocol configuration */
    rtw_write8_clr(u, REG_SW_AMPDU_BURST_MODE_CTRL, BIT_PRE_TX_CMD);
    rtw_write8(u, REG_AMPDU_MAX_TIME_V1, WLAN_AMPDU_MAX_TIME);
    rtw_write8_set(u, REG_TX_HANG_CTRL, BIT_EN_EOF_V1);
    v32 = WLAN_RTS_LEN_TH | (WLAN_RTS_TX_TIME_TH << 8) |
          (WLAN_MAX_AGG_PKT_LIMIT << 16) | (WLAN_RTS_MAX_AGG_PKT_LIMIT << 24);
    rtw_write32(u, REG_PROT_MODE_CTRL, v32);
    rtw_write16(u, REG_BAR_MODE_CTRL + 2, WLAN_BAR_RETRY_LIMIT | WLAN_RA_TRY_RATE_AGG_LIMIT << 8);
    rtw_write8(u, REG_FAST_EDCA_VOVI_SETTING, FAST_EDCA_VO_TH);
    rtw_write8(u, REG_FAST_EDCA_VOVI_SETTING + 2, FAST_EDCA_VI_TH);
    rtw_write8(u, REG_FAST_EDCA_BEBK_SETTING, FAST_EDCA_BE_TH);
    rtw_write8(u, REG_FAST_EDCA_BEBK_SETTING + 2, FAST_EDCA_BK_TH);
    /* EDCA configuration */
    rtw_write8_clr(u, REG_TIMER0_SRC_SEL, BIT_TSFT_SEL_TIMER0);
    rtw_write16(u, REG_TXPAUSE, 0x0000);
    rtw_write8(u, REG_SLOT, WLAN_SLOT_TIME);
    rtw_write8(u, REG_PIFS, WLAN_PIFS_TIME);
    rtw_write32(u, REG_SIFS, WLAN_SIFS_CFG);
    rtw_write16(u, REG_EDCA_VO_PARAM + 2, WLAN_VO_TXOP_LIMIT);
    rtw_write16(u, REG_EDCA_VI_PARAM + 2, WLAN_VI_TXOP_LIMIT);
    rtw_write32(u, REG_RD_NAV_NXT, WLAN_NAV_CFG);
    rtw_write16(u, REG_RXTSF_OFFSET_CCK, WLAN_RX_TSF_CFG);
    /* beacon control: enable TSF and related functions */
    rtw_write8_set(u, REG_BCN_CTRL, BIT_EN_BCN_FUNCTION);
    rtw_write32(u, REG_TBTT_PROHIBIT, WLAN_TBTT_TIME);
    rtw_write8(u, REG_DRVERLYINT, WLAN_DRV_EARLY_INT);
    rtw_write8(u, REG_BCNDMATIM, WLAN_BCN_DMA_TIME);
    rtw_write8_clr(u, REG_TX_PTCL_CTRL + 1, BIT_SIFS_BK_EN >> 8);
    /* WMAC configuration */
    rtw_write16(u, REG_RXFLTMAP0, WLAN_RX_FILTER0);
    rtw_write16(u, REG_RXFLTMAP1, WLAN_RX_FILTER1);
    rtw_write16(u, REG_RXFLTMAP2, WLAN_RX_FILTER2);
    rtw_write32(u, REG_RCR, WLAN_RCR_CFG);
    rtw_write8(u, REG_RX_PKT_LIMIT, WLAN_RXPKT_MAX_SZ_512);
    rtw_write8(u, REG_TCR + 2, WLAN_TX_FUNC_CFG2);
    rtw_write8(u, REG_TCR + 1, WLAN_TX_FUNC_CFG1);
    rtw_write32(u, REG_WMAC_OPTION_FUNCTION + 8, WLAN_MAC_OPT_FUNC2);
    rtw_write8(u, REG_WMAC_OPTION_FUNCTION + 4, WLAN_MAC_OPT_NORM_FUNC1);
    rtw_write8_set(u, REG_SND_PTCL_CTRL, BIT_DIS_CHK_VHTSIGB_CRC);
    return RTW_OK;
}

static void rtw_drv_info_cfg(struct RtwUnit *u)
{
    UBYTE v8;

    rtw_write8(u, REG_RX_DRVINFO_SZ, PHY_STATUS_SIZE);
    v8 = rtw_read8(u, REG_TRXFF_BNDY + 1);
    v8 = (v8 & 0xF0) | 0xF;     /* For rxdesc len = 0 issue */
    rtw_write8(u, REG_TRXFF_BNDY + 1, v8);
    rtw_write32_set(u, REG_RCR, BIT_APP_PHYSTS);
    rtw_write32_clr(u, REG_WMAC_OPTION_FUNCTION + 4, BIT(8) | BIT(9));
}

/* usb.c rtw_usb_init_burst_pkt_len() for a high-speed link */
static void rtw_usb_interface_cfg(struct RtwUnit *u)
{
    UBYTE rxdma = BIT_DMA_BURST_CNT | BIT_DMA_MODE;
    ULONG shift = 0, mask = BIT_DMA_BURST_SIZE;

    while(mask && !((mask >> shift) & 1)) shift++;
    rxdma = (rxdma & ~mask) | ((BIT_DMA_BURST_SIZE_512 << shift) & mask);
    rtw_write8(u, REG_RXDMA_MODE, rxdma);
    rtw_write16(u, REG_TXDMA_OFFSET_CHK, rtw_read16(u, REG_TXDMA_OFFSET_CHK) | BIT_DROP_DATA_EN);
}

LONG rtw_mac_init(struct RtwUnit *u)
{
    LONG ret;

    if((ret = txdma_queue_mapping(u)))
        return ret;
    if((ret = priority_queue_cfg(u)))
        return ret;
    if((ret = init_h2c(u)))
        return ret;
    if((ret = rtw8822b_mac_init(u)))
        return ret;
    rtw_drv_info_cfg(u);
    rtw_usb_interface_cfg(u);
    return RTW_OK;
}
