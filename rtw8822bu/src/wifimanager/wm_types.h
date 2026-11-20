#ifndef RTW_WM_TYPES_H
#define RTW_WM_TYPES_H

/* Plain data shared by the settings window's model, view and presenter */

#include <exec/types.h>

#define WM_MAX_NETS 48

enum
{
    WM_SEC_OPEN, WM_SEC_WEP, WM_SEC_WPA, WM_SEC_WPA2, WM_SEC_WPA2_PSK, WM_SEC_WPA2_TKIP,
    WM_SEC_WPA3_SAE, WM_SEC_WPA2_WPA3, WM_SEC_WPA2_EAP
};

typedef enum
{
    WM_OK,
    WM_E_NOT_FOUND,         /* network not found */
    WM_E_AUTH,              /* refused, or the WPA2 handshake failed */
    WM_E_UNSUPPORTED,       /* security the driver cannot do */
    WM_E_NOT_READY,         /* unit offline */
    WM_E_ABSENT,            /* no adapter on the unit */
    WM_E_BUSY,
    WM_E_FAILED
} WmResult;

/* one row of the network list: one per SSID, strongest BSS */
struct WmNetwork
{
    char  ssid[33];         /* raw bytes from the air */
    BYTE  dbm;
    UBYTE channel;
    UBYTE sec;              /* WM_SEC_* */
    BOOL  supported;        /* the driver can join it */
};

enum { WM_ST_STALE, WM_ST_ABSENT, WM_ST_SCANNING, WM_ST_CONNECTING, WM_ST_CONNECTED, WM_ST_IDLE };

struct WmStatus
{
    UBYTE state;            /* WM_ST_* */
    char  target[33];       /* WM_ST_CONNECTING: the network being joined */
    BOOL  associated;       /* the link fields are valid */
    char  ssid[33];
    UBYTE bssid[6];
    UBYTE channel;
    BYTE  dbm;
};

/* what the presenter tells the view to report */
typedef enum
{
    WM_N_NO_SSID, WM_N_UNSUPPORTED, WM_N_PASS_LENGTH, WM_N_NEEDS_PASS,
    WM_N_JOIN_FAILED, WM_N_SCAN_FAILED, WM_N_SAVE_FAILED
} WmNotice;

/* controls the presenter enables (wm_view_enable) */
#define WMC_NETS       0x01     /* network list group */
#define WMC_CONN       0x02     /* connection group */
#define WMC_SCAN       0x04
#define WMC_CONNECT    0x08
#define WMC_DISCONNECT 0x10
#define WMC_SAVE       0x20

#endif /* RTW_WM_TYPES_H */
