#ifndef RTW_MUI_GLUE_H
#define RTW_MUI_GLUE_H

/* The MUI SDK's inline varargs constructors pass the address of the first
   named argument as the tag array, which the optimiser does not keep in
   order on the stack. These go through real __stdargs functions instead. */

#include <libraries/mui.h>
#include <proto/muimaster.h>

Object *__stdargs rtw_mui_new(CONST_STRPTR cls, Tag tag1, ...);
Object *__stdargs rtw_mui_make(LONG type, ULONG param1, ...);
LONG __stdargs rtw_mui_request(Object *app, Object *win, ULONG flags, CONST_STRPTR title,
                               CONST_STRPTR gadgets, CONST_STRPTR format, ...);

#undef ApplicationObject
#undef WindowObject
#undef GaugeObject
#undef ListObject
#undef ListviewObject
#undef StringObject
#undef TextObject
#define ApplicationObject rtw_mui_new(MUIC_Application
#define WindowObject      rtw_mui_new(MUIC_Window
#define GaugeObject       rtw_mui_new(MUIC_Gauge
#define ListObject        rtw_mui_new(MUIC_List
#define ListviewObject    rtw_mui_new(MUIC_Listview
#define StringObject      rtw_mui_new(MUIC_String
#define TextObject        rtw_mui_new(MUIC_Text

#undef MUI_MakeObject
#undef MUI_Request
#define MUI_MakeObject rtw_mui_make
#define MUI_Request    rtw_mui_request

#endif /* RTW_MUI_GLUE_H */
