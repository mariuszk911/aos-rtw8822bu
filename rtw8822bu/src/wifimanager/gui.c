/*
 * Settings window process: opens the libraries, puts model, view and
 * presenter together and runs the event loop. All requests to the unit
 * are asynchronous, so the window stays responsive while it scans or joins.
 */

#include "common.h"
#include "rtw.h"
#include "wifimanager.h"
#include "wm_presenter.h"
#include "mui_glue.h"

#include <devices/timer.h>
#include <intuition/intuition.h>

struct IntuitionBase *IntuitionBase;

/* MUI 3.8 (muimaster V19) has all we use; the toolchain's mui.h says 20 */
#define GUI_MUI_VMIN 19

static void timer_arm(struct timerequest *treq)
{
    treq->tr_node.io_Command = TR_ADDREQUEST;
    treq->tr_time.tv_secs = 1;
    treq->tr_time.tv_micro = 0;
    SendIO((struct IORequest *) treq);
}

static void gui_run(struct Library *ps, const struct RtwGuiStart *gs)
{
    struct WmPresenter *p;
    struct WmModel *m = NULL;
    struct WmView *v = NULL;
    struct MsgPort *tport = NULL;
    struct timerequest *treq = NULL;
    BOOL timer_open = FALSE, timer_pending = FALSE;

    if(!(p = wm_presenter_create()))
        return;
    if((m = wm_model_create(ps, gs->gs_Base, gs->gs_Unit, gs->gs_DevID, &wm_presenter_model_events, p)))
    {
        struct WmViewInit init;
        char ssid[33];

        wm_model_saved_ssid(m, ssid);
        init.app_version = rtw_idstring;
        init.class_name = RTW_CLASS_NAME;
        init.stack_name = RTW_STACK_NAME;
        init.dev_name = RTW_DEVNAME;
        init.unit = gs->gs_Unit;
        init.external = wm_model_external(m);
        init.autoconnect = wm_model_autoconnect(m);
        init.ssid = ssid;
        if(!(v = wm_view_create(&init, &wm_presenter_view_events, p)))
            psdAddErrorMsg(RETURN_FAIL, (STRPTR) rtw_libname, "Settings window: MUI could not create it.");
    }
    if(v)
    {
        if((tport = CreateMsgPort()) &&
           (treq = (struct timerequest *) CreateIORequest(tport, sizeof(struct timerequest))) &&
           !OpenDevice("timer.device", UNIT_VBLANK, (struct IORequest *) treq, 0))
            timer_open = TRUE;

        wm_presenter_attach(p, m, v);
        if(!wm_view_open(v))
            psdAddErrorMsg(RETURN_FAIL, (STRPTR) rtw_libname, "Settings window: could not open it.");
        else
        {
            ULONG sigs = 0, extra = SIGBREAKF_CTRL_C | SIGBREAKF_CTRL_F | wm_model_sigmask(m);

            wm_presenter_start(p);
            if(timer_open)
            {
                timer_arm(treq);
                timer_pending = TRUE;
                extra |= 1L << tport->mp_SigBit;
            }
            while(wm_view_input(v, &sigs))
            {
                wm_model_handle(m);
                if(timer_open && GetMsg(tport))
                {
                    wm_presenter_tick(p);
                    timer_arm(treq);
                }
                if(sigs)
                {
                    ULONG got = Wait(sigs | extra);

                    if(got & SIGBREAKF_CTRL_C)
                        break;
                    if(got & SIGBREAKF_CTRL_F)
                        wm_view_to_front(v);        /* Settings pressed again */
                    sigs = got & ~extra;
                }
            }
            wm_view_close(v);
        }
        wm_view_delete(v);
    }
    if(timer_open)
    {
        /* only a request that was sent may be aborted and waited for */
        if(timer_pending)
        {
            if(!CheckIO((struct IORequest *) treq))
                AbortIO((struct IORequest *) treq);
            WaitIO((struct IORequest *) treq);
        }
        CloseDevice((struct IORequest *) treq);
    }
    if(treq)
        DeleteIORequest((struct IORequest *) treq);
    if(tport)
        DeleteMsgPort(tport);
    wm_model_delete(m);
    wm_presenter_delete(p);
}

void rtw_gui_main(const struct RtwGuiStart *gs)
{
    struct Library *ps;

    if(!(ps = OpenLibrary(RTW_STACK_LIB, RTW_STACK_LIBVER)))
        return;
    if(!(MUIMasterBase = OpenLibrary(MUIMASTER_NAME, GUI_MUI_VMIN)))
        psdAddErrorMsg(RETURN_FAIL, (STRPTR) rtw_libname,
                       "Settings window needs muimaster.library V%ld.", (ULONG) GUI_MUI_VMIN);
    else
    {
        if((IntuitionBase = (struct IntuitionBase *) OpenLibrary("intuition.library", 39)))
        {
            gui_run(ps, gs);
            CloseLibrary((struct Library *) IntuitionBase);
        }
        CloseLibrary(MUIMasterBase);
    }
    CloseLibrary(ps);
}
