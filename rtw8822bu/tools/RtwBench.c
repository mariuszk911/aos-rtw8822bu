/*
 * RtwBench - throughput / latency harness for the wireless SANA-II device
 * without a TCP/IP stack. Talks UDP to tools/bench_server.py running on a
 * PC in the same subnet, directly through the device (CMD_WRITE / CMD_READ).
 * Works on the existing association (it never joins or leaves) and is
 * nice to the rest of the system: it sleeps in Wait(), never busy-polls,
 * and runs at priority -1.
 *
 * Template: PEER/A,FROM/K,MODE/K,SECS/K/N,SIZE/K/N,RATE/K/N,PORT/K/N,COUNT/K/N,DEVICE/K,UNIT/K/N,DEPTH/K/N,PRI/K/N
 *   RtwBench 192.168.1.10 FROM 192.168.1.50            all three tests
 *   ... MODE UP DEPTH 8 PRI 10   upload with 8 writes in flight from a priority 10 task
 *                           (Roadshow's sana2 pump runs at 10, above the driver's 5); default PRI is -1
 *   RtwBench 192.168.1.10 FROM ... MODE UP SECS 10 SIZE 1400   upload blast
 *   RtwBench 192.168.1.10 FROM ... MODE DOWN SECS 10 RATE 20000 download at 20 Mbit/s
 *   RtwBench 192.168.1.10 FROM ... MODE ECHO COUNT 100    round-trip times
 * RATE is in kbit/s (download). The stack must not use the interface.
 *
 * Datagram header (big endian): "RTWB", cmd, 3 x 0, seq(4), aux(4), payload.
 *   D data, E end, R result (pkts, bytes, usec, maxseq), W download request
 *   (aux = size, +16 rate kbit/s, +20 seconds), P ping, Q pong.
 */
#include <exec/exec.h>
#include <dos/dos.h>
#include <devices/sana2.h>
#include <devices/sana2wireless.h>
#include "rtw8822bu.h"
#include <utility/tagitem.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <devices/timer.h>
#include <proto/timer.h>
#include <string.h>

struct Device *TimerBase;

const char version[] __attribute__((used)) = "$VER: RtwBench 0.9.0 (29.12.2026)";

#define NRX    32
#define BUFSZ  1600
#define HDR    16
#define IPUDP  28

static UBYTE rxbufs[NRX][BUFSZ];
static UBYTE arpbuf[64];
static UBYTE txbuf[BUFSZ];
#define MAXDEPTH 16
static UBYTE txbufs[MAXDEPTH][BUFSZ];
static struct MsgPort *txport;
static struct IOSana2Req *txio[MAXDEPTH];
static BOOL txpend[MAXDEPTH];
static ULONG depth = 1;

static struct MsgPort *rport, *tport;
static struct timerequest *treq;
static struct IOSana2Req *wio, *rxio[NRX], *aio;
static UBYTE mymac[6], peermac[6], myip[4], peerip[4];
static UWORD port = 5201;

/* per-run results filled by the receive handler */
static ULONG rx_pkts, rx_bytes, rx_lost, rx_reorder, rx_expect, rx_first_us, rx_last_us;
static BOOL rx_end, rx_res;
static ULONG res_pkts, res_bytes, res_usec, res_maxseq;
static ULONG pong_seq, pong_us;
static BOOL got_pong;
static ULONG arp_answered;

static ULONG now_us(void)
{
    struct timeval tv;
    GetSysTime(&tv);
    return tv.tv_secs * 1000000UL + tv.tv_micro;
}

static BOOL copy_to_buff(register APTR to __asm("a0"), register APTR from __asm("a1"),
                         register ULONG n __asm("d0"))
{
    CopyMem(from, to, n > BUFSZ ? BUFSZ : n);
    return TRUE;
}

static BOOL copy_from_buff(register APTR to __asm("a0"), register APTR from __asm("a1"),
                           register ULONG n __asm("d0"))
{
    CopyMem(from, to, n);
    return TRUE;
}

static ULONG tag_data(struct TagItem *t, Tag tag, ULONG def)
{
    for(; t && t->ti_Tag != TAG_END; t++)
        if(t->ti_Tag == tag)
            return t->ti_Data;
    return def;
}

static BOOL is_word(const char *s, const char *w)
{
    for(; *s && *w; s++, w++)
        if((*s >= 'a' && *s <= 'z' ? *s - 32 : *s) != *w)
            return FALSE;
    return !*s && !*w;
}

static BOOL parse_ip(const char *s, UBYTE *ip)
{
    ULONG i, v;

    for(i = 0; i < 4; i++)
    {
        if(*s < '0' || *s > '9')
            return FALSE;
        for(v = 0; *s >= '0' && *s <= '9'; s++)
            v = v * 10 + (*s - '0');
        if(v > 255)
            return FALSE;
        ip[i] = v;
        if(i < 3 && *s++ != '.')
            return FALSE;
    }
    return *s == 0;
}

static UWORD ip_csum(const UBYTE *p, ULONG n)
{
    ULONG sum = 0;
    for(; n > 1; n -= 2, p += 2)
        sum += ((UWORD) p[0] << 8) | p[1];
    while(sum >> 16)
        sum = (sum & 0xffff) + (sum >> 16);
    return (UWORD) ~sum;
}

static void put32(UBYTE *p, ULONG v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static ULONG get32(const UBYTE *p) { return ((ULONG) p[0] << 24) | ((ULONG) p[1] << 16) | ((ULONG) p[2] << 8) | p[3]; }

/* ---------------------------------------------------------------- */
/* Sending                                                           */

static void build_headers(ULONG paylen)
{
    UBYTE *ip = txbuf, *udp = txbuf + 20;
    ULONG len = IPUDP + paylen;
    UWORD c;

    memset(txbuf, 0, IPUDP);
    ip[0] = 0x45; ip[2] = len >> 8; ip[3] = len;
    ip[4] = 0x52; ip[5] = 0x54; ip[8] = 64; ip[9] = 17;
    CopyMem(myip, ip + 12, 4);
    CopyMem(peerip, ip + 16, 4);
    c = ip_csum(ip, 20); ip[10] = c >> 8; ip[11] = c;
    udp[0] = port >> 8; udp[1] = port; udp[2] = port >> 8; udp[3] = port;
    udp[4] = (len - 20) >> 8; udp[5] = len - 20;          /* UDP checksum 0 = none */
}

static BOOL send_frame(UWORD type, const UBYTE *dst, ULONG len)
{
    wio->ios2_Req.io_Command = CMD_WRITE;
    wio->ios2_Req.io_Flags = 0;
    wio->ios2_PacketType = type;
    CopyMem((APTR) dst, wio->ios2_DstAddr, 6);
    wio->ios2_Data = txbuf;
    wio->ios2_DataLength = len;
    return !DoIO((struct IORequest *) wio);
}

/* header of a datagram with 'paylen' bytes in total after the UDP header */
static void dgram(UBYTE cmd, ULONG seq, ULONG aux, ULONG paylen)
{
    UBYTE *p = txbuf + IPUDP;

    build_headers(paylen);
    memset(p, 0, HDR);
    p[0] = 'R'; p[1] = 'T'; p[2] = 'W'; p[3] = 'B'; p[4] = cmd;
    put32(p + 8, seq);
    put32(p + 12, aux);
}

static BOOL send_dgram(ULONG paylen)
{
    return send_frame(0x0800, peermac, IPUDP + paylen);
}

static void send_arp(UBYTE op, const UBYTE *tmac, const UBYTE *tip, const UBYTE *dst)
{
    UBYTE *a = txbuf;

    memset(a, 0, 28);
    a[1] = 1; a[2] = 0x08; a[4] = 6; a[5] = 4; a[7] = op;
    CopyMem(mymac, a + 8, 6);
    CopyMem(myip, a + 14, 4);
    CopyMem((APTR) tmac, a + 18, 6);
    CopyMem((APTR) tip, a + 24, 4);
    if(dst)
    {
        send_frame(0x0806, dst, 28);
    } else {
        wio->ios2_Req.io_Command = S2_BROADCAST;
        wio->ios2_Req.io_Flags = 0;
        wio->ios2_PacketType = 0x0806;
        wio->ios2_Data = txbuf;
        wio->ios2_DataLength = 28;
        DoIO((struct IORequest *) wio);
    }
}

/* ---------------------------------------------------------------- */
/* Receiving: reads stay queued; the event loop below dispatches     */

static void post_read(struct IOSana2Req *io, UWORD type, UBYTE *buf)
{
    io->ios2_Req.io_Command = CMD_READ;
    io->ios2_Req.io_Flags = 0;
    io->ios2_PacketType = type;
    io->ios2_Data = buf;
    SendIO((struct IORequest *) io);
}

static void handle_udp(const UBYTE *f, ULONG len)
{
    const UBYTE *p = f + IPUDP;
    ULONG plen, seq;

    if(len < IPUDP + HDR || f[9] != 17 || memcmp(f + 12, peerip, 4) || ((f[22] << 8) | f[23]) != port ||
       memcmp(p, "RTWB", 4))
        return;
    plen = len - IPUDP;
    seq = get32(p + 8);
    switch(p[4])
    {
        case 'D':
            if(!rx_pkts)
                rx_first_us = now_us();
            rx_last_us = now_us();
            rx_pkts++;
            rx_bytes += plen;
            if(seq > rx_expect)
                rx_lost += seq - rx_expect;
            else if(seq < rx_expect)
            {
                rx_reorder++;
                break;
            }
            rx_expect = seq + 1;
            break;
        case 'E':
            rx_end = TRUE;
            break;
        case 'R':
            res_pkts = get32(p + 8);
            res_bytes = get32(p + 12);
            res_usec = get32(p + 16);
            res_maxseq = get32(p + 20);
            rx_res = TRUE;
            break;
        case 'Q':
            pong_seq = seq;
            pong_us = now_us();
            got_pong = TRUE;
            break;
    }
}

static void handle_arp(const UBYTE *a)
{
    if(a[7] == 2 && !memcmp(a + 14, peerip, 4))     /* the peer's reply: learn its MAC */
        CopyMem((APTR) (a + 8), peermac, 6);
    if(a[7] == 1 && !memcmp(a + 24, myip, 4))      /* who has us: answer */
    {
        send_arp(2, a + 8, a + 14, a + 8);
        arp_answered++;
    }
}

static void drain(void)
{
    struct Message *m;

    while((m = GetMsg(rport)))
    {
        struct IOSana2Req *io = (struct IOSana2Req *) m;
        UWORD i;

        if(io == aio)
        {
            if(!io->ios2_Req.io_Error)
                handle_arp(arpbuf);
            post_read(aio, 0x0806, arpbuf);
            continue;
        }
        for(i = 0; i < NRX && rxio[i] != io; i++)
            ;
        if(i == NRX)
            continue;
        if(!io->ios2_Req.io_Error)
            handle_udp(rxbufs[i], io->ios2_DataLength);
        post_read(io, 0x0800, rxbufs[i]);
    }
}

/* Sleep up to 'ms' (0 = just service the queue) or until *flag is set;
   dispatches received frames while waiting. Returns FALSE on Ctrl-C. */
static BOOL pump(ULONG ms, volatile BOOL *flag)
{
    ULONG sigs, mask = (1UL << rport->mp_SigBit) | (1UL << tport->mp_SigBit) | SIGBREAKF_CTRL_C;

    drain();
    if(!ms)
        return !(SetSignal(0, 0) & SIGBREAKF_CTRL_C);
    treq->tr_node.io_Command = TR_ADDREQUEST;
    treq->tr_time.tv_secs = ms / 1000;
    treq->tr_time.tv_micro = (ms % 1000) * 1000;
    SendIO((struct IORequest *) treq);
    for(;;)
    {
        if(flag && *flag)
            break;
        if(CheckIO((struct IORequest *) treq))
            break;
        sigs = Wait(mask);
        drain();
        if(sigs & SIGBREAKF_CTRL_C)
        {
            AbortIO((struct IORequest *) treq);
            WaitIO((struct IORequest *) treq);
            return FALSE;
        }
    }
    if(!CheckIO((struct IORequest *) treq))
        AbortIO((struct IORequest *) treq);
    WaitIO((struct IORequest *) treq);
    return TRUE;
}

/* ---------------------------------------------------------------- */
/* Tests                                                             */

static ULONG kbps(ULONG bytes, ULONG us)
{
    return us ? (bytes * 8) / (us / 1000 ? us / 1000 : 1) : 0;
}

static void show_rate(const char *what, ULONG k)
{
    Printf("%s%ld.%03ld Mbit/s (%ld KB/s)\n", what, k / 1000, k % 1000, k / 8);
}

static void test_echo(ULONG count, ULONG size)
{
    ULONG i, got = 0, rtt, min = ~0UL, max = 0, sum = 0, t0, paylen = HDR + (size > HDR ? size - HDR : 0);

    if(paylen > 1400)
        paylen = 1400;
    PutStr("-- echo --\n");
    for(i = 0; i < count; i++)
    {
        got_pong = FALSE;
        dgram('P', i, 0, paylen);
        t0 = now_us();
        if(!send_dgram(paylen))
            continue;
        pump(400, &got_pong);
        if(got_pong && pong_seq == i)
        {
            rtt = pong_us - t0;
            got++;
            sum += rtt;
            if(rtt < min) min = rtt;
            if(rtt > max) max = rtt;
        }
    }
    Printf("echo: %ld sent (%ld bytes), %ld answered", count, paylen, got);
    if(got)
        Printf(", RTT min %ld.%03ld avg %ld.%03ld max %ld.%03ld ms", min / 1000, min % 1000,
               (sum / got) / 1000, (sum / got) % 1000, max / 1000, max % 1000);
    PutStr("\n");
}

static void test_up(ULONG secs, ULONG size)
{
    ULONG sent = 0, t0, t1, i, paylen = size > HDR ? size : HDR;

    if(paylen > 1400)
        paylen = 1400;
    PutStr("-- upload --\n");
    dgram('D', 0, 0x5000 + secs, paylen);
    memset(txbuf + IPUDP + HDR, 0x55, paylen - HDR);
    t0 = now_us();
    if(depth <= 1)
    {
        while(now_us() - t0 < secs * 1000000UL)
        {
            put32(txbuf + IPUDP + 8, sent);
            if(!send_dgram(paylen))
                break;
            sent++;
            if(!(sent & 15) && !pump(0, NULL))
                break;
        }
    } else {
        /* several writes in flight, as a stack that pipelines would do */
        ULONG k = 0;

        for(i = 0; i < depth; i++)
            CopyMem(txbuf, txbufs[i], IPUDP + paylen);
        while(now_us() - t0 < secs * 1000000UL)
        {
            struct IOSana2Req *w = txio[k];

            if(txpend[k])
            {
                WaitIO((struct IORequest *) w);
                txpend[k] = FALSE;
            }
            put32(txbufs[k] + IPUDP + 8, sent);
            w->ios2_Req.io_Command = CMD_WRITE;
            w->ios2_Req.io_Flags = 0;
            w->ios2_PacketType = 0x0800;
            CopyMem(peermac, w->ios2_DstAddr, 6);
            w->ios2_Data = txbufs[k];
            w->ios2_DataLength = IPUDP + paylen;
            SendIO((struct IORequest *) w);
            txpend[k] = TRUE;
            sent++;
            k = (k + 1) % depth;
            if(!(sent & 15) && !pump(0, NULL))
                break;
        }
        for(i = 0; i < depth; i++)
            if(txpend[i])
            {
                WaitIO((struct IORequest *) txio[i]);
                txpend[i] = FALSE;
            }
    }
    t1 = now_us();
    rx_res = FALSE;
    for(i = 0; i < 6 && !rx_res; i++)
    {
        dgram('E', sent, 0, HDR);
        send_dgram(HDR);
        pump(500, &rx_res);
    }
    Printf("sent %ld datagrams of %ld bytes in %ld ms\n", sent, paylen, (t1 - t0) / 1000);
    show_rate("Amiga offered: ", kbps(sent * (paylen + 28), t1 - t0));
    if(rx_res)
    {
        Printf("PC received %ld of %ld (%ld lost)\n", res_pkts, sent, sent > res_pkts ? sent - res_pkts : 0);
        show_rate("upload goodput: ", kbps(res_bytes, res_usec));
    } else {
        PutStr("no result from the PC (server running? firewall? AP client isolation?)\n");
    }
}

static void test_down(ULONG secs, ULONG size, ULONG rate)
{
    ULONG i, wait_ms, paylen = size > HDR ? size : HDR;
    struct Sana2DeviceStats st0, st1;

    if(paylen > 1400)
        paylen = 1400;
    PutStr("-- download --\n");
    rx_pkts = rx_bytes = rx_lost = rx_reorder = rx_expect = 0;
    rx_end = FALSE;
    memset(&st0, 0, sizeof(st0));
    wio->ios2_Req.io_Command = S2_GETGLOBALSTATS;
    wio->ios2_StatData = &st0;
    DoIO((struct IORequest *) wio);

    for(i = 0; i < 4 && !rx_pkts; i++)
    {
        dgram('W', 0, paylen, HDR + 8);
        put32(txbuf + IPUDP + 16, rate);
        put32(txbuf + IPUDP + 20, secs);
        send_dgram(HDR + 8);
        pump(i ? 1000 : 600, NULL);
    }
    wait_ms = (secs + 3) * 1000;
    pump(wait_ms, &rx_end);
    pump(200, NULL);
    memset(&st1, 0, sizeof(st1));
    wio->ios2_Req.io_Command = S2_GETGLOBALSTATS;
    wio->ios2_StatData = &st1;
    DoIO((struct IORequest *) wio);
    Printf("received %ld datagrams (%ld bytes), %ld lost, %ld reordered, request '%ld kbit/s'\n",
           rx_pkts, rx_bytes, rx_lost, rx_reorder, rate);
    if(rx_pkts > 1 && rx_last_us > rx_first_us)
        show_rate("download goodput: ", kbps(rx_bytes, rx_last_us - rx_first_us));
    else
        PutStr("nothing received (server running? firewall? AP client isolation?)\n");
    Printf("driver: %ld frames received during the test, %ld bad, %ld overruns\n",
           st1.PacketsReceived - st0.PacketsReceived, st1.BadData - st0.BadData,
           st1.Overruns - st0.Overruns);
}

int main(void)
{
    struct RDArgs *rda;
    LONG args[12] = { 0 };
    STRPTR devname = "rtw8822bu.device";
    ULONG unit = 0, secs = 8, size = 1400, rate = 20000, count = 50;
    struct TagItem bufman[3];
    struct IOSana2Req *io = NULL;
    BOOL all = TRUE, m_up = FALSE, m_down = FALSE, m_echo = FALSE;
    int rc = RETURN_FAIL;
    UWORD i;

    if(!(rda = ReadArgs("PEER/A,FROM/K,MODE/K,SECS/K/N,SIZE/K/N,RATE/K/N,PORT/K/N,COUNT/K/N,DEVICE/K,UNIT/K/N,DEPTH/K/N,PRI/K/N", args, NULL)))
    {
        PrintFault(IoErr(), "RtwBench");
        return RETURN_FAIL;
    }
    if(!parse_ip((const char *) args[0], peerip) ||
       !parse_ip(args[1] ? (const char *) args[1] : "0.0.0.0", myip) || !args[1])
    {
        PutStr("PEER and FROM must be IPv4 addresses (FROM is our address)\n");
        FreeArgs(rda);
        return RETURN_ERROR;
    }
    if(args[2])
    {
        const char *m = (const char *) args[2];

        all = FALSE;
        if(is_word(m, "UP")) m_up = TRUE;
        else if(is_word(m, "DOWN")) m_down = TRUE;
        else if(is_word(m, "ECHO")) m_echo = TRUE;
        else if(is_word(m, "ALL")) all = TRUE;
        else
        {
            PutStr("MODE is UP, DOWN, ECHO or ALL\n");
            FreeArgs(rda);
            return RETURN_ERROR;
        }
    }
    if(args[3]) secs = *(LONG *) args[3];
    if(args[4]) size = *(LONG *) args[4];
    if(args[5]) rate = *(LONG *) args[5];
    if(args[6]) port = *(LONG *) args[6];
    if(args[7]) count = *(LONG *) args[7];
    if(args[8]) devname = (STRPTR) args[8];
    if(args[9]) unit = *(LONG *) args[9];
    if(args[10]) depth = *(LONG *) args[10];
    if(depth < 1) depth = 1;
    if(depth > MAXDEPTH) depth = MAXDEPTH;
    if(secs < 1) secs = 1;
    if(secs > 60) secs = 60;

    SetTaskPri(FindTask(NULL), args[11] ? *(LONG *) args[11] : -1);

    rport = CreateMsgPort();
    tport = CreateMsgPort();
    if(!rport || !tport ||
       !(treq = (struct timerequest *) CreateIORequest(tport, sizeof(*treq))) ||
       OpenDevice("timer.device", UNIT_MICROHZ, (struct IORequest *) treq, 0))
    {
        PutStr("no timer.device\n");
        goto out;
    }
    TimerBase = treq->tr_node.io_Device;

    if(!(io = (struct IOSana2Req *) CreateIORequest(rport, sizeof(*io))))
        goto out;
    bufman[0].ti_Tag = S2_CopyToBuff;   bufman[0].ti_Data = (ULONG) copy_to_buff;
    bufman[1].ti_Tag = S2_CopyFromBuff; bufman[1].ti_Data = (ULONG) copy_from_buff;
    bufman[2].ti_Tag = TAG_END;
    io->ios2_BufferManagement = bufman;
    if(OpenDevice(devname, unit, (struct IORequest *) io, 0))
    {
        Printf("Cannot open %s unit %ld (error %ld)\n", devname, unit, (LONG) io->ios2_Req.io_Error);
        DeleteIORequest((struct IORequest *) io);
        io = NULL;
        goto out;
    }
    wio = io;

    /* associated? (the built-in manager joins at start-up; we never rejoin) */
    {
        APTR pool = CreatePool(MEMF_PUBLIC | MEMF_CLEAR, 2048, 2048);
        BOOL assoc = FALSE;

        if(pool)
        {
            wio->ios2_Req.io_Command = S2_GETNETWORKINFO;
            wio->ios2_Data = pool;
            wio->ios2_StatData = NULL;
            const UBYTE *b;

            if(!DoIO((struct IORequest *) wio) && wio->ios2_StatData &&
               (b = (const UBYTE *) tag_data(wio->ios2_StatData, S2INFO_BSSID, 0)) &&
               (b[0] | b[1] | b[2] | b[3] | b[4] | b[5]))   /* all zero: not associated */
            {
                struct TagItem *t = wio->ios2_StatData;
                Printf("Link: '%s', channel %ld\n", (STRPTR) tag_data(t, S2INFO_SSID, (ULONG) ""),
                       tag_data(t, S2INFO_Channel, 0));
                assoc = TRUE;
            }
            DeletePool(pool);
        }
        if(!assoc)
        {
            PutStr("Not associated; join first (RtwJoin SSID) or wait for the auto-connect.\n");
            goto out;
        }
    }

    wio->ios2_Req.io_Command = S2_GETSTATIONADDRESS;
    wio->ios2_Req.io_Flags = 0;
    DoIO((struct IORequest *) wio);
    CopyMem(wio->ios2_SrcAddr, mymac, 6);
    CopyMem(mymac, wio->ios2_SrcAddr, 6);
    wio->ios2_Req.io_Command = S2_CONFIGINTERFACE;      /* no-op when configured */
    DoIO((struct IORequest *) wio);
    wio->ios2_Req.io_Command = S2_ONLINE;
    DoIO((struct IORequest *) wio);

    if(depth > 1)
    {
        if(!(txport = CreateMsgPort()))
            goto out;
        for(i = 0; i < depth; i++)
        {
            if(!(txio[i] = (struct IOSana2Req *) CreateIORequest(txport, sizeof(*io))))
                goto out;
            CopyMem(wio, txio[i], sizeof(*io));
            txio[i]->ios2_Req.io_Message.mn_ReplyPort = txport;
        }
    }
    for(i = 0; i < NRX; i++)
    {
        if(!(rxio[i] = (struct IOSana2Req *) CreateIORequest(rport, sizeof(*io))))
            goto out;
        CopyMem(wio, rxio[i], sizeof(*io));
        rxio[i]->ios2_Req.io_Message.mn_ReplyPort = rport;
        post_read(rxio[i], 0x0800, rxbufs[i]);
    }
    if(!(aio = (struct IOSana2Req *) CreateIORequest(rport, sizeof(*io))))
        goto out;
    CopyMem(wio, aio, sizeof(*io));
    aio->ios2_Req.io_Message.mn_ReplyPort = rport;
    post_read(aio, 0x0806, arpbuf);

    /* the peer's MAC: ARP reply arrives through the ARP read (handle_arp
       only answers requests, so learn from replies here) */
    {
        UBYTE zero[6] = { 0 };
        BOOL got = FALSE;

        for(i = 0; i < 6 && !got; i++)
        {
            send_arp(1, zero, peerip, NULL);
            pump(500, NULL);
            got = (peermac[0] | peermac[1] | peermac[2] | peermac[3] | peermac[4] | peermac[5]) != 0;
        }
        if(!got)
        {
            PutStr("No ARP reply from the peer (right address? AP client isolation?).\n");
            goto out;
        }
        send_arp(2, peermac, peerip, peermac);          /* so the PC learns us at once */
    }
    rc = RETURN_OK;
    Printf("Peer %ld.%ld.%ld.%ld port %ld, %ld s per test\n", (ULONG) peerip[0], (ULONG) peerip[1],
           (ULONG) peerip[2], (ULONG) peerip[3], (ULONG) port, secs);
    if(all || m_echo)
        test_echo(count, size);
    if(all || m_up)
        test_up(secs, size);
    if(all || m_down)
        test_down(secs, size, rate);
    if(arp_answered)
        Printf("(%ld ARP requests answered)\n", arp_answered);

out:
    if(aio)
    {
        AbortIO((struct IORequest *) aio);
        WaitIO((struct IORequest *) aio);
        DeleteIORequest((struct IORequest *) aio);
    }
    for(i = 0; i < NRX; i++)
        if(rxio[i])
        {
            AbortIO((struct IORequest *) rxio[i]);
            WaitIO((struct IORequest *) rxio[i]);
            DeleteIORequest((struct IORequest *) rxio[i]);
        }
    for(i = 0; i < MAXDEPTH; i++)
        if(txio[i])
            DeleteIORequest((struct IORequest *) txio[i]);
    if(txport)
        DeleteMsgPort(txport);
    if(wio)
    {
        CloseDevice((struct IORequest *) wio);
        DeleteIORequest((struct IORequest *) wio);
    }
    if(TimerBase)
        CloseDevice((struct IORequest *) treq);
    if(treq)
        DeleteIORequest((struct IORequest *) treq);
    if(tport)
        DeleteMsgPort(tport);
    if(rport)
        DeleteMsgPort(rport);
    FreeArgs(rda);
    return rc;
}
