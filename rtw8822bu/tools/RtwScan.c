/*
 * RtwScan - list WiFi networks through a SANA-II wireless device.
 * Uses S2_DEVICEQUERY, S2_GETSTATIONADDRESS and S2_GETNETWORKS.
 *
 * Template: DEVICE/K,UNIT/K/N,SSID/K
 */
#include <exec/exec.h>
#include <dos/dos.h>
#include <devices/sana2.h>
#include <devices/sana2wireless.h>
#include <utility/tagitem.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <string.h>

const char version[] __attribute__((used)) = "$VER: RtwScan 0.9.0 (29.12.2026)";

static ULONG tag_data(struct TagItem *t, Tag tag, ULONG def)
{
    for(; t && t->ti_Tag != TAG_END; t++)
        if(t->ti_Tag == tag)
            return t->ti_Data;
    return def;
}

static const char *security(const UBYTE *ies, UWORD capab)
{
    UWORD len = ies ? *(const UWORD *) ies : 0;
    const UBYTE *p = ies ? ies + 2 : NULL, *end = p ? p + len : NULL;
    BOOL rsn = FALSE, wpa = FALSE;

    for(; p && p + 2 <= end && p + 2 + p[1] <= end; p += 2 + p[1])
    {
        if(p[0] == 48) rsn = TRUE;
        if(p[0] == 221 && p[1] >= 4 && p[2] == 0x00 && p[3] == 0x50 && p[4] == 0xf2 && p[5] == 1) wpa = TRUE;
    }
    if(rsn) return wpa ? "WPA/WPA2" : "WPA2";
    if(wpa) return "WPA";
    if(capab & (1 << 4)) return "WEP";
    return "open";
}

/* IES: every element as "id len: bytes" (diagnosis of what an AP offers) */
static void dump_ies(const UBYTE *ies)
{
    UWORD len = ies ? *(const UWORD *) ies : 0, i;
    const UBYTE *p = ies ? ies + 2 : NULL, *end = p ? p + len : NULL;

    Printf("  %ld bytes of elements\n", (ULONG) len);
    for(; p && p + 2 <= end; p += 2 + p[1])
    {
        Printf("  %3ld %3ld:", (ULONG) p[0], (ULONG) p[1]);
        for(i = 0; i < p[1] && p + 2 + i < end; i++)
            Printf(" %02lx", (ULONG) p[2 + i]);
        if(p + 2 + p[1] > end)
            PutStr(" (cut)");
        PutStr("\n");
    }
}

int main(void)
{
    struct RDArgs *rda;
    ULONG args[4] = { 0, 0, 0, 0 };
    STRPTR devname = "rtw8822bu.device";
    ULONG unit = 0;
    struct MsgPort *port;
    struct IOSana2Req *io;
    struct Sana2DeviceQuery dq;
    APTR pool;
    struct TagItem filter[2];
    int rc = RETURN_FAIL;

    if(!(rda = ReadArgs("DEVICE/K,UNIT/K/N,SSID/K,IES/S", (LONG *) args, NULL)))
    {
        PrintFault(IoErr(), "RtwScan");
        return RETURN_FAIL;
    }
    if(args[0]) devname = (STRPTR) args[0];
    if(args[1]) unit = *(LONG *) args[1];

    if((port = CreateMsgPort()))
    {
        if((io = (struct IOSana2Req *) CreateIORequest(port, sizeof(struct IOSana2Req))))
        {
            if(!OpenDevice(devname, unit, (struct IORequest *) io, 0))
            {
                memset(&dq, 0, sizeof(dq));
                dq.SizeAvailable = sizeof(dq);
                io->ios2_Req.io_Command = S2_DEVICEQUERY;
                io->ios2_StatData = &dq;
                if(!DoIO((struct IORequest *) io))
                    Printf("%s unit %ld: MTU %ld, %ld bit/s, hardware type %ld\n",
                           devname, unit, dq.MTU, dq.BPS, dq.HardwareType);

                io->ios2_Req.io_Command = S2_GETSTATIONADDRESS;
                if(!DoIO((struct IORequest *) io))
                    Printf("Address %02lx:%02lx:%02lx:%02lx:%02lx:%02lx\n",
                           (ULONG) io->ios2_DstAddr[0], (ULONG) io->ios2_DstAddr[1],
                           (ULONG) io->ios2_DstAddr[2], (ULONG) io->ios2_DstAddr[3],
                           (ULONG) io->ios2_DstAddr[4], (ULONG) io->ios2_DstAddr[5]);

                if((pool = CreatePool(MEMF_PUBLIC | MEMF_CLEAR, 4096, 4096)))
                {
                    filter[0].ti_Tag = args[2] ? S2INFO_SSID : TAG_IGNORE;
                    filter[0].ti_Data = args[2];
                    filter[1].ti_Tag = TAG_END;

                    PutStr("Scanning...\n");
                    io->ios2_Req.io_Command = S2_GETNETWORKS;
                    io->ios2_Data = pool;
                    io->ios2_StatData = filter;
                    io->ios2_DataLength = 0;
                    if(!DoIO((struct IORequest *) io))
                    {
                        struct TagItem **lists = io->ios2_StatData;
                        ULONG i, n = io->ios2_DataLength;

                        Printf("%ld network(s):\n", n);
                        PutStr("BSSID              Ch  Signal  Security  SSID\n");
                        for(i = 0; i < n; i++)
                        {
                            struct TagItem *t = lists[i];
                            const UBYTE *b = (const UBYTE *) tag_data(t, S2INFO_BSSID, 0);
                            const char *ssid = (const char *) tag_data(t, S2INFO_SSID, (ULONG) "");
                            Printf("%02lx:%02lx:%02lx:%02lx:%02lx:%02lx  %3ld  %4ld dBm  %-8s  %s\n",
                                   (ULONG) b[0], (ULONG) b[1], (ULONG) b[2], (ULONG) b[3], (ULONG) b[4], (ULONG) b[5],
                                   tag_data(t, S2INFO_Channel, 0), (LONG) tag_data(t, S2INFO_Signal, 0),
                                   security((const UBYTE *) tag_data(t, S2INFO_InfoElements, 0),
                                            (UWORD) tag_data(t, S2INFO_Capabilities, 0)),
                                   ssid[0] ? ssid : "<hidden>");
                            if(args[3])
                                dump_ies((const UBYTE *) tag_data(t, S2INFO_InfoElements, 0));
                        }
                        rc = RETURN_OK;
                    } else {
                        Printf("S2_GETNETWORKS failed: error %ld, wire error %ld\n",
                               (LONG) io->ios2_Req.io_Error, io->ios2_WireError);
                    }
                    DeletePool(pool);
                }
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
