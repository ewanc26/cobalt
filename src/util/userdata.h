#pragma once

/*
 * Per-user storage: which directory on the card belongs to the Wii U user who
 * is running Cobalt.
 *
 * One console has several users and one SD card, so anything personal (the
 * sign-in and its device key, settings, drafts, the send queue, the post
 * language) lives under users/<n>/ in the data directory. What is a property of
 * the installation stays beside it: the entropy seed, the log and the images
 * folder. The seed in particular must never be copied per user, because two
 * generators started from one seed produce the same output.
 *
 * The directory number is Cobalt's own. The console's user ID is written only
 * into the small owner file inside that directory, so no path, log line or
 * screen ever carries it.
 *
 * When the user cannot be identified there is no per-user directory at all:
 * cobalt_user_path() fails, so nothing personal is read or written. A shared
 * fallback directory would hand one unidentified person's sign-in to the next.
 *
 * Files left by an older build in the data directory itself are moved to the
 * first user who runs a build with this in it, once.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A console holds 12 users; the rest is room for deleted and recreated ones. */
#define COBALT_USERDATA_MAX_PROFILES 32

typedef enum {
   COBALT_USERDATA_UNSET = 0, /* cobalt_userdata_init() has not run */
   COBALT_USERDATA_READY,
   COBALT_USERDATA_NO_USER,    /* the console did not say who is playing */
   COBALT_USERDATA_NO_STORAGE, /* no directory could be made or claimed */
} cobalt_userdata_state;

/*
 * Choose this user's directory, creating it if needed, and adopt any files an
 * older build left behind. `user_id` is the console's persistent ID for the
 * current user, or 0 if it could not be read. Call once, before anything reads
 * a per-user file and before any other thread starts.
 */
cobalt_userdata_state cobalt_userdata_init(uint32_t user_id);

cobalt_userdata_state cobalt_userdata_status(void);

/* The directory number in use, or -1. Safe to show and to log. */
int cobalt_userdata_profile(void);

/* cobalt_data_path() for a file that belongs to the current user. */
bool cobalt_user_path(char *out, size_t out_size, const char *rel);

/*
 * True while this user is the one adopting the older files and some have not
 * moved yet, including an older sign-in left beside one they made since.
 * Signing out has to wipe the old credentials too in that case, or a later
 * boot would move them in and sign the user back in.
 */
bool cobalt_userdata_adoption_pending(void);

/* Test seam: replace rename() during adoption. NULL restores it. */
void cobalt_userdata_set_rename_for_test(int (*fn)(const char *, const char *));

#ifdef __cplusplus
}
#endif
