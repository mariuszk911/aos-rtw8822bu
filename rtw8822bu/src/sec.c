/*
 * Hardware key table (CAM), ported from Linux rtw88/sec.c
 * (GPL-2.0 OR BSD-3-Clause, Copyright(c) 2018-2019 Realtek Corporation).
 *
 * RTW_SEC_CONFIG is 0xcf (rtw_core_start_cfg, as rtw88): CAM entries 0-3
 * hold the group keys by key index, pairwise keys go from entry 4 on and
 * match by address (same layout as rtw88 in a usbmon capture).
 */

#include "common.h"
#include "rtw.h"
#include "reg.h"

#define ps u->ru_PsdBase

#define RTW_SEC_CMD_REG          0x670
#define RTW_SEC_WRITE_REG        0x674
#define RTW_SEC_CAM_ENTRY_SHIFT  3
#define RTW_SEC_CMD_WRITE_ENABLE BIT(16)
#define RTW_SEC_CMD_POLLING      BIT(31)

void rtw_sec_write_cam(struct RtwUnit *u, UBYTE idx, UBYTE keyid, BOOL group,
                       const UBYTE *addr, const UBYTE key[16])
{
    ULONG cmd = RTW_SEC_CMD_WRITE_ENABLE | RTW_SEC_CMD_POLLING;
    ULONG base = (ULONG) idx << RTW_SEC_CAM_ENTRY_SHIFT, content;
    int i, j;

    /* word 0 last: it carries the valid bit */
    for(i = 7; i >= 0; i--)
    {
        switch(i)
        {
            case 0:
                content = (keyid & 3) | ((ULONG) RTW_CAM_AES << 2) |
                          (group ? BIT(6) : 0) | BIT(15) |
                          ((ULONG) addr[0] << 16) | ((ULONG) addr[1] << 24);
                break;
            case 1:
                content = addr[2] | ((ULONG) addr[3] << 8) |
                          ((ULONG) addr[4] << 16) | ((ULONG) addr[5] << 24);
                break;
            case 6:
            case 7:
                content = 0;
                break;
            default:
                j = (i - 2) << 2;
                content = key[j] | ((ULONG) key[j + 1] << 8) |
                          ((ULONG) key[j + 2] << 16) | ((ULONG) key[j + 3] << 24);
                break;
        }
        rtw_write32(u, RTW_SEC_WRITE_REG, content);
        rtw_write32(u, RTW_SEC_CMD_REG, cmd | (base + i));
    }
}

/* bring-up aid: first two words (control, address) of a CAM entry */
void rtw_sec_dump_cam(struct RtwUnit *u, UBYTE idx)
{
    ULONG w[2];
    int i;

    for(i = 0; i < 2; i++)
    {
        rtw_write32(u, RTW_SEC_CMD_REG, RTW_SEC_CMD_POLLING | (((ULONG) idx << RTW_SEC_CAM_ENTRY_SHIFT) + i));
        w[i] = rtw_read32(u, 0x678);
    }
    psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname, "CAM %ld: %08lx %08lx", (ULONG) idx, w[0], w[1]);
}

void rtw_sec_clear_cam(struct RtwUnit *u, UBYTE idx)
{
    rtw_write32(u, RTW_SEC_WRITE_REG, 0);
    rtw_write32(u, RTW_SEC_CMD_REG, RTW_SEC_CMD_WRITE_ENABLE | RTW_SEC_CMD_POLLING |
                                    ((ULONG) idx << RTW_SEC_CAM_ENTRY_SHIFT));
}
