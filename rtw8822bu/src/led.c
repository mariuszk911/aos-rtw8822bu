/*
 * Activity LED (rtw8822b_led_set + mac80211's throughput trigger, as
 * rtw_led_init sets it up): on while the chip runs, blinking while data
 * flows, faster with more traffic.
 *
 * The LED is LED2 under software control (REG_LED_CFG). Each change is one
 * USB register write, so the LED is driven only from the unit task's 25 ms
 * tick, which runs only while there is traffic (or reordering): an idle
 * link costs nothing.
 */

#include "common.h"
#include "rtw.h"
#include "reg.h"

#define LED_IDLE_TICKS 10           /* ~250 ms without data: back to steady on */

void rtw_led_set(struct RtwUnit *u, BOOL on)
{
    ULONG cfg;

    if(!u->ru_ChipUp || u->ru_RegErrors)
        return;
    cfg = rtw_read32(u, REG_LED_CFG);
    cfg &= ~(BIT_LED2_CM | BIT_GPIO13_14_WL_CTRL_EN);
    cfg |= BIT_LED_MODE_SW_CTRL << 16;
    if(on)
        cfg &= ~BIT_LED2_SV;                     /* SV set = LED off */
    else
        cfg |= BIT_LED2_SV;
    rtw_write32(u, REG_LED_CFG, cfg);
    u->ru_LedOn = on;
}

static ULONG led_packets(struct RtwUnit *u)
{
    return u->ru_Stats.PacketsReceived + u->ru_Stats.PacketsSent;
}

/* Main loop: TRUE while the LED needs the 25 ms tick (data since the last
   tick, or still blinking). */
BOOL rtw_led_active(struct RtwUnit *u)
{
    return u->ru_LedBlinking || led_packets(u) != u->ru_LedPkts;
}

/* Every 25 ms tick while rtw_led_active(). Half period from the packet rate
   of the last ~200 ms, as rtw88's rtw_tpt_blink table by throughput
   (one packet taken as ~1 KB): 334 ms idle down to 50 ms at 300 KB/s. */
void rtw_led_tick(struct RtwUnit *u)
{
    static const UWORD rate[]  = { 300, 200, 100, 70, 50, 20, 10, 5, 1, 0 };
    static const UBYTE ticks[] = {   2,   3,   4,  5,  6,  7,  8, 9, 10, 13 };
    ULONG p = led_packets(u), n = p - u->ru_LedPkts, i, per_s;

    u->ru_LedPkts = p;
    u->ru_LedWin = u->ru_LedWin - (u->ru_LedWin >> 3) + n;  /* ~8 ticks = 200 ms */
    if(n)
        u->ru_LedIdle = 0;
    else if(++u->ru_LedIdle >= LED_IDLE_TICKS)
    {
        u->ru_LedBlinking = FALSE;
        u->ru_LedWin = 0;
        if(!u->ru_LedOn)
            rtw_led_set(u, TRUE);
        return;
    }
    u->ru_LedBlinking = TRUE;
    if(u->ru_LedCount && --u->ru_LedCount)
        return;
    per_s = u->ru_LedWin * 5;                    /* packets in ~200 ms -> per second */
    for(i = 0; per_s < rate[i]; i++)
        ;
    u->ru_LedCount = ticks[i];
    rtw_led_set(u, !u->ru_LedOn);
}
