/*
 * RtwSettings - open the class's WiFi settings window from the shell, the
 * same as the prefs editor's Settings button on the class (UCM_OpenCfgWindow:
 * the window of the first adapter present). The class must be loaded.
 */
#include <exec/exec.h>
#include <exec/execbase.h>
#include <dos/dos.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include "usbstack.h"

const char version[] __attribute__((used)) = "$VER: RtwSettings 0.9.0 (29.12.2026)";

/* usbDoMethodA(methodid d0, methoddata a1), library vector 7 (-42) */
static ULONG do_method(struct Library *base, ULONG id, ULONG *data)
{
    register ULONG d0 __asm("d0") = id;
    register ULONG *a1 __asm("a1") = data;
    register struct Library *a6 __asm("a6") = base;

    __asm volatile("jsr -42(%%a6)"
                   : "+r" (d0), "+r" (a1)
                   : "r" (a6)
                   : "d1", "a0", "cc", "memory");
    return d0;
}

int main(void)
{
    struct Library *cls;
    ULONG data[2] = { 0, 0 };
    int rc = RETURN_FAIL;

    /* by name only: never load a second copy from disk */
    Forbid();
    cls = (struct Library *) FindName(&SysBase->LibList, RTW_CLASS_NAME);
    if(cls)
        cls->lib_OpenCnt++;
    Permit();
    if(!cls)
    {
        PutStr(RTW_CLASS_NAME " is not loaded (add it in the prefs editor or run RtwReload)\n");
        return RETURN_FAIL;
    }
    if(do_method(cls, UCM_OpenCfgWindow, data))
        rc = RETURN_OK;
    else
        PutStr("No adapter present, or the window could not be opened\n");
    Forbid();
    cls->lib_OpenCnt--;
    Permit();
    return rc;
}
