#pragma once

/*
 * Who is using the console. Implemented in cpp/console_user.cpp, because the
 * accounts library's public header is C++ only; Wii U builds only.
 */

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * The console's persistent ID for the current user, or 0 if it cannot be read.
 * It identifies a person on this console: hand it to cobalt_userdata_init() and
 * never log or display it.
 */
uint32_t cobalt_console_user_id(void);

#ifdef __cplusplus
}
#endif
