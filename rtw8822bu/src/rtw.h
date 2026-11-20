#ifndef RTW_H
#define RTW_H

/*
 * rtw8822bu class (Poseidon / Neptune) + SANA-II driver for Realtek RTL8822BU
 * Chip logic ported from Linux rtw88 (GPL-2.0 OR BSD-3-Clause).
 */

#include <exec/types.h>
#include <exec/libraries.h>
#include <exec/lists.h>
#include <exec/ports.h>
#include <exec/tasks.h>
#include <exec/devices.h>
#include <exec/io.h>
#include <devices/sana2.h>
#include <utility/hooks.h>

struct PsdDevice;
struct PsdPipe;

struct RtwDevBase;

struct RtwBase
{
    struct Library     rb_Library;
    BPTR               rb_SegList;
    struct List        rb_Units;    /* list of struct RtwUnit (via ru_Unit.unit_MsgPort.mp_Node) */
    struct RtwDevBase *rb_DevBase;  /* rtw8822bu.device */
};

struct RtwDevBase
{
    struct Library     db_Library;
    struct RtwBase    *db_ClsBase;
};

#define RTW_DEVNAME "rtw8822bu.device"

/* per-opener buffer management (SANA-II V2/V3 tags from OpenDevice) */
struct RtwBufMan
{
    struct Node bm_Node;
    APTR        bm_CopyFromBuf;   /* BOOL (*)(to:a0, from:a1, n:d0) */
    APTR        bm_CopyToBuf;
    struct Hook *bm_PacketFilter;
    struct List bm_RxQueue;       /* pending CMD_READ requests */
};

/* bulk IN transfers kept pending at all times (rtw88 uses 4 URBs). One
   until more than one is shown to be safe on xhci.device. */
#ifndef RTW_RX_XFERS
#define RTW_RX_XFERS 1
#endif

/* one scan result */
#define RTW_MAX_NETS 48
#define RTW_MAX_IES  1024    /* 802.11ac/ax APs send 400-700 bytes */
struct RtwNet
{
    UBYTE bssid[6];
    UBYTE ssid_len;
    char  ssid[33];
    UBYTE channel;
    BYTE  dbm;
    UWORD capab;
    UWORD beacon_int;
    UWORD count;
    UWORD ie_len;
    UWORD ie_full;                  /* length in the frame, before the RTW_MAX_IES cut */
    UBYTE ies[RTW_MAX_IES];
};

/* per-frame TX parameters (subset of rtw_tx_pkt_info) */
enum { BA_IDLE, BA_PENDING, BA_ON, BA_OFF };

struct RtwTxInfo
{
    UBYTE qsel, macid, rate_id, rate, sec_type;
    BOOL  use_rate, en_hwseq, bmc, report;
    BOOL  ampdu_en;
    UBYTE ampdu_factor, ampdu_density;
    UBYTE bw;                       /* RTW_CHANNEL_WIDTH_*: DATA_BW */
    UWORD seq;
    UBYTE sn;                       /* SW_DEFINE, echoed in the TX report */
};

/* station join state */
enum { STA_IDLE, STA_AUTH_WAIT, STA_AUTH_OK, STA_ASSOC_WAIT, STA_ASSOC_OK, STA_FAILED };

/* per-device settings: IFF chunk in the USB stack's prefs (config.c).
   Bytes only after the header, so the layout is the same everywhere. */
#define RTW_CFG_ID        MAKE_ID('R','T','W','C')
#define RTW_CFG_VERSION   1
#define RTWCF_EXTERNAL    0x01  /* "Use External WirelessManager": never connect on our own */
#define RTWCF_AUTOCONNECT 0x02  /* connect to rc_Ssid when the adapter starts */
#define RTWCF_BSSID       0x04  /* rc_Bssid valid: only that AP */
#define RTWCF_PMK         0x08  /* rc_Pmk valid (WPA2-PSK); the passphrase is never stored */

struct RtwCfg
{
    ULONG rc_ChunkID;           /* IFF chunk header */
    ULONG rc_Length;
    UBYTE rc_Version;
    UBYTE rc_Flags;
    UBYTE rc_SsidLen;
    UBYTE rc_Channel;           /* where rc_Ssid was when stored: scanned first (0 = none) */
    UBYTE rc_Ssid[32];
    UBYTE rc_Bssid[6];
    UBYTE rc_Reserved2[2];
    UBYTE rc_Pmk[32];
};

/* RX reordering of a block-ack session (mac80211 ieee80211_sta_manage_reorder_buf):
   MPDUs held by sequence number until the gaps before them are filled or
   time out. Slots hold whole MPDUs (A-MSDU up to 3839 bytes + headers). */
#define RTW_REORDER_SLOT  4096
#define RTW_REORDER_MAX   64
struct RtwReorder
{
    UWORD  rr_Head;                     /* next sequence number to deliver */
    UWORD  rr_Size;                     /* window, <= RTW_REORDER_MAX */
    UWORD  rr_Stored;                   /* MPDUs held */
    ULONG  rr_TickMark;                 /* ru_ReorderTick when the oldest one was held */
    UWORD  rr_Len[RTW_REORDER_MAX];     /* 0 = slot empty */
    UBYTE  rr_HdrLen[RTW_REORDER_MAX];
    UBYTE *rr_Buf;                      /* rr_Size * RTW_REORDER_SLOT */
};

struct RtwFifo
{
    UWORD rsvd_drv_pg_num, txff_pg_num, rsvd_pg_num, acq_pg_num, rsvd_boundary;
    UWORD rsvd_csibuf_addr, rsvd_fw_txbuf_addr, rsvd_cpu_instr_addr;
    UWORD rsvd_h2cq_addr, rsvd_h2c_sta_info_addr, rsvd_h2c_info_addr, rsvd_drv_addr;
};

#define RTW_RX_CARRY_MAX 8192   /* the biggest frame stitched across transfers */

/* Data frames go out asynchronously: a ring of buffers, each with its own
   pipe on the data endpoint (bulk OUT transfers of one endpoint finish in
   the order they were sent). */
#define RTW_TX_SLOTS 4
/* Bulk OUT transfers queued in xhci.device at once. 1: a slot is sent only
   when the one before it finished (the unit task still answers the
   SANA-II request at once and builds the next frame meanwhile). With 4
   queued the chip's bulk OUT stalled for good after 300-42,530 frames
   under xhci.device 6.3; sync TX (one transfer at a time) never did since
   buffers stay inside 64 KB. 6.4 rewrote 6.3's queued-transfer handling. */
#ifndef RTW_TX_INFLIGHT
#define RTW_TX_INFLIGHT 1
#endif
/* 1 = data frames go out through the async slot ring (one transfer in
   flight, RTW_TX_INFLIGHT), 0 = synchronous psdDoPipe per frame */
#ifndef RTW_TX_ASYNC
#define RTW_TX_ASYNC 1
#endif
/* What the host gets from the chip. This is a client for ONE network and ONE
   stack: no routing, no monitor mode, so everything else is dropped in
   hardware. Every frame passed costs a USB transfer (~330 us in xHCI here).
   Bit n of a map = frame subtype n.
   - mgmt (RXFLTMAP0): assoc resp 1, reassoc resp 3, probe resp 5, beacon 8,
     disassoc 10, auth 11, deauth 12, action 13. Not: requests of other
     stations (assoc/reassoc/probe req), timing adv, ATIM, action no-ack.
   - ctrl (RXFLTMAP1): none (ACK/CTS/RTS/BA are the MAC's business; the map
     reads 0xFFFF after the MAC table is loaded, which sent us one ACK per
     frame sent, ~500 transfers/s in an upload).
   - data (RXFLTMAP2): data 0 and QoS data 8. Not: null/CF variants.
   - multicast (RCR AM): off; broadcast (ARP, DHCP) and unicast stay. Set
     RTW_RX_MULTICAST to 1 for a stack that needs IPv6 ND, mDNS, IGMP queries. */
/* A device that stops answering must not tie the unit task up (and the stack, which waits for it
   when the class is released): after this many failed register accesses in a row all further
   ones are skipped; after two failed bulk OUT writes the next RTW_TX_BLOCK_SECS seconds of
   writes are refused at once instead of each waiting for its own NAK timeout. */
#define RTW_REG_DEAD_AFTER 4
#define RTW_TX_BLOCK_SECS  3

#define RTW_RX_MGMT_MAP 0x3D2A
#define RTW_RX_CTRL_MAP 0x0000
#define RTW_RX_DATA_MAP 0x0101
#ifndef RTW_RX_MULTICAST
#define RTW_RX_MULTICAST 0
#endif
#define RTW_RCR_CFG (RTW_RX_MULTICAST ? WLAN_RCR_CFG : (WLAN_RCR_CFG & ~BIT(2)))
/* 1 = A-MPDU (AGG_EN) for data frames once the block-ack session is up */
#define RTW_TX_AMPDU 1
#define RTW_SAMPLES 16
struct RtwSamp { char name[28]; BYTE pri; ULONG n; };
#define RTW_PCS 24
struct RtwPcSamp { ULONG key; ULONG n; };

struct RtwTxSlot
{
    struct PsdPipe *ts_Pipe;
    APTR            ts_Mem;
    UBYTE          *ts_Buf;           /* ts_Buf: RTW_TXBUF_SIZE, cache-line aligned */
    BOOL            ts_Pending;               /* bulk OUT in flight */
    BOOL            ts_Ready;                 /* closed, waits for its turn to go out */
    ULONG           ts_Off;                    /* next frame starts here (8-aligned) */
    ULONG           ts_Len;                    /* bytes used, without the last padding */
    UWORD           ts_Num;                    /* frames aggregated in this transfer */
};

struct RtwUnit
{
    struct Unit        ru_Unit;     /* must be first: io_Unit points here */
    struct RtwFifo     ru_Fifo;
    ULONG              ru_UnitNo;
    char               ru_DevIDString[128];
    struct List        ru_BufManList; /* struct RtwBufMan, one per opener */
    struct List        ru_OrphanList; /* pending S2_READORPHAN requests */
    struct Sana2DeviceStats ru_Stats;
    BOOL               ru_Online;
    BOOL               ru_WasOnline;  /* online when the adapter went away: back online on rebind */
    BOOL               ru_Configured;
    BOOL               ru_ChipUp;
    UBYTE              ru_CurAddr[6];
    struct RtwNet     *ru_Nets;     /* RTW_MAX_NETS entries */
    ULONG              ru_NumNets;
    struct RtwBase    *ru_Base;
    struct PsdDevice  *ru_Device;
    struct Library    *ru_PsdBase;  /* USB stack library, opened by unit task */
    struct Task       *ru_Task;     /* unit task, NULL when not running */
    struct Task       *ru_ReadySigTask;
    BYTE               ru_ReadySignal;
    struct MsgPort    *ru_TaskMsgPort;
    struct PsdPipe    *ru_EP0Pipe;
    UBYTE             *ru_CtrlBuf;  /* small DMA-safe buffer for vendor requests */
    struct PsdEndpoint *ru_EPOut[3];/* bulk OUT endpoints in descriptor order */
    struct PsdPipe    *ru_EPOutPipe[3];
    UBYTE              ru_NumOut;
    UBYTE             *ru_TxBuf;    /* RTW_TXBUF_SIZE bytes, management frames (synchronous) */
    APTR               ru_TxMem;    /* the allocation behind it */
    UWORD              ru_PipesLost; /* aborted transfers that never came back: their
                                        pipes, buffers and the reply port are leaked */
    struct RtwTxSlot   ru_TxSlot[RTW_TX_SLOTS];
    ULONG              ru_TxHistLen[8], ru_TxHistW0[8], ru_TxHistW1[8], ru_TxHistN;  /* last transfers, for the stall dump */
    /* diag.c: CPU sampler and stall dump */
    struct Task       *ru_SampTask;
    volatile BOOL      ru_SampStop;
    ULONG              ru_SampTotal, ru_SampIdle;
    struct RtwSamp     ru_Samp[RTW_SAMPLES];
    struct RtwPcSamp   ru_Pc[RTW_PCS];       /* where the xhci task was when the sampler came in */
    ULONG              ru_PcSnap[24], ru_PcTotal;
    UWORD              ru_DiagDumps, ru_RxDeadTicks, ru_DiagTicks, ru_ShortLogged;
    ULONG              ru_WdLastE, ru_WdPrevXfers, ru_DiagTxErrs, ru_DiagBusyX;
    UWORD              ru_TxHead;   /* next slot to fill */
    struct RtwTxSlot  *ru_TxCur;    /* slot being filled (rtw_tx_data_buf .. rtw_tx_data) */
    ULONG              ru_TxAsync, ru_TxWaits, ru_TxErrs; /* sent, had to wait for a slot, failed */
    /* send path timing (E-clock ticks), since the last "tx:" log line */
    ULONG              ru_EFreq;
    ULONG              ru_TxCmdN, ru_TxCmdT, ru_TxSendT, ru_TxWaitT, ru_TxWaitN, ru_TxQueueT;
    ULONG              ru_TxLogN, ru_TxLogged, ru_TxSubmits;
    BOOL               ru_TxBatchOK;  /* SANA-II writes may wait in a slot for more frames */

    /* firmware image (loaded once from disk) */
    UBYTE             *ru_Fw;
    ULONG              ru_FwSize;
    UWORD              ru_FwVersion;
    UBYTE              ru_FwSubVersion;
    UBYTE              ru_FwSubIndex;
    BOOL               ru_FwRunning;
    UWORD              ru_VendorID;
    UWORD              ru_ProductID;
    ULONG              ru_RegErrors;
    ULONG              ru_RegConsec;      /* consecutive failed register accesses */
    ULONG              ru_TxFailRun, ru_TxBlockT0;   /* consecutive failed bulk OUT writes, E-clock of the last */

    /* chip info */
    ULONG              ru_ChipVersion;  /* REG_SYS_CFG1 */
    UBYTE              ru_CutVersion;
    UBYTE              ru_RfPaths;
    BOOL               ru_MpChip;
    BOOL               ru_PowerOn;

    /* efuse */
    UBYTE             *ru_EfuseMap;     /* logical map, RTW8822B_LOG_EFUSE bytes */
    UBYTE              ru_MacAddr[6];
    UBYTE              ru_RfeOption;
    UBYTE              ru_RfBoardOption;
    UBYTE              ru_XtalCap;
    UBYTE              ru_ChannelPlan;
    UBYTE              ru_CountryCode[2];
    UBYTE              ru_PaType;
    UBYTE              ru_LnaType2g;
    UBYTE              ru_LnaType5g;
    UBYTE              ru_BtSetting;
    UBYTE              ru_ThermalMeter;
    UBYTE              ru_UsbModeSwitch;
    UBYTE              ru_HwFeature[13]; /* C2H HW feature report */
    BOOL               ru_HwFeatureValid;

    /* PHY state */
    UBYTE              ru_AntennaTx;    /* BB_PATH_* */
    UBYTE              ru_AntennaRx;
    UBYTE              ru_Channel;      /* current channel, 0 = not set */
    UBYTE              ru_ChanBw, ru_ChanIdx; /* width and primary index set with it */
    UBYTE              ru_DefaultOfdmIndex;
    UBYTE              ru_IgiInit;
    UBYTE              ru_H2CBox;       /* next H2C mailbox */
    UWORD              ru_H2CSeq;       /* H2C packet sequence */
    struct PsdEndpoint *ru_EPIn;

    /* receive path (rx.c) */
    struct PsdPipe    *ru_RxPipe[RTW_RX_XFERS];
    UBYTE             *ru_RxBuf[RTW_RX_XFERS];  /* RTW_RXBUF_SIZE bytes each, 64-byte aligned */
    APTR               ru_RxMem[RTW_RX_XFERS];  /* the allocations behind them */
    BOOL               ru_RxPending[RTW_RX_XFERS];
    BOOL               ru_RxRunning;
    UWORD              ru_RxErrRun;     /* consecutive bulk IN errors */
    ULONG              ru_RxXfers, ru_RxFrames, ru_RxC2H, ru_RxBad, ru_RxCrc;
    ULONG              ru_PwrSum[2], ru_PwrCnt; /* OFDM RX power per path (rx2s log) */
    ULONG              ru_SynthRetries; /* RF_XTALX2 toggles redone (RF 0xb0 bit 17) */
    ULONG              ru_ApRates[5];   /* data frames from our AP since the last rx2s line:
                                           CCK, OFDM, HT MCS 0-7, MCS 8-15, other */
    ULONG              ru_RxCls[7];     /* frames since the last rx2s line: mgmt, ctrl, data to us,
                                           data group addressed, data to others, null/CF, short */
    UBYTE              ru_ApRateMax;    /* highest descriptor rate among them */
    UBYTE              ru_TxRate;       /* RTWTR_AUTO or a fixed descriptor rate (debug) */
    UBYTE              ru_HtLimit;      /* RTWHT_* left out of the association (debug) */
    ULONG              ru_RxDup, ru_RxFrag, ru_RxProtected;
    /* a frame can straddle two bulk IN transfers (the chip's aggregate is one
       byte stream cut at the read size): the tail waits here for its rest */
    ULONG              ru_RxCarryLen;
    ULONG              ru_RxStitched, ru_RxBadDesc;
    UBYTE              ru_RxCarry[RTW_RX_CARRY_MAX];
    ULONG              ru_RxShort;      /* transfers ending in a zero descriptor */
    ULONG              ru_RxEmpty;      /* zero-length transfers */
    UWORD              ru_RxEmptyRun;   /* ... in a row */
    ULONG              ru_WdXfers, ru_WdEmpty;
    ULONG              ru_AggFrames;    /* ru_RxFrames at the last RX aggregation check */
    BOOL               ru_AggLong;      /* the long RX aggregation timeout is set */
    UWORD              ru_WdTicks, ru_WdLogged;
    UWORD              ru_RxSeq[17];    /* last seq ctrl per TID, [16] = non-QoS */

    /* station state (station.c) */
    BOOL               ru_Associated;   /* data frames from ru_Bssid are delivered */
    UBYTE              ru_Bssid[6];     /* target while joining, AP when associated */
    UBYTE              ru_JoinState;    /* STA_* */
    UWORD              ru_JoinStatus;   /* last 802.11 status / reason code */
    UWORD              ru_Aid;
    ULONG              ru_RaMask;       /* rates both sides support (RA mask bits) */
    UBYTE              ru_RateId;       /* RA rate ID sent to the firmware */
    UWORD              ru_BcnSeen;      /* our AP's beacons since the last watchdog tick */
    UWORD              ru_BcnMiss;      /* watchdog ticks in a row without one */
    UBYTE              ru_TxSn;         /* last TX report sequence number */
    UWORD              ru_TxSeq;        /* software sequence number for data frames */
    BOOL               ru_Qos;          /* WMM association: QoS data frames */
    BOOL               ru_Ht;           /* HT (802.11n) association */
    BOOL               ru_Vht;          /* VHT (802.11ac) association, 5 GHz only */
    UBYTE              ru_BwMode;       /* RTW_CHANNEL_WIDTH_* of the association */
    UBYTE              ru_PhyLog;       /* watchdog ticks left with RX counter logging */
    UBYTE              ru_IgiFixed;     /* debug: DIG off, IGI held at this value */
    UBYTE              ru_QuietTicks;   /* debug: watchdog ticks left in a quiet window */
    UWORD              ru_QuietFlags;   /* RTWQ_*: what the window leaves out */
    ULONG              ru_WdFrames;     /* ru_RxFrames at the last tick */
    /* DIG state (rtw_dm_info) */
    BOOL               ru_DigReady;
    UBYTE              ru_IgiHist[4];
    UBYTE              ru_ScanIgi[2];   /* scan IGI per band (2.4, 5 GHz) */
    UBYTE              ru_ScanBand;
    UWORD              ru_FaHist[4];
    UBYTE              ru_IgiBitmap;
    BOOL               ru_Damping;
    UBYTE              ru_DampingCnt, ru_DampingRssi;
    UBYTE              ru_MinRssi, ru_PreMinRssi;
    UBYTE              ru_BaState;      /* TX block ack on TID 0: BA_IDLE/PENDING/ON/OFF */
    UBYTE              ru_BaToken;      /* dialog token of our last ADDBA request */
    UBYTE              ru_BaTries;
    UBYTE              ru_BaWait;       /* watchdog ticks left for the response */
    UBYTE              ru_AmpduFactor;  /* TX desc max aggregation number */
    UBYTE              ru_AmpduDensity; /* TX desc minimum MPDU start spacing */
    UBYTE              ru_PowerLogged;
    BOOL               ru_LedOn, ru_LedBlinking;    /* led.c */
    UBYTE              ru_LedCount, ru_LedIdle;
    ULONG              ru_LedPkts, ru_LedWin;  /* channel of the last TX power log line, 0 = none */
    ULONG              ru_TxReports, ru_TxAcked;
    struct RtwNet      ru_CurNet;       /* the network we joined */
    char               ru_HintSsid[33]; /* last network joined and its channel: a join */
    UBYTE              ru_HintChan;     /* scans that channel first (rtw_sta_join) */
    struct List        ru_EventList;    /* pending S2_ONEVENT requests */

    /* WPA2-PSK (wpa.c) */
    BOOL               ru_Wpa;          /* RSN in use on the current network */
    BOOL               ru_PortOpen;     /* data allowed: open network or keys installed */
    char               ru_Passphrase[64];
    UBYTE              ru_Pmk[32];
    UBYTE              ru_PmkSsid[33];  /* PMK cache key: SSID + passphrase */
    char               ru_PmkPass[64];
    BOOL               ru_PmkValid;
    UBYTE              ru_RsnIe[64];    /* RSN IE as sent in the association request */
    UBYTE              ru_RsnIeLen;
    BOOL               ru_ExtSupp;      /* external supplicant (WirelessManager) does the
                                           handshake: EAPOL to readers, keys via S2_SETKEY */
    UBYTE              ru_ExtIe[64];    /* its RSN IE from S2INFO_WPAInfo */
    UBYTE              ru_ExtIeLen;
    UBYTE              ru_ANonce[32], ru_SNonce[32];
    UBYTE              ru_Ptk[48];      /* KCK 0-15, KEK 16-31, TK 32-47 */
    BOOL               ru_PtkValid;     /* derived (msg 1) */
    BOOL               ru_TxKey;        /* pairwise key installed: encrypt TX */
    UBYTE              ru_Replay[8];
    BOOL               ru_ReplayValid;
    UBYTE              ru_TxPn[6];      /* next CCMP packet number, PN0 first */
    /* last PN seen: pairwise per TID (16 = non-QoS) as mac80211's rx_pn,
       since frames of different TIDs may overtake each other; then group */
#define RX_PN_GROUP 17
    UBYTE              ru_RxPn[RX_PN_GROUP + 1][6];
    ULONG              ru_RandCtr;
    ULONG              ru_RxReplays, ru_RxUndecrypted;

    /* scan state (scan.c) */
    BOOL               ru_Scanning;
    const char        *ru_ScanSsid;     /* SSID filter or NULL */

    /* settings and built-in connection manager (config.c) */
    struct RtwCfg      ru_Cfg;          /* as last read from / written to the prefs */
    BOOL               ru_CfgFound;     /* ru_Cfg came from the prefs, not defaults */
    volatile BOOL      ru_CfgDirty;     /* prefs changed: re-read them (set by the class) */
    BOOL               ru_AutoActive;   /* keep ru_AutoSsid connected */
    BOOL               ru_AutoHold;     /* the user disconnected: don't reconnect */
    BOOL               ru_AutoUsePmk;   /* join with ru_AutoPmk instead of ru_Passphrase */
    BOOL               ru_AutoHasBssid;
    char               ru_AutoSsid[33];
    UBYTE              ru_AutoBssid[6];
    UBYTE              ru_AutoPmk[32];
    UWORD              ru_AutoWait;     /* watchdog ticks until the next attempt */
    UWORD              ru_AutoDelay;    /* backoff in ticks, doubled per attempt */

    struct Task       *ru_GUITask;      /* settings window process (gui.c) */

    /* RX block-ack reordering per TID (rx.c) */
    struct RtwReorder *ru_Reorder[8];
    ULONG              ru_BcnTotal;     /* our AP's beacons, never reset */
    ULONG              ru_RxReorderOld; /* MPDUs before the window (late retries) */
    ULONG              ru_RxReorderTimeout; /* gaps given up on */
    ULONG              ru_ReorderTick;  /* reorder clock, one tick per RTW_REORDER_TICK_MS */
    ULONG              ru_RxReorderHoldMax; /* longest hold in ticks since the last rx2s line */
};

/* error codes used by the chip layer */
#define RTW_OK        0
#define RTW_EBUSY    -16
#define RTW_EINVAL   -22
#define RTW_ENOMEM   -12
#define RTW_EALREADY -114

/* hal_usb.c */
ULONG rtw_read(struct RtwUnit *u, ULONG addr, UWORD len);
void  rtw_write(struct RtwUnit *u, ULONG addr, ULONG val, UWORD len);
#define rtw_read8(u,a)     ((UBYTE) rtw_read((u),(a),1))
#define rtw_read16(u,a)    ((UWORD) rtw_read((u),(a),2))
#define rtw_read32(u,a)    ((ULONG) rtw_read((u),(a),4))
#define rtw_write8(u,a,v)  rtw_write((u),(a),(v),1)
#define rtw_write16(u,a,v) rtw_write((u),(a),(v),2)
#define rtw_write32(u,a,v) rtw_write((u),(a),(v),4)

static inline void rtw_write32_mask(struct RtwUnit *u, ULONG addr, ULONG mask, ULONG data)
{
    ULONG shift = 0, v;
    while(mask && !((mask >> shift) & 1)) shift++;
    v = rtw_read32(u, addr);
    rtw_write32(u, addr, (v & ~mask) | ((data << shift) & mask));
}
#define rtw_write8_set(u,a,b)  rtw_write8((u),(a), rtw_read8((u),(a)) | (b))
#define rtw_write8_clr(u,a,b)  rtw_write8((u),(a), rtw_read8((u),(a)) & ~(b))
#define rtw_write32_set(u,a,b) rtw_write32((u),(a), rtw_read32((u),(a)) | (b))
#define rtw_write32_clr(u,a,b) rtw_write32((u),(a), rtw_read32((u),(a)) & ~(b))

/* mac.c */
LONG rtw_mac_power_on(struct RtwUnit *u);
void rtw_mac_power_off(struct RtwUnit *u);
void rtw_delay_us(struct RtwUnit *u, ULONG us);

/* hal_usb.c */
#define RTW_TXBUF_SIZE 8192
#define RTW_RXBUF_SIZE 32768
#define RTW_DMA_ALIGN  64        /* Emu68/xhci.device cache line */
/* xhci.device splits a transfer at every 64 KB boundary of its buffer
   (one TRB per piece). A bulk IN read whose buffer crossed one made each
   short completion cost the xhci.device task ~150 ms: 60-95% CPU at idle,
   in the one class start in four (16 KB of 64) that put the buffer there. */
#define RTW_DMA_BOUNDARY 0x10000
UBYTE *rtw_dma_alloc(ULONG len, ULONG dma, APTR *mem, BOOL cross);
BOOL rtw_pipe_abort(struct RtwUnit *u, struct PsdPipe *pp);
/* bytes requested per bulk IN read. With USB RX aggregation a transfer
   holds frames up to the threshold (RTW_RX_AGG_TH) plus one more frame
   (at most ~4 KB: 3839-byte A-MSDU + descriptor + PHY status), so the read
   must be at least that. A 32 KB read once loaded the CPU: the buffer was
   unaligned and xhci.device (<= 6.3) bounced and copied every read whole;
   the buffers are cache-line aligned now. Must be a multiple of 64. */
#ifndef RTW_RX_READ
#define RTW_RX_READ 16384
#endif
/* REG_RXDMA_AGG_PG_TH threshold. Its unit is ~2 KB, measured: 2 ran
   past a 4 KB read, 8 past a 16 KB one (aggregates of 16.5 KB). 4: ~8 KB
   + one frame, inside 16 KB. rtw88 uses 5 with 32 KB reads. 0 = off. */
#ifndef RTW_RX_AGG_TH
#define RTW_RX_AGG_TH 4
#endif
BOOL rtw_check_hw_ready(struct RtwUnit *u, ULONG addr, ULONG mask, ULONG target);
LONG rtw_usb_write_data(struct RtwUnit *u, UBYTE qsel, UBYTE offset, BOOL ls,
                        const UBYTE *buf, ULONG size);
LONG rtw_usb_write_data_rsvd_page(struct RtwUnit *u, const UBYTE *buf, ULONG size);

/* fw.c */
#define RTW_FW_PATH "DEVS:Firmware/rtw8822b_fw.bin"
LONG rtw_load_firmware_file(struct RtwUnit *u);
LONG rtw_download_firmware(struct RtwUnit *u);

/* fw.c (LTE coex indirect registers) */
BOOL ltecoex_read_reg(struct RtwUnit *u, UWORD offset, ULONG *val);
BOOL ltecoex_reg_write(struct RtwUnit *u, UWORD offset, ULONG value);

/* h2c.c */
LONG rtw_h2c_mailbox(struct RtwUnit *u, ULONG w0, ULONG w1);
void rtw_fw_send_general_info(struct RtwUnit *u);
void rtw_fw_send_phydm_info(struct RtwUnit *u);
void rtw_coex_wifi_only_init(struct RtwUnit *u);
void rtw_core_start_cfg(struct RtwUnit *u);

/* dig.c */
void  rtw_dig(struct RtwUnit *u);
void  rtw_dig_max_coverage(struct RtwUnit *u);
void  rtw_dig_reset(struct RtwUnit *u);
void  rtw_dig_scan_channel(struct RtwUnit *u, UBYTE channel);
void  rtw_dig_scan_track(struct RtwUnit *u);
void  rtw_dig_scan_next(struct RtwUnit *u);
ULONG rtw_rx_stats(struct RtwUnit *u, BOOL log);

/* power.c */
void rtw_set_tx_power(struct RtwUnit *u, UBYTE ch);
void rtw_do_iqk(struct RtwUnit *u);
void rtw_fw_do_iqk(struct RtwUnit *u);

/* channel.c */
void rtw_set_channel(struct RtwUnit *u, UBYTE channel, UBYTE bw);
void rtw_led_set(struct RtwUnit *u, BOOL on);
BOOL rtw_led_active(struct RtwUnit *u);
void rtw_led_tick(struct RtwUnit *u);
void rtw_set_channel_wide(struct RtwUnit *u, UBYTE center, UBYTE bw, UBYTE primary_idx);

/* tx.c */
LONG rtw_tx_frame(struct RtwUnit *u, const struct RtwTxInfo *ti, const UBYTE *frame, ULONG len);
LONG rtw_tx_mgmt(struct RtwUnit *u, const UBYTE *frame, ULONG len);
#define ETH_DATA_MAX 1500
UBYTE *rtw_tx_data_buf(struct RtwUnit *u, UWORD type);
ULONG rtw_tx_data_max(void);
LONG rtw_tx_data(struct RtwUnit *u, const UBYTE *da, UWORD type, ULONG plen);
ULONG rtw_eclock(struct RtwUnit *u);
BOOL rtw_tx_complete(struct RtwUnit *u, struct PsdPipe *pp);
void rtw_tx_stop(struct RtwUnit *u);
void rtw_tx_flush(struct RtwUnit *u);

/* station.c */
void rtw_sta_port_init(struct RtwUnit *u);
void rtw_sta_set_addr(struct RtwUnit *u);
LONG rtw_sta_join(struct RtwUnit *u, const char *ssid, const UBYTE *bssid);
void rtw_sta_leave(struct RtwUnit *u, BOOL send_deauth);
void rtw_sta_rx_mgmt(struct RtwUnit *u, const UBYTE *hdr, ULONG len, LONG dbm);
void rtw_sta_watchdog(struct RtwUnit *u);
#define RTW_WATCHDOG_SECS 2
#define RTW_ENOENT   -2   /* network not found */
#define RTW_EAUTH    -13  /* authentication / association refused */
#define RTW_ETIMEOUT -110
#define RTW_ENOTSUP  -95

/* scan.c */
LONG rtw_scan(struct RtwUnit *u, const char *ssid_filter);
LONG rtw_scan_channels(struct RtwUnit *u, const char *ssid_filter, const UBYTE *chans, ULONG n);
void rtw_scan_rx_mgmt(struct RtwUnit *u, const UBYTE *hdr, ULONG len, LONG dbm);

/* config.c */
void rtw_cfg_load(struct RtwUnit *u, BOOL startup);
BOOL rtw_cfg_save(struct RtwUnit *u, const struct RtwCfg *c);
void rtw_cfg_tick(struct RtwUnit *u);
BOOL rtw_cfg_poll(struct RtwUnit *u);
void rtw_cfg_joined(struct RtwUnit *u, LONG err, const char *ssid, const UBYTE *bssid);
void rtw_cfg_left(struct RtwUnit *u);
LONG rtw_cfg_set_external(struct RtwUnit *u, BOOL external);
LONG rtw_cfg_save_current(struct RtwUnit *u, const UBYTE *bssid);
LONG rtw_cfg_save_settings(struct RtwUnit *u, ULONG flags);
void rtw_cfg_use_saved_key(struct RtwUnit *u, const char *ssid);
BOOL rtw_cfg_read_prefs(struct Library *psbase, const char *devid, struct RtwCfg *c);

/* gui.c */
BOOL rtw_gui_open(struct RtwBase *nh, struct RtwUnit *u);

/* sec.c */
/* RTW_CAM_AES (4) comes from linux_defs.h */
void rtw_sec_write_cam(struct RtwUnit *u, UBYTE idx, UBYTE keyid, BOOL group,
                       const UBYTE *addr, const UBYTE key[16]);
void rtw_sec_clear_cam(struct RtwUnit *u, UBYTE idx);
void rtw_sec_dump_cam(struct RtwUnit *u, UBYTE idx);

/* wpa.c */
#define RTW_CAM_PAIRWISE 4              /* first CAM entry after the 4 default keys */
LONG rtw_wpa_prepare(struct RtwUnit *u, const struct RtwNet *net);
void rtw_wpa_rx_eapol(struct RtwUnit *u, const UBYTE *p, ULONG len);
void rtw_wpa_reset(struct RtwUnit *u);
LONG rtw_wpa_setkey(struct RtwUnit *u, ULONG index, ULONG type, const UBYTE *key,
                    ULONG len, const UBYTE *rsc);

/* rx.c */
BOOL  rtw_rx_start(struct RtwUnit *u);
void  rtw_rx_stop(struct RtwUnit *u);
BOOL  rtw_rx_complete(struct RtwUnit *u, struct PsdPipe *pp);
ULONG rtw_rx_poll(struct RtwUnit *u);
void  rtw_rx_reset_seq(struct RtwUnit *u);
void  rtw_usb_rx_agg(struct RtwUnit *u, BOOL enable);
void  rtw_usb_rx_agg_dynamic(struct RtwUnit *u);
void  rtw_rx_deliver(struct RtwUnit *u, UBYTE *eth, ULONG len);
/* reorder gap timeout: a gap is given up on after RTW_REORDER_TIMEOUT_TICKS
   ticks (mac80211 waits 100 ms) */
#ifndef RTW_REORDER_TICK_MS
#define RTW_REORDER_TICK_MS 25
#endif
#define RTW_REORDER_TIMEOUT_TICKS 3
/* unit task priority. 5 (the stack's subtask default, above applications) is
   needed: at 0 the task shares the CPU with running applications and the
   round trip grew from ~4 ms to 300 ms - 24 s (RtwBench ECHO) */
/* One spatial stream: RX on path A only (path B is ~6 dB weaker on the
   EW-7822ULC and degrades HT reception when combined), HT RX MCS 0-7
   advertised, TX rates MCS 0-7 (two-stream TX does not work). */
#ifndef RTW_ONE_STREAM
#define RTW_ONE_STREAM 0
#endif
/* TX rates MCS 0-7 only: two-stream TX does not work on this card. */
#ifndef RTW_TX_1SS
#define RTW_TX_1SS 0
#endif
#ifndef RTW_TASK_PRI
#define RTW_TASK_PRI 5
#endif
BOOL  rtw_rx_reorder_tick(struct RtwUnit *u);
BOOL  rtw_rx_reorder_pending(struct RtwUnit *u);
BOOL  rtw_rx_reorder_start(struct RtwUnit *u, UBYTE tid, UWORD size, UWORD ssn);
void  rtw_rx_reorder_stop(struct RtwUnit *u, UBYTE tid, BOOL deliver);

/* dev.c */
struct RtwDevBase *rtw_dev_create(struct RtwBase *nh);
void rtw_dev_remove(struct RtwBase *nh);
void rtw_dev_process(struct RtwUnit *u, struct IOSana2Req *ioreq);
void rtw_dev_abort_all(struct RtwUnit *u, BYTE error, BOOL events);
void rtw_dev_event(struct RtwUnit *u, ULONG events);
void rtw_dev_absent(struct RtwUnit *u, struct IOSana2Req *io);

/* class.c */
struct TagItem *rtw_find_tag(Tag tag, struct TagItem *ti);
BOOL rtw_lib_init(struct RtwBase *nh);
BOOL rtw_lib_expunge(struct RtwBase *nh);
LONG usbGetAttrsA(register ULONG type __asm("d0"), register APTR usbstruct __asm("a0"),
                  register struct TagItem *tags __asm("a1"), register struct RtwBase *nh __asm("a6"));
LONG usbSetAttrsA(register ULONG type __asm("d0"), register APTR usbstruct __asm("a0"),
                  register struct TagItem *tags __asm("a1"), register struct RtwBase *nh __asm("a6"));
IPTR usbDoMethodA(register ULONG methodid __asm("d0"), register IPTR *methoddata __asm("a1"),
                  register struct RtwBase *nh __asm("a6"));

/* macinit.c */
LONG rtw_mac_init(struct RtwUnit *u);

/* phy.c */
ULONG rtw_read32_mask(struct RtwUnit *u, ULONG addr, ULONG mask);
ULONG rtw_read_rf(struct RtwUnit *u, UBYTE path, ULONG addr, ULONG mask);
BOOL  rtw_write_rf(struct RtwUnit *u, UBYTE path, ULONG addr, ULONG mask, ULONG data);
LONG  rtw_phy_set_param(struct RtwUnit *u);

/* efuse.c */
LONG rtw_parse_efuse_map(struct RtwUnit *u);
void rtw_read_hw_feature(struct RtwUnit *u);

/* probe.c */
BOOL rtw_probe_chip(struct RtwUnit *u);
void rtw_log_hex(struct RtwUnit *u, const char *title, const UBYTE *data, ULONG offset, ULONG len);

void rtw_diag_start(struct RtwUnit *u);
void rtw_diag_stop(struct RtwUnit *u);
void rtw_diag_dump(struct RtwUnit *u, const char *why);
void rtw_diag_tick(struct RtwUnit *u);
void rtw_diag_mark(struct RtwUnit *u, const char *why);
ULONG rtw_dma_probe_us(struct RtwUnit *u, APTR buf, ULONG len);
void rtw_quiet_start(struct RtwUnit *u, ULONG flags, ULONG secs);
void rtw_quiet_end(struct RtwUnit *u);

#define RTW_VERSION  0
#define RTW_REVISION 1
extern const char rtw_libname[];
extern const char rtw_idstring[];   /* $VER string, shared with the device */
/* Debug log: progress and diagnostic lines in the stack's log only when set
   (ENV:rtw8822bu.debug at unit start, or RtwReg DEBUG ON|OFF). Warnings,
   errors and the few lines a user needs (bound/released, associated/left,
   settings saved) are always logged. Uses the caller's stack base (ps). */
extern UBYTE rtw_debug;
#define RTW_DBG(...) \
    do { if(rtw_debug) psdAddErrorMsg(RETURN_OK, (STRPTR) rtw_libname, __VA_ARGS__); } while(0)

#endif /* RTW_H */
