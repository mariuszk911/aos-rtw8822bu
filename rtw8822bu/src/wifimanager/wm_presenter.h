#ifndef RTW_WM_PRESENTER_H
#define RTW_WM_PRESENTER_H

/* The settings window's rules: what the user may do when, what to ask the
   unit, what to show. Talks to the model and the view only. */

#include "wm_model.h"
#include "wm_view.h"

struct WmPresenter;

/* the listener tables to create the model and the view with */
extern const struct WmModelEvents wm_presenter_model_events;
extern const struct WmViewEvents wm_presenter_view_events;

struct WmPresenter *wm_presenter_create(void);
void wm_presenter_delete(struct WmPresenter *p);
/* initial window state, before it opens */
void wm_presenter_attach(struct WmPresenter *p, struct WmModel *m, struct WmView *v);
/* the window is open: first status query and network list */
void wm_presenter_start(struct WmPresenter *p);
/* once a second */
void wm_presenter_tick(struct WmPresenter *p);

#endif /* RTW_WM_PRESENTER_H */
