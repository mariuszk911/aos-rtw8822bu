#ifndef TABLES_8822B_H
#define TABLES_8822B_H

#include <exec/types.h>

/* rtw88/phy.h */
struct rtw_txpwr_lmt_cfg_pair
{
    UBYTE regd;
    UBYTE band;
    UBYTE bw;
    UBYTE rs;
    UBYTE ch;
    BYTE  txpwr_lmt;
};

struct rtw_phy_pg_cfg_pair
{
    ULONG band;
    ULONG rf_path;
    ULONG tx_num;
    ULONG addr;
    ULONG bitmask;
    ULONG data;
};

/* condition tables: pairs of (addr|cond, data) */
extern const ULONG rtw8822b_mac[];   extern const ULONG rtw8822b_mac_size;
extern const ULONG rtw8822b_agc[];   extern const ULONG rtw8822b_agc_size;
extern const ULONG rtw8822b_bb[];    extern const ULONG rtw8822b_bb_size;
extern const ULONG rtw8822b_rf_a[];  extern const ULONG rtw8822b_rf_a_size;
extern const ULONG rtw8822b_rf_b[];  extern const ULONG rtw8822b_rf_b_size;

/* RFE type 3: phy_pg type3, txpwr_lmt type0 */
extern const struct rtw_phy_pg_cfg_pair rtw8822b_bb_pg_type3[];
extern const ULONG rtw8822b_bb_pg_type3_count;
extern const struct rtw_txpwr_lmt_cfg_pair rtw8822b_txpwr_lmt_type0[];
extern const ULONG rtw8822b_txpwr_lmt_type0_count;

#endif
