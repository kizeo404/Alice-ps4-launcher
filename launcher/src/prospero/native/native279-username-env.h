/* SPDX-License-Identifier: LGPL-2.1-or-later */
#ifndef NATIVE279_USERNAME_ENV_H
#define NATIVE279_USERNAME_ENV_H
#include "pw_wine_start.h"
/* Adds exactly one reserved name entry after removing case-insensitive profile
 * duplicates. On capacity/argument failure, leaves the array/count unchanged.
 * value must remain alive until Wine reads its environment (static in main).
 */
int pw_blur_name_export(PwWineStartEnv *env,uint32_t *count,size_t capacity,const char *value);
#endif
