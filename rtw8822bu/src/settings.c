#include "common.h"
#include "settings.h"

void rtw_settings_init(struct RtwCfg *c)
{
    memset(c, 0, sizeof(*c));
    c->rc_ChunkID = AROS_LONG2BE(RTW_CFG_ID);
    c->rc_Length = AROS_LONG2BE(sizeof(*c) - 8);
    c->rc_Version = RTW_CFG_VERSION;
    c->rc_Flags = RTWCF_EXTERNAL | RTWCF_AUTOCONNECT;
}

BOOL rtw_settings_read(struct Library *ps, const char *devid, struct RtwCfg *c)
{
    APTR pic;
    struct RtwCfg *chunk;
    BOOL found = FALSE;

    rtw_settings_init(c);
    if(!devid || !devid[0])
        return FALSE;
    /* Forbid() as in cdceth.class; the stack library takes its config
       lock inside, so it is not airtight against a prefs reload */
    Forbid();
    if((pic = psdGetUsbDevCfg((STRPTR) RTW_CLASS_NAME, (STRPTR) devid, NULL)))
    {
        if((chunk = psdGetCfgChunk(pic, RTW_CFG_ID)))
        {
            ULONG len = AROS_LONG2BE(chunk->rc_Length);

            if(len > sizeof(*c) - 8)
                len = sizeof(*c) - 8;
            CopyMem(((UBYTE *) chunk) + 8, ((UBYTE *) c) + 8, len);
            memset(chunk, 0, len + 8);              /* holds the PMK */
            psdFreeVec(chunk);
            found = TRUE;
        }
    }
    Permit();
    if(c->rc_SsidLen > 32)
        c->rc_SsidLen = 0;
    return found;
}

BOOL rtw_settings_write(struct Library *ps, const char *devid, const struct RtwCfg *c)
{
    APTR pic;

    if(!devid || !devid[0])
        return FALSE;
    if(!(pic = psdGetUsbDevCfg((STRPTR) RTW_CLASS_NAME, (STRPTR) devid, NULL)))
    {
        psdSetUsbDevCfg((STRPTR) RTW_CLASS_NAME, (STRPTR) devid, NULL, NULL);
        pic = psdGetUsbDevCfg((STRPTR) RTW_CLASS_NAME, (STRPTR) devid, NULL);
    }
    /* this writes all of the stack's prefs, so other unsaved prefs editor
       changes are saved too (cdceth.class does the same) */
    return pic && psdAddCfgEntry(pic, (APTR) c) && rtw_stack_save_prefs();
}

BOOL rtw_settings_is_net(const struct RtwCfg *c, const char *ssid)
{
    ULONG n = strlen(ssid);

    return n && c->rc_SsidLen == n && !memcmp(c->rc_Ssid, ssid, n);
}

BOOL rtw_settings_has_key(const struct RtwCfg *c, const char *ssid)
{
    return (c->rc_Flags & RTWCF_PMK) && rtw_settings_is_net(c, ssid);
}
