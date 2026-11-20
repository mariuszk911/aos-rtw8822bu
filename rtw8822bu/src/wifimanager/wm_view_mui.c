/* The settings window, MUI 3.8+. Layout follows cdceth.class. */

#include <exec/types.h>
#include <exec/memory.h>
#include <intuition/intuition.h>
#include <libraries/iffparse.h>
#include <proto/exec.h>
#include <proto/intuition.h>
#include <clib/alib_protos.h>
#include <string.h>
#include <stdarg.h>

#include "mui_glue.h"
#include "wm_view.h"

enum
{
    ID_EXT = 1, ID_SCAN, ID_SELECT, ID_DOUBLE, ID_SSID, ID_SHOW,
    ID_CONNECT, ID_DISCONNECT, ID_SAVE
};

/* one list row, display strings */
struct WmRow
{
    char ssid[33];                  /* as broadcast: goes to the SSID field */
    char disp[33];                  /* control codes replaced: shown */
    char sig[8];
    char ch[8];
    char sec[28];
};

struct WmView
{
    const struct WmViewEvents *ev;
    void   *listener;
    char    title[24], desc[64], fail_text[48];

    struct WmRow rows[WM_MAX_NETS];
    ULONG   num_rows;
    UBYTE   dis[8];                 /* last MUIA_Disabled per object (2 = unset) */

    Object *app, *win;
    Object *ext_check, *dev_text, *status_text, *net_text, *gauge;
    Object *net_group, *list, *listview, *count_text, *scan_btn;
    Object *conn_group, *ssid_str, *enc_text, *pass_page, *pass_secret, *pass_plain, *saved_text, *show_btn, *auto_check;
    Object *connect_btn, *disconnect_btn, *save_btn, *quit_btn;
    struct Hook disp_hook;

    char dev_buf[48], status_buf[96], net_buf[80], gauge_buf[40], count_buf[64], sel_buf[28], tmp[33];
};

static const char *const sec_names[] =
{
    "Open", "WEP", "WPA", "WPA2", "WPA2-PSK", "WPA2-TKIP", "WPA3-SAE", "WPA2/WPA3", "WPA2-Enterprise"
};

/* ------------------------------------------------------------------ */
/* formatting                                                          */

struct FmtBuf
{
    char *p;
    ULONG left;
};

static void fmt_put(register UBYTE c __asm("d0"), register struct FmtBuf *b __asm("a3"))
{
    if(!b->left)
        return;
    *b->p = c;
    if(--b->left)
        b->p++;
    else
        *b->p = 0;
}

/* RawDoFmt into buf, cut at size; every argument 32 bits */
static void fmt(char *buf, ULONG size, const char *f, ...)
{
    struct FmtBuf b = { buf, size };
    va_list ap;

    va_start(ap, f);
    RawDoFmt((STRPTR) f, (APTR) ap, (void (*)()) fmt_put, &b);
    va_end(ap);
}

static LONG signal_pct(LONG dbm)
{
    LONG p = 2 * (dbm + 100);
    return p < 0 ? 0 : p > 100 ? 100 : p;
}

/* SSIDs are raw bytes from the air: no MUI text engine escapes (\33...)
   or other control codes may reach a Text, List or requester */
static void safe_str(char *dst, const char *src, ULONG size)
{
    ULONG i;

    for(i = 0; i + 1 < size && src[i]; i++)
    {
        UBYTE c = src[i];
        dst[i] = (c < 0x20 || (c >= 0x7f && c < 0xa0)) ? '?' : c;
    }
    dst[i] = 0;
}

static void sec_label(char *buf, ULONG size, const struct WmNetwork *n)
{
    const char *s = n->sec < sizeof(sec_names) / sizeof(sec_names[0]) ? sec_names[n->sec] : "?";

    if(n->supported)
        fmt(buf, size, "%s", (IPTR) s);
    else
        fmt(buf, size, "\33i%s (n/a)", (IPTR) s);
}

static STRPTR get_str(Object *o)
{
    STRPTR s = NULL;
    get(o, MUIA_String_Contents, &s);
    return s ? s : (STRPTR) "";
}

static BOOL get_bool(Object *o)
{
    IPTR v = 0;
    get(o, MUIA_Selected, &v);
    return v != 0;
}

static STRPTR get_pass(struct WmView *v)
{
    IPTR page = 0;

    get(v->pass_page, MUIA_Group_ActivePage, &page);
    return get_str(page ? v->pass_plain : v->pass_secret);
}

static void request(struct WmView *v, const char *text)
{
    MUI_Request(v->app, v->win, 0, v->title, "_OK", "%s", (IPTR) text);
}

/* list display hook: a2 = column strings, a1 = entry (NULL: title) */
static LONG disp_func(register struct Hook *h __asm("a0"),
                      register char **array __asm("a2"),
                      register struct WmRow *r __asm("a1"))
{
    if(!r)
    {
        array[0] = "\33bSSID";
        array[1] = "\33bSignal";
        array[2] = "\33bCh";
        array[3] = "\33bSecurity";
    } else {
        array[0] = r->disp;
        array[1] = r->sig;
        array[2] = r->ch;
        array[3] = r->sec;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* presenter -> view                                                   */

void wm_view_show_status(struct WmView *v, const struct WmStatus *s)
{
    switch(s->state)
    {
        case WM_ST_STALE:
            strcpy(v->status_buf, "\33iAnother adapter took this unit, reopen Settings");
            break;
        case WM_ST_ABSENT:
            strcpy(v->status_buf, "\33iAdapter not present");
            break;
        case WM_ST_SCANNING:
            strcpy(v->status_buf, "Scanning...");
            break;
        case WM_ST_CONNECTING:
            safe_str(v->tmp, s->target, sizeof(v->tmp));
            fmt(v->status_buf, sizeof(v->status_buf), "Connecting to '%s'...", (IPTR) v->tmp);
            break;
        case WM_ST_CONNECTED:
            safe_str(v->tmp, s->ssid, sizeof(v->tmp));
            fmt(v->status_buf, sizeof(v->status_buf), "Connected: %s", (IPTR) v->tmp);
            break;
        default:
            strcpy(v->status_buf, "Not connected");
    }
    set(v->status_text, MUIA_Text_Contents, (IPTR) v->status_buf);

    if(s->associated)
    {
        LONG pct = signal_pct(s->dbm);

        fmt(v->net_buf, sizeof(v->net_buf), "%02lx:%02lx:%02lx:%02lx:%02lx:%02lx, channel %ld (%s)",
            (ULONG) s->bssid[0], (ULONG) s->bssid[1], (ULONG) s->bssid[2],
            (ULONG) s->bssid[3], (ULONG) s->bssid[4], (ULONG) s->bssid[5],
            (ULONG) s->channel, (IPTR) (s->channel > 14 ? "5 GHz" : "2.4 GHz"));
        /* MUI formats the info text once more: %% */
        fmt(v->gauge_buf, sizeof(v->gauge_buf), "%ld%%%% (%ld dBm)", pct, (LONG) s->dbm);
        set(v->gauge, MUIA_Gauge_Current, pct);
    } else {
        strcpy(v->net_buf, "-");
        strcpy(v->gauge_buf, "-");
        set(v->gauge, MUIA_Gauge_Current, 0);
    }
    set(v->net_text, MUIA_Text_Contents, (IPTR) v->net_buf);
    set(v->gauge, MUIA_Gauge_InfoText, (IPTR) v->gauge_buf);
}

void wm_view_show_networks(struct WmView *v, const struct WmNetwork *nets, ULONG count, LONG active)
{
    ULONG i, bands = 0;

    v->num_rows = count < WM_MAX_NETS ? count : WM_MAX_NETS;
    set(v->list, MUIA_List_Quiet, TRUE);
    DoMethod(v->list, MUIM_List_Clear);
    for(i = 0; i < v->num_rows; i++)
    {
        struct WmRow *r = &v->rows[i];

        strcpy(r->ssid, nets[i].ssid);
        safe_str(r->disp, nets[i].ssid, sizeof(r->disp));
        fmt(r->sig, sizeof(r->sig), "%ld%%", signal_pct(nets[i].dbm));
        fmt(r->ch, sizeof(r->ch), "%ld", (ULONG) nets[i].channel);
        sec_label(r->sec, sizeof(r->sec), &nets[i]);
        DoMethod(v->list, MUIM_List_InsertSingle, r, MUIV_List_Insert_Bottom);
        bands |= nets[i].channel > 14 ? 2 : 1;
    }
    set(v->list, MUIA_List_Quiet, FALSE);
    fmt(v->count_buf, sizeof(v->count_buf), "%ld network%s found%s", v->num_rows,
        (IPTR) (v->num_rows == 1 ? "" : "s"),
        (IPTR) (bands == 3 ? " on 2.4/5 GHz" : bands == 2 ? " on 5 GHz" : bands == 1 ? " on 2.4 GHz" : ""));
    set(v->count_text, MUIA_Text_Contents, (IPTR) v->count_buf);
    if(active >= 0 && active < (LONG) v->num_rows)
        set(v->list, MUIA_List_Active, active);
}

void wm_view_show_selection(struct WmView *v, const struct WmNetwork *n, BOOL key_saved)
{
    if(n)
        sec_label(v->sel_buf, sizeof(v->sel_buf), n);
    set(v->enc_text, MUIA_Text_Contents,
        (IPTR) (n ? v->sel_buf : get_str(v->ssid_str)[0] ? "\33iunknown (not in the list)" : "-"));
    set(v->saved_text, MUIA_ShowMe, key_saved);
}

/* MUIA_Disabled only on change: re-setting a group's state every second
   would re-enable its children for a moment */
static void set_disabled(struct WmView *v, UBYTE slot, Object *o, BOOL dis)
{
    if(v->dis[slot] != (UBYTE) dis)
    {
        v->dis[slot] = dis;
        set(o, MUIA_Disabled, dis);
    }
}

void wm_view_enable(struct WmView *v, ULONG c)
{
    BOOL nets_off = !(c & WMC_NETS);

    if(v->dis[0] != (UBYTE) nets_off)
        v->dis[2] = 2;                  /* the group change touched the button too */
    set_disabled(v, 0, v->net_group, nets_off);
    set_disabled(v, 1, v->conn_group, !(c & WMC_CONN));
    if(!nets_off)
        set_disabled(v, 2, v->scan_btn, !(c & WMC_SCAN));
    set_disabled(v, 3, v->connect_btn, !(c & WMC_CONNECT));
    set_disabled(v, 4, v->disconnect_btn, !(c & WMC_DISCONNECT));
    set_disabled(v, 5, v->save_btn, !(c & WMC_SAVE));
}

void wm_view_clear_passphrase(struct WmView *v)
{
    set(v->pass_secret, MUIA_String_Contents, (IPTR) "");
    set(v->pass_plain, MUIA_String_Contents, (IPTR) "");
}

static const char *result_text(struct WmView *v, WmResult r)
{
    switch(r)
    {
        case WM_E_AUTH:        return "The access point refused us or the WPA2 handshake failed.\nIs the passphrase right?";
        case WM_E_UNSUPPORTED: return "This network's security is not supported.\nOpen and WPA2-PSK (CCMP) networks work.";
        case WM_E_NOT_READY:   return "The adapter is not ready.";
        case WM_E_NOT_FOUND:   return "The network was not found.";
        case WM_E_ABSENT:      return "The adapter is not present.";
        default:               return v->fail_text;
    }
}

void wm_view_notice(struct WmView *v, WmNotice what, const char *ssid, WmResult why)
{
    safe_str(v->tmp, ssid ? ssid : "", sizeof(v->tmp));
    switch(what)
    {
        case WM_N_NO_SSID:
            request(v, "Choose a network or type its SSID.");
            break;
        case WM_N_UNSUPPORTED:
            MUI_Request(v->app, v->win, 0, v->title, "_OK", "'%s' uses security this driver cannot do.\n"
                        "Open and WPA2-PSK (CCMP) networks work.", (IPTR) v->tmp);
            break;
        case WM_N_PASS_LENGTH:
            request(v, "A WPA2 passphrase has 8 to 63 characters.");
            break;
        case WM_N_NEEDS_PASS:
        {
            IPTR page = 0;

            MUI_Request(v->app, v->win, 0, v->title, "_OK", "'%s' needs a passphrase.", (IPTR) v->tmp);
            get(v->pass_page, MUIA_Group_ActivePage, &page);
            set(v->win, MUIA_Window_ActiveObject, (IPTR) (page ? v->pass_plain : v->pass_secret));
            break;
        }
        case WM_N_JOIN_FAILED:
            MUI_Request(v->app, v->win, 0, v->title, "_OK", "Could not connect to '%s'.\n\n%s",
                        (IPTR) v->tmp, (IPTR) result_text(v, why));
            break;
        case WM_N_SCAN_FAILED:
            MUI_Request(v->app, v->win, 0, v->title, "_OK", "Scan failed (%s).",
                        (IPTR) (why == WM_E_ABSENT ? "adapter not present" : "adapter busy"));
            break;
        case WM_N_SAVE_FAILED:
            request(v, "Could not save the settings.\nIs the adapter present?");
            break;
    }
}

BOOL wm_view_confirm_scan(struct WmView *v, const char *ssid)
{
    safe_str(v->tmp, ssid, sizeof(v->tmp));
    return MUI_Request(v->app, v->win, 0, v->title, "_Scan|_Cancel",
                       "Scanning visits every channel and interrupts\nthe connection to '%s' for about 20 seconds.",
                       (IPTR) v->tmp) != 0;
}

/* ------------------------------------------------------------------ */
/* user -> view -> listener                                            */

static void show_toggled(struct WmView *v)
{
    BOOL show = get_bool(v->show_btn);

    /* MUIA_String_Secret is init-only: two strings in a page group */
    set(show ? v->pass_plain : v->pass_secret, MUIA_String_Contents,
        (IPTR) get_str(show ? v->pass_secret : v->pass_plain));
    set(v->pass_page, MUIA_Group_ActivePage, show ? 1 : 0);
}

BOOL wm_view_input(struct WmView *v, ULONG *sigs)
{
    const struct WmViewEvents *ev = v->ev;
    void *l = v->listener;

    switch(DoMethod(v->app, MUIM_Application_NewInput, sigs))
    {
        case MUIV_Application_ReturnID_Quit:
            return FALSE;
        case ID_EXT:
            ev->external_changed(l, get_bool(v->ext_check));
            break;
        case ID_SCAN:
            ev->scan(l);
            break;
        case ID_SELECT:
        {
            struct WmRow *r = NULL;

            DoMethod(v->list, MUIM_List_GetEntry, MUIV_List_GetEntry_Active, &r);
            if(r)
                set(v->ssid_str, MUIA_String_Contents, (IPTR) r->ssid);
            ev->ssid_changed(l, get_str(v->ssid_str));
            break;
        }
        case ID_SSID:
            ev->ssid_changed(l, get_str(v->ssid_str));
            break;
        case ID_SHOW:
            show_toggled(v);
            break;
        case ID_DOUBLE:
        case ID_CONNECT:
            ev->connect(l, get_str(v->ssid_str), get_pass(v));
            break;
        case ID_DISCONNECT:
            ev->disconnect(l);
            break;
        case ID_SAVE:
            ev->save(l, get_bool(v->ext_check), get_bool(v->auto_check));
            break;
    }
    return TRUE;
}

void wm_view_to_front(struct WmView *v)
{
    DoMethod(v->win, MUIM_Window_ToFront);
    set(v->win, MUIA_Window_Activate, TRUE);
}

/* ------------------------------------------------------------------ */
/* window                                                              */

static Object *button(const char *label)
{
    return MUI_MakeObject(MUIO_Button, (IPTR) label);
}

static Object *text_field(void)
{
    return TextObject, TextFrame, MUIA_Background, MUII_TextBack, MUIA_Text_Contents, (IPTR) "", End;
}

static void notify_id(struct WmView *v, Object *o, ULONG attr, ULONG value, ULONG id)
{
    DoMethod(o, MUIM_Notify, attr, value, v->app, 2, MUIM_Application_ReturnID, id);
}

struct WmView *wm_view_create(const struct WmViewInit *init, const struct WmViewEvents *ev, void *listener)
{
    static const char *list_format = "BAR W=60,BAR P=\33r W=10,BAR P=\33r W=8,W=22";
    struct WmView *v;

    if(!(v = AllocVec(sizeof(*v), MEMF_PUBLIC | MEMF_CLEAR)))
        return NULL;
    v->ev = ev;
    v->listener = listener;
    memset(v->dis, 2, sizeof(v->dis));
    strcpy(v->title, "rtw8822bu");
    strncpy(v->tmp, init->ssid, sizeof(v->tmp) - 1);        /* as stored; MUI copies it */
    fmt(v->dev_buf, sizeof(v->dev_buf), "%s (unit %ld)", (IPTR) init->dev_name, init->unit);
    fmt(v->desc, sizeof(v->desc), "WiFi settings for %s", (IPTR) init->class_name);
    fmt(v->fail_text, sizeof(v->fail_text), "The join failed, see the %s log.", (IPTR) init->stack_name);
    v->disp_hook.h_Entry = (HOOKFUNC) disp_func;

    v->app = ApplicationObject,
        MUIA_Application_Title,       (IPTR) v->title,
        MUIA_Application_Version,     (IPTR) init->app_version,
        MUIA_Application_Description, (IPTR) v->desc,
        MUIA_Application_Base,        (IPTR) "RTW8822BU",
        SubWindow, (IPTR) (v->win = WindowObject,
            MUIA_Window_ID,    MAKE_ID('R','T','W','G'),
            MUIA_Window_Title, (IPTR) "rtw8822bu WiFi Settings",
            WindowContents, (IPTR) VGroup,

                Child, (IPTR) ColGroup(2), GroupFrameT((IPTR) "Interface & Status"),
                    Child, (IPTR) HSpace(0),
                    Child, (IPTR) HGroup,
                        Child, (IPTR) (v->ext_check = MUI_MakeObject(MUIO_Checkmark, (IPTR) "_Use External WirelessManager")),
                        Child, (IPTR) MUI_MakeObject(MUIO_Label, (IPTR) "_Use External WirelessManager", MUIO_Label_SingleFrame),
                        Child, (IPTR) HSpace(0),
                        End,
                    Child, (IPTR) MUI_MakeObject(MUIO_Label, (IPTR) "Device:", MUIO_Label_DoubleFrame),
                    Child, (IPTR) (v->dev_text = text_field()),
                    Child, (IPTR) MUI_MakeObject(MUIO_Label, (IPTR) "Status:", MUIO_Label_DoubleFrame),
                    Child, (IPTR) (v->status_text = text_field()),
                    Child, (IPTR) MUI_MakeObject(MUIO_Label, (IPTR) "BSSID:", MUIO_Label_DoubleFrame),
                    Child, (IPTR) (v->net_text = text_field()),
                    Child, (IPTR) MUI_MakeObject(MUIO_Label, (IPTR) "Signal:", MUIO_Label_DoubleFrame),
                    Child, (IPTR) (v->gauge = GaugeObject, GaugeFrame,
                        MUIA_Gauge_Horiz, TRUE,
                        MUIA_Gauge_Max, 100,
                        MUIA_Gauge_InfoText, (IPTR) "-",
                        End),
                    End,

                Child, (IPTR) (v->net_group = VGroup, GroupFrameT((IPTR) "Available Networks"),
                    Child, (IPTR) (v->listview = ListviewObject,
                        MUIA_CycleChain, 1,
                        MUIA_Listview_List, (IPTR) (v->list = ListObject, InputListFrame,
                            MUIA_List_Format, (IPTR) list_format,
                            MUIA_List_Title, TRUE,
                            MUIA_List_DisplayHook, (IPTR) &v->disp_hook,
                            End),
                        End),
                    Child, (IPTR) HGroup,
                        /* sized for the longest text it shows (its width is fixed
                           from the contents at creation otherwise) */
                        Child, (IPTR) (v->count_text = TextObject,
                            MUIA_Text_Contents, (IPTR) "",
                            MUIA_FixWidthTxt, (IPTR) "48 networks found on 2.4/5 GHz",
                            End),
                        Child, (IPTR) (v->scan_btn = button("_Scan")),
                        End,
                    End),

                Child, (IPTR) (v->conn_group = ColGroup(2), GroupFrameT((IPTR) "Connection"),
                    Child, (IPTR) MUI_MakeObject(MUIO_Label, (IPTR) "SS_ID:", MUIO_Label_DoubleFrame),
                    Child, (IPTR) (v->ssid_str = StringObject, StringFrame,
                        MUIA_CycleChain, 1,
                        MUIA_ControlChar, 'i',
                        MUIA_String_MaxLen, 33,
                        MUIA_String_Contents, (IPTR) v->tmp,
                        End),
                    Child, (IPTR) MUI_MakeObject(MUIO_Label, (IPTR) "Encryption:", MUIO_Label_DoubleFrame),
                    Child, (IPTR) (v->enc_text = text_field()),
                    Child, (IPTR) MUI_MakeObject(MUIO_Label, (IPTR) "_Passphrase:", MUIO_Label_DoubleFrame),
                    Child, (IPTR) HGroup,
                        Child, (IPTR) (v->pass_page = PageGroup,
                            Child, (IPTR) (v->pass_secret = StringObject, StringFrame,
                                MUIA_CycleChain, 1,
                                MUIA_ControlChar, 'p',
                                MUIA_String_MaxLen, 64,
                                MUIA_String_Secret, TRUE,
                                End),
                            Child, (IPTR) (v->pass_plain = StringObject, StringFrame,
                                MUIA_CycleChain, 1,
                                MUIA_String_MaxLen, 64,
                                End),
                            End),
                        Child, (IPTR) (v->saved_text = TextObject,
                            MUIA_Text_Contents, (IPTR) "\33i(saved)",
                            MUIA_Text_SetMax, TRUE,
                            MUIA_ShortHelp, (IPTR) "The stored key is used when the passphrase is empty.",
                            MUIA_ShowMe, FALSE,
                            End),
                        Child, (IPTR) (v->show_btn = TextObject, ButtonFrame,
                            MUIA_Background, MUII_ButtonBack,
                            MUIA_CycleChain, 1,
                            MUIA_InputMode, MUIV_InputMode_Toggle,
                            MUIA_Text_Contents, (IPTR) "\33cShow",
                            MUIA_Text_SetMax, TRUE,
                            End),
                        End,
                    Child, (IPTR) HSpace(0),
                    Child, (IPTR) HGroup,
                        Child, (IPTR) (v->auto_check = MUI_MakeObject(MUIO_Checkmark, (IPTR) "_Auto-connect on startup")),
                        Child, (IPTR) MUI_MakeObject(MUIO_Label, (IPTR) "_Auto-connect on startup", MUIO_Label_SingleFrame),
                        Child, (IPTR) HSpace(0),
                        End,
                    End),

                Child, (IPTR) HGroup,
                    MUIA_Group_SameSize, TRUE,
                    Child, (IPTR) (v->connect_btn = button("_Connect")),
                    Child, (IPTR) (v->disconnect_btn = button("_Disconnect")),
                    Child, (IPTR) (v->save_btn = button("Sa_ve")),
                    Child, (IPTR) (v->quit_btn = button("_Quit")),
                    End,
                End,
            End),
        End;

    if(!v->app)
    {
        FreeVec(v);
        return NULL;
    }

    set(v->dev_text, MUIA_Text_Contents, (IPTR) v->dev_buf);
    set(v->ext_check, MUIA_Selected, init->external);
    set(v->auto_check, MUIA_Selected, init->autoconnect);
    set(v->ssid_str, MUIA_ShortHelp, (IPTR) "Network name; pick one from the list or type it.");
    set(v->ext_check, MUIA_ShortHelp,
        (IPTR) "When set, the driver never connects on its own:\nWirelessManager (or another tool) is in charge.");
    set(v->auto_check, MUIA_ShortHelp, (IPTR) "Connect to the saved network when the adapter starts.");
    set(v->save_btn, MUIA_ShortHelp,
        (IPTR) "Store these settings. The network you are connected to\nthrough the built-in manager becomes the saved one.");
    set(v->connect_btn, MUIA_ShortHelp, (IPTR) "Connect now (until the adapter is unplugged).");

    DoMethod(v->win, MUIM_Notify, MUIA_Window_CloseRequest, TRUE,
             v->app, 2, MUIM_Application_ReturnID, MUIV_Application_ReturnID_Quit);
    DoMethod(v->quit_btn, MUIM_Notify, MUIA_Pressed, FALSE,
             v->app, 2, MUIM_Application_ReturnID, MUIV_Application_ReturnID_Quit);
    notify_id(v, v->ext_check, MUIA_Selected, MUIV_EveryTime, ID_EXT);
    notify_id(v, v->scan_btn, MUIA_Pressed, FALSE, ID_SCAN);
    notify_id(v, v->list, MUIA_List_Active, MUIV_EveryTime, ID_SELECT);
    notify_id(v, v->listview, MUIA_Listview_DoubleClick, TRUE, ID_DOUBLE);
    notify_id(v, v->ssid_str, MUIA_String_Contents, MUIV_EveryTime, ID_SSID);
    notify_id(v, v->show_btn, MUIA_Selected, MUIV_EveryTime, ID_SHOW);
    notify_id(v, v->connect_btn, MUIA_Pressed, FALSE, ID_CONNECT);
    notify_id(v, v->disconnect_btn, MUIA_Pressed, FALSE, ID_DISCONNECT);
    notify_id(v, v->save_btn, MUIA_Pressed, FALSE, ID_SAVE);
    /* Return in a passphrase field connects */
    notify_id(v, v->pass_secret, MUIA_String_Acknowledge, MUIV_EveryTime, ID_CONNECT);
    notify_id(v, v->pass_plain, MUIA_String_Acknowledge, MUIV_EveryTime, ID_CONNECT);
    return v;
}

BOOL wm_view_open(struct WmView *v)
{
    IPTR open = 0;

    set(v->win, MUIA_Window_Open, TRUE);
    get(v->win, MUIA_Window_Open, &open);
    return open != 0;
}

void wm_view_close(struct WmView *v)
{
    set(v->win, MUIA_Window_Open, FALSE);
}

void wm_view_delete(struct WmView *v)
{
    if(!v)
        return;
    MUI_DisposeObject(v->app);
    FreeVec(v);
}
