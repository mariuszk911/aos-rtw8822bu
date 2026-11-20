#include <exec/types.h>
#include <intuition/classes.h>
#include <libraries/mui.h>
#include <proto/muimaster.h>
#include <stdarg.h>

#include "mui_glue.h"

struct Library *MUIMasterBase;

Object *__stdargs rtw_mui_new(CONST_STRPTR cls, Tag tag1, ...)
{
    return MUI_NewObjectA((STRPTR) cls, (struct TagItem *) &tag1);
}

Object *__stdargs rtw_mui_make(LONG type, ULONG param1, ...)
{
    return MUI_MakeObjectA(type, &param1);
}

LONG __stdargs rtw_mui_request(Object *app, Object *win, ULONG flags, CONST_STRPTR title,
                               CONST_STRPTR gadgets, CONST_STRPTR format, ...)
{
    va_list ap;
    LONG r;

    va_start(ap, format);
    r = MUI_RequestA(app, win, flags, (STRPTR) title, (STRPTR) gadgets, (STRPTR) format, (APTR) ap);
    va_end(ap);
    return r;
}
