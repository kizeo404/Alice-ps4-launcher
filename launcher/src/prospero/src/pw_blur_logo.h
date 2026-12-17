/* SPDX-License-Identifier: LGPL-2.1-or-later
 * PLACEHOLDER. The real prospero/src/pw_blur_logo.h is a 412x212 RGB bitmap
 * of the Blur box art (sha256 6f3394cf33f9280ae5a7780b52c70059d0d97dca1fe4369a6ab41cbe20343bcf)
 * and is deliberately not published. This title runs PW_FIXED_PROFILE, so
 * pw_launcher_render never draws it; only the symbol shape must exist. */
#ifndef PW_BLUR_LOGO_H
#define PW_BLUR_LOGO_H
#include <stdint.h>
#define PW_BLUR_LOGO_W 412
#define PW_BLUR_LOGO_H 212
static const uint8_t pw_blur_logo[PW_BLUR_LOGO_W * PW_BLUR_LOGO_H * 3] = { 0 };
#endif
