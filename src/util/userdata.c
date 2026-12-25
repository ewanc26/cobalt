#include "util/userdata.h"
#include "cache/session_store.h"
#include "util/log.h"
#include "util/paths.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define USERS_DIR "users"
#define OWNER_FILE "owner"
/* Who adopts the older files, and whether that has finished. Two files, each
 * written once and never replaced, so there is no moment at which an
 * interrupted rewrite could leave the claim looking unmade. The record of the
 * other files, below, is replaced only while there is no claim. */
#define CLAIM_FILE USERS_DIR "/legacy-claim"
/* What the drafts, queue and settings held when the claim was made. */
#define FILES_PRINT_FILE USERS_DIR "/legacy-claim-files"
#define FILES_PRINT_TAG "cobalt-claim-files 1"
#define DONE_FILE USERS_DIR "/legacy-done"

/* Marks, made as directories so each is one operation. The first stops any new
 * claim; the second stops one profile adopting a sign-in. */
#define QUARANTINE_MARK USERS_DIR "/legacy-quarantine"
/* The older sign-in has been taken over or wiped. Anything that appears in the
 * data directory after this was written by an older build, and is left alone. */
#define SIGNIN_OVER_MARK USERS_DIR "/legacy-signin-over"
#define REFUSED_MARK "legacy-refused"
/* The older files were seen to have changed since they were claimed. */
#define CHANGED_MARK USERS_DIR "/legacy-changed"

#define OWNER_TAG "cobalt-owner 1"
/* A claim also records what the older session files held. One made without
 * that record cannot say which sign-in it covers; no release wrote either. */
#define CLAIM_TAG "cobalt-claim 2"
#define CLAIM_TAG_UNPRINTED "cobalt-claim 1"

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

/* The sign-in files a claim covers, as they were when it was made. */
#define PRINTED_COUNT 3
#define PRINT_NONE UINT32_MAX

typedef struct {
   uint32_t length[PRINTED_COUNT];
   uint32_t high[PRINTED_COUNT];
   uint32_t low[PRINTED_COUNT];
} signin_print;

static cobalt_userdata_state s_state = COBALT_USERDATA_UNSET;
static int s_profile = -1;
static uint32_t s_user = 0;
static bool s_held = false;
static bool s_files_held = false;
static bool s_claim_failed = false;
static bool s_marks_fail = false;
static bool s_may_return = false;
static int (*s_rename)(const char *, const char *) = NULL;
static int (*s_record_rename)(const char *, const char *) = NULL;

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
write_whole_file(const char *path, const char *text)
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
   bool ok = fputs(text, f) >= 0 && fflush(f) == 0;
   if (ok) {
      (void) fsync(fileno(f));
   }
   if (fclose(f) != 0) {
      ok = false;
   }
   int (*move)(const char *, const char *) =
      s_record_rename ? s_record_rename : rename;
   if (!ok || move(tmp, path) != 0) {
      remove(tmp);
      return false;
   }
   return true;
}

static bool
write_id_file(const char *path, const char *tag, uint32_t id)
{
   char text[64];
   const int n = snprintf(text, sizeof(text), "%s %08x\n", tag, (unsigned) id);
   return n > 0 && (size_t) n < sizeof(text) && write_whole_file(path, text);
}

/* PRINT_NONE for a file that is not there, or, for a sign-in file, has been
 * wiped. False if it cannot be read. */
static bool
print_file(const char *name, uint32_t *length, uint32_t *high, uint32_t *low)
{
   *length = PRINT_NONE;
   *high = 0;
   *low = 0;
   char path[COBALT_PATH_MAX];
   if (!cobalt_data_path(path, sizeof(path), name)) {
      return false;
   }
   FILE *f = fopen(path, "rb");
   if (!f) {
      return absent(path);
   }
   uint64_t hash = 14695981039346656037ull; /* FNV-1a */
   uint32_t total = 0;
   unsigned char buf[256];
   size_t n;
   bool shredded = false;
   while ((n = fread(buf, 1, sizeof(buf), f)) > 0 && total < (1u << 20)) {
      if (total == 0 && n >= 16 && is_signin(name)) {
         static const unsigned char ZEROS[16];
         /* A wipe writes zeros from the start: a file it reached, even part
          * way, holds no sign-in and may be finished off. */
         shredded = memcmp(buf, ZEROS, sizeof(ZEROS)) == 0;
      }
      for (size_t i = 0; i < n; i++) {
         hash = (hash ^ buf[i]) * 1099511628211ull;
      }
      total += (uint32_t) n;
   }
   const bool ok = !ferror(f) && total < (1u << 20);
   fclose(f);
   if (ok && shredded) {
      return true; /* as if it had gone: *length is still PRINT_NONE */
   }
   *length = total;
   *high = (uint32_t) (hash >> 32);
   *low = (uint32_t) hash;
   return ok;
}

static bool
print_signin(signin_print *p)
{
   static const char *const NAMES[PRINTED_COUNT] = { SESSION_FILE,
                                                     SESSION_TMP_FILE,
                                                     KEY_FILE };
   bool ok = true;
   for (int i = 0; i < PRINTED_COUNT; i++) {
      ok = print_file(NAMES[i], &p->length[i], &p->high[i], &p->low[i]) && ok;
   }
   return ok;
}

static bool
format_claim(char *out, size_t out_size, uint32_t id, const signin_print *p)
{
   const int n = snprintf(out, out_size,
                          CLAIM_TAG " %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x\n",
                          (unsigned) id, (unsigned) p->length[0],
                          (unsigned) p->high[0], (unsigned) p->low[0],
                          (unsigned) p->length[1], (unsigned) p->high[1],
                          (unsigned) p->low[1], (unsigned) p->length[2],
                          (unsigned) p->high[2], (unsigned) p->low[2]);
   return n > 0 && (size_t) n < out_size;
}

/* Everything personal that is not the sign-in, hashed file by file. */
typedef struct {
   uint32_t length[PERSONAL_COUNT]; /* by place in PERSONAL_FILES */
   uint32_t high[PERSONAL_COUNT];
   uint32_t low[PERSONAL_COUNT];
} files_print;

static bool
format_files_print(char *out, size_t out_size, const files_print *p)
{
   size_t used = (size_t) snprintf(out, out_size, FILES_PRINT_TAG);
   for (size_t i = 0; i < PERSONAL_COUNT && used < out_size; i++) {
      if (!is_signin(PERSONAL_FILES[i])) {
         used += (size_t) snprintf(out + used, out_size - used, " %08x %08x %08x",
                                   (unsigned) p->length[i], (unsigned) p->high[i],
                                   (unsigned) p->low[i]);
      }
   }
   if (used < out_size) {
      used += (size_t) snprintf(out + used, out_size - used, "\n");
   }
   return used < out_size;
}

/* A file that cannot be read is recorded as absent, so that if it can be later
 * it counts as changed. */
static bool
write_files_print(void)
{
   files_print p = { 0 };
   for (size_t i = 0; i < PERSONAL_COUNT; i++) {
      if (!is_signin(PERSONAL_FILES[i]) &&
          !print_file(PERSONAL_FILES[i], &p.length[i], &p.high[i], &p.low[i])) {
         p.length[i] = PRINT_NONE;
      }
   }
   char path[COBALT_PATH_MAX];
   char text[256];
   if (!cobalt_data_path(path, sizeof(path), FILES_PRINT_FILE) ||
       !format_files_print(text, sizeof(text), &p)) {
      return false;
   }
   /* One may be left over, and rename() does not replace a file on FAT. There
    * is no claim yet for it to count beside. */
   (void) remove(path);
   return write_whole_file(path, text);
}

static bool
read_files_print(files_print *p)
{
   char path[COBALT_PATH_MAX];
   char buf[256];
   if (!cobalt_data_path(path, sizeof(path), FILES_PRINT_FILE)) {
      return false;
   }
   FILE *f = fopen(path, "rb");
   if (!f) {
      return false;
   }
   const size_t n = fread(buf, 1, sizeof(buf) - 1, f);
   fclose(f);
   buf[n] = '\0';
   if (strncmp(buf, FILES_PRINT_TAG " ", strlen(FILES_PRINT_TAG " ")) != 0) {
      return false;
   }
   const char *at = buf + strlen(FILES_PRINT_TAG);
   for (size_t i = 0; i < PERSONAL_COUNT; i++) {
      unsigned v[3];
      int took = 0;
      if (is_signin(PERSONAL_FILES[i])) {
         continue;
      }
      if (sscanf(at, " %8x %8x %8x%n", &v[0], &v[1], &v[2], &took) != 3) {
         return false;
      }
      at += took;
      p->length[i] = v[0];
      p->high[i] = v[1];
      p->low[i] = v[2];
   }
   char again[256];
   return format_files_print(again, sizeof(again), p) && strcmp(again, buf) == 0;
}

/* Whether this older file, if it is there, is not known to be the one claimed. */
static bool
file_changed(size_t i)
{
   char path[COBALT_PATH_MAX];
   if (is_signin(PERSONAL_FILES[i]) ||
       !cobalt_data_path(path, sizeof(path), PERSONAL_FILES[i]) || absent(path)) {
      return false;
   }
   /* The user's own copy wins, so the older one is not wanted either way. */
   char own[COBALT_PATH_MAX];
   if (profile_path(own, sizeof(own), s_profile, PERSONAL_FILES[i]) &&
       exists(own)) {
      return false;
   }
   files_print then = { 0 };
   uint32_t length;
   uint32_t high;
   uint32_t low;
   return !read_files_print(&then) ||
          !print_file(PERSONAL_FILES[i], &length, &high, &low) ||
          length != then.length[i] || high != then.high[i] || low != then.low[i];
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
   /* So is one holding only what was kept aside. */
   for (int k = 0; k < 8; k++) {
      char rel[16];
      snprintf(rel, sizeof(rel), "kept-%d", k);
      if (profile_path(path, sizeof(path), profile, rel) && exists(path)) {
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

#define KEPT_MAX 8

/* A complete copy of `from`, or false. */
static bool
copy_file(const char *from, const char *to)
{
   FILE *in = fopen(from, "rb");
   if (!in) {
      return false;
   }
   FILE *out = fopen(to, "wb");
   if (!out) {
      fclose(in);
      return false;
   }
   unsigned char buf[256];
   size_t n;
   bool ok = true;
   while (ok && (n = fread(buf, 1, sizeof(buf), in)) > 0) {
      ok = fwrite(buf, 1, n, out) == n;
   }
   ok = ok && !ferror(in) && fflush(out) == 0;
   if (ok) {
      (void) fsync(fileno(out));
   }
   fclose(in);
   ok = fclose(out) == 0 && ok;
   memset(buf, 0, sizeof(buf));
   return ok;
}

static bool
kept_path(char *out, size_t out_size, int k, const char *name)
{
   char rel[64];
   snprintf(rel, sizeof(rel), name ? "kept-%d/%s" : "kept-%d", k, name);
   return profile_path(out, out_size, s_profile, rel);
}

/* By rename, which works on a file that cannot be read and leaves no second
 * copy; failing that by copying, for a card that will not rename. */
static bool
move_aside(const char *from, const char *to)
{
   int (*move)(const char *, const char *) = s_rename ? s_rename : rename;
   if (move(from, to) == 0) {
      return true;
   }
   if (copy_file(from, to) && remove(from) == 0) {
      return true;
   }
   if (exists(from)) {
      (void) remove(to); /* the original is still there */
   }
   return false;
}

bool
cobalt_userdata_keep_aside(const char *const *names, size_t count,
                           const char *copy_only)
{
   if (s_state != COBALT_USERDATA_READY) {
      return false;
   }
   char from[COBALT_PATH_MAX];
   char to[COBALT_PATH_MAX];
   bool any = false;
   for (size_t i = 0; i < count; i++) {
      any = (profile_path(from, sizeof(from), s_profile, names[i]) &&
             !absent(from)) || any;
   }
   if (!any) {
      return true;
   }
   /* Never into a folder that is already there: that could replace what it
    * holds. */
   int k = 0;
   for (; k < KEPT_MAX; k++) {
      if (kept_path(to, sizeof(to), k, NULL) && absent(to)) {
         break;
      }
   }
   if (k == KEPT_MAX || mkdir(to, 0777) != 0) {
      COBALT_LOGW("userdata: nowhere to keep files aside in profile %d", s_profile);
      return false;
   }

   bool ok = true;
   if (copy_only) {
      ok = profile_path(from, sizeof(from), s_profile, copy_only) &&
           kept_path(to, sizeof(to), k, copy_only) &&
           (absent(from) || copy_file(from, to));
   }
   size_t moved = 0;
   for (; ok && moved < count; moved++) {
      ok = profile_path(from, sizeof(from), s_profile, names[moved]) &&
           kept_path(to, sizeof(to), k, names[moved]) &&
           (absent(from) || move_aside(from, to));
      if (!ok) {
         break;
      }
   }
   if (ok) {
      COBALT_LOGW("userdata: kept files aside in profile %d, folder %d", s_profile, k);
      return true;
   }
   /* Put back what had moved, last first, and stop at the first that will not
    * go: the key moved first, so it never returns without its session. The key
    * copy goes only when everything is back. */
   bool restored = true;
   while (restored && moved-- > 0) {
      if (profile_path(from, sizeof(from), s_profile, names[moved]) &&
          kept_path(to, sizeof(to), k, names[moved]) && !absent(to)) {
         restored = move_aside(to, from);
      }
   }
   if (restored && copy_only && profile_path(from, sizeof(from), s_profile, copy_only) &&
       exists(from) && kept_path(to, sizeof(to), k, copy_only)) {
      (void) remove(to);
   }
   if (kept_path(to, sizeof(to), k, NULL)) {
      (void) rmdir(to); /* stays if anything could not be put back */
   }
   COBALT_LOGW("userdata: could not keep files aside in profile %d", s_profile);
   return false;
}

bool
cobalt_userdata_has_kept(void)
{
   if (s_state != COBALT_USERDATA_READY) {
      return false;
   }
   static const char *const NAMES[] = { SESSION_FILE, SESSION_TMP_FILE };
   char path[COBALT_PATH_MAX];
   char rel[64];
   for (int k = 0; k < KEPT_MAX; k++) {
      for (size_t i = 0; i < sizeof(NAMES) / sizeof(NAMES[0]); i++) {
         snprintf(rel, sizeof(rel), "kept-%d/%s", k, NAMES[i]);
         if (profile_path(path, sizeof(path), s_profile, rel) && !absent(path)) {
            return true;
         }
      }
   }
   return false;
}

/* A wipe writes zeros from the start: a session file it reached holds no
 * sign-in. */
static bool
wiped(const char *path)
{
   static const unsigned char ZEROS[16];
   unsigned char head[sizeof(ZEROS)];
   FILE *f = fopen(path, "rb");
   if (!f) {
      return false;
   }
   const bool zeroed = fread(head, 1, sizeof(head), f) == sizeof(head) &&
                       memcmp(head, ZEROS, sizeof(head)) == 0;
   fclose(f);
   return zeroed;
}

/* A whole key of zeros, which anyone could use: 1 yes, 0 no (half of one is
 * still a key of its own), -1 the card would not say. */
static int
zero_key(const char *path)
{
   unsigned char head[33];
   FILE *f = fopen(path, "rb");
   if (!f) {
      return -1;
   }
   const size_t n = fread(head, 1, sizeof(head), f);
   const bool failed = ferror(f) != 0;
   fclose(f);
   unsigned char any = 0;
   for (size_t i = 0; i < n; i++) {
      any |= head[i];
   }
   return failed ? -1 : n == 32 && any == 0;
}

/* Whether a key of zeros opens the older sign-in: 1 yes, 0 no, -1 the card
 * would not say. */
static int
zeros_open_older(void)
{
   static const char *const NAMES[] = { SESSION_FILE, SESSION_TMP_FILE };
   char path[COBALT_PATH_MAX];
   int opens = 0;
   for (size_t i = 0; i < sizeof(NAMES) / sizeof(NAMES[0]); i++) {
      const int one = cobalt_data_path(path, sizeof(path), NAMES[i])
                         ? cobalt_session_store_zeros_open(path)
                         : -1;
      if (one == 1) {
         return 1;
      }
      if (one < 0) {
         opens = -1;
      }
   }
   return opens;
}

/* Whether there is still a folder to keep files aside in. */
static bool
kept_room(void)
{
   char path[COBALT_PATH_MAX];
   for (int k = 0; k < KEPT_MAX; k++) {
      if (kept_path(path, sizeof(path), k, NULL) && absent(path)) {
         return true;
      }
   }
   return false;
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
   /* Left where it is, for a sign-out to finish wiping. */
   if ((strcmp(name, SESSION_FILE) == 0 || strcmp(name, SESSION_TMP_FILE) == 0) && wiped(from)) {
      return false;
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
         /* A key of zeros is what a cut-short erase leaves. Unless the older
          * sign-in was sealed under it, it is no key: that sign-in joins the
          * user's own, and any clear of it keeps the two together. */
         const int zeros = zero_key(from);
         const int opens = zeros == 1 ? zeros_open_older() : 1;
         /* With nowhere left to keep an unreadable session, moving it in would
          * stop new sign-ins being saved, so nothing moves. */
         if (zeros < 0 || opens < 0 || (opens == 0 && !kept_room())) {
            return false;
         }
         if (opens == 0) {
            (void) remove(from);
            return absent(from);
         }
         /* Kept, not removed: it may be the good one. rename() does not replace
          * a file on FAT, so it has to be out of the way. */
         static const char *const KEPT_KEY[] = { KEY_FILE };
         (void) cobalt_userdata_keep_aside(KEPT_KEY, 1, NULL);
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
          (!absent(unfinished) && !wiped(unfinished))) {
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

/* The same, leaving aside what a wipe already reached: that replaces nothing
 * and holds nothing, though it is still there to be removed. */
static bool
signin_to_replace(void)
{
   static const char *const NAMES[] = { SESSION_FILE, SESSION_TMP_FILE };
   char path[COBALT_PATH_MAX];
   for (size_t i = 0; i < sizeof(NAMES) / sizeof(NAMES[0]); i++) {
      if (cobalt_data_path(path, sizeof(path), NAMES[i]) && !absent(path) &&
          !wiped(path)) {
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

/* `print` is left unset, with `*printed` false, for a claim made without one. */
static id_file_result
read_claim_print(uint32_t *claimant, signin_print *print, bool *printed)
{
   char path[COBALT_PATH_MAX];
   *printed = false;
   if (!cobalt_data_path(path, sizeof(path), CLAIM_FILE)) {
      return ID_FILE_BAD;
   }
   FILE *f = fopen(path, "rb");
   if (!f) {
      return absent(path) ? ID_FILE_ABSENT : ID_FILE_BAD;
   }
   char buf[128];
   const size_t n = fread(buf, 1, sizeof(buf) - 1, f);
   fclose(f);
   buf[n] = '\0';

   unsigned v[10];
   char again[128];
   if (strncmp(buf, CLAIM_TAG " ", strlen(CLAIM_TAG " ")) != 0) {
      return read_id_file(path, CLAIM_TAG_UNPRINTED, claimant);
   }
   if (sscanf(buf + strlen(CLAIM_TAG), " %8x %8x %8x %8x %8x %8x %8x %8x %8x %8x",
              &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7], &v[8],
              &v[9]) != 10 || v[0] == 0) {
      return ID_FILE_BAD;
   }
   for (int i = 0; i < PRINTED_COUNT; i++) {
      print->length[i] = v[1 + 3 * i];
      print->high[i] = v[2 + 3 * i];
      print->low[i] = v[3 + 3 * i];
   }
   if (!format_claim(again, sizeof(again), v[0], print) || strcmp(again, buf) != 0) {
      return ID_FILE_BAD;
   }
   *claimant = v[0];
   *printed = true;
   return ID_FILE_OK;
}

static id_file_result
read_claim(uint32_t *claimant)
{
   signin_print print;
   bool printed;
   return read_claim_print(claimant, &print, &printed);
}

static bool
write_claim(uint32_t user_id)
{
   char path[COBALT_PATH_MAX];
   char text[128];
   signin_print print;
   return cobalt_data_path(path, sizeof(path), CLAIM_FILE) &&
          print_signin(&print) &&
          format_claim(text, sizeof(text), user_id, &print) &&
          write_whole_file(path, text);
}

/*
 * 1 if every older session file still there is the one that was claimed, 0 if
 * one is not, -1 if that cannot be told. A file that has gone leaves nothing to
 * take or wipe, and an interrupted take-over moves them one at a time.
 */
static int
signin_unchanged(void)
{
   uint32_t claimant = 0;
   signin_print then;
   signin_print now;
   bool printed;
   if (read_claim_print(&claimant, &then, &printed) != ID_FILE_OK) {
      return -1;
   }
   if (!printed) {
      return 0;
   }
   if (!print_signin(&now)) {
      return -1;
   }
   for (int i = 0; i < PRINTED_COUNT; i++) {
      if (now.length[i] != PRINT_NONE &&
          (now.length[i] != then.length[i] || now.high[i] != then.high[i] ||
           now.low[i] != then.low[i])) {
         return 0;
      }
   }
   return 1;
}

/* Seen to have changed, or the card will not say. */
static bool
changed_marked(void)
{
   char path[COBALT_PATH_MAX];
   return !cobalt_data_path(path, sizeof(path), CHANGED_MARK) || !absent(path);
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

/* refused() counts a mark the card will not report on. This does not. */
static bool
refused_for_certain(void)
{
   char path[COBALT_PATH_MAX];
   struct stat st;
   return profile_path(path, sizeof(path), s_profile, REFUSED_MARK) &&
          stat(path, &st) == 0;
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
      COBALT_LOGW("userdata: the older files could not be marked as held");
   }
   return all && mine;
}

/* Anything an older build left that a later claim would hand on, or may be. */
static bool
older_files_present(void)
{
   char path[COBALT_PATH_MAX];
   for (size_t i = 0; i < PERSONAL_COUNT; i++) {
      if (cobalt_data_path(path, sizeof(path), PERSONAL_FILES[i]) &&
          !absent(path)) {
         return true;
      }
   }
   return false;
}

/* Who the older files belong to could not be settled, so no one later is
 * named: a queue must never be sent by somebody else. */
static void
claim_failed(void)
{
   if (older_files_present()) {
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
       !cobalt_data_path(done, sizeof(done), DONE_FILE)) {
      return;
   }
   const int finished = mark_state(DONE_FILE);
   if (finished == 1) {
      return;
   }

   uint32_t claimant = 0;
   if (finished < 0) {
      /* It cannot be told whether there is anything to take over. A claim
       * already keeps everyone else out; without one, nobody later is named. */
      if (read_claim(&claimant) != ID_FILE_OK) {
         COBALT_LOGW("userdata: the card will not say whether the older files "
                     "were taken over");
         claim_failed();
      }
      return;
   }
   switch (read_claim(&claimant)) {
      case ID_FILE_ABSENT:
         /* After a failure nobody new is named owner: it cannot be known. */
         if (quarantined() || refused()) {
            return;
         }
         /* The claim last: it is what says the record beside it counts. */
         if (!write_files_print() || !write_claim(user_id)) {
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
   const int same = signin_unchanged();
   const bool replaced = over == 0 && has_own_signin() && signin_to_replace();
   if (replaced && !refuse_mine()) {
      COBALT_LOGW("userdata: the replaced older sign-in could not be marked");
      s_may_return = same != 0; /* unreadable may yet turn out unchanged */
   }
   /* Written since it was claimed, or unreadable: someone else may have been
    * using an older build, so nothing is moved, drafts and queue included. */
   /* Remembered, because removing the rewritten sign-in would otherwise make
    * what was saved beside it look like this user's. */
   char mark[COBALT_PATH_MAX];
   const bool marked = changed_marked();
   if (same == 0 && !marked &&
       cobalt_data_path(mark, sizeof(mark), CHANGED_MARK) && !make_mark(mark)) {
      COBALT_LOGW("userdata: could not record that the older files have changed");
   }
   const bool changed = marked || same != 1;
   const bool no_signin = over != 0 || replaced || refused();
   bool all = true;
   for (size_t i = 0; i < PERSONAL_COUNT; i++) {
      if (changed || (no_signin && is_signin(PERSONAL_FILES[i])) ||
          file_changed(i)) {
         char from[COBALT_PATH_MAX];
         /* Once it is over, what is there is not this take-over's business. */
         if ((changed || over != 1 || !is_signin(PERSONAL_FILES[i])) &&
             (!cobalt_data_path(from, sizeof(from), PERSONAL_FILES[i]) ||
              !absent(from))) {
            all = false;
         }
         continue;
      }
      all = move_file(PERSONAL_FILES[i], profile) && all;
   }
   if (over == 0 && !changed && !signin_waiting()) {
      cobalt_userdata_close_legacy_signin();
   }
   if (all) {
      (void) write_id_file(done, CLAIM_TAG, user_id);
   }
}

/* Whether older drafts, a queue or settings are there and will not be taken. */
static bool
files_held(void)
{
   const int done = mark_state(DONE_FILE);
   if (done == 1) {
      return false;
   }
   bool there = false;
   bool rewritten = false;
   char path[COBALT_PATH_MAX];
   for (size_t i = 0; i < PERSONAL_COUNT; i++) {
      there = there || (!is_signin(PERSONAL_FILES[i]) &&
                        cobalt_data_path(path, sizeof(path), PERSONAL_FILES[i]) &&
                        !absent(path));
      rewritten = rewritten || file_changed(i);
   }
   if (!there) {
      return false;
   }
   uint32_t claimant = 0;
   switch (read_claim(&claimant)) {
      case ID_FILE_OK:
         return claimant == s_user &&
                (done < 0 || rewritten || changed_marked() ||
                 signin_unchanged() != 1);
      case ID_FILE_ABSENT:
         return s_claim_failed || refused() || quarantined();
      case ID_FILE_BAD:
      default:
         return true;
   }
}

void
cobalt_userdata_refresh_held(void)
{
   s_held = false;
   s_files_held = s_state == COBALT_USERDATA_READY && files_held();
   /* Gone, finished with, or marked for certain: it cannot come back. */
   if (done_state() == 1 || !signin_waiting() || refused_for_certain()) {
      s_may_return = false;
   }
   if (s_state != COBALT_USERDATA_READY || done_state() == 1 || !legacy_present()) {
      return;
   }
   uint32_t claimant = 0;
   switch (read_claim(&claimant)) {
      case ID_FILE_OK:
         s_held = claimant == s_user &&
                  (refused() || done_state() < 0 || signin_unchanged() != 1);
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
         /* A mark the card will not report on is "cannot tell", not "changed". */
         const int seen = mark_state(CHANGED_MARK);
         const int same = seen == 0 ? signin_unchanged() : seen == 1 ? 0 : -1;
         if (same != 1) {
            /* Written since it was claimed, or unreadable: never wiped. */
            const bool marked = refuse_mine();
            return same == 0 || marked ? COBALT_LEGACY_HELD
                                       : COBALT_LEGACY_UNSAFE;
         }
         /* It is proven this user's, so it is wiped even if the mark cannot be
          * written: keeping it would let it be adopted again unasked.
          * Marked before anything is wiped, so that losing power part way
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
      if (cobalt_data_path(path, sizeof(path), NAMES[i]) && !absent(path) && !wiped(path)) {
         if (!refuse_mine()) {
            COBALT_LOGW("userdata: the replaced older sign-in could not be marked");
            s_may_return = signin_unchanged() != 0;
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
cobalt_userdata_legacy_files_held(void)
{
   return s_files_held;
}

bool
cobalt_userdata_legacy_may_return(void)
{
   return s_may_return;
}

bool
cobalt_userdata_key_seals_legacy(void)
{
   char path[COBALT_PATH_MAX];
   uint32_t claimant = 0;
   if (s_state != COBALT_USERDATA_READY || done_state() == 1 ||
       (read_claim(&claimant) == ID_FILE_OK && claimant != s_user)) {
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
   s_files_held = false;
   s_claim_failed = false;
   s_may_return = false;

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
cobalt_userdata_set_record_rename_for_test(int (*fn)(const char *, const char *))
{
   s_record_rename = fn;
}

void
cobalt_userdata_set_rename_for_test(int (*fn)(const char *, const char *))
{
   s_rename = fn;
}
