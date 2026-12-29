/* Library skeleton of the class: romtag, function table, standard vectors. */

#include <exec/types.h>
#include <exec/libraries.h>
#include <exec/resident.h>
#include <proto/exec.h>

#include "rtw.h"
#include "usbstack.h"

#define RTW_PRI      48

#define RTW_STR_(x) #x
#define RTW_STR(x)  RTW_STR_(x)

struct ExecBase *SysBase;

const char rtw_idstring[] =
    "$VER: " RTW_CLASS_NAME " " RTW_STR(RTW_VERSION) "." RTW_STR(RTW_REVISION) "." RTW_STR(RTW_PATCH)
    " (" RTW_DATE ")\r\n";

static struct RtwBase *LibInit(register struct RtwBase *nh __asm("d0"),
                               register BPTR seglist __asm("a0"),
                               register struct ExecBase *sysbase __asm("a6"))
{
    struct Library *lib = &nh->rb_Library;

    SysBase = sysbase;
    nh->rb_SegList = seglist;
    lib->lib_Node.ln_Type = NT_LIBRARY;
    lib->lib_Node.ln_Name = (char *) rtw_libname;
    lib->lib_Flags = LIBF_SUMUSED | LIBF_CHANGED;
    lib->lib_Version = RTW_VERSION;
    lib->lib_Revision = RTW_REVISION;
    lib->lib_IdString = (APTR) rtw_idstring;

    if(!rtw_lib_init(nh))
    {
        FreeMem((UBYTE *) nh - lib->lib_NegSize, lib->lib_NegSize + lib->lib_PosSize);
        return NULL;
    }
    return nh;
}

static BPTR LibExpunge(register struct RtwBase *nh __asm("a6"))
{
    struct Library *lib = &nh->rb_Library;
    BPTR seglist;

    if(lib->lib_OpenCnt)
    {
        lib->lib_Flags |= LIBF_DELEXP;
        return 0;
    }
    if(!rtw_lib_expunge(nh))
        return 0;
    seglist = nh->rb_SegList;
    Remove(&lib->lib_Node);
    FreeMem((UBYTE *) nh - lib->lib_NegSize, lib->lib_NegSize + lib->lib_PosSize);
    return seglist;
}

static struct RtwBase *LibOpen(register struct RtwBase *nh __asm("a6"))
{
    nh->rb_Library.lib_OpenCnt++;
    nh->rb_Library.lib_Flags &= ~LIBF_DELEXP;
    return nh;
}

static BPTR LibClose(register struct RtwBase *nh __asm("a6"))
{
    struct Library *lib = &nh->rb_Library;

    if(lib->lib_OpenCnt)
        lib->lib_OpenCnt--;
    if(!lib->lib_OpenCnt && (lib->lib_Flags & LIBF_DELEXP))
        return LibExpunge(nh);
    return 0;
}

static ULONG LibNull(void)
{
    return 0;
}

static const APTR rtw_functable[] =
{
    (APTR) LibOpen,
    (APTR) LibClose,
    (APTR) LibExpunge,
    (APTR) LibNull,
    (APTR) usbGetAttrsA,
    (APTR) usbSetAttrsA,
    (APTR) usbDoMethodA,
    (APTR) -1
};

static const struct
{
    ULONG       size;
    const APTR *functable;
    APTR        datatable;
    APTR        init;
} rtw_inittable =
{
    sizeof(struct RtwBase), rtw_functable, NULL, (APTR) LibInit
};

const struct Resident rtw_romtag __attribute__((used)) =
{
    RTC_MATCHWORD,
    (struct Resident *) &rtw_romtag,
    (APTR) (&rtw_romtag + 1),
    RTF_AUTOINIT,
    RTW_VERSION,
    NT_LIBRARY,
    RTW_PRI,
    (char *) rtw_libname,
    (char *) rtw_idstring,
    (APTR) &rtw_inittable
};
