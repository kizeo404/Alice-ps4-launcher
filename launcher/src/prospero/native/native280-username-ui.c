/* SPDX-License-Identifier: LGPL-2.1-or-later */
#include "native280-username-ui.h"
#include <string.h>

static const uint16_t title[]={ 'P','l','a','y','e','r',' ','n','a','m','e',0 };
static const uint16_t hint[]={ '1','-','1','6',' ','l','e','t','t','e','r','s',',',' ','n','u','m','b','e','r','s',',',' ','.',' ','_',' ','-',0 };

int pw_blur_name_portable(const PwBlurName *name)
{
    if(!name || !name->bytes || name->bytes>16 || name->utf8[0]=='.' || name->utf8[name->bytes-1]=='.')return 0;
    for(size_t i=0;i<name->bytes;++i) {
        unsigned char c=(unsigned char)name->utf8[i];
        if(!((c>='a' && c<='z') || (c>='A' && c<='Z') || (c>='0' && c<='9') || c=='_' || c=='-' || c=='.'))return 0;
    }
    return name->utf8[name->bytes]==0;
}
static int valid(PwBlurNameSetup *s,const char *text,size_t capacity,PwBlurName *out)
{
    return pw_blur_name_validate(text,capacity,out) &&
        (s->ops.compatible?s->ops.compatible(out):pw_blur_name_portable(out));
}
static int finish_dialog(PwBlurNameSetup *s)
{
    int rc=0;
    if(s->owns_dialog) {
        s->owns_dialog=0;s->osk->showing=0;
        rc=s->osk->dialog_term();
    }
    return rc;
}
static int failed(PwBlurNameSetup *s,int error,const char *message)
{
    (void)finish_dialog(s);s->state=PW_BLUR_SETUP_ERROR;s->error=error;s->message=message;return s->state;
}
static int dialog(PwBlurNameSetup *s,const PwBlurName *prefill)
{
    PwOskPs5 *osk=s->osk;
    if(!osk || !osk->ready || osk->showing || osk->user_id!=s->user || !osk->dialog_init ||
       !osk->dialog_status || !osk->dialog_result || !osk->dialog_term)
        return failed(s,-10,"Player name setup is unavailable.");
    if(!osk->common_tried) {
        osk->common_tried=1;
        osk->common_dialog_rc=osk->ops.common_dialog_init?osk->ops.common_dialog_init():-1;
    }
    memset(s->text,0,sizeof(s->text));memset(&s->param,0,sizeof(s->param));
    if(prefill && pw_blur_name_portable(prefill))memcpy(s->text,prefill->utf16,(prefill->units+1)*sizeof(uint16_t));
    s->param.user_id=s->user;s->param.type=1; /* actual Orbis BASIC_LATIN */
    s->param.max_text_length=16;s->param.input_text_buffer=s->text;
    s->param.horizontal_alignment=s->param.vertical_alignment=1;
    s->param.title=title;s->param.placeholder=hint;
    int rc=osk->dialog_init(&s->param,NULL);
    if(rc)return failed(s,rc,"Player name setup could not open.");
    s->owns_dialog=1;osk->showing=1;s->polls=0;++s->attempts;
    s->state=PW_BLUR_SETUP_WAIT;return s->state;
}

int pw_blur_name_setup_begin(PwBlurNameSetup *s,const PwBlurName *local,PwOskPs5 *osk,
                             const PwBlurNameSetupOps *ops,int force_edit)
{
    PwBlurName check,cached;char saved[PW_BLUR_NAME_UTF8_CAP];
    if(!s || !local || !ops)return PW_BLUR_SETUP_ERROR;
    memset(s,0,sizeof(*s));s->ops=*ops;s->osk=osk;s->user=local->user_id;
    s->message="Choose your player name.";
    if(s->user<0 || local->foreground_rc!=0)return failed(s,-2,"No local user is available for player name setup.");
    if(!force_edit && local->source==PW_BLUR_NAME_LOCAL && valid(s,local->utf8,sizeof(local->utf8),&check)) {
        s->selected=*local;s->source=PW_BLUR_SETUP_LOCAL;s->state=PW_BLUR_SETUP_READY;return s->state;
    }
    if(!ops->load || !ops->save)return failed(s,-3,"Player name settings are unavailable.");
    memset(saved,0,sizeof(saved));
    int rc=ops->load(ops->context,s->user,saved,sizeof(saved));
    if(rc<0)return failed(s,rc,"Player name settings could not be read.");
    if(rc==PW_BLUR_NAME_FILE_OK && valid(s,saved,sizeof(saved),&cached)) {
        if(!force_edit) {
            s->selected=cached;s->selected.user_id=s->user;s->selected.source=PW_BLUR_NAME_FALLBACK;
            s->source=PW_BLUR_SETUP_SAVED;s->state=PW_BLUR_SETUP_READY;return s->state;
        }
        return dialog(s,&cached);
    }
    if(rc!=PW_BLUR_NAME_FILE_OK && rc!=PW_BLUR_NAME_FILE_MISSING && rc!=PW_BLUR_NAME_FILE_INVALID)
        return failed(s,-4,"Player name settings have an unknown state.");
    return dialog(s,NULL);
}

int pw_blur_name_setup_poll(PwBlurNameSetup *s)
{
    if(!s)return PW_BLUR_SETUP_ERROR;
    if(s->state!=PW_BLUR_SETUP_WAIT)return s->state;
    int status=s->osk->dialog_status();++s->polls;
    if(status==PW_OSK_PS5_RUNNING)return s->state;
    if(status==PW_OSK_PS5_NONE && s->polls<PW_OSK_PS5_GRACE_POLLS)return s->state;
    if(status!=PW_OSK_PS5_FINISHED)return failed(s,-11,"Player name setup stopped unexpectedly.");
    PwOskPs5Result result;memset(&result,0,sizeof(result));
    int rc=s->osk->dialog_result(&result),term=finish_dialog(s);
    if(rc || term)return failed(s,rc?rc:term,"Player name setup could not finish.");
    if(result.outcome==PW_OSK_PS5_CANCELLED || result.outcome==PW_OSK_PS5_ABORTED) {
        s->state=PW_BLUR_SETUP_CANCELLED;s->message="Player name setup was cancelled.";return s->state;
    }
    if(result.outcome!=PW_OSK_PS5_OK)return failed(s,-12,"Player name setup returned an unknown result.");
    char text[17];size_t length=0;
    while(length<17 && s->text[length]) {
        if(s->text[length]>127)break;
        text[length]=(char)s->text[length];++length;
    }
    PwBlurName accepted;
    if(length>=17 || s->text[length] || !length)goto invalid;
    text[length]=0;
    if(!valid(s,text,length+1,&accepted))goto invalid;
    if(s->ops.save(s->ops.context,s->user,accepted.utf8))
        return failed(s,-13,"Player name could not be saved.");
    accepted.user_id=s->user;accepted.source=PW_BLUR_NAME_FALLBACK;s->selected=accepted;
    s->source=PW_BLUR_SETUP_ENTERED;s->state=PW_BLUR_SETUP_READY;s->message="Player name saved.";return s->state;
invalid:
    s->message="Use 1-16 letters, numbers, dot, underscore or hyphen.";
    if(s->attempts>=3)return failed(s,-14,"Player name setup needs a valid name. Restart to try again.");
    return dialog(s,NULL);
}
void pw_blur_name_setup_close(PwBlurNameSetup *s)
{
    if(!s)return;
    (void)finish_dialog(s);
    if(s->state==PW_BLUR_SETUP_WAIT){s->state=PW_BLUR_SETUP_CANCELLED;s->message="Player name setup was cancelled.";}
}
