#ifndef RTW_WM_VIEW_H
#define RTW_WM_VIEW_H

/* The settings window. Shows what it is told and reports what the user did
   through WmViewEvents; it makes no decisions. */

#include <exec/types.h>
#include "wm_types.h"

struct WmView;

struct WmViewEvents
{
    void (*external_changed)(void *listener, BOOL external);
    void (*scan)(void *listener);
    void (*ssid_changed)(void *listener, const char *ssid);
    void (*connect)(void *listener, const char *ssid, const char *pass);
    void (*disconnect)(void *listener);
    void (*save)(void *listener, BOOL external, BOOL autoconnect);
};

struct WmViewInit
{
    const char *app_version;    /* $VER string */
    const char *class_name;
    const char *stack_name;     /* "Poseidon", "Neptune": where the log is */
    const char *dev_name;
    ULONG       unit;
    BOOL        external, autoconnect;
    const char *ssid;           /* initial SSID field */
};

/* NULL: MUI could not create it */
struct WmView *wm_view_create(const struct WmViewInit *init, const struct WmViewEvents *ev, void *listener);
void  wm_view_delete(struct WmView *v);
BOOL  wm_view_open(struct WmView *v);
void  wm_view_close(struct WmView *v);
/* one round of MUI input, events fired from inside; *sigs: what to Wait()
   for next. FALSE: the user closed the window. */
BOOL  wm_view_input(struct WmView *v, ULONG *sigs);
void  wm_view_to_front(struct WmView *v);

void  wm_view_show_status(struct WmView *v, const struct WmStatus *s);
/* active: row to select, -1 none */
void  wm_view_show_networks(struct WmView *v, const struct WmNetwork *nets, ULONG count, LONG active);
/* the network named in the SSID field: NULL if not in the list */
void  wm_view_show_selection(struct WmView *v, const struct WmNetwork *n, BOOL key_saved);
void  wm_view_enable(struct WmView *v, ULONG controls);     /* WMC_* */
void  wm_view_clear_passphrase(struct WmView *v);
void  wm_view_notice(struct WmView *v, WmNotice what, const char *ssid, WmResult why);
/* TRUE: go ahead with a scan that interrupts the link to ssid */
BOOL  wm_view_confirm_scan(struct WmView *v, const char *ssid);

#endif /* RTW_WM_VIEW_H */
