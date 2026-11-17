/*
 * Firmware download for RTL8822B (3081 WCPU, DDMA path).
 * Ported from Linux rtw88/mac.c and fw.c (GPL-2.0 OR BSD-3-Clause,
 * Copyright(c) 2018-2019 Realtek Corporation).
 */

#include "common.h"
#include "rtw.h"
#include "reg.h"

#include <proto/dos.h>

#define ps u->ru_PsdBase

static inline ULONG get_le32(const UBYTE *p)
{
    return (ULONG) p[0] | ((ULONG) p[1] << 8) | ((ULONG) p[2] << 16) | ((ULONG) p[3] << 24);
}

static inline UWORD get_le16(const UBYTE *p)
{
    return (UWORD) p[0] | ((UWORD) p[1] << 8);
}

/* rtw_fw_hdr offsets */
#define FWH_VERSION     0x04
#define FWH_SUBVERSION  0x06
#define FWH_SUBINDEX    0x07
#define FWH_MONTH       0x10
#define FWH_DAY         0x11
#define FWH_YEAR        0x14
#define FWH_MEM_USAGE   0x18
#define FWH_DMEM_ADDR   0x20
#define FWH_DMEM_SIZE   0x24
#define FWH_IMEM_SIZE   0x30
#define FWH_EMEM_SIZE   0x34
#define FWH_EMEM_ADDR   0x38
#define FWH_IMEM_ADDR   0x3c

struct RtwFwLayout
{
    ULONG dmem_size, imem_size, emem_size;   /* including checksum */
    ULONG dmem_addr, imem_addr, emem_addr;
};

static BOOL rtw_fw_layout(const UBYTE *data, ULONG size, struct RtwFwLayout *l)
{
    if(size < FW_HDR_SIZE)
        return FALSE;
    l->dmem_size = get_le32(data + FWH_DMEM_SIZE) + FW_HDR_CHKSUM_SIZE;
    l->imem_size = get_le32(data + FWH_IMEM_SIZE) + FW_HDR_CHKSUM_SIZE;
    l->emem_size = (data[FWH_MEM_USAGE] & BIT(4)) ? get_le32(data + FWH_EMEM_SIZE) : 0;
    if(l->emem_size)
        l->emem_size += FW_HDR_CHKSUM_SIZE;
    l->dmem_addr = get_le32(data + FWH_DMEM_ADDR) & ~BIT(31);
    l->imem_addr = get_le32(data + FWH_IMEM_ADDR) & ~BIT(31);
    l->emem_addr = get_le32(data + FWH_EMEM_ADDR) & ~BIT(31);
    /* check_firmware_size() */
    return (FW_HDR_SIZE + l->dmem_size + l->imem_size + l->emem_size) == size;
}

LONG rtw_load_firmware_file(struct RtwUnit *u)
{
    struct Library *DOSBase;
    struct FileInfoBlock *fib;
    struct RtwFwLayout l;
    BPTR fh;
    LONG len = -1;

    if(u->ru_Fw)
        return RTW_OK;

    if(!(DOSBase = OpenLibrary("dos.library", 39)))
        return RTW_EINVAL;

    if((fh = Open(RTW_FW_PATH, MODE_OLDFILE)))
    {
        if((fib = AllocDosObject(DOS_FIB, NULL)))
        {
            if(ExamineFH(fh, fib))
                len = fib->fib_Size;
            FreeDosObject(DOS_FIB, fib);
        }
        if(len > FW_HDR_SIZE && len < 1024 * 1024 &&
           (u->ru_Fw = AllocVec(len + 16, MEMF_PUBLIC|MEMF_CLEAR)))
        {
            if(Read(fh, u->ru_Fw, len) != len)
            {
                FreeVec(u->ru_Fw);
                u->ru_Fw = NULL;
            }
        }
        Close(fh);
    }
    CloseLibrary(DOSBase);

    if(!u->ru_Fw)
    {
        psdAddErrorMsg(RETURN_FAIL, (STRPTR) rtw_libname, "Cannot load %s", (STRPTR) RTW_FW_PATH);
        return RTW_EINVAL;
    }
    u->ru_FwSize = len;

    if(!rtw_fw_layout(u->ru_Fw, u->ru_FwSize, &l))
    {
        psdAddErrorMsg(RETURN_FAIL, (STRPTR) rtw_libname, "Firmware size check failed (%ld bytes).", len);
        FreeVec(u->ru_Fw);
        u->ru_Fw = NULL;
        return RTW_EINVAL;
    }

    u->ru_FwVersion    = get_le16(u->ru_Fw + FWH_VERSION);
    u->ru_FwSubVersion = u->ru_Fw[FWH_SUBVERSION];
    u->ru_FwSubIndex   = u->ru_Fw[FWH_SUBINDEX];
    psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname,
                   "Firmware %ld.%ld.%ld (%04ld-%02ld-%02ld), %ld bytes",
                   (ULONG) u->ru_FwVersion, (ULONG) u->ru_FwSubVersion, (ULONG) u->ru_FwSubIndex,
                   (ULONG) get_le16(u->ru_Fw + FWH_YEAR), (ULONG) u->ru_Fw[FWH_MONTH],
                   (ULONG) u->ru_Fw[FWH_DAY], len);
    psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname,
                   "  dmem %ld @%06lx, imem %ld @%06lx, emem %ld",
                   l.dmem_size, l.dmem_addr, l.imem_size, l.imem_addr, l.emem_size);
    return RTW_OK;
}

/* ------------------------------------------------------------------ */

BOOL ltecoex_read_reg(struct RtwUnit *u, UWORD offset, ULONG *val)
{
    if(!rtw_check_hw_ready(u, REG_LTECOEX_CTRL, LTECOEX_READY, 1))
        return FALSE;
    rtw_write32(u, REG_LTECOEX_CTRL, 0x800F0000 | offset);
    *val = rtw_read32(u, REG_LTECOEX_RDATA);
    return TRUE;
}

BOOL ltecoex_reg_write(struct RtwUnit *u, UWORD offset, ULONG value)
{
    if(!rtw_check_hw_ready(u, REG_LTECOEX_CTRL, LTECOEX_READY, 1))
        return FALSE;
    rtw_write32(u, REG_LTECOEX_WDATA, value);
    rtw_write32(u, REG_LTECOEX_CTRL, 0xC00F0000 | offset);
    return TRUE;
}

static void wlan_cpu_enable(struct RtwUnit *u, BOOL enable)
{
    if(enable)
    {
        rtw_write8_set(u, REG_RSV_CTRL + 1, BIT_WLMCU_IOIF);
        rtw_write8_set(u, REG_SYS_FUNC_EN + 1, BIT_FEN_CPUEN);
    } else {
        rtw_write8_clr(u, REG_SYS_FUNC_EN + 1, BIT_FEN_CPUEN);
        rtw_write8_clr(u, REG_RSV_CTRL + 1, BIT_WLMCU_IOIF);
    }
}

struct RtwBackup
{
    UBYTE len;
    UWORD reg;
    ULONG val;
};
#define DLFW_RESTORE_REG_NUM 6

static void download_firmware_reg_backup(struct RtwUnit *u, struct RtwBackup *b)
{
    UBYTE tmp;
    int i = 0;

    /* set HIQ to hi priority */
    b[i].len = 1; b[i].reg = REG_TXDMA_PQ_MAP + 1;
    b[i].val = rtw_read8(u, REG_TXDMA_PQ_MAP + 1); i++;
    rtw_write8(u, REG_TXDMA_PQ_MAP + 1, RTW_DMA_MAPPING_HIGH << 6);

    /* DLFW only use HIQ, map HIQ to hi priority */
    b[i].len = 1; b[i].reg = REG_CR;
    b[i].val = rtw_read8(u, REG_CR); i++;
    b[i].len = 4; b[i].reg = REG_H2CQ_CSR;
    b[i].val = BIT_H2CQ_FULL; i++;
    rtw_write8(u, REG_CR, BIT_HCI_TXDMA_EN | BIT_TXDMA_EN);
    rtw_write32(u, REG_H2CQ_CSR, BIT_H2CQ_FULL);

    /* Config hi priority queue and public priority queue page number */
    b[i].len = 2; b[i].reg = REG_FIFOPAGE_INFO_1;
    b[i].val = rtw_read16(u, REG_FIFOPAGE_INFO_1); i++;
    b[i].len = 4; b[i].reg = REG_RQPN_CTRL_2;
    b[i].val = rtw_read32(u, REG_RQPN_CTRL_2) | BIT_LD_RQPN; i++;
    rtw_write16(u, REG_FIFOPAGE_INFO_1, 0x200);
    rtw_write32(u, REG_RQPN_CTRL_2, b[i - 1].val);

    /* Disable beacon related functions */
    tmp = rtw_read8(u, REG_BCN_CTRL);
    b[i].len = 1; b[i].reg = REG_BCN_CTRL; b[i].val = tmp; i++;
    tmp = (tmp & ~BIT_EN_BCN_FUNCTION) | BIT_DIS_TSF_UDT;
    rtw_write8(u, REG_BCN_CTRL, tmp);
}

static void rtw_restore_reg(struct RtwUnit *u, struct RtwBackup *b, int num)
{
    int i;
    for(i = 0; i < num; i++)
        rtw_write(u, b[i].reg, b[i].val, b[i].len);
}

static void download_firmware_reset_platform(struct RtwUnit *u)
{
    rtw_write8_clr(u, REG_CPU_DMEM_CON + 2, BIT_WL_PLATFORM_RST >> 16);
    rtw_write8_clr(u, REG_SYS_CLK_CTRL + 1, BIT_CPU_CLK_EN >> 8);
    rtw_write8_set(u, REG_CPU_DMEM_CON + 2, BIT_WL_PLATFORM_RST >> 16);
    rtw_write8_set(u, REG_SYS_CLK_CTRL + 1, BIT_CPU_CLK_EN >> 8);
}

/* fw.c rtw_fw_write_data_rsvd_page(); rsvd_boundary is 0 before mac init */
static LONG rtw_fw_write_data_rsvd_page(struct RtwUnit *u, UWORD pg_addr, const UBYTE *buf, ULONG size)
{
    UBYTE bckp_cr1, bckp_bcn;
    LONG ret;

    bckp_bcn = rtw_read8(u, REG_BCN_CTRL);

    pg_addr &= BIT_MASK_BCN_HEAD_1_V1;
    pg_addr |= BIT_BCN_VALID_V1;
    rtw_write16(u, REG_FIFOPAGE_CTRL_2, pg_addr);

    bckp_cr1 = rtw_read8(u, REG_CR + 1);
    rtw_write8(u, REG_CR + 1, bckp_cr1 | (BIT_ENSWBCN >> 8));

    rtw_write8(u, REG_BCN_CTRL, (bckp_bcn & ~BIT_EN_BCN_FUNCTION) | BIT_DIS_TSF_UDT);

    ret = rtw_usb_write_data_rsvd_page(u, buf, size);

    if(!ret && !rtw_check_hw_ready(u, REG_FIFOPAGE_CTRL_2, BIT_BCN_VALID_V1, 1))
    {
        psdAddErrorMsg(RETURN_FAIL, (STRPTR) rtw_libname, "Error beacon valid.");
        ret = RTW_EBUSY;
    }

    rtw_write16(u, REG_FIFOPAGE_CTRL_2, 0 | BIT_BCN_VALID_V1);
    rtw_write8(u, REG_BCN_CTRL, bckp_bcn);
    rtw_write8(u, REG_CR + 1, bckp_cr1);
    return ret;
}

static LONG send_firmware_pkt(struct RtwUnit *u, UWORD pg_addr, const UBYTE *data, ULONG size)
{
    /* avoid a transfer that is an exact multiple of the USB packet size */
    if(!((size + TX_DESC_SIZE) & (512 - 1)))
        size += 1;
    return rtw_fw_write_data_rsvd_page(u, pg_addr, data, size);
}

static LONG iddma_enable(struct RtwUnit *u, ULONG src, ULONG dst, ULONG ctrl)
{
    rtw_write32(u, REG_DDMA_CH0SA, src);
    rtw_write32(u, REG_DDMA_CH0DA, dst);
    rtw_write32(u, REG_DDMA_CH0CTRL, ctrl);
    if(!rtw_check_hw_ready(u, REG_DDMA_CH0CTRL, BIT_DDMACH0_OWN, 0))
        return RTW_EBUSY;
    return RTW_OK;
}

static LONG iddma_download_firmware(struct RtwUnit *u, ULONG src, ULONG dst, ULONG len, BOOL first)
{
    ULONG ctrl = BIT_DDMACH0_CHKSUM_EN | BIT_DDMACH0_OWN;

    if(!rtw_check_hw_ready(u, REG_DDMA_CH0CTRL, BIT_DDMACH0_OWN, 0))
        return RTW_EBUSY;
    ctrl |= len & BIT_MASK_DDMACH0_DLEN;
    if(!first)
        ctrl |= BIT_DDMACH0_CHKSUM_CONT;
    return iddma_enable(u, src, dst, ctrl);
}

static BOOL check_fw_checksum(struct RtwUnit *u, ULONG addr)
{
    UBYTE fw_ctrl = rtw_read8(u, REG_MCUFW_CTRL);

    if(rtw_read32(u, REG_DDMA_CH0CTRL) & BIT_DDMACH0_CHKSUM_STS)
    {
        if(addr < OCPBASE_DMEM_88XX)
            fw_ctrl = (fw_ctrl | BIT_IMEM_DW_OK) & ~BIT_IMEM_CHKSUM_OK;
        else
            fw_ctrl = (fw_ctrl | BIT_DMEM_DW_OK) & ~BIT_DMEM_CHKSUM_OK;
        rtw_write8(u, REG_MCUFW_CTRL, fw_ctrl);
        psdAddErrorMsg(RETURN_FAIL, (STRPTR) rtw_libname, "Invalid fw checksum (dst 0x%06lx).", addr);
        return FALSE;
    }

    if(addr < OCPBASE_DMEM_88XX)
        fw_ctrl |= BIT_IMEM_DW_OK | BIT_IMEM_CHKSUM_OK;
    else
        fw_ctrl |= BIT_DMEM_DW_OK | BIT_DMEM_CHKSUM_OK;
    rtw_write8(u, REG_MCUFW_CTRL, fw_ctrl);
    return TRUE;
}

static LONG download_firmware_to_mem(struct RtwUnit *u, const UBYTE *data, ULONG src, ULONG dst, ULONG size)
{
    const ULONG max_size = 0x1000;
    ULONG mem_offset = 0, residue = size, pkt;
    BOOL first = TRUE;
    LONG ret;

    rtw_write32_set(u, REG_DDMA_CH0CTRL, BIT_DDMACH0_RESET_CHKSUM_STS);

    while(residue)
    {
        pkt = residue >= max_size ? max_size : residue;

        if((ret = send_firmware_pkt(u, (UWORD) (src >> 7), data + mem_offset, pkt)))
            return ret;
        if((ret = iddma_download_firmware(u, OCPBASE_TXBUF_88XX + src + TX_DESC_SIZE,
                                          dst + mem_offset, pkt, first)))
        {
            psdAddErrorMsg(RETURN_FAIL, (STRPTR) rtw_libname,
                           "DDMA timeout at dst 0x%06lx", dst + mem_offset);
            return ret;
        }
        first = FALSE;
        mem_offset += pkt;
        residue -= pkt;
    }

    if(!check_fw_checksum(u, dst))
        return RTW_EINVAL;
    return RTW_OK;
}

static LONG start_download_firmware(struct RtwUnit *u, const UBYTE *data, const struct RtwFwLayout *l)
{
    UWORD val;
    LONG ret;

    val = rtw_read16(u, REG_MCUFW_CTRL) & 0x3800;
    val |= BIT_MCUFWDL_EN;
    rtw_write16(u, REG_MCUFW_CTRL, val);

    if((ret = download_firmware_to_mem(u, data + FW_HDR_SIZE, 0, l->dmem_addr, l->dmem_size)))
        return ret;
    if((ret = download_firmware_to_mem(u, data + FW_HDR_SIZE + l->dmem_size, 0,
                                       l->imem_addr, l->imem_size)))
        return ret;
    if(l->emem_size &&
       (ret = download_firmware_to_mem(u, data + FW_HDR_SIZE + l->dmem_size + l->imem_size, 0,
                                       l->emem_addr, l->emem_size)))
        return ret;
    return RTW_OK;
}

static void download_firmware_end_flow(struct RtwUnit *u)
{
    UWORD fw_ctrl;

    rtw_write32(u, REG_TXDMA_STATUS, BTI_PAGE_OVF);

    fw_ctrl = rtw_read16(u, REG_MCUFW_CTRL);
    if((fw_ctrl & BIT_CHECK_SUM_OK) != BIT_CHECK_SUM_OK)
        return;
    fw_ctrl = (fw_ctrl | BIT_FW_DW_RDY) & ~BIT_MCUFWDL_EN;
    rtw_write16(u, REG_MCUFW_CTRL, fw_ctrl);
}

static LONG download_firmware_validate(struct RtwUnit *u)
{
    ULONG fw_key;

    if(!rtw_check_hw_ready(u, REG_MCUFW_CTRL, FW_READY_MASK, FW_READY))
    {
        fw_key = rtw_read32(u, REG_FW_DBG7) & FW_KEY_MASK;
        psdAddErrorMsg(RETURN_FAIL, (STRPTR) rtw_libname,
                       "Firmware not ready: MCUFW_CTRL=0x%08lx%s",
                       rtw_read32(u, REG_MCUFW_CTRL),
                       fw_key == ILLEGAL_KEY_GROUP ? " (invalid fw key)" : "");
        return RTW_EINVAL;
    }
    return RTW_OK;
}

LONG rtw_download_firmware(struct RtwUnit *u)
{
    struct RtwBackup bckp[DLFW_RESTORE_REG_NUM];
    struct RtwFwLayout l;
    ULONG ltecoex_bckp;
    LONG ret;

    if((ret = rtw_load_firmware_file(u)))
        return ret;
    rtw_fw_layout(u->ru_Fw, u->ru_FwSize, &l);

    if(!ltecoex_read_reg(u, 0x38, &ltecoex_bckp))
        return RTW_EBUSY;

    wlan_cpu_enable(u, FALSE);

    download_firmware_reg_backup(u, bckp);
    download_firmware_reset_platform(u);

    if((ret = start_download_firmware(u, u->ru_Fw, &l)))
        goto fail;

    rtw_restore_reg(u, bckp, DLFW_RESTORE_REG_NUM);
    download_firmware_end_flow(u);
    wlan_cpu_enable(u, TRUE);

    if(!ltecoex_reg_write(u, 0x38, ltecoex_bckp))
    {
        ret = RTW_EBUSY;
        goto fail;
    }

    if((ret = download_firmware_validate(u)))
        goto fail;

    u->ru_FwRunning = TRUE;
    return RTW_OK;

fail:
    rtw_write8_clr(u, REG_MCUFW_CTRL, BIT_MCUFWDL_EN);
    rtw_write8_set(u, REG_SYS_FUNC_EN + 1, BIT_FEN_CPUEN);
    return ret;
}
