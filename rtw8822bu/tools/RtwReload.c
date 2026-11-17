/*
 * RtwReload - remove rtw8822bu.class from Poseidon, flush it from memory,
 * and (unless REMOVE is given) add the new one from SYS:Classes/USB and rescan.
 * Only touches this class; other bound devices are left alone.
 */
#include <exec/exec.h>
#include <exec/execbase.h>
#include <dos/dos.h>
#include <libraries/poseidon.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/poseidon.h>
#include <string.h>

#define CLASSNAME "rtw8822bu.class"
#define CLASSPATH "SYS:Classes/USB/" CLASSNAME

const char version[] __attribute__((used)) = "$VER: RtwReload 0.1 (17.11.2026)";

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
    if(!(ps = OpenLibrary("poseidon.library", 4)))
    {
        PutStr("Cannot open poseidon.library\n");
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

    if(!args[0])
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
