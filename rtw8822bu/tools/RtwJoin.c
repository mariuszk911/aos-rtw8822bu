/*
 * RtwJoin - join / leave a WiFi network through a SANA-II wireless device
 * and show the link. Uses S2_SETOPTIONS, S2_GETNETWORKINFO,
 * S2_GETSIGNALQUALITY; LISTEN prints received frames (S2_READORPHAN).
 *
 * Template: SSID,BSSID/K,DEVICE/K,UNIT/K/N,LEAVE/S,LISTEN/S,SECS/K/N,DHCP/S,PASS/K,ARP/K,FROM/K,PING/K,COUNT/K/N,SIZE/K/N,SAVE/S,EXTMGR/K,TXRATE/K/N,HTLIMIT/K/N
 *   RtwJoin MyNet            join the open network "MyNet"
 *   RtwJoin MyNet PASS xyz   join a WPA2-PSK (CCMP) network
 *   RtwJoin                  show the current link
 *   RtwJoin LEAVE            disassociate
 *   RtwJoin MyNet PASS xyz SAVE   join, then store it in the USB stack prefs as the
 *                            start-up network (built-in manager on, PMK only)
 *   RtwJoin EXTMGR ON|OFF    set "Use External WirelessManager" in the prefs
 *   RtwJoin TXRATE 6         send data at a fixed descriptor rate (debug):
 *                            0-3 CCK 1/2/5.5/11, 4-11 OFDM 6..54, 12-27 MCS 0-15,
 *                            255 = back to firmware rate adaptation
 *   RtwJoin HTLIMIT 4 MyNet  join without parts of our HT capabilities (debug):
 *                            1 no RX STBC, 2 no short GI, 4 MCS 0-7 only, 8 no HT,
 *                            16 no CCK rates (OFDM only, as Linux), 32 decline the AP's ADDBA
 *                            64 no VHT (HT only on 5 GHz), 128 20 MHz only
 *   RtwJoin LISTEN SECS 10   print frames no one else reads (until Ctrl-C if no SECS)
 *   RtwJoin DHCP             send a DHCPDISCOVER, wait for an offer (TX + RX test)
 *   RtwJoin ARP 10.0.0.1 FROM 10.0.0.9   ARP request, waits for the (unicast) reply
 *   RtwJoin PING 10.0.0.1 FROM 10.0.0.9 COUNT 100 SIZE 1400   echo test, counts duplicates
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

/* microseconds since an arbitrary point (timer.device GetSysTime) */
static ULONG now_us(void)
{
    struct timeval tv;
    GetSysTime(&tv);
    return tv.tv_secs * 1000000UL + tv.tv_micro;
}

const char version[] __attribute__((used)) = "$VER: RtwJoin 0.9.0 (29.12.2026)";

static UBYTE rxbuf[1600];

/* SANA-II buffer management: to = a0, from = a1, n = d0 */
static BOOL copy_to_buff(register APTR to __asm("a0"), register APTR from __asm("a1"),
                         register ULONG n __asm("d0"))
{
    CopyMem(from, to, n > sizeof(rxbuf) ? sizeof(rxbuf) : n);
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

/* case-insensitive compare with an upper-case word (no utility.library) */
static BOOL is_word(const char *s, const char *w)
{
    for(; *s && *w; s++, w++)
        if((*s >= 'a' && *s <= 'z' ? *s - 32 : *s) != *w)
            return FALSE;
    return !*s && !*w;
}

static BOOL parse_mac(const char *s, UBYTE *mac)
{
    UWORD i, v, d;

    for(i = 0; i < 6; i++)
    {
        for(v = 0, d = 0; d < 2; d++, s++)
        {
            char c = *s;
            v <<= 4;
            if(c >= '0' && c <= '9') v |= c - '0';
            else if(c >= 'a' && c <= 'f') v |= c - 'a' + 10;
            else if(c >= 'A' && c <= 'F') v |= c - 'A' + 10;
            else return FALSE;
        }
        mac[i] = v;
        if(i < 5 && *s++ != ':')
            return FALSE;
    }
    return *s == 0;
}

static void print_mac(const UBYTE *b)
{
    Printf("%02lx:%02lx:%02lx:%02lx:%02lx:%02lx",
           (ULONG) b[0], (ULONG) b[1], (ULONG) b[2], (ULONG) b[3], (ULONG) b[4], (ULONG) b[5]);
}

/* S2_GETNETWORKINFO gives an all-zero BSSID while not associated */
static BOOL has_bssid(const UBYTE *b)
{
    return b && (b[0] | b[1] | b[2] | b[3] | b[4] | b[5]);
}

static void show_link(struct IOSana2Req *io)
{
    APTR pool;
    struct Sana2SignalQuality q;

    if(!(pool = CreatePool(MEMF_PUBLIC | MEMF_CLEAR, 2048, 2048)))
        return;
    io->ios2_Req.io_Command = S2_GETNETWORKINFO;
    io->ios2_Data = pool;
    io->ios2_StatData = NULL;
    if(!DoIO((struct IORequest *) io) && io->ios2_StatData &&
       has_bssid((const UBYTE *) tag_data(io->ios2_StatData, S2INFO_BSSID, 0)))
    {
        struct TagItem *t = io->ios2_StatData;

        Printf("Associated with '%s', BSSID ", (STRPTR) tag_data(t, S2INFO_SSID, (ULONG) ""));
        print_mac((const UBYTE *) tag_data(t, S2INFO_BSSID, 0));
        Printf(", channel %ld, AID %ld\n", tag_data(t, S2INFO_Channel, 0), tag_data(t, S2INFO_AssocID, 0));

        io->ios2_Req.io_Command = S2_GETSIGNALQUALITY;
        io->ios2_StatData = &q;
        if(!DoIO((struct IORequest *) io))
            Printf("Signal %ld dBm, noise %ld dBm\n", q.SignalLevel, q.NoiseLevel);
    } else {
        Printf("Not associated (error %ld, wire error %ld)\n",
               (LONG) io->ios2_Req.io_Error, io->ios2_WireError);
    }
    DeletePool(pool);
    {
        struct Sana2DeviceStats st;

        memset(&st, 0, sizeof(st));
        io->ios2_Req.io_Command = S2_GETGLOBALSTATS;
        io->ios2_StatData = &st;
        if(!DoIO((struct IORequest *) io))
            Printf("Received %ld, sent %ld, unclaimed %ld, bad %ld, overruns %ld\n",
                   st.PacketsReceived, st.PacketsSent, st.UnknownTypesReceived,
                   st.BadData, st.Overruns);
    }
}

static void step(const char *what)
{
    PutStr(what);
    Flush(Output());
}

static void listen(struct IOSana2Req *io, struct MsgPort *port, ULONG secs)
{
    ULONG count = 0, ticks = 0;

    /* configure with the factory address; fails with S2WERR_IS_CONFIGURED
       when Roadshow already did it */
    io->ios2_Req.io_Command = S2_GETSTATIONADDRESS;
    io->ios2_Req.io_Flags = 0;
    DoIO((struct IORequest *) io);
    CopyMem(io->ios2_DstAddr, io->ios2_SrcAddr, SANA2_MAX_ADDR_BYTES);
    io->ios2_Req.io_Command = S2_CONFIGINTERFACE;
    io->ios2_Req.io_Flags = 0;
    DoIO((struct IORequest *) io);
    step("configured\n");
    io->ios2_Req.io_Command = S2_ONLINE;
    DoIO((struct IORequest *) io);

    step("Listening, Ctrl-C to stop.\n");
    for(;;)
    {
        BOOL stop = FALSE;

        io->ios2_Req.io_Command = S2_READORPHAN;
        io->ios2_Req.io_Flags = 0;
        io->ios2_Data = rxbuf;
        SendIO((struct IORequest *) io);
        /* poll so SECS can end it without timer.device */
        while(!CheckIO((struct IORequest *) io))
        {
            if((SetSignal(0, SIGBREAKF_CTRL_C) & SIGBREAKF_CTRL_C) ||
               (secs && ticks >= secs * TICKS_PER_SECOND))
            {
                stop = TRUE;
                break;
            }
            Delay(2);
            ticks += 2;
        }
        if(stop)
        {
            step("aborting read\n");
            AbortIO((struct IORequest *) io);
            WaitIO((struct IORequest *) io);
            break;
        }
        WaitIO((struct IORequest *) io);
        if(io->ios2_Req.io_Error)
        {
            Printf("Read failed: error %ld, wire error %ld\n",
                   (LONG) io->ios2_Req.io_Error, io->ios2_WireError);
            break;
        }
        count++;
        print_mac(io->ios2_SrcAddr);
        PutStr(" > ");
        print_mac(io->ios2_DstAddr);
        Printf("  type %04lx  %4ld bytes%s\n", io->ios2_PacketType, io->ios2_DataLength,
               (io->ios2_Req.io_Flags & SANA2IOF_BCAST) ? (STRPTR) "  bcast" :
               (io->ios2_Req.io_Flags & SANA2IOF_MCAST) ? (STRPTR) "  mcast" : (STRPTR) "");
        Flush(Output());
    }
    Printf("%ld frame(s).\n", count);
}

/* DHCPDISCOVER as an IP packet (S2_BROADCAST, type 0x0800); wait for an
   offer with CMD_READ. Exercises TX, RX and buffer management. */
static UBYTE txbuf[1600];

static UWORD ip_csum(const UBYTE *p, ULONG n)
{
    ULONG sum = 0;
    for(; n > 1; n -= 2, p += 2)
        sum += ((UWORD) p[0] << 8) | p[1];
    while(sum >> 16)
        sum = (sum & 0xffff) + (sum >> 16);
    return (UWORD) ~sum;
}

static void dhcp_test(struct IOSana2Req *io, ULONG secs)
{
    UBYTE xid[4];
    struct DateStamp ds;
    UBYTE mac[6], *ip = txbuf, *udp = txbuf + 20, *bp = txbuf + 28, *o;
    ULONG len, ticks = 0, frames = 0;
    UWORD c;
    BOOL got = FALSE;

    io->ios2_Req.io_Command = S2_GETSTATIONADDRESS;
    io->ios2_Req.io_Flags = 0;
    if(DoIO((struct IORequest *) io))
    {
        PutStr("S2_GETSTATIONADDRESS failed\n");
        return;
    }
    CopyMem(io->ios2_SrcAddr, mac, 6);
    /* a new transaction ID each run, or the server may see a retransmission */
    DateStamp(&ds);
    xid[0] = 0x52; xid[1] = ds.ds_Minute; xid[2] = ds.ds_Tick >> 8; xid[3] = ds.ds_Tick;
    /* configure/online in case nothing else did (Roadshow not running) */
    CopyMem(mac, io->ios2_SrcAddr, 6);
    io->ios2_Req.io_Command = S2_CONFIGINTERFACE;
    DoIO((struct IORequest *) io);
    io->ios2_Req.io_Command = S2_ONLINE;
    DoIO((struct IORequest *) io);

    memset(txbuf, 0, sizeof(txbuf));
    bp[0] = 1; bp[1] = 1; bp[2] = 6;                  /* BOOTREQUEST, Ethernet */
    CopyMem((APTR) xid, bp + 4, 4);
    bp[10] = 0x80;                                    /* broadcast flag */
    CopyMem(mac, bp + 28, 6);                         /* chaddr */
    o = bp + 236;
    *o++ = 99; *o++ = 130; *o++ = 83; *o++ = 99;      /* magic cookie */
    *o++ = 53; *o++ = 1; *o++ = 1;                    /* DHCPDISCOVER */
    *o++ = 55; *o++ = 3; *o++ = 1; *o++ = 3; *o++ = 6; /* mask, router, DNS */
    *o++ = 255;
    len = 28 + 300;                                   /* BOOTP minimum 300 */

    ip[0] = 0x45; ip[2] = len >> 8; ip[3] = len;
    ip[4] = 0x12; ip[5] = 0x34; ip[8] = 64; ip[9] = 17;
    ip[16] = ip[17] = ip[18] = ip[19] = 255;          /* 0.0.0.0 -> 255.255.255.255 */
    c = ip_csum(ip, 20); ip[10] = c >> 8; ip[11] = c;
    udp[1] = 68; udp[3] = 67;
    udp[4] = (len - 20) >> 8; udp[5] = len - 20;      /* UDP checksum 0 = none */

    io->ios2_Req.io_Command = S2_BROADCAST;
    io->ios2_Req.io_Flags = 0;
    io->ios2_PacketType = 0x0800;
    io->ios2_Data = txbuf;
    io->ios2_DataLength = len;
    if(DoIO((struct IORequest *) io))
    {
        Printf("Sending DHCPDISCOVER failed: error %ld, wire error %ld\n",
               (LONG) io->ios2_Req.io_Error, io->ios2_WireError);
        return;
    }
    step("DHCPDISCOVER sent, waiting for an offer...\n");

    while(!got && ticks < secs * TICKS_PER_SECOND)
    {
        io->ios2_Req.io_Command = CMD_READ;
        io->ios2_Req.io_Flags = 0;
        io->ios2_PacketType = 0x0800;
        io->ios2_Data = rxbuf;
        SendIO((struct IORequest *) io);
        while(!CheckIO((struct IORequest *) io) && ticks < secs * TICKS_PER_SECOND &&
              !(SetSignal(0, SIGBREAKF_CTRL_C) & SIGBREAKF_CTRL_C))
        {
            Delay(2);
            ticks += 2;
        }
        if(!CheckIO((struct IORequest *) io))
        {
            AbortIO((struct IORequest *) io);
            WaitIO((struct IORequest *) io);
            break;
        }
        WaitIO((struct IORequest *) io);
        if(io->ios2_Req.io_Error)
        {
            Printf("Read failed: error %ld, wire error %ld\n",
                   (LONG) io->ios2_Req.io_Error, io->ios2_WireError);
            break;
        }
        frames++;
        /* UDP to port 68, BOOTREPLY with our xid */
        if(io->ios2_DataLength >= 28 + 240 && rxbuf[9] == 17 &&
           rxbuf[22] == 0 && rxbuf[23] == 68 && rxbuf[28] == 2 &&
           !memcmp(rxbuf + 28 + 4, xid, 4))
        {
            const UBYTE *y = rxbuf + 28 + 16, *sv = rxbuf + 12;
            Printf("DHCPOFFER from %ld.%ld.%ld.%ld: %ld.%ld.%ld.%ld\n",
                   (ULONG) sv[0], (ULONG) sv[1], (ULONG) sv[2], (ULONG) sv[3],
                   (ULONG) y[0], (ULONG) y[1], (ULONG) y[2], (ULONG) y[3]);
            got = TRUE;
        }
    }
    if(!got)
        Printf("No offer (%ld IP frame(s) received).\n", frames);
}

/* ARP request "who has target" from address 'src'; wait for the reply,
   which comes back unicast (pairwise key with WPA2). */
static void arp_test(struct IOSana2Req *io, const UBYTE *src, const UBYTE *target, ULONG secs)
{
    UBYTE mac[6], *a = txbuf;
    ULONG ticks = 0, frames = 0;
    BOOL got = FALSE;

    io->ios2_Req.io_Command = S2_GETSTATIONADDRESS;
    io->ios2_Req.io_Flags = 0;
    DoIO((struct IORequest *) io);
    CopyMem(io->ios2_SrcAddr, mac, 6);

    memset(txbuf, 0, 28);
    a[1] = 1; a[2] = 0x08; a[4] = 6; a[5] = 4; a[7] = 1;   /* Ethernet/IPv4, request */
    CopyMem(mac, a + 8, 6);
    CopyMem((APTR) src, a + 14, 4);
    CopyMem((APTR) target, a + 24, 4);

    io->ios2_Req.io_Command = S2_BROADCAST;
    io->ios2_Req.io_Flags = 0;
    io->ios2_PacketType = 0x0806;
    io->ios2_Data = txbuf;
    io->ios2_DataLength = 28;
    if(DoIO((struct IORequest *) io))
    {
        Printf("Sending ARP failed: error %ld, wire error %ld\n",
               (LONG) io->ios2_Req.io_Error, io->ios2_WireError);
        return;
    }
    step("ARP request sent, waiting for the reply...\n");
    while(!got && ticks < secs * TICKS_PER_SECOND)
    {
        io->ios2_Req.io_Command = CMD_READ;
        io->ios2_Req.io_Flags = 0;
        io->ios2_PacketType = 0x0806;
        io->ios2_Data = rxbuf;
        SendIO((struct IORequest *) io);
        while(!CheckIO((struct IORequest *) io) && ticks < secs * TICKS_PER_SECOND)
        {
            Delay(2);
            ticks += 2;
        }
        if(!CheckIO((struct IORequest *) io))
        {
            AbortIO((struct IORequest *) io);
            WaitIO((struct IORequest *) io);
            break;
        }
        WaitIO((struct IORequest *) io);
        if(io->ios2_Req.io_Error)
            break;
        frames++;
        if(rxbuf[7] == 2 && !memcmp(rxbuf + 14, target, 4))
        {
            PutStr("ARP reply: ");
            print_mac(rxbuf + 8);
            Printf(" is %ld.%ld.%ld.%ld%s\n", (ULONG) target[0], (ULONG) target[1],
                   (ULONG) target[2], (ULONG) target[3],
                   (io->ios2_Req.io_Flags & SANA2IOF_BCAST) ? (STRPTR) " (broadcast)" : (STRPTR) " (unicast)");
            got = TRUE;
        }
    }
    if(!got)
        Printf("No ARP reply (%ld ARP frame(s) received).\n", frames);
}

/* Resolve target's MAC with ARP (quietly); FALSE if no reply */
static BOOL arp_resolve(struct IOSana2Req *io, const UBYTE *src, const UBYTE *target, UBYTE *out)
{
    UBYTE mac[6], *a = txbuf;
    ULONG ticks = 0;

    io->ios2_Req.io_Command = S2_GETSTATIONADDRESS;
    io->ios2_Req.io_Flags = 0;
    DoIO((struct IORequest *) io);
    CopyMem(io->ios2_SrcAddr, mac, 6);
    memset(txbuf, 0, 28);
    a[1] = 1; a[2] = 0x08; a[4] = 6; a[5] = 4; a[7] = 1;
    CopyMem(mac, a + 8, 6);
    CopyMem((APTR) src, a + 14, 4);
    CopyMem((APTR) target, a + 24, 4);
    io->ios2_Req.io_Command = S2_BROADCAST;
    io->ios2_PacketType = 0x0806;
    io->ios2_Data = txbuf;
    io->ios2_DataLength = 28;
    if(DoIO((struct IORequest *) io))
        return FALSE;
    while(ticks < 3 * TICKS_PER_SECOND)
    {
        io->ios2_Req.io_Command = CMD_READ;
        io->ios2_Req.io_Flags = 0;
        io->ios2_PacketType = 0x0806;
        io->ios2_Data = rxbuf;
        SendIO((struct IORequest *) io);
        while(!CheckIO((struct IORequest *) io) && ticks < 3 * TICKS_PER_SECOND)
        {
            Delay(1);
            ticks++;
        }
        if(!CheckIO((struct IORequest *) io))
        {
            AbortIO((struct IORequest *) io);
            WaitIO((struct IORequest *) io);
            return FALSE;
        }
        WaitIO((struct IORequest *) io);
        if(!io->ios2_Req.io_Error && rxbuf[7] == 2 && !memcmp(rxbuf + 14, target, 4))
        {
            CopyMem(rxbuf + 8, out, 6);
            return TRUE;
        }
    }
    return FALSE;
}

/* ICMP echo through the driver (no TCP/IP stack): counts replies and
   duplicates per sequence number */
/* ARP reply "src is at our MAC" to the target: we have no IP stack on this
   interface, so this keeps the target's ARP entry for us alive */
static void arp_announce(struct IOSana2Req *io, const UBYTE *src, const UBYTE *target,
                         const UBYTE *tmac)
{
    static UBYTE a[28];

    io->ios2_Req.io_Command = S2_GETSTATIONADDRESS;
    io->ios2_Req.io_Flags = 0;
    DoIO((struct IORequest *) io);
    memset(a, 0, sizeof(a));
    a[1] = 1; a[2] = 0x08; a[4] = 6; a[5] = 4; a[7] = 2;
    CopyMem(io->ios2_SrcAddr, a + 8, 6);
    CopyMem((APTR) src, a + 14, 4);
    CopyMem((APTR) tmac, a + 18, 6);
    CopyMem((APTR) target, a + 24, 4);
    io->ios2_Req.io_Command = CMD_WRITE;
    io->ios2_PacketType = 0x0806;
    CopyMem((APTR) tmac, io->ios2_DstAddr, 6);
    io->ios2_Data = a;
    io->ios2_DataLength = 28;
    DoIO((struct IORequest *) io);
}

static void post_read(struct IOSana2Req *rio)
{
    rio->ios2_Req.io_Command = CMD_READ;
    rio->ios2_Req.io_Flags = 0;
    rio->ios2_PacketType = 0x0800;
    rio->ios2_Data = rxbuf;
    SendIO((struct IORequest *) rio);
}

static UBYTE arpbuf[64];
static ULONG arp_answered;

static void post_arp_read(struct IOSana2Req *aio)
{
    aio->ios2_Req.io_Command = CMD_READ;
    aio->ios2_Req.io_Flags = 0;
    aio->ios2_PacketType = 0x0806;
    aio->ios2_Data = arpbuf;
    SendIO((struct IORequest *) aio);
}

/* answer ARP requests for src (we are the only "IP stack" here) */
static void arp_check(struct IOSana2Req *io, struct IOSana2Req *aio, const UBYTE *src)
{
    if(!CheckIO((struct IORequest *) aio))
        return;
    WaitIO((struct IORequest *) aio);
    if(!aio->ios2_Req.io_Error && arpbuf[7] == 1 && !memcmp(arpbuf + 24, src, 4))
    {
        UBYTE ip[4], mac[6];

        CopyMem(arpbuf + 14, ip, 4);
        CopyMem(arpbuf + 8, mac, 6);
        arp_announce(io, src, ip, mac);
        arp_answered++;
    }
    post_arp_read(aio);
}

static void ping_test(struct IOSana2Req *io, const UBYTE *src, const UBYTE *target,
                      ULONG count, ULONG size)
{
    UBYTE mac[6], replies[250];
    UBYTE *ip = txbuf, *ic = txbuf + 20;
    struct MsgPort *rport;
    struct IOSana2Req *rio, *aio;
    ULONG i, j, got = 0, dups = 0, len;
    ULONG t0, rtt, rtt_min = ~0UL, rtt_max = 0, rtt_sum = 0, rtt_n = 0;
    struct timerequest *treq = NULL;
    struct MsgPort *tport = NULL;
    UWORD c;

    memset(replies, 0, sizeof(replies));
    if(count > 250)
        count = 250;
    if(size < 8 || size > 1472)
        size = 56;
    len = 20 + 8 + size;
    if(!arp_resolve(io, src, target, mac))
    {
        PutStr("No ARP reply from the target.\n");
        return;
    }
    /* round-trip times: timer.device for GetSysTime() */
    if((tport = CreateMsgPort()) &&
       (treq = (struct timerequest *) CreateIORequest(tport, sizeof(*treq))) &&
       !OpenDevice("timer.device", UNIT_MICROHZ, (struct IORequest *) treq, 0))
        TimerBase = treq->tr_node.io_Device;
    if(!TimerBase || !(rport = CreateMsgPort()))
        goto out;
    if(!(rio = (struct IOSana2Req *) CreateIORequest(rport, sizeof(*rio))))
    {
        DeleteMsgPort(rport);
        goto out;
    }
    CopyMem(io, rio, sizeof(*rio));
    rio->ios2_Req.io_Message.mn_ReplyPort = rport;
    if(!(aio = (struct IOSana2Req *) CreateIORequest(rport, sizeof(*aio))))
    {
        DeleteIORequest((struct IORequest *) rio);
        DeleteMsgPort(rport);
        goto out;
    }
    CopyMem(io, aio, sizeof(*aio));
    aio->ios2_Req.io_Message.mn_ReplyPort = rport;
    post_read(rio);
    post_arp_read(aio);
    memset(replies, 0, sizeof(replies));
    for(i = 0; i < count && !(SetSignal(0, 0) & SIGBREAKF_CTRL_C); i++)
    {
        arp_announce(io, src, target, mac);
        memset(txbuf, 0, len);
        ip[0] = 0x45; ip[2] = len >> 8; ip[3] = len; ip[4] = 0x52; ip[5] = i;
        ip[8] = 64; ip[9] = 1;
        CopyMem((APTR) src, ip + 12, 4);
        CopyMem((APTR) target, ip + 16, 4);
        c = ip_csum(ip, 20); ip[10] = c >> 8; ip[11] = c;
        ic[0] = 8; ic[4] = 0x52; ic[5] = 0x54; ic[7] = i;    /* echo, id 0x5254, seq i */
        for(j = 8; j < 8 + size; j++)
            ic[j] = j;
        c = ip_csum(ic, 8 + size); ic[2] = c >> 8; ic[3] = c;

        io->ios2_Req.io_Command = CMD_WRITE;
        io->ios2_Req.io_Flags = 0;
        io->ios2_PacketType = 0x0800;
        CopyMem(mac, io->ios2_DstAddr, 6);
        io->ios2_Data = txbuf;
        io->ios2_DataLength = len;
        t0 = now_us();
        if(DoIO((struct IORequest *) io))
        {
            Printf("Send %ld failed: error %ld\n", i, (LONG) io->ios2_Req.io_Error);
            continue;
        }
        /* collect replies for 300 ms; the read stays queued all the time.
           Busy-polls so the round trip is measured to the microsecond
           (the driver's task has a higher priority and is not starved) */
        while(now_us() - t0 < 300000)
        {
            arp_check(io, aio, src);
            if(!CheckIO((struct IORequest *) rio))
                continue;
            WaitIO((struct IORequest *) rio);
            if(!rio->ios2_Req.io_Error && rxbuf[9] == 1 && rxbuf[20] == 0 &&
               rxbuf[24] == 0x52 && rxbuf[25] == 0x54 && rxbuf[27] < count)
            {
                if(replies[rxbuf[27]]++)
                    dups++;
                else
                {
                    got++;
                    if(rxbuf[27] == (UBYTE) i)
                    {
                        rtt = now_us() - t0;
                        rtt_sum += rtt;
                        rtt_n++;
                        if(rtt < rtt_min) rtt_min = rtt;
                        if(rtt > rtt_max) rtt_max = rtt;
                    }
                }
            }
            post_read(rio);
        }
    }
    /* late replies */
    Delay(TICKS_PER_SECOND);
    while(CheckIO((struct IORequest *) rio))
    {
        WaitIO((struct IORequest *) rio);
        if(!rio->ios2_Req.io_Error && rxbuf[9] == 1 && rxbuf[20] == 0 &&
           rxbuf[24] == 0x52 && rxbuf[25] == 0x54 && rxbuf[27] < count)
        {
            if(replies[rxbuf[27]]++)
                dups++;
            else
                got++;
        }
        post_read(rio);
        Delay(TICKS_PER_SECOND / 5);
    }
    AbortIO((struct IORequest *) rio);
    WaitIO((struct IORequest *) rio);
    AbortIO((struct IORequest *) aio);
    WaitIO((struct IORequest *) aio);
    DeleteIORequest((struct IORequest *) aio);
    DeleteIORequest((struct IORequest *) rio);
    DeleteMsgPort(rport);
    count = i;
    Printf("PING: %ld sent (%ld bytes), %ld answered, %ld duplicate replies, %ld ARP requests answered\n",
           count, size, got, dups, arp_answered);
    if(rtt_n)
        Printf("RTT (send -> reply read): min %ld.%03ld ms, avg %ld.%03ld ms, max %ld.%03ld ms\n",
               rtt_min / 1000, rtt_min % 1000, (rtt_sum / rtt_n) / 1000, (rtt_sum / rtt_n) % 1000,
               rtt_max / 1000, rtt_max % 1000);
out:
    if(TimerBase)
    {
        CloseDevice((struct IORequest *) treq);
        TimerBase = NULL;
    }
    if(treq)
        DeleteIORequest((struct IORequest *) treq);
    if(tport)
        DeleteMsgPort(tport);
    for(i = 0; i < count; i++)
        if(replies[i] != 1)
            Printf("  seq %ld: %ld replies\n", i, (ULONG) replies[i]);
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

int main(void)
{
    struct RDArgs *rda;
    LONG args[18] = { 0 };
    STRPTR devname = "rtw8822bu.device";
    ULONG unit = 0;
    struct MsgPort *port;
    struct IOSana2Req *io;
    struct TagItem bufman[3], opts[8];
    LONG extmgr = -1;
    UBYTE bssid[6];
    int rc = RETURN_FAIL;

    if(!(rda = ReadArgs("SSID,BSSID/K,DEVICE/K,UNIT/K/N,LEAVE/S,LISTEN/S,SECS/K/N,DHCP/S,PASS/K,ARP/K,FROM/K,PING/K,COUNT/K/N,SIZE/K/N,SAVE/S,EXTMGR/K,TXRATE/K/N,HTLIMIT/K/N", args, NULL)))
    {
        PrintFault(IoErr(), "RtwJoin");
        return RETURN_FAIL;
    }
    if(args[1] && !parse_mac((const char *) args[1], bssid))
    {
        PutStr("BSSID must look like 00:11:22:33:44:55\n");
        FreeArgs(rda);
        return RETURN_ERROR;
    }
    if(args[15])
    {
        const char *e = (const char *) args[15];

        if(is_word(e, "ON"))       extmgr = 1;
        else if(is_word(e, "OFF")) extmgr = 0;
        else
        {
            PutStr("EXTMGR must be ON or OFF\n");
            FreeArgs(rda);
            return RETURN_ERROR;
        }
    }
    if(args[14] && !args[0])
    {
        PutStr("SAVE needs an SSID to join\n");
        FreeArgs(rda);
        return RETURN_ERROR;
    }
    if(args[2]) devname = (STRPTR) args[2];
    if(args[3]) unit = *(LONG *) args[3];

    if((port = CreateMsgPort()))
    {
        if((io = (struct IOSana2Req *) CreateIORequest(port, sizeof(struct IOSana2Req))))
        {
            bufman[0].ti_Tag = S2_CopyToBuff;   bufman[0].ti_Data = (ULONG) copy_to_buff;
            bufman[1].ti_Tag = S2_CopyFromBuff; bufman[1].ti_Data = (ULONG) copy_from_buff;
            bufman[2].ti_Tag = TAG_END;
            io->ios2_BufferManagement = bufman;

            if(!OpenDevice(devname, unit, (struct IORequest *) io, 0))
            {
                rc = RETURN_OK;
                if(args[16] || args[17])
                {
                    UWORD k = 0;

                    if(args[16])
                    {
                        opts[k].ti_Tag = RTWINFO_TxRate; opts[k++].ti_Data = *(LONG *) args[16];
                    }
                    if(args[17])
                    {
                        opts[k].ti_Tag = RTWINFO_HtLimit; opts[k++].ti_Data = *(LONG *) args[17];
                    }
                    opts[k].ti_Tag = TAG_END;
                    io->ios2_Req.io_Command = S2_SETOPTIONS;
                    io->ios2_Data = opts;
                    if(DoIO((struct IORequest *) io))
                        Printf("TXRATE/HTLIMIT failed: error %ld\n", (LONG) io->ios2_Req.io_Error);
                }
                if(args[4] || args[0] || extmgr >= 0)
                {
                    UWORD n = 0;

                    if(extmgr >= 0)
                    {
                        opts[n].ti_Tag = RTWINFO_ExternalMgr; opts[n++].ti_Data = extmgr;
                    }
                    if(args[4])
                    {
                        opts[n].ti_Tag = S2INFO_Disassociate; opts[n++].ti_Data = TRUE;
                    } else if(args[0]) {
                        opts[n].ti_Tag = S2INFO_SSID; opts[n++].ti_Data = args[0];
                        if(args[14])
                        {
                            opts[n].ti_Tag = RTWINFO_SaveConfig; opts[n++].ti_Data = TRUE;
                        }
                        if(args[1])
                        {
                            opts[n].ti_Tag = S2INFO_BSSID; opts[n++].ti_Data = (ULONG) bssid;
                        }
                        if(args[8])
                        {
                            opts[n].ti_Tag = S2INFO_Passphrase; opts[n++].ti_Data = args[8];
                            opts[n].ti_Tag = S2INFO_Encryption; opts[n++].ti_Data = S2ENC_CCMP;
                        }
                        Printf("Joining '%s'...\n", (STRPTR) args[0]);
                    }
                    opts[n].ti_Tag = TAG_END;
                    io->ios2_Req.io_Command = S2_SETOPTIONS;
                    io->ios2_Data = opts;
                    if(DoIO((struct IORequest *) io))
                    {
                        Printf("S2_SETOPTIONS failed: error %ld, wire error %ld (see RtwLog)\n",
                               (LONG) io->ios2_Req.io_Error, io->ios2_WireError);
                        rc = RETURN_ERROR;
                    }
                }
                if(!args[4])
                    show_link(io);
                if(args[11] && rc == RETURN_OK)
                {
                    UBYTE target[4], from[4];

                    if(!parse_ip((const char *) args[11], target) ||
                       !parse_ip(args[10] ? (const char *) args[10] : "0.0.0.0", from))
                        PutStr("PING and FROM must be IPv4 addresses\n");
                    else
                        ping_test(io, from, target, args[12] ? *(LONG *) args[12] : 20,
                                  args[13] ? *(LONG *) args[13] : 56);
                }
                if(args[9] && rc == RETURN_OK)
                {
                    UBYTE target[4], from[4];

                    if(!parse_ip((const char *) args[9], target) ||
                       !parse_ip(args[10] ? (const char *) args[10] : "0.0.0.0", from))
                        PutStr("ARP and FROM must be IPv4 addresses\n");
                    else
                        arp_test(io, from, target, args[6] ? *(LONG *) args[6] : 5);
                }
                if(args[7] && rc == RETURN_OK)
                    dhcp_test(io, args[6] ? *(LONG *) args[6] : 10);
                if(args[5] && rc == RETURN_OK)
                    listen(io, port, args[6] ? *(LONG *) args[6] : 0);
                CloseDevice((struct IORequest *) io);
            } else {
                Printf("Cannot open %s unit %ld (error %ld)\n", devname, unit, (LONG) io->ios2_Req.io_Error);
            }
            DeleteIORequest((struct IORequest *) io);
        }
        DeleteMsgPort(port);
    }
    FreeArgs(rda);
    return rc;
}
