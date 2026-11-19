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
#include "rtw8822bu.h"
#include "reg.h"

#include <proto/dos.h>

#define ps u->ru_PsdBase

/* rtw_vif_port[0] */
#define PORT0_MACID     0x0610
#define PORT0_BSSID     0x0618
#define PORT0_NETTYPE   0x0100
#define PORT0_NETMASK   0x30000
#define PORT0_AID       0x06a8
#define RA_MASK_OFDM_RATES    0x00ff0
#define RA_MASK_CCK_IN_BG     0x00005
#define RA_MASK_HT_RATES_2SS  0xffff000UL     /* MCS 0-15 */
#define RA_MASK_CCK_IN_HT     0x00005
#define RA_MASK_OFDM_IN_HT_2G 0x00010
#define RA_MASK_OFDM_IN_HT_5G 0x00030

#define WLAN_EID_HT_CAP       45
#define WLAN_EID_VENDOR       221
#define HT_CAP_SGI_20         0x0020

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
    /* Control frames: after the PHY/MAC tables are loaded the map reads
       0xFFFF, and the chip then hands every ACK of ours (one per frame
       sent) and every RTS addressed to us to the host as a USB transfer of
       its own: ~500 transfers/s during an upload, about half of the xHCI
       task's CPU. The MAC answers and counts them by itself. */
    rtw_write16(u, REG_RXFLTMAP1, RTW_RX_CTRL_MAP);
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

static const UBYTE *net_ie(const struct RtwNet *net, UBYTE id)
{
    const UBYTE *ie = net->ies, *end = net->ies + net->ie_len;

    for(; ie + 2 <= end && ie + 2 + ie[1] <= end; ie += 2 + ie[1])
        if(ie[0] == id)
            return ie;
    return NULL;
}

/* WMM information or parameter element: dd .. 00 50 f2 02 00|01 */
static BOOL net_has_wmm(const struct RtwNet *net)
{
    const UBYTE *ie = net->ies, *end = net->ies + net->ie_len;

    for(; ie + 2 <= end && ie + 2 + ie[1] <= end; ie += 2 + ie[1])
        if(ie[0] == WLAN_EID_VENDOR && ie[1] >= 7 && ie[2] == 0x00 && ie[3] == 0x50 &&
           ie[4] == 0xf2 && ie[5] == 0x02 && ie[6] <= 1)
            return TRUE;
    return FALSE;
}

/* the AP's HT capabilities element (26 bytes of payload), if any */
static const UBYTE *net_ht_cap(const struct RtwNet *net)
{
    const UBYTE *ie = net_ie(net, WLAN_EID_HT_CAP);

    return ie && ie[1] >= 26 ? ie + 2 : NULL;
}

/* HT capabilities we announce (rtw_init_ht_cap for the 8822B, 20 MHz only):
   SM power save disabled, short GI 20, RX STBC 1 stream, 3839-byte A-MSDU,
   64 KB A-MPDU / 8 us spacing, MCS 0-15. */
static ULONG put_ht_cap(struct RtwUnit *u, UBYTE *f)
{
    UWORD cap = 0x000c | HT_CAP_SGI_20 | 0x0100;
    ULONG n = 0;

    if(u->ru_HtLimit & RTWHT_NO_SGI)
        cap &= ~HT_CAP_SGI_20;
    if(u->ru_HtLimit & RTWHT_NO_STBC)
        cap &= ~0x0300;

    f[n++] = WLAN_EID_HT_CAP;
    f[n++] = 26;
    f[n++] = cap; f[n++] = cap >> 8;
    f[n++] = 0x03 | (6 << 2);                    /* A-MPDU parameters */
    memset(f + n, 0, 16);
    f[n] = 0xff;                                 /* RX MCS 0-7, 8-15 with 2 paths */
    f[n + 1] = u->ru_RfPaths > 1 && !RTW_ONE_STREAM && !(u->ru_HtLimit & RTWHT_1SS) ? 0xff : 0x00;
    f[n + 12] = 0x01;                            /* TX MCS set defined */
    n += 16;
    memset(f + n, 0, 2 + 4 + 1);                 /* ext caps, TxBF, ASEL */
    return n + 7;
}

static LONG send_assoc_req(struct RtwUnit *u)
{
    UBYTE f[24 + 4 + 34 + 10 + 6 + sizeof(u->ru_RsnIe) + 28 + 9];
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
    first = IS_CH_2G_BAND(net->channel) && !(u->ru_HtLimit & RTWHT_NO_CCK) ? 0 : 4;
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
    if(u->ru_Ht)
        n += put_ht_cap(u, f + n);
    if(u->ru_Qos)
    {
        /* WMM information element, no U-APSD */
        static const UBYTE wmm[9] = { WLAN_EID_VENDOR, 7, 0x00, 0x50, 0xf2, 0x02, 0x00, 0x01, 0x00 };
        CopyMem((APTR) wmm, f + n, 9);
        n += 9;
    }
    return rtw_tx_mgmt(u, f, n);
}

/* ADDBA request -> response: accepted (immediate policy, at most 64
   frames); the MAC answers A-MPDUs with BlockAck by itself, as rtw88
   relies on. Declining (37), as this driver first did, made AP-2G (and
   probably other APs) send to us at CCK 1 Mbit/s only: ~92 KB/s at most.
   No RX reordering yet: a retransmitted subframe arrives late. */
static void send_addba_response(struct RtwUnit *u, const UBYTE *req)
{
    UBYTE f[24 + 9];
    ULONG n = mgmt_header(u, f, 0xd);
    UWORD param = req[3] | (req[4] << 8);
    BOOL accept = !(u->ru_HtLimit & RTWHT_DECLINE_BA);

    if(accept)
    {
        UWORD size = param >> 6;

        if(!size || size > 64)
            size = 64;
        param = (param & 0x003c) | BIT(1) | (size << 6);   /* TID kept, immediate, no A-MSDU */
    }
    /* reordering for the session; without the memory, decline */
    if(accept && !rtw_rx_reorder_start(u, (param >> 2) & 7, param >> 6,
                                       (UWORD) ((req[7] | (req[8] << 8)) >> 4)))
        accept = FALSE;
    psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname, "ADDBA request for TID %ld (window %ld): %s.",
                   (ULONG) ((param >> 2) & 0xf), (ULONG) ((req[3] | (req[4] << 8)) >> 6),
                   accept ? (STRPTR) "accepted" : (STRPTR) "declined");
    f[n++] = 3;                          /* category: block ack */
    f[n++] = 1;                          /* ADDBA response */
    f[n++] = req[2];                     /* dialog token */
    f[n++] = accept ? 0 : 37; f[n++] = 0; /* status: success / request declined */
    f[n++] = param; f[n++] = param >> 8;
    f[n++] = 0; f[n++] = 0;              /* timeout */
    rtw_tx_mgmt(u, f, n);
}

/* ADDBA request for TID 0, immediate policy, 64-frame window, starting at
   the next data sequence number (mac80211 ieee80211_send_addba_request) */
static void send_addba_req(struct RtwUnit *u)
{
    UBYTE f[24 + 9];
    ULONG n = mgmt_header(u, f, 0xd);
    UWORD param = BIT(1) | (0 << 2) | (64 << 6), ssn = ((u->ru_TxSeq + 1) & 0xfff) << 4;

    u->ru_BaToken++;
    f[n++] = 3;                          /* category: block ack */
    f[n++] = 0;                          /* ADDBA request */
    f[n++] = u->ru_BaToken;
    f[n++] = param; f[n++] = param >> 8;
    f[n++] = 0; f[n++] = 0;              /* no timeout */
    f[n++] = ssn; f[n++] = ssn >> 8;
    rtw_tx_mgmt(u, f, n);
}

static void ba_action(struct RtwUnit *u, const UBYTE *body, ULONG blen)
{
    switch(body[1])
    {
        case 0:                                        /* ADDBA request from the AP */
            if(blen >= 9)
                send_addba_response(u, body);
            break;

        case 1:                                        /* ADDBA response to ours */
            if(blen >= 9 && u->ru_BaState == BA_PENDING && body[2] == u->ru_BaToken &&
               ((body[5] >> 2) & 0xf) == 0)
            {
                UWORD status = body[3] | (body[4] << 8);

                u->ru_BaState = status ? BA_OFF : BA_ON;
                psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname,
                               "TX block ack on TID 0 %s (status %ld, window %ld).",
                               status ? (STRPTR) "refused" : (STRPTR) "on", (ULONG) status,
                               (ULONG) ((body[5] | (body[6] << 8)) >> 6));
            }
            break;

        case 2:                                        /* DELBA */
            /* parameter set: bit 11 initiator, bits 12-15 TID. The AP
               ending its own TX session (our RX one): initiator = 1 */
            if(blen >= 6 && (body[3] & 0x08))
            {
                rtw_rx_reorder_stop(u, (body[3] >> 4) & 7, TRUE);
                break;
            }
            /* the AP ending our TX session is the recipient: initiator = 0 */
            if(blen >= 6 && ((body[3] >> 4) & 0xf) == 0 && !(body[3] & 0x08) &&
               u->ru_BaState == BA_ON)
            {
                u->ru_BaState = BA_OFF;
                psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname, "TX block ack on TID 0 ended by the AP.");
            }
            break;
    }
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
                const UBYTE *ie = body + 6, *end = body + blen;
                BOOL wmm = FALSE, ht = FALSE;

                /* QoS/HT only if the AP confirms them in its response */
                for(; ie + 2 <= end && ie + 2 + ie[1] <= end; ie += 2 + ie[1])
                {
                    if(ie[0] == WLAN_EID_HT_CAP)
                        ht = TRUE;
                    else if(ie[0] == WLAN_EID_VENDOR && ie[1] >= 7 && ie[2] == 0x00 &&
                            ie[3] == 0x50 && ie[4] == 0xf2 && ie[5] == 0x02 && ie[6] <= 1)
                        wmm = TRUE;
                }
                u->ru_Qos = u->ru_Qos && wmm;
                u->ru_Ht = u->ru_Ht && wmm && ht;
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

        case 0xd:                                      /* action */
            if(u->ru_Associated && blen >= 2 && body[0] == 3 &&
               !(hdr[1] & 0x40) && !memcmp(hdr + 4, u->ru_CurAddr, 6))
                ba_action(u, body, blen);
            break;

        case 0x8:                                      /* beacon */
            if(u->ru_Associated)
            {
                u->ru_BcnSeen++;
                u->ru_BcnTotal++;
            }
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

/* rtw_update_sta_info() + rtw_fw_send_ra_info(): legacy or HT 20 MHz */
static void send_ra_info(struct RtwUnit *u)
{
    ULONG mask = u->ru_RaMask, rate_id, sgi = 0;
    const UBYTE *ht = u->ru_Ht ? net_ht_cap(&u->ru_CurNet) : NULL;

    if(ht)
    {
        /* the AP's RX MCS set, at most as many streams as we have paths */
        BOOL two = ht[4] != 0 && u->ru_RfPaths > 1 && !RTW_ONE_STREAM && !RTW_TX_1SS;

        mask |= ((ULONG) ht[3] << 12) | (two ? (ULONG) ht[4] << 20 : 0);
        if(IS_CH_2G_BAND(u->ru_CurNet.channel))
        {
            mask &= RA_MASK_HT_RATES_2SS | RA_MASK_CCK_IN_HT | RA_MASK_OFDM_IN_HT_2G;
            rate_id = two ? RTW_RATEID_BGN_20M_2SS : RTW_RATEID_BGN_20M_1SS;
        } else {
            mask &= RA_MASK_HT_RATES_2SS | RA_MASK_OFDM_IN_HT_5G;
            rate_id = two ? RTW_RATEID_GN_N2SS : RTW_RATEID_GN_N1SS;
        }
        if((ht[0] | (ht[1] << 8)) & HT_CAP_SGI_20)
            sgi = BIT(23);
    }
    else if(!IS_CH_2G_BAND(u->ru_CurNet.channel))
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
    u->ru_RaMask = mask;
    rtw_h2c_mailbox(u, H2C_CMD_RA_INFO | (0UL << 8) /* macid */ | (rate_id << 16) |
                       (1UL << 21) /* init RA level */ | sgi | BIT(30) /* disable PT */,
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

    /* A-MPDU limits from the AP's HT capabilities (get_tx_ampdu_factor:
       8 KB << exponent, in units of 2 frames; get_tx_ampdu_density) */
    u->ru_BaState = BA_IDLE;
    u->ru_BaTries = 0;
    u->ru_PhyLog = 5;                      /* RX counters for the first 10 s of a link */
    u->ru_AmpduFactor = 0;
    u->ru_AmpduDensity = 0;
    if(u->ru_Ht)
    {
        const UBYTE *ht = net_ht_cap(&u->ru_CurNet);

        if(ht)
        {
            u->ru_AmpduFactor = (4 << (ht[2] & 3)) - 1;
            u->ru_AmpduDensity = (ht[2] >> 2) & 7;
        }
    }
    rtw_h2c_mailbox(u, H2C_CMD_MEDIA_STATUS_RPT | BIT(8) | (0UL << 16), 0);

    psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname,
                   "Port 0: MACID %08lx%04lx BSSID %08lx%04lx CR %08lx RCR %08lx AID %04lx",
                   rtw_read32(u, PORT0_MACID), (ULONG) rtw_read16(u, PORT0_MACID + 4),
                   rtw_read32(u, PORT0_BSSID), (ULONG) rtw_read16(u, PORT0_BSSID + 4),
                   rtw_read32(u, PORT0_NETTYPE), rtw_read32(u, REG_RCR),
                   (ULONG) rtw_read16(u, PORT0_AID));
    rtw_rx_reset_seq(u);
    u->ru_BcnSeen = 0;
    u->ru_BcnMiss = 0;
    u->ru_JoinState = STA_IDLE;
    u->ru_Associated = TRUE;
    psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname,
                   "Associated with '%s' (%02lx:%02lx:%02lx:%02lx:%02lx:%02lx), channel %ld, AID %ld, %ld dBm, %s.",
                   (STRPTR) u->ru_CurNet.ssid,
                   (ULONG) u->ru_Bssid[0], (ULONG) u->ru_Bssid[1], (ULONG) u->ru_Bssid[2],
                   (ULONG) u->ru_Bssid[3], (ULONG) u->ru_Bssid[4], (ULONG) u->ru_Bssid[5],
                   (ULONG) u->ru_CurNet.channel, (ULONG) u->ru_Aid, (LONG) u->ru_CurNet.dbm,
                   u->ru_Ht ? (STRPTR) "HT" : u->ru_Qos ? (STRPTR) "WMM" : (STRPTR) "legacy");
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
    {
        UBYTE tid;
        for(tid = 0; tid < 8; tid++)
            rtw_rx_reorder_stop(u, tid, FALSE);
    }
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
    rtw_diag_tick(u);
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
    /* send path timing while frames go out (own budget of lines) */
    if(u->ru_TxCmdN && u->ru_EFreq && u->ru_TxLogged < 60)
    {
        ULONG n = u->ru_TxCmdN, k = u->ru_EFreq / 1000;     /* ticks per ms */

        u->ru_TxLogged++;
        psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname,
                       "tx: %ld frames in %ld s, %ld transfers; avg per frame: cmd_write %ld us, "
                       "psdSendPipe %ld us per transfer; slot waits %ld (avg %ld us); async %ld, failed %ld",
                       n, (ULONG) RTW_WATCHDOG_SECS, u->ru_TxSubmits - u->ru_TxLogN,
                       (u->ru_TxCmdT / n) * 1000 / k,
                       (u->ru_TxSendT / (u->ru_TxSubmits - u->ru_TxLogN ? u->ru_TxSubmits - u->ru_TxLogN : 1)) * 1000 / k,
                       u->ru_TxWaitN,
                       u->ru_TxWaitN ? (u->ru_TxWaitT / u->ru_TxWaitN) * 1000 / k : 0,
                       u->ru_TxAsync, u->ru_TxErrs);
        u->ru_TxLogN = u->ru_TxSubmits;
        u->ru_TxCmdN = u->ru_TxCmdT = u->ru_TxSendT = u->ru_TxWaitT = u->ru_TxWaitN = 0;
    }
    /* gain control from the false-alarm counters, linked or not */
    if(!u->ru_Scanning && u->ru_ChipUp)
        rtw_dig(u);
    if(!u->ru_Associated || u->ru_Scanning)
        return;
    if(u->ru_BcnSeen)
        u->ru_BcnMiss = 0;
    else if(++u->ru_BcnMiss >= BEACON_LOSS_TICKS)
    {
        psdAddErrorMsg(RETURN_WARN, (STRPTR) rtw_libname, "No beacon from '%s' for %ld s, link lost.",
                       (STRPTR) u->ru_CurNet.ssid, (ULONG) (BEACON_LOSS_TICKS * RTW_WATCHDOG_SECS));
        rtw_sta_leave(u, FALSE);
    }
    u->ru_BcnSeen = 0;

    /* TX block ack (A-MPDU) on TID 0 once the port is open: with it the AP
       drops our hardware retransmissions in its reorder buffer, which it
       does not reliably do for single MPDUs (rtw88 starts it the same way
       through mac80211 when traffic flows) */
    if(u->ru_Associated && u->ru_Ht && u->ru_PortOpen)
    {
        if(u->ru_BaState == BA_PENDING && u->ru_BaWait && !--u->ru_BaWait)
            u->ru_BaState = u->ru_BaTries < 3 ? BA_IDLE : BA_OFF;
        if(u->ru_BaState == BA_IDLE)
        {
            u->ru_BaTries++;
            u->ru_BaWait = 2;
            u->ru_BaState = BA_PENDING;
            send_addba_req(u);
        }
    }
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
    /* WMM when the AP offers it (QoS data, per-TID duplicate detection at
       the AP); HT only together with WMM, as 802.11n requires */
    u->ru_Qos = net_has_wmm(net);
    u->ru_Ht = u->ru_Qos && net_ht_cap(net) != NULL && !(u->ru_HtLimit & RTWHT_OFF);
    rtw_set_channel(u, net->channel, RTW_CHANNEL_WIDTH_20);
    /* calibrate on the operating channel before talking to the AP
       (rtw88: need_rfk -> mgd_prepare_tx -> phy_calibration) */
    rtw_do_iqk(u);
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
