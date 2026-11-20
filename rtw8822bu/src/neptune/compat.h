#ifndef RTW_NEPTUNE_COMPAT_H
#define RTW_NEPTUNE_COMPAT_H

/* Force-included. The part of Neptune's include/aros_compat.h that its public
   headers and this class need; that header also defines stricmp/strnicmp,
   which clash with libnix's <string.h>. */

#include <exec/types.h>
#include <exec/lists.h>

#ifndef _SFDC_VARARG_DEFINED
#define _SFDC_VARARG_DEFINED
typedef APTR _sfdc_vararg;
#endif

typedef ULONG IPTR;
typedef LONG  SIPTR;
typedef APTR  RAWARG;

#define AROS_LONG2BE(x) ((ULONG) (x))

#ifndef BNULL
#define BNULL ((BPTR) 0)
#endif

#ifndef NEWLIST
#define NEWLIST(_l) ((void) ( \
    ((struct List *) (_l))->lh_Head     = (struct Node *) &((struct List *) (_l))->lh_Tail, \
    ((struct List *) (_l))->lh_Tail     = NULL, \
    ((struct List *) (_l))->lh_TailPred = (struct Node *) &((struct List *) (_l))->lh_Head))
#endif

#endif /* RTW_NEPTUNE_COMPAT_H */
