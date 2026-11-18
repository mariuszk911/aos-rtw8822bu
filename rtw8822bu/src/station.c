/*
 * Station mode: open-system authentication and association with an AP
 * (what mac80211's MLME does for rtw88), then the driver side of
 * rtw_ops_bss_info_changed / rtw_sta_add: port 0 BSSID, net type and AID
 * (rtw_vif_port_config), RCR, media status and RA info H2C commands.
 *
 * The join blocks the unit task like the scan does; frames that answer
 * us arrive through rx.c -> rtw_sta_rx_mgmt() while we poll.
 */

#include "common.h"
#include "rtw.h"
#include "reg.h"

#include <proto/dos.h>

#define ps u->ru_PsdBase

/* rtw_vif_port[0] */
#define PORT0_MACID     0x0610
#define PORT0_BSSID     0x0618
#define PORT0_NETTYPE   0x0100
#define PORT0_NETMASK   0x30000
#define PORT0_AID       0x06a8
#define RA_MASK_OFDM_RATES 0x00ff0
#define RA_MASK_CCK_IN_BG  0x00005

#define RCR_CBSSID_BCN  BIT(7)
#define RCR_CBSSID_DATA BIT(6)

#define WLAN_CAPAB_ESS         0x0001
#define WLAN_CAPAB_PRIVACY     0x0010
#define WLAN_CAPAB_SHORT_PRE   0x0020
#define WLAN_CAPAB_SHORT_SLOT  0x0400

#define JOIN_TRIES       3
#define JOIN_TIMEOUT_MS  300

static const UBYTE bcast_addr[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };

/* supported rates (500 kbit/s units) in RA mask bit order */
static const UBYTE ra_rates[12] = { 2, 4, 11, 22, 12, 18, 24, 36, 48, 72, 96, 108 };

static void write_addr(struct RtwUnit *u, ULONG reg, const UBYTE *a)
{
    UWORD i;

    for(i = 0; i < 6; i++)
        rtw_write8(u, reg + i, a[i]);
}

/* Data frames are only useful once associated. Without this filter the
   chip hands us every broadcast/multicast data frame of every network on
   the channel, one USB transfer each, which can swamp the machine. */
static void data_filter(struct RtwUnit *u, BOOL pass)
{
    rtw_write16(u, REG_RXFLTMAP2, pass ? WLAN_RX_FILTER2 : 0);
}

/* Our address changed (S2_CONFIGINTERFACE): only the MAC ID register,
   the link state must stay as it is. */
void rtw_sta_set_addr(struct RtwUnit *u)
{
    write_addr(u, PORT0_MACID, u->ru_CurAddr);
}

/* rtw_ops_add_interface() for a station on port 0 (chip start only:
   it resets the network type to "no link") */
void rtw_sta_port_init(struct RtwUnit *u)
{
    data_filter(u, u->ru_Associated);
    write_addr(u, PORT0_MACID, u->ru_CurAddr);
    rtw_write32_mask(u, PORT0_NETTYPE, PORT0_NETMASK, RTW_NET_NO_LINK);
    rtw_write8(u, REG_BCN_CTRL, BIT_EN_BCN_FUNCTION);
}

/* ------------------------------------------------------------------ */
/* Frames we send                                                      */

static ULONG mgmt_header(struct RtwUnit *u, UBYTE *f, UBYTE subtype)
{
    memset(f, 0, 24);
    f[0] = subtype << 4;                 /* type 0 = management */
    CopyMem(u->ru_Bssid, f + 4, 6);      /* addr1 = RA */
    CopyMem(u->ru_CurAddr, f + 10, 6);   /* addr2 = TA */
    CopyMem(u->ru_Bssid, f + 16, 6);     /* addr3 = BSSID; seq by hardware */
    return 24;
}

static LONG send_auth(struct RtwUnit *u)
{
    UBYTE f[24 + 6];
    ULONG n = mgmt_header(u, f, 0xb);

    f[n++] = 0; f[n++] = 0;              /* open system */
    f[n++] = 1; f[n++] = 0;              /* transaction 1 */
    f[n++] = 0; f[n++] = 0;              /* status */
    return rtw_tx_mgmt(u, f, n);
}

static LONG send_assoc_req(struct RtwUnit *u)
{
    UBYTE f[24 + 4 + 34 + 10 + 6 + 24];
    struct RtwNet *net = &u->ru_CurNet;
    ULONG n = mgmt_header(u, f, 0x0);
    UWORD capab, i, first, count;

    capab = WLAN_CAPAB_ESS | (net->capab & (WLAN_CAPAB_SHORT_PRE | WLAN_CAPAB_SHORT_SLOT)) |
            (u->ru_Wpa ? WLAN_CAPAB_PRIVACY : 0);
    f[n++] = capab; f[n++] = capab >> 8;
    f[n++] = 10; f[n++] = 0;             /* listen interval (beacons) */

    f[n++] = 0;                          /* SSID */
    f[n++] = net->ssid_len;
    CopyMem(net->ssid, f + n, net->ssid_len);
    n += net->ssid_len;

    /* all rates of the band: 1/2/5.5/11 + 6..54 on 2.4 GHz, 6..54 on 5 GHz */
    first = IS_CH_2G_BAND(net->channel) ? 0 : 4;
    count = 12 - first;
    f[n++] = 1;                          /* supported rates, at most 8 */
    f[n++] = count > 8 ? 8 : count;
    for(i = 0; i < count && i < 8; i++)
        f[n++] = ra_rates[first + i];
    if(count > 8)
    {
        f[n++] = 50;                     /* extended supported rates */
        f[n++] = count - 8;
        for(i = 8; i < count; i++)
            f[n++] = ra_rates[first + i];
    }
    if(u->ru_Wpa)                        /* RSN IE, repeated in EAPOL msg 2 */
    {
        CopyMem(u->ru_RsnIe, f + n, u->ru_RsnIeLen);
        n += u->ru_RsnIeLen;
    }
    return rtw_tx_mgmt(u, f, n);
}

static void send_deauth(struct RtwUnit *u, UWORD reason)
{
    UBYTE f[24 + 2];
    ULONG n = mgmt_header(u, f, 0xc);

    f[n++] = reason; f[n++] = reason >> 8;
    rtw_tx_mgmt(u, f, n);
}

/* ------------------------------------------------------------------ */
/* Frames we receive (called from rx.c for every management frame)    */

void rtw_sta_rx_mgmt(struct RtwUnit *u, const UBYTE *hdr, ULONG len, LONG dbm)
{
    UBYTE subtype = hdr[0] >> 4;
    const UBYTE *body = hdr + 24;
    ULONG blen;
    UWORD status;

    if(len < 24 + 4 || (u->ru_JoinState == STA_IDLE && !u->ru_Associated))
        return;
    if(memcmp(hdr + 16, u->ru_Bssid, 6))             /* addr3 = BSSID */
        return;
    if(memcmp(hdr + 4, u->ru_CurAddr, 6) && memcmp(hdr + 4, bcast_addr, 6))
        return;
    blen = len - 24 - 4;                               /* FCS appended */

    switch(subtype)
    {
        case 0xb:                                      /* authentication */
            if(u->ru_JoinState != STA_AUTH_WAIT || blen < 6)
                break;
            if(body[0] || body[1] || body[2] != 2 || body[3])
                break;                                 /* not open-system seq 2 */
            status = body[4] | (body[5] << 8);
            u->ru_JoinStatus = status;
            u->ru_JoinState = status ? STA_FAILED : STA_AUTH_OK;
            break;

        case 0x1:                                      /* association response */
        case 0x3:                                      /* reassociation response */
            if(u->ru_JoinState != STA_ASSOC_WAIT || blen < 6)
                break;
            status = body[2] | (body[3] << 8);
            u->ru_JoinStatus = status;
            if(status)
                u->ru_JoinState = STA_FAILED;
            else
            {
                u->ru_Aid = (body[4] | (body[5] << 8)) & 0x3fff;
                u->ru_JoinState = STA_ASSOC_OK;
            }
            break;

        case 0xa:                                      /* disassociation */
        case 0xc:                                      /* deauthentication */
            u->ru_JoinStatus = blen >= 2 ? (body[0] | (body[1] << 8)) : 0;
            if(u->ru_JoinState != STA_IDLE)
                u->ru_JoinState = STA_FAILED;
            else if(u->ru_Associated)
            {
                psdAddErrorMsg(RETURN_WARN, (STRPTR) rtw_libname,
                               "%s by AP, reason %ld.",
                               subtype == 0xc ? (STRPTR) "Deauthenticated" : (STRPTR) "Disassociated",
                               (ULONG) u->ru_JoinStatus);
                rtw_sta_leave(u, FALSE);
            }
            break;

        case 0x8:                                      /* beacon */
            if(u->ru_Associated)
                u->ru_BcnSeen++;
            if(u->ru_Associated && dbm > -128)
            {
                /* running average for S2_GETSIGNALQUALITY */
                u->ru_CurNet.dbm = (BYTE) ((u->ru_CurNet.dbm * 7 + dbm) / 8);
                u->ru_CurNet.count++;
            }
            break;
    }
}

/* ------------------------------------------------------------------ */
/* Join / leave                                                        */

static ULONG now_ticks(struct Library *DOSBase)
{
    struct DateStamp ds;
    DateStamp(&ds);
    return (ULONG) ds.ds_Minute * 60 * TICKS_PER_SECOND + ds.ds_Tick;
}

/* Poll the receive path until the state leaves 'waiting' or time is up. */
static void wait_state(struct RtwUnit *u, struct Library *DOSBase, UBYTE waiting, ULONG ms)
{
    ULONG t0 = now_ticks(DOSBase), ticks = ms * TICKS_PER_SECOND / 1000 + 1;

    while(u->ru_JoinState == waiting && u->ru_RxRunning &&
          now_ticks(DOSBase) - t0 < ticks)
    {
        if(!rtw_rx_poll(u))
            psdDelayMS(2);
    }
}

/* RA mask from the AP's (extended) supported rates */
static ULONG ap_rate_mask(const struct RtwNet *net)
{
    const UBYTE *ie = net->ies, *end = net->ies + net->ie_len;
    ULONG mask = 0, i, j;

    for(; ie + 2 <= end && ie + 2 + ie[1] <= end; ie += 2 + ie[1])
    {
        if(ie[0] != 1 && ie[0] != 50)
            continue;
        for(i = 0; i < ie[1]; i++)
            for(j = 0; j < 12; j++)
                if((ie[2 + i] & 0x7f) == ra_rates[j])
                    mask |= 1UL << j;
    }
    return mask;
}

/* rtw_update_sta_info() + rtw_fw_send_ra_info() for a legacy (11a/b/g) AP */
static void send_ra_info(struct RtwUnit *u)
{
    ULONG mask = u->ru_RaMask, rate_id;

    if(!IS_CH_2G_BAND(u->ru_CurNet.channel))
    {
        mask &= RA_MASK_OFDM_RATES;
        rate_id = RTW_RATEID_G;
    } else if(mask <= 0xf) {
        rate_id = RTW_RATEID_B_20M;
    } else {
        mask &= RA_MASK_OFDM_RATES | RA_MASK_CCK_IN_BG;
        rate_id = RTW_RATEID_BG;
    }
    u->ru_RateId = rate_id;
    rtw_h2c_mailbox(u, H2C_CMD_RA_INFO | (0UL << 8) /* macid */ | (rate_id << 16) |
                       (1UL << 21) /* init RA level */ | BIT(30) /* disable PT */,
                    mask);
}

static struct RtwNet *find_net(struct RtwUnit *u, const char *ssid, const UBYTE *bssid)
{
    struct RtwNet *best = NULL;
    ULONG i, sl = strlen(ssid);

    for(i = 0; i < u->ru_NumNets; i++)
    {
        struct RtwNet *n = &u->ru_Nets[i];

        if(n->ssid_len != sl || memcmp(n->ssid, ssid, sl))
            continue;
        if(bssid && memcmp(n->bssid, bssid, 6))
            continue;
        if(!best || n->dbm > best->dbm)
            best = n;
    }
    return best;
}

static void connected(struct RtwUnit *u)
{
    /* rtw_vif_assoc_changed + rtw_vif_port_config */
    rtw_write32_mask(u, PORT0_NETTYPE, PORT0_NETMASK, RTW_NET_MGD_LINKED);
    rtw_write32_mask(u, PORT0_AID, 0x7ff, u->ru_Aid);
    /* only beacons and data of our BSS from now on (other networks on
       the channel would otherwise cost one USB transfer per frame) */
    rtw_write32_set(u, REG_RCR, RCR_CBSSID_BCN | RCR_CBSSID_DATA);
    data_filter(u, TRUE);

    /* rtw_sta_add(): RA info, then media status connect for MAC ID 0 */
    u->ru_RaMask = ap_rate_mask(&u->ru_CurNet);
    send_ra_info(u);
    rtw_h2c_mailbox(u, H2C_CMD_MEDIA_STATUS_RPT | BIT(8) | (0UL << 16), 0);

    psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname,
                   "Port 0: MACID %08lx%04lx BSSID %08lx%04lx CR %08lx RCR %08lx AID %04lx",
                   rtw_read32(u, PORT0_MACID), (ULONG) rtw_read16(u, PORT0_MACID + 4),
                   rtw_read32(u, PORT0_BSSID), (ULONG) rtw_read16(u, PORT0_BSSID + 4),
                   rtw_read32(u, PORT0_NETTYPE), rtw_read32(u, REG_RCR),
                   (ULONG) rtw_read16(u, PORT0_AID));
    rtw_rx_reset_seq(u);
    u->ru_RxDataSeen = 0;
    u->ru_BcnSeen = 0;
    u->ru_BcnMiss = 0;
    u->ru_JoinState = STA_IDLE;
    u->ru_Associated = TRUE;
    psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname,
                   "Associated with '%s' (%02lx:%02lx:%02lx:%02lx:%02lx:%02lx), channel %ld, AID %ld, %ld dBm.",
                   (STRPTR) u->ru_CurNet.ssid,
                   (ULONG) u->ru_Bssid[0], (ULONG) u->ru_Bssid[1], (ULONG) u->ru_Bssid[2],
                   (ULONG) u->ru_Bssid[3], (ULONG) u->ru_Bssid[4], (ULONG) u->ru_Bssid[5],
                   (ULONG) u->ru_CurNet.channel, (ULONG) u->ru_Aid, (LONG) u->ru_CurNet.dbm);
    /* with WPA2 the link is usable only after the 4-way handshake (wpa.c) */
    if(!u->ru_Wpa || u->ru_ExtSupp)
        rtw_dev_event(u, S2EVENT_CONNECT);
}

void rtw_sta_leave(struct RtwUnit *u, BOOL deauth)
{
    BOOL was = u->ru_Associated;

    if(was && deauth)
        send_deauth(u, 3);                             /* STA is leaving */
    u->ru_Associated = FALSE;
    u->ru_JoinState = STA_IDLE;
    rtw_wpa_reset(u);
    u->ru_PortOpen = FALSE;
    if(was)
    {
        rtw_h2c_mailbox(u, H2C_CMD_MEDIA_STATUS_RPT | (0UL << 16), 0);
        rtw_write32_mask(u, PORT0_NETTYPE, PORT0_NETMASK, RTW_NET_NO_LINK);
        rtw_write32_mask(u, PORT0_AID, 0x7ff, 0);
        rtw_write32_clr(u, REG_RCR, RCR_CBSSID_BCN | RCR_CBSSID_DATA);
        data_filter(u, FALSE);
    }
    memset(u->ru_Bssid, 0, 6);
    write_addr(u, PORT0_BSSID, u->ru_Bssid);
    u->ru_Aid = 0;
    if(was)
    {
        psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname, "Left '%s'.", (STRPTR) u->ru_CurNet.ssid);
        rtw_dev_event(u, S2EVENT_DISCONNECT);
    }
}

/* Every RTW_WATCHDOG_SECS from the unit task (rtw_watch_dog_work):
   beacon loss (rtw_sw_beacon_loss_check) for now. */
#define BEACON_LOSS_TICKS 3
void rtw_sta_watchdog(struct RtwUnit *u)
{
    /* load check: USB transfers per tick, logged while they are high and
       a few times at start (bring-up aid) */
    {
        ULONG x = u->ru_RxXfers - u->ru_WdXfers, e = u->ru_RxEmpty - u->ru_WdEmpty;

        u->ru_WdXfers = u->ru_RxXfers;
        u->ru_WdEmpty = u->ru_RxEmpty;
        if(u->ru_WdTicks < 5 || x + e > 100 * RTW_WATCHDOG_SECS)
        {
            u->ru_WdTicks++;
            if(u->ru_WdLogged < 40)
            {
                u->ru_WdLogged++;
                psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname,
                               "load: %ld xfers + %ld empty in %ld s (frames %ld, assoc %ld)",
                               x, e, (ULONG) RTW_WATCHDOG_SECS, u->ru_RxFrames, (ULONG) u->ru_Associated);
            }
        }
    }
    if(!u->ru_Associated || u->ru_Scanning)
        return;
    if(u->ru_DiagTicks)
    {
        u->ru_DiagTicks--;
        psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname,
                       "diag: rx frames %ld crc %ld undecrypted %ld replays %ld delivered %ld, sent %ld, bcn %ld",
                       u->ru_RxFrames, u->ru_RxCrc, u->ru_RxUndecrypted, u->ru_RxReplays,
                       u->ru_Stats.PacketsReceived, u->ru_Stats.PacketsSent, (ULONG) u->ru_BcnSeen);
    }
    if(u->ru_BcnSeen)
        u->ru_BcnMiss = 0;
    else if(++u->ru_BcnMiss >= BEACON_LOSS_TICKS)
    {
        psdAddErrorMsg(RETURN_WARN, (STRPTR) rtw_libname, "No beacon from '%s' for %ld s, link lost.",
                       (STRPTR) u->ru_CurNet.ssid, (ULONG) (BEACON_LOSS_TICKS * RTW_WATCHDOG_SECS));
        rtw_sta_leave(u, FALSE);
    }
    u->ru_BcnSeen = 0;
}

/* Join an open network by SSID (and optionally BSSID). Uses the last scan
   results, scanning for the SSID first if it isn't in them. */
LONG rtw_sta_join(struct RtwUnit *u, const char *ssid, const UBYTE *bssid)
{
    struct Library *DOSBase;
    struct RtwNet *net;
    LONG ret = RTW_ETIMEOUT;
    UWORD tries;
    STRPTR phase = "authentication";

    if(!u->ru_ChipUp || !u->ru_RxRunning)
        return RTW_EINVAL;
    if(!ssid || strlen(ssid) > 32)
        return RTW_EINVAL;

    if(u->ru_Associated)
        rtw_sta_leave(u, TRUE);

    if(!u->ru_Nets || !(net = find_net(u, ssid, bssid)))
    {
        LONG err;
        if((err = rtw_scan(u, ssid)))
            return err;
        if(!(net = find_net(u, ssid, bssid)))
        {
            psdAddErrorMsg(RETURN_WARN, (STRPTR) rtw_libname, "Network '%s' not found.", (STRPTR) ssid);
            return RTW_ENOENT;
        }
    }
    {
        /* RSN check, our RSN IE and the PMK (may take a moment: PBKDF2) */
        LONG err;
        if((err = rtw_wpa_prepare(u, net)))
            return err;
    }
    if(!(DOSBase = OpenLibrary("dos.library", 39)))
        return RTW_EINVAL;

    CopyMem(net, &u->ru_CurNet, sizeof(*net));
    CopyMem(net->bssid, u->ru_Bssid, 6);
    rtw_set_channel(u, net->channel, RTW_CHANNEL_WIDTH_20);
    write_addr(u, PORT0_BSSID, u->ru_Bssid);
    rtw_rx_poll(u);                                    /* drop the old channel's frames */

    /* open-system authentication */
    u->ru_JoinState = STA_FAILED;
    for(tries = 0; tries < JOIN_TRIES; tries++)
    {
        u->ru_JoinState = STA_AUTH_WAIT;
        if(send_auth(u))
            break;
        wait_state(u, DOSBase, STA_AUTH_WAIT, JOIN_TIMEOUT_MS);
        if(u->ru_JoinState != STA_AUTH_WAIT)
            break;
    }
    if(u->ru_JoinState == STA_AUTH_OK)
    {
        phase = "association";
        for(tries = 0; tries < JOIN_TRIES; tries++)
        {
            u->ru_JoinState = STA_ASSOC_WAIT;
            if(send_assoc_req(u))
                break;
            wait_state(u, DOSBase, STA_ASSOC_WAIT, JOIN_TIMEOUT_MS);
            if(u->ru_JoinState != STA_ASSOC_WAIT)
                break;
        }
        if(u->ru_JoinState == STA_ASSOC_OK)
        {
            connected(u);
            ret = RTW_OK;
            if(u->ru_Wpa && !u->ru_ExtSupp)
            {
                /* the AP starts the 4-way handshake; rx.c feeds wpa.c */
                ULONG t0 = now_ticks(DOSBase);

                phase = "WPA2 handshake";
                while(!u->ru_PortOpen && u->ru_Associated && u->ru_RxRunning &&
                      now_ticks(DOSBase) - t0 < 4 * TICKS_PER_SECOND)
                {
                    if(!rtw_rx_poll(u))
                        psdDelayMS(2);
                }
                if(!u->ru_PortOpen)
                {
                    psdAddErrorMsg(RETURN_WARN, (STRPTR) rtw_libname,
                                   "WPA2 handshake with '%s' did not complete (wrong passphrase?).",
                                   (STRPTR) ssid);
                    rtw_sta_leave(u, TRUE);
                    CloseLibrary(DOSBase);
                    return RTW_EAUTH;
                }
            }
        }
    }
    CloseLibrary(DOSBase);

    if(ret)
    {
        if(u->ru_JoinState == STA_FAILED)
            ret = RTW_EAUTH;
        psdAddErrorMsg(RETURN_WARN, (STRPTR) rtw_libname,
                       "Joining '%s' failed in %s: %s (status/reason %ld).", (STRPTR) ssid, phase,
                       ret == RTW_EAUTH ? (STRPTR) "refused" : (STRPTR) "no answer",
                       (ULONG) u->ru_JoinStatus);
        u->ru_JoinState = STA_IDLE;
        memset(u->ru_Bssid, 0, 6);
        write_addr(u, PORT0_BSSID, u->ru_Bssid);
    }
    return ret;
}
