/*
 * Chip bring-up steps run by the unit task, logged to the Poseidon error log.
 *   Milestone 1: identify chip
 *   Milestone 2: MAC power on, eFuse (MAC address, RF options), power off
 */

#include "common.h"
#include "rtw.h"
#include "reg.h"

#define ps u->ru_PsdBase

static const char hexdigits[] = "0123456789abcdef";

void rtw_log_hex(struct RtwUnit *u, const char *title, const UBYTE *data, ULONG offset, ULONG len)
{
    char line[16 * 3 + 1];
    ULONG i, n;
    char *p;

    while(len)
    {
        n = len > 16 ? 16 : len;
        p = line;
        for(i = 0; i < n; i++)
        {
            *p++ = hexdigits[data[offset + i] >> 4];
            *p++ = hexdigits[data[offset + i] & 15];
            *p++ = ' ';
        }
        *p = 0;
        psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname, "%s %03lx: %s", title, offset, line);
        offset += n;
        len -= n;
    }
}

static BOOL rtw_identify(struct RtwUnit *u)
{
    u->ru_ChipVersion = rtw_read32(u, REG_SYS_CFG1);
    if(u->ru_RegErrors)
    {
        psdAddErrorMsg(RETURN_FAIL, (STRPTR) rtw_libname,
                       "Vendor register access does not work, giving up.");
        return FALSE;
    }

    u->ru_CutVersion = BIT_GET_CHIP_VER(u->ru_ChipVersion);
    u->ru_MpChip     = (u->ru_ChipVersion & BIT_RTL_ID) ? FALSE : TRUE;
    u->ru_RfPaths    = (u->ru_ChipVersion & BIT_RF_TYPE_ID) ? 2 : 1;

    psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname,
                   "Chip: SYS_CFG1=0x%08lx cut=%lc %s %ldT%ldR, CR=0x%02lx",
                   u->ru_ChipVersion, (ULONG) ('A' + u->ru_CutVersion),
                   u->ru_MpChip ? "MP" : "TEST",
                   (ULONG) u->ru_RfPaths, (ULONG) u->ru_RfPaths,
                   (ULONG) rtw_read8(u, REG_CR));
    return TRUE;
}

static void rtw_log_efuse(struct RtwUnit *u)
{
    const UBYTE *m = u->ru_EfuseMap;
    const UBYTE *a = u->ru_MacAddr;

    psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname,
                   "MAC address %02lx:%02lx:%02lx:%02lx:%02lx:%02lx",
                   (ULONG) a[0], (ULONG) a[1], (ULONG) a[2],
                   (ULONG) a[3], (ULONG) a[4], (ULONG) a[5]);
    /* keep each line short: PsdErrorlog crashes on long messages */
    psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname,
                   "eFuse: id=%02lx%02lx rfe=%ld board=0x%02lx xtal=0x%02lx",
                   (ULONG) m[EFUSE_RTL_ID + 1], (ULONG) m[EFUSE_RTL_ID],
                   (ULONG) u->ru_RfeOption, (ULONG) u->ru_RfBoardOption,
                   (ULONG) u->ru_XtalCap);
    psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname,
                   "eFuse: chplan=0x%02lx country=%02lx%02lx pa=%ld lna=%ld/%ld",
                   (ULONG) u->ru_ChannelPlan,
                   (ULONG) u->ru_CountryCode[0], (ULONG) u->ru_CountryCode[1],
                   (ULONG) u->ru_PaType, (ULONG) u->ru_LnaType2g, (ULONG) u->ru_LnaType5g);
    psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname,
                   "eFuse: bt=0x%02lx thermal=0x%02lx usbswitch=%ld",
                   (ULONG) u->ru_BtSetting, (ULONG) u->ru_ThermalMeter,
                   (ULONG) u->ru_UsbModeSwitch);

    /* RF calibration area and the USB section, for comparison with Linux */
    rtw_log_hex(u, "efuse", m, 0x0b0, 0x20);
    rtw_log_hex(u, "efuse", m, 0x100, 0x30);

    if(u->ru_HwFeatureValid)
        rtw_log_hex(u, "hwfeature", u->ru_HwFeature, 0, HW_FEATURE_LEN);
}

BOOL rtw_probe_chip(struct RtwUnit *u)
{
    if(!rtw_identify(u))
        return FALSE;

    if(rtw_mac_power_on(u))
        return FALSE;

    psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname,
                   "MAC powered on: CR=0x%02lx SYS_STATUS1=0x%08lx MCUFW_CTRL=0x%08lx",
                   (ULONG) rtw_read8(u, REG_CR), rtw_read32(u, REG_SYS_STATUS1),
                   rtw_read32(u, REG_MCUFW_CTRL));

    /* ask the chip for its HW feature report, read it after the eFuse dump */
    rtw_write8(u, REG_C2HEVT, C2H_HW_FEATURE_DUMP);

    /* Milestone 3: firmware download (same order as rtw_chip_efuse_enable) */
    if(rtw_download_firmware(u) != RTW_OK)
    {
        psdAddErrorMsg(RETURN_FAIL, (STRPTR) rtw_libname, "Firmware download failed.");
        goto off;
    }
    psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname,
                   "Firmware running: MCUFW_CTRL=0x%08lx", rtw_read32(u, REG_MCUFW_CTRL));

    if(rtw_parse_efuse_map(u) != RTW_OK)
        goto off;
    rtw_read_hw_feature(u);
    rtw_log_efuse(u);

    /* rest of rtw_power_on(): MAC init, PHY */
    if(rtw_mac_init(u) != RTW_OK)
    {
        psdAddErrorMsg(RETURN_FAIL, (STRPTR) rtw_libname, "MAC init failed.");
        goto off;
    }
    psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname,
                   "MAC init done: CR=0x%08lx PQ_MAP=0x%04lx rsvd_boundary=0x%04lx",
                   rtw_read32(u, REG_CR), (ULONG) rtw_read16(u, REG_TXDMA_PQ_MAP),
                   (ULONG) u->ru_Fifo.rsvd_boundary);

    if(rtw_phy_set_param(u) != RTW_OK)
    {
        psdAddErrorMsg(RETURN_FAIL, (STRPTR) rtw_libname, "PHY init failed.");
        goto off;
    }
    psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname,
                   "PHY init done: RF_A[0x00]=0x%05lx RF_A[0x18]=0x%05lx RF_B[0x18]=0x%05lx IGI=0x%02lx",
                   rtw_read_rf(u, RF_PATH_A, 0x00, RFREG_MASK),
                   rtw_read_rf(u, RF_PATH_A, 0x18, RFREG_MASK),
                   rtw_read_rf(u, RF_PATH_B, 0x18, RFREG_MASK),
                   (ULONG) u->ru_IgiInit);

    /* rest of rtw_power_on() and rtw_core_start() */
    rtw_fw_send_general_info(u);
    rtw_fw_send_phydm_info(u);
    rtw_coex_wifi_only_init(u);
    rtw_core_start_cfg(u);
    psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname, "Started: CR=0x%04lx RCR=0x%08lx",
                   (ULONG) rtw_read16(u, REG_CR), rtw_read32(u, REG_RCR));

    /* park on channel 1 until a scan or association moves us */
    rtw_set_channel(u, 1, RTW_CHANNEL_WIDTH_20);
    if(u->ru_RegErrors)
        goto off;
    return TRUE;

off:
    rtw_mac_power_off(u);
    psdAddErrorMsg(RETURN_FAIL, (STRPTR) rtw_libname,
                   "Bring-up failed, MAC powered off (%ld register errors).", u->ru_RegErrors);
    return FALSE;
}
