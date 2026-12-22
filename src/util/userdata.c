#include "util/userdata.h"
#include "util/log.h"
#include "util/paths.h"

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

#define OWNER_TAG "cobalt-owner 1"
#define CLAIM_TAG "cobalt-claim 1"

/*
 * What an older build kept in the data directory and is now per user, in the
 * order it moves. device.key goes before session.dat: a session that arrives
 * without its key cannot be read, and Cobalt clears a session it cannot read.
 */
#define KEY_FILE "device.key"
#define SESSION_FILE "session.dat"

static const char *const PERSONAL_FILES[] = {
   KEY_FILE,       SESSION_FILE, "settings.dat",   "queue.dat",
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
static bool s_pending = false;
static int (*s_rename)(const char *, const char *) = NULL;

static bool
exists(const char *path)
{
   struct stat st;
   return stat(path, &st) == 0;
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
      return exists(path) ? ID_FILE_BAD : ID_FILE_ABSENT;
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
   if (!exists(from)) {
      return true;
   }
   /* What the user already has wins; the older file is left where it is. An
    * older sign-in left behind like that still has to go when they sign out,
    * so it keeps the adoption pending. */
   if (exists(to)) {
      return strcmp(name, KEY_FILE) != 0 && strcmp(name, SESSION_FILE) != 0;
   }
   if (strcmp(name, SESSION_FILE) == 0) {
      char key[COBALT_PATH_MAX];
      if (!cobalt_data_path(key, sizeof(key), KEY_FILE) || exists(key)) {
         return false; /* its key has not moved, so it stays with its key */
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

static void
adopt_older_files(uint32_t user_id, int profile)
{
   char claim[COBALT_PATH_MAX];
   char done[COBALT_PATH_MAX];
   if (!cobalt_data_path(claim, sizeof(claim), CLAIM_FILE) ||
       !cobalt_data_path(done, sizeof(done), DONE_FILE) || exists(done)) {
      return;
   }

   uint32_t claimant = 0;
   switch (read_id_file(claim, CLAIM_TAG, &claimant)) {
      case ID_FILE_ABSENT:
         if (!write_id_file(claim, CLAIM_TAG, user_id)) {
            COBALT_LOGW("userdata: could not record who adopts the older files");
            /* Still theirs to wipe on sign-out, or a later boot that does
             * record it would sign them back in. */
            s_pending = true;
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
         COBALT_LOGW("userdata: %s is damaged; older files are left alone",
                     CLAIM_FILE);
         return;
   }

   bool all = true;
   for (size_t i = 0; i < PERSONAL_COUNT; i++) {
      all = move_file(PERSONAL_FILES[i], profile) && all;
   }
   if (all && write_id_file(done, CLAIM_TAG, user_id)) {
      return;
   }
   s_pending = true;
}

cobalt_userdata_state
cobalt_userdata_init(uint32_t user_id)
{
   s_profile = -1;
   s_pending = false;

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

bool
cobalt_userdata_adoption_pending(void)
{
   return s_pending;
}

void
cobalt_userdata_set_rename_for_test(int (*fn)(const char *, const char *))
{
   s_rename = fn;
}
