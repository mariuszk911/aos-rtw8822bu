#ifndef RTW_WM_MODEL_H
#define RTW_WM_MODEL_H

/* The settings window's client of rtw8822bu.device: asynchronous SANA-II
   requests, results as plain data (wm_types.h). One command at a time plus
   a status query. */

#include <exec/types.h>
#include <exec/libraries.h>
#include "wm_types.h"

struct RtwBase;
struct WmModel;

enum { WM_CMD_NONE, WM_CMD_CACHED, WM_CMD_SCAN, WM_CMD_CONNECT, WM_CMD_DISCONNECT, WM_CMD_SAVE };

struct WmModelEvents
{
    void (*done)(void *listener, UBYTE cmd, WmResult result);   /* WM_CMD_* finished */
    void (*status)(void *listener);                              /* a status query finished */
};

struct WmModel *wm_model_create(struct Library *ps, struct RtwBase *nh, ULONG unit, const char *devid,
                                const struct WmModelEvents *ev, void *listener);
/* waits for requests in flight */
void   wm_model_delete(struct WmModel *m);
ULONG  wm_model_sigmask(const struct WmModel *m);
void   wm_model_handle(struct WmModel *m);

/* FALSE: not sent (busy, adapter gone, no memory) */
BOOL   wm_model_scan(struct WmModel *m, BOOL cached);
BOOL   wm_model_connect(struct WmModel *m, const char *ssid, const char *pass);
BOOL   wm_model_disconnect(struct WmModel *m);
BOOL   wm_model_save(struct WmModel *m, BOOL external, BOOL autoconnect);
void   wm_model_query(struct WmModel *m);

UBYTE  wm_model_cmd(const struct WmModel *m);
BOOL   wm_model_present(const struct WmModel *m);
BOOL   wm_model_stale(const struct WmModel *m);
BOOL   wm_model_associated(const struct WmModel *m);
void   wm_model_link(const struct WmModel *m, struct WmStatus *s);   /* associated, ssid .. dbm */

const struct WmNetwork *wm_model_networks(const struct WmModel *m, ULONG *count);
const struct WmNetwork *wm_model_find(const struct WmModel *m, const char *ssid);

/* the adapter's stored settings */
BOOL   wm_model_external(const struct WmModel *m);
BOOL   wm_model_autoconnect(const struct WmModel *m);
void   wm_model_saved_ssid(const struct WmModel *m, char *buf);         /* 33 bytes */
BOOL   wm_model_key_saved(const struct WmModel *m, const char *ssid);

#endif /* RTW_WM_MODEL_H */
