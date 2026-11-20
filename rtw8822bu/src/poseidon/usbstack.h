#ifndef RTW_USBSTACK_H
#define RTW_USBSTACK_H

/* Poseidon (poseidon.library 4.x - 6.2) */

#include <libraries/poseidon.h>
#include <libraries/usbclass.h>
#include <proto/poseidon.h>

#define RTW_STACK_NAME   "Poseidon"
#define RTW_STACK_LIB    "poseidon.library"
#define RTW_STACK_LIBVER 4

#define RTW_CLASS_NAME   "rtw8822bu.class"
#define RTW_CLASS_PATH   "SYS:Classes/USB/" RTW_CLASS_NAME

#define rtw_stack_save_prefs() psdSaveCfgToDisk(NULL, FALSE)

#endif /* RTW_USBSTACK_H */
