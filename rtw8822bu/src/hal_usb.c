/*
 * USB register access for RTL8822BU.
 * Mirrors rtw88/usb.c: vendor request 0x05, wValue = register address,
 * data is little-endian on the wire (68k is big-endian -> swap here).
 */

#include "common.h"
#include "rtw.h"
#include "reg.h"

#define ps u->ru_PsdBase

#define RTW_USB_CMD_REQ 0x05
#define RTW_USB_REG_SEC 0x04e0

static inline ULONG le32_from(const UBYTE *b)
{
    return (ULONG) b[0] | ((ULONG) b[1] << 8) | ((ULONG) b[2] << 16) | ((ULONG) b[3] << 24);
}

static inline void le32_to(UBYTE *b, ULONG v)
{
    b[0] = v; b[1] = v >> 8; b[2] = v >> 16; b[3] = v >> 24;
}

static BOOL reg_dead(const struct RtwUnit *u)
{
    return u->ru_RegConsec >= RTW_REG_DEAD_AFTER;
}

static void rtw_log_regerr(struct RtwUnit *u, const char *op, ULONG addr, LONG ioerr)
{
    if(++u->ru_RegConsec == RTW_REG_DEAD_AFTER)
        psdAddErrorMsg(RETURN_WARN, (STRPTR) rtw_libname,
                       "Device does not answer: register access stopped until it is bound again.");
    if(u->ru_RegErrors++ < 8)
    {
        psdAddErrorMsg(RETURN_WARN, (STRPTR) rtw_libname,
                       "%s reg 0x%04lx failed: %s (%ld)", (STRPTR) op, addr,
                       psdNumToStr(NTS_IOERR, ioerr, "unknown"), ioerr);
    }
}

/*
 * 8822B/8822C/8821C quirk (rtw_usb_reg_sec): after any access to the
 * always-on register section, write the first data byte to 0x4e0.
 */
static void rtw_reg_sec(struct RtwUnit *u, ULONG addr, UBYTE firstbyte)
{
    LONG ioerr;

    if(!(addr <= 0xff || (addr >= 0x1000 && addr <= 0x10ff)) || reg_dead(u))
        return;

    u->ru_CtrlBuf[0] = firstbyte;
    psdPipeSetup(u->ru_EP0Pipe, URTF_OUT|URTF_VENDOR|URTF_DEVICE,
                 RTW_USB_CMD_REQ, RTW_USB_REG_SEC, 0);
    if((ioerr = psdDoPipe(u->ru_EP0Pipe, u->ru_CtrlBuf, 1)))
        rtw_log_regerr(u, "regsec", RTW_USB_REG_SEC, ioerr);
    else
        u->ru_RegConsec = 0;
}

ULONG rtw_read(struct RtwUnit *u, ULONG addr, UWORD len)
{
    LONG ioerr;
    ULONG val;

    if(reg_dead(u))
        return 0;
    le32_to(u->ru_CtrlBuf, 0);
    psdPipeSetup(u->ru_EP0Pipe, URTF_IN|URTF_VENDOR|URTF_DEVICE,
                 RTW_USB_CMD_REQ, (UWORD) addr, 0);
    if((ioerr = psdDoPipe(u->ru_EP0Pipe, u->ru_CtrlBuf, len)))
    {
        rtw_log_regerr(u, "read", addr, ioerr);
        return 0;
    }
    u->ru_RegConsec = 0;
    val = le32_from(u->ru_CtrlBuf);
    switch(len)
    {
        case 1: val &= 0xff; break;
        case 2: val &= 0xffff; break;
    }
    rtw_reg_sec(u, addr, (UBYTE) val);
    return val;
}

/* util.c check_hw_ready(): 1000 tries; mask is applied unshifted then
 * compared to target shifted into place, like rtw_read32_mask(). */
BOOL rtw_check_hw_ready(struct RtwUnit *u, ULONG addr, ULONG mask, ULONG target)
{
    ULONG cnt, shift = 0;

    while(mask && !((mask >> shift) & 1)) shift++;
    for(cnt = 0; cnt < 1000; cnt++)
    {
        if(((rtw_read32(u, addr) & mask) >> shift) == target)
            return TRUE;
        if(u->ru_RegErrors)
            return FALSE;
        if(cnt >= 50)
            psdDelayMS(1);
    }
    return FALSE;
}

/*
 * Send one buffer through the first bulk OUT endpoint, prefixed with a
 * 48-byte TX descriptor (rtw_usb_write_data + rtw_tx_fill_tx_desc +
 * rtw8822b_fill_txdesc_checksum). Only the fields used by reserved-page
 * and H2C packets are filled here.
 */
LONG rtw_usb_write_data(struct RtwUnit *u, UBYTE qsel, UBYTE offset, BOOL ls,
                        const UBYTE *buf, ULONG size)
{
    UBYTE *d = u->ru_TxBuf;
    UWORD csum = 0;
    ULONG w0, w1, i;
    LONG ioerr;

    if(size + TX_DESC_SIZE > RTW_TXBUF_SIZE || !u->ru_EPOutPipe[0])
        return RTW_EINVAL;
    if(reg_dead(u))
        return RTW_EBUSY;

    memset(d, 0, TX_DESC_SIZE);
    w0 = (size & 0xffff) | ((ULONG) offset << 16) | (ls ? BIT(26) : 0);
    w1 = (ULONG) (qsel & 0x1f) << 8;
    le32_to(d + 0, w0);
    le32_to(d + 4, w1);
    for(i = 0; i < 32; i += 2)
        csum ^= (UWORD) d[i] | ((UWORD) d[i + 1] << 8);
    d[28] = csum;          /* w7 bits 0-15 */
    d[29] = csum >> 8;

    CopyMem((APTR) buf, d + TX_DESC_SIZE, size);

    ioerr = psdDoPipe(u->ru_EPOutPipe[0], d, TX_DESC_SIZE + size);
    if(ioerr)
    {
        psdAddErrorMsg(RETURN_FAIL, (STRPTR) rtw_libname, "Bulk OUT failed: %s (%ld)",
                       psdNumToStr(NTS_IOERR, ioerr, "unknown"), ioerr);
        return RTW_EBUSY;
    }
    return RTW_OK;
}

LONG rtw_usb_write_data_rsvd_page(struct RtwUnit *u, const UBYTE *buf, ULONG size)
{
    return rtw_usb_write_data(u, TX_DESC_QSEL_BEACON, TX_DESC_SIZE, TRUE, buf, size);
}

void rtw_write(struct RtwUnit *u, ULONG addr, ULONG val, UWORD len)
{
    LONG ioerr;

    if(reg_dead(u))
        return;
    le32_to(u->ru_CtrlBuf, val);
    psdPipeSetup(u->ru_EP0Pipe, URTF_OUT|URTF_VENDOR|URTF_DEVICE,
                 RTW_USB_CMD_REQ, (UWORD) addr, 0);
    if((ioerr = psdDoPipe(u->ru_EP0Pipe, u->ru_CtrlBuf, len)))
    {
        rtw_log_regerr(u, "write", addr, ioerr);
        return;
    }
    u->ru_RegConsec = 0;
    rtw_reg_sec(u, addr, (UBYTE) val);
}
