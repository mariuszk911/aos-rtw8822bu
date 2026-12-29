/*
 * RtwReload - remove the class from the USB stack, flush it from memory,
 * and (unless REMOVE is given) add the new one from RTW_CLASS_PATH and rescan.
 * Only touches this class; other bound devices are left alone.
 */
#include <exec/exec.h>
#include <exec/execbase.h>
#include <dos/dos.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <string.h>
#include "usbstack.h"

#define CLASSNAME RTW_CLASS_NAME
#define CLASSPATH RTW_CLASS_PATH

const char version[] __attribute__((used)) = "$VER: RtwReload 0.9.0 (29.12.2026)";

int main(void)
{
    struct Library *ps;
    struct List *puclist;
    struct Node *puc;
    struct Library *lib;
    struct RDArgs *rda;
    IPTR args[1] = { 0 };
    BOOL found = FALSE;
    int rc = RETURN_OK;

    if(!(rda = ReadArgs("REMOVE/S", (LONG *) args, NULL)))
    {
        PrintFault(IoErr(), "RtwReload");
        return RETURN_FAIL;
    }
    if(!(ps = OpenLibrary(RTW_STACK_LIB, RTW_STACK_LIBVER)))
    {
        PutStr("Cannot open " RTW_STACK_LIB "\n");
        FreeArgs(rda);
        return RETURN_FAIL;
    }

    psdLockWritePBase();
    psdGetAttrs(PGA_STACK, NULL, PA_ClassList, &puclist, TAG_END);
    for(puc = puclist->lh_Head; puc->ln_Succ; puc = puc->ln_Succ)
    {
        if(!strcmp(puc->ln_Name, CLASSNAME))
        {
            found = TRUE;
            break;
        }
    }
    psdUnlockPBase();

    if(found)
    {
        PutStr("Removing " CLASSNAME "...\n");
        psdRemClass(puc);
    }

    /* flush the old code so the next OpenLibrary loads the new file */
    Forbid();
    if((lib = (struct Library *) FindName(&SysBase->LibList, CLASSNAME)))
    {
        if(lib->lib_OpenCnt == 0)
        {
            RemLibrary(lib);
            /* the class may refuse its expunge (device still open) */
            lib = (struct Library *) FindName(&SysBase->LibList, CLASSNAME);
            Permit();
            if(lib)
            {
                PutStr("Old " CLASSNAME " refused to expunge, still in memory!\n");
                rc = RETURN_WARN;
            } else {
                PutStr("Flushed old " CLASSNAME " from memory.\n");
            }
        } else {
            Permit();
            Printf("Old " CLASSNAME " still open (%ld), not flushed!\n", (LONG) lib->lib_OpenCnt);
            rc = RETURN_WARN;
        }
    } else {
        Permit();
    }

    /* with the old copy still in memory the add would only find it again */
    if(!args[0] && rc == RETURN_OK)
    {
        PutStr("Adding " CLASSPATH "...");
        if(psdAddClass(CLASSPATH, 0))
        {
            PutStr("okay\n");
            psdClassScan();
        } else {
            PutStr("failed!\n");
            rc = RETURN_FAIL;
        }
    }

    CloseLibrary(ps);
    FreeArgs(rda);
    return rc;
}
