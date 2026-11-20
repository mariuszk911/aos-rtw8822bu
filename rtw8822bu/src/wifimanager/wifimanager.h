#ifndef RTW_WIFIMANAGER_H
#define RTW_WIFIMANAGER_H

/* Built-in WiFi manager: the settings window. It talks to the unit only
   through rtw8822bu.device and reads the stored settings with the helpers
   in settings.h; the driver does not depend on it. */

#include <exec/types.h>

struct RtwBase;

struct RtwGuiStart
{
    struct RtwBase *gs_Base;
    ULONG           gs_Unit;
    char            gs_DevID[128];  /* adapter the window is for */
};

/* runs the window on the calling process until it is closed */
void rtw_gui_main(const struct RtwGuiStart *gs);

#endif /* RTW_WIFIMANAGER_H */
