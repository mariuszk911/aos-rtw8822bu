/*
 * RtwReg - debug aid for rtw8822bu.device: read/write chip registers and
 * log the PHY RX counters while parked on a channel.
 *
 * Template: ADDR,COUNT/N,MASK/K,SET/K,RF/S,PATH/K/N,MON/K/N,SECS/K/N,DEVICE/K,UNIT/K/N,IQK/S,IGI/K/N,QUIET/K/N,NORX/S,NOREGS/S,DUMP/S,MOVE/S,CROSS/S,DEBUG/K
 *   RtwReg 0x800 COUNT 64           dump 64 BB/MAC registers from 0x800
 *   RtwReg 0x82c MASK 0xff SET 0x10 masked write, then read back
 *   RtwReg 0x18 RF PATH 1 COUNT 4   RF registers of path B
 *   RtwReg MON 1 SECS 20            park on channel 1, log rx2s lines (RtwLog)
 *   RtwReg DEBUG ON|OFF             debug log lines in the stack's log on/off
 *   RtwReg QUIET 10 NORX            10 s without a pending bulk IN, CPU histogram
 *                                   of that window to WORK:rtw_stall.txt (NOREGS:
 *                                   no register polling; neither: reference window)
 *   RtwReg QUIET 10 MOVE            move the RX buffers, then a reference window
 *   RtwReg QUIET 10 CROSS           the same, but the 16 KB read across a 64 KB boundary
 *   RtwReg DUMP                     write the CPU histogram since the last dump
 */
#include <exec/exec.h>
#include <dos/dos.h>
#include <devices/sana2.h>
#include <devices/sana2wireless.h>
#include <utility/tagitem.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include "rtw8822bu.h"

const char version[] __attribute__((used)) = "$VER: RtwReg 0.9.0 (29.12.2026)";

#define MAX_COUNT 1024

static BOOL parse_num(const char *s, ULONG *out)
{
    ULONG v = 0, base = 10;
    int digits = 0;

    if(s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) { base = 16; s += 2; }
    else if(s[0] == '$') { base = 16; s++; }
    for(; *s; s++, digits++)
    {
        ULONG d;
        if(*s >= '0' && *s <= '9') d = *s - '0';
        else if(base == 16 && *s >= 'a' && *s <= 'f') d = *s - 'a' + 10;
        else if(base == 16 && *s >= 'A' && *s <= 'F') d = *s - 'A' + 10;
        else return FALSE;
        v = v * base + d;
    }
    *out = v;
    return digits > 0;
}

static BOOL dummy_copy(APTR to, APTR from, LONG n)
{
    (void) to; (void) from; (void) n;
    return FALSE;
}

int main(void)
{
    struct RDArgs *rda;
    LONG args[19] = { 0 };
    STRPTR devname = "rtw8822bu.device";
    ULONG unit = 0, addr = 0, count = 1, mask = 0, value = 0, i;
    struct MsgPort *port;
    struct IOSana2Req *io;
    struct TagItem bufman[3], opts[8];
    struct RtwRegAccess ra;
    ULONG *buf;
    BOOL rf;
    int rc = RETURN_FAIL;

    if(!(rda = ReadArgs("ADDR,COUNT/N,MASK/K,SET/K,RF/S,PATH/K/N,MON/K/N,SECS/K/N,DEVICE/K,UNIT/K/N,IQK/S,IGI/K/N,QUIET/K/N,NORX/S,NOREGS/S,DUMP/S,MOVE/S,CROSS/S,DEBUG/K", args, NULL)))
    {
        PrintFault(IoErr(), "RtwReg");
        return RETURN_FAIL;
    }
    rf = args[4] != 0;
    if((args[0] && !parse_num((const char *) args[0], &addr)) ||
       (args[2] && !parse_num((const char *) args[2], &mask)) ||
       (args[3] && !parse_num((const char *) args[3], &value)))
    {
        PutStr("ADDR, MASK and SET take numbers (0x.. or $.. for hex)\n");
        FreeArgs(rda);
        return RETURN_ERROR;
    }
    if(args[3] && !args[2])
        mask = rf ? 0xfffff : 0xffffffff;
    if(args[1]) count = *(LONG *) args[1];
    if(count > MAX_COUNT) count = MAX_COUNT;
    if(args[8]) devname = (STRPTR) args[8];
    if(args[9]) unit = *(LONG *) args[9];
    if(rf)
        addr = RTWRA_RF | ((args[5] && *(LONG *) args[5]) ? 0x100 : 0) | (addr & 0xff);

    if(!(buf = AllocVec(count * 4, MEMF_CLEAR)))
    {
        FreeArgs(rda);
        return RETURN_FAIL;
    }
    if((port = CreateMsgPort()))
    {
        if((io = (struct IOSana2Req *) CreateIORequest(port, sizeof(struct IOSana2Req))))
        {
            bufman[0].ti_Tag = S2_CopyToBuff;   bufman[0].ti_Data = (ULONG) dummy_copy;
            bufman[1].ti_Tag = S2_CopyFromBuff; bufman[1].ti_Data = (ULONG) dummy_copy;
            bufman[2].ti_Tag = TAG_END;
            io->ios2_BufferManagement = bufman;

            if(!OpenDevice(devname, unit, (struct IORequest *) io, 0))
            {
                UWORD n = 0;

                if(args[0])
                {
                    ra.ra_Addr = addr;
                    ra.ra_Mask = mask;
                    ra.ra_Value = value;
                    ra.ra_Count = count;
                    ra.ra_Buf = buf;
                    opts[n].ti_Tag = RTWINFO_RegAccess; opts[n++].ti_Data = (ULONG) &ra;
                }
                if(args[6] || args[7])
                {
                    ULONG ch = args[6] ? *(LONG *) args[6] : 0;
                    ULONG secs = args[7] ? *(LONG *) args[7] : 20;
                    opts[n].ti_Tag = RTWINFO_PhyMonitor; opts[n++].ti_Data = (ch << 16) | (secs & 0xffff);
                }
                if(args[11])
                {
                    opts[n].ti_Tag = RTWINFO_FixIgi; opts[n++].ti_Data = *(LONG *) args[11];
                }
                if(args[12] || args[15])
                {
                    ULONG f = (args[13] ? RTWQ_RX : 0) | (args[14] ? RTWQ_REGS : 0) | (args[16] ? RTWQ_MOVE : 0) | (args[17] ? RTWQ_MOVE | RTWQ_CROSS : 0);
                    ULONG secs = args[12] ? *(LONG *) args[12] : 0;

                    if(!args[12])
                        f = RTWQ_DUMP;
                    opts[n].ti_Tag = RTWINFO_Quiet; opts[n++].ti_Data = (f << 16) | (secs & 0xffff);
                }
                if(args[18])
                {
                    const char *d = (const char *) args[18];
                    BOOL on = (d[0] == 'o' || d[0] == 'O') ? (d[1] == 'n' || d[1] == 'N') : d[0] == '1';

                    opts[n].ti_Tag = RTWINFO_Debug; opts[n++].ti_Data = on;
                    Printf("Debug log %s.\n", on ? (STRPTR) "on" : (STRPTR) "off");
                }
                if(args[10])
                {
                    opts[n].ti_Tag = RTWINFO_DoIqk; opts[n++].ti_Data = TRUE;
                }
                opts[n].ti_Tag = TAG_END;
                io->ios2_Req.io_Command = S2_SETOPTIONS;
                io->ios2_Data = opts;
                if(DoIO((struct IORequest *) io))
                    Printf("S2_SETOPTIONS failed: error %ld\n", (LONG) io->ios2_Req.io_Error);
                else
                {
                    rc = RETURN_OK;
                    for(i = 0; args[0] && i < count; i++)
                    {
                        if(rf)
                            Printf("RF%lc %02lx: %05lx\n", (addr & 0x100) ? 'B' : 'A',
                                   (addr + i) & 0xff, buf[i]);
                        else
                            Printf("%04lx: %08lx\n", addr + i * 4, buf[i]);
                    }
                }
                CloseDevice((struct IORequest *) io);
            } else
                Printf("Cannot open %s unit %ld\n", devname, unit);
            DeleteIORequest((struct IORequest *) io);
        }
        DeleteMsgPort(port);
    }
    FreeVec(buf);
    FreeArgs(rda);
    return rc;
}
