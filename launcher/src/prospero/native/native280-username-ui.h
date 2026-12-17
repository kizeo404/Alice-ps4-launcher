/* SPDX-License-Identifier: LGPL-2.1-or-later */
#ifndef NATIVE280_USERNAME_UI_H
#define NATIVE280_USERNAME_UI_H
#include "native279-username.h"
#include "pw_osk_ps5.h"

enum { PW_BLUR_SETUP_ERROR=-1,PW_BLUR_SETUP_WAIT=0,PW_BLUR_SETUP_READY=1,PW_BLUR_SETUP_CANCELLED=2 };
enum { PW_BLUR_NAME_FILE_OK=0,PW_BLUR_NAME_FILE_MISSING=1,PW_BLUR_NAME_FILE_INVALID=2 };
enum { PW_BLUR_SETUP_LOCAL=1,PW_BLUR_SETUP_SAVED=2,PW_BLUR_SETUP_ENTERED=3 };
typedef struct PwBlurNameSetupOps {
    void *context;
    /* Load: OK/MISSING/INVALID, negative on access/IO/unknown state. Save must
     * atomically publish and reread exactly before returning success. */
    int (*load)(void *context,int32_t user,char *text,size_t capacity);
    int (*save)(void *context,int32_t user,const char *text);
    /* Optional qualified policy; NULL uses conservative portable ASCII names.
     * Returning nonzero promises exact original-game callback compatibility. */
    int (*compatible)(const PwBlurName *name);
} PwBlurNameSetupOps;
typedef struct PwBlurNameSetup {
    PwBlurNameSetupOps ops;
    PwOskPs5 *osk;
    PwBlurName selected;
    PwOskPs5Param param;
    uint16_t text[PW_OSK_PS5_TEXT];
    int state,source,error,owns_dialog;
    int32_t user;
    unsigned polls,attempts;
    const char *message;
} PwBlurNameSetup;

/* Native policy accepted by coordinator: A-Z/a-z, digits, dot, underscore,
 * hyphen; 1..16 bytes; no leading/trailing dot. UID, never typed text, keys IO. */
int pw_blur_name_portable(const PwBlurName *name);
/* Existing UserService/OSK lifecycle owns initialization and preloaded modules.
 * No SDK/account/network or save/prefix mutation is done by this state machine.
 * force_edit permits editing an existing fallback; normal call passes0. */
int pw_blur_name_setup_begin(PwBlurNameSetup *setup,const PwBlurName *local,
                             PwOskPs5 *osk,const PwBlurNameSetupOps *ops,int force_edit);
int pw_blur_name_setup_poll(PwBlurNameSetup *setup);
void pw_blur_name_setup_close(PwBlurNameSetup *setup);

enum { PW_BLUR_NAME_PATH=768,PW_BLUR_NAME_DISK_MAX=65 };
typedef struct PwBlurNameFile {
    char directory[PW_BLUR_NAME_PATH],path[PW_BLUR_NAME_PATH];
    unsigned char before[PW_BLUR_NAME_DISK_MAX];
    size_t before_size;
    int32_t user;
    int loaded,before_exists,last_error;
    unsigned serial;
} PwBlurNameFile;
/* Derived namespace library_root/player-names/<8hex-local-uid>.txt only. */
int pw_blur_name_file_init(PwBlurNameFile *file,const char *library_root,int32_t user);
int pw_blur_name_file_load(void *context,int32_t user,char *text,size_t capacity);
int pw_blur_name_file_save(void *context,int32_t user,const char *text);
#endif
