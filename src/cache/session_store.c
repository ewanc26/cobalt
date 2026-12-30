#include "cache/session_store.h"
#include "util/log.h"
#include "util/paths.h"
#include "util/rng.h"
#include "util/userdata.h"

#include <mbedtls/aes.h>

#include <stdint.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define SESSION_FILE "session.dat"
#define SESSION_TMP_FILE SESSION_FILE ".tmp"
#define DEVICE_KEY_FILE "device.key"

#define DEVICE_KEY_SIZE 32   /* AES-256 */
#define NONCE_SIZE      16

/* File header: magic, version, reserved, nonce. */
#define FILE_MAGIC   "COBALTSN"
#define FILE_MAGIC_LEN 8
/* Version 1 is app-password and node sessions, still written as such so an
 * older Cobalt keeps reading them. Version 2 is an OAuth session. */
#define FILE_VERSION 1
#define FILE_VERSION_OAUTH 2
#define HEADER_SIZE  (FILE_MAGIC_LEN + 1 + 7 + NONCE_SIZE)

/*
 * Sits at the head of the *decrypted* payload. Its job is to tell a wrong or
 * missing device key apart from a corrupt file: CTR decryption under the wrong
 * key succeeds mechanically and hands back plausible-looking bytes, so without
 * a known marker we would happily load garbage into a credential struct.
 */
#define PAYLOAD_MAGIC 0x434F424Cu   /* 'C' 'O' 'B' 'L' */

/* Comfortably above the sum of the field maxima plus their length prefixes.
 * Buffers this size are static, not on a console thread's stack. */
#define PAYLOAD_MAX (COBALT_SESSION_JSON_MAX + 4096)

/* --- small helpers --- */

/*
 * memset on a buffer that is dead afterwards is exactly the store a compiler is
 * entitled to delete. Going through a volatile pointer keeps it.
 */
static void
wipe(void *p, size_t n)
{
   volatile unsigned char *q = (volatile unsigned char *) p;
   while (n--) {
      *q++ = 0;
   }
}

static void
put_u16(unsigned char *p, uint16_t v)
{
   p[0] = (unsigned char) (v >> 8);
   p[1] = (unsigned char) (v & 0xFF);
}

static uint16_t
get_u16(const unsigned char *p)
{
   return (uint16_t) (((uint16_t) p[0] << 8) | (uint16_t) p[1]);
}

static void
put_u32(unsigned char *p, uint32_t v)
{
   p[0] = (unsigned char) (v >> 24);
   p[1] = (unsigned char) (v >> 16);
   p[2] = (unsigned char) (v >> 8);
   p[3] = (unsigned char) (v & 0xFF);
}

static uint32_t
get_u32(const unsigned char *p)
{
   return ((uint32_t) p[0] << 24) | ((uint32_t) p[1] << 16) |
          ((uint32_t) p[2] << 8) | (uint32_t) p[3];
}

/* FNV-1a. Not a MAC — it catches truncation and bit rot, nothing adversarial. */
static uint32_t
checksum(const unsigned char *data, size_t len)
{
   uint32_t h = 2166136261u;
   for (size_t i = 0; i < len; i++) {
      h ^= data[i];
      h *= 16777619u;
   }
   return h;
}

static bool
data_file(char *out, size_t out_size, const char *name)
{
   if (!cobalt_user_path(out, out_size, name)) {
      COBALT_LOGW("session store: no per-user storage for %s", name);
      return false;
   }
   return true;
}

/* --- randomness --- */

/*
 * Both the device key and the CTR nonce come from the application's own
 * generator (util/rng.h), NOT from mbedtls_entropy_func().
 *
 * That distinction is the whole point. mbedTLS's pool on this platform is a
 * single source that reduces to srand(OSGetSystemTick()), so a device key
 * drawn from it would be recoverable from the console's uptime at the moment
 * the file was created — which is a far weaker guarantee than the one
 * session_store.h describes. A nonce from it might not even be unique, and
 * CTR nonce reuse under one key leaks the XOR of the two sessions.
 *
 * cobalt_rng_bytes() fails rather than substituting anything weaker, so a
 * console with no provisioned seed does not get a quietly guessable key file.
 */
static bool
random_bytes(unsigned char *out, size_t len, const char *purpose)
{
   if (!cobalt_rng_bytes(out, len)) {
      COBALT_LOGE("session store: no randomness available for %s — an entropy "
                  "seed must be provisioned first", purpose);
      return false;
   }
   return true;
}

/* --- device key --- */

/* A session or unfinished save is there, readable or not. */
static bool
has_session_file(void)
{
   static const char *const NAMES[] = { SESSION_FILE, SESSION_TMP_FILE };
   char path[COBALT_PATH_MAX];
   struct stat st;
   bool present = false;
   for (size_t i = 0; i < sizeof(NAMES) / sizeof(NAMES[0]); i++) {
      if (data_file(path, sizeof(path), NAMES[i])) {
         errno = 0;
         /* A directory in the way holds no sign-in. */
         present = (stat(path, &st) == 0 ? S_ISREG(st.st_mode) : errno != ENOENT) ||
                   present;
      }
   }
   return present;
}

static int (*fsync_fn)(int) = fsync;

void
cobalt_session_store_set_fsync_for_test(int (*fn)(int))
{
   fsync_fn = fn ? fn : fsync;
}

/* fflush() only empties stdio's buffer; on the console fsync() reaches the
 * card (util/entropy.c). `must` is for a reseal, which would rather not happen
 * than go on without it; a save has tokens to keep either way. */
static bool
flush_to_card(FILE *f, bool must)
{
   if (fflush(f) != 0) {
      return false;
   }
   if (fsync_fn(fileno(f)) != 0) {
      COBALT_LOGW("session store: the card did not confirm a write");
      return !must;
   }
   return true;
}

/* Load the per-installation key, creating it on first use. */
static bool
device_key(unsigned char key[DEVICE_KEY_SIZE], bool create, bool must)
{
   char path[COBALT_PATH_MAX];
   if (!data_file(path, sizeof(path), DEVICE_KEY_FILE)) {
      return false;
   }

   FILE *f = fopen(path, "rb");
   if (f) {
      size_t read = fread(key, 1, DEVICE_KEY_SIZE, f);
      /* A trailing byte means this is not our file; treat it as unusable
       * rather than silently keying off a prefix of something else. */
      bool exact = (read == DEVICE_KEY_SIZE) && (fgetc(f) == EOF);
      fclose(f);
      /* All zeros is what a cut-short erase leaves, and anyone could use it, so
       * a new one is made before sealing. A session already sealed under zeros
       * still opens (read_stored), so nothing is lost by replacing it. */
      unsigned char any = 0;
      for (size_t i = 0; exact && i < DEVICE_KEY_SIZE; i++) {
         any |= key[i];
      }
      if (exact && (!create || any != 0)) {
         return true;
      }
      COBALT_LOGW("session store: %s is not a usable %d-byte key", path,
                  DEVICE_KEY_SIZE);
      wipe(key, DEVICE_KEY_SIZE);
   }

   if (!create) {
      return false;
   }

   if (!random_bytes(key, DEVICE_KEY_SIZE, "cobalt.device.key")) {
      return false;
   }

   f = fopen(path, "wb");
   if (!f) {
      COBALT_LOGE("session store: cannot create %s", path);
      wipe(key, DEVICE_KEY_SIZE);
      return false;
   }

   bool written = fwrite(key, 1, DEVICE_KEY_SIZE, f) == DEVICE_KEY_SIZE &&
                  flush_to_card(f, must);
   if (fclose(f) != 0) {
      written = false;
   }

   if (!written) {
      COBALT_LOGE("session store: failed to write %s", path);
      /* A session file, here or still waiting, keeps a key file: one sealed
       * under zeros loads only while there is one. It is emptied, so that the
       * next save makes another and does not trust this one. */
      if (!has_session_file() && !cobalt_userdata_key_seals_legacy()) {
         remove(path);
      } else {
         f = fopen(path, "wb");
         if (f) {
            fclose(f);
         } else {
            COBALT_LOGW("session store: could not empty %s", path);
         }
      }
      wipe(key, DEVICE_KEY_SIZE);
      return false;
   }

   COBALT_LOGI("session store: generated a new device key");
   return true;
}

/* --- payload codec --- */

static bool
append_field(unsigned char *buf, size_t cap, size_t *len, const char *value)
{
   size_t n = value ? strlen(value) : 0;
   if (n > 0xFFFF || *len + 2 + n > cap) {
      return false;
   }
   put_u16(buf + *len, (uint16_t) n);
   *len += 2;
   if (n > 0) {
      memcpy(buf + *len, value, n);
      *len += n;
   }
   return true;
}

static bool
read_field(const unsigned char *buf, size_t len, size_t *pos, char *out, size_t out_size)
{
   if (*pos + 2 > len) {
      return false;
   }
   size_t n = get_u16(buf + *pos);
   *pos += 2;
   /* >= because the copy has to leave room for the terminator. */
   if (*pos + n > len || n >= out_size) {
      return false;
   }
   memcpy(out, buf + *pos, n);
   out[n] = '\0';
   *pos += n;
   return true;
}

static bool
encode_payload(const cobalt_stored_session *s, unsigned char *buf, size_t cap,
               size_t *out_len)
{
   size_t len = 0;

   if (cap < 4) {
      return false;
   }
   put_u32(buf, PAYLOAD_MAGIC);
   len = 4;

   if (!append_field(buf, cap, &len, s->service) ||
       !append_field(buf, cap, &len, s->handle) ||
       !append_field(buf, cap, &len, s->did)) {
      return false;
   }
   if (s->kind == COBALT_SESSION_OAUTH) {
      if (!append_field(buf, cap, &len, s->issuer) ||
          !append_field(buf, cap, &len, s->session_json)) {
         return false;
      }
   } else if (!append_field(buf, cap, &len, s->access_jwt) ||
              !append_field(buf, cap, &len, s->refresh_jwt)) {
      return false;
   }

   if (len + 4 > cap) {
      return false;
   }
   put_u32(buf + len, checksum(buf, len));
   len += 4;

   *out_len = len;
   return true;
}

static bool
decode_payload(const unsigned char *buf, size_t len, unsigned version,
               cobalt_stored_session *out)
{
   if (len < 8 || get_u32(buf) != PAYLOAD_MAGIC) {
      return false;
   }

   size_t body = len - 4;
   if (get_u32(buf + body) != checksum(buf, body)) {
      return false;
   }

   size_t pos = 4;
   if (!read_field(buf, body, &pos, out->service, sizeof(out->service)) ||
       !read_field(buf, body, &pos, out->handle, sizeof(out->handle)) ||
       !read_field(buf, body, &pos, out->did, sizeof(out->did))) {
      return false;
   }
   if (version == FILE_VERSION_OAUTH) {
      out->kind = COBALT_SESSION_OAUTH;
      return read_field(buf, body, &pos, out->issuer, sizeof(out->issuer)) &&
             read_field(buf, body, &pos, out->session_json, sizeof(out->session_json)) &&
             pos == body;
   }
   return read_field(buf, body, &pos, out->access_jwt, sizeof(out->access_jwt)) &&
          read_field(buf, body, &pos, out->refresh_jwt, sizeof(out->refresh_jwt)) &&
          pos == body;
}

static int (*rename_fn)(const char *, const char *) = rename;

void
cobalt_session_store_set_rename_for_test(int (*fn)(const char *, const char *))
{
   rename_fn = fn ? fn : rename;
}

static size_t (*copy_read_fn)(void *, size_t, size_t, FILE *) = fread;

void
cobalt_session_store_set_copy_read_for_test(
   size_t (*fn)(void *, size_t, size_t, FILE *))
{
   copy_read_fn = fn ? fn : fread;
}

/* CTR is its own inverse, so one routine serves save and load. */
static bool
crypt_in_place(const unsigned char key[DEVICE_KEY_SIZE],
               const unsigned char nonce[NONCE_SIZE],
               unsigned char *data, size_t len)
{
   mbedtls_aes_context aes;
   unsigned char counter[NONCE_SIZE];
   unsigned char stream[16];
   size_t offset = 0;

   memcpy(counter, nonce, NONCE_SIZE);
   memset(stream, 0, sizeof(stream));

   mbedtls_aes_init(&aes);
   int rc = mbedtls_aes_setkey_enc(&aes, key, DEVICE_KEY_SIZE * 8);
   if (rc == 0) {
      rc = mbedtls_aes_crypt_ctr(&aes, len, &offset, counter, stream, data, data);
   }
   mbedtls_aes_free(&aes);

   wipe(counter, sizeof(counter));
   wipe(stream, sizeof(stream));

   if (rc != 0) {
      COBALT_LOGE("session store: AES-CTR failed (-0x%04x)", (unsigned) -rc);
      return false;
   }
   return true;
}

static bool
terminated(const char *value, size_t size)
{
   return memchr(value, '\0', size) != NULL;
}

static bool
fields_fit(const cobalt_stored_session *s)
{
   if (!terminated(s->service, sizeof(s->service)) ||
       !terminated(s->handle, sizeof(s->handle)) ||
       !terminated(s->did, sizeof(s->did)) ||
       !terminated(s->access_jwt, sizeof(s->access_jwt)) ||
       !terminated(s->refresh_jwt, sizeof(s->refresh_jwt)) ||
       !terminated(s->issuer, sizeof(s->issuer)) ||
       !terminated(s->session_json, sizeof(s->session_json))) {
      return false;
   }
   return s->kind != COBALT_SESSION_OAUTH ||
          (s->did[0] && s->issuer[0] && s->session_json[0]);
}

/* Decode one file, under the device key or under a key of zeros. `out` is
 * zeroed first and left zeroed on failure. `unread`, if given, is set when the
 * card would not give the file up, so nothing is known about it. */
static bool
read_session_file(const char *path, cobalt_stored_session *out, bool zeros,
                  bool *unread)
{
   memset(out, 0, sizeof(*out));

   FILE *f = fopen(path, "rb");
   if (!f) {
      if (unread) {
         *unread = errno != ENOENT;
      }
      return false; /* No stored session is the normal first-run case. */
   }

   unsigned char header[HEADER_SIZE];
   static unsigned char payload[PAYLOAD_MAX];
   bool ok = false;
   size_t payload_len = 0;

   if (fread(header, 1, sizeof(header), f) != sizeof(header)) {
      if (unread) {
         *unread = ferror(f) != 0;
      }
      COBALT_LOGW("session store: %s is truncated", path);
      fclose(f);
      goto done;
   }

   if (memcmp(header, FILE_MAGIC, FILE_MAGIC_LEN) != 0) {
      COBALT_LOGW("session store: %s is not a session file", path);
      fclose(f);
      goto done;
   }

   const unsigned version = header[FILE_MAGIC_LEN];
   if (version != FILE_VERSION && version != FILE_VERSION_OAUTH) {
      COBALT_LOGW("session store: %s is unknown format version %u — sign in "
                  "again", path, version);
      fclose(f);
      goto done;
   }

   payload_len = fread(payload, 1, sizeof(payload), f);
   if (ferror(f)) {
      if (unread) {
         *unread = true;
      }
      fclose(f);
      goto done;
   }
   fclose(f);

   if (payload_len < 8) {
      COBALT_LOGW("session store: %s has no payload", path);
      goto done;
   }

   unsigned char key[DEVICE_KEY_SIZE] = { 0 };
   if (!zeros && !device_key(key, false, false)) {
      goto done;
   }

   ok = crypt_in_place(key, header + FILE_MAGIC_LEN + 8, payload, payload_len);
   wipe(key, sizeof(key));
   if (!ok) {
      goto done;
   }

   ok = decode_payload(payload, payload_len, version, out);
   if (!ok) {
      /* Either the file is corrupt or device.key is not the one it was written
       * under — from here the two are indistinguishable, and the remedy is the
       * same either way. */
      if (!zeros) {
         COBALT_LOGW("session store: %s did not decode — signing in again is "
                     "needed", path);
      }
      memset(out, 0, sizeof(*out));
      goto done;
   }

done:
   wipe(payload, sizeof(payload));
   return ok;
}

/* Under device.key, or under the zeros an earlier build could seal with, so it
 * still opens after that key has been replaced. Not with no key file: an erase
 * removes it, and what it could not overwrite must stay shut. */
static bool
read_stored(const char *path, cobalt_stored_session *out)
{
   char key[COBALT_PATH_MAX];
   struct stat st;
   const bool keyed = data_file(key, sizeof(key), DEVICE_KEY_FILE) &&
                      stat(key, &st) == 0;
   memset(out, 0, sizeof(*out));
   return (keyed && read_session_file(path, out, true, NULL)) ||
          read_session_file(path, out, false, NULL);
}


static bool shred(const char *path);

/* One that needs no key is overwritten, not just unlinked. */
static void
shred_if_keyless(const char *path)
{
   if (cobalt_session_store_zeros_open(path) == 1) {
      (void) shred(path);
   }
}

/*
 * For when rename() will not do it: the same bytes, written straight over.
 * The whole file is read and checked before `to` is opened, so a card that
 * stops part way through the read leaves `from` as the only copy and it is
 * kept, rather than a short copy counting as a good one and `from` going.
 * The size on the card says how much there should be: fewer bytes than that,
 * a read error, or a byte more than that are all a failed copy, as is a file
 * too small or too large to be a session at all.
 */
static bool
copy_session_file(const char *from, const char *to, bool must)
{
   static unsigned char bytes[HEADER_SIZE + PAYLOAD_MAX];
   struct stat st;
   if (stat(from, &st) != 0 || !S_ISREG(st.st_mode) ||
       st.st_size < HEADER_SIZE + 8 || st.st_size > (long) sizeof(bytes)) {
      COBALT_LOGW("session store: %s is not a session file to copy", from);
      return false;
   }
   const size_t want = (size_t) st.st_size;
   FILE *in = fopen(from, "rb");
   if (!in) {
      return false;
   }
   const size_t n = copy_read_fn(bytes, 1, want, in);
   const bool read_ok = n == want && !ferror(in) && fgetc(in) == EOF &&
                        !ferror(in);
   fclose(in);
   if (!read_ok) {
      COBALT_LOGW("session store: could not read %s whole, keeping it", from);
      wipe(bytes, sizeof(bytes));
      return false;
   }
   FILE *out = fopen(to, "wb");
   if (!out) {
      wipe(bytes, sizeof(bytes));
      return false;
   }
   bool ok = fwrite(bytes, 1, n, out) == n && flush_to_card(out, must);
   if (fclose(out) != 0) {
      ok = false;
   }
   wipe(bytes, sizeof(bytes));
   if (!ok) {
      remove(to); /* a part copy beside the whole one in `from` helps nobody */
   }
   return ok;
}

/*
 * Move a complete temporary file into session.dat: by rename, or failing that
 * by copying, so a card that will not rename still takes later saves. The
 * temporary file goes only once session.dat holds what it did.
 */
static bool
swap_in(const char *tmp, const char *path, bool must)
{
   shred_if_keyless(path);
   remove(path);
   if (rename_fn(tmp, path) == 0) {
      return true;
   }
   COBALT_LOGW("session store: could not rename %s, copying instead", tmp);
   if (!copy_session_file(tmp, path, must)) {
      return false;
   }
   shred_if_keyless(tmp);
   remove(tmp);
   return true;
}

/*
 * A temporary file that decodes completely was written after session.dat and
 * not yet swapped in: take it. A partial one fails its checksum and is left for
 * the next save to overwrite. False if the only good copy is still the
 * temporary one, which must then not be written over.
 */
static bool
recover_interrupted_swap(bool must)
{
   char path[COBALT_PATH_MAX];
   char tmp[COBALT_PATH_MAX];
   if (!cobalt_user_path(path, sizeof(path), SESSION_FILE) ||
       !cobalt_user_path(tmp, sizeof(tmp), SESSION_TMP_FILE)) {
      return true;
   }
   FILE *f = fopen(tmp, "rb");
   if (!f) {
      return true;
   }
   fclose(f);

   static cobalt_stored_session probe;
   const bool complete = read_stored(tmp, &probe);
   wipe(&probe, sizeof(probe));
   return !complete || swap_in(tmp, path, must);
}

/* There is a session file, and neither it nor a finished save can be read: a
 * wrong key, damage or the card. Which of those cannot be told. */
static bool
holds_unreadable_session(void)
{
   if (!has_session_file()) {
      return false;
   }
   static cobalt_stored_session probe;
   const bool readable = cobalt_session_store_load(&probe);
   wipe(&probe, sizeof(probe));
   return !readable;
}

/* Keep what cannot be read. `keep_key` leaves device.key in place too, for an
 * older session that only it can open. */
static bool
keep_unreadable(bool keep_key)
{
   /* The key first: a power cut part way then leaves a session that cannot be
    * read, which is kept in turn, never a lone key for the next clear. */
   static const char *const WITH_KEY[] = { DEVICE_KEY_FILE, SESSION_FILE,
                                           SESSION_TMP_FILE };
   static const char *const NAMES[] = { SESSION_FILE, SESSION_TMP_FILE };
   return keep_key ? cobalt_userdata_keep_aside(NAMES, 2, DEVICE_KEY_FILE)
                   : cobalt_userdata_keep_aside(WITH_KEY, 3, NULL);
}

/* --- public API --- */

int
cobalt_session_store_zeros_open(const char *path)
{
   static cobalt_stored_session probe;
   bool unread = false;
   const bool opens = read_session_file(path, &probe, true, &unread);
   wipe(&probe, sizeof(probe));
   return opens ? 1 : unread ? -1 : 0;
}

/* Seal the session under `key` into `tmp`. A partial file is removed. */
static bool
write_sealed(const char *tmp, const unsigned char *key,
             const cobalt_stored_session *session, bool must)
{
   static unsigned char payload[PAYLOAD_MAX];
   size_t payload_len = 0;
   unsigned char header[HEADER_SIZE];
   memset(header, 0, sizeof(header));
   memcpy(header, FILE_MAGIC, FILE_MAGIC_LEN);
   header[FILE_MAGIC_LEN] =
      session->kind == COBALT_SESSION_OAUTH ? FILE_VERSION_OAUTH : FILE_VERSION;

   bool ok = encode_payload(session, payload, sizeof(payload), &payload_len);
   if (!ok) {
      COBALT_LOGE("session store: credentials do not fit the payload buffer");
   }
   ok = ok && random_bytes(header + FILE_MAGIC_LEN + 8, NONCE_SIZE,
                           "cobalt.session.nonce") &&
        crypt_in_place(key, header + FILE_MAGIC_LEN + 8, payload, payload_len);

   /* Temp file plus rename, matching what util/entropy.c does for the seed:
    * losing power mid-write must not cost the user their existing session. */
   if (ok) {
      FILE *f = fopen(tmp, "wb");
      if (!f) {
         COBALT_LOGE("session store: cannot open %s for writing", tmp);
         ok = false;
      } else {
         ok = fwrite(header, 1, sizeof(header), f) == sizeof(header) &&
              fwrite(payload, 1, payload_len, f) == payload_len &&
              flush_to_card(f, must);
         if (fclose(f) != 0) {
            ok = false;
         }
         if (!ok) {
            COBALT_LOGE("session store: failed to write %s", tmp);
            remove(tmp);
         }
      }
   }
   wipe(payload, sizeof(payload));
   return ok;
}

/* Whether what was just written reads back, under the key on the card or under
 * zeros, whichever sealed it. */
static bool
reads_back(const char *path, bool zeros)
{
   static cobalt_stored_session probe;
   const bool ok = read_session_file(path, &probe, zeros, NULL);
   wipe(&probe, sizeof(probe));
   return ok;
}

/* `reseal` only swaps a copy under zeros for one under a real key, and leaves
 * the sign-in loading as before if it cannot, or the card does not confirm the
 * new one. */
static bool
save_session(const cobalt_stored_session *session, bool reseal)
{
   if (!session) {
      return false;
   }

   if (!fields_fit(session)) {
      COBALT_LOGE("session store: refusing to save an incomplete or oversized session");
      return false;
   }

   char path[COBALT_PATH_MAX];
   char tmp[COBALT_PATH_MAX];
   /* Writing over a session that cannot be read would erase it. A reseal has
    * just read it, and moves nothing aside over a failed second look. */
   if (!reseal && holds_unreadable_session() &&
       !keep_unreadable(cobalt_userdata_key_seals_legacy())) {
      COBALT_LOGE("session store: an unreadable session could not be kept aside, so "
               "nothing was written over it");
      return false;
   }

   if (!data_file(path, sizeof(path), SESSION_FILE) ||
       !data_file(tmp, sizeof(tmp), SESSION_TMP_FILE)) {
      return false;
   }

   /* If the last swap was interrupted, the temporary file is the only good copy:
    * finish that before opening it for writing, or leave it alone. */
   if (!recover_interrupted_swap(reseal)) {
      return false;
   }

   const bool replacing_zeros = cobalt_session_store_zeros_open(path) == 1;
   unsigned char key[DEVICE_KEY_SIZE];
   if (!device_key(key, true, reseal)) {
      if (!replacing_zeros || reseal) {
         return false;
      }
      /* No new key to be had. Refreshed tokens must not be lost over it. */
      memset(key, 0, sizeof(key));
   }
   unsigned char any = 0;
   for (size_t i = 0; i < sizeof(key); i++) {
      any |= key[i];
   }

   if (reseal && (!replacing_zeros || any == 0)) {
      wipe(key, sizeof(key));
      return false;
   }

   bool ok = write_sealed(tmp, key, session, reseal);
   if (ok && replacing_zeros && !reads_back(tmp, any == 0)) {
      /* The old copy goes only once a new one reads back. A save still has to
       * keep refreshed tokens, so it tries zeros, as before. */
      COBALT_LOGE("session store: %s did not read back", tmp);
      ok = !reseal && any != 0;
      memset(key, 0, sizeof(key));
      ok = ok && write_sealed(tmp, key, session, false) && reads_back(tmp, true);
      if (!ok) {
         remove(tmp);
      }
   }
   if (!ok) {
      goto done;
   }

   /* rename() will not clobber an existing file on every libc, and does not on
    * the Wii U's FAT devoptab, so swap_in() clears the way first. If it cannot
    * finish, the session is on the card all the same and the next load takes
    * the temporary file; calling that a failure would have the caller discard
    * or revoke what that load then resumes. */
   if (!swap_in(tmp, path, reseal) && reseal) {
      ok = false;
      goto done;
   }

   COBALT_LOGI("session store: saved credentials for %s", session->handle);

done:
   wipe(key, sizeof(key));
   return ok;
}

bool
cobalt_session_store_save(const cobalt_stored_session *session)
{
   return save_session(session, false);
}

bool
cobalt_session_store_load(cobalt_stored_session *out)
{
   if (!out) {
      return false;
   }
   memset(out, 0, sizeof(*out));

   /* A load has nothing to lose by waiting for the card. */
   recover_interrupted_swap(true);

   char path[COBALT_PATH_MAX];
   char tmp[COBALT_PATH_MAX];
   if (!data_file(path, sizeof(path), SESSION_FILE) ||
       !data_file(tmp, sizeof(tmp), SESSION_TMP_FILE)) {
      return false;
   }
   /* A complete temporary file that could not be swapped in is still the newer
    * of the two, whatever is left in session.dat. */
   const bool ok = read_stored(tmp, out) || read_stored(path, out);
   if (ok) {
      COBALT_LOGI("session store: loaded credentials for %s", out->handle);
   }
   return ok;
}

bool
cobalt_session_store_exists(void)
{
   /* Quiet on purpose: Diagnostics asks every frame, and with no per-user
    * storage the answer is simply no. */
   char path[COBALT_PATH_MAX];
   if (!cobalt_user_path(path, sizeof(path), SESSION_FILE)) {
      return false;
   }

   FILE *f = fopen(path, "rb");
   if (!f && cobalt_user_path(path, sizeof(path), SESSION_TMP_FILE)) {
      f = fopen(path, "rb");
   }
   if (!f) {
      return false;
   }
   fclose(f);
   return true;
}

bool
cobalt_session_store_reseal(void)
{
   char path[COBALT_PATH_MAX];
   if (!recover_interrupted_swap(true) ||
       !data_file(path, sizeof(path), SESSION_FILE) ||
       cobalt_session_store_zeros_open(path) != 1) {
      return false;
   }
   static cobalt_stored_session stored;
   const bool sealed = cobalt_session_store_load(&stored) &&
                       save_session(&stored, true) &&
                       cobalt_session_store_zeros_open(path) == 0;
   wipe(&stored, sizeof(stored));
   if (!sealed) {
      COBALT_LOGW("session store: sealing %s again was not confirmed", path);
   }
   return sealed;
}

/*
 * Overwrite the file's bytes in place before unlinking. On the SD card's FAT
 * filesystem an unlink alone leaves the ciphertext sitting in the clusters, so
 * a "sign out" that only removed the directory entry would not be one.
 */
static bool
shred(const char *path)
{
   FILE *f = fopen(path, "r+b");
   if (!f) {
      /* Nothing there is the desired end state. A file that will not open is
       * still there. */
      struct stat st;
      errno = 0;
      return stat(path, &st) != 0 && errno == ENOENT;
   }

   if (fseek(f, 0, SEEK_END) != 0) {
      fclose(f);
      remove(path);
      return false;
   }

   long size = ftell(f);
   if (size > 0 && fseek(f, 0, SEEK_SET) == 0) {
      unsigned char zeros[256];
      memset(zeros, 0, sizeof(zeros));
      long remaining = size;
      while (remaining > 0) {
         size_t chunk = (remaining > (long) sizeof(zeros)) ? sizeof(zeros)
                                                           : (size_t) remaining;
         if (fwrite(zeros, 1, chunk, f) != chunk) {
            break;
         }
         remaining -= (long) chunk;
      }
      (void) flush_to_card(f, false);
   }

   fclose(f);
   return remove(path) == 0;
}

/* This user's own files. `keep_key` leaves device.key for an older session
 * that only it can open. */
static bool
clear_own(bool keep_key)
{
   char session_path[COBALT_PATH_MAX];
   char key_path[COBALT_PATH_MAX];

   if (!data_file(session_path, sizeof(session_path), SESSION_FILE) ||
       !data_file(key_path, sizeof(key_path), DEVICE_KEY_FILE)) {
      return false;
   }

   /* Order matters only for the log message; both are gone either way. */
   bool ok = shred(session_path);
   char tmp_path[COBALT_PATH_MAX];
   ok = data_file(tmp_path, sizeof(tmp_path), SESSION_TMP_FILE) && shred(tmp_path) && ok;
   ok = (keep_key || shred(key_path)) && ok;

   COBALT_LOGI("session store: cleared (%s)", ok ? "ok" : "with errors");
   return ok;
}

bool
cobalt_session_store_clear(void)
{
   const bool keep_key = cobalt_userdata_key_seals_legacy();
   /* Every automatic failure comes through here, and what cannot be read cannot
    * be shown to be this sign-in's to erase. */
   return holds_unreadable_session() ? keep_unreadable(keep_key)
                                     : clear_own(keep_key);
}

/* The older sign-in in the data directory, once proven this user's. */
static bool
wipe_older(void)
{
   /* The key first: without it, what a power cut leaves cannot be read. */
   static const char *const NAMES[] = { DEVICE_KEY_FILE, SESSION_FILE,
                                        SESSION_FILE ".tmp" };
   char path[COBALT_PATH_MAX];
   bool ok = true;
   for (size_t i = 0; i < sizeof(NAMES) / sizeof(NAMES[0]); i++) {
      ok = cobalt_data_path(path, sizeof(path), NAMES[i]) && shred(path) && ok;
   }
   if (ok) {
      cobalt_userdata_close_legacy_signin();
   }
   return ok;
}

/* A file left behind matters most: it can sign the user back in. */
static cobalt_sign_out_result
sign_out_result(cobalt_legacy_signin legacy, bool ok)
{
   if (!ok) {
      return COBALT_SIGN_OUT_FAILED;
   }
   if (legacy == COBALT_LEGACY_UNSAFE) {
      return COBALT_SIGN_OUT_LEGACY_UNSAFE;
   }
   if (legacy == COBALT_LEGACY_HELD) {
      return COBALT_SIGN_OUT_LEGACY_HELD;
   }
   return cobalt_userdata_has_kept() ? COBALT_SIGN_OUT_KEPT : COBALT_SIGN_OUT_DONE;
}

cobalt_sign_out_result
cobalt_session_store_sign_out(void)
{
   /* With no folder nothing was read or saved, so there is nothing to wipe. */
   if (cobalt_userdata_status() != COBALT_USERDATA_READY) {
      return COBALT_SIGN_OUT_DONE;
   }
   const cobalt_legacy_signin legacy = cobalt_userdata_legacy_sign_out();
   /* The older copy first: it is the one that could come back. */
   bool ok = legacy != COBALT_LEGACY_OWNED || wipe_older();
   ok = clear_own(legacy != COBALT_LEGACY_OWNED &&
                  cobalt_userdata_key_seals_legacy()) && ok;
   cobalt_userdata_refresh_held();
   return sign_out_result(legacy, ok);
}
