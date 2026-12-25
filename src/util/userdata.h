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
 * first user who runs a build with this in it, once. A sign-in whose owner
 * cannot be verified is not moved; see below.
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
 * The older sign-in still in the data directory is wiped only when the claim,
 * read at that moment, names this user. If the claim cannot be read or written
 * the sign-in is left where it is, marked so it is not adopted automatically,
 * and only removing the marks by hand brings it back.
 */
typedef enum {
   COBALT_LEGACY_LEAVE = 0, /* none there, or it is someone else's */
   COBALT_LEGACY_OWNED,     /* proven this user's: signing out wipes it */
   COBALT_LEGACY_HELD,      /* owner unverified: left, and marked */
   COBALT_LEGACY_UNSAFE,    /* owner unverified, and it could not be marked */
} cobalt_legacy_signin;

/* For an explicit sign-out only: it marks an unverified sign-in. */
cobalt_legacy_signin cobalt_userdata_legacy_sign_out(void);

/* The older sign-in has been taken over or wiped, for good. */
void cobalt_userdata_close_legacy_signin(void);

/* This user now has a sign-in of their own, so an older one still waiting must
 * not come back by itself if theirs is later cleared. */
void cobalt_userdata_supersede_legacy(void);

/* An older sign-in is on the card and was not given to this user because it
 * could not be verified. Cheap: worked out at start-up and after sign-out. */
bool cobalt_userdata_legacy_held(void);
void cobalt_userdata_refresh_held(void);

/* A take-over not yet finished is holding back older drafts, a queue or
 * settings, with or without a sign-in beside them. Worked out with the above. */
bool cobalt_userdata_legacy_files_held(void);

/* An older sign-in that should not come back by itself could not be marked, so
 * it may be adopted again. */
bool cobalt_userdata_legacy_may_return(void);

/* This user's device.key may be the only one that opens an older session still
 * in the data directory, so clearing this user's sign-in must keep it. A key in
 * the data directory does not show otherwise: it may be somebody else's. */
bool cobalt_userdata_key_seals_legacy(void);

/* Move these files from this user's folder into a new numbered folder inside
 * it, for material that cannot be shown to be safe to erase, with a copy of
 * `copy_only` (or NULL), which stays. Files that are not there are skipped.
 * False, with nothing erased, if they could not all be kept. */
bool cobalt_userdata_keep_aside(const char *const *names, size_t count,
                               const char *copy_only);

/* This user's folder holds a session that was kept aside like that. */
bool cobalt_userdata_has_kept(void);

/* Test seam: make the marks fail to write. */
void cobalt_userdata_set_marks_fail_for_test(bool fail);

/* Test seam: replace rename() where records such as the claim are written. */
void cobalt_userdata_set_record_rename_for_test(int (*fn)(const char *,
                                                          const char *));

/* Test seam: replace rename() during adoption. NULL restores it. */
void cobalt_userdata_set_rename_for_test(int (*fn)(const char *, const char *));

#ifdef __cplusplus
}
#endif
