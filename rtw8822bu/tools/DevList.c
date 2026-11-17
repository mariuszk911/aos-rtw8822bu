/* DevList - print Exec's device list and the rtw8822bu.class base (debug aid) */
#include <exec/exec.h>
#include <exec/execbase.h>
#include <proto/exec.h>
#include <proto/dos.h>
extern struct ExecBase *SysBase;
int main(void)
{
    struct Node *n;
    struct Library *cls;
    Forbid();
    for(n = SysBase->DeviceList.lh_Head; n->ln_Succ; n = n->ln_Succ)
        Printf("dev %08lx %s open=%ld\n", (ULONG) n, n->ln_Name, (LONG) ((struct Library *) n)->lib_OpenCnt);
    cls = (struct Library *) FindName(&SysBase->LibList, "rtw8822bu.class");
    Permit();
    if(cls)
    {
        UWORD *w = (UWORD *) ((UBYTE *) cls + 32);
        int i;
        Printf("class %08lx open=%ld sizeof(Library)=%ld bytes 32..63:", (ULONG) cls, (LONG) cls->lib_OpenCnt, (LONG) sizeof(struct Library));
        for(i = 0; i < 16; i++) Printf(" %04lx", (ULONG) w[i]);
        PutStr("\n");
    } else PutStr("class not loaded\n");
    return 0;
}
