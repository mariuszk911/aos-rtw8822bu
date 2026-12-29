/*
 * RtwLog - print the USB stack's error log entries, by default only this class's ones
 * written after the last mark. Takes only a read lock, prints with FPuts (no
 * format parsing of message text) and truncates long lines.
 *
 * MARK (or the old FLUSH) adds a mark entry instead of deleting the log:
 * The prefs editor's message log keeps pointers to the entries, so freeing them
 * behind its back leaves it showing (and reading) freed memory.
 *
 * Template: ALL/S,MARK=FLUSH/S,FULL/S
 */
#include <exec/exec.h>
#include <dos/dos.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <string.h>
#include "usbstack.h"

const char version[] __attribute__((used)) = "$VER: RtwLog 0.9.0 (29.12.2026)";

#define MAXLINE 240
#define MARKTEXT "---- RtwLog mark ----"

int main(void)
{
    struct Library *ps;
    struct List *errmsgs;
    struct Node *pem;
    struct RDArgs *rda;
    IPTR args[3] = { 0, 0, 0 };
    IPTR level;
    STRPTR origin, errstr;
    char line[MAXLINE + 2];
    BPTR out = Output();
    ULONG n;
    struct Node *start;

    if(!(rda = ReadArgs("ALL/S,MARK=FLUSH/S,FULL/S", (LONG *) args, NULL)))
    {
        PrintFault(IoErr(), "RtwLog");
        return RETURN_FAIL;
    }
    if(!(ps = OpenLibrary(RTW_STACK_LIB, RTW_STACK_LIBVER)))
    {
        FreeArgs(rda);
        return RETURN_FAIL;
    }

    psdLockReadPBase();
    psdGetAttrs(PGA_STACK, NULL, PA_ErrorMsgList, &errmsgs, TAG_END);

    /* start after the last mark unless FULL */
    start = errmsgs->lh_Head;
    if(!args[2])
    {
        for(pem = errmsgs->lh_Head; pem->ln_Succ; pem = pem->ln_Succ)
        {
            errstr = NULL;
            psdGetAttrs(PGA_ERRORMSG, pem, EMA_Msg, &errstr, TAG_END);
            if(errstr && !strcmp(errstr, MARKTEXT))
                start = pem->ln_Succ;
        }
    }

    for(pem = start; pem->ln_Succ; pem = pem->ln_Succ)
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
        psdAddErrorMsg(RETURN_OK, RTW_CLASS_NAME, MARKTEXT);
        FPuts(out, "Log marked.\n");
    }

    CloseLibrary(ps);
    FreeArgs(rda);
    return RETURN_OK;
}
