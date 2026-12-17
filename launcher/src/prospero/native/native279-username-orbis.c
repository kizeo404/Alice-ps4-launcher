/* SPDX-License-Identifier: LGPL-2.1-or-later */
#include "native279-username.h"
#include <orbis/UserService.h>

/* Use the same foreground local user selection as current pad/HID startup.
 * Existing lifecycle owns service init/terminate. Never pick a random logged-in
 * user, query an NP identity, or rename the Wine account/home to obtain a label.
 */
int pw_blur_name_from_orbis(const char *fallback,size_t extent,PwBlurName *out)
{
    static const PwBlurNameOps ops={sceUserServiceGetForegroundUser,sceUserServiceGetUserName};
    return pw_blur_name_select(&ops,fallback,extent,out);
}
