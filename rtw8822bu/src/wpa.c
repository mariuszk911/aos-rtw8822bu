/*
 * WPA2-PSK supplicant inside the driver: RSN IE, PMK from the passphrase,
 * the EAPOL-Key 4-way and group key handshakes (IEEE 802.11-2016 12.7),
 * and CCMP keys in the hardware key table. Only CCMP (pairwise and group)
 * with the PSK AKM is supported; no TKIP, no SAE/WPA3, no MFP.
 */

#include "common.h"
#include "rtw.h"
#include "reg.h"
#include "crypto.h"

#include <devices/sana2wireless.h>

#define ps u->ru_PsdBase

#define ETH_P_EAPOL 0x888e

/* EAPOL-Key frame layout (802.1X header + RSN key descriptor) */
#define EK_HDR      4       /* version, type, body length */
#define EK_INFO     5
#define EK_KEYLEN   7
#define EK_REPLAY   9
#define EK_NONCE    17
#define EK_IV       49
#define EK_RSC      65
#define EK_MIC      81
#define EK_KDLEN    97
#define EK_KD       99

#define KI_VER_MASK  0x0007
#define KI_VER_AES   2      /* HMAC-SHA1-128 MIC, AES key wrap */
#define KI_PAIRWISE  0x0008
#define KI_INSTALL   0x0040
#define KI_ACK       0x0080
#define KI_MIC       0x0100
#define KI_SECURE    0x0200
#define KI_ERROR     0x0400
#define KI_REQUEST   0x0800
#define KI_ENCRDATA  0x1000

static const UBYTE rsn_oui[3] = { 0x00, 0x0f, 0xac };
#define CIPHER_TKIP 2
#define CIPHER_CCMP 4
#define AKM_PSK     2

static const UBYTE bcast_addr[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };

/* ------------------------------------------------------------------ */
/* Helpers                                                             */

/* Not cryptographic quality on its own: SHA-1 over a counter, the chip's
   microsecond TSF and the previous output. Good enough for nonces. */
static void wpa_random(struct RtwUnit *u, UBYTE *out, ULONG len)
{
    struct Sha1 s;
    UBYTE h[SHA1_LEN];
    ULONG v[4], n;

    while(len)
    {
        v[0] = ++u->ru_RandCtr;
        v[1] = rtw_read32(u, 0x0560);       /* REG_TSFTR low */
        v[2] = rtw_read32(u, 0x0564);
        v[3] = (ULONG) u;
        sha1_init(&s);
        sha1_update(&s, (const UBYTE *) v, sizeof(v));
        sha1_update(&s, u->ru_SNonce, sizeof(u->ru_SNonce));
        sha1_update(&s, u->ru_ANonce, sizeof(u->ru_ANonce));
        sha1_update(&s, u->ru_CurAddr, 6);
        sha1_final(&s, h);
        n = len < SHA1_LEN ? len : SHA1_LEN;
        CopyMem(h, out, n);
        out += n;
        len -= n;
    }
}

static const UBYTE *find_ie(const UBYTE *ies, ULONG len, UBYTE id)
{
    const UBYTE *ie = ies, *end = ies + len;

    for(; ie + 2 <= end && ie + 2 + ie[1] <= end; ie += 2 + ie[1])
        if(ie[0] == id)
            return ie;
    return NULL;
}

static BOOL suite_is(const UBYTE *p, UBYTE type)
{
    return p[0] == rsn_oui[0] && p[1] == rsn_oui[1] && p[2] == rsn_oui[2] && p[3] == type;
}

static void put_be16(UBYTE *p, UWORD v)
{
    p[0] = v >> 8; p[1] = v;
}

static UWORD get_be16(const UBYTE *p)
{
    return ((UWORD) p[0] << 8) | p[1];
}

/* ------------------------------------------------------------------ */
/* Keys                                                                */

void rtw_wpa_reset(struct RtwUnit *u)
{
    UBYTE i;

    if(u->ru_TxKey || u->ru_PtkValid)
        for(i = 0; i <= RTW_CAM_PAIRWISE; i++)
            rtw_sec_clear_cam(u, i);
    u->ru_PtkValid = FALSE;
    u->ru_TxKey = FALSE;
    u->ru_ReplayValid = FALSE;
    u->ru_PortOpen = !u->ru_Wpa;
    memset(u->ru_TxPn, 0, sizeof(u->ru_TxPn));
    memset(u->ru_RxPn, 0, sizeof(u->ru_RxPn));
    memset(u->ru_Ptk, 0, sizeof(u->ru_Ptk));
}

/* Check the AP's RSN IE, build ours, compute the PMK. Called before the
   association request (which carries ru_RsnIe). */
LONG rtw_wpa_prepare(struct RtwUnit *u, const struct RtwNet *net)
{
    const UBYTE *ie = find_ie(net->ies, net->ie_len, 48), *p, *end;
    UWORD n, i, caps = 0;
    BOOL pairwise_ccmp = FALSE, akm_psk = FALSE;
    UBYTE group;

    u->ru_Wpa = FALSE;
    u->ru_RsnIeLen = 0;
    if(!(net->capab & 0x0010))              /* privacy bit: open network */
    {
        rtw_wpa_reset(u);
        return RTW_OK;
    }
    if(u->ru_ExtSupp)
    {
        /* WirelessManager runs the handshake: associate with its RSN IE,
           it gets the EAPOL frames and installs keys with S2_SETKEY */
        CopyMem(u->ru_ExtIe, u->ru_RsnIe, u->ru_ExtIeLen);
        u->ru_RsnIeLen = u->ru_ExtIeLen;
        u->ru_Wpa = TRUE;
        rtw_wpa_reset(u);
        return RTW_OK;
    }
    if(!ie || ie[1] < 2 + 4)
    {
        psdAddErrorMsg(RETURN_WARN, (STRPTR) rtw_libname,
                       "'%s' uses WEP or WPA1, only WPA2 (RSN) is supported.", (STRPTR) net->ssid);
        return RTW_ENOTSUP;
    }
    /* no passphrase is fine with a PMK for this SSID from the prefs
       (config.c puts it into the cache with an empty passphrase) */
    if(!u->ru_Passphrase[0] &&
       !(u->ru_PmkValid && !u->ru_PmkPass[0] && !strcmp((char *) u->ru_PmkSsid, net->ssid)))
    {
        psdAddErrorMsg(RETURN_WARN, (STRPTR) rtw_libname, "'%s' needs a passphrase.", (STRPTR) net->ssid);
        return RTW_EINVAL;
    }

    /* version, group suite, pairwise list, AKM list, capabilities */
    p = ie + 2;
    end = ie + 2 + ie[1];
    p += 2;
    group = suite_is(p, CIPHER_CCMP) ? CIPHER_CCMP : suite_is(p, CIPHER_TKIP) ? CIPHER_TKIP : 0;
    p += 4;
    if(p + 2 <= end)
    {
        n = p[0] | (p[1] << 8);
        p += 2;
        for(i = 0; i < n && p + 4 <= end; i++, p += 4)
            if(suite_is(p, CIPHER_CCMP))
                pairwise_ccmp = TRUE;
    }
    if(p + 2 <= end)
    {
        n = p[0] | (p[1] << 8);
        p += 2;
        for(i = 0; i < n && p + 4 <= end; i++, p += 4)
            if(suite_is(p, AKM_PSK))
                akm_psk = TRUE;
    }
    if(p + 2 <= end)
        caps = p[0] | (p[1] << 8);

    if(group != CIPHER_CCMP || !pairwise_ccmp || !akm_psk || (caps & 0x0040))
    {
        psdAddErrorMsg(RETURN_WARN, (STRPTR) rtw_libname,
                       "'%s': need CCMP group+pairwise and PSK without required MFP "
                       "(group %ld, ccmp %ld, psk %ld, caps 0x%04lx).",
                       (STRPTR) net->ssid, (ULONG) group, (ULONG) pairwise_ccmp,
                       (ULONG) akm_psk, (ULONG) caps);
        return RTW_ENOTSUP;
    }

    /* our RSN IE: version 1, CCMP group, 1 x CCMP pairwise, 1 x PSK, caps 0 */
    {
        UBYTE *r = u->ru_RsnIe;
        r[0] = 48; r[1] = 20;
        r[2] = 1; r[3] = 0;
        CopyMem((APTR) rsn_oui, r + 4, 3); r[7] = CIPHER_CCMP;
        r[8] = 1; r[9] = 0;
        CopyMem((APTR) rsn_oui, r + 10, 3); r[13] = CIPHER_CCMP;
        r[14] = 1; r[15] = 0;
        CopyMem((APTR) rsn_oui, r + 16, 3); r[19] = AKM_PSK;
        r[20] = 0; r[21] = 0;
        u->ru_RsnIeLen = 22;
    }

    /* PMK, cached per SSID + passphrase (4096 PBKDF2 rounds) */
    if(!u->ru_PmkValid || strcmp((char *) u->ru_PmkSsid, net->ssid) ||
       strcmp(u->ru_PmkPass, u->ru_Passphrase))
    {
        wpa_pbkdf2(u->ru_Passphrase, (const UBYTE *) net->ssid, net->ssid_len, u->ru_Pmk);
        strcpy((char *) u->ru_PmkSsid, net->ssid);
        strcpy(u->ru_PmkPass, u->ru_Passphrase);
        u->ru_PmkValid = TRUE;
    }

    u->ru_Wpa = TRUE;
    rtw_wpa_reset(u);
    return RTW_OK;
}

/* PTK = PRF-384(PMK, "Pairwise key expansion", min/max(AA,SPA) || min/max(nonces)) */
static void derive_ptk(struct RtwUnit *u)
{
    UBYTE data[6 + 6 + 32 + 32];
    BOOL ap_first = memcmp(u->ru_Bssid, u->ru_CurAddr, 6) < 0;
    BOOL an_first = memcmp(u->ru_ANonce, u->ru_SNonce, 32) < 0;

    CopyMem(ap_first ? u->ru_Bssid : u->ru_CurAddr, data, 6);
    CopyMem(ap_first ? u->ru_CurAddr : u->ru_Bssid, data + 6, 6);
    CopyMem(an_first ? u->ru_ANonce : u->ru_SNonce, data + 12, 32);
    CopyMem(an_first ? u->ru_SNonce : u->ru_ANonce, data + 44, 32);
    wpa_prf(u->ru_Pmk, 32, "Pairwise key expansion", data, sizeof(data), u->ru_Ptk, 48);
    u->ru_PtkValid = TRUE;
}

/* ------------------------------------------------------------------ */
/* EAPOL-Key frames                                                    */

static BOOL mic_ok(struct RtwUnit *u, const UBYTE *p, ULONG len)
{
    UBYTE copy[EK_KD + 256], h[SHA1_LEN];

    if(len > sizeof(copy))
        return FALSE;
    CopyMem((APTR) p, copy, len);
    memset(copy + EK_MIC, 0, 16);
    hmac_sha1(u->ru_Ptk, 16, copy, len, h);
    return !memcmp(h, p + EK_MIC, 16);
}

/* Build and send an EAPOL-Key frame to the AP (encrypted once a pairwise
   key is installed, as the standard requires for later handshakes). */
static void eapol_send(struct RtwUnit *u, UWORD info, const UBYTE *replay,
                       const UBYTE *nonce, const UBYTE *kd, UWORD kdlen)
{
    UBYTE *f = rtw_tx_data_buf(u, ETH_P_EAPOL);
    ULONG len = EK_KD + kdlen;
    UBYTE h[SHA1_LEN];

    memset(f, 0, EK_KD);
    f[0] = 1;                               /* 802.1X-2001 */
    f[1] = 3;                               /* EAPOL-Key */
    put_be16(f + 2, len - EK_HDR);
    f[4] = 2;                               /* RSN key descriptor */
    put_be16(f + EK_INFO, info);
    CopyMem((APTR) replay, f + EK_REPLAY, 8);
    if(nonce)
        CopyMem((APTR) nonce, f + EK_NONCE, 32);
    put_be16(f + EK_KDLEN, kdlen);
    if(kdlen)
        CopyMem((APTR) kd, f + EK_KD, kdlen);
    if(info & KI_MIC)
    {
        hmac_sha1(u->ru_Ptk, 16, f, len, h);
        CopyMem(h, f + EK_MIC, 16);
    }
    rtw_tx_data(u, u->ru_Bssid, ETH_P_EAPOL, len);
}

/* GTK KDE from decrypted key data: dd len 00-0f-ac 01 keyid rsvd gtk */
static BOOL install_gtk(struct RtwUnit *u, const UBYTE *kd, ULONG len, const UBYTE *rsc)
{
    const UBYTE *p = kd, *end = kd + len;

    for(; p + 2 <= end; p += 2 + p[1])
    {
        if(p[0] == 0xdd && p[1] == 0)       /* padding */
            break;
        if(p + 2 + p[1] > end)
            break;
        if(p[0] == 0xdd && p[1] >= 6 + 16 && p[2] == 0x00 && p[3] == 0x0f &&
           p[4] == 0xac && p[5] == 1)
        {
            UBYTE keyid = p[6] & 3;

            rtw_sec_write_cam(u, keyid, keyid, TRUE, bcast_addr, p + 8);
            CopyMem((APTR) rsc, u->ru_RxPn[RX_PN_GROUP], 6);
            return TRUE;
        }
    }
    return FALSE;
}

/* Decrypt the key data of msg 3 / group msg 1 into 'out'; returns length */
static LONG key_data(struct RtwUnit *u, const UBYTE *p, UWORD info, UBYTE *out, ULONG max)
{
    UWORD kdlen = get_be16(p + EK_KDLEN);

    if(!(info & KI_ENCRDATA))
    {
        if(kdlen > max)
            return -1;
        CopyMem((APTR) (p + EK_KD), out, kdlen);
        return kdlen;
    }
    if(kdlen < 24 || kdlen % 8 || kdlen - 8 > max)
        return -1;
    if(!aes_unwrap(u->ru_Ptk + 16, p + EK_KD, kdlen, out))
        return -1;
    return kdlen - 8;
}

void rtw_wpa_rx_eapol(struct RtwUnit *u, const UBYTE *p, ULONG len)
{
    UBYTE kd[256], zero[32];
    LONG kdl;
    UWORD info;

    if(!u->ru_Wpa || len < EK_KD || p[1] != 3 || p[4] != 2)
        return;
    len = EK_HDR + get_be16(p + 2) <= len ? EK_HDR + get_be16(p + 2) : len;
    if(len < EK_KD || EK_KD + (ULONG) get_be16(p + EK_KDLEN) > len)
        return;
    info = get_be16(p + EK_INFO);
    if((info & KI_VER_MASK) != KI_VER_AES || !(info & KI_ACK))
        return;
    /* replay counter must increase (it may repeat only for a resent msg 1) */
    if(u->ru_ReplayValid && memcmp(p + EK_REPLAY, u->ru_Replay, 8) <= 0 &&
       (info & KI_MIC))
        return;
    memset(zero, 0, sizeof(zero));

    if((info & KI_PAIRWISE) && !(info & KI_MIC))
    {
        /* message 1: ANonce -> SNonce, PTK, message 2 with our RSN IE */
        CopyMem((APTR) (p + EK_NONCE), u->ru_ANonce, 32);
        wpa_random(u, u->ru_SNonce, 32);
        derive_ptk(u);
        eapol_send(u, KI_VER_AES | KI_PAIRWISE | KI_MIC, p + EK_REPLAY,
                   u->ru_SNonce, u->ru_RsnIe, u->ru_RsnIeLen);
        return;
    }

    if(!u->ru_PtkValid || !mic_ok(u, p, len))
    {
        psdAddErrorMsg(RETURN_WARN, (STRPTR) rtw_libname,
                       "EAPOL-Key MIC mismatch (wrong passphrase?).");
        return;
    }
    CopyMem((APTR) (p + EK_REPLAY), u->ru_Replay, 8);
    u->ru_ReplayValid = TRUE;

    if(info & KI_PAIRWISE)
    {
        /* message 3: GTK, message 4, then install the keys */
        if(memcmp(p + EK_NONCE, u->ru_ANonce, 32) || !(info & KI_INSTALL))
            return;
        if((kdl = key_data(u, p, info, kd, sizeof(kd))) < 0)
        {
            psdAddErrorMsg(RETURN_WARN, (STRPTR) rtw_libname, "EAPOL msg 3: bad key data.");
            return;
        }
        eapol_send(u, KI_VER_AES | KI_PAIRWISE | KI_MIC | KI_SECURE, p + EK_REPLAY,
                   NULL, NULL, 0);
        rtw_sec_write_cam(u, RTW_CAM_PAIRWISE, 0, FALSE, u->ru_Bssid, u->ru_Ptk + 32);
        memset(u->ru_TxPn, 0, 6);
        memset(u->ru_RxPn, 0, RX_PN_GROUP * 6);
        u->ru_TxKey = TRUE;
        if(!install_gtk(u, kd, kdl, p + EK_RSC))
            psdAddErrorMsg(RETURN_WARN, (STRPTR) rtw_libname, "EAPOL msg 3 without a GTK.");
        if(!u->ru_PortOpen)
        {
            u->ru_PortOpen = TRUE;
            psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname, "WPA2 keys installed for '%s'.",
                           (STRPTR) u->ru_CurNet.ssid);
            rtw_dev_event(u, S2EVENT_CONNECT);
        }
    }
    else
    {
        /* group key handshake message 1: new GTK, reply with message 2 */
        if((kdl = key_data(u, p, info, kd, sizeof(kd))) < 0 ||
           !install_gtk(u, kd, kdl, p + EK_RSC))
        {
            psdAddErrorMsg(RETURN_WARN, (STRPTR) rtw_libname, "EAPOL group msg 1: bad key data.");
            return;
        }
        eapol_send(u, KI_VER_AES | KI_MIC | KI_SECURE, p + EK_REPLAY, NULL, NULL, 0);
        psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname, "WPA2 group key renewed.");
    }
}

/* ------------------------------------------------------------------ */
/* Keys from an external supplicant (S2_SETKEY)                        */

/* index 0 = pairwise key (as prism2.device), 1-3 = group keys.
   rsc: receive sequence counter, 6 bytes PN0 first (may be NULL). */
LONG rtw_wpa_setkey(struct RtwUnit *u, ULONG index, ULONG type, const UBYTE *key,
                    ULONG len, const UBYTE *rsc)
{
    static const UBYTE zero[6] = { 0, 0, 0, 0, 0, 0 };

    if(index > 3)
        return RTW_EINVAL;
    if(!rsc)
        rsc = zero;

    if(type == S2ENC_NONE)
    {
        if(index == 0)
        {
            rtw_sec_clear_cam(u, RTW_CAM_PAIRWISE);
            u->ru_TxKey = FALSE;
        } else {
            rtw_sec_clear_cam(u, index);
        }
        return RTW_OK;
    }
    if(type != S2ENC_CCMP || len != 16 || !key)
        return RTW_ENOTSUP;

    if(index == 0)
    {
        if(!u->ru_Associated)
            return RTW_EINVAL;
        rtw_sec_write_cam(u, RTW_CAM_PAIRWISE, 0, FALSE, u->ru_Bssid, key);
        memset(u->ru_TxPn, 0, 6);
        {
            UWORD t;
            for(t = 0; t < RX_PN_GROUP; t++)
                CopyMem((APTR) rsc, u->ru_RxPn[t], 6);
        }
        u->ru_TxKey = TRUE;
        if(!u->ru_PortOpen)
        {
            u->ru_PortOpen = TRUE;
            psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname, "Pairwise key set for '%s'.",
                           (STRPTR) u->ru_CurNet.ssid);
        }
    } else {
        rtw_sec_write_cam(u, (UBYTE) index, (UBYTE) index, TRUE, bcast_addr, key);
        CopyMem((APTR) rsc, u->ru_RxPn[RX_PN_GROUP], 6);
    }
    return RTW_OK;
}
