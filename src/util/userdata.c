#include "util/userdata.h"
#include "util/log.h"
#include "util/paths.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define USERS_DIR "users"
#define OWNER_FILE "owner"
/* Who adopts the older files, and whether that has finished. Two files, each
 * written once and never replaced, so there is no moment at which an
 * interrupted rewrite could leave the claim looking unmade. */
#define CLAIM_FILE USERS_DIR "/legacy-claim"
#define DONE_FILE USERS_DIR "/legacy-done"

/* Marks, made as directories so each is one operation. The first stops any new
 * claim; the second stops one profile adopting a sign-in. */
#define QUARANTINE_MARK USERS_DIR "/legacy-quarantine"
/* The older sign-in has been taken over or wiped. Anything that appears in the
 * data directory after this was written by an older build, and is left alone. */
#define SIGNIN_OVER_MARK USERS_DIR "/legacy-signin-over"
#define REFUSED_MARK "legacy-refused"

#define OWNER_TAG "cobalt-owner 1"
#define CLAIM_TAG "cobalt-claim 1"

/*
 * What an older build kept in the data directory and is now per user, in the
 * order it moves. device.key goes before session.dat: a session that arrives
 * without its key cannot be read, and Cobalt clears a session it cannot read.
 */
#define KEY_FILE "device.key"
#define SESSION_FILE "session.dat"
#define SESSION_TMP_FILE "session.dat.tmp"

static bool
is_signin(const char *name)
{
   return strcmp(name, KEY_FILE) == 0 || strcmp(name, SESSION_FILE) == 0 ||
          strcmp(name, SESSION_TMP_FILE) == 0;
}

static const char *const PERSONAL_FILES[] = {
   KEY_FILE,       SESSION_TMP_FILE, SESSION_FILE,   "settings.dat",
   "queue.dat",
   "queue.dat.bad", "drafts.dat", "drafts.dat.bad", "postlang.txt",
};
#define PERSONAL_COUNT (sizeof(PERSONAL_FILES) / sizeof(PERSONAL_FILES[0]))

typedef enum {
   ID_FILE_ABSENT,
   ID_FILE_OK,
   ID_FILE_BAD,
} id_file_result;

static cobalt_userdata_state s_state = COBALT_USERDATA_UNSET;
static int s_profile = -1;
static uint32_t s_user = 0;
static bool s_held = false;
static bool s_claim_failed = false;
static bool s_marks_fail = false;
static int (*s_rename)(const char *, const char *) = NULL;

static bool
exists(const char *path)
{
   struct stat st;
   return stat(path, &st) == 0;
}

/* Only a definite "no such file" counts: a read error is not an absence. */
static bool
absent(const char *path)
{
   struct stat st;
   errno = 0;
   return stat(path, &st) != 0 && errno == ENOENT;
}

static bool
profile_path(char *out, size_t out_size, int profile, const char *rel)
{
   char local[96];
   int n = rel ? snprintf(local, sizeof(local), USERS_DIR "/%d/%s", profile, rel)
               : snprintf(local, sizeof(local), USERS_DIR "/%d", profile);
   return n > 0 && (size_t) n < sizeof(local) &&
          cobalt_data_path(out, out_size, local);
}

/* Read "<tag> <8 hex digits>\n" and nothing else. */
static id_file_result
read_id_file(const char *path, const char *tag, uint32_t *id)
{
   FILE *f = fopen(path, "rb");
   if (!f) {
      return absent(path) ? ID_FILE_ABSENT : ID_FILE_BAD;
   }

   char buf[64];
   size_t n = fread(buf, 1, sizeof(buf) - 1, f);
   fclose(f);
   buf[n] = '\0';

   const size_t tag_len = strlen(tag);
   unsigned value = 0;
   char again[64];
   if (n <= tag_len || memcmp(buf, tag, tag_len) != 0 ||
       sscanf(buf + tag_len, " %8x", &value) != 1) {
      return ID_FILE_BAD;
   }
   snprintf(again, sizeof(again), "%s %08x\n", tag, value);
   if (strcmp(again, buf) != 0 || value == 0) {
      return ID_FILE_BAD;
   }
   *id = (uint32_t) value;
   return ID_FILE_OK;
}

/* Temporary file then rename, so the file is either whole or not there. */
static bool
write_id_file(const char *path, const char *tag, uint32_t id)
{
   char tmp[COBALT_PATH_MAX];
   int n = snprintf(tmp, sizeof(tmp), "%s.tmp", path);
   if (n <= 0 || (size_t) n >= sizeof(tmp)) {
      return false;
   }

   FILE *f = fopen(tmp, "wb");
   if (!f) {
      return false;
   }
   bool ok = fprintf(f, "%s %08x\n", tag, (unsigned) id) > 0 && fflush(f) == 0;
   if (ok) {
      (void) fsync(fileno(f));
   }
   if (fclose(f) != 0) {
      ok = false;
   }
   if (!ok || rename(tmp, path) != 0) {
      remove(tmp);
      return false;
   }
   return true;
}

static bool
has_personal_files(int profile)
{
   char path[COBALT_PATH_MAX];
   for (size_t i = 0; i < PERSONAL_COUNT; i++) {
      if (profile_path(path, sizeof(path), profile, PERSONAL_FILES[i]) &&
          exists(path)) {
         return true;
      }
   }
   return false;
}

/*
 * This user's directory if they have one, otherwise the lowest number that is
 * either unused or an empty leftover with no owner. A directory with an owner
 * file that does not parse, or with files and no owner, is never taken: it is
 * somebody's.
 */
static int
find_profile(uint32_t user_id)
{
   char path[COBALT_PATH_MAX];
   int free_profile = -1;

   for (int i = 0; i < COBALT_USERDATA_MAX_PROFILES; i++) {
      if (!profile_path(path, sizeof(path), i, NULL)) {
         return -1;
      }
      if (!exists(path)) {
         if (free_profile < 0) {
            free_profile = i;
         }
         continue;
      }

      uint32_t owner = 0;
      if (!profile_path(path, sizeof(path), i, OWNER_FILE)) {
         return -1;
      }
      switch (read_id_file(path, OWNER_TAG, &owner)) {
         case ID_FILE_OK:
            if (owner == user_id) {
               return i;
            }
            break;
         case ID_FILE_ABSENT:
            if (free_profile < 0 && !has_personal_files(i)) {
               free_profile = i;
            }
            break;
         case ID_FILE_BAD:
         default:
            break;
      }
   }

   if (free_profile < 0 ||
       !profile_path(path, sizeof(path), free_profile, NULL)) {
      return -1;
   }
   if (!exists(path) && mkdir(path, 0777) != 0) {
      return -1;
   }
   if (!profile_path(path, sizeof(path), free_profile, OWNER_FILE) ||
       !write_id_file(path, OWNER_TAG, user_id)) {
      return -1;
   }
   return free_profile;
}

/* Move one older file in. True if nothing is left to do for it. */
static bool
move_file(const char *name, int profile)
{
   char from[COBALT_PATH_MAX];
   char to[COBALT_PATH_MAX];
   if (!cobalt_data_path(from, sizeof(from), name) ||
       !profile_path(to, sizeof(to), profile, name)) {
      return false;
   }
   if (absent(from)) {
      return true;
   }
   /* What the user already has wins; the older file is left where it is. An
    * older sign-in left behind like that still has to go when they sign out,
    * so it keeps the adoption pending. */
   /* Except a key with no session beside it, finished or not: it seals
    * nothing, and keeping it would strand the older sign-in for good. */
   if (strcmp(name, KEY_FILE) == 0 && exists(to)) {
      char session[COBALT_PATH_MAX];
      char older[COBALT_PATH_MAX];
      if (profile_path(session, sizeof(session), profile, SESSION_FILE) &&
          absent(session) &&
          profile_path(session, sizeof(session), profile, SESSION_TMP_FILE) &&
          absent(session) &&
          ((cobalt_data_path(older, sizeof(older), SESSION_FILE) &&
            exists(older)) ||
           (cobalt_data_path(older, sizeof(older), SESSION_TMP_FILE) &&
            exists(older)))) {
         (void) remove(to); /* rename() does not replace a file on FAT */
      }
   }
   if (exists(to)) {
      return !is_signin(name);
   }
   /* The loader prefers a temporary file, so an older one must not land beside
    * a session this user already has. */
   if (strcmp(name, SESSION_TMP_FILE) == 0) {
      char newer[COBALT_PATH_MAX];
      if (!profile_path(newer, sizeof(newer), profile, SESSION_FILE) ||
          !absent(newer)) {
         return false;
      }
   }
   if (strcmp(name, SESSION_FILE) == 0 || strcmp(name, SESSION_TMP_FILE) == 0) {
      char key[COBALT_PATH_MAX];
      if (!cobalt_data_path(key, sizeof(key), KEY_FILE) || !absent(key)) {
         return false; /* its key has not moved, so it stays with its key */
      }
   }
   /* A newer unfinished save goes first, or this one would strand it. */
   if (strcmp(name, SESSION_FILE) == 0) {
      char unfinished[COBALT_PATH_MAX];
      if (!cobalt_data_path(unfinished, sizeof(unfinished), SESSION_TMP_FILE) ||
          !absent(unfinished)) {
         return false;
      }
   }
   int (*move)(const char *, const char *) = s_rename ? s_rename : rename;
   if (move(from, to) != 0) {
      COBALT_LOGW("userdata: could not move %s into profile %d", name, profile);
      return false;
   }
   COBALT_LOGI("userdata: moved %s into profile %d", name, profile);
   return true;
}

/* Whether the data directory holds, or may hold, an older sign-in. */
static bool
legacy_present(void)
{
   static const char *const NAMES[] = { KEY_FILE, SESSION_FILE,
                                        SESSION_TMP_FILE };
   char path[COBALT_PATH_MAX];
   for (size_t i = 0; i < sizeof(NAMES) / sizeof(NAMES[0]); i++) {
      if (cobalt_data_path(path, sizeof(path), NAMES[i]) && !absent(path)) {
         return true;
      }
   }
   return false;
}

/* 1 there, 0 not, -1 the card would not say. */
static int
mark_state(const char *rel)
{
   char path[COBALT_PATH_MAX];
   struct stat st;
   if (!cobalt_data_path(path, sizeof(path), rel)) {
      return -1;
   }
   errno = 0;
   if (stat(path, &st) == 0) {
      return 1;
   }
   return errno == ENOENT ? 0 : -1;
}

/* The same, for whether there is still an older sign-in to take over. */
static int
done_state(void)
{
   const int all = mark_state(DONE_FILE);
   const int signin = mark_state(SIGNIN_OVER_MARK);
   if (all == 1 || signin == 1) {
      return 1;
   }
   return (all < 0 || signin < 0) ? -1 : 0;
}

/* A sign-in an older build wrote is still in the data directory, or may be. */
static bool
signin_waiting(void)
{
   static const char *const NAMES[] = { SESSION_FILE, SESSION_TMP_FILE };
   char path[COBALT_PATH_MAX];
   for (size_t i = 0; i < sizeof(NAMES) / sizeof(NAMES[0]); i++) {
      if (cobalt_data_path(path, sizeof(path), NAMES[i]) && !absent(path)) {
         return true;
      }
   }
   return false;
}

static bool
has_own_signin(void)
{
   /* Not the temporary file: a half-finished take-over leaves one of those
    * with the session it belongs to still to move. */
   static const char *const NAMES[] = { SESSION_FILE };
   char path[COBALT_PATH_MAX];
   for (size_t i = 0; i < sizeof(NAMES) / sizeof(NAMES[0]); i++) {
      if (profile_path(path, sizeof(path), s_profile, NAMES[i]) &&
          !absent(path)) {
         return true;
      }
   }
   return false;
}

static id_file_result
read_claim(uint32_t *claimant)
{
   char path[COBALT_PATH_MAX];
   if (!cobalt_data_path(path, sizeof(path), CLAIM_FILE)) {
      return ID_FILE_BAD;
   }
   return read_id_file(path, CLAIM_TAG, claimant);
}

static bool
quarantined(void)
{
   char path[COBALT_PATH_MAX];
   return cobalt_data_path(path, sizeof(path), QUARANTINE_MARK) && !absent(path);
}

static bool
refused(void)
{
   char path[COBALT_PATH_MAX];
   return profile_path(path, sizeof(path), s_profile, REFUSED_MARK) &&
          !absent(path);
}

static bool
make_mark(const char *path)
{
   return !s_marks_fail && (mkdir(path, 0777) == 0 || !absent(path));
}

/* This profile no longer adopts a sign-in by itself. */
static bool
refuse_mine(void)
{
   char path[COBALT_PATH_MAX];
   return profile_path(path, sizeof(path), s_profile, REFUSED_MARK) &&
          make_mark(path);
}

/* Both marks, each tried whatever happens to the other. */
static bool
quarantine(void)
{
   char path[COBALT_PATH_MAX];
   const bool all = cobalt_data_path(path, sizeof(path), QUARANTINE_MARK) &&
                    make_mark(path);
   const bool mine =
      profile_path(path, sizeof(path), s_profile, REFUSED_MARK) &&
      make_mark(path);
   if (!all || !mine) {
      COBALT_LOGW("userdata: the older sign-in could not be marked as held");
   }
   return all && mine;
}

static void
claim_failed(void)
{
   if (legacy_present()) {
      s_claim_failed = true;
      (void) quarantine();
   }
}

static bool refuse_mine(void);

void
cobalt_userdata_close_legacy_signin(void)
{
   char path[COBALT_PATH_MAX];
   if (!cobalt_data_path(path, sizeof(path), SIGNIN_OVER_MARK) || !make_mark(path)) {
      COBALT_LOGW("userdata: could not record that the older sign-in is finished with");
   }
}

static void
adopt_older_files(uint32_t user_id, int profile)
{
   char claim[COBALT_PATH_MAX];
   char done[COBALT_PATH_MAX];
   if (!cobalt_data_path(claim, sizeof(claim), CLAIM_FILE) ||
       !cobalt_data_path(done, sizeof(done), DONE_FILE) ||
       mark_state(DONE_FILE) != 0) {
      return;
   }

   uint32_t claimant = 0;
   switch (read_claim(&claimant)) {
      case ID_FILE_ABSENT:
         /* After a failure nobody new is named owner: it cannot be known. */
         if (quarantined() || refused()) {
            return;
         }
         if (!write_id_file(claim, CLAIM_TAG, user_id)) {
            COBALT_LOGW("userdata: could not record who adopts the older files");
            claim_failed();
            return;
         }
         break;
      case ID_FILE_OK:
         if (claimant != user_id) {
            return;
         }
         break;
      case ID_FILE_BAD:
      default:
         COBALT_LOGW("userdata: %s cannot be read; older files are left alone",
                     CLAIM_FILE);
         claim_failed();
         return;
   }

   /* A sign-in of this user's own stands; an older one must not take its place
    * if theirs is later cleared. */
   const int over = mark_state(SIGNIN_OVER_MARK);
   if (over == 0 && has_own_signin() && signin_waiting() && !refuse_mine()) {
      COBALT_LOGW("userdata: the replaced older sign-in could not be marked");
   }
   const bool no_signin = over != 0 || refused();
   bool all = true;
   for (size_t i = 0; i < PERSONAL_COUNT; i++) {
      if (no_signin && is_signin(PERSONAL_FILES[i])) {
         char from[COBALT_PATH_MAX];
         /* Once it is over, what is there is not this take-over's business. */
         if (over != 1 &&
             (!cobalt_data_path(from, sizeof(from), PERSONAL_FILES[i]) ||
              !absent(from))) {
            all = false;
         }
         continue;
      }
      all = move_file(PERSONAL_FILES[i], profile) && all;
   }
   if (over == 0 && !signin_waiting()) {
      cobalt_userdata_close_legacy_signin();
   }
   if (all) {
      (void) write_id_file(done, CLAIM_TAG, user_id);
   }
}

void
cobalt_userdata_refresh_held(void)
{
   s_held = false;
   if (s_state != COBALT_USERDATA_READY || done_state() == 1 || !legacy_present()) {
      return;
   }
   uint32_t claimant = 0;
   switch (read_claim(&claimant)) {
      case ID_FILE_OK:
         s_held = claimant == s_user && (refused() || done_state() < 0);
         break;
      case ID_FILE_ABSENT:
         s_held = s_claim_failed || refused() || quarantined();
         break;
      case ID_FILE_BAD:
      default:
         s_held = true;
         break;
   }
}

cobalt_legacy_signin
cobalt_userdata_legacy_sign_out(void)
{
   if (s_state != COBALT_USERDATA_READY) {
      return COBALT_LEGACY_LEAVE;
   }
   const int done = done_state();
   if (done == 1 || !legacy_present()) {
      return COBALT_LEGACY_LEAVE;
   }
   uint32_t claimant = 0;
   if (read_claim(&claimant) == ID_FILE_OK) {
      if (claimant != s_user) {
         return COBALT_LEGACY_LEAVE;
      }
      if (done == 0) {
         /* Marked before anything is wiped, so that losing power part way
          * through cannot bring back what is left. */
         if (!refuse_mine()) {
            COBALT_LOGW("userdata: the older sign-in could not be marked before wiping");
         }
         return COBALT_LEGACY_OWNED;
      }
   }
   return quarantine() ? COBALT_LEGACY_HELD : COBALT_LEGACY_UNSAFE;
}

void
cobalt_userdata_supersede_legacy(void)
{
   static const char *const NAMES[] = { SESSION_FILE, SESSION_TMP_FILE };
   uint32_t claimant = 0;
   if (s_state != COBALT_USERDATA_READY || done_state() == 1 ||
       read_claim(&claimant) != ID_FILE_OK || claimant != s_user) {
      return;
   }
   char path[COBALT_PATH_MAX];
   for (size_t i = 0; i < sizeof(NAMES) / sizeof(NAMES[0]); i++) {
      if (cobalt_data_path(path, sizeof(path), NAMES[i]) && !absent(path)) {
         if (!refuse_mine()) {
            COBALT_LOGW("userdata: the replaced older sign-in could not be marked");
         }
         cobalt_userdata_refresh_held();
         return;
      }
   }
}

bool
cobalt_userdata_legacy_held(void)
{
   return s_held;
}

bool
cobalt_userdata_key_seals_legacy(void)
{
   char path[COBALT_PATH_MAX];
   uint32_t claimant = 0;
   if (s_state != COBALT_USERDATA_READY || done_state() == 1 ||
       (read_claim(&claimant) == ID_FILE_OK && claimant != s_user) ||
       !cobalt_data_path(path, sizeof(path), KEY_FILE) || !absent(path)) {
      return false;
   }
   return (cobalt_data_path(path, sizeof(path), SESSION_FILE) && !absent(path)) ||
          (cobalt_data_path(path, sizeof(path), SESSION_TMP_FILE) &&
           !absent(path));
}

void
cobalt_userdata_set_marks_fail_for_test(bool fail)
{
   s_marks_fail = fail;
}

cobalt_userdata_state
cobalt_userdata_init(uint32_t user_id)
{
   s_profile = -1;
   s_user = user_id;
   s_held = false;
   s_claim_failed = false;

   if (user_id == 0) {
      COBALT_LOGW("userdata: console user not identified; nothing personal "
                  "will be read or saved");
      s_state = COBALT_USERDATA_NO_USER;
      return s_state;
   }

   char users[COBALT_PATH_MAX];
   if (!cobalt_data_path(users, sizeof(users), USERS_DIR) ||
       (!exists(users) && mkdir(users, 0777) != 0)) {
      COBALT_LOGW("userdata: no writable per-user storage");
      s_state = COBALT_USERDATA_NO_STORAGE;
      return s_state;
   }

   const int profile = find_profile(user_id);
   if (profile < 0) {
      COBALT_LOGW("userdata: no profile directory could be claimed");
      s_state = COBALT_USERDATA_NO_STORAGE;
      return s_state;
   }

   s_profile = profile;
   s_state = COBALT_USERDATA_READY;
   COBALT_LOGI("userdata: using profile %d", profile);
   adopt_older_files(user_id, profile);
   cobalt_userdata_refresh_held();
   return s_state;
}

cobalt_userdata_state
cobalt_userdata_status(void)
{
   return s_state;
}

int
cobalt_userdata_profile(void)
{
   return s_profile;
}

bool
cobalt_user_path(char *out, size_t out_size, const char *rel)
{
   if (s_state != COBALT_USERDATA_READY || !rel || rel[0] == '\0') {
      return false;
   }
   return profile_path(out, out_size, s_profile, rel);
}

void
cobalt_userdata_set_rename_for_test(int (*fn)(const char *, const char *))
{
   s_rename = fn;
}
