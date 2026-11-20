#include <exec/types.h>
#include <exec/memory.h>
#include <proto/exec.h>
#include <string.h>

#include "wm_presenter.h"

struct WmPresenter
{
    struct WmModel *m;
    struct WmView  *v;
    BOOL            external;       /* "Use External WirelessManager" as ticked */
    char            ssid[33];       /* the SSID field */
    char            target[33];     /* network a connect was sent for */
};

static void update_ui(struct WmPresenter *p)
{
    struct WmModel *m = p->m;
    UBYTE cmd = wm_model_cmd(m);
    BOOL busy = cmd != WM_CMD_NONE, present = wm_model_present(m), assoc = wm_model_associated(m);
    struct WmStatus s;
    ULONG c = 0;

    memset(&s, 0, sizeof(s));
    wm_model_link(m, &s);
    if(wm_model_stale(m))           s.state = WM_ST_STALE;
    else if(!present)               s.state = WM_ST_ABSENT;
    else if(cmd == WM_CMD_SCAN)     s.state = WM_ST_SCANNING;
    else if(cmd == WM_CMD_CONNECT)  s.state = WM_ST_CONNECTING;
    else if(assoc)                  s.state = WM_ST_CONNECTED;
    else                            s.state = WM_ST_IDLE;
    strcpy(s.target, p->target);
    wm_view_show_status(p->v, &s);

    /* "Use External WirelessManager" locks the built-in manager's part */
    if(!p->external)
        c |= WMC_NETS | WMC_CONN;
    if(!busy && present)
        c |= WMC_SCAN | WMC_SAVE;
    if(!p->external && !busy && present)
        c |= WMC_CONNECT;
    if(!p->external && !busy && assoc)
        c |= WMC_DISCONNECT;
    wm_view_enable(p->v, c);
}

static void update_selection(struct WmPresenter *p)
{
    wm_view_show_selection(p->v, wm_model_find(p->m, p->ssid), wm_model_key_saved(p->m, p->ssid));
}

static void show_networks(struct WmPresenter *p)
{
    struct WmStatus s;
    const struct WmNetwork *nets;
    ULONG i, count;
    LONG active = -1;

    nets = wm_model_networks(p->m, &count);
    wm_model_link(p->m, &s);
    /* keep the connected network selected */
    for(i = 0; i < count && s.associated; i++)
        if(!strcmp(nets[i].ssid, s.ssid))
            active = i;
    wm_view_show_networks(p->v, nets, count, active);
    update_selection(p);
}

/* ------------------------------------------------------------------ */
/* model -> presenter                                                  */

static void model_done(void *l, UBYTE cmd, WmResult r)
{
    struct WmPresenter *p = l;
    struct WmModel *m = p->m;
    ULONG count;

    switch(cmd)
    {
        case WM_CMD_CACHED:
        case WM_CMD_SCAN:
            if(r == WM_OK)
                show_networks(p);
            else if(cmd == WM_CMD_SCAN)
                wm_view_notice(p->v, WM_N_SCAN_FAILED, NULL, r);
            /* on opening (the status came back first): scan right away when
               that costs no link */
            wm_model_networks(m, &count);
            if(cmd == WM_CMD_CACHED && wm_model_present(m) && !wm_model_associated(m) && !count &&
               !p->external)
                wm_model_scan(m, FALSE);
            break;

        case WM_CMD_CONNECT:
            if(r != WM_OK)
                wm_view_notice(p->v, WM_N_JOIN_FAILED, p->target, r);
            else
                wm_view_clear_passphrase(p->v);     /* not needed on screen any more */
            break;

        case WM_CMD_SAVE:
            if(r != WM_OK)
                wm_view_notice(p->v, WM_N_SAVE_FAILED, NULL, r);
            update_selection(p);
            break;
    }
    update_ui(p);
    wm_model_query(m);
}

static void model_status(void *l)
{
    update_ui(l);
}

const struct WmModelEvents wm_presenter_model_events = { model_done, model_status };

/* ------------------------------------------------------------------ */
/* view -> presenter                                                   */

static void view_external(void *l, BOOL external)
{
    struct WmPresenter *p = l;

    p->external = external;
    update_ui(p);
}

static void view_scan(void *l)
{
    struct WmPresenter *p = l;
    struct WmStatus s;

    wm_model_link(p->m, &s);
    if(s.associated && !wm_view_confirm_scan(p->v, s.ssid))
        return;
    if(wm_model_scan(p->m, FALSE))
        update_ui(p);
}

static void view_ssid(void *l, const char *ssid)
{
    struct WmPresenter *p = l;

    strncpy(p->ssid, ssid, sizeof(p->ssid) - 1);
    update_selection(p);
}

static void view_connect(void *l, const char *ssid, const char *pass)
{
    struct WmPresenter *p = l;
    const struct WmNetwork *n = wm_model_find(p->m, ssid);
    ULONG plen = strlen(pass);

    if(wm_model_cmd(p->m) != WM_CMD_NONE || p->external)
        return;
    if(!ssid[0])
    {
        wm_view_notice(p->v, WM_N_NO_SSID, NULL, WM_OK);
        return;
    }
    if(n && !n->supported)
    {
        wm_view_notice(p->v, WM_N_UNSUPPORTED, ssid, WM_OK);
        return;
    }
    if(plen && (plen < 8 || plen > 63))
    {
        wm_view_notice(p->v, WM_N_PASS_LENGTH, ssid, WM_OK);
        return;
    }
    if(n && n->sec != WM_SEC_OPEN && !plen && !wm_model_key_saved(p->m, ssid))
    {
        wm_view_notice(p->v, WM_N_NEEDS_PASS, ssid, WM_OK);
        return;
    }
    strncpy(p->target, ssid, sizeof(p->target) - 1);
    if(wm_model_connect(p->m, ssid, pass))
        update_ui(p);
}

static void view_disconnect(void *l)
{
    struct WmPresenter *p = l;

    if(wm_model_disconnect(p->m))
        update_ui(p);
}

static void view_save(void *l, BOOL external, BOOL autoconnect)
{
    struct WmPresenter *p = l;

    if(wm_model_save(p->m, external, autoconnect))
        update_ui(p);
}

const struct WmViewEvents wm_presenter_view_events =
{
    view_external, view_scan, view_ssid, view_connect, view_disconnect, view_save
};

/* ------------------------------------------------------------------ */

struct WmPresenter *wm_presenter_create(void)
{
    return AllocVec(sizeof(struct WmPresenter), MEMF_PUBLIC | MEMF_CLEAR);
}

void wm_presenter_delete(struct WmPresenter *p)
{
    FreeVec(p);
}

void wm_presenter_attach(struct WmPresenter *p, struct WmModel *m, struct WmView *v)
{
    p->m = m;
    p->v = v;
    p->external = wm_model_external(m);
    wm_model_saved_ssid(m, p->ssid);
    update_ui(p);
    update_selection(p);
}

void wm_presenter_start(struct WmPresenter *p)
{
    wm_model_query(p->m);
    wm_model_scan(p->m, TRUE);
    update_ui(p);
}

void wm_presenter_tick(struct WmPresenter *p)
{
    wm_model_query(p->m);
}
