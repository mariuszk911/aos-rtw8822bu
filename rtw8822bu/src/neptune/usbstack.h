#ifndef RTW_USBSTACK_H
#define RTW_USBSTACK_H

/* Neptune (neptune.library 6.3+). Classes load from NEP_CLASSDRAWER and
   must carry NEP_CLASSSUFFIX. */

#include <libraries/neptune.h>
#include <libraries/neptune_class.h>
#include <proto/neptune.h>
#include <nep_paths.h>

#define RTW_STACK_NAME   "Neptune"
#define RTW_STACK_LIB    NEPTUNENAME
#define RTW_STACK_LIBVER NEPTUNE_LIB_MIN_VERSION

#define RTW_CLASS_NAME   "rtw8822bu" NEP_CLASSSUFFIX
#define RTW_CLASS_PATH   NEP_CLASSDRAWER "/" RTW_CLASS_NAME

#define rtw_stack_save_prefs() psdSaveCfgToDisk(NULL)

#endif /* RTW_USBSTACK_H */
