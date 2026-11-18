/*
 * RtwJoin - join / leave a WiFi network through a SANA-II wireless device
 * and show the link. Uses S2_SETOPTIONS, S2_GETNETWORKINFO,
 * S2_GETSIGNALQUALITY; LISTEN prints received frames (S2_READORPHAN).
 *
 * Template: SSID,BSSID/K,DEVICE/K,UNIT/K/N,LEAVE/S,LISTEN/S,SECS/K/N
 *   RtwJoin MyNet            join the open network "MyNet"
 *   RtwJoin                  show the current link
 *   RtwJoin LEAVE            disassociate
 *   RtwJoin LISTEN SECS 10   print frames no one else reads (until Ctrl-C if no SECS)
 */
#include <exec/exec.h>
#include <dos/dos.h>
#include <devices/sana2.h>
#include <devices/sana2wireless.h>
#include <utility/tagitem.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <string.h>

const char version[] __attribute__((used)) = "$VER: RtwJoin 0.1 (18.11.2026)";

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

static void show_link(struct IOSana2Req *io)
{
    APTR pool;
    struct Sana2SignalQuality q;

    if(!(pool = CreatePool(MEMF_PUBLIC | MEMF_CLEAR, 2048, 2048)))
        return;
    io->ios2_Req.io_Command = S2_GETNETWORKINFO;
    io->ios2_Data = pool;
    io->ios2_StatData = NULL;
    if(!DoIO((struct IORequest *) io) && io->ios2_StatData)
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

int main(void)
{
    struct RDArgs *rda;
    LONG args[7] = { 0, 0, 0, 0, 0, 0, 0 };
    STRPTR devname = "rtw8822bu.device";
    ULONG unit = 0;
    struct MsgPort *port;
    struct IOSana2Req *io;
    struct TagItem bufman[3], opts[4];
    UBYTE bssid[6];
    int rc = RETURN_FAIL;

    if(!(rda = ReadArgs("SSID,BSSID/K,DEVICE/K,UNIT/K/N,LEAVE/S,LISTEN/S,SECS/K/N", args, NULL)))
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
                if(args[4] || args[0])
                {
                    UWORD n = 0;

                    if(args[4])
                    {
                        opts[n].ti_Tag = S2INFO_Disassociate; opts[n++].ti_Data = TRUE;
                    } else {
                        opts[n].ti_Tag = S2INFO_SSID; opts[n++].ti_Data = args[0];
                        if(args[1])
                        {
                            opts[n].ti_Tag = S2INFO_BSSID; opts[n++].ti_Data = (ULONG) bssid;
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
