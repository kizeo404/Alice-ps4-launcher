/* SPDX-License-Identifier: LGPL-2.1-or-later */
#ifndef NATIVE273_USERNAME_H
#define NATIVE273_USERNAME_H
#include <stddef.h>
#include <stdint.h>

enum { PW_BLUR_NAME_UTF8_CAP=65, PW_BLUR_NAME_UTF16_CAP=17, PW_BLUR_NAME_SCALARS=16 };
enum { PW_BLUR_NAME_NEEDS_ENTRY=0, PW_BLUR_NAME_LOCAL=1, PW_BLUR_NAME_FALLBACK=2 };
typedef struct PwBlurNameOps {
    int32_t (*foreground)(int32_t *user);
    int32_t (*username)(int32_t user, char *out, size_t capacity);
} PwBlurNameOps;
typedef struct PwBlurName {
    char utf8[PW_BLUR_NAME_UTF8_CAP];
    uint16_t utf16[PW_BLUR_NAME_UTF16_CAP];
    size_t bytes, units, scalars;
    int32_t user_id, foreground_rc, username_rc;
    int source;
} PwBlurName;

/* Input includes NUL within extent; no truncation/replacement of malformed UTF8.
 * Returns 1 for a valid nonblank name, 0 otherwise. Clears all output on failure.
 * This validates the provider encoding, not the game's ANSI/font capabilities.
 */
int pw_blur_name_validate(const char *text, size_t extent, PwBlurName *out);
/* Existing pad/lifecycle owns UserService init/terminate. No service ownership,
 * account/network operations or prefix/environment changes are performed here.
 * A persisted editable fallback is considered only if the local name fails.
 */
int pw_blur_name_select(const PwBlurNameOps *ops, const char *fallback,
                        size_t fallback_extent, PwBlurName *out);
/* Bounded editable UTF8 line codec for a FUTURE launcher-owned per-local-user
 * file outside the Wine prefix. No disk writes/UI are implemented by this core.
 */
int pw_blur_name_fallback_decode(const void *bytes, size_t size, PwBlurName *out);
int pw_blur_name_fallback_encode(const PwBlurName *name, char *out, size_t capacity, size_t *size);
int pw_blur_name_from_orbis(const char *fallback, size_t extent, PwBlurName *out);
#endif
