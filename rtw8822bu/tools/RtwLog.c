/*
 * RtwLog - print Poseidon error log entries, by default only rtw8822bu.class ones.
 * Unlike PsdErrorlog it takes only a read lock unless FLUSH is given, prints
 * with FPuts (no format parsing of message text) and truncates long lines.
 *
 * Template: ALL/S,FLUSH/S
 */
#include <exec/exec.h>
#include <dos/dos.h>
#include <libraries/poseidon.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/poseidon.h>
#include <string.h>

const char version[] __attribute__((used)) = "$VER: RtwLog 0.1 (17.11.2026)";

#define MAXLINE 240

int main(void)
{
    struct Library *ps;
    struct List *errmsgs;
    struct Node *pem;
    struct RDArgs *rda;
    IPTR args[2] = { 0, 0 };
    IPTR level;
    STRPTR origin, errstr;
    char line[MAXLINE + 2];
    BPTR out = Output();
    ULONG n;

    if(!(rda = ReadArgs("ALL/S,FLUSH/S", (LONG *) args, NULL)))
    {
        PrintFault(IoErr(), "RtwLog");
        return RETURN_FAIL;
    }
    if(!(ps = OpenLibrary("poseidon.library", 4)))
    {
        FreeArgs(rda);
        return RETURN_FAIL;
    }

    psdLockReadPBase();
    psdGetAttrs(PGA_STACK, NULL, PA_ErrorMsgList, &errmsgs, TAG_END);
    for(pem = errmsgs->lh_Head; pem->ln_Succ; pem = pem->ln_Succ)
    {
        level = 0; origin = NULL; errstr = NULL;
        psdGetAttrs(PGA_ERRORMSG, pem,
                    EMA_Level, &level,
                    EMA_Origin, &origin,
                    EMA_Msg, &errstr,
                    TAG_END);
        if(!origin || !errstr)
            continue;
        if(!args[0] && strncmp(origin, "rtw8822bu", 9))
            continue;

        line[0] = '0' + (level / 10) % 10;
        line[1] = '0' + level % 10;
        line[2] = ' ';
        n = 3;
        if(args[0])
        {
            strncpy(line + n, origin, MAXLINE - n);
            line[MAXLINE] = 0;
            n = strlen(line);
            if(n < MAXLINE - 2) { line[n++] = ':'; line[n++] = ' '; }
        }
        strncpy(line + n, errstr, MAXLINE - n);
        line[MAXLINE] = 0;
        n = strlen(line);
        line[n++] = '\n';
        line[n] = 0;
        FPuts(out, line);
    }
    psdUnlockPBase();

    if(args[1])
    {
        psdLockWritePBase();
        while(errmsgs->lh_Head->ln_Succ)
            psdRemErrorMsg(errmsgs->lh_Head);
        psdUnlockPBase();
        FPuts(out, "Log flushed.\n");
    }

    CloseLibrary(ps);
    FreeArgs(rda);
    return RETURN_OK;
}
