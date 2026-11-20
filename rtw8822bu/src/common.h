#include <exec/types.h>
#include <exec/lists.h>
#include <exec/memory.h>
#include <exec/libraries.h>
#include <exec/devices.h>
#include <exec/io.h>
#include <exec/ports.h>
#include <exec/errors.h>
#include <dos/dos.h>
#include <utility/tagitem.h>

#include <devices/usb.h>
#include <devices/usbhardware.h>

#include <string.h>

#include <proto/exec.h>

#include "usbstack.h"

#ifndef NewList
#define NewList NEWLIST
#endif
