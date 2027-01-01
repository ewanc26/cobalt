/*
 * Unit tests for Cobalt's platform-independent code.
 *
 * Scope is deliberately narrow, per AGENTS.md §10: the parts that can be tested
 * without a console are tested properly here, and nothing pretends to stand in
 * for a hardware pass. Rendering, input plumbing, ProcUI lifecycle and anything
 * that talks to a PDS are verified on the Wii U or not at all.
 */

#include "app/compose.h"
#include "app/drafts.h"
#include "app/draft_store.h"
#include "app/post_queue.h"
#include "app/queue_store.h"
#include "app/settings_store.h"
#include "app/graph.h"
#include "app/lists.h"
#include "app/search.h"
#include "app/timeline.h"
#include "app/profile.h"
#include "app/signin.h"
#include "app/entropyview.h"
#include "util/entropy_gather.h"
#include "atproto/actors.h"
#include "atproto/session.h"
#include "atproto/atproto.h"
#include "atproto/feed.h"
#include "atproto/live.h"
#include "atproto/external_card.h"
#include "atproto/notifications.h"
#include "atproto/report.h"
#include "atproto/starter_packs.h"
#include "atproto/chat.h"
#include "app/chat_thread.h"
#include "app/messages.h"
#include "atproto/prefs.h"
#include "cache/session_store.h"
#include "atproto/oauth_ops.h"
#include "ui/imagecache.h"
#include "ui/imageview.h"
#include "ui/keyboard.h"
#include "ui/listnav.h"
#include "ui/popup.h"
#include "ui/postcard.h"
#include "ui/videoduration.h"
#include "input/input.h"
#include "util/entropy.h"
#include "util/rng.h"
#include "util/clock.h"
#include "util/userdata.h"
#include "util/heap.h"
#include "util/memreport.h"

#ifdef COBALT_HAS_WOLFRAM
#include <wolfram/bookmark_typed.h>
#include <wolfram/chat_group.h>
#include <wolfram/chat_typed.h>
#include <wolfram/feed_typed.h>
#endif

#include <math.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <SDL.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/stat.h>

void cobalt_test_set_root(const char *path);
void cobalt_test_log_capture_start(void);
const char *cobalt_test_log_capture_stop(void);
void cobalt_test_set_heap(const cobalt_heap_numbers *numbers);

/* Console user IDs the per-user tests run as. Chosen to be easy to spot in
 * anything that should not contain them. */
#define TEST_USER  0x80000001u
#define TEST_USER_A 0x8000abcdu
#define TEST_USER_B 0x8000beefu
void cobalt_test_log_verbose(int on);

static int s_checks = 0;
static int s_failures = 0;
static const char *s_current = "";

#define CHECK(cond)                                                            \
   do {                                                                        \
      s_checks++;                                                              \
      if (!(cond)) {                                                           \
         s_failures++;                                                         \
         fprintf(stderr, "  FAIL %s:%d in %s: %s\n", __FILE__, __LINE__,       \
                 s_current, #cond);                                            \
      }                                                                        \
   } while (0)

#define CHECK_STR(actual, expected)                                            \
   do {                                                                        \
      s_checks++;                                                              \
      if (strcmp((actual), (expected)) != 0) {                                 \
         s_failures++;                                                         \
         fprintf(stderr, "  FAIL %s:%d in %s: got \"%s\", wanted \"%s\"\n",    \
                 __FILE__, __LINE__, s_current, (actual), (expected));         \
      }                                                                        \
   } while (0)

static void
begin(const char *name)
{
   s_current = name;
   printf("- %s\n", name);
}

/* --- service URL normalisation --- */

static void
test_normalise_service(void)
{
   begin("service URL normalisation");

   char out[COBALT_SERVICE_MAX];

   /* Nothing typed falls back to the default PDS rather than failing. */
   CHECK(cobalt_session_normalise_service("", out, sizeof(out)));
   CHECK_STR(out, cobalt_session_default_service());

   CHECK(cobalt_session_normalise_service(NULL, out, sizeof(out)));
   CHECK_STR(out, cobalt_session_default_service());

   /* A bare host gets https, because nobody is typing a scheme on a D-pad. */
   CHECK(cobalt_session_normalise_service("bsky.social", out, sizeof(out)));
   CHECK_STR(out, "https://bsky.social");

   /* Surrounding whitespace and trailing slashes both go: Wolfram builds
    * "<base>/xrpc/<nsid>", so a trailing slash would double up. */
   CHECK(cobalt_session_normalise_service("  bsky.social/  ", out, sizeof(out)));
   CHECK_STR(out, "https://bsky.social");

   CHECK(cobalt_session_normalise_service("https://pds.example.com///", out,
                                          sizeof(out)));
   CHECK_STR(out, "https://pds.example.com");

   /* An explicit scheme is respected, including http for a PDS on the LAN. */
   CHECK(cobalt_session_normalise_service("http://10.0.0.5:3000", out, sizeof(out)));
   CHECK_STR(out, "http://10.0.0.5:3000");

   /* "://" after a path separator is not a scheme. */
   CHECK(cobalt_session_normalise_service("example.com/a://b", out, sizeof(out)));
   CHECK_STR(out, "https://example.com/a://b");

   /* Too long to hold is a refusal, not a truncation that would silently point
    * at the wrong host. */
   char oversized[COBALT_SERVICE_MAX + 32];
   memset(oversized, 'a', sizeof(oversized) - 1);
   oversized[sizeof(oversized) - 1] = '\0';
   CHECK(!cobalt_session_normalise_service(oversized, out, sizeof(out)));
   CHECK_STR(out, "");
}

/* --- the application RNG --- */

/* A fixed stand-in for the 64 bytes `make bundle` writes to entropy.bin. */
static void
fill_test_seed(unsigned char seed[COBALT_ENTROPY_SEED_SIZE], unsigned char tag)
{
   for (size_t i = 0; i < COBALT_ENTROPY_SEED_SIZE; i++) {
      seed[i] = (unsigned char) (i * 7u + tag);
   }
}

static void
test_rng(void)
{
   begin("application RNG");

   unsigned char buffer[64];

   /* Unseeded, it must refuse rather than return anything at all — the whole
    * reason this module exists is that the platform's own fallback is not
    * usable, so falling back is never the right answer. */
   cobalt_rng_shutdown();
   CHECK(!cobalt_rng_ready());
   memset(buffer, 0xAA, sizeof(buffer));
   CHECK(!cobalt_rng_bytes(buffer, sizeof(buffer)));

   /* And it zeroes the caller's buffer, so a failure cannot be mistaken for
    * randomness by a caller that forgot to check. */
   bool all_zero = true;
   for (size_t i = 0; i < sizeof(buffer); i++) {
      if (buffer[i] != 0) {
         all_zero = false;
      }
   }
   CHECK(all_zero);

   /* The mbedTLS-shaped entry point must report failure in mbedTLS's terms,
    * because this is what libcurl calls mid-handshake. */
   CHECK(cobalt_rng_mbedtls(NULL, buffer, sizeof(buffer)) != 0);

   unsigned char seed[COBALT_ENTROPY_SEED_SIZE];
   fill_test_seed(seed, 0x11);
   CHECK(cobalt_rng_init(seed, sizeof(seed)));
   CHECK(cobalt_rng_ready());

   unsigned char first[64];
   CHECK(cobalt_rng_bytes(first, sizeof(first)));
   CHECK(cobalt_rng_mbedtls(NULL, buffer, sizeof(buffer)) == 0);

   /* Successive draws differ — a DRBG that returned its state verbatim would
    * pass a "did it produce bytes" check but nothing else. */
   CHECK(memcmp(first, buffer, sizeof(first)) != 0);

   /* Re-seeding with the same seed reproduces the same stream. That is the
    * DRBG being deterministic, which is exactly why the seed has to be
    * rotated on every boot (see provision_entropy in atproto/atproto.c). */
   CHECK(cobalt_rng_init(seed, sizeof(seed)));
   unsigned char again[64];
   CHECK(cobalt_rng_bytes(again, sizeof(again)));
   CHECK(memcmp(first, again, sizeof(first)) == 0);

   /* A different seed gives a different stream. */
   unsigned char other_seed[COBALT_ENTROPY_SEED_SIZE];
   fill_test_seed(other_seed, 0x77);
   CHECK(cobalt_rng_init(other_seed, sizeof(other_seed)));
   unsigned char different[64];
   CHECK(cobalt_rng_bytes(different, sizeof(different)));
   CHECK(memcmp(first, different, sizeof(first)) != 0);

   /* Rubbish input is refused rather than producing a weakly seeded generator. */
   CHECK(!cobalt_rng_init(NULL, 64));
   CHECK(!cobalt_rng_init(seed, 0));

   /* Leave it seeded for the store tests that follow. */
   CHECK(cobalt_rng_init(seed, sizeof(seed)));
   CHECK(cobalt_rng_ready());
}

/* --- credential store --- */

static long
file_size(const char *path)
{
   FILE *f = fopen(path, "rb");
   if (!f) {
      return -1;
   }
   fseek(f, 0, SEEK_END);
   long size = ftell(f);
   fclose(f);
   return size;
}

/* Read a file and report whether `needle` appears anywhere in its bytes. */
static bool
file_contains(const char *path, const char *needle)
{
   FILE *f = fopen(path, "rb");
   if (!f) {
      return false;
   }

   static char buffer[65536];
   size_t len = fread(buffer, 1, sizeof(buffer) - 1, f);
   fclose(f);
   buffer[len] = '\0';

   const size_t needle_len = strlen(needle);
   if (needle_len == 0 || needle_len > len) {
      return false;
   }
   for (size_t i = 0; i + needle_len <= len; i++) {
      if (memcmp(buffer + i, needle, needle_len) == 0) {
         return true;
      }
   }
   return false;
}

static void
fill_session(cobalt_stored_session *s)
{
   memset(s, 0, sizeof(*s));
   snprintf(s->service, sizeof(s->service), "https://pds.example.com");
   snprintf(s->handle, sizeof(s->handle), "someone.bsky.social");
   snprintf(s->did, sizeof(s->did), "did:plc:abcdefghijklmnopqrstuvwx");
   snprintf(s->access_jwt, sizeof(s->access_jwt),
            "eyJhbGciOiJIUzI1NiJ9.ACCESSTOKENPAYLOAD.signaturegoeshere");
   snprintf(s->refresh_jwt, sizeof(s->refresh_jwt),
            "eyJhbGciOiJIUzI1NiJ9.REFRESHTOKENPAYLOAD.othersignature");
}

/* A session sealed under a key of zeros, as an earlier build could write it
 * (made with fill_session()). */
static const unsigned char SEALED[] = {
   0x43, 0x4f, 0x42, 0x41, 0x4c, 0x54, 0x53, 0x4e, 0x01, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00, 0xd8, 0xf1, 0xc8, 0x1f, 0x77, 0x4e, 0xe0, 0xfe,
   0x54, 0xd2, 0x24, 0x19, 0xc3, 0x90, 0x1b, 0xb0, 0xe1, 0x27, 0x76, 0xc5,
   0x86, 0x69, 0x54, 0x36, 0xd5, 0xfa, 0x4a, 0x54, 0x0f, 0xc6, 0xbb, 0xed,
   0x73, 0x34, 0x64, 0x86, 0x6e, 0x05, 0x05, 0xa9, 0x6a, 0x6e, 0x34, 0xf4,
   0xc9, 0x8c, 0x20, 0x24, 0xfb, 0x4e, 0x65, 0x86, 0xce, 0x94, 0x62, 0x3f,
   0x6e, 0x28, 0x2a, 0x0e, 0x93, 0x11, 0xea, 0x65, 0x51, 0x09, 0x35, 0x00,
   0x7b, 0x53, 0x3c, 0xe7, 0x6a, 0x87, 0x4b, 0xbe, 0x46, 0x76, 0xd2, 0x72,
   0x32, 0x7c, 0xfc, 0x55, 0xae, 0xcf, 0x09, 0xca, 0x39, 0x11, 0xf2, 0x38,
   0xa6, 0xe1, 0x94, 0x23, 0xa6, 0x0e, 0x59, 0xc7, 0x92, 0xc0, 0x4c, 0x8f,
   0x87, 0x19, 0x40, 0x3c, 0x33, 0xda, 0xc3, 0x81, 0x9b, 0xcf, 0x33, 0x0b,
   0x40, 0x47, 0xbe, 0x1d, 0x58, 0x3f, 0x17, 0x90, 0x08, 0xa0, 0x7a, 0xd9,
   0x2f, 0x01, 0xd3, 0xbe, 0x6b, 0xd0, 0xc1, 0x51, 0xba, 0x0c, 0x58, 0xfc,
   0x91, 0xc8, 0xf8, 0x40, 0xb3, 0x73, 0x0c, 0xbc, 0x8e, 0x40, 0x0e, 0xc4,
   0xbf, 0x03, 0xba, 0x4f, 0xaa, 0x35, 0x43, 0x25, 0x8e, 0xa5, 0x9e, 0x2e,
   0x4e, 0x23, 0x25, 0xed, 0x62, 0xba, 0x05, 0x3f, 0x89, 0xcd, 0x02, 0x26,
   0xd4, 0x76, 0xd1, 0xc7, 0x20, 0xfd, 0xf0, 0xd9, 0xfe, 0x32, 0xc0, 0x65,
   0x49, 0xf1, 0x06, 0x4c, 0x04, 0xca, 0x0f, 0x12, 0x20, 0xd1, 0x23, 0xe9,
   0x68, 0x96, 0xbf, 0xbb, 0x83, 0xcf, 0x64, 0x5a, 0xbd, 0x6d, 0xca, 0x2b,
   0x70, 0x9e, 0x4e, 0xc1, 0xa1, 0xc5, 0xdb, 0x4f
};

#define SLURP_MAX (64 * 1024)
static long slurp(const char *dir, const char *rel, char *out);
static void spill(const char *dir, const char *rel, const char *bytes, long n);

static int rename_fails(const char *from, const char *to);

static int fsync_calls;
static int fsync_fails_from;
static bool fsync_fails_once;

/* Fails the fsync() numbered `fsync_fails_from` and, unless only that one, every
 * later one. */
static int
failing_fsync(int fd)
{
   (void) fd;
   fsync_calls++;
   const bool fail = fsync_fails_once ? fsync_calls == fsync_fails_from
                                      : fsync_calls >= fsync_fails_from;
   return fail ? -1 : 0;
}

static void
fail_fsync(int from, bool once)
{
   fsync_calls = 0;
   fsync_fails_from = from;
   fsync_fails_once = once;
   cobalt_session_store_set_fsync_for_test(failing_fsync);
}

static void
test_session_store_unflushed_reseal(const char *root)
{
   begin("a reseal gives up if the card will not take the new copy");

   char dir[512];
   char key_path[600];
   char session_path[600];
   char tmp_path[600];
   snprintf(dir, sizeof(dir), "%s/users/0", root);
   snprintf(key_path, sizeof(key_path), "%s/device.key", dir);
   snprintf(session_path, sizeof(session_path), "%s/session.dat", dir);
   snprintf(tmp_path, sizeof(tmp_path), "%s/session.dat.tmp", dir);
   static const char ZEROS[32];
   static char now[SLURP_MAX];
   cobalt_stored_session written;
   static cobalt_stored_session read;
   fill_session(&written);

   /* The first flush is the new key's, the second the new copy's. The third
    * set-up has the key already, so the only flush is the copy's. */
   for (int failing = 0; failing < 3; failing++) {
      CHECK(cobalt_session_store_clear());
      spill(dir, "device.key", failing == 2 ? "another key, thirty-two bytes ok" : ZEROS,
            32);
      spill(dir, "session.dat", (const char *) SEALED, sizeof(SEALED));
      fail_fsync(failing == 1 ? 2 : 1, true);
      CHECK(!cobalt_session_store_reseal());
      cobalt_session_store_set_fsync_for_test(NULL);
      CHECK(slurp(dir, "session.dat", now) == (long) sizeof(SEALED) &&
            memcmp(now, SEALED, sizeof(SEALED)) == 0);
      CHECK(access(tmp_path, F_OK) != 0);
      CHECK(access(key_path, F_OK) == 0);
      /* A key that never reached the card is not kept to seal under. */
      if (failing == 0) {
         CHECK(slurp(dir, "device.key", now) != 32);
      }
      CHECK(cobalt_session_store_load(&read));
      CHECK(strcmp(read.refresh_jwt, written.refresh_jwt) == 0);
      CHECK(cobalt_session_store_reseal());
      CHECK(cobalt_session_store_zeros_open(session_path) == 0);
      CHECK(cobalt_session_store_load(&read));
   }

   /* A card that will not rename, nor flush the copy written instead: the
    * flushed temporary file stays. */
   CHECK(cobalt_session_store_clear());
   spill(dir, "device.key", ZEROS, sizeof(ZEROS));
   spill(dir, "session.dat", (const char *) SEALED, sizeof(SEALED));
   cobalt_session_store_set_rename_for_test(rename_fails);
   fail_fsync(4, false); /* key, copy, the shred of the old one, then this */
   CHECK(!cobalt_session_store_reseal());
   CHECK(fsync_calls == 4);
   CHECK(access(tmp_path, F_OK) == 0);
   /* Loading, and trying again, do not give it up while the card is so. */
   for (int again = 0; again < 2; again++) {
      CHECK(cobalt_session_store_load(&read));
      CHECK(strcmp(read.refresh_jwt, written.refresh_jwt) == 0);
      CHECK(!cobalt_session_store_reseal());
      CHECK(access(tmp_path, F_OK) == 0);
   }
   /* A save still finishes, keeping what it was given. */
   fail_fsync(1, false);
   CHECK(cobalt_session_store_save(&written));
   CHECK(cobalt_session_store_load(&read));
   cobalt_session_store_set_fsync_for_test(NULL);
   cobalt_session_store_set_rename_for_test(NULL);
   CHECK(cobalt_session_store_load(&read));
   CHECK(strcmp(read.refresh_jwt, written.refresh_jwt) == 0);

   /* A save keeps refreshed tokens whatever fsync() says. */
   for (int zeroed = 0; zeroed < 2; zeroed++) {
      CHECK(cobalt_session_store_clear());
      if (zeroed) {
         spill(dir, "device.key", ZEROS, sizeof(ZEROS));
         spill(dir, "session.dat", (const char *) SEALED, sizeof(SEALED));
      }
      fail_fsync(1, false);
      CHECK(cobalt_session_store_save(&written));
      cobalt_session_store_set_fsync_for_test(NULL);
      CHECK(cobalt_session_store_load(&read));
      CHECK(cobalt_session_store_zeros_open(session_path) == 0);
   }
   CHECK(cobalt_session_store_clear());
}

/* A card that stops part way through reading the temporary file back. */
static size_t copy_read_calls;
static size_t copy_read_limit;

static size_t
short_copy_read(void *ptr, size_t size, size_t nmemb, FILE *f)
{
   copy_read_calls++;
   return fread(ptr, size, nmemb < copy_read_limit ? nmemb : copy_read_limit,
                f);
}

/* Claims the whole file while leaving a byte of it unread. */
static size_t
lying_copy_read(void *ptr, size_t size, size_t nmemb, FILE *f)
{
   copy_read_calls++;
   const size_t got = fread(ptr, size, nmemb - 1, f);
   (void) got;
   return nmemb;
}

static void
test_session_store_copy_read_error(const char *root)
{
   begin("a short read copying a session in keeps the temporary file");

   char path[512];
   char tmp[512];
   snprintf(path, sizeof(path), "%s/users/0/session.dat", root);
   snprintf(tmp, sizeof(tmp), "%s/users/0/session.dat.tmp", root);
   cobalt_stored_session written;
   static cobalt_stored_session read;
   fill_session(&written);
   CHECK(cobalt_session_store_clear());
   CHECK(cobalt_session_store_save(&written));

   /* Rename will not do it and the copy read stops short, then gives
    * nothing at all: no part copy is left as session.dat, the temporary
    * file stays, and it is what loads. */
   cobalt_session_store_set_rename_for_test(rename_fails);
   for (int i = 0; i < 2; i++) {
      snprintf(written.refresh_jwt, sizeof(written.refresh_jwt),
               "REFRESH-COPY-%d", i);
      copy_read_calls = 0;
      copy_read_limit = i == 0 ? 16 : 0;
      cobalt_session_store_set_copy_read_for_test(short_copy_read);
      CHECK(cobalt_session_store_save(&written));
      CHECK(copy_read_calls == 1);
      CHECK(file_size(tmp) > 0);
      CHECK(file_size(path) < 0);
      CHECK(cobalt_session_store_load(&read));
      CHECK(strcmp(read.refresh_jwt, written.refresh_jwt) == 0);
      CHECK(file_size(tmp) > 0);
      CHECK(file_size(path) < 0);
      /* Reading whole again finishes that swap before the next save. */
      cobalt_session_store_set_copy_read_for_test(NULL);
      CHECK(cobalt_session_store_load(&read));
      CHECK(file_size(path) > 0);
      CHECK(file_size(tmp) < 0);
   }

   /* A read that claims more than it took is caught the same way. */
   snprintf(written.refresh_jwt, sizeof(written.refresh_jwt),
            "REFRESH-COPY-LIE");
   cobalt_session_store_set_copy_read_for_test(lying_copy_read);
   CHECK(cobalt_session_store_save(&written));
   CHECK(file_size(tmp) > 0);
   CHECK(file_size(path) < 0);
   CHECK(cobalt_session_store_load(&read));
   CHECK(strcmp(read.refresh_jwt, written.refresh_jwt) == 0);
   CHECK(file_size(tmp) > 0);

   /* With the card reading whole again, the copy finishes the swap. */
   cobalt_session_store_set_copy_read_for_test(NULL);
   CHECK(cobalt_session_store_load(&read));
   CHECK(strcmp(read.refresh_jwt, written.refresh_jwt) == 0);
   CHECK(file_size(path) > 0);
   CHECK(file_size(tmp) < 0);
   cobalt_session_store_set_rename_for_test(NULL);
   CHECK(cobalt_session_store_clear());
}

/* An erase cut short leaves a key of zeros, which anyone could use. */
static void
test_session_store_zeroed_key(const char *root)
{
   begin("a key file of zeros is not a key");

   char dir[512];
   char key_path[600];
   char session_path[600];
   char tmp_path[600];
   snprintf(dir, sizeof(dir), "%s/users/0", root);
   snprintf(key_path, sizeof(key_path), "%s/device.key", dir);
   snprintf(session_path, sizeof(session_path), "%s/session.dat", dir);
   snprintf(tmp_path, sizeof(tmp_path), "%s/session.dat.tmp", dir);
   static const char ZEROS[32];
   static const char OTHER[] = "another key, thirty-two bytes ok";
   static char now[SLURP_MAX];
   static char before[SLURP_MAX];
   cobalt_stored_session written;
   static cobalt_stored_session read;
   fill_session(&written);

   /* A lone key is replaced before anything is sealed. */
   CHECK(cobalt_session_store_clear());
   spill(dir, "device.key", ZEROS, sizeof(ZEROS));
   CHECK(!cobalt_session_store_reseal());
   CHECK(cobalt_session_store_save(&written));
   CHECK(slurp(dir, "device.key", now) == 32 && memcmp(now, ZEROS, 32) != 0);
   CHECK(!cobalt_session_store_reseal()); /* nothing is sealed under zeros */

   /* A session sealed under zeros opens whatever device.key has become, so an
    * interrupted change of key costs nothing. With no key file at all it does
    * not: that is how an erase leaves what it could not overwrite. */
   for (int key = 0; key < 3; key++) {
      (void) remove(key_path);
      if (key > 0) {
         spill(dir, "device.key", OTHER, key == 1 ? 32 : 5);
      }
      spill(dir, "session.dat", (const char *) SEALED, sizeof(SEALED));
      CHECK(cobalt_session_store_load(&read) == (key > 0));
      CHECK(strcmp(read.did, key > 0 ? written.did : "") == 0);
   }

   /* It is sealed again under a new key: at start-up, or by any save. */
   for (int by_save = 0; by_save < 2; by_save++) {
      CHECK(cobalt_session_store_clear());
      spill(dir, "device.key", ZEROS, sizeof(ZEROS));
      spill(dir, "session.dat", (const char *) SEALED, sizeof(SEALED));
      CHECK(by_save ? cobalt_session_store_save(&written)
                    : cobalt_session_store_reseal());
      CHECK(slurp(dir, "device.key", now) == 32 && memcmp(now, ZEROS, 32) != 0);
      CHECK(cobalt_session_store_zeros_open(session_path) == 0);
      CHECK(access(tmp_path, F_OK) != 0);
      CHECK(cobalt_session_store_load(&read));
      CHECK(strcmp(read.refresh_jwt, written.refresh_jwt) == 0);
   }
   const long n = slurp(dir, "session.dat", before);
   CHECK(!cobalt_session_store_reseal());
   CHECK(slurp(dir, "session.dat", now) == n && memcmp(now, before, n) == 0);

   /* Only an unfinished save is there. */
   CHECK(cobalt_session_store_clear());
   spill(dir, "device.key", ZEROS, sizeof(ZEROS));
   spill(dir, "session.dat.tmp", (const char *) SEALED, sizeof(SEALED));
   CHECK(cobalt_session_store_reseal());
   CHECK(cobalt_session_store_zeros_open(session_path) == 0);
   CHECK(cobalt_session_store_load(&read));

   /* The new copy cannot be written: the old one still opens, and the next
    * try finishes. */
   CHECK(cobalt_session_store_clear());
   spill(dir, "device.key", ZEROS, sizeof(ZEROS));
   spill(dir, "session.dat", (const char *) SEALED, sizeof(SEALED));
   CHECK(mkdir(tmp_path, 0700) == 0);
   CHECK(!cobalt_session_store_reseal());
   CHECK(cobalt_session_store_load(&read));
   CHECK(rmdir(tmp_path) == 0);
   CHECK(cobalt_session_store_reseal());
   CHECK(cobalt_session_store_zeros_open(session_path) == 0);
   CHECK(cobalt_session_store_load(&read));

   /* A half-written copy beside the old one is written over. */
   CHECK(cobalt_session_store_clear());
   spill(dir, "device.key", OTHER, 32);
   spill(dir, "session.dat", (const char *) SEALED, sizeof(SEALED));
   spill(dir, "session.dat.tmp", (const char *) SEALED, 20);
   CHECK(cobalt_session_store_load(&read));
   CHECK(cobalt_session_store_reseal());
   CHECK(cobalt_session_store_zeros_open(session_path) == 0);

   /* No new key can be written: a refreshed session is still saved, as before,
    * rather than lost. */
   CHECK(cobalt_session_store_clear());
   (void) remove(key_path);
   CHECK(mkdir(key_path, 0700) == 0);
   spill(dir, "session.dat", (const char *) SEALED, sizeof(SEALED));
   snprintf(written.refresh_jwt, sizeof(written.refresh_jwt), "rotated");
   /* At start-up it is left exactly as it is. */
   CHECK(!cobalt_session_store_reseal());
   CHECK(slurp(dir, "session.dat", now) == (long) sizeof(SEALED) &&
         memcmp(now, SEALED, sizeof(SEALED)) == 0);
   CHECK(cobalt_session_store_save(&written));
   CHECK(cobalt_session_store_load(&read));
   CHECK(strcmp(read.refresh_jwt, "rotated") == 0);
   CHECK(rmdir(key_path) == 0);

   /* The new key does not read back: start-up changes nothing, and a save
    * keeps the refreshed session under zeros. */
   CHECK(cobalt_session_store_clear());
   spill(dir, "device.key", ZEROS, sizeof(ZEROS));
   spill(dir, "session.dat", (const char *) SEALED, sizeof(SEALED));
   CHECK(chmod(key_path, 0200) == 0); /* takes the write, refuses the read */
   CHECK(!cobalt_session_store_reseal());
   CHECK(slurp(dir, "session.dat", now) == (long) sizeof(SEALED) &&
         memcmp(now, SEALED, sizeof(SEALED)) == 0);
   CHECK(cobalt_session_store_save(&written));
   CHECK(cobalt_session_store_zeros_open(session_path) == 1);
   CHECK(cobalt_session_store_load(&read));
   CHECK(strcmp(read.refresh_jwt, "rotated") == 0);
   CHECK(chmod(key_path, 0600) == 0);

   /* Nothing reads back: the old copy is not touched. */
   CHECK(cobalt_session_store_clear());
   spill(dir, "device.key", ZEROS, sizeof(ZEROS));
   spill(dir, "session.dat", (const char *) SEALED, sizeof(SEALED));
   spill(dir, "session.dat.tmp", "x", 1);
   CHECK(chmod(tmp_path, 0200) == 0);
   CHECK(!cobalt_session_store_save(&written));
   CHECK(slurp(dir, "session.dat", now) == (long) sizeof(SEALED) &&
         memcmp(now, SEALED, sizeof(SEALED)) == 0);

   /* The key file opens but the new key will not go in, as on a full card: the
    * session still loads afterwards. */
   CHECK(cobalt_session_store_clear());
   spill(dir, "device.key", ZEROS, sizeof(ZEROS));
   spill(dir, "session.dat", (const char *) SEALED, sizeof(SEALED));
   struct rlimit limit;
   CHECK(getrlimit(RLIMIT_FSIZE, &limit) == 0);
   struct rlimit none = limit;
   none.rlim_cur = 0;
   (void) fflush(NULL);
   void (*on_full)(int) = signal(SIGXFSZ, SIG_IGN);
   const int limited = setrlimit(RLIMIT_FSIZE, &none);
   const bool resealed = cobalt_session_store_reseal();
   const int restored = setrlimit(RLIMIT_FSIZE, &limit);
   (void) signal(SIGXFSZ, on_full);
   clearerr(stdout);
   CHECK(limited == 0 && restored == 0 && !resealed);
   CHECK(cobalt_session_store_load(&read));
   CHECK(strcmp(read.did, written.did) == 0);
   CHECK(cobalt_session_store_reseal());

   /* A sign-out that cannot overwrite it still does not leave it loadable. */
   CHECK(cobalt_session_store_clear());
   spill(dir, "device.key", OTHER, 32);
   spill(dir, "session.dat", (const char *) SEALED, sizeof(SEALED));
   CHECK(chmod(session_path, 0400) == 0);
   CHECK(!cobalt_session_store_clear());
   CHECK(!cobalt_session_store_load(&read));
   CHECK(chmod(session_path, 0600) == 0);
   CHECK(cobalt_session_store_clear());
}

static void
test_session_store_roundtrip(const char *root)
{
   begin("credential store round trip");

   char session_path[512];
   snprintf(session_path, sizeof(session_path), "%s/users/0/session.dat", root);

   cobalt_stored_session written;
   fill_session(&written);

   CHECK(!cobalt_session_store_exists());
   CHECK(cobalt_session_store_save(&written));
   CHECK(cobalt_session_store_exists());

   cobalt_stored_session read;
   CHECK(cobalt_session_store_load(&read));
   CHECK_STR(read.service, written.service);
   CHECK_STR(read.handle, written.handle);
   CHECK_STR(read.did, written.did);
   CHECK_STR(read.access_jwt, written.access_jwt);
   CHECK_STR(read.refresh_jwt, written.refresh_jwt);

   /* Proves file_contains is actually reading the file, so the four negative
    * assertions below mean something rather than passing vacuously. */
   CHECK(file_contains(session_path, "COBALTSN"));

   /* The whole point of the module: AGENTS.md §7's "at minimum not in
    * plaintext". If a token can be grepped out of the file, it failed. */
   CHECK(!file_contains(session_path, "ACCESSTOKENPAYLOAD"));
   CHECK(!file_contains(session_path, "REFRESHTOKENPAYLOAD"));
   CHECK(!file_contains(session_path, "someone.bsky.social"));
   CHECK(!file_contains(session_path, "did:plc:"));

   /* Saving again must overwrite rather than append. */
   long first = file_size(session_path);
   CHECK(cobalt_session_store_save(&written));
   CHECK(file_size(session_path) == first);

   /*
    * A fresh nonce per save means two saves of identical credentials must not
    * produce identical ciphertext — otherwise CTR would be reusing a keystream
    * across writes, and the XOR of two saved sessions would leak.
    *
    * Compared from HEADER_BYTES onwards deliberately: the header carries the
    * nonce, which of course differs, so including it would make this pass
    * even if the payload were not encrypted at all.
    */
   enum { HEADER_BYTES = 32 };
   static char first_bytes[512];
   static char second_bytes[512];
   FILE *f = fopen(session_path, "rb");
   size_t n1 = f ? fread(first_bytes, 1, sizeof(first_bytes), f) : 0;
   if (f) fclose(f);
   CHECK(cobalt_session_store_save(&written));
   f = fopen(session_path, "rb");
   size_t n2 = f ? fread(second_bytes, 1, sizeof(second_bytes), f) : 0;
   if (f) fclose(f);
   CHECK(n1 > (size_t) HEADER_BYTES && n1 == n2);
   if (n1 > (size_t) HEADER_BYTES && n1 == n2) {
      CHECK(memcmp(first_bytes + HEADER_BYTES, second_bytes + HEADER_BYTES,
                   n1 - HEADER_BYTES) != 0);
   }

   memset(&written, 0, sizeof(written));
   memset(&read, 0, sizeof(read));
}

static void
test_session_store_clear(const char *root)
{
   begin("credential store sign-out");

   char session_path[512];
   char key_path[512];
   snprintf(session_path, sizeof(session_path), "%s/users/0/session.dat", root);
   snprintf(key_path, sizeof(key_path), "%s/users/0/device.key", root);

   cobalt_stored_session written;
   fill_session(&written);
   CHECK(cobalt_session_store_save(&written));

   CHECK(cobalt_session_store_clear());
   CHECK(!cobalt_session_store_exists());
   CHECK(file_size(session_path) == -1);
   /* The device key goes too, so any copy of session.dat taken before signing
    * out is left without the key it was written under. */
   CHECK(file_size(key_path) == -1);

   cobalt_stored_session read;
   CHECK(!cobalt_session_store_load(&read));
   CHECK_STR(read.handle, "");
}

static void
test_session_store_rejects_damage(const char *root)
{
   begin("credential store rejects a damaged or foreign file");

   char session_path[512];
   char key_path[512];
   snprintf(session_path, sizeof(session_path), "%s/users/0/session.dat", root);
   snprintf(key_path, sizeof(key_path), "%s/users/0/device.key", root);

   cobalt_stored_session written;
   fill_session(&written);
   CHECK(cobalt_session_store_save(&written));

   /* Flip a bit in the ciphertext: the payload checksum must catch it rather
    * than handing back a mangled token that would fail confusingly later. */
   FILE *f = fopen(session_path, "r+b");
   CHECK(f != NULL);
   if (f) {
      fseek(f, 40, SEEK_SET);
      int byte = fgetc(f);
      fseek(f, 40, SEEK_SET);
      fputc(byte ^ 0x40, f);
      fclose(f);
   }

   cobalt_stored_session read;
   CHECK(!cobalt_session_store_load(&read));

   /* A session file written under a different device key must be rejected,
    * not silently decrypted into garbage. */
   CHECK(cobalt_session_store_save(&written));
   CHECK(remove(key_path) == 0);
   CHECK(!cobalt_session_store_load(&read));

   /* Something that is not a session file at all. */
   f = fopen(session_path, "wb");
   CHECK(f != NULL);
   if (f) {
      fputs("this is not a session file", f);
      fclose(f);
   }
   CHECK(!cobalt_session_store_load(&read));

   cobalt_session_store_clear();
}

static void
test_session_store_needs_entropy(void)
{
   begin("credential store refuses to run without entropy");

   cobalt_stored_session written;
   fill_session(&written);

   /*
    * With no seeded generator there is no safe way to mint a device key or a
    * CTR nonce, and the platform's own fallback is the tick counter. Saving
    * has to fail rather than produce a file whose key is guessable from the
    * console's uptime.
    */
   cobalt_rng_shutdown();
   CHECK(!cobalt_session_store_save(&written));
   CHECK(!cobalt_session_store_exists());

   unsigned char seed[COBALT_ENTROPY_SEED_SIZE];
   fill_test_seed(seed, 0x11);
   CHECK(cobalt_rng_init(seed, sizeof(seed)));
   CHECK(cobalt_session_store_save(&written));

   cobalt_session_store_clear();
   memset(&written, 0, sizeof(written));
}

/* --- console OAuth storage --- */

static void
fill_oauth_session(cobalt_stored_session *s, const char *refresh)
{
   memset(s, 0, sizeof(*s));
   s->kind = COBALT_SESSION_OAUTH;
   snprintf(s->service, sizeof(s->service), "https://pds.example.com");
   snprintf(s->handle, sizeof(s->handle), "someone.bsky.social");
   snprintf(s->did, sizeof(s->did), "did:plc:abcdefghijklmnopqrstuvwx");
   snprintf(s->issuer, sizeof(s->issuer), "https://auth.example.com");
   snprintf(s->session_json, sizeof(s->session_json),
            "{\"refresh_token\":\"%s\",\"dpop_key\":\"DPOPPRIVATEKEYMATERIAL\"}", refresh);
}

/* The format version byte, after the eight of magic. */
static int
stored_version(const char *path)
{
   FILE *f = fopen(path, "rb");
   if (!f || fseek(f, 8, SEEK_SET) != 0) {
      if (f) fclose(f);
      return -1;
   }
   const int v = fgetc(f);
   fclose(f);
   return v;
}

static int
rename_fails(const char *from, const char *to)
{
   (void) from;
   (void) to;
   return -1;
}

static void
test_session_store_oauth(const char *root)
{
   begin("credential store: console OAuth sessions");

   char path[512];
   char tmp[512];
   snprintf(path, sizeof(path), "%s/users/0/session.dat", root);
   snprintf(tmp, sizeof(tmp), "%s/users/0/session.dat.tmp", root);

   /* App-password and node sessions keep the format older builds read. */
   cobalt_stored_session legacy;
   fill_session(&legacy);
   CHECK(cobalt_session_store_save(&legacy));
   CHECK(stored_version(path) == 1);
   cobalt_stored_session read;
   CHECK(cobalt_session_store_load(&read));
   CHECK(read.kind == COBALT_SESSION_LEGACY);
   CHECK_STR(read.session_json, "");

   cobalt_stored_session written;
   fill_oauth_session(&written, "REFRESH-ONE");
   snprintf(written.access_jwt, sizeof(written.access_jwt), "NOTKEPT");
   CHECK(cobalt_session_store_save(&written));
   CHECK(stored_version(path) == 2);
   CHECK(!file_contains(path, "REFRESH-ONE"));
   CHECK(!file_contains(path, "DPOPPRIVATEKEYMATERIAL"));
   CHECK(cobalt_session_store_load(&read));
   CHECK(read.kind == COBALT_SESSION_OAUTH);
   CHECK_STR(read.service, written.service);
   CHECK_STR(read.handle, written.handle);
   CHECK_STR(read.did, written.did);
   CHECK_STR(read.issuer, written.issuer);
   CHECK_STR(read.session_json, written.session_json);
   CHECK_STR(read.refresh_jwt, "");
   CHECK_STR(read.access_jwt, "");

   /* The longest session the field holds comes back whole. */
   static cobalt_stored_session big;
   fill_oauth_session(&big, "REFRESH-BIG");
   memset(big.session_json, 'j', sizeof(big.session_json) - 1);
   big.session_json[sizeof(big.session_json) - 1] = '\0';
   CHECK(cobalt_session_store_save(&big));
   CHECK(cobalt_session_store_load(&read));
   CHECK(strlen(read.session_json) == COBALT_SESSION_JSON_MAX - 1);
   CHECK(strcmp(read.session_json, big.session_json) == 0);
   /* A file cut short is not a session. */
   CHECK(truncate(path, file_size(path) - 1) == 0);
   CHECK(!cobalt_session_store_load(&read));
   CHECK(cobalt_session_store_save(&written));

   /* Too long for its field, or not enough to resume: refused, never clipped,
    * and what was saved stays. */
   static cobalt_stored_session bad;
   fill_oauth_session(&bad, "REFRESH-BAD");
   memset(bad.session_json, 'k', sizeof(bad.session_json));
   CHECK(!cobalt_session_store_save(&bad));
   fill_oauth_session(&bad, "REFRESH-BAD");
   bad.session_json[0] = '\0';
   CHECK(!cobalt_session_store_save(&bad));
   fill_oauth_session(&bad, "REFRESH-BAD");
   bad.issuer[0] = '\0';
   CHECK(!cobalt_session_store_save(&bad));
   CHECK(cobalt_session_store_load(&read));
   CHECK(strstr(read.session_json, "REFRESH-ONE") != NULL);

   /* A card that will not rename is written to directly instead. */
   fill_oauth_session(&written, "REFRESH-TWO");
   cobalt_session_store_set_rename_for_test(rename_fails);
   CHECK(cobalt_session_store_save(&written));
   CHECK(file_size(path) > 0);
   CHECK(file_size(tmp) < 0);
   fill_oauth_session(&written, "REFRESH-THREE");
   CHECK(cobalt_session_store_save(&written));
   CHECK(cobalt_session_store_load(&read));
   CHECK(strstr(read.session_json, "REFRESH-THREE") != NULL);

   /* session.dat that can be neither replaced nor written: the temporary file
    * holds the session, is what loads, and is not written over. */
   char inside[600];
   snprintf(inside, sizeof(inside), "%s/held", path);
   CHECK(remove(path) == 0);
   CHECK(mkdir(path, 0700) == 0);
   FILE *held = fopen(inside, "wb");
   CHECK(held != NULL);
   if (held) fclose(held);
   fill_oauth_session(&written, "REFRESH-FOUR");
   CHECK(cobalt_session_store_save(&written));
   CHECK(file_size(tmp) > 0);
   fill_oauth_session(&written, "REFRESH-FIVE");
   CHECK(!cobalt_session_store_save(&written));
   CHECK(cobalt_session_store_load(&read));
   CHECK(strstr(read.session_json, "REFRESH-FOUR") != NULL);
   CHECK(remove(inside) == 0);
   CHECK(rmdir(path) == 0);
   cobalt_session_store_set_rename_for_test(NULL);
   CHECK(cobalt_session_store_load(&read));
   CHECK(file_size(path) > 0);
   CHECK(file_size(tmp) < 0);

   /* Stopped before the swap, with the older session still in place: the
    * temporary file is the newer one. */
   char older[600];
   snprintf(older, sizeof(older), "%s.older", path);
   CHECK(rename(path, older) == 0);
   fill_oauth_session(&written, "REFRESH-TWO");
   CHECK(cobalt_session_store_save(&written));
   CHECK(rename(path, tmp) == 0);
   CHECK(rename(older, path) == 0);
   CHECK(cobalt_session_store_load(&read));
   CHECK(strstr(read.session_json, "REFRESH-TWO") != NULL);

   /* A half-written temporary file is not a session. */
   FILE *f = fopen(tmp, "wb");
   CHECK(f != NULL);
   if (f) {
      fputs("COBALTSN half", f);
      fclose(f);
   }
   CHECK(cobalt_session_store_load(&read));
   CHECK(strstr(read.session_json, "REFRESH-TWO") != NULL);

   /* Sign-out takes the temporary file too. */
   CHECK(cobalt_session_store_clear());
   CHECK(file_size(path) < 0);
   CHECK(file_size(tmp) < 0);
   CHECK(!cobalt_session_store_exists());

   memset(&written, 0, sizeof(written));
   memset(&read, 0, sizeof(read));
}

static void
test_signin_oauth_handle(void)
{
   begin("console OAuth takes a handle, and asks for narrow scopes");
   const char *why = NULL;
   CHECK_STR(cobalt_signin_handle("someone.bsky.social", &why), "someone.bsky.social");
   CHECK(why == NULL);
   CHECK_STR(cobalt_signin_handle("@someone.test", &why), "someone.test");
   CHECK(cobalt_signin_handle("did:plc:abc", &why) == NULL);
   CHECK(why && strstr(why, "DID"));
   CHECK(cobalt_signin_handle("me@example.com", &why) == NULL);
   CHECK(why && strstr(why, "email"));
   CHECK(cobalt_signin_handle("", &why) == NULL);
   CHECK(cobalt_signin_handle(NULL, NULL) == NULL);

   const char *scope = cobalt_oauth_scope();
   CHECK(strncmp(scope, "atproto ", 8) == 0);
   CHECK(strstr(scope, " blob:image/*") != NULL);
   CHECK(strstr(scope, " repo:app.bsky.feed.post") != NULL);
   /* A custom feed needs both, or the PDS refuses it. */
   CHECK(strstr(scope, "&lxm=app.bsky.feed.getFeed&") != NULL);
   CHECK(strstr(scope, "&lxm=app.bsky.feed.getFeedSkeleton&") != NULL);
   CHECK(strstr(scope, "transition:") == NULL);
   CHECK(strchr(scope, '#') == NULL);

   /* The document to be hosted asks for the same list, to the byte. */
   static char doc[8192], wanted[4096];
   FILE *f = fopen("../docs/oauth-client-metadata.json", "rb");
   CHECK(f != NULL);
   if (f) {
      const size_t n = fread(doc, 1, sizeof(doc) - 1, f);
      doc[n] = '\0';
      fclose(f);
   }
   const int len = snprintf(wanted, sizeof(wanted), "\"scope\": \"%s\"", scope);
   CHECK(len > 0 && len < (int) sizeof(wanted));
   CHECK(strstr(doc, wanted) != NULL);
}

/* --- keyboard --- */

/* One frame in which exactly `btn` was pressed. */
static cobalt_input
tap(cobalt_button btn)
{
   cobalt_input in;
   memset(&in, 0, sizeof(in));
   in.pressed[btn] = true;
   in.held[btn] = true;
   return in;
}

static void
type_key(cobalt_keyboard *kb, int row, int col)
{
   kb->row = row;
   kb->col = col;
   cobalt_input in = tap(COBALT_BTN_CONFIRM);
   cobalt_keyboard_update(kb, &in);
}

static void
test_keyboard_typing(void)
{
   begin("keyboard typing and layers");

   char buffer[16] = "";
   cobalt_keyboard kb;
   cobalt_keyboard_open(&kb, buffer, sizeof(buffer), false, false);

   /* Row 1 is "qwertyuiop". */
   type_key(&kb, 1, 0);
   type_key(&kb, 1, 1);
   CHECK_STR(buffer, "qw");

   /* Function row, first key: shift. It is sticky, so both following letters
    * come out capitalised. */
   type_key(&kb, 4, 0);
   type_key(&kb, 1, 0);
   type_key(&kb, 1, 1);
   CHECK_STR(buffer, "qwQW");

   /* Shift again to go back down. */
   type_key(&kb, 4, 0);
   type_key(&kb, 1, 2);
   CHECK_STR(buffer, "qwQWe");

   /* Space bar is the third function key. */
   type_key(&kb, 4, 2);
   CHECK_STR(buffer, "qwQWe ");

   /* B is backspace, without having to walk the focus to the Del key. */
   cobalt_input back = tap(COBALT_BTN_BACK);
   cobalt_keyboard_update(&kb, &back);
   CHECK_STR(buffer, "qwQWe");

   /* Del key (fourth function key) does the same thing. */
   type_key(&kb, 4, 3);
   CHECK_STR(buffer, "qwQW");

   /* OK and Cancel are reported to the caller rather than editing. */
   kb.row = 4;
   kb.col = 4;
   cobalt_input confirm = tap(COBALT_BTN_CONFIRM);
   CHECK(cobalt_keyboard_update(&kb, &confirm) == COBALT_KB_ACCEPTED);
   kb.row = 4;
   kb.col = 5;
   CHECK(cobalt_keyboard_update(&kb, &confirm) == COBALT_KB_CANCELLED);
   CHECK_STR(buffer, "qwQW");

   /* The Emoji key swaps in a layer of multi-byte characters; typing one
    * appends its whole UTF-8 sequence and Del removes it in one step. */
   buffer[0] = '\0';
   type_key(&kb, 4, 6);
   type_key(&kb, 0, 0);
   CHECK_STR(buffer, "\xF0\x9F\x98\x80");
   type_key(&kb, 4, 3);
   CHECK_STR(buffer, "");
}

/*
 * A post's draft needs paragraph breaks, so the keyboard it is typed on has a
 * Ret key; a handle, a password or a query is one line and keeps the wider
 * space bar. The text renderer already breaks on '\n', so nothing else has to
 * change for the break to survive into the card.
 */
static void
test_keyboard_multiline(void)
{
   begin("a post's keyboard types line breaks; a one-line field has no Ret");

   char buffer[32] = "";
   cobalt_keyboard kb;
   cobalt_keyboard_open(&kb, buffer, sizeof(buffer), false, true);

   /* Row 1 is "qwertyuiop"; the function row is Shift, #+=, Space, Del, Ret,
    * OK, Cancel, Emoji. */
   type_key(&kb, 1, 0);
   type_key(&kb, 4, 4);
   type_key(&kb, 1, 1);
   CHECK_STR(buffer, "q\nw");

   /* B steps over a break like any other byte. */
   cobalt_input back = tap(COBALT_BTN_BACK);
   cobalt_keyboard_update(&kb, &back);
   CHECK_STR(buffer, "q\n");

   /* The same key on a single-line field is OK, which reports to the caller
    * and leaves the buffer alone. */
   char single[8] = "";
   cobalt_keyboard_open(&kb, single, sizeof(single), false, false);
   type_key(&kb, 4, 4);
   CHECK_STR(single, "");
}

static void
test_keyboard_bounds(void)
{
   begin("keyboard respects the buffer it was given");

   char buffer[4] = "";
   cobalt_keyboard kb;
   cobalt_keyboard_open(&kb, buffer, sizeof(buffer), false, false);

   for (int i = 0; i < 10; i++) {
      type_key(&kb, 1, 0);
   }
   /* Three characters plus a terminator, and no overrun. */
   CHECK_STR(buffer, "qqq");

   /* Backspacing an empty buffer must not walk backwards out of it. */
   char empty[8] = "";
   cobalt_keyboard_open(&kb, empty, sizeof(empty), false, false);
   cobalt_input back = tap(COBALT_BTN_BACK);
   cobalt_keyboard_update(&kb, &back);
   cobalt_keyboard_update(&kb, &back);
   CHECK_STR(empty, "");
}

static void
test_keyboard_multibyte(void)
{
   begin("keyboard deletes whole codepoints");

   /* Seeded from stored text rather than typed: display names and handles are
    * UTF-8, and deleting one byte of a multi-byte sequence would leave a
    * dangling continuation byte that renders as tofu. */
   char buffer[32] = "caf\xc3\xa9";   /* "café" */
   cobalt_keyboard kb;
   cobalt_keyboard_open(&kb, buffer, sizeof(buffer), false, false);

   cobalt_input back = tap(COBALT_BTN_BACK);
   cobalt_keyboard_update(&kb, &back);
   CHECK_STR(buffer, "caf");
}

static void
test_keyboard_display(void)
{
   begin("keyboard display text");

   char buffer[64] = "hello";
   cobalt_keyboard kb;
   char shown[32];

   /* Plain text, with a caret so an empty field still reads as focused. */
   cobalt_keyboard_open(&kb, buffer, sizeof(buffer), false, false);
   cobalt_keyboard_display_text(&kb, shown, sizeof(shown));
   CHECK_STR(shown, "hello_");

   /* Masked: one dot per character, never the characters themselves. */
   cobalt_keyboard_open(&kb, buffer, sizeof(buffer), true, false);
   cobalt_keyboard_display_text(&kb, shown, sizeof(shown));
   CHECK_STR(shown, "*****_");

   /* A masked multi-byte string is masked per character, not per byte. */
   char accented[32] = "caf\xc3\xa9";
   cobalt_keyboard_open(&kb, accented, sizeof(accented), true, false);
   cobalt_keyboard_display_text(&kb, shown, sizeof(shown));
   CHECK_STR(shown, "****_");

   /* Longer than the field: the tail is kept, because that is where the caret
    * is, and the window never opens mid-codepoint. */
   char lengthy[64] = "abcdefghijklmnopqrstuvwxyz";
   cobalt_keyboard_open(&kb, lengthy, sizeof(lengthy), false, false);
   char narrow[8];
   cobalt_keyboard_display_text(&kb, narrow, sizeof(narrow));
   CHECK_STR(narrow, "uvwxyz_");

   /* An empty buffer is just the caret. */
   char blank[8] = "";
   cobalt_keyboard_open(&kb, blank, sizeof(blank), false, false);
   cobalt_keyboard_display_text(&kb, shown, sizeof(shown));
   CHECK_STR(shown, "_");
}


/* --- feed formatting --- */

static void
test_feed_text(void)
{
   begin("post text truncation");

   char out[16];

   cobalt_feed_copy_text(out, sizeof(out), "short");
   CHECK_STR(out, "short");

   cobalt_feed_copy_text(out, sizeof(out), "");
   CHECK_STR(out, "");

   cobalt_feed_copy_text(out, sizeof(out), NULL);
   CHECK_STR(out, "");

   /* Exactly filling the buffer must not be treated as overflow. */
   cobalt_feed_copy_text(out, sizeof(out), "123456789012345");
   CHECK_STR(out, "123456789012345");

   /* One byte over: truncated with an ellipsis, still NUL-terminated. */
   cobalt_feed_copy_text(out, sizeof(out), "1234567890123456");
   CHECK(strlen(out) < sizeof(out));
   CHECK(strcmp(out, "1234567890123456") != 0);
   CHECK(strstr(out, "...") != NULL);

   /*
    * Post text is arbitrary UTF-8 (AGENTS.md §5). A cut through a multi-byte
    * sequence would render as tofu, so truncation has to land on a codepoint
    * boundary — checked by confirming no trailing continuation byte survives.
    */
   char wide[24];
   cobalt_feed_copy_text(wide, sizeof(wide),
                         "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e"
                         "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e"
                         "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e");
   size_t n = strlen(wide);
   CHECK(n < sizeof(wide));
   for (size_t i = 0; i < n; i++) {
      /* Every lead byte must be followed by its full complement of
       * continuation bytes; a dangling one means the cut was mid-sequence. */
      unsigned char c = (unsigned char) wide[i];
      if ((c & 0xE0) == 0xC0) {
         CHECK(i + 1 < n && ((unsigned char) wide[i + 1] & 0xC0) == 0x80);
      } else if ((c & 0xF0) == 0xE0) {
         CHECK(i + 2 < n && ((unsigned char) wide[i + 2] & 0xC0) == 0x80);
      }
   }
}

static void
test_feed_counts(void)
{
   begin("engagement counts");

   char out[COBALT_POST_META_MAX];

   /* A post nobody has touched gets no line at all, rather than three zeroes. */
   cobalt_feed_format_counts(out, sizeof(out), 0, 0, 0);
   CHECK_STR(out, "");

   cobalt_feed_format_counts(out, sizeof(out), 0, 0, 1);
   CHECK_STR(out, "1 like");

   cobalt_feed_format_counts(out, sizeof(out), 1, 0, 0);
   CHECK_STR(out, "1 reply");

   /* Plurals, and the separator only between present items. */
   cobalt_feed_format_counts(out, sizeof(out), 2, 0, 5);
   CHECK_STR(out, "2 replies \xc2\xb7 5 likes");

   cobalt_feed_format_counts(out, sizeof(out), 12, 30, 88);
   CHECK_STR(out, "12 replies \xc2\xb7 30 reposts \xc2\xb7 88 likes");

   /* Negative counts should never arrive, but must not produce "-1 likes". */
   cobalt_feed_format_counts(out, sizeof(out), -1, 0, 3);
   CHECK_STR(out, "3 likes");

   /* A tiny buffer drops what will not fit rather than overflowing. */
   char tiny[12];
   cobalt_feed_format_counts(tiny, sizeof(tiny), 1000000, 2000000, 3000000);
   CHECK(strlen(tiny) < sizeof(tiny));
}

static void
test_feed_embeds(void)
{
   begin("embed notes");

   /* The wire carries view variants, so matching is on prefix. */
   CHECK_STR(cobalt_feed_embed_note("app.bsky.embed.images#view"), "[image]");
   CHECK_STR(cobalt_feed_embed_note("app.bsky.embed.gallery#view"), "[gallery]");
   CHECK_STR(cobalt_feed_embed_note("app.bsky.embed.video#view"), "[video]");
   CHECK_STR(cobalt_feed_embed_note("app.bsky.embed.external#view"), "[link]");
   CHECK_STR(cobalt_feed_embed_note("app.bsky.embed.record#viewRecord"), "[quote]");

   /* recordWithMedia is a longer prefix than record and must win. */
   CHECK_STR(cobalt_feed_embed_note("app.bsky.embed.recordWithMedia#view"),
             "[quote + media]");

   /* An unknown or missing type draws nothing rather than a wrong guess. */
   CHECK_STR(cobalt_feed_embed_note("app.bsky.embed.somethingNew#view"), "");
   CHECK_STR(cobalt_feed_embed_note(""), "");
   CHECK_STR(cobalt_feed_embed_note(NULL), "");
}

/* --- hydrated external cards --- */

static const char *const CARD_ARTICLE =
   "{\"data\":{\"$type\":\"app.bsky.embed.external#viewArticle\","
   "\"uri\":\"https://example.com/article\",\"title\":\"A hydrated article\","
   "\"description\":\"The article description.\","
   "\"image\":\"https://cdn.test/article.jpg\","
   "\"publisher\":{\"title\":\"Example Press\"},\"readingTime\":6}}";

static const char *const CARD_GALLERY =
   "{\"data\":{\"$type\":\"app.bsky.embed.external#viewGallery\","
   "\"title\":\"A hydrated gallery\",\"description\":\"Four pictures.\","
   "\"items\":["
   "{\"thumbnail\":\"https://cdn.test/g1.jpg\",\"alt\":\"one\",\"aspectRatio\":{\"width\":4,\"height\":3}},"
   "{\"thumbnail\":\"https://cdn.test/g2.jpg\",\"alt\":\"two\"},"
   "{\"thumbnail\":\"https://cdn.test/g3.jpg\"},"
   "{\"thumbnail\":\"https://cdn.test/g4.jpg\"}]}}";

static const char *const CARD_LIVESTREAM =
   "{\"data\":{\"$type\":\"app.bsky.embed.external#viewLivestream\","
   "\"title\":\"A hydrated livestream\",\"description\":\"Live from the studio.\","
   "\"image\":\"https://cdn.test/live.jpg\",\"active\":true}}";

static const char *const CARD_PUBLICATION =
   "{\"data\":{\"$type\":\"app.bsky.embed.external#viewArticlePublication\","
   "\"title\":\"Example Press\",\"description\":\"A publication.\"}}";

static const char *s_card_body;
static int s_card_calls;

static bool
card_fetch(const char *url, cobalt_http_response *out)
{
   (void) url;
   s_card_calls++;
   if (!s_card_body) {
      return false;
   }
   const size_t n = strlen(s_card_body);
   out->data = (unsigned char *) malloc(n + 1);
   if (!out->data) {
      return false;
   }
   memcpy(out->data, s_card_body, n + 1);
   out->size = n;
   out->status = 200;
   return true;
}

static void
test_external_cards(void)
{
   begin("hydrated external cards");

   cobalt_external_card card;
   CHECK(cobalt_external_card_parse(CARD_ARTICLE, strlen(CARD_ARTICLE), &card));
   CHECK(card.kind == COBALT_EXTERNAL_CARD_ARTICLE);
   CHECK_STR(card.title, "A hydrated article");
   CHECK_STR(card.source_title, "Example Press");
   CHECK(card.reading_time == 6);
   CHECK_STR(card.image, "https://cdn.test/article.jpg");

   CHECK(cobalt_external_card_parse(CARD_GALLERY, strlen(CARD_GALLERY), &card));
   CHECK(card.kind == COBALT_EXTERNAL_CARD_GALLERY);
   CHECK(card.image_count == 4);
   CHECK(card.photo_count == 4);
   CHECK_STR(card.images[0].alt, "one");
   CHECK(card.images[0].aspect_w == 4 && card.images[0].aspect_h == 3);
   CHECK_STR(card.image, "https://cdn.test/g1.jpg");

   CHECK(cobalt_external_card_parse(CARD_LIVESTREAM, strlen(CARD_LIVESTREAM), &card));
   CHECK(card.kind == COBALT_EXTERNAL_CARD_LIVESTREAM);
   CHECK(card.live);

   /* A publication has no body of its own; the legacy link card already drew
    * it, so it stays a plain card rather than becoming an empty article. */
   CHECK(!cobalt_external_card_parse(CARD_PUBLICATION,
                                     strlen(CARD_PUBLICATION), &card));
   CHECK(!cobalt_external_card_parse("{}", 2, &card));
   CHECK(!cobalt_external_card_parse("not json", 8, &card));

   char request[1600];
   CHECK(cobalt_external_card_url("https://example.com/a?b=1",
      "at://did:plc:abc/site.standard.document/x", request, sizeof(request)));
   CHECK(strstr(request, "https://public.api.bsky.app/xrpc/"
                         "app.bsky.embed.getEmbedExternalView?url=") != NULL);
   CHECK(strstr(request, "https%3A%2F%2Fexample.com%2Fa%3Fb%3D1") != NULL);
   CHECK(strstr(request, "canonicalUri=at%3A%2F%2Fdid%3Aplc%3Aabc") != NULL);

   /* The lookup queues one request, never repeats it, and remembers a failed
    * answer so scrolling does not retry it every frame. */
   cobalt_external_card_set_fetcher(card_fetch);
   cobalt_external_card_reset_for_test();
   s_card_calls = 0;
   s_card_body = CARD_ARTICLE;
   CHECK(cobalt_external_card_lookup("https://example.com/article",
                                     "at://did:plc:abc/site.standard.document/x")
         == NULL);
   CHECK(s_card_calls == 0);
   CHECK(cobalt_external_card_drain() == 1);
   CHECK(s_card_calls == 1);
   const cobalt_external_card *ready = cobalt_external_card_lookup(
      "https://example.com/article",
      "at://did:plc:abc/site.standard.document/x");
   CHECK(ready != NULL && ready->kind == COBALT_EXTERNAL_CARD_ARTICLE);
   CHECK(cobalt_external_card_lookup(
            "https://example.com/article",
            "at://did:plc:abc/site.standard.document/x") == ready);
   CHECK(cobalt_external_card_drain() == 0);
   CHECK(s_card_calls == 1);

   s_card_body = NULL;
   CHECK(cobalt_external_card_lookup("https://example.com/missing",
                                     "at://did:plc:abc/site.standard.document/m")
         == NULL);
   CHECK(cobalt_external_card_drain() == 1);
   CHECK(cobalt_external_card_lookup("https://example.com/missing",
                                     "at://did:plc:abc/site.standard.document/m")
         == NULL);
   CHECK(cobalt_external_card_drain() == 0);

   cobalt_external_card_set_fetcher(NULL);
   cobalt_external_card_reset_for_test();
}

static void
test_prefs(void)
{
   begin("muted words and hide reposts");

   cobalt_prefs p;
   cobalt_prefs_clear(&p);
   CHECK(!cobalt_prefs_text_is_muted(&p, "anything", NULL, 0));
   CHECK(!wf_muted_list_add(&p.muted, "", true, false, false, NULL));

   /* The matching rules are Wolfram's and pinned by its vectors; here, that a
    * list reaches them and that a tag mute applies to a post's tag facets. */
   CHECK(wf_muted_list_add(&p.muted, "cat", true, false, false, NULL));
   CHECK(wf_muted_list_add(&p.muted, "spoilers", false, true, false, NULL));
   CHECK(cobalt_prefs_text_is_muted(&p, "I like my cat.", NULL, 0));
   CHECK(!cobalt_prefs_text_is_muted(&p, "a category", NULL, 0));
   const char *tags[] = {"Spoilers"};
   CHECK(cobalt_prefs_text_is_muted(&p, "text", tags, 1));
   CHECK(!cobalt_prefs_text_is_muted(&p, "spoilers in the text", NULL, 0));
   CHECK(!cobalt_prefs_text_is_muted(NULL, "cat", NULL, 0));
   CHECK(p.muted.count == 2);

   /* A word set to spare followed accounts hides only the others' posts; an
    * ordinary word hides both. */
   static cobalt_feed follows;
   memset(&follows, 0, sizeof(follows));
   CHECK(wf_muted_list_add(&p.muted, "dog", true, false, true, NULL));
   for (int i = 0; i < 4; i++) {
      snprintf(follows.posts[i].text, sizeof(follows.posts[i].text), "%s",
               i < 2 ? "a dog" : "a cat");
      follows.posts[i].following_author = i % 2 == 0;
   }
   follows.count = 4;
   CHECK(cobalt_prefs_filter_feed(&p, &follows, 0, true) == 3);
   CHECK(follows.count == 1 && follows.posts[0].following_author);
   CHECK(strcmp(follows.posts[0].text, "a dog") == 0);

   /* Hide reposts is Cobalt's own rule, and only on the home timeline. */
   static cobalt_feed feed;
   memset(&feed, 0, sizeof(feed));
   cobalt_prefs_clear(&p);
   p.hide_reposts = true;
   for (int i = 0; i < 4; i++) {
      snprintf(feed.posts[i].text, sizeof(feed.posts[i].text), "post %d", i);
   }
   snprintf(feed.posts[2].reposted_by, sizeof(feed.posts[2].reposted_by), "someone");
   feed.count = 4;

   CHECK(cobalt_prefs_filter_feed(&p, &feed, 0, false) == 0);
   CHECK(feed.count == 4);
   CHECK(cobalt_prefs_filter_feed(&p, &feed, 1, true) == 1);
   CHECK(feed.count == 3);
   CHECK_STR(feed.posts[1].text, "post 1");
   CHECK_STR(feed.posts[2].text, "post 3");
}

/* --- first-run seed from touch input --- */

static void
feed_scribble(cobalt_gather *g, int n, int step_x, int step_y, uint32_t tick0)
{
   /* A zig-zag across the panel, offset every call so cells differ. */
   for (int i = 0; i < n; i++) {
      int x = (i * step_x) % COBALT_GATHER_PANEL_W;
      int y = (i * step_y) % COBALT_GATHER_PANEL_H;
      cobalt_gather_add(g, x, y, tick0 + (uint32_t) i * 7919u);
   }
}

static void
put_bytes_short(const char *path)
{
   FILE *f = fopen(path, "wb");
   CHECK(f != NULL);
   if (f) {
      fputs("short", f);
      fclose(f);
   }
}

static void
test_entropy_boot_seed(const char *root)
{
   begin("the working seed differs from one start to the next");

   char path[512];
   snprintf(path, sizeof(path), "%s/boot-seed.bin", root);
   unsigned char file[COBALT_ENTROPY_SEED_SIZE], after[COBALT_ENTROPY_SEED_SIZE];
   unsigned char one[COBALT_ENTROPY_SEED_SIZE], two[COBALT_ENTROPY_SEED_SIZE];
   for (int i = 0; i < COBALT_ENTROPY_SEED_SIZE; i++) {
      file[i] = (unsigned char) i;
   }
   CHECK(cobalt_entropy_seed_save(path, file));

   CHECK(cobalt_entropy_seed_begin(path, 1000u, 7u, one));
   CHECK(cobalt_entropy_seed_begin(path, 1000u, 7u, two));
   CHECK(memcmp(one, two, sizeof(one)) == 0);
   CHECK(memcmp(one, file, 32) != 0);
   CHECK(memcmp(one + 32, file + 32, 32) != 0);

   /* The same file at a later time, and at the same time on another tick. */
   CHECK(cobalt_entropy_seed_begin(path, 2000u, 7u, two));
   CHECK(memcmp(one, two, 32) != 0);
   CHECK(memcmp(one + 32, two + 32, 32) != 0);
   CHECK(cobalt_entropy_seed_begin(path, 1000u, 8u, two));
   CHECK(memcmp(one, two, 32) != 0);
   CHECK(memcmp(one + 32, two + 32, 32) != 0);

   /* The generator built on it differs too. */
   unsigned char drawn[32], other[32];
   const bool was_ready = cobalt_rng_ready();
   CHECK(cobalt_entropy_seed_begin(path, 2000u, 7u, two));
   CHECK(cobalt_rng_init(one, sizeof(one)));
   CHECK(cobalt_rng_bytes(drawn, sizeof(drawn)));
   CHECK(cobalt_rng_init(two, sizeof(two)));
   CHECK(cobalt_rng_bytes(other, sizeof(other)));
   CHECK(memcmp(drawn, other, sizeof(drawn)) != 0);
   /* Leave the generator ready or not, as it was found. */
   if (!was_ready) {
      cobalt_rng_shutdown();
   }

   /* Another file at the same moment. */
   file[0] ^= 1u;
   CHECK(cobalt_entropy_seed_save(path, file));
   CHECK(cobalt_entropy_seed_begin(path, 1000u, 7u, two));
   CHECK(memcmp(one, two, 32) != 0);
   CHECK(memcmp(one + 32, two + 32, 32) != 0);

   /* Reading it changes nothing on the card. */
   CHECK(cobalt_entropy_seed_load(path, after));
   CHECK(memcmp(after, file, sizeof(file)) == 0);

   /* The clock never stands in for a seed. */
   static const unsigned char zero[COBALT_ENTROPY_SEED_SIZE];
   put_bytes_short(path);
   memset(two, 0xa5, sizeof(two));
   CHECK(!cobalt_entropy_seed_begin(path, 1000u, 7u, two));
   CHECK(memcmp(two, zero, sizeof(two)) == 0);
   memset(two, 0xa5, sizeof(two));
   CHECK(!cobalt_entropy_seed_begin("/nonexistent-dir/x/entropy.bin", 1000u, 7u, two));
   CHECK(memcmp(two, zero, sizeof(two)) == 0);
}

static size_t
slurp_bytes(const char *path, unsigned char *out, size_t size)
{
   FILE *f = fopen(path, "rb");
   if (!f) {
      return 0;
   }
   const size_t n = fread(out, 1, size, f);
   fclose(f);
   return n;
}

static void
test_entropy_provisioning(const char *root)
{
   begin("generators are enabled only when provisioning completes");

   char dir[512], seed_path[600], block[600], session[600], key[600];
   snprintf(dir, sizeof(dir), "%s/provision", root);
   snprintf(seed_path, sizeof(seed_path), "%s/entropy.bin", dir);
   snprintf(block, sizeof(block), "%s/entropy.bin.tmp", dir);
   char cmd[600];
   snprintf(cmd, sizeof(cmd), "rm -rf '%s'", dir);
   CHECK(system(cmd) == 0);
   CHECK(mkdir(dir, 0700) == 0);
   cobalt_test_set_root(dir);
   CHECK(cobalt_userdata_init(0x80000001u) == COBALT_USERDATA_READY);
   CHECK(cobalt_user_path(session, sizeof(session), "session.dat"));
   CHECK(cobalt_user_path(key, sizeof(key), "device.key"));
   const bool was_ready = cobalt_rng_ready();

   unsigned char seed[COBALT_ENTROPY_SEED_SIZE];
   unsigned char now[COBALT_ENTROPY_SEED_SIZE + 1];
   for (int i = 0; i < COBALT_ENTROPY_SEED_SIZE; i++) {
      seed[i] = (unsigned char) (200 - i);
   }
   CHECK(cobalt_entropy_seed_save(seed_path, seed));

   /* A saved sign-in, which must come through untouched. */
   CHECK(cobalt_rng_init(seed, sizeof(seed)));
   static cobalt_stored_session stored;
   memset(&stored, 0, sizeof(stored));
   snprintf(stored.service, sizeof(stored.service), "https://pds.example");
   snprintf(stored.handle, sizeof(stored.handle), "a.example");
   snprintf(stored.did, sizeof(stored.did), "did:plc:provision");
   snprintf(stored.access_jwt, sizeof(stored.access_jwt), "access");
   snprintf(stored.refresh_jwt, sizeof(stored.refresh_jwt), "refresh");
   CHECK(cobalt_session_store_save(&stored));
   static unsigned char session_before[65536], session_after[65536];
   unsigned char key_before[64], key_after[64];
   const size_t session_len = slurp_bytes(session, session_before, sizeof(session_before));
   const size_t key_len = slurp_bytes(key, key_before, sizeof(key_before));
   CHECK(session_len > 0 && key_len > 0);
   cobalt_rng_shutdown();

   /* A directory where the next seed is written makes the save fail. */
   CHECK(mkdir(block, 0700) == 0);
   cobalt_atproto_init();
   CHECK(!cobalt_rng_ready());
   CHECK(cobalt_atproto_seed_failed());
   CHECK(!cobalt_atproto_needs_seed());
   CHECK(slurp_bytes(seed_path, now, sizeof(now)) == sizeof(seed));
   CHECK(memcmp(now, seed, sizeof(seed)) == 0);
   CHECK(!cobalt_session_store_save(&stored));
   CHECK(cobalt_session_store_load(&stored));
   CHECK(strcmp(stored.did, "did:plc:provision") == 0);
   CHECK(slurp_bytes(session, session_after, sizeof(session_after)) == session_len);
   CHECK(memcmp(session_before, session_after, session_len) == 0);
   CHECK(slurp_bytes(key, key_after, sizeof(key_after)) == key_len);
   CHECK(memcmp(key_before, key_after, key_len) == 0);
   cobalt_atproto_shutdown();

   /* With the card writable again the same seed is used and replaced. */
   CHECK(rmdir(block) == 0);
   cobalt_atproto_init();
   CHECK(cobalt_rng_ready());
   CHECK(!cobalt_atproto_seed_failed());
   CHECK(slurp_bytes(seed_path, now, sizeof(now)) == sizeof(seed));
   CHECK(memcmp(now, seed, sizeof(seed)) != 0);
   cobalt_atproto_shutdown();

   /* A damaged seed is not reported as a setup that failed part way. */
   put_bytes_short(seed_path);
   cobalt_atproto_init();
   CHECK(!cobalt_rng_ready());
   CHECK(!cobalt_atproto_seed_failed());
   CHECK(!cobalt_atproto_needs_seed());
   cobalt_atproto_shutdown();

   /* Later tests get the same data root and readiness as before. */
   cobalt_test_set_root(root);
   CHECK(cobalt_userdata_init(0x80000001u) == COBALT_USERDATA_READY);
   if (was_ready) {
      CHECK(cobalt_rng_init(seed, sizeof(seed)));
   }
}

static void
test_entropy_gather(const char *root)
{
   begin("first-run seed from touch input");

   cobalt_gather g;
   unsigned char seed[COBALT_ENTROPY_SEED_SIZE];

   /* A resting finger, or jitter under 4px, is not a stream of samples. */
   cobalt_gather_init(&g, "dev", 3);
   for (int i = 0; i < 5000; i++) {
      cobalt_gather_add(&g, 100 + (i & 1), 100 + ((i >> 1) & 1), (uint32_t) i);
   }
   CHECK(g.accepted <= 1);
   CHECK(!cobalt_gather_done(&g));
   CHECK(!cobalt_gather_finish(&g, seed));
   {
      int zero = 1;
      for (int i = 0; i < COBALT_ENTROPY_SEED_SIZE; i++) if (seed[i]) zero = 0;
      CHECK(zero);   /* refusal leaves nothing behind */
   }

   /* Plenty of movement in one small area: enough samples, too few places. */
   cobalt_gather_init(&g, NULL, 0);
   for (int i = 0; i < 2000; i++) {
      cobalt_gather_add(&g, 100 + (i % 2) * 20, 100 + (i % 3) * 10, (uint32_t) i);
   }
   CHECK(g.accepted == COBALT_GATHER_SAMPLES);
   CHECK(g.cells < COBALT_GATHER_CELLS);
   CHECK(!cobalt_gather_done(&g));
   CHECK(cobalt_gather_percent(&g) < 100);

   /* Off-panel coordinates are refused. */
   CHECK(!cobalt_gather_add(&g, -1, 5, 0));
   CHECK(!cobalt_gather_add(&g, 5, COBALT_GATHER_PANEL_H, 0));

   /* A real scribble completes, and different strokes give different seeds. */
   unsigned char a[COBALT_ENTROPY_SEED_SIZE], b[COBALT_ENTROPY_SEED_SIZE];
   cobalt_gather_init(&g, "dev", 3);
   feed_scribble(&g, 3000, 37, 23, 1000);
   CHECK(cobalt_gather_done(&g));
   CHECK(cobalt_gather_percent(&g) == 100);
   CHECK(cobalt_gather_finish(&g, a));
   cobalt_gather_init(&g, "dev", 3);
   feed_scribble(&g, 3000, 41, 29, 1000);
   CHECK(cobalt_gather_finish(&g, b));
   CHECK(memcmp(a, b, sizeof a) != 0);
   /* Same input, same device bytes: same seed (it is a hash, not a coin). */
   cobalt_gather_init(&g, "dev", 3);
   feed_scribble(&g, 3000, 37, 23, 1000);
   unsigned char c[COBALT_ENTROPY_SEED_SIZE];
   CHECK(cobalt_gather_finish(&g, c));
   CHECK(memcmp(a, c, sizeof a) == 0);
   /* Different device bytes, same strokes: different seed. */
   cobalt_gather_init(&g, "other", 5);
   feed_scribble(&g, 3000, 37, 23, 1000);
   CHECK(cobalt_gather_finish(&g, c));
   CHECK(memcmp(a, c, sizeof a) != 0);
   /* The two halves are not the same bytes. */
   CHECK(memcmp(a, a + 32, 32) != 0);

   /* The screen: collects from touch, saves, then asks for a restart. */
   char path[300];
   snprintf(path, sizeof path, "%s/gathered.bin", root);
   remove(path);
   cobalt_entropy_view v;
   cobalt_entropy_view_init(&v, path, "dev", 3);
   cobalt_input in;
   memset(&in, 0, sizeof in);
   CHECK(!cobalt_entropy_seed_exists(path));
   for (int i = 0; i < 3000 && v.state == COBALT_ENTROPY_VIEW_COLLECTING; i++) {
      in.touch_down = true;
      in.touch_x = (i * 37) % COBALT_GATHER_PANEL_W;
      in.touch_y = (i * 23) % COBALT_GATHER_PANEL_H;
      CHECK(cobalt_entropy_view_update(&v, &in, 5000u + (uint32_t) i * 7919u) == COBALT_ENTROPY_VIEW_STAY);
   }
   CHECK(v.state == COBALT_ENTROPY_VIEW_SAVED);
   CHECK(cobalt_entropy_seed_exists(path));
   unsigned char loaded[COBALT_ENTROPY_SEED_SIZE];
   CHECK(cobalt_entropy_seed_load(path, loaded));
   in.touch_down = false;
   in.pressed[COBALT_BTN_CONFIRM] = true;
   CHECK(cobalt_entropy_view_update(&v, &in, 0) == COBALT_ENTROPY_VIEW_QUIT);
   remove(path);

   /* An unwritable path fails visibly and can be retried. */
   cobalt_entropy_view_init(&v, "/nonexistent-dir/x/entropy.bin", NULL, 0);
   memset(&in, 0, sizeof in);
   for (int i = 0; i < 3000 && v.state == COBALT_ENTROPY_VIEW_COLLECTING; i++) {
      in.touch_down = true;
      in.touch_x = (i * 37) % COBALT_GATHER_PANEL_W;
      in.touch_y = (i * 23) % COBALT_GATHER_PANEL_H;
      cobalt_entropy_view_update(&v, &in, (uint32_t) i);
   }
   CHECK(v.state == COBALT_ENTROPY_VIEW_FAILED);
   memset(&in, 0, sizeof in);
   in.pressed[COBALT_BTN_BACK] = true;
   CHECK(cobalt_entropy_view_update(&v, &in, 0) == COBALT_ENTROPY_VIEW_SKIP);
}

static void
test_video_duration_format(void)
{
   char out[16];

   begin("a video duration reads as m:ss, or h:mm:ss from an hour");
   CHECK(cobalt_video_duration_format(0.0, out, sizeof(out)));
   CHECK_STR(out, "0:00");
   CHECK(cobalt_video_duration_format(5.4, out, sizeof(out)));
   CHECK_STR(out, "0:05");
   CHECK(cobalt_video_duration_format(83.4, out, sizeof(out)));
   CHECK_STR(out, "1:23");
   CHECK(cobalt_video_duration_format(754.6, out, sizeof(out)));
   CHECK_STR(out, "12:35");
   CHECK(cobalt_video_duration_format(3723.0, out, sizeof(out)));
   CHECK_STR(out, "1:02:03");
   CHECK(cobalt_video_duration_format(36000.0, out, sizeof(out)));
   CHECK_STR(out, "10:00:00");

   begin("a duration that is negative, not finite or too long for the text is unknown");
   out[0] = 'x';
   CHECK(!cobalt_video_duration_format(-1.0, out, sizeof(out)));
   CHECK_STR(out, "");
   CHECK(!cobalt_video_duration_format(NAN, out, sizeof(out)));
   CHECK_STR(out, "");
   CHECK(!cobalt_video_duration_format(83.0, out, 3));
   CHECK_STR(out, "");
}

/* A master playlist names its variants; the duration is read from one of them. */
static const char *const MASTER_TWO_VARIANTS =
   "#EXTM3U\r\n"
   "#EXT-X-STREAM-INF:BANDWIDTH=2000000,RESOLUTION=1280x720\r\nhigh/index.m3u8\r\n"
   "#EXT-X-STREAM-INF:BANDWIDTH=800000,RESOLUTION=640x360\r\nlow/index.m3u8\r\n";
static const char *const MASTER_URL = "https://video.test/pl/master.m3u8";
static const char *const LOW_URL = "https://video.test/pl/low/index.m3u8";
/* A variant that is itself a master must not be followed a second time. */
static const char *const NESTED_MASTER =
   "#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=100000\ndeeper/index.m3u8\n";
static const char *const VOD_BODY =
   "#EXTM3U\n#EXTINF:10.000,\nseg0.ts\n#EXT-X-ENDLIST\n";

static const char *
variant_of(const char *body, const char *base, char *out, size_t out_size)
{
   if (!cobalt_video_master_variant(body, strlen(body), base, out, out_size)) {
      out[0] = '\0';
   }
   return out;
}

static void
test_video_master_variant(void)
{
   char out[COBALT_VIDEO_DURATION_URI_MAX];

   begin("a master playlist picks the lowest BANDWIDTH variant, not the first");
   CHECK_STR(variant_of(MASTER_TWO_VARIANTS, MASTER_URL, out, sizeof(out)), LOW_URL);

   begin("a master playlist resolves relative and absolute variant URIs");
   CHECK_STR(variant_of("#EXT-X-STREAM-INF:BANDWIDTH=900000\nrel/a.m3u8\n"
                        "#EXT-X-STREAM-INF:BANDWIDTH=300000\n"
                        "https://cdn.test/abs/b.m3u8\n",
                        MASTER_URL, out, sizeof(out)),
             "https://cdn.test/abs/b.m3u8");
   CHECK_STR(variant_of("#EXT-X-STREAM-INF:BANDWIDTH=1\nrel/a.m3u8\n",
                        "https://video.test/pl/master.m3u8?sig=1&x=2", out, sizeof(out)),
             "https://video.test/pl/rel/a.m3u8");
   CHECK_STR(variant_of("#EXT-X-STREAM-INF:BANDWIDTH=1\n/root/a.m3u8\n",
                        MASTER_URL, out, sizeof(out)),
             "https://video.test/root/a.m3u8");
   CHECK_STR(variant_of("#EXT-X-STREAM-INF:BANDWIDTH=1\n//cdn.test/s.m3u8\n",
                        MASTER_URL, out, sizeof(out)),
             "https://cdn.test/s.m3u8");

   begin("a variant with no BANDWIDTH is the first one; a bandwidth beats none");
   CHECK_STR(variant_of("#EXT-X-STREAM-INF:RESOLUTION=640x360\nfirst.m3u8\n"
                        "#EXT-X-STREAM-INF:RESOLUTION=1280x720\nsecond.m3u8\n",
                        MASTER_URL, out, sizeof(out)),
             "https://video.test/pl/first.m3u8");
   CHECK_STR(variant_of("#EXT-X-STREAM-INF:RESOLUTION=640x360\nnobw.m3u8\n"
                        "#EXT-X-STREAM-INF:BANDWIDTH=500\nbw.m3u8\n",
                        MASTER_URL, out, sizeof(out)),
             "https://video.test/pl/bw.m3u8");

   begin("attribute lists are read whole: quoted commas and AVERAGE-BANDWIDTH do not confuse BANDWIDTH");
   /* A split on commas would read BANDWIDTH=1 out of the quoted CODECS and pick r
    * only by luck of order; the walk reads 500000 and picks r for its 100. */
   CHECK_STR(variant_of("#EXT-X-STREAM-INF:CODECS=\"BANDWIDTH=1,x\",BANDWIDTH=500000\r\nq.m3u8\r\n"
                        "#EXT-X-STREAM-INF:BANDWIDTH=100\nr.m3u8\n",
                        MASTER_URL, out, sizeof(out)),
             "https://video.test/pl/r.m3u8");
   CHECK_STR(variant_of("#EXT-X-STREAM-INF:AVERAGE-BANDWIDTH=10,BANDWIDTH=900000\nq.m3u8\n"
                        "#EXT-X-STREAM-INF:AVERAGE-BANDWIDTH=1,BANDWIDTH=5000\nr.m3u8\n",
                        MASTER_URL, out, sizeof(out)),
             "https://video.test/pl/r.m3u8");
   CHECK_STR(variant_of("#EXT-X-STREAM-INF:AVERAGE-BANDWIDTH=1,BANDWIDTH=900\na.m3u8\n"
                        "#EXT-X-STREAM-INF:AVERAGE-BANDWIDTH=9000000,BANDWIDTH=100\nb.m3u8\n",
                        MASTER_URL, out, sizeof(out)),
             "https://video.test/pl/b.m3u8");

   begin("a playlist with no STREAM-INF, or a STREAM-INF with no URI, has no variant");
   CHECK(!cobalt_video_master_variant(VOD_BODY, strlen(VOD_BODY), MASTER_URL,
                                      out, sizeof(out)));
   CHECK(!cobalt_video_master_variant("#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=1\n",
                                      strlen("#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=1\n"),
                                      MASTER_URL, out, sizeof(out)));
   CHECK(!cobalt_video_master_variant(NULL, 0, MASTER_URL, out, sizeof(out)));
}

/* The fake fetch answers by URL and records each request in order. */
#define FETCH_LOG_MAX 8
static char s_fetch_log[FETCH_LOG_MAX][COBALT_VIDEO_DURATION_URI_MAX];
static int s_fetch_log_n;
static const char *s_fetch_answer_master;
static const char *s_fetch_answer_variant;

static bool
logging_fetch(const char *url, cobalt_http_response *out)
{
   if (s_fetch_log_n < FETCH_LOG_MAX) {
      snprintf(s_fetch_log[s_fetch_log_n], sizeof(s_fetch_log[0]), "%s", url);
   }
   s_fetch_log_n++;

   const char *body = NULL;
   if (strcmp(url, MASTER_URL) == 0) {
      body = s_fetch_answer_master;
   } else if (strcmp(url, LOW_URL) == 0) {
      body = s_fetch_answer_variant;
   }
   if (!body) {
      return false;
   }
   const size_t n = strlen(body);
   out->data = malloc(n + 1);
   if (!out->data) {
      return false;
   }
   memcpy(out->data, body, n + 1);
   out->size = n;
   out->status = 200;
   return true;
}

static void
test_video_master_fetch_count(void)
{
   cobalt_video_duration_set_fetcher(logging_fetch);

   begin("a VOD playlist is one fetch");
   cobalt_video_duration_reset_for_test();
   s_fetch_log_n = 0;
   s_fetch_answer_master = VOD_BODY;
   CHECK(cobalt_video_duration_lookup(MASTER_URL) == NULL);
   CHECK(cobalt_video_duration_drain() == 1);
   CHECK(cobalt_video_duration_fetch_count() == 1);
   CHECK(s_fetch_log_n == 1);

   begin("a master playlist is followed to one variant: two fetches, the lowest variant second");
   cobalt_video_duration_reset_for_test();
   s_fetch_log_n = 0;
   s_fetch_answer_master = MASTER_TWO_VARIANTS;
   s_fetch_answer_variant = VOD_BODY;
   CHECK(cobalt_video_duration_lookup(MASTER_URL) == NULL);
   CHECK(cobalt_video_duration_drain() == 1);
   CHECK(cobalt_video_duration_fetch_count() == 2);
   CHECK(s_fetch_log_n == 2);
   CHECK_STR(s_fetch_log[0], MASTER_URL);
   CHECK_STR(s_fetch_log[1], LOW_URL);

   begin("a variant that is itself a master stops the chain: no third fetch");
   cobalt_video_duration_reset_for_test();
   s_fetch_log_n = 0;
   s_fetch_answer_master = MASTER_TWO_VARIANTS;
   s_fetch_answer_variant = NESTED_MASTER;
   CHECK(cobalt_video_duration_lookup(MASTER_URL) == NULL);
   CHECK(cobalt_video_duration_drain() == 1);
   CHECK(cobalt_video_duration_fetch_count() == 2);
   CHECK(s_fetch_log_n == 2);
   CHECK(cobalt_video_duration_lookup(MASTER_URL) == NULL);
   CHECK(cobalt_video_duration_drain() == 0);
   CHECK(cobalt_video_duration_fetch_count() == 2);

   cobalt_video_duration_set_fetcher(NULL);
   cobalt_video_duration_reset_for_test();
}

static void
test_feed_link_domain(void)
{
   begin("a card is a link or a video poster");
   {
      cobalt_post post;

      memset(&post, 0, sizeof(post));
      CHECK(!cobalt_post_has_card(&post));
      post.link.video = true;
      CHECK(cobalt_post_has_card(&post));
      post.link.video = false;
      snprintf(post.link.uri, sizeof(post.link.uri), "https://e.x/p");
      CHECK(cobalt_post_has_card(&post));
   }

   begin("sign-in starts from the typed host, or the default when empty");
   CHECK(strcmp(cobalt_session_entry_service(""), cobalt_session_default_service()) == 0);
   CHECK(strcmp(cobalt_session_entry_service("https://pds.example"), "https://pds.example") == 0);

   begin("link card domain extraction");

   char out[64];

   cobalt_feed_link_domain("https://bsky.app/profile/ewan.bsky.social", out,
                           sizeof(out));
   CHECK_STR(out, "bsky.app");

   /* A leading www. is stripped; it adds noise without information. */
   cobalt_feed_link_domain("https://www.example.com/path?q=1#frag", out,
                           sizeof(out));
   CHECK_STR(out, "example.com");

   /* No scheme is a legitimate shape for a link-card URI to carry. */
   cobalt_feed_link_domain("example.com/path", out, sizeof(out));
   CHECK_STR(out, "example.com");

   /* A userinfo component is stripped, not folded into the host. */
   cobalt_feed_link_domain("https://user@example.com/", out, sizeof(out));
   CHECK_STR(out, "example.com");

   /* A port is not part of the displayed host. */
   cobalt_feed_link_domain("https://example.com:8080/", out, sizeof(out));
   CHECK_STR(out, "example.com");

   cobalt_feed_link_domain(NULL, out, sizeof(out));
   CHECK_STR(out, "");
   cobalt_feed_link_domain("", out, sizeof(out));
   CHECK_STR(out, "");

   /* A tiny buffer truncates rather than overflowing. */
   char tiny[5];
   cobalt_feed_link_domain("https://example.com/", tiny, sizeof(tiny));
   CHECK(strlen(tiny) < sizeof(tiny));
}


/* --- actor lists (muted/blocked accounts) --- */

static void
test_actor_list_remove(void)
{
   begin("removing a row from an actor list");

   cobalt_actor_list list;
   memset(&list, 0, sizeof(list));
   list.count = 3;
   snprintf(list.actors[0].did, sizeof(list.actors[0].did), "did:plc:alice");
   snprintf(list.actors[1].did, sizeof(list.actors[1].did), "did:plc:bob");
   snprintf(list.actors[2].did, sizeof(list.actors[2].did), "did:plc:carol");

   /* Removing the middle row shifts the tail down rather than leaving a
    * hole — the list draws by index 0..count. */
   CHECK(cobalt_actor_list_remove(&list, "did:plc:bob"));
   CHECK(list.count == 2);
   CHECK_STR(list.actors[0].did, "did:plc:alice");
   CHECK_STR(list.actors[1].did, "did:plc:carol");

   /* A refresh can replace the list while a request is in flight, so the
    * row legitimately may not be there any more — that is not a bug. */
   CHECK(!cobalt_actor_list_remove(&list, "did:plc:bob"));
   CHECK(list.count == 2);

   CHECK(!cobalt_actor_list_remove(NULL, "did:plc:alice"));
   CHECK(!cobalt_actor_list_remove(&list, NULL));
}

/* --- optimistic interactions --- */

static void
seed_feed(cobalt_feed *feed, const char *uri, int likes, int reposts)
{
   memset(feed, 0, sizeof(*feed));
   feed->count = 1;
   snprintf(feed->posts[0].uri, sizeof(feed->posts[0].uri), "%s", uri);
   feed->posts[0].like_count = likes;
   feed->posts[0].repost_count = reposts;
}

static void
test_interactions(void)
{
   begin("optimistic like and repost");

   static cobalt_feed feed;
   const char *uri = "at://did:plc:abc/app.bsky.feed.post/xyz";

   seed_feed(&feed, uri, 10, 4);

   /* Liking records the record URI and moves the count. */
   CHECK(cobalt_feed_apply_like(&feed, uri, "at://did:plc:me/app.bsky.feed.like/1"));
   CHECK(feed.posts[0].like_count == 11);
   CHECK(feed.posts[0].viewer_like[0] != '\0');
   CHECK(strstr(feed.posts[0].meta, "11 likes") != NULL);

   /*
    * A duplicate confirmation must not double-count. The server can answer the
    * same request twice from the app's point of view — a retry after a refresh
    * handler fired mid-request — and the count has to stay where the server
    * thinks it is.
    */
   CHECK(cobalt_feed_apply_like(&feed, uri, "at://did:plc:me/app.bsky.feed.like/1"));
   CHECK(feed.posts[0].like_count == 11);

   /* Undoing puts it back and clears the record. */
   CHECK(cobalt_feed_apply_like(&feed, uri, NULL));
   CHECK(feed.posts[0].like_count == 10);
   CHECK(feed.posts[0].viewer_like[0] == '\0');

   /* And a duplicate undo does not go below the server's value. */
   CHECK(cobalt_feed_apply_like(&feed, uri, NULL));
   CHECK(feed.posts[0].like_count == 10);

   /* Reposts are independent of likes. */
   CHECK(cobalt_feed_apply_repost(&feed, uri, "at://did:plc:me/app.bsky.feed.repost/1"));
   CHECK(feed.posts[0].repost_count == 5);
   CHECK(feed.posts[0].like_count == 10);
   CHECK(feed.posts[0].viewer_like[0] == '\0');
   CHECK(feed.posts[0].viewer_repost[0] != '\0');

   /* A count already at zero must never go negative. */
   seed_feed(&feed, uri, 0, 0);
   CHECK(cobalt_feed_apply_like(&feed, uri, NULL));
   CHECK(feed.posts[0].like_count == 0);

   /*
    * A refresh can replace the feed while a request is in flight, so the post
    * may be gone by the time the answer arrives. That has to be a clean miss,
    * not a write into whatever is at that index now.
    */
   CHECK(!cobalt_feed_apply_like(&feed, "at://did:plc:abc/app.bsky.feed.post/gone",
                                 "at://x"));
   CHECK(!cobalt_feed_apply_like(NULL, uri, NULL));

   /* The same helpers drive a loaded thread, since a post is frequently on
    * screen in both places at once. */
   static cobalt_thread thread;
   memset(&thread, 0, sizeof(thread));
   thread.count = 1;
   snprintf(thread.posts[0].uri, sizeof(thread.posts[0].uri), "%s", uri);
   thread.posts[0].like_count = 2;

   CHECK(cobalt_thread_apply_like(&thread, uri, "at://did:plc:me/app.bsky.feed.like/2"));
   CHECK(thread.posts[0].like_count == 3);
   CHECK(!cobalt_thread_apply_like(&thread, "at://nope", NULL));
}


/* --- composing --- */

static void
test_compose_thread(void)
{
   begin("composing a thread");

   static cobalt_compose c;
   cobalt_compose_init(&c);

   /* Nothing written yet: nothing to keep. */
   CHECK(cobalt_compose_can_extend(&c));
   CHECK(!cobalt_compose_extend(&c));

   snprintf(c.text, sizeof(c.text), "one");
   CHECK(cobalt_compose_extend(&c));
   CHECK(c.thread_count == 1);
   CHECK_STR(c.text, "");
   CHECK(!c.confirming);

   snprintf(c.text, sizeof(c.text), "two");
   CHECK(cobalt_compose_extend(&c));
   snprintf(c.text, sizeof(c.text), "three");

   const char *texts[COBALT_THREAD_POSTS_MAX];
   CHECK(cobalt_compose_thread_texts(&c, texts) == 3);
   CHECK_STR(texts[0], "one");
   CHECK_STR(texts[1], "two");
   CHECK_STR(texts[2], "three");

   /* The thread stops growing at the limit, counting the post being written. */
   while (cobalt_compose_can_extend(&c)) {
      snprintf(c.text, sizeof(c.text), "more");
      CHECK(cobalt_compose_extend(&c));
   }
   CHECK(c.thread_count + 1 == COBALT_THREAD_POSTS_MAX);
   snprintf(c.text, sizeof(c.text), "last");
   CHECK(!cobalt_compose_extend(&c));
   CHECK(cobalt_compose_thread_texts(&c, texts) == COBALT_THREAD_POSTS_MAX);

   /* Replies, quotes and posts with an image are not threads. */
   cobalt_compose_init(&c);
   snprintf(c.attach_path, sizeof(c.attach_path), "/x.jpg");
   CHECK(!cobalt_compose_can_extend(&c));
   cobalt_compose_init(&c);
   snprintf(c.parent_uri, sizeof(c.parent_uri), "at://p");
   CHECK(!cobalt_compose_can_extend(&c));
   cobalt_compose_init(&c);
   snprintf(c.quote_uri, sizeof(c.quote_uri), "at://q");
   CHECK(!cobalt_compose_can_extend(&c));
   CHECK(!cobalt_compose_can_extend(NULL));
}

static void
test_compose(void)
{
   begin("composing a post or reply");

   cobalt_compose compose;
   cobalt_compose_init(&compose);

   CHECK(!cobalt_compose_is_reply(&compose));
   CHECK(cobalt_compose_remaining(&compose) == COBALT_COMPOSE_GRAPHEMES);
   CHECK(compose.text[0] == '\0');

   /* The keyboard writes straight into the buffer, so the counter has to track
    * bytes actually present rather than anything the screen remembers. */
   snprintf(compose.text, sizeof(compose.text), "hello");
   CHECK(cobalt_compose_remaining(&compose) == COBALT_COMPOSE_GRAPHEMES - 5);

   /*
    * Counted in codepoints, not bytes. A post of accented or CJK text would
    * otherwise appear to blow the limit at a third of its real length — the
    * exact case AGENTS.md §5 warns about treating as ASCII.
    */
   snprintf(compose.text, sizeof(compose.text), "caf\xc3\xa9");
   CHECK(cobalt_compose_remaining(&compose) == COBALT_COMPOSE_GRAPHEMES - 4);

   snprintf(compose.text, sizeof(compose.text),
            "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e");
   CHECK(cobalt_compose_remaining(&compose) == COBALT_COMPOSE_GRAPHEMES - 3);

   /* Over the limit reads negative rather than clamping, so the UI can say by
    * how much. */
   memset(compose.text, 'a', COBALT_COMPOSE_GRAPHEMES + 10);
   compose.text[COBALT_COMPOSE_GRAPHEMES + 10] = '\0';
   CHECK(cobalt_compose_remaining(&compose) == -10);

   CHECK(cobalt_compose_remaining(NULL) == COBALT_COMPOSE_GRAPHEMES);

   /*
    * A reply must carry its thread root. The feed and thread parsers record a
    * top-level post as its own root, so replying to one produces refs that
    * point at itself — which is correct, and is what stops a reply to a
    * top-level post being sent with an empty root.
    */
   cobalt_post parent;
   memset(&parent, 0, sizeof(parent));
   snprintf(parent.uri, sizeof(parent.uri), "at://did:plc:a/app.bsky.feed.post/1");
   snprintf(parent.cid, sizeof(parent.cid), "cid-one");
   snprintf(parent.root_uri, sizeof(parent.root_uri), "%s", parent.uri);
   snprintf(parent.root_cid, sizeof(parent.root_cid), "%s", parent.cid);
   snprintf(parent.handle, sizeof(parent.handle), "@someone.bsky.social");

   cobalt_compose_reply_to(&compose, &parent);
   CHECK(cobalt_compose_is_reply(&compose));
   CHECK_STR(compose.parent_uri, parent.uri);
   CHECK_STR(compose.root_uri, parent.uri);
   CHECK_STR(compose.reply_to, "@someone.bsky.social");
   /* Starting a reply clears any draft from a previous compose. */
   CHECK(compose.text[0] == '\0');

   /* Replying to something that is itself a reply keeps the real root, not the
    * parent — getting this wrong puts the reply in the wrong conversation for
    * every other client. */
   snprintf(parent.uri, sizeof(parent.uri), "at://did:plc:b/app.bsky.feed.post/2");
   snprintf(parent.cid, sizeof(parent.cid), "cid-two");
   snprintf(parent.root_uri, sizeof(parent.root_uri),
            "at://did:plc:a/app.bsky.feed.post/1");
   snprintf(parent.root_cid, sizeof(parent.root_cid), "cid-one");

   cobalt_compose_reply_to(&compose, &parent);
   CHECK_STR(compose.parent_uri, "at://did:plc:b/app.bsky.feed.post/2");
   CHECK_STR(compose.parent_cid, "cid-two");
   CHECK_STR(compose.root_uri, "at://did:plc:a/app.bsky.feed.post/1");
   CHECK_STR(compose.root_cid, "cid-one");
}

/* The three settings round-trip, a damaged file is refused whole, and both the
 * theme and the accessibility override actually reach the palette. */
static void
test_settings_store(void)
{
   begin("the settings file round-trips, and its values reach the palette");
   static cobalt_settings s, back;
   static char buf[COBALT_SETTINGS_FILE_MAX];
   const char *path = "settings-test.dat";

   cobalt_theme_set_high_contrast(false);
   cobalt_theme_apply(COBALT_THEME_LIGHT);
   const SDL_Color light_tile = COBALT_COLOUR_TILE;
   const SDL_Color light_bg = COBALT_COLOUR_BG_TOP;

   cobalt_settings_defaults(&s);
   CHECK(s.theme == COBALT_THEME_LIGHT);
   CHECK(s.text_scale == COBALT_TEXT_SCALE_NORMAL);
   CHECK(!s.high_contrast);
   CHECK(cobalt_settings_encode(&s, buf, sizeof(buf)));
   CHECK(cobalt_settings_decode(buf, strlen(buf), &back));
   CHECK(back.theme == COBALT_THEME_LIGHT);
   CHECK(back.text_scale == COBALT_TEXT_SCALE_NORMAL);
   CHECK(!back.high_contrast);

   s.theme = COBALT_THEME_DARK;
   s.text_scale = COBALT_TEXT_SCALE_LARGE;
   s.high_contrast = true;
   CHECK(cobalt_settings_encode(&s, buf, sizeof(buf)));
   CHECK(cobalt_settings_decode(buf, strlen(buf), &back));
   CHECK(back.theme == COBALT_THEME_DARK);
   CHECK(back.text_scale == COBALT_TEXT_SCALE_LARGE);
   CHECK(back.high_contrast);

   /* Every truncation is refused, and leaves all three at their defaults. */
   for (size_t cut = 0; cut < strlen(buf); cut++) {
      CHECK(!cobalt_settings_decode(buf, cut, &back));
      CHECK(back.theme == COBALT_THEME_LIGHT);
      CHECK(back.text_scale == COBALT_TEXT_SCALE_NORMAL);
      CHECK(!back.high_contrast);
   }
   {
      const char *wrong_version = "cobalt-settings 2\nend\n";
      const char *trailing = "cobalt-settings 1\nend\nextra\n";

      CHECK(!cobalt_settings_decode(wrong_version, strlen(wrong_version), &back));
      CHECK(!cobalt_settings_decode(trailing, strlen(trailing), &back));
   }

   /* Unknown keys are skipped, so a newer Cobalt's file still loads. A file
    * from before the two new rows existed keeps its theme and gains defaults
    * for the keys it does not contain. */
   {
      const char *newer = "cobalt-settings 1\nfuture=1\ntheme=dark\n"
                          "text_scale=130\nhigh_contrast=1\nend\n";
      const char *older = "cobalt-settings 1\ntheme=dark\nend\n";

      CHECK(cobalt_settings_decode(newer, strlen(newer), &back));
      CHECK(back.theme == COBALT_THEME_DARK);
      CHECK(back.text_scale == COBALT_TEXT_SCALE_LARGE);
      CHECK(back.high_contrast);

      CHECK(cobalt_settings_decode(older, strlen(older), &back));
      CHECK(back.theme == COBALT_THEME_DARK);
      CHECK(back.text_scale == COBALT_TEXT_SCALE_NORMAL);
      CHECK(!back.high_contrast);
   }

   /* A value outside the three known scales is ignored rather than rounded:
    * "101" is in range but is not a size the renderer knows how to apply. */
   {
      const char *mixed = "cobalt-settings 1\ntheme=light\ntext_scale=101\n"
                          "high_contrast=yes\nend\n";
      CHECK(cobalt_settings_decode(mixed, strlen(mixed), &back));
      CHECK(back.text_scale == COBALT_TEXT_SCALE_NORMAL);
      CHECK(!back.high_contrast);
   }

   CHECK(cobalt_settings_save(path, &s));
   CHECK(cobalt_settings_load(path, &back));
   CHECK(back.theme == COBALT_THEME_DARK);
   CHECK(back.text_scale == COBALT_TEXT_SCALE_LARGE);
   CHECK(back.high_contrast);
   remove(path);
   CHECK(cobalt_settings_load(path, &back));
   CHECK(back.theme == COBALT_THEME_LIGHT);
   CHECK(back.text_scale == COBALT_TEXT_SCALE_NORMAL);
   CHECK(!back.high_contrast);

   /* Encoding a struct with impossible values normalises it, so no caller can
    * write a file this build would refuse to read back. */
   {
      cobalt_settings bad;

      cobalt_settings_defaults(&bad);
      bad.theme = (cobalt_theme) 9;
      bad.text_scale = (cobalt_text_scale) 7;
      bad.high_contrast = true;
      CHECK(cobalt_settings_encode(&bad, buf, sizeof(buf)));
      CHECK(cobalt_settings_decode(buf, strlen(buf), &back));
      CHECK(back.theme == COBALT_THEME_LIGHT);
      CHECK(back.text_scale == COBALT_TEXT_SCALE_NORMAL);
      CHECK(back.high_contrast);
   }

   const unsigned generation = cobalt_theme_generation();
   cobalt_theme_apply(COBALT_THEME_DARK);
   CHECK(cobalt_theme_current() == COBALT_THEME_DARK);
   CHECK(cobalt_theme_generation() != generation);
   CHECK(COBALT_COLOUR_TILE.r != light_tile.r ||
         COBALT_COLOUR_TILE.g != light_tile.g ||
         COBALT_COLOUR_TILE.b != light_tile.b);
   CHECK(COBALT_COLOUR_CHIP.r != 0xEE || COBALT_COLOUR_CHIP.g != 0xF1 ||
         COBALT_COLOUR_CHIP.b != 0xF3);
   /* Header titles sit on the band, so they stay light even though the card
    * surface behind other text turned dark. */
   CHECK(COBALT_COLOUR_HEADER_TEXT.r > 0xE0 &&
         COBALT_COLOUR_HEADER_TEXT.g > 0xE0 &&
         COBALT_COLOUR_HEADER_TEXT.b > 0xE0);
   CHECK(COBALT_COLOUR_HEADER_TEXT.r != COBALT_COLOUR_TILE.r ||
         COBALT_COLOUR_HEADER_TEXT.g != COBALT_COLOUR_TILE.g ||
         COBALT_COLOUR_HEADER_TEXT.b != COBALT_COLOUR_TILE.b);

   /* High contrast takes precedence over the theme but is not itself a third
    * theme: switching it off returns to whichever theme is still selected. */
   const unsigned contrast_gen = cobalt_theme_generation();
   cobalt_theme_set_high_contrast(true);
   CHECK(cobalt_theme_high_contrast());
   CHECK(cobalt_theme_generation() != contrast_gen);
   CHECK(cobalt_theme_current() == COBALT_THEME_DARK);
   CHECK(COBALT_COLOUR_BG_TOP.r == 0x00 && COBALT_COLOUR_BG_TOP.g == 0x00 &&
         COBALT_COLOUR_BG_TOP.b == 0x00);
   CHECK(COBALT_COLOUR_HEADER_TEXT.r == 0xFF &&
         COBALT_COLOUR_HEADER_TEXT.g == 0xFF &&
         COBALT_COLOUR_HEADER_TEXT.b == 0xFF);
   cobalt_theme_apply(COBALT_THEME_LIGHT);
   CHECK(cobalt_theme_current() == COBALT_THEME_LIGHT);
   CHECK(COBALT_COLOUR_BG_TOP.r == 0x00 && COBALT_COLOUR_BG_TOP.g == 0x00 &&
         COBALT_COLOUR_BG_TOP.b == 0x00);
   cobalt_theme_set_high_contrast(false);
   CHECK(!cobalt_theme_high_contrast());
   CHECK(COBALT_COLOUR_BG_TOP.r == light_bg.r &&
         COBALT_COLOUR_BG_TOP.g == light_bg.g &&
         COBALT_COLOUR_BG_TOP.b == light_bg.b);
   CHECK(COBALT_COLOUR_TILE.r == light_tile.r &&
         COBALT_COLOUR_TILE.g == light_tile.g &&
         COBALT_COLOUR_TILE.b == light_tile.b);
}

/* WCAG 2.x relative luminance and contrast ratio. sRGB values are linearised
 * before weighting, which is what makes 0x80 grey read as roughly half the
 * light of white rather than 128/255 of it. */
static double
linear_channel(Uint8 v)
{
   const double c = (double) v / 255.0;
   return c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
}

static double
relative_luminance(SDL_Color c)
{
   return 0.2126 * linear_channel(c.r) +
          0.7152 * linear_channel(c.g) +
          0.0722 * linear_channel(c.b);
}

static double
contrast_ratio(SDL_Color a, SDL_Color b)
{
   const double la = relative_luminance(a);
   const double lb = relative_luminance(b);
   const double hi = la > lb ? la : lb;
   const double lo = la > lb ? lb : la;
   return (hi + 0.05) / (lo + 0.05);
}

/* Accessibility is a property of the palette, not of a screenshot. Every role
 * that carries words is checked against the surface it is actually drawn on,
 * in all three palettes. Normal text gets 4.5:1 (WCAG AA), the large title
 * gets 3:1, and high contrast is held to AA for normal text everywhere. */
static void
test_palette_contrast(void)
{
   begin("every palette keeps text above the WCAG AA contrast floor");

   cobalt_theme_set_high_contrast(false);
   cobalt_theme_apply(COBALT_THEME_LIGHT);
   CHECK(contrast_ratio(COBALT_COLOUR_TEXT, COBALT_COLOUR_BG_TOP) >= 4.5);
   CHECK(contrast_ratio(COBALT_COLOUR_TEXT, COBALT_COLOUR_TILE) >= 4.5);
   CHECK(contrast_ratio(COBALT_COLOUR_TEXT_DIM, COBALT_COLOUR_TILE) >= 4.5);
   CHECK(contrast_ratio(COBALT_COLOUR_TEXT_DIM, COBALT_COLOUR_CHIP) >= 4.5);
   CHECK(contrast_ratio(COBALT_COLOUR_ACCENT_TEXT, COBALT_COLOUR_TILE) >= 4.5);
   CHECK(contrast_ratio(COBALT_COLOUR_ON_ACCENT, COBALT_COLOUR_ACCENT) >= 4.5);
   CHECK(contrast_ratio(COBALT_COLOUR_HEADER_TEXT, COBALT_COLOUR_BAND_TOP) >= 3.0);

   cobalt_theme_apply(COBALT_THEME_DARK);
   CHECK(contrast_ratio(COBALT_COLOUR_TEXT, COBALT_COLOUR_BG_TOP) >= 4.5);
   CHECK(contrast_ratio(COBALT_COLOUR_TEXT, COBALT_COLOUR_TILE) >= 4.5);
   CHECK(contrast_ratio(COBALT_COLOUR_TEXT_DIM, COBALT_COLOUR_TILE) >= 4.5);
   CHECK(contrast_ratio(COBALT_COLOUR_TEXT_DIM, COBALT_COLOUR_CHIP) >= 4.5);
   CHECK(contrast_ratio(COBALT_COLOUR_ACCENT_TEXT, COBALT_COLOUR_TILE) >= 4.5);
   CHECK(contrast_ratio(COBALT_COLOUR_ON_ACCENT, COBALT_COLOUR_ACCENT) >= 4.5);
   CHECK(contrast_ratio(COBALT_COLOUR_HEADER_TEXT, COBALT_COLOUR_BAND_TOP) >= 3.0);

   cobalt_theme_set_high_contrast(true);
   CHECK(contrast_ratio(COBALT_COLOUR_TEXT, COBALT_COLOUR_BG_TOP) >= 7.0);
   CHECK(contrast_ratio(COBALT_COLOUR_TEXT, COBALT_COLOUR_TILE) >= 7.0);
   CHECK(contrast_ratio(COBALT_COLOUR_TEXT_DIM, COBALT_COLOUR_TILE) >= 7.0);
   CHECK(contrast_ratio(COBALT_COLOUR_TEXT_DIM, COBALT_COLOUR_CHIP) >= 7.0);
   CHECK(contrast_ratio(COBALT_COLOUR_ACCENT_TEXT, COBALT_COLOUR_TILE) >= 7.0);
   CHECK(contrast_ratio(COBALT_COLOUR_ON_ACCENT, COBALT_COLOUR_ACCENT) >= 7.0);
   CHECK(contrast_ratio(COBALT_COLOUR_HEADER_TEXT, COBALT_COLOUR_BAND_TOP) >= 7.0);

   cobalt_theme_set_high_contrast(false);
   cobalt_theme_apply(COBALT_THEME_LIGHT);
}

static void
test_post_refuses_partial_refs(void)
{
   begin("a reply with incomplete refs is refused");

   cobalt_session_init();

   /* Empty text is nothing to send. */
   CHECK(!cobalt_session_begin_post("", NULL, NULL, NULL, NULL, 0, NULL, NULL));
   CHECK(!cobalt_session_begin_post(NULL, NULL, NULL, NULL, NULL, 0, NULL, NULL));

   /*
    * A parent without a root, or a root without a cid, must be refused rather
    * than sent. A reply naming the wrong conversation is worse than one that
    * never got posted: it is visible, wrong, and not obviously Cobalt's fault.
    */
   CHECK(!cobalt_session_begin_post("hi", "at://parent", NULL, NULL, NULL, 0, NULL, NULL));
   CHECK(!cobalt_session_begin_post("hi", "at://parent", "cid", NULL, NULL, 0, NULL, NULL));
   CHECK(!cobalt_session_begin_post("hi", "at://parent", "cid", "at://root", NULL, 0, NULL, NULL));
   CHECK(!cobalt_session_begin_post("hi", "at://parent", "cid", "at://root", "", 0, NULL, NULL));

   /* A complete set is accepted (and fails later for want of an SDK, which is
    * not what is being checked here). */
   CHECK(cobalt_session_begin_post("hi", "at://parent", "cid", "at://root",
                                   "rcid", 0, NULL, NULL));

   cobalt_job_result result;
   for (int i = 0; i < 500 && !cobalt_session_poll(&result); i++) {
      SDL_Delay(10);
   }

   cobalt_session_shutdown();
}


/* --- direct messages --- */

static void
test_chat_start_target(void)
{
   begin("starting a conversation: target parsing and validation");

   char out[COBALT_CHAT_TARGET_MAX];

   /* Input that is nothing, or only spaces and an '@'. */
   CHECK(!cobalt_chat_target_normalise(NULL, out, sizeof(out)));
   CHECK(!cobalt_chat_target_normalise("", out, sizeof(out)));
   CHECK(!cobalt_chat_target_normalise("   \t ", out, sizeof(out)));
   CHECK(!cobalt_chat_target_normalise("@", out, sizeof(out)));
   CHECK(!cobalt_chat_target_normalise(" @ \n", out, sizeof(out)));
   CHECK(!cobalt_chat_target_normalise("x", NULL, sizeof(out)));
   CHECK(!cobalt_chat_target_normalise("x", out, 0));

   /* Trimming, and one leading '@' from a pasted handle. */
   CHECK(cobalt_chat_target_normalise("  @alice.bsky.social \n", out, sizeof(out)));
   CHECK_STR(out, "alice.bsky.social");
   CHECK(cobalt_chat_target_normalise("did:plc:abc123", out, sizeof(out)));
   CHECK_STR(out, "did:plc:abc123");

   /* Too long for the buffer, with its terminator counted: refused, not cut. */
   char long_handle[200];
   memset(long_handle, 'a', 120);
   memcpy(long_handle + 120, ".bsky.social", sizeof(".bsky.social"));
   CHECK(!cobalt_chat_target_normalise(long_handle, out, sizeof(out)));
   CHECK(!cobalt_chat_target_normalise(long_handle, out, COBALT_CHAT_TARGET_MAX));
   CHECK(cobalt_chat_target_normalise("a.bsky.social", out, COBALT_CHAT_TARGET_MAX));

   /* A DID: did:<lowercase method>:<id>. */
   CHECK(cobalt_chat_target_kind_of("did:plc:ewjcjxlzmo3rjtgvqxubkjgy") == COBALT_CHAT_TARGET_DID);
   CHECK(cobalt_chat_target_kind_of("did:web:example.com") == COBALT_CHAT_TARGET_DID);
   CHECK(cobalt_chat_target_kind_of("did:plc:") == COBALT_CHAT_TARGET_INVALID);
   CHECK(cobalt_chat_target_kind_of("did::abc") == COBALT_CHAT_TARGET_INVALID);
   CHECK(cobalt_chat_target_kind_of("did:PLC:abc") == COBALT_CHAT_TARGET_INVALID);
   CHECK(cobalt_chat_target_kind_of("did:plc:abc def") == COBALT_CHAT_TARGET_INVALID);
   CHECK(cobalt_chat_target_kind_of("did:plc:abc:") == COBALT_CHAT_TARGET_INVALID);
   CHECK(cobalt_chat_target_kind_of("did:plc:abc/x") == COBALT_CHAT_TARGET_INVALID);

   /* A handle: at least two labels, a letter-led TLD, hyphens inside only. */
   CHECK(cobalt_chat_target_kind_of("alice.bsky.social") == COBALT_CHAT_TARGET_HANDLE);
   CHECK(cobalt_chat_target_kind_of("Alice-1.example.co.uk") == COBALT_CHAT_TARGET_HANDLE);
   CHECK(cobalt_chat_target_kind_of("alice") == COBALT_CHAT_TARGET_INVALID);
   CHECK(cobalt_chat_target_kind_of(".example.com") == COBALT_CHAT_TARGET_INVALID);
   CHECK(cobalt_chat_target_kind_of("example.com.") == COBALT_CHAT_TARGET_INVALID);
   CHECK(cobalt_chat_target_kind_of("a..example.com") == COBALT_CHAT_TARGET_INVALID);
   CHECK(cobalt_chat_target_kind_of("-bad.example.com") == COBALT_CHAT_TARGET_INVALID);
   CHECK(cobalt_chat_target_kind_of("bad-.example.com") == COBALT_CHAT_TARGET_INVALID);
   CHECK(cobalt_chat_target_kind_of("under_score.example.com") == COBALT_CHAT_TARGET_INVALID);
   CHECK(cobalt_chat_target_kind_of("ex ample.com") == COBALT_CHAT_TARGET_INVALID);
   CHECK(cobalt_chat_target_kind_of("example.123") == COBALT_CHAT_TARGET_INVALID);
   CHECK(cobalt_chat_target_kind_of("https://example.com") == COBALT_CHAT_TARGET_INVALID);
   CHECK(cobalt_chat_target_kind_of("") == COBALT_CHAT_TARGET_INVALID);
   CHECK(cobalt_chat_target_kind_of(NULL) == COBALT_CHAT_TARGET_INVALID);

   /* A label of 63 bytes is fine; 64 is not. */
   char label63[80];
   char label64[80];
   memset(label63, 'a', 63);
   memcpy(label63 + 63, ".example.com", sizeof(".example.com"));
   memset(label64, 'a', 64);
   memcpy(label64 + 64, ".example.com", sizeof(".example.com"));
   CHECK(cobalt_chat_target_kind_of(label63) == COBALT_CHAT_TARGET_HANDLE);
   CHECK(cobalt_chat_target_kind_of(label64) == COBALT_CHAT_TARGET_INVALID);

   /* Over the target buffer is refused outright, whatever its shape. */
   char long_did[COBALT_CHAT_TARGET_MAX + 16];
   memcpy(long_did, "did:plc:", 8);
   memset(long_did + 8, 'a', COBALT_CHAT_TARGET_MAX + 7);
   long_did[COBALT_CHAT_TARGET_MAX + 15] = '\0';
   CHECK(cobalt_chat_target_kind_of(long_did) == COBALT_CHAT_TARGET_INVALID);

   /* Self is only self when both are set and equal. */
   CHECK(cobalt_chat_is_self("did:plc:me", "did:plc:me"));
   CHECK(!cobalt_chat_is_self("did:plc:me", "did:plc:you"));
   CHECK(!cobalt_chat_is_self("", ""));
   CHECK(!cobalt_chat_is_self(NULL, "did:plc:you"));

   /* A convo id from the server: printable, no spaces, fits the field. */
   char id[COBALT_CHAT_ID_MAX];
   CHECK(cobalt_chat_convo_id_copy(id, sizeof(id), "3lcvi2xygxn2t"));
   CHECK_STR(id, "3lcvi2xygxn2t");
   CHECK(!cobalt_chat_convo_id_copy(id, sizeof(id), NULL));
   CHECK(!cobalt_chat_convo_id_copy(id, sizeof(id), ""));
   CHECK(!cobalt_chat_convo_id_copy(id, sizeof(id), "has space"));
   CHECK(!cobalt_chat_convo_id_copy(id, sizeof(id), "tab\there"));
   CHECK(!cobalt_chat_convo_id_copy(id, sizeof(id), "new\nline"));
   CHECK(!cobalt_chat_convo_id_copy(id, sizeof(id), "caf\xc3\xa9"));
   CHECK(!cobalt_chat_convo_id_copy(id, 4, "3lcvi2"));
   CHECK(!cobalt_chat_convo_id_copy(NULL, sizeof(id), "3lcvi2"));
   char long_id[COBALT_CHAT_ID_MAX + 8];
   memset(long_id, 'x', COBALT_CHAT_ID_MAX);
   long_id[COBALT_CHAT_ID_MAX] = '\0';
   CHECK(!cobalt_chat_convo_id_copy(id, sizeof(id), long_id));

   /* The begin call refuses bad input without queueing a job. */
   cobalt_session_init();
   CHECK(!cobalt_session_begin_chat_start(NULL));
   CHECK(!cobalt_session_begin_chat_start(""));
   CHECK(!cobalt_session_begin_chat_start("   "));
   CHECK(!cobalt_session_begin_chat_start("@"));
   CHECK(!cobalt_session_begin_chat_start("not a handle"));
   CHECK(!cobalt_session_begin_chat_start(long_handle));
   /* One job at a time, so only the first valid start can be queued here. */
   CHECK(cobalt_session_begin_chat_start("@alice.bsky.social"));
   CHECK_STR(cobalt_session_chat_started_convo(), "");
   cobalt_session_shutdown();
}

/* A second session over a running one must not leave that one's worker
 * behind: it goes on to wait beside the new one, and shutdown, which wakes one,
 * can then wait for ever on the other. */
static void
test_session_init_twice(void)
{
   begin("starting a session twice leaves one worker");

   cobalt_session_init();
   CHECK(cobalt_session_workers_for_test() == 1);
   cobalt_session_init();
   CHECK(cobalt_session_workers_for_test() == 1);
   cobalt_session_shutdown();
   CHECK(cobalt_session_workers_for_test() == 0);
}

static void
test_chat_inbox_counterpart(void)
{
   begin("direct message counterpart and inbox reset");

   const char *one_to_one[] = { "did:plc:them", "did:plc:me" };
   const char *reversed[] = { "did:plc:me", "did:plc:them" };
   const char *alone[] = { "did:plc:me" };
   const char *group[] = { "did:plc:me", "did:plc:a", "did:plc:b" };
   const char *blank[] = { "", "did:plc:them", "did:plc:me" };

   /* The counterpart is whoever is not the viewer, wherever they sit. */
   CHECK(cobalt_chat_pick_counterpart(one_to_one, 2, "did:plc:me") == 0);
   CHECK(cobalt_chat_pick_counterpart(reversed, 2, "did:plc:me") == 1);

   /* A convo with only the viewer has nobody to show. */
   CHECK(cobalt_chat_pick_counterpart(alone, 1, "did:plc:me") == -1);
   CHECK(cobalt_chat_pick_counterpart(NULL, 0, "did:plc:me") == -1);

   /* A member with no DID is skipped rather than taken as the counterpart. */
   CHECK(cobalt_chat_pick_counterpart(blank, 3, "did:plc:me") == 1);

   /* Without a viewer DID, the first member is the counterpart. */
   CHECK(cobalt_chat_pick_counterpart(one_to_one, 2, NULL) == 0);

   CHECK(cobalt_chat_other_member_count(one_to_one, 2, "did:plc:me") == 1);
   CHECK(cobalt_chat_other_member_count(group, 3, "did:plc:me") == 2);
   CHECK(cobalt_chat_other_member_count(alone, 1, "did:plc:me") == 0);

   cobalt_chat_inbox inbox;
   memset(&inbox, 0, sizeof(inbox));
   inbox.count = 4;
   inbox.unread = 9;
   inbox.has_more = true;
   snprintf(inbox.cursor, sizeof(inbox.cursor), "%s", "page-2");
   cobalt_chat_inbox_reset(&inbox);
   CHECK(inbox.count == 0);
   CHECK(inbox.unread == 0);
   CHECK(!inbox.has_more);
   CHECK(inbox.cursor[0] == '\0');
   cobalt_chat_inbox_reset(NULL);

   CHECK(!cobalt_chat_inbox_can_page(NULL));
   inbox.has_more = false;
   CHECK(!cobalt_chat_inbox_can_page(&inbox));
   inbox.has_more = true;
   CHECK(cobalt_chat_inbox_can_page(&inbox));
   inbox.count = COBALT_CHAT_CONVOS_MAX;
   CHECK(!cobalt_chat_inbox_can_page(&inbox));
}

#ifdef COBALT_HAS_WOLFRAM
static void
test_chat_inbox_group_rows(void)
{
   begin("inbox rows for group conversations");

   char me[] = "did:plc:me";
   char a[] = "did:plc:a";
   char b[] = "did:plc:b";
   char a_handle[] = "a.test";
   char a_name[] = "Alice";
   char group_id[] = "g1";
   char plain_id[] = "g2";
   char direct_id[] = "c1";
   char group_name[] = "Weekend crew";
   char group_tag[] = "chat.bsky.convo.defs#groupConvo";

   wf_agent_profile_view trio[3];
   memset(trio, 0, sizeof(trio));
   trio[0].did = me;
   trio[1].did = a;
   trio[1].handle = a_handle;
   trio[1].display_name = a_name;
   trio[2].did = b;

   wf_chat_convo convos[3];
   memset(convos, 0, sizeof(convos));
   convos[0].id = group_id;
   convos[0].members = trio;
   convos[0].member_count = 3;
   convos[0].type = group_tag;
   convos[0].group_name = group_name;
   convos[1].id = plain_id;
   convos[1].members = trio;
   convos[1].member_count = 3;
   convos[2].id = direct_id;
   convos[2].members = trio;
   convos[2].member_count = 2;

   wf_chat_convo_list list;
   memset(&list, 0, sizeof(list));
   list.convos = convos;
   list.convo_count = 3;

   cobalt_chat_inbox inbox;
   memset(&inbox, 0, sizeof(inbox));
   CHECK(cobalt_chat_inbox_append_from_wolfram(&inbox, &list, me) == 3);
   CHECK(inbox.count == 3);

   /* A group row carries the group's own name, so two groups are tellable
    * apart and the conversation opens under its real name. */
   CHECK(inbox.items[0].group);
   CHECK_STR(inbox.items[0].name, "Weekend crew");
   CHECK(inbox.items[0].handle[0] == '\0');

   /* A server that left the name out still gets a group row, labelled with
    * the fallback rather than a member's name. */
   CHECK(inbox.items[1].group);
   CHECK_STR(inbox.items[1].name, "Group");

   /* The direct row in the same page still names its counterpart. */
   CHECK(!inbox.items[2].group);
   CHECK_STR(inbox.items[2].name, "Alice");
   CHECK_STR(inbox.items[2].handle, "@a.test");
}

static void
test_chat_thread_skips_textless(void)
{
   begin("a group thread leaves out system and deleted messages");

   char latest[] = "latest";
   char first[] = "first real";
   char b_did[] = "did:plc:b";
   char a_did[] = "did:plc:a";
   char me_did[] = "did:plc:me";

   /* Newest first, as the server sends them: a real message, a system
    * message (a member joined), a deleted message, the viewer's own, and
    * the system message that created the group. Wolfram parses a view
    * with no text — the system and deleted kinds — into a message whose
    * text is NULL. */
   wf_chat_message wire[5];
   memset(wire, 0, sizeof(wire));
   wire[0].text = latest;
   wire[0].sender = b_did;
   wire[2].sender = a_did;
   wire[3].text = first;
   wire[3].sender = me_did;

   wf_chat_message_list list;
   memset(&list, 0, sizeof(list));
   list.messages = wire;
   list.message_count = 5;

   cobalt_chat_thread thread;
   memset(&thread, 0, sizeof(thread));
   CHECK(cobalt_chat_thread_fill_from_wolfram(&thread, &list, me_did, 0) == 2);
   CHECK(thread.count == 2);
   CHECK_STR(thread.items[0].text, "first real");
   CHECK(thread.items[0].mine);
   CHECK_STR(thread.items[1].text, "latest");
   CHECK(!thread.items[1].mine);
}
#endif

static cobalt_chat_convo
test_row(const char *id, int unread)
{
   cobalt_chat_convo c;
   memset(&c, 0, sizeof(c));
   snprintf(c.id, sizeof(c.id), "%s", id);
   c.unread = unread;
   return c;
}

static void
test_chat_request_rows(void)
{
   begin("request rows: find, remove and add to the front");

   cobalt_chat_inbox box;
   memset(&box, 0, sizeof(box));
   box.items[0] = test_row("c1", 2);
   box.items[1] = test_row("c2", 0);
   box.items[2] = test_row("c3", 4);
   box.count = 3;
   box.unread = 6;

   CHECK(cobalt_chat_inbox_find(&box, "c2") == &box.items[1]);
   CHECK(cobalt_chat_inbox_find(&box, "nope") == NULL);
   CHECK(cobalt_chat_inbox_find(NULL, "c1") == NULL);
   CHECK(cobalt_chat_inbox_find(&box, NULL) == NULL);

   /* Removing a row keeps the order of the rest, and takes its unread with it. */
   CHECK(!cobalt_chat_inbox_remove(&box, "nope"));
   CHECK(!cobalt_chat_inbox_remove(NULL, "c1"));
   CHECK(box.count == 3);
   CHECK(cobalt_chat_inbox_remove(&box, "c3"));
   CHECK(box.count == 2);
   CHECK(box.unread == 2);
   CHECK_STR(box.items[0].id, "c1");
   CHECK_STR(box.items[1].id, "c2");
   CHECK(cobalt_chat_inbox_find(&box, "c3") == NULL);

   /* A row added goes first; the same id is never held twice. */
   cobalt_chat_convo fresh = test_row("c9", 1);
   CHECK(cobalt_chat_inbox_add_front(&box, &fresh));
   CHECK(box.count == 3);
   CHECK_STR(box.items[0].id, "c9");
   CHECK_STR(box.items[1].id, "c1");
   CHECK(box.unread == 3);
   CHECK(!cobalt_chat_inbox_add_front(&box, &fresh));
   CHECK(box.count == 3);
   CHECK(!cobalt_chat_inbox_add_front(NULL, &fresh));
   CHECK(!cobalt_chat_inbox_add_front(&box, NULL));

   /* Full: the last row goes, and its unread messages leave the total. */
   box.count = COBALT_CHAT_CONVOS_MAX;
   for (int i = 0; i < COBALT_CHAT_CONVOS_MAX; i++) {
      char id[COBALT_CHAT_ID_MAX];
      snprintf(id, sizeof(id), "f%d", i);
      box.items[i] = test_row(id, 1);
   }
   box.unread = COBALT_CHAT_CONVOS_MAX;
   cobalt_chat_convo newest = test_row("new", 0);
   CHECK(cobalt_chat_inbox_add_front(&box, &newest));
   CHECK(box.count == COBALT_CHAT_CONVOS_MAX);
   CHECK_STR(box.items[0].id, "new");
   CHECK(cobalt_chat_inbox_find(&box, "f48") != NULL);
   CHECK(cobalt_chat_inbox_find(&box, "f49") == NULL);
   CHECK(box.unread == COBALT_CHAT_CONVOS_MAX - 1);
}

static void
test_message_decision_states(void)
{
   begin("accepting or declining a request: one job at a time");

   cobalt_messages_view view;
   cobalt_messages_view_init(&view);
   CHECK(view.mode == COBALT_MESSAGES_MODE_INBOX);
   CHECK(!view.decision.pending);

   /* Finishing with nothing in flight is nothing. */
   CHECK(cobalt_messages_decision_finished(&view, true) == COBALT_MESSAGES_DECISION_NONE);
   CHECK(cobalt_messages_decision_finished(NULL, true) == COBALT_MESSAGES_DECISION_NONE);

   /* A refused begin marks nothing in flight, so its finish is nothing. */
   view.decision.accept = true;
   snprintf(view.decision.convo_id, sizeof(view.decision.convo_id), "%s", "c1");
   cobalt_messages_decision_began(&view, false);
   CHECK(!view.decision.pending);
   CHECK(cobalt_messages_decision_finished(&view, true) == COBALT_MESSAGES_DECISION_NONE);

   /* An accept that began and succeeded reports once. */
   cobalt_messages_decision_began(&view, true);
   CHECK(view.decision.pending);
   CHECK(cobalt_messages_decision_finished(&view, true) == COBALT_MESSAGES_DECISION_ACCEPTED);
   CHECK(!view.decision.pending);
   CHECK(cobalt_messages_decision_finished(&view, true) == COBALT_MESSAGES_DECISION_NONE);

   /* A decline reports declined. */
   view.decision.accept = false;
   cobalt_messages_decision_began(&view, true);
   CHECK(cobalt_messages_decision_finished(&view, true) == COBALT_MESSAGES_DECISION_DECLINED);

   /* A failure reports failed, clears the flag, and keeps the target so the same
    * request can be pressed again. */
   view.decision.accept = true;
   cobalt_messages_decision_began(&view, true);
   CHECK(cobalt_messages_decision_finished(&view, false) == COBALT_MESSAGES_DECISION_FAILED);
   CHECK(!view.decision.pending);
   CHECK_STR(view.decision.convo_id, "c1");
   cobalt_messages_decision_began(NULL, true);
}

static void
test_chat_requests_count_label(void)
{
   begin("request inbox count label");

   char out[32];

   CHECK(cobalt_chat_requests_count_label(0, out, sizeof(out)));
   CHECK_STR(out, "No requests");
   CHECK(cobalt_chat_requests_count_label(-3, out, sizeof(out)));
   CHECK_STR(out, "No requests");
   CHECK(cobalt_chat_requests_count_label(1, out, sizeof(out)));
   CHECK_STR(out, "1 request");
   CHECK(cobalt_chat_requests_count_label(2, out, sizeof(out)));
   CHECK_STR(out, "2 requests");
   CHECK(cobalt_chat_requests_count_label(50, out, sizeof(out)));
   CHECK_STR(out, "50 requests");

   /* A label that does not fit is refused, not cut short. "No requests" needs
    * eleven bytes with its terminator. */
   CHECK(!cobalt_chat_requests_count_label(0, out, 11));
   CHECK(cobalt_chat_requests_count_label(0, out, 12));
   CHECK_STR(out, "No requests");
   CHECK(!cobalt_chat_requests_count_label(0, out, 0));
   CHECK(!cobalt_chat_requests_count_label(0, NULL, sizeof(out)));
}

static cobalt_chat_join_request
test_join_row(const char *did)
{
   cobalt_chat_join_request r;
   memset(&r, 0, sizeof(r));
   snprintf(r.did, sizeof(r.did), "%s", did);
   return r;
}

static void
test_chat_join_request_rows(void)
{
   begin("group join requests: find, remove and paging");

   cobalt_chat_join_requests list;
   memset(&list, 0, sizeof(list));
   list.items[0] = test_join_row("did:plc:aa");
   list.items[1] = test_join_row("did:plc:bb");
   list.items[2] = test_join_row("did:plc:cc");
   list.count = 3;
   snprintf(list.convo_id, sizeof(list.convo_id), "%s", "convo-1");

   CHECK(cobalt_chat_join_requests_find(&list, "did:plc:bb") == &list.items[1]);
   CHECK(cobalt_chat_join_requests_find(&list, "did:plc:zz") == NULL);
   CHECK(cobalt_chat_join_requests_find(NULL, "did:plc:aa") == NULL);
   CHECK(cobalt_chat_join_requests_find(&list, NULL) == NULL);

   /* Removing a row keeps the order of the rest, and an unknown DID is not it. */
   CHECK(!cobalt_chat_join_requests_remove(&list, "did:plc:zz"));
   CHECK(!cobalt_chat_join_requests_remove(NULL, "did:plc:aa"));
   CHECK(!cobalt_chat_join_requests_remove(&list, NULL));
   CHECK(cobalt_chat_join_requests_remove(&list, "did:plc:aa"));
   CHECK(list.count == 2);
   CHECK_STR(list.items[0].did, "did:plc:bb");
   CHECK_STR(list.items[1].did, "did:plc:cc");
   CHECK(cobalt_chat_join_requests_find(&list, "did:plc:aa") == NULL);
   CHECK(!cobalt_chat_join_requests_remove(&list, "did:plc:aa"));

   /* Paging stops when the window fills, as the other lists do. */
   list.has_more = false;
   CHECK(!cobalt_chat_join_requests_can_page(&list));
   list.has_more = true;
   CHECK(cobalt_chat_join_requests_can_page(&list));
   list.count = COBALT_CHAT_JOIN_REQUESTS_MAX;
   CHECK(!cobalt_chat_join_requests_can_page(&list));
   CHECK(!cobalt_chat_join_requests_can_page(NULL));

   /* Reset clears everything, including the group they belonged to. */
   cobalt_chat_join_requests_reset(&list);
   CHECK(list.count == 0);
   CHECK(list.convo_id[0] == '\0');
   CHECK(!list.has_more);
   cobalt_chat_join_requests_reset(NULL);
}

static void
test_chat_thread_decision_states(void)
{
   begin("approving or rejecting a join request: one job at a time");

   cobalt_chat_thread_view view;
   cobalt_chat_thread_view_init(&view);
   CHECK(!view.join_decision.pending);

   /* Finishing with nothing in flight is nothing. */
   CHECK(cobalt_chat_thread_decision_finished(&view, true) == COBALT_CHAT_THREAD_DECISION_NONE);
   CHECK(cobalt_chat_thread_decision_finished(NULL, true) == COBALT_CHAT_THREAD_DECISION_NONE);

   /* A refused begin marks nothing in flight, so its finish is nothing. */
   view.join_decision.approve = true;
   snprintf(view.join_decision.did, sizeof(view.join_decision.did), "%s", "did:plc:aa");
   cobalt_chat_thread_decision_began(&view, false);
   CHECK(!view.join_decision.pending);
   CHECK(cobalt_chat_thread_decision_finished(&view, true) == COBALT_CHAT_THREAD_DECISION_NONE);

   /* An approve that began and succeeded reports once. */
   cobalt_chat_thread_decision_began(&view, true);
   CHECK(view.join_decision.pending);
   CHECK(cobalt_chat_thread_decision_finished(&view, true) == COBALT_CHAT_THREAD_DECISION_APPROVED);
   CHECK(!view.join_decision.pending);
   CHECK(cobalt_chat_thread_decision_finished(&view, true) == COBALT_CHAT_THREAD_DECISION_NONE);

   /* A reject reports rejected. */
   view.join_decision.approve = false;
   cobalt_chat_thread_decision_began(&view, true);
   CHECK(cobalt_chat_thread_decision_finished(&view, true) == COBALT_CHAT_THREAD_DECISION_REJECTED);

   /* A failure reports failed, clears the flag, and keeps the target so the same
    * request can be pressed again. */
   view.join_decision.approve = true;
   cobalt_chat_thread_decision_began(&view, true);
   CHECK(cobalt_chat_thread_decision_finished(&view, false) == COBALT_CHAT_THREAD_DECISION_FAILED);
   CHECK(!view.join_decision.pending);
   CHECK_STR(view.join_decision.did, "did:plc:aa");
   cobalt_chat_thread_decision_began(NULL, true);
}

/* A string one byte longer than a reply may be. */
static const char *
std_pad_1024(void)
{
   static char big[COBALT_CHAT_REPLY_MAX + 1];

   memset(big, 'a', sizeof(big) - 1);
   big[sizeof(big) - 1] = '\0';
   return big;
}

static void
test_chat_thread_state(void)
{
   begin("direct message thread state");

   cobalt_chat_thread thread;
   memset(&thread, 0, sizeof(thread));
   snprintf(thread.convo_id, sizeof(thread.convo_id), "%s", "convo-1");
   thread.count = 3;
   cobalt_chat_thread_reset(&thread);
   CHECK(thread.count == 0);
   CHECK(thread.convo_id[0] == '\0');
   cobalt_chat_thread_reset(NULL);

   /* Opening a conversation starts at the newest messages, with its name kept. */
   cobalt_chat_thread_view view;
   cobalt_chat_thread_view_init(&view);
   view.offset = 4;
   cobalt_chat_thread_view_open(&view, "Bob", "convo-bob", false);
   CHECK(view.offset == 0);
   CHECK(strcmp(view.title, "Bob") == 0);
   CHECK(strcmp(view.convo_id, "convo-bob") == 0);
   CHECK(!view.group);
   CHECK(view.mode == COBALT_CHAT_THREAD_MODE_MESSAGES);

   /* A reply must have something other than spaces in it, and fit the buffer. */
   CHECK(!cobalt_chat_reply_valid(NULL));
   CHECK(!cobalt_chat_reply_valid(""));
   CHECK(!cobalt_chat_reply_valid("   \t "));
   CHECK(cobalt_chat_reply_valid("  see you  "));
   CHECK(!cobalt_chat_reply_valid(std_pad_1024()));

   /* The draft survives reopening the same conversation, and a sent reply clears
    * it. A different conversation starts with no draft, so it cannot be sent by
    * mistake. */
   snprintf(view.reply, sizeof(view.reply), "%s", "half a thought");
   cobalt_chat_thread_view_open(&view, "Bob", "convo-bob", false);
   CHECK(strcmp(view.reply, "half a thought") == 0);
   cobalt_chat_thread_view_open(&view, "Cat", "convo-cat", false);
   CHECK(view.reply[0] == '\0');
   snprintf(view.reply, sizeof(view.reply), "%s", "thanks");
   cobalt_chat_thread_view_sent(&view);
   CHECK(view.reply[0] == '\0');

   /* A group remembers that it has join requests to open, and opening another
    * conversation comes back to its messages rather than a stale sub-mode. */
   cobalt_chat_thread_view_open(&view, "Group", "convo-group", true);
   CHECK(view.group);
   CHECK(view.mode == COBALT_CHAT_THREAD_MODE_MESSAGES);
   view.mode = COBALT_CHAT_THREAD_MODE_JOIN_REQUESTS;
   cobalt_chat_thread_view_open(&view, "Bob", "convo-bob", false);
   CHECK(!view.group);
   CHECK(view.mode == COBALT_CHAT_THREAD_MODE_MESSAGES);
}

/* --- creating a group from the inbox --- */

/* Keyboard OK is the function row's fifth key, Cancel the sixth. */
#define KB_FN_ROW  4
#define KB_OK_COL  4
#define KB_CANCEL_COL 5

static void
test_messages_group(void)
{
   begin("creating a group from the inbox");

   cobalt_messages_view view;
   cobalt_messages_view_init(&view);
   CHECK(view.group.stage == COBALT_MESSAGES_GROUP_NONE);

   /* R opens the form on the name field; nothing is sent yet. */
   cobalt_input r = tap(COBALT_BTN_SHOULDER_R);
   CHECK(cobalt_messages_view_update(&view, &r) == COBALT_MESSAGES_STAY);
   CHECK(view.group.stage == COBALT_MESSAGES_GROUP_NAME);
   CHECK(view.group.name[0] == '\0');
   CHECK(view.group.members[0] == '\0');

   /* OK on an empty name stays on the field; the members field is not reached. */
   view.group.kb.row = KB_FN_ROW;
   view.group.kb.col = KB_OK_COL;
   cobalt_input ok = tap(COBALT_BTN_CONFIRM);
   CHECK(cobalt_messages_view_update(&view, &ok) == COBALT_MESSAGES_STAY);
   CHECK(view.group.stage == COBALT_MESSAGES_GROUP_NAME);

   /* A name moves on to members, and the name is kept. */
   snprintf(view.group.name, sizeof(view.group.name), "%s", "Weekend crew");
   view.group.kb.row = KB_FN_ROW;
   view.group.kb.col = KB_OK_COL;
   CHECK(cobalt_messages_view_update(&view, &ok) == COBALT_MESSAGES_STAY);
   CHECK(view.group.stage == COBALT_MESSAGES_GROUP_MEMBERS);
   CHECK_STR(view.group.name, "Weekend crew");

   /* An empty member list stays put rather than asking the server for a group
    * nobody can join. */
   view.group.kb.row = KB_FN_ROW;
   view.group.kb.col = KB_OK_COL;
   CHECK(cobalt_messages_view_update(&view, &ok) == COBALT_MESSAGES_STAY);
   CHECK(view.group.stage == COBALT_MESSAGES_GROUP_MEMBERS);

   /* Members complete the form; the caller begins the job. */
   snprintf(view.group.members, sizeof(view.group.members), "%s", "@alice.test, did:plc:bob");
   view.group.kb.row = KB_FN_ROW;
   view.group.kb.col = KB_OK_COL;
   CHECK(cobalt_messages_view_update(&view, &ok) == COBALT_MESSAGES_GROUP_CREATE);
   CHECK(view.group.stage == COBALT_MESSAGES_GROUP_MEMBERS);

   /* A refused job reopens the member field with both fields kept. */
   cobalt_messages_group_began(&view.group, false);
   CHECK(view.group.stage == COBALT_MESSAGES_GROUP_MEMBERS);
   CHECK_STR(view.group.name, "Weekend crew");
   CHECK_STR(view.group.members, "@alice.test, did:plc:bob");

   /* A failed job also keeps both fields, and the form is editable again. */
   cobalt_messages_group_began(&view.group, true);
   CHECK(view.group.pending);
   CHECK(cobalt_messages_group_finished(&view.group, false, "convo-x") ==
         COBALT_MESSAGES_GROUP_FAILED);
   CHECK(!view.group.pending);
   CHECK_STR(view.group.name, "Weekend crew");
   CHECK_STR(view.group.members, "@alice.test, did:plc:bob");

   /* A created group clears the form and reports the id to open. */
   cobalt_messages_group_began(&view.group, true);
   CHECK(cobalt_messages_group_finished(&view.group, true, "convo-group") ==
         COBALT_MESSAGES_GROUP_CREATED);
   CHECK(view.group.stage == COBALT_MESSAGES_GROUP_NONE);
   CHECK(view.group.name[0] == '\0');
   CHECK(view.group.members[0] == '\0');

   /* A finish that was not ours is ignored. */
   CHECK(cobalt_messages_group_finished(&view.group, true, "convo-group") ==
         COBALT_MESSAGES_GROUP_NONE_OUTCOME);
   CHECK(cobalt_messages_group_finished(NULL, true, "convo-group") ==
         COBALT_MESSAGES_GROUP_NONE_OUTCOME);

   /* Cancel leaves the whole form, so a half-made group cannot be sent. */
   cobalt_messages_group_open(&view.group);
   snprintf(view.group.name, sizeof(view.group.name), "%s", "Half a group");
   view.group.kb.row = KB_FN_ROW;
   view.group.kb.col = KB_CANCEL_COL;
   cobalt_input cancel = tap(COBALT_BTN_CONFIRM);
   CHECK(cobalt_messages_view_update(&view, &cancel) == COBALT_MESSAGES_STAY);
   CHECK(view.group.stage == COBALT_MESSAGES_GROUP_NONE);
}

static void
test_messages_start(void)
{
   begin("starting a conversation from the inbox");

   cobalt_messages_view view;
   cobalt_messages_view_init(&view);
   CHECK(!view.start.editing);
   CHECK(!view.start.pending);

   /* X opens the keyboard, and nothing is sent yet. */
   cobalt_input x = tap(COBALT_BTN_ALT_X);
   CHECK(cobalt_messages_view_update(&view, &x) == COBALT_MESSAGES_STAY);
   CHECK(view.start.editing);
   CHECK(view.start.target[0] == '\0');

   /* While the keyboard is open, B is its backspace, not back out of the screen. */
   snprintf(view.start.target, sizeof(view.start.target), "%s", "ewancroft.uk");
   cobalt_input b = tap(COBALT_BTN_BACK);
   CHECK(cobalt_messages_view_update(&view, &b) == COBALT_MESSAGES_STAY);
   CHECK(view.start.editing);
   CHECK_STR(view.start.target, "ewancroft.u");

   /* OK on nothing stays on the keyboard. */
   snprintf(view.start.target, sizeof(view.start.target), "%s", "");
   view.start.kb.row = KB_FN_ROW;
   view.start.kb.col = KB_OK_COL;
   cobalt_input ok = tap(COBALT_BTN_CONFIRM);
   CHECK(cobalt_messages_view_update(&view, &ok) == COBALT_MESSAGES_STAY);
   CHECK(view.start.editing);

   /* OK on a handle hands it to the caller to begin the job, and closes the keyboard. */
   snprintf(view.start.target, sizeof(view.start.target), "%s", "@ewancroft.uk");
   view.start.kb.row = KB_FN_ROW;
   view.start.kb.col = KB_OK_COL;
   CHECK(cobalt_messages_view_update(&view, &ok) == COBALT_MESSAGES_START);
   CHECK(!view.start.editing);
   CHECK(!view.start.pending);

   /* The job began: the name is shown without the '@', and X does nothing while in flight. */
   cobalt_messages_start_began(&view.start, true);
   CHECK(view.start.pending);
   char name[COBALT_CHAT_TARGET_MAX];
   CHECK(cobalt_messages_start_name(&view.start, name, sizeof(name)));
   CHECK_STR(name, "ewancroft.uk");
   CHECK(cobalt_messages_view_update(&view, &x) == COBALT_MESSAGES_STAY);
   CHECK(!view.start.editing);

   /* A finish with no id is a failure: the typed handle stays for another try. */
   CHECK(cobalt_messages_start_finished(&view.start, true, "") == COBALT_MESSAGES_START_FAILED);
   CHECK(!view.start.pending);
   CHECK_STR(view.start.target, "@ewancroft.uk");

   /* A failed job is a failure whatever id it names. */
   cobalt_messages_start_began(&view.start, true);
   CHECK(cobalt_messages_start_finished(&view.start, false, "convo-1") ==
         COBALT_MESSAGES_START_FAILED);
   CHECK_STR(view.start.target, "@ewancroft.uk");

   /* A finish with an id opens that conversation, and the field is clear for next time. */
   cobalt_messages_start_began(&view.start, true);
   CHECK(cobalt_messages_start_finished(&view.start, true, "convo-alice") ==
         COBALT_MESSAGES_START_OPEN);
   CHECK(!view.start.pending);
   CHECK(view.start.target[0] == '\0');

   /* A finish that was not ours is ignored, so a stray result cannot open anything. */
   CHECK(cobalt_messages_start_finished(&view.start, true, "convo-x") ==
         COBALT_MESSAGES_START_NONE);
   CHECK(cobalt_messages_start_finished(NULL, true, "convo-x") == COBALT_MESSAGES_START_NONE);

   /* A refused start (no job) opens the keyboard again on the same text. */
   cobalt_messages_start_open(&view.start);
   snprintf(view.start.target, sizeof(view.start.target), "%s", "did:plc:abc");
   view.start.kb.row = KB_FN_ROW;
   view.start.kb.col = KB_OK_COL;
   CHECK(cobalt_messages_view_update(&view, &ok) == COBALT_MESSAGES_START);
   cobalt_messages_start_began(&view.start, false);
   CHECK(view.start.editing);
   CHECK(!view.start.pending);
   CHECK_STR(view.start.target, "did:plc:abc");

   /* Cancel on the keyboard leaves it, with the text as it was. */
   view.start.kb.row = KB_FN_ROW;
   view.start.kb.col = KB_CANCEL_COL;
   cobalt_input cancel = tap(COBALT_BTN_CONFIRM);
   CHECK(cobalt_messages_view_update(&view, &cancel) == COBALT_MESSAGES_STAY);
   CHECK(!view.start.editing);
   CHECK_STR(view.start.target, "did:plc:abc");

   /* A name that is not a target at all is refused by the caller, not normalised into one. */
   CHECK(!cobalt_messages_start_name(NULL, name, sizeof(name)));
   CHECK(!cobalt_messages_start_name(&view.start, NULL, sizeof(name)));
   snprintf(view.start.target, sizeof(view.start.target), "%s", "   ");
   CHECK(!cobalt_messages_start_name(&view.start, name, sizeof(name)));
}

/* --- notifications --- */

static void
test_notification_wording(void)
{
   begin("notification wording and subject resolution");

   CHECK_STR(cobalt_notification_summary("like"), "liked your post");
   CHECK_STR(cobalt_notification_summary("repost"), "reposted your post");
   CHECK_STR(cobalt_notification_summary("follow"), "followed you");
   CHECK_STR(cobalt_notification_summary("reply"), "replied to you");
   CHECK_STR(cobalt_notification_summary("quote"), "quoted your post");
   CHECK_STR(cobalt_notification_summary("mention"), "mentioned you");

   /*
    * Bluesky adds reasons over time. An unrecognised one shows verbatim —
    * which reads like a lexicon but at least says what happened, rather than
    * a generic "did something" that says nothing.
    */
   CHECK_STR(cobalt_notification_summary("some-future-reason"),
             "some-future-reason");
   CHECK_STR(cobalt_notification_summary(NULL), "");

   /*
    * Which field holds the thing to open. A reply, mention or quote IS a post
    * and is its own subject; a like or repost points at what the viewer wrote.
    * Getting this backwards opens a plausible-looking wrong post.
    */
   CHECK(cobalt_notification_subject_is_self("reply"));
   CHECK(cobalt_notification_subject_is_self("mention"));
   CHECK(cobalt_notification_subject_is_self("quote"));
   CHECK(!cobalt_notification_subject_is_self("like"));
   CHECK(!cobalt_notification_subject_is_self("repost"));
   CHECK(!cobalt_notification_subject_is_self("follow"));
   CHECK(!cobalt_notification_subject_is_self(NULL));

   static cobalt_notifications list;
   memset(&list, 0, sizeof(list));
   list.count = 3;
   list.unread = 2;
   cobalt_notifications_reset(&list);
   CHECK(list.count == 0);
   CHECK(list.unread == 0);
}

static void
make_notification(cobalt_notification *n, const char *actor, const char *reason,
                  const char *subject, int64_t posted_at, bool unread)
{
   memset(n, 0, sizeof(*n));
   snprintf(n->actor, sizeof(n->actor), "%s", actor);
   snprintf(n->reason, sizeof(n->reason), "%s", reason);
   if (subject) {
      snprintf(n->subject_uri, sizeof(n->subject_uri), "%s", subject);
   }
   n->posted_at = posted_at;
   n->group_count = 1;
   n->unread = unread;
}

static void
test_notification_grouping(void)
{
   begin("notification grouping");

   /*
    * Five people liking one post should read as one row, not five, as in the
    * official client. The window is 48 hours, the subject has to match, and
    * only adjacent rows merge so the list keeps the server's order.
    */
   static cobalt_notifications list;
   memset(&list, 0, sizeof(list));
   list.count = 7;
   list.unread = 1;

   const int64_t t = 200000;
   make_notification(&list.items[0], "Ewan", "like", "at://post/1", t, true);
   make_notification(&list.items[1], "Bob", "like", "at://post/1", t - 1000, false);
   /* Older than the window, so the next burst starts a new row. */
   make_notification(&list.items[2], "Ana", "like", "at://post/1", t - 173000, false);
   make_notification(&list.items[3], "Zed", "like", "at://post/1", t - 172000, false);
   make_notification(&list.items[4], "Bob", "follow", "", t - 1000, false);
   make_notification(&list.items[5], "Ana", "like", "at://post/2", t - 1000, false);
   make_notification(&list.items[6], "Zed", "repost", "at://post/1", t - 1000, false);

   cobalt_notifications_group(&list);

   CHECK(list.count == 5);
   /* The newest pair merges, and keeps the newest actor and its unread state. */
   CHECK_STR(list.items[0].actor, "Ewan");
   CHECK(list.items[0].group_count == 2);
   CHECK(list.items[0].unread);
   CHECK_STR(list.items[0].subject_uri, "at://post/1");
   /* The older pair is its own row, and the badge still counts notifications. */
   CHECK(list.items[1].group_count == 2);
   CHECK(!list.items[1].unread);
   CHECK(list.unread == 1);
   /* A follow, a like of another post and a repost keep their own rows. */
   CHECK_STR(list.items[2].reason, "follow");
   CHECK(list.items[2].group_count == 1);
   CHECK_STR(list.items[3].subject_uri, "at://post/2");
   CHECK(list.items[3].group_count == 1);
   CHECK_STR(list.items[4].reason, "repost");
   CHECK(list.items[4].group_count == 1);

   /* Grouping again changes nothing: a draw or a page can call it twice. */
   cobalt_notifications_group(&list);
   CHECK(list.count == 5);
   CHECK(list.items[0].group_count == 2);

   /* One row, or a list with no subjects, is already grouped. */
   list.count = 1;
   cobalt_notifications_group(&list);
   CHECK(list.count == 1);
   cobalt_notifications_group(NULL);
}

/* --- regressions --- */

static void
test_paging_stops_when_the_window_fills(void)
{
   begin("paging stops when the window fills");

   /*
    * Regression. The window is fixed, so once it is full every further page
    * appends nothing while the server still hands back a cursor. Screens read
    * `has_more` to decide whether to auto-page on reaching the last row, so a
    * full window meant requesting the next page forever — spinning the worker,
    * holding `busy` true so no like or thread-open ever ran, and earning a
    * rate limit. The screen looked alive and was permanently unresponsive.
    */
   static cobalt_feed feed;
   memset(&feed, 0, sizeof(feed));

   /* Nothing fetched yet: no cursor, nothing to page towards. */
   CHECK(!cobalt_feed_can_page(&feed));

   /* A partly-filled window with a cursor is the normal paging case. */
   feed.count = 20;
   feed.has_more = true;
   CHECK(cobalt_feed_can_page(&feed));

   /* Full window, and the server still sent a cursor. This is the bug. */
   feed.count = COBALT_FEED_MAX_POSTS;
   CHECK(!cobalt_feed_can_page(&feed));

   /* One short of full still pages, so the cap is not off by one. */
   feed.count = COBALT_FEED_MAX_POSTS - 1;
   CHECK(cobalt_feed_can_page(&feed));

   /* No cursor means the end regardless of how full it is. */
   feed.has_more = false;
   CHECK(!cobalt_feed_can_page(&feed));

   CHECK(!cobalt_feed_can_page(NULL));

   /* Notifications carry the same rule and the same window problem. */
   static cobalt_notifications notes;
   memset(&notes, 0, sizeof(notes));
   notes.count = 5;
   notes.has_more = true;
   CHECK(cobalt_notifications_can_page(&notes));
   notes.count = COBALT_NOTIFICATIONS_MAX;
   CHECK(!cobalt_notifications_can_page(&notes));
   CHECK(!cobalt_notifications_can_page(NULL));
}

static void
test_selection_survives_a_shrinking_list(void)
{
   begin("selection survives a list shrinking under it");

   /*
    * Regression. Replying re-roots the thread on the parent, which is usually
    * far shorter than what was on screen. The cursor stayed where it was, and
    * the scroll maths only ever raises `scroll` to meet `selected` — so it
    * could not recover. The draw loop started past the end, the screen went
    * blank, and it took one press of UP per row to escape. The user's own
    * reply was invisible, which is the one thing that path exists to show.
    */
   int selected = 25;
   int scroll = 25;

   cobalt_list_clamp(&selected, &scroll, 4);
   CHECK(selected == 3);
   CHECK(scroll == 0);

   /* An in-range cursor is left alone — this must not fight normal scrolling. */
   selected = 7;
   scroll = 5;
   cobalt_list_clamp(&selected, &scroll, 20);
   CHECK(selected == 7);
   CHECK(scroll == 5);

   /* `scroll` is never allowed past `selected`, which would draw the cursor
    * off the top of the viewport. */
   selected = 2;
   scroll = 9;
   cobalt_list_clamp(&selected, &scroll, 20);
   CHECK(selected == 2);
   CHECK(scroll == 2);

   /* An empty list reports -1 rather than 0, so a caller that forgot its own
    * emptiness check indexes out of range loudly rather than reading row 0. */
   selected = 7;
   scroll = 3;
   cobalt_list_clamp(&selected, &scroll, 0);
   CHECK(selected == -1);
   CHECK(scroll == 0);

   /* Negative input is brought back rather than propagated. */
   selected = -5;
   scroll = -5;
   cobalt_list_clamp(&selected, &scroll, 10);
   CHECK(selected == 0);
   CHECK(scroll == 0);

   /* NULL is ignored rather than crashing. */
   cobalt_list_clamp(NULL, &scroll, 10);
   cobalt_list_clamp(&selected, NULL, 10);
}

/* --- deleting your own post --- */

static void
test_profile_tabs(void)
{
  begin("profile tab switch without a session");

  /* Names, filters and the cycle are Wolfram's and tested there. */
  CHECK(!cobalt_session_begin_profile_tab(WF_PROFILE_TAB_MEDIA));

  begin("profile tab strip cycle");

  /* Someone else's profile has Posts, Replies and Media; Likes is your own
   * screen only, so it is skipped by the step as well as by the draw. */
  CHECK(cobalt_profile_tab_step(WF_PROFILE_TAB_POSTS, false, 1) ==
        WF_PROFILE_TAB_REPLIES);
  CHECK(cobalt_profile_tab_step(WF_PROFILE_TAB_REPLIES, false, 1) ==
        WF_PROFILE_TAB_MEDIA);
  CHECK(cobalt_profile_tab_step(WF_PROFILE_TAB_MEDIA, false, 1) ==
        WF_PROFILE_TAB_POSTS);
  CHECK(cobalt_profile_tab_step(WF_PROFILE_TAB_POSTS, false, -1) ==
        WF_PROFILE_TAB_MEDIA);
  CHECK(cobalt_profile_tab_step(WF_PROFILE_TAB_POSTS, false, -2) ==
        WF_PROFILE_TAB_REPLIES);

  /* Your own profile includes Likes, at the end of the strip. */
  CHECK(cobalt_profile_tab_step(WF_PROFILE_TAB_MEDIA, true, 1) ==
        WF_PROFILE_TAB_LIKES);
  CHECK(cobalt_profile_tab_step(WF_PROFILE_TAB_LIKES, true, 1) ==
        WF_PROFILE_TAB_POSTS);
  CHECK(cobalt_profile_tab_step(WF_PROFILE_TAB_POSTS, true, -1) ==
        WF_PROFILE_TAB_LIKES);

  /* A stale or unexpected tab lands on Posts rather than out of the array. */
  CHECK(cobalt_profile_tab_step(-1, false, 1) == WF_PROFILE_TAB_REPLIES);
  CHECK(cobalt_profile_tab_step(WF_PROFILE_TAB_COUNT, false, 1) ==
        WF_PROFILE_TAB_REPLIES);
  CHECK(cobalt_profile_tab_step(WF_PROFILE_TAB_POSTS, true, 0) ==
        WF_PROFILE_TAB_POSTS);
}

static void
test_follow_lists(void)
{
   begin("followers and following need an actor");

   CHECK(!cobalt_session_begin_followers(NULL, false));
   CHECK(!cobalt_session_begin_followers("", true));
   CHECK(!cobalt_session_begin_following(NULL, false));
   CHECK(cobalt_session_followers_list()->count == 0);
   CHECK(cobalt_session_following_list()->count == 0);
   CHECK(cobalt_session_follow_list_actor()[0] == '\0');
}

static void
test_likes_lists(void)
{
   begin("likes and reposts need a post URI");

   CHECK(!cobalt_session_begin_likes(NULL, false));
   CHECK(!cobalt_session_begin_likes("", true));
   CHECK(!cobalt_session_begin_reposted_by(NULL, false));
   CHECK(cobalt_session_likes_list()->count == 0);

   /* The graph open mirrors the follows open: it rewinds the cursor and
    * records which post the list belongs to. */
   cobalt_graph_view view;
   memset(&view, 0, sizeof(view));
   cobalt_graph_view_open_likes(&view, COBALT_GRAPH_LIKES, "at://did:plc:x");
   CHECK(view.kind == COBALT_GRAPH_LIKES);
   CHECK_STR(view.actor, "at://did:plc:x");
   CHECK(view.nav.selected == 0 && view.nav.scroll == 0);

   /* A wrong kind is refused rather than half-opened. */
   cobalt_graph_view_open_likes(&view, COBALT_GRAPH_MUTED, "at://did:plc:x");
   CHECK(view.kind == COBALT_GRAPH_LIKES);

   /* A follows kind is not a likes kind and vice versa, but both open
    * profiles on A rather than undoing something. */
   CHECK(cobalt_graph_kind_is_follows(COBALT_GRAPH_LIKES));
   CHECK(cobalt_graph_kind_is_follows(COBALT_GRAPH_REPOSTED));
   CHECK(cobalt_graph_kind_is_follows(COBALT_GRAPH_FOLLOWERS));
   CHECK(!cobalt_graph_kind_is_follows(COBALT_GRAPH_MUTED));
}

static void
test_quote_helpers(void)
{
   begin("quote post flattening");

   cobalt_post post;
   memset(&post, 0, sizeof(post));
   snprintf(post.embed_note, sizeof(post.embed_note), "[quote]");

   cobalt_feed_set_quote(&post, "Ada", "ada.test", "hello\nworld");
   CHECK(post.quote.present);
   CHECK(strcmp(post.quote.author, "Ada") == 0);
   CHECK(strcmp(post.quote.handle, "@ada.test") == 0);
   CHECK(strcmp(post.quote.text, "hello\nworld") == 0);
   CHECK(post.embed_note[0] == '\0');

   /* No display name falls back to the handle. */
   cobalt_feed_set_quote(&post, "", "bob.test", NULL);
   CHECK(strcmp(post.quote.author, "bob.test") == 0);
   CHECK(post.quote.text[0] == '\0');

   /* No handle means nothing drawable; the note must survive. */
   memset(&post, 0, sizeof(post));
   snprintf(post.embed_note, sizeof(post.embed_note), "[quote]");
   cobalt_feed_set_quote(&post, "Ghost", NULL, "x");
   CHECK(!post.quote.present);
   CHECK(strcmp(post.embed_note, "[quote]") == 0);

   /* A "[quote + media]" note is not ours to clear. */
   snprintf(post.embed_note, sizeof(post.embed_note), "[quote + media]");
   cobalt_feed_set_quote(&post, "Ada", "ada.test", "hi");
   CHECK(strcmp(post.embed_note, "[quote + media]") == 0);
}

static void
test_pinned_prepend(void)
{
   begin("pinned post goes first and is not duplicated");

   static cobalt_feed feed;
   static cobalt_post pin;
   memset(&feed, 0, sizeof(feed));
   memset(&pin, 0, sizeof(pin));
   for (int i = 0; i < 3; i++) {
      snprintf(feed.posts[i].uri, sizeof(feed.posts[i].uri), "at://a/p/%d", i);
   }
   feed.count = 3;
   snprintf(pin.uri, sizeof(pin.uri), "at://a/p/2");
   snprintf(pin.reposted_by, sizeof(pin.reposted_by), "someone");

   CHECK(cobalt_feed_prepend_pinned(&feed, &pin));
   CHECK(feed.count == 3);
   CHECK(strcmp(feed.posts[0].uri, "at://a/p/2") == 0);
   CHECK(feed.posts[0].pinned);
   CHECK(feed.posts[0].reposted_by[0] == '\0');
   CHECK(strcmp(feed.posts[1].uri, "at://a/p/0") == 0);
   CHECK(!feed.posts[1].pinned);

   snprintf(pin.uri, sizeof(pin.uri), "at://a/p/new");
   CHECK(cobalt_feed_prepend_pinned(&feed, &pin));
   CHECK(feed.count == 4);
   CHECK(strcmp(feed.posts[0].uri, "at://a/p/new") == 0);

   /* A full window drops the last row rather than overflowing. */
   feed.count = COBALT_FEED_MAX_POSTS;
   snprintf(pin.uri, sizeof(pin.uri), "at://a/p/other");
   CHECK(cobalt_feed_prepend_pinned(&feed, &pin));
   CHECK(feed.count == COBALT_FEED_MAX_POSTS);

   pin.uri[0] = '\0';
   CHECK(!cobalt_feed_prepend_pinned(&feed, &pin));
}

static void
test_quote_compose(void)
{
   begin("quote compose");

   cobalt_post post;
   memset(&post, 0, sizeof(post));
   snprintf(post.uri, sizeof(post.uri), "at://did:plc:abc/app.bsky.feed.post/1");
   snprintf(post.cid, sizeof(post.cid), "bafycid");
   snprintf(post.handle, sizeof(post.handle), "@ewancroft.uk");

   static cobalt_compose c;
   cobalt_compose_quote(&c, &post);
   CHECK(cobalt_compose_is_quote(&c));
   CHECK(!cobalt_compose_is_reply(&c));
   CHECK(strcmp(c.quote_uri, post.uri) == 0);
   CHECK(strcmp(c.quote_cid, "bafycid") == 0);
   CHECK(strcmp(c.quote_handle, "@ewancroft.uk") == 0);

   /* A placeholder with no refs cannot be quoted. */
   post.cid[0] = '\0';
   cobalt_compose_quote(&c, &post);
   CHECK(!cobalt_compose_is_quote(&c));

   cobalt_compose_init(&c);
   CHECK(!cobalt_compose_is_quote(&c));

   CHECK(!cobalt_session_begin_quote("hi", NULL, "cid", 0, NULL, NULL));
   CHECK(!cobalt_session_begin_quote("hi", "at://x", NULL, 0, NULL, NULL));
   CHECK(!cobalt_session_begin_quote("", "at://x", "cid", 0, NULL, NULL));
   CHECK(!cobalt_session_begin_quote(NULL, "at://x", "cid", 0, NULL, NULL));

   /* The post language starts at none and cycles back round. */
   const char *first = cobalt_session_post_lang();
   int steps = 0;
   do {
      cobalt_session_cycle_post_lang();
      steps++;
   } while (strcmp(cobalt_session_post_lang(), first) != 0 && steps < 32);
   CHECK(steps > 1 && steps < 32);
}

static void
test_search_mode_toggle(void)
{
   begin("search people/posts toggle");

   cobalt_search_view v;
   cobalt_search_view_init(&v);
   cobalt_search_view_open(&v);
   CHECK(!v.posts);

   cobalt_input in = tap(COBALT_BTN_ALT_Y);
   CHECK(cobalt_search_view_update(&v, &in) == COBALT_SEARCH_VIEW_STAY);
   CHECK(v.posts);
   CHECK(cobalt_search_view_update(&v, &in) == COBALT_SEARCH_VIEW_STAY);
   CHECK(!v.posts);

   cobalt_search_view_open(&v);
   v.posts = true;
   cobalt_search_view_open(&v);
   CHECK(!v.posts);
}

static void
test_starter_pack_links(void)
{
   begin("starter-pack links and row bounds");

   char out[COBALT_POST_URI_MAX];
   cobalt_starter_pack pack;
   cobalt_actor_list members;

   CHECK(cobalt_starter_pack_uri_from_link(
      "at://did:plc:abc/app.bsky.graph.starterpack/3kpack", out, sizeof(out)));
   CHECK_STR(out, "at://did:plc:abc/app.bsky.graph.starterpack/3kpack");

   CHECK(cobalt_starter_pack_uri_from_link(
      "https://bsky.app/starter-pack/did:plc:abc/3kpack", out, sizeof(out)));
   CHECK_STR(out, "at://did:plc:abc/app.bsky.graph.starterpack/3kpack");

   CHECK(cobalt_starter_pack_uri_from_link(
      "http://bsky.app/starter-pack/alice.example/3kpack?x=1#y", out,
      sizeof(out)));
   CHECK_STR(out, "at://alice.example/app.bsky.graph.starterpack/3kpack");

   CHECK(!cobalt_starter_pack_uri_from_link(
      "https://bsky.app/profile/alice.example", out, sizeof(out)));
   CHECK_STR(out, "");
   CHECK(!cobalt_starter_pack_uri_from_link(
      "https://bsky.app/starter-pack/alice.example", out, sizeof(out)));
   CHECK(!cobalt_starter_pack_uri_from_link(
      "at://did:plc:abc/app.bsky.feed.post/3kpack", out, sizeof(out)));
   CHECK(!cobalt_starter_pack_uri_from_link(
      "at://did:plc:abc/app.bsky.graph.starterpack/3kpack/extra", out,
      sizeof(out)));
   CHECK(!cobalt_starter_pack_uri_from_link(NULL, out, sizeof(out)));
   CHECK(!cobalt_starter_pack_uri_from_link(
      "at://did:plc:abc/app.bsky.graph.starterpack/3kpack", out, 8));

   memset(&pack, 0, sizeof(pack));
   memset(&members, 0, sizeof(members));
   members.count = 4;
   pack.feed_count = COBALT_STARTER_PACK_FEEDS_MAX;
   CHECK(cobalt_starter_pack_row_count(&pack, &members) ==
         COBALT_STARTER_PACK_FEEDS_MAX + 4);
   CHECK(cobalt_starter_pack_row_count(NULL, NULL) == 0);
}

static void
test_image_attach(const char *root)
{
   begin("image attach");

   char dir[512];
   snprintf(dir, sizeof(dir), "%s/images", root);
   mkdir(dir, 0755);
   const char *files[] = { "b.png", "a.jpg", ".hidden.png", "c.gif", "empty.png" };
   for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
      char fp[640];
      snprintf(fp, sizeof(fp), "%s/%s", dir, files[i]);
      FILE *f = fopen(fp, "wb");
      if (f) {
         if (strcmp(files[i], "empty.png") != 0) {
            fputs("data", f);
         }
         fclose(f);
      }
   }

   static cobalt_compose c;
   cobalt_compose_init(&c);
   snprintf(c.text, sizeof(c.text), "hello");
   c.confirming = true;
   c.confirm_choice = 3; /* image */

   /* Open the picker, move down, attach the second file. */
   cobalt_compose_open_picker(&c, dir, NULL);
   CHECK(c.picking && c.picker_count == 2);
   cobalt_input in = tap(COBALT_BTN_DOWN);
   CHECK(cobalt_compose_update(&c, &in) == COBALT_COMPOSE_STAY);
   CHECK(c.picker_sel == 1);
   in = tap(COBALT_BTN_CONFIRM);
   CHECK(cobalt_compose_update(&c, &in) == COBALT_COMPOSE_STAY);
   CHECK(!c.picking && c.alt_editing);
   /* Alt text is typed next; B there is backspace and keeps the mode open. */
   in = tap(COBALT_BTN_BACK);
   cobalt_compose_update(&c, &in);
   CHECK(c.alt_editing && c.attach_alt[0] == '\0');
   c.alt_editing = false;
   char want[640];
   snprintf(want, sizeof(want), "%s/b.png", dir);
   CHECK(strcmp(c.attach_path, want) == 0);

   /* Choosing the image button again removes it. */
   in = tap(COBALT_BTN_CONFIRM);
   CHECK(cobalt_compose_update(&c, &in) == COBALT_COMPOSE_STAY);
   CHECK(c.attach_path[0] == '\0');

   /* B backs out of the picker without attaching. */
   cobalt_compose_open_picker(&c, dir, NULL);
   in = tap(COBALT_BTN_BACK);
   CHECK(cobalt_compose_update(&c, &in) == COBALT_COMPOSE_STAY);
   CHECK(!c.picking && c.attach_path[0] == '\0' && c.confirming);

   /* Replies offer the image button too: RIGHT from Post lands on it. */
   cobalt_post post;
   memset(&post, 0, sizeof(post));
   snprintf(post.uri, sizeof(post.uri), "at://a/p/1");
   snprintf(post.cid, sizeof(post.cid), "cid");
   cobalt_compose_reply_to(&c, &post);
   snprintf(c.text, sizeof(c.text), "hi");
   c.confirming = true;
   c.confirm_choice = 0;
   in = tap(COBALT_BTN_RIGHT);
   cobalt_compose_update(&c, &in);
   CHECK(c.confirm_choice == 3);

   CHECK(!cobalt_session_begin_quote("hi", "at://x", NULL, 0, "x.png", "alt"));
}

/* The picker's row paths: the app folder and the camera folder are listed
 * together, and each row opens from the folder it came from. */
static void
test_picker_paths(const char *root)
{
   begin("picker paths");

   char out[640];
   CHECK(cobalt_picker_join(out, sizeof(out), "sd:/DCIM", "100WIIU/IMG.jpg"));
   CHECK(strcmp(out, "sd:/DCIM/100WIIU/IMG.jpg") == 0);
   char tiny[8];
   CHECK(!cobalt_picker_join(tiny, sizeof(tiny), "sd:/DCIM", "x.jpg"));
   CHECK(!cobalt_picker_join(out, sizeof(out), NULL, "x.jpg"));

   char app[512], cam[512], sub[512], f[640];
   snprintf(app, sizeof(app), "%s/pk", root);
   mkdir(app, 0755);
   snprintf(app, sizeof(app), "%s/pk/images", root);
   mkdir(app, 0755);
   snprintf(cam, sizeof(cam), "%s/pk/DCIM", root);
   mkdir(cam, 0755);
   snprintf(sub, sizeof(sub), "%s/100WIIU", cam);
   mkdir(sub, 0755);
   const char *files[][2] = {
      { app, "a.jpg" }, { sub, "IMG.jpg" }, { cam, "top.png" },
   };
   for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
      snprintf(f, sizeof(f), "%s/%s", files[i][0], files[i][1]);
      FILE *fp = fopen(f, "wb");
      if (fp) {
         fputs("data", fp);
         fclose(fp);
      }
   }

   static cobalt_compose c;
   cobalt_compose_init(&c);
   cobalt_compose_open_picker(&c, app, cam);
   CHECK(c.picker_count == 3);
   /* App rows first, then the camera rows, each sorted by strcmp. */
   CHECK(strcmp(cobalt_picker_row_source(&c, 0), "Images") == 0);
   CHECK(strcmp(cobalt_picker_row_source(&c, 1), "Camera") == 0);
   CHECK(strcmp(c.picker_names[1], "100WIIU/IMG.jpg") == 0);
   CHECK(strcmp(c.picker_names[2], "top.png") == 0);
   CHECK(cobalt_picker_row_source(&c, 3) == NULL);
   CHECK(strcmp(cobalt_picker_row_dir(&c, 1), cam) == 0);
   CHECK(strcmp(cobalt_picker_row_dir(&c, 0), app) == 0);

   char want[640];
   snprintf(want, sizeof(want), "%s/100WIIU/IMG.jpg", cam);
   CHECK(cobalt_picker_join(out, sizeof(out), cobalt_picker_row_dir(&c, 1),
                            c.picker_names[1]));
   CHECK(strcmp(out, want) == 0);

   /* With no camera folder the picker lists only the app's images. */
   cobalt_compose_open_picker(&c, app, NULL);
   CHECK(c.picker_count == 1 && c.picker_src[0] == COBALT_PICKER_SRC_APP);
   CHECK(c.picker_dirs[COBALT_PICKER_SRC_CAMERA][0] == '\0');
}

static void
test_bookmarks(void)
{
   static cobalt_feed feed;
   char uri_a[COBALT_POST_URI_MAX] = "at://did:plc:abc/app.bsky.feed.post/a";
#ifdef COBALT_HAS_WOLFRAM
   char uri_b[COBALT_POST_URI_MAX] = "at://did:plc:abc/app.bsky.feed.post/b";
#endif

   begin("bookmark state and bookmark-page ordering");

   seed_feed(&feed, uri_a, 1, 0);
   CHECK(!feed.posts[0].bookmarked);
   CHECK(cobalt_feed_apply_bookmark(&feed, uri_a, true));
   CHECK(feed.posts[0].bookmarked);
   CHECK(cobalt_feed_apply_bookmark(&feed, uri_a, false));
   CHECK(!feed.posts[0].bookmarked);
   CHECK(!cobalt_feed_apply_bookmark(&feed, "at://missing", true));
   CHECK(!cobalt_feed_apply_bookmark(NULL, uri_a, true));

   static cobalt_thread thread;
   memset(&thread, 0, sizeof(thread));
   thread.count = 1;
   snprintf(thread.posts[0].uri, sizeof(thread.posts[0].uri), "%s", uri_a);
   CHECK(cobalt_thread_apply_bookmark(&thread, uri_a, true));
   CHECK(thread.posts[0].bookmarked);

#ifdef COBALT_HAS_WOLFRAM
   {
      wf_bookmark_list marks;
      wf_bookmark items[2];
      wf_agent_post_list posts;
      wf_agent_post_view views[2];
      char handle_a[] = "a.test";
      char handle_b[] = "b.test";
      char cursor[] = "next-page";

      memset(&marks, 0, sizeof(marks));
      memset(items, 0, sizeof(items));
      memset(&posts, 0, sizeof(posts));
      memset(views, 0, sizeof(views));
      items[0].uri = uri_b;
      items[1].uri = uri_a;
      marks.items = items;
      marks.count = 2;
      marks.cursor = cursor;

      /* getPosts returns views in its own order; the bookmark order is what
       * the list must show. */
      views[0].uri = uri_a;
      views[0].author.handle = handle_a;
      views[1].uri = uri_b;
      views[1].author.handle = handle_b;
      posts.posts = views;
      posts.post_count = 2;

      memset(&feed, 0, sizeof(feed));
      CHECK(cobalt_feed_append_bookmarks_from_wolfram(&feed, &marks, &posts, 0) == 2);
      CHECK(feed.count == 2);
      CHECK_STR(feed.posts[0].uri, uri_b);
      CHECK_STR(feed.posts[1].uri, uri_a);
      CHECK(feed.posts[0].bookmarked && feed.posts[1].bookmarked);
      CHECK_STR(feed.cursor, "next-page");
      CHECK(feed.has_more);

      /* A bookmark whose record is gone has no post view and is skipped, but
       * the page cursor still advances past it. */
      posts.post_count = 1;
      memset(&feed, 0, sizeof(feed));
      CHECK(cobalt_feed_append_bookmarks_from_wolfram(&feed, &marks, &posts, 0) == 1);
      CHECK_STR(feed.posts[0].uri, uri_a);
      CHECK(feed.has_more);

      marks.cursor = NULL;
      memset(&feed, 0, sizeof(feed));
      CHECK(cobalt_feed_append_bookmarks_from_wolfram(&feed, &marks, &posts, 0) == 1);
      CHECK(!feed.has_more);
      CHECK_STR(feed.cursor, "");
   }
#endif
}

static void
test_delete_post_helpers(void)
{
   begin("own-post detection and local removal");

   CHECK(cobalt_post_uri_is_by("at://did:plc:abc/app.bsky.feed.post/1",
                               "did:plc:abc"));
   /* A DID that merely starts the same way is someone else. */
   CHECK(!cobalt_post_uri_is_by("at://did:plc:abcd/app.bsky.feed.post/1",
                                "did:plc:abc"));
   CHECK(!cobalt_post_uri_is_by("at://did:plc:abc/app.bsky.feed.post/1", ""));
   CHECK(!cobalt_post_uri_is_by("at://did:plc:abc/app.bsky.feed.post/1", NULL));
   CHECK(!cobalt_post_uri_is_by(NULL, "did:plc:abc"));
   CHECK(!cobalt_post_uri_is_by("https://did:plc:abc/x", "did:plc:abc"));

   static cobalt_feed feed;
   memset(&feed, 0, sizeof(feed));
   snprintf(feed.posts[0].uri, sizeof(feed.posts[0].uri), "at://a/p/1");
   snprintf(feed.posts[1].uri, sizeof(feed.posts[1].uri), "at://a/p/2");
   snprintf(feed.posts[2].uri, sizeof(feed.posts[2].uri), "at://a/p/1");
   snprintf(feed.posts[3].uri, sizeof(feed.posts[3].uri), "at://a/p/3");
   feed.count = 4;

   /* The same post as an original and as a repost leaves both places. */
   CHECK(cobalt_feed_remove_post(&feed, "at://a/p/1") == 2);
   CHECK(feed.count == 2);
   CHECK(strcmp(feed.posts[0].uri, "at://a/p/2") == 0);
   CHECK(strcmp(feed.posts[1].uri, "at://a/p/3") == 0);
   CHECK(cobalt_feed_remove_post(&feed, "at://a/p/9") == 0);
   CHECK(cobalt_feed_remove_post(&feed, "") == 0);
   CHECK(cobalt_feed_remove_post(NULL, "at://a/p/2") == 0);

   /* Not signed in, or someone else's post: nothing is submitted. */
   CHECK(!cobalt_session_begin_delete_post(NULL));
   CHECK(!cobalt_session_begin_delete_post("at://did:plc:other/p/1"));
}

/* --- the async request handshake --- */

/* A loopback listener that accepts connections but never answers, so a login
 * against it stays in flight until the listener is closed. That makes the
 * "refused while busy" check deterministic, instead of racing a host job that
 * can finish before the second request is made. Returns -1 on failure. */
static int
hold_listener(int *port_out)
{
   struct sockaddr_in addr;
   socklen_t len = sizeof(addr);
   int fd = socket(AF_INET, SOCK_STREAM, 0);

   if (fd < 0) {
      return -1;
   }
   memset(&addr, 0, sizeof(addr));
   addr.sin_family = AF_INET;
   addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
   addr.sin_port = 0;
   if (bind(fd, (struct sockaddr *) &addr, sizeof(addr)) != 0 || listen(fd, 4) != 0 ||
       getsockname(fd, (struct sockaddr *) &addr, &len) != 0) {
      close(fd);
      return -1;
   }
   *port_out = ntohs(addr.sin_port);
   return fd;
}

/*
 * Exercises the worker thread end to end. Without Wolfram every job fails with
 * a fixed message, which is uninteresting in itself — the point is that a
 * request is accepted, runs off the calling thread, and comes back through
 * cobalt_session_poll exactly once. That handshake is the part that would
 * otherwise only ever be exercised on the console.
 */
static void
test_session_request_handshake(void)
{
   begin("async request handshake");

   cobalt_session_init();

   /* If this ever fails on a host the fallback path is being tested instead of
    * the threaded one, and the rest of this test means much less. */
   CHECK(cobalt_session_threaded());

   CHECK(cobalt_session_state() == COBALT_AUTH_SIGNED_OUT);
   CHECK(!cobalt_session_busy());

   cobalt_job_result result;
   CHECK(!cobalt_session_poll(&result));

   /* A request with nothing to send is refused before it reaches the worker. */
   CHECK(!cobalt_session_begin_login("bsky.social", "", "app-pass"));
   CHECK(!cobalt_session_begin_login("bsky.social", "someone.test", ""));

   /* A second request while one is in flight must be refused rather than
    * queued behind it or, worse, racing it onto the same wf_session. The first
    * login goes to a listener that never answers, so it is still in flight when
    * the second is made. */
   int port = 0;
   int listener = hold_listener(&port);
   CHECK(listener >= 0);
   char held[64];
   snprintf(held, sizeof held, "http://127.0.0.1:%d", port);
   CHECK(cobalt_session_begin_login(held, "someone.test", "app-pass"));
   CHECK(cobalt_session_busy());
   CHECK(!cobalt_session_begin_login(held, "other.test", "pass"));
   /* Closing the listener resets the held connection, so the job fails fast. */
   if (listener >= 0) {
      close(listener);
   }

   bool completed = false;
   for (int i = 0; i < 500 && !completed; i++) {
      completed = cobalt_session_poll(&result);
      if (!completed) {
         SDL_Delay(10);
      }
   }

   CHECK(completed);
   if (completed) {
      CHECK(result.kind == COBALT_JOB_LOGIN);
      /* No Wolfram in a host build, so this is the expected outcome; what is
       * being checked is that a reason came back at all. */
      CHECK(!result.ok);
      CHECK(result.message[0] != '\0');
   }

   /* The result is delivered once and only once. */
   CHECK(!cobalt_session_poll(&result));

   /* A failed sign-in must leave the user signed out, not in limbo. */
   CHECK(cobalt_session_state() == COBALT_AUTH_SIGNED_OUT);
   CHECK(!cobalt_session_busy());

   cobalt_session_shutdown();
}

/* --- sign-in screen validation --- */

static void
test_signin_validation(void)
{
   begin("sign-in refuses to submit an incomplete form");

   cobalt_session_init();

   cobalt_signin form;
   cobalt_signin_init(&form);

   /* Focus starts on the identifier rather than the prefilled server field. */
   CHECK(form.focus == 1);
   CHECK(form.editing == -1);

   /* Submitting with nothing filled in must not fire a request; it should say
    * what is missing and move the focus there. */
   form.focus = COBALT_SIGNIN_ROWS - 1;
   cobalt_input confirm = tap(COBALT_BTN_CONFIRM);
   CHECK(cobalt_signin_update(&form, &confirm) == COBALT_SIGNIN_STAY);
   CHECK(form.status[0] != '\0');
   CHECK(form.status_is_error);
   CHECK(form.focus == 1);

   /* Identifier but no password: this now selects browser OAuth. */
   snprintf(form.identifier, sizeof(form.identifier), "someone.bsky.social");
   form.focus = COBALT_SIGNIN_ROWS - 1;
   CHECK(cobalt_signin_update(&form, &confirm) == COBALT_SIGNIN_SUBMIT);

   /* Supplying an app password still selects the legacy direct-login path. */
   snprintf(form.password, sizeof(form.password), "abcd-efgh-ijkl-mnop");
   form.focus = COBALT_SIGNIN_ROWS - 1;
   CHECK(cobalt_signin_update(&form, &confirm) == COBALT_SIGNIN_SUBMIT);

   /* Signing out of the screen wipes the password rather than leaving it in
    * the app's allocation. */
   cobalt_signin_clear_password(&form);
   CHECK(form.password[0] == '\0');

   cobalt_session_shutdown();
}

static void
test_signin_show_password_toggle(void)
{
   begin("sign-in shows the app password only when the toggle is on");

   cobalt_session_init();

   cobalt_signin form;
   cobalt_signin_init(&form);

   /* Off by default: the password stays masked on the form. */
   CHECK(!form.show_password);

   /* The toggle is the row above Sign in, and pressing it flips the flag. */
   form.focus = COBALT_SIGNIN_ROWS - 2;
   cobalt_input press = tap(COBALT_BTN_CONFIRM);
   CHECK(cobalt_signin_update(&form, &press) == COBALT_SIGNIN_STAY);
   CHECK(form.show_password);
   CHECK(form.editing == -1);

   press = tap(COBALT_BTN_CONFIRM);
   CHECK(cobalt_signin_update(&form, &press) == COBALT_SIGNIN_STAY);
   CHECK(!form.show_password);

   /* Leaving the screen hides it again, so the next visit starts masked. */
   press = tap(COBALT_BTN_CONFIRM);
   cobalt_signin_update(&form, &press);
   CHECK(form.show_password);
   cobalt_signin_clear_password(&form);
   CHECK(!form.show_password);

   cobalt_session_shutdown();
}

/* --- image scaling --- */

static void
test_image_fit_geometry(void)
{
   begin("image scaling crops and sizes correctly");

   SDL_Rect src;
   int w = 0, h = 0;

   /* Landscape, contained: the longest edge becomes the limit and the aspect
    * ratio is preserved. 1000x500 to 64 is 64x32. */
   cobalt_image_fit_rects(COBALT_IMAGE_FIT_CONTAIN, 64, 1000, 500, &src, &w, &h);
   CHECK(src.x == 0 && src.y == 0 && src.w == 1000 && src.h == 500);
   CHECK(w == 64 && h == 32);

   /* Portrait: the limit applies to the height instead. */
   cobalt_image_fit_rects(COBALT_IMAGE_FIT_CONTAIN, 64, 500, 1000, &src, &w, &h);
   CHECK(w == 32 && h == 64);

   /* Rounding, not truncation. 3:2 at 100 is 100x66.67; truncating gives 66,
    * which is a whole pixel of distortion at this size. */
   cobalt_image_fit_rects(COBALT_IMAGE_FIT_CONTAIN, 100, 300, 200, &src, &w, &h);
   CHECK(w == 100 && h == 67);

   /* Never upscale: a 16x16 icon asked for at 64 stays 16x16. Stretching it
    * would cost four times the texture memory for a blurrier result. */
   cobalt_image_fit_rects(COBALT_IMAGE_FIT_CONTAIN, 64, 16, 16, &src, &w, &h);
   CHECK(w == 16 && h == 16);

   /* Circle: centre-crop to a square first. A 200x100 banner used as an avatar
    * should take the middle 100x100, not the left edge. */
   cobalt_image_fit_rects(COBALT_IMAGE_FIT_CIRCLE, 64, 200, 100, &src, &w, &h);
   CHECK(src.x == 50 && src.y == 0 && src.w == 100 && src.h == 100);
   CHECK(w == 64 && h == 64);

   /* Circle, already square and already small: untouched. */
   cobalt_image_fit_rects(COBALT_IMAGE_FIT_CIRCLE, 64, 48, 48, &src, &w, &h);
   CHECK(src.x == 0 && src.y == 0 && src.w == 48 && src.h == 48);
   CHECK(w == 48 && h == 48);

   /* Degenerate input reports nothing rather than a negative rect. */
   cobalt_image_fit_rects(COBALT_IMAGE_FIT_CONTAIN, 64, 0, 0, &src, &w, &h);
   CHECK(w == 0 && h == 0);
}

/* Fill an ARGB8888 surface via a callback, so the tests below can describe a
 * pattern rather than repeat the pitch arithmetic. */
static SDL_Surface *
make_surface(int w, int h, uint32_t (*pixel)(int x, int y))
{
   SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32,
                                                   SDL_PIXELFORMAT_ARGB8888);
   if (!s) {
      return NULL;
   }
   for (int y = 0; y < h; y++) {
      uint32_t *row = (uint32_t *) ((uint8_t *) s->pixels + (size_t) y * (size_t) s->pitch);
      for (int x = 0; x < w; x++) {
         row[x] = pixel(x, y);
      }
   }
   return s;
}

static uint32_t
quadrant_pattern(int x, int y)
{
   /* A 4x4 split into four 2x2 blocks of one colour each, so a halving scale
    * has an answer that can be written down: each output pixel is exactly one
    * block's colour. */
   const uint32_t left = (x < 2) ? 0x00u : 0xFFu;
   const uint32_t top = (y < 2) ? 0x00u : 0xFFu;
   return 0xFF000000u | (left << 16) | (top << 8);
}

static uint32_t
opaque_white(int x, int y)
{
   (void) x;
   (void) y;
   return 0xFFFFFFFFu;
}

static uint32_t
pixel_at(SDL_Surface *s, int x, int y)
{
   return ((const uint32_t *) ((const uint8_t *) s->pixels +
                               (size_t) y * (size_t) s->pitch))[x];
}

static void
test_image_resample(void)
{
   begin("image resampling averages rather than samples");

   SDL_Surface *src = make_surface(4, 4, quadrant_pattern);
   CHECK(src != NULL);
   if (!src) {
      return;
   }

   /* 4x4 down to 2x2: each output pixel covers exactly one uniform block, so
    * the averaging must reproduce the colours exactly. Nearest-neighbour would
    * also pass this one — the point is that averaging does not *lose* to it. */
   SDL_Surface *half = cobalt_image_resample(src, 2, COBALT_IMAGE_FIT_CONTAIN);
   CHECK(half != NULL);
   if (half) {
      CHECK(half->w == 2 && half->h == 2);
      CHECK(pixel_at(half, 0, 0) == 0xFF000000u);
      CHECK(pixel_at(half, 1, 0) == 0xFFFF0000u);
      CHECK(pixel_at(half, 0, 1) == 0xFF00FF00u);
      CHECK(pixel_at(half, 1, 1) == 0xFFFFFF00u);
      SDL_FreeSurface(half);
   }

   /*
    * 4x4 down to 1x1: the whole image in one pixel. Nearest-neighbour returns
    * whichever corner it lands on — here 0xFF000000, black. Averaging returns
    * the mean, half red and half green. This is the check that would catch a
    * silent fall back to SDL_BlitScaled.
    */
   SDL_Surface *one = cobalt_image_resample(src, 1, COBALT_IMAGE_FIT_CONTAIN);
   CHECK(one != NULL);
   if (one) {
      CHECK(one->w == 1 && one->h == 1);
      const uint32_t p = pixel_at(one, 0, 0);
      CHECK(((p >> 24) & 0xFFu) == 0xFFu);
      CHECK(((p >> 16) & 0xFFu) == 0x80u); /* 2 of 4 columns red */
      CHECK(((p >> 8) & 0xFFu) == 0x80u);  /* 2 of 4 rows green */
      SDL_FreeSurface(one);
   }

   SDL_FreeSurface(src);

   /* A surface that is not ARGB8888 is refused rather than read as if it were:
    * the scaler indexes 32-bit words directly. */
   SDL_Surface *rgb24 =
      SDL_CreateRGBSurfaceWithFormat(0, 8, 8, 24, SDL_PIXELFORMAT_RGB24);
   if (rgb24) {
      CHECK(cobalt_image_resample(rgb24, 4, COBALT_IMAGE_FIT_CONTAIN) == NULL);
      SDL_FreeSurface(rgb24);
   }
}

static void
test_image_circle_mask(void)
{
   begin("circular fit clears the corners and keeps the middle");

   SDL_Surface *src = make_surface(64, 64, opaque_white);
   CHECK(src != NULL);
   if (!src) {
      return;
   }

   SDL_Surface *out = cobalt_image_resample(src, 32, COBALT_IMAGE_FIT_CIRCLE);
   SDL_FreeSurface(src);
   CHECK(out != NULL);
   if (!out) {
      return;
   }

   CHECK(out->w == 32 && out->h == 32);

   /* Corners fall outside the inscribed circle and must be fully transparent,
    * or the avatar draws as a square with rounded shading. */
   CHECK(((pixel_at(out, 0, 0) >> 24) & 0xFFu) == 0);
   CHECK(((pixel_at(out, 31, 0) >> 24) & 0xFFu) == 0);
   CHECK(((pixel_at(out, 0, 31) >> 24) & 0xFFu) == 0);
   CHECK(((pixel_at(out, 31, 31) >> 24) & 0xFFu) == 0);

   /* The centre is untouched, and the colour survives the premultiply round
    * trip rather than coming back a shade off. */
   CHECK(pixel_at(out, 16, 16) == 0xFFFFFFFFu);

   /* The rim is feathered, not binary. The inscribed circle touches the box at
    * the midpoint of each edge, so the outermost pixel of the widest row is
    * the one the boundary cuts through: it must come back partly transparent
    * rather than snapped to on or off. */
   const uint32_t right = (pixel_at(out, 31, 16) >> 24) & 0xFFu;
   const uint32_t left = (pixel_at(out, 0, 16) >> 24) & 0xFFu;
   CHECK(right > 0 && right < 0xFFu);
   CHECK(left == right); /* and symmetric, or the centre is off by a half-pixel */

   SDL_FreeSurface(out);
}

static void
test_postcard_contain_fit(void)
{
   begin("embed contain-fit sizes without cropping");

   int w = 0, h = 0;

   /* A wide box, a taller-than-wide source: the height axis is tighter, so
    * the image comes back pillarboxed rather than spilling past the box's
    * height into the next line. */
   cobalt_postcard_contain_fit(400, 100, 200, 400, &w, &h);
   CHECK(h == 100);
   CHECK(w == 50); /* 400 * (200/400) */

   /* A tall box, a wider-than-tall source: the width axis is tighter. */
   cobalt_postcard_contain_fit(100, 400, 400, 200, &w, &h);
   CHECK(w == 100);
   CHECK(h == 50);

   /* A source that already matches the box's aspect ratio fills it exactly
    * on both axes, not just the tighter one. */
   cobalt_postcard_contain_fit(200, 100, 400, 200, &w, &h);
   CHECK(w == 200);
   CHECK(h == 100);

   /* An unknown source size (still loading, no aspect data) fills the box —
    * the caller draws the flat placeholder frame at full size until then. */
   cobalt_postcard_contain_fit(200, 100, 0, 0, &w, &h);
   CHECK(w == 200 && h == 100);

   /* A degenerate box produces no rectangle to draw, not a division fault. */
   cobalt_postcard_contain_fit(0, 100, 200, 200, &w, &h);
   CHECK(w == 0 && h == 0);
}

/* --- image viewer --- */

static void
test_imageview(void)
{
   begin("image viewer opens, cycles and closes");

   cobalt_imageview view;
   memset(&view, 0, sizeof(view));

   /* A post with no pictures is a no-op rather than an empty viewer. */
   cobalt_post bare;
   memset(&bare, 0, sizeof(bare));
   cobalt_imageview_open(&view, &bare);
   CHECK(!view.open);

   cobalt_post post;
   memset(&post, 0, sizeof(post));
   post.image_count = 3;
   for (int i = 0; i < 3; i++) {
      snprintf(post.images[i].thumb, sizeof(post.images[i].thumb),
               "https://cdn.example/%d.jpg", i);
      post.images[i].aspect_w = 4;
      post.images[i].aspect_h = 3;
   }
   snprintf(post.images[1].alt, sizeof(post.images[1].alt), "A description.");

   cobalt_imageview_open(&view, &post);
   CHECK(view.open);
   CHECK(view.image_count == 3);
   CHECK(view.index == 0);

   /* The viewer holds copies: rewriting the post afterwards cannot change
    * what the person is looking at. */
   snprintf(post.images[0].thumb, sizeof(post.images[0].thumb), "changed");
   CHECK_STR(view.images[0].thumb, "https://cdn.example/0.jpg");

   /* Empty input does nothing but still consumes the frame: the screen
    * underneath must not act on presses the viewer already saw. */
   cobalt_input in;
   memset(&in, 0, sizeof(in));
   CHECK(cobalt_imageview_update(&view, &in));
   CHECK(view.open);

   /* Left and right cycle through the pictures, wrapping at both ends. */
   view = (cobalt_imageview){0};
   cobalt_imageview_open(&view, &post);
   in = tap(COBALT_BTN_RIGHT);
   CHECK(cobalt_imageview_update(&view, &in));
   CHECK(view.index == 1);
   in = tap(COBALT_BTN_RIGHT);
   cobalt_imageview_update(&view, &in);
   CHECK(view.index == 2);
   in = tap(COBALT_BTN_RIGHT);
   cobalt_imageview_update(&view, &in);
   CHECK(view.index == 0); /* wrapped */
   in = tap(COBALT_BTN_LEFT);
   cobalt_imageview_update(&view, &in);
   CHECK(view.index == 2); /* wrapped back */

   /* B closes, and the frame is consumed either way. */
   in = tap(COBALT_BTN_BACK);
   CHECK(cobalt_imageview_update(&view, &in));
   CHECK(!view.open);
   CHECK(view.image_count == 0);

   /* A single-image post does not cycle on Left/Right — there is nothing
    * to cycle to, and the hints already say so. */
   cobalt_post one;
   memset(&one, 0, sizeof(one));
   one.image_count = 1;
   snprintf(one.images[0].thumb, sizeof(one.images[0].thumb), "https://x/y.jpg");
   cobalt_imageview_open(&view, &one);
   in = tap(COBALT_BTN_RIGHT);
   cobalt_imageview_update(&view, &in);
   CHECK(view.index == 0);
   cobalt_imageview_close(&view);
   CHECK(!view.open);
}

/* --- sticks and touch --- */

static void
axis_event(cobalt_input *in, SDL_GameControllerAxis axis, int value)
{
   SDL_Event e;
   memset(&e, 0, sizeof(e));
   e.type = SDL_CONTROLLERAXISMOTION;
   e.caxis.axis = (Uint8) axis;
   e.caxis.value = (Sint16) value;
   cobalt_input_handle_event(in, &e);
}

static void
finger_event(cobalt_input *in, Uint32 type, float x, float y)
{
   SDL_Event e;
   memset(&e, 0, sizeof(e));
   e.type = type;
   e.tfinger.x = x;
   e.tfinger.y = y;
   cobalt_input_handle_event(in, &e);
}

static void
test_touch_drag_scrolls_a_list(void)
{
   begin("a touch drag scrolls a list by rows; a tap is still a tap");
   cobalt_input in;
   SDL_Rect hit[3] = { {0, 0, 100, 100}, {0, 100, 100, 100}, {0, 200, 100, 100} };
   int selected = 0;
   const float px = 1.0f / (float) COBALT_DRC_HEIGHT;

   cobalt_input_init(&in);

   /* A tap: no drag, a release inside the rect is a tap, the list does not move. */
   finger_event(&in, SDL_FINGERDOWN, 0.1f, 50.0f * px);
   cobalt_input_drag_list(&in, &selected, 10, hit, 3);
   CHECK(selected == 0);
   finger_event(&in, SDL_FINGERUP, 0.1f, 50.0f * px);
   CHECK(in.touch_ended && !in.touch_dragged);
   CHECK(cobalt_input_tapped(&in, &hit[0]));

   /* Dragging up by two rows' height (100 px each) moves forward two, and the
    * release is not a tap even though it ends inside a row. */
   cobalt_input_begin_frame(&in, 0);
   finger_event(&in, SDL_FINGERDOWN, 0.1f, 250.0f * px);
   finger_event(&in, SDL_FINGERMOTION, 0.1f, 150.0f * px);
   cobalt_input_drag_list(&in, &selected, 10, hit, 3);
   CHECK(selected == 1);
   finger_event(&in, SDL_FINGERMOTION, 0.1f, 50.0f * px);
   cobalt_input_drag_list(&in, &selected, 10, hit, 3);
   CHECK(selected == 2);
   finger_event(&in, SDL_FINGERUP, 0.1f, 50.0f * px);
   CHECK(in.touch_ended && in.touch_dragged);
   CHECK(!cobalt_input_tapped(&in, &hit[0]));

   /* Dragging down goes back, never past the first row; a long drag up stops at
    * the last row; with no touch or no rows nothing moves. */
   cobalt_input_begin_frame(&in, 0);
   CHECK(!in.touch_dragged);
   cobalt_input_drag_list(&in, &selected, 10, hit, 3);
   CHECK(selected == 2);
   finger_event(&in, SDL_FINGERDOWN, 0.1f, 50.0f * px);
   finger_event(&in, SDL_FINGERMOTION, 0.1f, 470.0f * px);
   cobalt_input_drag_list(&in, &selected, 10, NULL, 0);
   CHECK(selected == 0);
   finger_event(&in, SDL_FINGERMOTION, 0.1f, 0.0f);
   cobalt_input_drag_list(&in, &selected, 3, hit, 3);
   CHECK(selected >= 0 && selected <= 2);
   finger_event(&in, SDL_FINGERUP, 0.1f, 0.0f);
}

static void
button_event(cobalt_input *in, Uint8 button, Uint32 type)
{
   SDL_Event e;
   memset(&e, 0, sizeof(e));
   e.type = type;
   e.cbutton.button = button;
   cobalt_input_handle_event(in, &e);
}

static void
test_refresh_rewinds_detail(void)
{
   begin("a refresh rewinds the timeline and starts its detail column at the top");
   cobalt_timeline view;
   cobalt_timeline_init(&view);
   view.detail_scroll = 2;
   view.detail_max = 4;
   cobalt_timeline_rewind(&view);
   CHECK(view.detail_scroll == 0);
   CHECK(view.nav.selected == 0);
}

static void
test_shoulder_buttons(void)
{
   begin("L and R press their own buttons, and no face button or stick");
   cobalt_input in;
   cobalt_input_init(&in);

   button_event(&in, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, SDL_CONTROLLERBUTTONDOWN);
   CHECK(cobalt_input_pressed(&in, COBALT_BTN_SHOULDER_R));
   CHECK(!cobalt_input_pressed(&in, COBALT_BTN_SHOULDER_L));
   CHECK(!cobalt_input_pressed(&in, COBALT_BTN_DOWN));
   CHECK(!cobalt_input_pressed(&in, COBALT_BTN_ALT_X));
   button_event(&in, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, SDL_CONTROLLERBUTTONUP);

   cobalt_input_begin_frame(&in, 0);
   button_event(&in, SDL_CONTROLLER_BUTTON_LEFTSHOULDER, SDL_CONTROLLERBUTTONDOWN);
   CHECK(cobalt_input_pressed(&in, COBALT_BTN_SHOULDER_L));
   CHECK(!cobalt_input_pressed(&in, COBALT_BTN_SHOULDER_R));
   CHECK(!cobalt_input_pressed(&in, COBALT_BTN_UP));
   button_event(&in, SDL_CONTROLLER_BUTTON_LEFTSHOULDER, SDL_CONTROLLERBUTTONUP);
}

static void
test_both_sticks_navigate(void)
{
   begin("both sticks act as a D-pad");
   cobalt_input in;
   cobalt_input_init(&in);

   axis_event(&in, SDL_CONTROLLER_AXIS_RIGHTY, 30000);
   CHECK(cobalt_input_pressed(&in, COBALT_BTN_DOWN));
   axis_event(&in, SDL_CONTROLLER_AXIS_RIGHTX, -30000);
   CHECK(cobalt_input_pressed(&in, COBALT_BTN_LEFT));

   /* Both sticks hold DOWN; centring one must not release it. */
   axis_event(&in, SDL_CONTROLLER_AXIS_LEFTY, 30000);
   axis_event(&in, SDL_CONTROLLER_AXIS_RIGHTY, 0);
   CHECK(cobalt_input_held(&in, COBALT_BTN_DOWN));
   axis_event(&in, SDL_CONTROLLER_AXIS_LEFTY, 0);
   CHECK(!cobalt_input_held(&in, COBALT_BTN_DOWN));

   axis_event(&in, SDL_CONTROLLER_AXIS_RIGHTX, 0);
   CHECK(!cobalt_input_held(&in, COBALT_BTN_LEFT));

   /* Inside the deadzone is nothing. */
   axis_event(&in, SDL_CONTROLLER_AXIS_RIGHTY, 5000);
   CHECK(!cobalt_input_held(&in, COBALT_BTN_DOWN));
}

static void
touch_release_at(cobalt_input *in, int x, int y)
{
   memset(in, 0, sizeof(*in));
   in->touch_x = x;
   in->touch_y = y;
   in->touch_ended = true;
}

static void
test_popup_touch(void)
{
   begin("popup rows take taps, outside closes");
   cobalt_popup p;
   memset(&p, 0, sizeof(p));
   cobalt_popup_open(&p, "More");
   cobalt_popup_add(&p, COBALT_POPUP_PROFILE, "Profile", "");
   cobalt_popup_add(&p, COBALT_POPUP_LINK, "Link", "");
   p.panel = (SDL_Rect){ 100, 100, 300, 200 };
   p.hit[0] = (SDL_Rect){ 100, 120, 300, 40 };
   p.hit[1] = (SDL_Rect){ 100, 160, 300, 40 };
   p.hit_valid = true;

   cobalt_input in;
   touch_release_at(&in, 150, 180);
   CHECK(cobalt_popup_update(&p, &in) == 1);
   CHECK(p.selected == 1);
   CHECK(p.open);

   touch_release_at(&in, 150, 130);
   CHECK(cobalt_popup_update(&p, &in) == 0);

   /* Inside the panel but on no row: ignored, stays open. */
   touch_release_at(&in, 150, 290);
   CHECK(cobalt_popup_update(&p, &in) == -1);
   CHECK(p.open);

   touch_release_at(&in, 10, 10);
   CHECK(cobalt_popup_update(&p, &in) == -2);
   CHECK(!p.open);
}

static void
test_listnav(void)
{
   begin("list navigation shared by the scrolling screens");

   static cobalt_listnav nav;
   cobalt_listnav_init(&nav);
   CHECK(nav.selected == 0 && nav.scroll == 0 && nav.last_visible == -1);
   CHECK(!nav.hit_valid && nav.hit_count == 0);

   /* The D-pad moves one row and stops at both ends. */
   cobalt_input in = tap(COBALT_BTN_DOWN);
   CHECK(cobalt_listnav_move(&nav, &in, 3) == -1);
   CHECK(nav.selected == 1);
   cobalt_listnav_move(&nav, &in, 3);
   cobalt_listnav_move(&nav, &in, 3);
   CHECK(nav.selected == 2);
   in = tap(COBALT_BTN_UP);
   cobalt_listnav_move(&nav, &in, 3);
   CHECK(nav.selected == 1);

   /* A shrunken list pulls the selection back in; an empty one is left alone. */
   nav.selected = 9;
   cobalt_listnav_move(&nav, &in, 2);
   CHECK(nav.selected <= 1);
   nav.selected = 5;
   CHECK(cobalt_listnav_move(&nav, &in, 0) == -1);
   CHECK(nav.selected == 5);
   CHECK(cobalt_listnav_move(NULL, &in, 3) == -1);

   /* A frame's rows are recorded, and a tap on one selects it and reports it. */
   cobalt_listnav_init(&nav);
   const SDL_Rect a = { 0, 0, 100, 40 };
   const SDL_Rect b = { 0, 50, 100, 40 };
   cobalt_listnav_draw_begin(&nav, true);
   cobalt_listnav_draw_add(&nav, true, &a, 4);
   cobalt_listnav_draw_add(&nav, true, &b, 5);
   cobalt_listnav_draw_end(&nav, true, 5);
   CHECK(nav.hit_valid && nav.hit_count == 2 && nav.last_visible == 5);
   touch_release_at(&in, 10, 60);
   CHECK(cobalt_listnav_move(&nav, &in, 10) == 5);
   CHECK(nav.selected == 5);

   /* The TV frame never touches the hit rectangles. */
   cobalt_listnav_draw_begin(&nav, false);
   cobalt_listnav_draw_add(&nav, false, &a, 0);
   CHECK(nav.hit_count == 2);

   /* Following: back is exact, forward uses what the last frame fitted. */
   nav.selected = 8;
   nav.scroll = 4;
   nav.last_visible = 6;
   cobalt_listnav_follow(&nav);
   CHECK(nav.scroll == 6);
   nav.selected = 2;
   cobalt_listnav_follow(&nav);
   CHECK(nav.scroll == 2);
   nav.selected = 20;
   nav.last_visible = -1;
   nav.scroll = 3;
   cobalt_listnav_follow(&nav);
   CHECK(nav.scroll == 3);   /* nothing fitted yet, so nothing to scroll by */

   /* An empty list publishes "nothing visible", and rewind goes to the top. */
   cobalt_listnav_draw_empty(&nav, true);
   CHECK(nav.last_visible == -1);
   nav.selected = 7;
   nav.scroll = 3;
   cobalt_listnav_rewind(&nav);
   CHECK(nav.selected == 0 && nav.scroll == 0 && nav.last_visible == -1);
}

/* Saved drafts: the list, the file, and the conversion to and from the compose
 * screen. Nothing here can publish. */
static void
test_drafts(void)
{
   static cobalt_drafts list, back;
   static cobalt_draft d;
   static char buf[COBALT_DRAFTS_FILE_MAX];
   const char *path = "drafts-test.dat";

   begin("saved drafts round-trip and never enter the queue");
   cobalt_drafts_init(&list);
   CHECK(!cobalt_drafts_add(&list, NULL));
   memset(&d, 0, sizeof(d));
   CHECK(!cobalt_draft_valid(&d));
   CHECK(!cobalt_drafts_add(&list, &d));

   snprintf(d.text, sizeof(d.text), "line one\nline two\twith a tab \\ slash");
   d.saved_at = 100;
   d.kind = COBALT_DRAFT_POST;
   CHECK(cobalt_draft_valid(&d));
   CHECK(cobalt_drafts_add(&list, &d));

   memset(&d, 0, sizeof(d));
   snprintf(d.text, sizeof(d.text), "reply");
   d.saved_at = 200;
   d.kind = COBALT_DRAFT_REPLY;
   snprintf(d.parent_uri, sizeof(d.parent_uri), "at://a/p/1");
   snprintf(d.parent_cid, sizeof(d.parent_cid), "cid1");
   snprintf(d.root_uri, sizeof(d.root_uri), "at://a/p/root");
   snprintf(d.root_cid, sizeof(d.root_cid), "rootcid");
   snprintf(d.reply_to, sizeof(d.reply_to), "alice.test");
   CHECK(cobalt_drafts_add(&list, &d));
   CHECK(list.count == 2);
   CHECK(cobalt_drafts_get(&list, 1)->saved_at == 200);
   CHECK(cobalt_drafts_get(&list, 2) == NULL);

   CHECK(cobalt_drafts_encode(&list, buf, sizeof(buf)));
   CHECK(cobalt_drafts_decode(buf, strlen(buf), &back));
   CHECK(back.count == 2);
   CHECK(strcmp(back.items[0].text, list.items[0].text) == 0);
   CHECK(strcmp(back.items[1].reply_to, "alice.test") == 0);
   CHECK(!cobalt_drafts_decode(buf, strlen(buf) - 4, &back));
   CHECK(back.count == 0);
   CHECK(!cobalt_drafts_decode("cobalt-drafts 2\n", 15, &back));
   CHECK(back.count == 0);

   remove(path);
   cobalt_drafts_init(&back);
   CHECK(cobalt_drafts_load(path, &back));
   CHECK(back.count == 0);
   CHECK(cobalt_drafts_save(path, &list));
   CHECK(cobalt_drafts_load(path, &back));
   CHECK(back.count == 2);
   remove(path);
}

static void
test_compose_drafts(void)
{
   cobalt_compose c;
   cobalt_draft d, saved;

   begin("compose saves drafts with reply and quote context");
   cobalt_compose_init(&c);
   CHECK(!cobalt_compose_can_save_draft(&c));
   CHECK(!cobalt_compose_to_draft(&c, &d, 1));
   snprintf(c.text, sizeof(c.text), "hello");
   c.reply_gate = COBALT_REPLY_GATE_NOBODY;
   CHECK(cobalt_compose_can_save_draft(&c));
   CHECK(cobalt_compose_to_draft(&c, &d, 10));
   CHECK(d.kind == COBALT_DRAFT_POST);
   CHECK(d.saved_at == 10);
   CHECK(d.reply_gate == COBALT_REPLY_GATE_NOBODY);
   cobalt_drafts_init(&(cobalt_drafts) {0});
   cobalt_compose_restore_draft(&c, &d);
   CHECK(strcmp(c.text, "hello") == 0);
   CHECK(c.reply_gate == COBALT_REPLY_GATE_NOBODY);

   memset(&saved, 0, sizeof(saved));
   snprintf(saved.text, sizeof(saved.text), "reply text");
   saved.kind = COBALT_DRAFT_REPLY;
   snprintf(saved.parent_uri, sizeof(saved.parent_uri), "at://a/p/1");
   snprintf(saved.parent_cid, sizeof(saved.parent_cid), "cid1");
   snprintf(saved.root_uri, sizeof(saved.root_uri), "at://a/p/root");
   snprintf(saved.root_cid, sizeof(saved.root_cid), "rootcid");
   snprintf(saved.reply_to, sizeof(saved.reply_to), "alice.test");
   cobalt_compose_restore_draft(&c, &saved);
   CHECK(cobalt_compose_is_reply(&c));
   CHECK(strcmp(c.reply_to, "alice.test") == 0);
   CHECK(cobalt_compose_to_draft(&c, &d, 11));
   CHECK(d.kind == COBALT_DRAFT_REPLY);
   CHECK(strcmp(d.root_cid, "rootcid") == 0);

   memset(&saved, 0, sizeof(saved));
   snprintf(saved.text, sizeof(saved.text), "quote text");
   saved.kind = COBALT_DRAFT_QUOTE;
   snprintf(saved.quote_uri, sizeof(saved.quote_uri), "at://a/p/quote");
   snprintf(saved.quote_cid, sizeof(saved.quote_cid), "qcid");
   snprintf(saved.quote_handle, sizeof(saved.quote_handle), "bob.test");
   cobalt_compose_restore_draft(&c, &saved);
   CHECK(cobalt_compose_is_quote(&c));
   CHECK(strcmp(c.quote_handle, "bob.test") == 0);

   c.attach_path[0] = 'x';
   c.attach_path[1] = '\0';
   CHECK(!cobalt_compose_can_save_draft(&c));
   c.attach_path[0] = '\0';
   c.thread_count = 1;
   CHECK(!cobalt_compose_can_save_draft(&c));
}

/* The queue on the SD card: what is saved comes back exactly, and a damaged or
 * truncated file is refused rather than loaded half-way. */
static void
test_queue_store(void)
{
   begin("the queue file round-trips, and a damaged file is refused");
   static cobalt_post_queue q, back;
   static char buf[8192];
   const char *path = "queue-test.dat";

   cobalt_post_queue_init(&q);
   CHECK(cobalt_post_queue_add(&q, "line one\nline two\twith a tab \\ slash", 100));
   CHECK(cobalt_post_queue_add(&q, "plain", 200));

   CHECK(cobalt_queue_encode(&q, buf, sizeof(buf)));
   CHECK(cobalt_queue_decode(buf, strlen(buf), &back));
   CHECK(back.count == 2);
   CHECK(strcmp(back.items[0].text, q.items[0].text) == 0);
   CHECK(back.items[1].queued_at == 200);

   /* Cut short: no "end" line, so the whole file is refused and nothing loads. */
   CHECK(!cobalt_queue_decode(buf, strlen(buf) - 4, &back));
   CHECK(back.count == 0);
   CHECK(!cobalt_queue_decode("not a queue\n", 12, &back));
   CHECK(back.count == 0);

   /* Through the filesystem. A missing file is an empty queue, not an error. */
   remove(path);
   cobalt_post_queue_init(&back);
   CHECK(cobalt_queue_load(path, &back));
   CHECK(back.count == 0);
   CHECK(cobalt_queue_save(path, &q));
   CHECK(cobalt_queue_load(path, &back));
   CHECK(back.count == 2);
   CHECK(strcmp(back.items[1].text, "plain") == 0);
   remove(path);
}

static void
test_post_queue(void)
{
   begin("offline queue keeps order, refuses what it would cut, and sends only on request");
   static cobalt_post_queue q;
   static cobalt_queued_post got;
   cobalt_post_queue_init(&q);

   CHECK(cobalt_post_queue_get(&q, 0) == NULL);
   CHECK(!cobalt_post_queue_add(&q, "", 1));
   CHECK(!cobalt_post_queue_add(&q, NULL, 1));
   CHECK(q.count == 0);

   CHECK(cobalt_post_queue_add(&q, "first", 100));
   CHECK(cobalt_post_queue_add(&q, "second", 200));
   CHECK(cobalt_post_queue_add(&q, "third", 300));
   CHECK(q.count == 3);
   CHECK(strcmp(cobalt_post_queue_get(&q, 0)->text, "first") == 0);
   CHECK(cobalt_post_queue_get(&q, 2)->queued_at == 300);
   CHECK(cobalt_post_queue_get(&q, 3) == NULL);

   /* Discarding the middle one keeps the rest in order. */
   CHECK(cobalt_post_queue_discard(&q, 1));
   CHECK(q.count == 2);
   CHECK(strcmp(cobalt_post_queue_get(&q, 0)->text, "first") == 0);
   CHECK(strcmp(cobalt_post_queue_get(&q, 1)->text, "third") == 0);
   CHECK(!cobalt_post_queue_discard(&q, 5));

   /* Taking returns the post and removes it; only the person's own choice does
    * this, one post at a time. */
   CHECK(cobalt_post_queue_take(&q, 0, &got));
   CHECK(strcmp(got.text, "first") == 0);
   CHECK(q.count == 1);
   CHECK(strcmp(cobalt_post_queue_get(&q, 0)->text, "third") == 0);
   CHECK(!cobalt_post_queue_take(&q, 4, &got));

   /* Text that would have to be cut is refused, not shortened. */
   {
      char big[COBALT_POST_QUEUE_TEXT_MAX + 1];
      memset(big, 'a', sizeof big - 1);
      big[sizeof big - 1] = '\0';
      CHECK(!cobalt_post_queue_add(&q, big, 400));
      CHECK(q.count == 1);
   }

   /* Full at COBALT_POST_QUEUE_MAX: the next add is refused and nothing moves. */
   cobalt_post_queue_init(&q);
   for (unsigned i = 0; i < COBALT_POST_QUEUE_MAX; i++) {
      CHECK(cobalt_post_queue_add(&q, "p", (long long)i));
   }
   CHECK(!cobalt_post_queue_add(&q, "overflow", 999));
   CHECK(q.count == COBALT_POST_QUEUE_MAX);
   CHECK(cobalt_post_queue_get(&q, COBALT_POST_QUEUE_MAX - 1)->queued_at ==
         (long long)(COBALT_POST_QUEUE_MAX - 1));
}

/* Backing out of a list restores the cursor it was left on (#110). */
static void
test_listnav_restore(void)
{
   begin("a saved list position is restored, and out-of-range values are pulled in");
   static cobalt_listnav nav;
   cobalt_listnav_init(&nav);
   nav.selected = 9;
   nav.scroll = 6;
   nav.last_visible = 12;

   cobalt_listnav_restore(&nav, 5, 3);
   CHECK(nav.selected == 5 && nav.scroll == 3 && nav.last_visible == -1);

   cobalt_listnav_restore(&nav, 2, 4);
   CHECK(nav.selected == 2 && nav.scroll == 2);

   cobalt_listnav_restore(&nav, -3, -1);
   CHECK(nav.selected == 0 && nav.scroll == 0);

   cobalt_listnav_restore(NULL, 4, 4);
   CHECK(nav.selected == 0 && nav.scroll == 0);
}

static void
test_thread_root_selection(void)
{
   begin("a thread mute names the conversation root");
   cobalt_post post;
   memset(&post, 0, sizeof(post));
   snprintf(post.uri, sizeof(post.uri), "at://did:plc:me/app.bsky.feed.post/2");
   snprintf(post.root_uri, sizeof(post.root_uri),
            "at://did:plc:me/app.bsky.feed.post/1");

   CHECK(strcmp(cobalt_post_thread_root(&post),
                "at://did:plc:me/app.bsky.feed.post/1") == 0);
   post.root_uri[0] = '\0';
   CHECK(strcmp(cobalt_post_thread_root(&post), post.uri) == 0);
   CHECK(cobalt_post_thread_root(NULL)[0] == '\0');

   /* Nothing is muted before a session, and a root that is not an AT-URI is
    * refused without starting a job. */
   CHECK(!cobalt_session_thread_is_muted(post.uri));
   CHECK(!cobalt_session_thread_is_muted(NULL));
   CHECK(!cobalt_session_begin_thread_mute("not-a-uri", true));
   CHECK(!cobalt_session_begin_thread_mute(NULL, true));
}

static void
test_list_management(void)
{
   begin("list purposes and the list editor validate before a write");

   CHECK_STR(cobalt_list_purpose_label(COBALT_LIST_PURPOSE_CURATE), "Curation");
   CHECK_STR(cobalt_list_purpose_label(COBALT_LIST_PURPOSE_MODERATE), "Moderation");
   CHECK_STR(cobalt_list_purpose_next(COBALT_LIST_PURPOSE_CURATE),
             COBALT_LIST_PURPOSE_MODERATE);
   CHECK_STR(cobalt_list_purpose_next(COBALT_LIST_PURPOSE_MODERATE),
             COBALT_LIST_PURPOSE_CURATE);

   CHECK(cobalt_list_edit_valid("Friends", "People I know",
                                COBALT_LIST_PURPOSE_CURATE));
   CHECK(cobalt_list_edit_valid("Quiet", "", COBALT_LIST_PURPOSE_MODERATE));
   CHECK(!cobalt_list_edit_valid("", "", COBALT_LIST_PURPOSE_CURATE));
   CHECK(!cobalt_list_edit_valid(NULL, "", COBALT_LIST_PURPOSE_CURATE));
   CHECK(!cobalt_list_edit_valid("Friends", "", "app.bsky.graph.defs#other"));
}

static void
test_profile_edit_validation(void)
{
   begin("editing your profile checks the field limits");
   char name[COBALT_PROFILE_NAME_MAX + 2];
   char bio[COBALT_PROFILE_BIO_MAX + 2];

   CHECK(cobalt_profile_edit_valid("", ""));

   memset(name, 'a', sizeof(name));
   name[COBALT_PROFILE_NAME_MAX] = '\0';
   CHECK(cobalt_profile_edit_valid(name, ""));
   name[COBALT_PROFILE_NAME_MAX] = 'a';
   name[COBALT_PROFILE_NAME_MAX + 1] = '\0';
   CHECK(!cobalt_profile_edit_valid(name, ""));

   memset(bio, 'b', sizeof(bio));
   bio[COBALT_PROFILE_BIO_MAX - 1] = '\0';
   CHECK(cobalt_profile_edit_valid("", bio));
   bio[COBALT_PROFILE_BIO_MAX - 1] = 'b';
   bio[COBALT_PROFILE_BIO_MAX] = '\0';
   CHECK(!cobalt_profile_edit_valid("", bio));
   CHECK(!cobalt_profile_edit_valid(NULL, ""));

   cobalt_profile profile;
   cobalt_profile_edit edit;
   cobalt_input in;
   memset(&profile, 0, sizeof(profile));
   snprintf(profile.display_name, sizeof(profile.display_name), "Ewan");
   snprintf(profile.description, sizeof(profile.description), "Writes C.");
   cobalt_profile_edit_open(&edit, &profile);
   CHECK(strcmp(edit.display_name, "Ewan") == 0);
   CHECK(strcmp(edit.description, "Writes C.") == 0);
   CHECK(edit.field == 0);

   memset(&in, 0, sizeof(in));
   in.pressed[COBALT_BTN_DOWN] = true;
   CHECK(cobalt_profile_edit_update(&edit, &in) == COBALT_PROFILE_EDIT_STAY);
   CHECK(edit.field == 1);

   memset(&in, 0, sizeof(in));
   in.pressed[COBALT_BTN_BACK] = true;
   CHECK(cobalt_profile_edit_update(&edit, &in) == COBALT_PROFILE_EDIT_BACK);
}

static void
test_reports(void)
{
   begin("report reasons and subjects map to the service's fields");
   static cobalt_report r;
   int count = 0;
   const cobalt_report_reason *reasons = cobalt_report_reasons(&count);

   CHECK(count == 6);
   CHECK(reasons != NULL);
   for (int i = 0; i < count; i++) {
      CHECK(reasons[i].reason_type && reasons[i].label);
      CHECK(cobalt_report_reason_known(reasons[i].reason_type));
   }
   CHECK_STR(reasons[0].reason_type, "com.atproto.moderation.defs#reasonSpam");
   CHECK_STR(reasons[5].reason_type, "com.atproto.moderation.defs#reasonOther");
   CHECK(!cobalt_report_reason_known("com.atproto.moderation.defs#reasonBogus"));
   CHECK(!cobalt_report_reason_known(NULL));

   /* A post report sends its AT-URI and CID, and no DID. */
   CHECK(cobalt_report_post(&r, "at://did:plc:abc/app.bsky.feed.post/3k", "bafy123",
                            reasons[0].reason_type));
   CHECK(r.subject == COBALT_REPORT_POST);
   CHECK_STR(r.uri, "at://did:plc:abc/app.bsky.feed.post/3k");
   CHECK_STR(r.cid, "bafy123");
   CHECK_STR(r.did, "");
   CHECK(cobalt_report_valid(&r));

   /* An account report sends its DID, and neither post field. */
   CHECK(cobalt_report_account(&r, "did:plc:abc", reasons[2].reason_type));
   CHECK(r.subject == COBALT_REPORT_ACCOUNT);
   CHECK_STR(r.did, "did:plc:abc");
   CHECK_STR(r.uri, "");
   CHECK_STR(r.cid, "");
   CHECK(cobalt_report_valid(&r));

   /* The target can be held before a reason is chosen, but it is not valid
    * until one is. */
   CHECK(cobalt_report_post(&r, "at://did:plc:abc/app.bsky.feed.post/3k", "bafy123",
                            NULL));
   CHECK(!cobalt_report_valid(&r));
   CHECK(cobalt_report_post(&r, "at://did:plc:abc/app.bsky.feed.post/3k", "bafy123",
                            "com.atproto.moderation.defs#reasonBogus"));
   CHECK(!cobalt_report_valid(&r));

   /* Malformed targets are refused rather than sent as a half report. */
   CHECK(!cobalt_report_post(&r, "", "bafy123", reasons[0].reason_type));
   CHECK(!cobalt_report_post(&r, "https://example.com", "bafy123",
                             reasons[0].reason_type));
   CHECK(!cobalt_report_post(&r, "at://did:plc:abc/app.bsky.feed.post/3k", "",
                             reasons[0].reason_type));
   CHECK(!cobalt_report_account(&r, "alice.example.com", reasons[0].reason_type));
   CHECK(!cobalt_report_account(&r, "did:", reasons[0].reason_type));
}

static void
test_popup_link_qr(void)
{
   begin("a link's text page carries a QR code");
   static cobalt_popup p;

   cobalt_popup_show_text(&p, "Link", "https://example.com/a?b=1");
   CHECK(p.text_mode);
   CHECK(p.qr_size >= 21 && p.qr_size <= WF_QR_MAX_SIZE);
   /* The top-left finder pattern starts with a dark module and has a dark
    * border seven wide; a code with the wrong layout would not. */
   CHECK(p.qr[0] == 1 && p.qr[6] == 1 && p.qr[6 * p.qr_size] == 1);
   CHECK(p.qr[1 * p.qr_size + 1] == 0);

   cobalt_popup_show_text(&p, "Handle", "alice.example.com");
   CHECK(p.qr_size == 0);
   CHECK(!cobalt_popup_text_is_link(NULL));
   CHECK(cobalt_popup_text_is_link("http://x"));
}

/* Live updates (cobalt#299): the follow set, the commit filter and the queue. */
static void
test_live_follows(void)
{
   begin("live follows");
   cobalt_live_follows f;
   cobalt_live_follows_clear(&f);
   CHECK(cobalt_live_follows_add(&f, "did:plc:alice"));
   CHECK(!cobalt_live_follows_add(&f, "did:plc:alice")); /* duplicate */
   CHECK(!cobalt_live_follows_add(&f, ""));
   CHECK(!cobalt_live_follows_add(&f, NULL));
   CHECK(cobalt_live_follows_has(&f, "did:plc:alice"));
   CHECK(!cobalt_live_follows_has(&f, "did:plc:bob"));
   CHECK(f.count == 1 && f.left_out == 2);

   /* A DID too long for its slot is refused, never truncated into a match. */
   char long_did[COBALT_LIVE_DID_MAX + 8];
   memset(long_did, 'x', sizeof long_did - 1);
   long_did[sizeof long_did - 1] = '\0';
   CHECK(!cobalt_live_follows_add(&f, long_did));
   CHECK(!cobalt_live_follows_has(&f, long_did));

   /* Past the cap the rest are counted as left out, not silently lost. */
   char did[32];
   for (int i = 0; i < COBALT_LIVE_DIDS_MAX + 5; i++) {
      snprintf(did, sizeof did, "did:plc:user%d", i);
      cobalt_live_follows_add(&f, did);
   }
   CHECK(f.count == COBALT_LIVE_DIDS_MAX);
   /* Left out so far: the empty and NULL adds (2), the over-long DID (1), and
    * the loop's adds past the cap. The loop makes COBALT_LIVE_DIDS_MAX + 5
    * adds, and alice already holds one of the slots, so 99 succeed and the
    * other 6 are refused. */
   CHECK(f.left_out == 2 + 1 + 6);
   cobalt_live_follows_clear(&f);
   CHECK(f.count == 0 && f.left_out == 0);
}

static void
test_live_commit_filter(void)
{
   begin("live commit filter");
   cobalt_live_follows f;
   cobalt_live_follows_clear(&f);
   cobalt_live_follows_add(&f, "did:plc:alice");
   const char *post = "app.bsky.feed.post";

   CHECK(cobalt_live_commit_wanted(&f, "create", post, "did:plc:alice"));
   /* Deletes and edits are not new posts. */
   CHECK(!cobalt_live_commit_wanted(&f, "delete", post, "did:plc:alice"));
   CHECK(!cobalt_live_commit_wanted(&f, "update", post, "did:plc:alice"));
   /* Other collections from the same account. */
   CHECK(!cobalt_live_commit_wanted(&f, "create", "app.bsky.feed.like",
                                    "did:plc:alice"));
   /* Accounts that are not followed. */
   CHECK(!cobalt_live_commit_wanted(&f, "create", post, "did:plc:mallory"));
   /* Malformed or missing fields. */
   CHECK(!cobalt_live_commit_wanted(&f, NULL, post, "did:plc:alice"));
   CHECK(!cobalt_live_commit_wanted(&f, "create", NULL, "did:plc:alice"));
   CHECK(!cobalt_live_commit_wanted(&f, "create", post, NULL));
   CHECK(!cobalt_live_commit_wanted(&f, "create", post, ""));
   CHECK(!cobalt_live_commit_wanted(NULL, "create", post, "did:plc:alice"));
}

static void
test_live_queue(void)
{
   begin("live queue");
   cobalt_live_queue q;
   cobalt_live_queue_clear(&q);
   CHECK(cobalt_live_queue_pending(&q) == 0);

   /* A duplicate URI, as a replayed event would send, counts once. */
   CHECK(cobalt_live_queue_push(&q, "at://did:plc:a/app.bsky.feed.post/1",
                                "did:plc:a"));
   CHECK(!cobalt_live_queue_push(&q, "at://did:plc:a/app.bsky.feed.post/1",
                                 "did:plc:a"));
   CHECK(!cobalt_live_queue_push(&q, "", "did:plc:a"));
   CHECK(q.count == 1 && cobalt_live_queue_pending(&q) == 1);

   /* Overflow drops the oldest, keeps the newest, and counts the drop. */
   char uri[COBALT_LIVE_URI_MAX];
   for (int i = 2; i <= COBALT_LIVE_QUEUE_MAX + 3; i++) {
      snprintf(uri, sizeof uri, "at://did:plc:a/app.bsky.feed.post/%d", i);
      CHECK(cobalt_live_queue_push(&q, uri, "did:plc:a"));
   }
   CHECK(q.count == COBALT_LIVE_QUEUE_MAX);
   CHECK(q.overflowed == 3);
   CHECK(cobalt_live_queue_pending(&q) == COBALT_LIVE_QUEUE_MAX + 3);
   snprintf(uri, sizeof uri, "at://did:plc:a/app.bsky.feed.post/%d",
            COBALT_LIVE_QUEUE_MAX + 3);
   CHECK(strcmp(q.items[q.count - 1].uri, uri) == 0);
   /* The first survivor is the oldest that was not dropped. */
   CHECK(strcmp(q.items[0].uri, "at://did:plc:a/app.bsky.feed.post/4") == 0);

   cobalt_live_queue_clear(&q);
   CHECK(q.count == 0 && q.overflowed == 0);
}

/* The Live updates setting (cobalt#299): on by default, round-trips, and a file
 * written before the key existed still loads with it on. */
static void
test_live_updates_setting(void)
{
   begin("live updates setting");
   cobalt_settings s;
   cobalt_settings_defaults(&s);
   CHECK(s.live_updates);

   char buf[256];
   s.live_updates = false;
   CHECK(cobalt_settings_encode(&s, buf, sizeof(buf)));
   cobalt_settings back;
   CHECK(cobalt_settings_decode(buf, strlen(buf), &back));
   CHECK(!back.live_updates);

   /* A v1 file from before the key existed: no live_updates line at all. */
   const char *old = "cobalt-settings 1\ntheme=light\ntext_scale=1\n"
                     "high_contrast=0\nend\n";
   cobalt_settings loaded;
   CHECK(cobalt_settings_decode(old, strlen(old), &loaded));
   CHECK(loaded.live_updates);
}

/* --- memory report ------------------------------------------------------- */

static void
test_memreport(void)
{
   begin("memory report");
   const size_t mib = 1024u * 1024u;

   cobalt_mem_sample s;
   char line[160];
   cobalt_test_set_heap(NULL);
   CHECK(!cobalt_mem_sample_now(&s));
   cobalt_mem_format(NULL, line, sizeof(line));
   CHECK_STR(line, "unavailable");

   cobalt_heap_numbers n;
   memset(&n, 0, sizeof(n));
   n.capacity = 512u * mib;
   n.claimed = 64u * mib;
   n.in_use = 48u * mib + mib / 2;
   n.free_in_claimed = 15u * mib + mib / 2;
   n.top_chunk = 4u * mib;
   cobalt_test_set_heap(&n);
   CHECK(cobalt_mem_sample_now(&s));
   CHECK(s.used == n.in_use);
   CHECK(s.free == n.capacity - n.in_use);
   /* What malloc has not claimed is the larger run; the two do not add. */
   CHECK(s.block == n.capacity - n.claimed - 8u * 1024u);
   cobalt_mem_format(&s, line, sizeof(line));
   CHECK_STR(line, "used 48.5, free 463.5, block >= 447.9, peak 48.5 MiB");

   /* The peak stays when use falls. */
   n.in_use = 8u * mib;
   cobalt_test_set_heap(&n);
   CHECK(cobalt_mem_sample_now(&s));
   CHECK(s.peak_used == 48u * mib + mib / 2);

   /* Nearly all claimed: the free run at the end is the larger one. */
   n.claimed = 500u * mib;
   n.top_chunk = 200u * mib;
   cobalt_test_set_heap(&n);
   CHECK(cobalt_mem_sample_now(&s));
   CHECK(s.block == n.top_chunk - 8u * 1024u);

   /* With no arena size, only what malloc holds can be spoken for. */
   n.capacity = 0;
   n.top_chunk = 0;
   cobalt_test_set_heap(&n);
   CHECK(cobalt_mem_sample_now(&s));
   CHECK(s.capacity == 0);
   CHECK(s.free == n.free_in_claimed);
   CHECK(s.block == 0);
   cobalt_mem_format(&s, line, sizeof(line));
   CHECK(strstr(line, "(claimed only)") != NULL);
   cobalt_test_log_capture_start();
   cobalt_mem_log("test");
   CHECK(strstr(cobalt_test_log_capture_stop(), "arena unknown") != NULL);

   /* A nonsense size is treated as unknown rather than wrapping round. */
   n.capacity = mib;
   cobalt_test_set_heap(&n);
   CHECK(cobalt_mem_sample_now(&s));
   CHECK(s.capacity == 0);

   /* The cache holds for a second, then looks again. */
   const cobalt_mem_sample *c = cobalt_mem_sample_cached(5000u);
   CHECK(c != NULL);
   n.in_use = 9u * mib;
   cobalt_test_set_heap(&n);
   c = cobalt_mem_sample_cached(5999u);
   CHECK(c && c->used == 8u * mib);
   c = cobalt_mem_sample_cached(6000u);
   CHECK(c && c->used == 9u * mib);

   /* Failures carry their context and stop flooding the log. */
   const unsigned before = cobalt_mem_failures(NULL, NULL);
   cobalt_test_log_capture_start();
   cobalt_mem_alloc_failed("test buffer", 4096);
   const char *log = cobalt_test_log_capture_stop();
   CHECK(strstr(log, "allocation failed: test buffer, 4096 bytes") != NULL);
   CHECK(strstr(log, "heap (after a failed allocation)") != NULL);
   const char *what = NULL;
   size_t bytes = 0;
   CHECK(cobalt_mem_failures(&what, &bytes) == before + 1);
   CHECK_STR(what, "test buffer");
   CHECK(bytes == 4096);
   for (int i = 0; i < 16; i++) {
      cobalt_mem_alloc_failed("test buffer", 1);
   }
   cobalt_test_log_capture_start();
   cobalt_mem_alloc_failed("test buffer", 2);
   log = cobalt_test_log_capture_stop();
   CHECK(log[0] == '\0');

   cobalt_test_set_heap(NULL);
}

/* --- per-user storage ---------------------------------------------------- */

static const char *s_refuse_name = NULL;

static int
refusing_rename(const char *from, const char *to)
{
   const size_t n = strlen(from);
   const size_t m = strlen(s_refuse_name);
   if (n >= m && strcmp(from + n - m, s_refuse_name) == 0) {
      return -1;
   }
   return rename(from, to);
}

/* An empty data directory of its own for one scenario. */
static void
fresh_userdata_root(const char *root, const char *name, char *out, size_t cap)
{
   char cmd[1024];
   snprintf(out, cap, "%s/userdata-%s", root, name);
   snprintf(cmd, sizeof(cmd), "rm -rf '%s'", out);
   CHECK(system(cmd) == 0);
   cobalt_test_set_root(out);
}

static void
put_file(const char *dir, const char *rel, const char *text)
{
   char path[512];
   snprintf(path, sizeof(path), "%s/%s", dir, rel);
   FILE *f = fopen(path, "wb");
   CHECK(f != NULL);
   if (f) {
      fputs(text, f);
      fclose(f);
   }
}

static bool
have_file(const char *dir, const char *rel)
{
   char path[512];
   snprintf(path, sizeof(path), "%s/%s", dir, rel);
   return file_size(path) >= 0;
}

/* A sign-in as an older build left it: session.dat and device.key directly in
 * the data directory. */
static void
make_older_signin(const char *dir, const char *handle)
{
   cobalt_stored_session s;
   fill_session(&s);
   snprintf(s.handle, sizeof(s.handle), "%s", handle);
   CHECK(cobalt_userdata_init(TEST_USER) == COBALT_USERDATA_READY);
   CHECK(cobalt_session_store_save(&s));

   const char *const names[] = { "device.key", "session.dat" };
   for (int i = 0; i < 2; i++) {
      char from[512];
      char to[512];
      snprintf(from, sizeof(from), "%s/users/0/%s", dir, names[i]);
      snprintf(to, sizeof(to), "%s/%s", dir, names[i]);
      CHECK(rename(from, to) == 0);
   }
   char cmd[1024];
   snprintf(cmd, sizeof(cmd), "rm -rf '%s/users'", dir);
   CHECK(system(cmd) == 0);
}

static bool
signed_in_as(const char *handle)
{
   cobalt_stored_session s;
   return cobalt_session_store_load(&s) && strcmp(s.handle, handle) == 0;
}

static void
test_userdata_users_are_separate(const char *root)
{
   begin("per-user storage: two users do not share");
   char dir[512];
   fresh_userdata_root(root, "separate", dir, sizeof(dir));

   cobalt_stored_session s;
   fill_session(&s);

   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(cobalt_userdata_profile() == 0);
   snprintf(s.handle, sizeof(s.handle), "alice.test");
   CHECK(cobalt_session_store_save(&s));

   CHECK(cobalt_userdata_init(TEST_USER_B) == COBALT_USERDATA_READY);
   CHECK(cobalt_userdata_profile() == 1);
   CHECK(!cobalt_session_store_exists());
   snprintf(s.handle, sizeof(s.handle), "bob.test");
   CHECK(cobalt_session_store_save(&s));
   CHECK(have_file(dir, "users/0/device.key"));
   CHECK(have_file(dir, "users/1/device.key"));
   CHECK(!have_file(dir, "session.dat"));

   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(cobalt_userdata_profile() == 0);
   CHECK(signed_in_as("alice.test"));

   /* One signing out leaves the other signed in. */
   CHECK(cobalt_userdata_init(TEST_USER_B) == COBALT_USERDATA_READY);
   CHECK(cobalt_session_store_clear());
   CHECK(!cobalt_session_store_exists());
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(signed_in_as("alice.test"));
}

static void
test_userdata_adopts_once(const char *root)
{
   begin("per-user storage: the first user adopts the older files");
   char dir[512];
   fresh_userdata_root(root, "adopt", dir, sizeof(dir));
   make_older_signin(dir, "older.test");
   put_file(dir, "settings.dat", "settings");
   put_file(dir, "queue.dat", "queue");
   put_file(dir, "drafts.dat", "drafts");
   put_file(dir, "postlang.txt", "cy\n");
   put_file(dir, "entropy.bin", "seed");

   cobalt_test_log_capture_start();
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(signed_in_as("older.test"));
   const char *log = cobalt_test_log_capture_stop();
   /* The ID is in neither form in anything logged. */
   CHECK(strstr(log, "moved session.dat into profile 0") != NULL);
   CHECK(strstr(log, "8000abcd") == NULL);
   CHECK(strstr(log, "8000ABCD") == NULL);
   CHECK(strstr(log, "2147527629") == NULL);
   CHECK(cobalt_userdata_legacy_sign_out() == COBALT_LEGACY_LEAVE);

   CHECK(have_file(dir, "users/0/settings.dat"));
   CHECK(have_file(dir, "users/0/queue.dat"));
   CHECK(have_file(dir, "users/0/drafts.dat"));
   CHECK(have_file(dir, "users/0/postlang.txt"));
   CHECK(!have_file(dir, "session.dat"));
   CHECK(!have_file(dir, "device.key"));
   CHECK(!have_file(dir, "settings.dat"));
   CHECK(!have_file(dir, "queue.dat"));
   /* The seed belongs to the installation and stays where it is. */
   CHECK(have_file(dir, "entropy.bin"));

   /* Once done it stays done, whoever turns up and whatever appears later. */
   put_file(dir, "settings.dat", "downgrade leftover");
   CHECK(cobalt_userdata_init(TEST_USER_B) == COBALT_USERDATA_READY);
   CHECK(!cobalt_session_store_exists());
   CHECK(!have_file(dir, "users/1/settings.dat"));
   CHECK(have_file(dir, "settings.dat"));
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(have_file(dir, "settings.dat"));
   CHECK(signed_in_as("older.test"));
}

static void
test_userdata_fresh_install_claims(const char *root)
{
   begin("per-user storage: files that appear after the first run stay put");
   char dir[512];
   fresh_userdata_root(root, "fresh", dir, sizeof(dir));

   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   put_file(dir, "settings.dat", "appeared later");
   CHECK(cobalt_userdata_init(TEST_USER_B) == COBALT_USERDATA_READY);
   CHECK(!have_file(dir, "users/1/settings.dat"));
   CHECK(have_file(dir, "settings.dat"));
}

static void
test_userdata_interrupted_adoption(const char *root)
{
   begin("per-user storage: an interrupted adoption resumes for its owner only");
   char dir[512];
   fresh_userdata_root(root, "interrupted", dir, sizeof(dir));
   make_older_signin(dir, "older.test");

   /* The key will not move: the session must stay with it. */
   s_refuse_name = "device.key";
   cobalt_userdata_set_rename_for_test(refusing_rename);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(!cobalt_userdata_legacy_held());
   CHECK(have_file(dir, "device.key"));
   CHECK(have_file(dir, "session.dat"));
   CHECK(!have_file(dir, "users/0/session.dat"));
   CHECK(!cobalt_session_store_exists());

   cobalt_userdata_set_rename_for_test(NULL);
   CHECK(cobalt_userdata_init(TEST_USER_B) == COBALT_USERDATA_READY);
   CHECK(cobalt_userdata_legacy_sign_out() == COBALT_LEGACY_LEAVE);
   CHECK(!cobalt_session_store_exists());
   CHECK(have_file(dir, "session.dat"));
   CHECK(have_file(dir, "device.key"));
   /* B signing out must not touch what is waiting for A. */
   CHECK(cobalt_session_store_sign_out() == COBALT_SIGN_OUT_DONE);
   CHECK(have_file(dir, "session.dat"));
   CHECK(have_file(dir, "device.key"));

   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(cobalt_userdata_legacy_sign_out() == COBALT_LEGACY_LEAVE);
   CHECK(signed_in_as("older.test"));

   /* Power lost between the two moves: the key is in, the session is not. */
   fresh_userdata_root(root, "halfway", dir, sizeof(dir));
   make_older_signin(dir, "older.test");
   s_refuse_name = "session.dat";
   cobalt_userdata_set_rename_for_test(refusing_rename);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(have_file(dir, "users/0/device.key"));
   CHECK(have_file(dir, "session.dat"));
   cobalt_userdata_set_rename_for_test(NULL);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(signed_in_as("older.test"));
}

static void
test_userdata_signout_while_pending(const char *root)
{
   begin("per-user storage: signing out wipes the copy still waiting to move");
   char dir[512];
   fresh_userdata_root(root, "signout", dir, sizeof(dir));
   make_older_signin(dir, "older.test");

   s_refuse_name = "device.key";
   cobalt_userdata_set_rename_for_test(refusing_rename);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   cobalt_stored_session s;
   fill_session(&s);
   CHECK(cobalt_session_store_save(&s));
   CHECK(cobalt_session_store_sign_out() == COBALT_SIGN_OUT_DONE);
   CHECK(!have_file(dir, "session.dat"));
   CHECK(!have_file(dir, "device.key"));

   cobalt_userdata_set_rename_for_test(NULL);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(!cobalt_session_store_exists());

   /* The same, with a restart between signing in again and signing out. */
   fresh_userdata_root(root, "signout-later", dir, sizeof(dir));
   make_older_signin(dir, "older.test");
   cobalt_userdata_set_rename_for_test(refusing_rename);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(cobalt_session_store_save(&s));
   cobalt_userdata_set_rename_for_test(NULL);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(cobalt_userdata_legacy_sign_out() == COBALT_LEGACY_OWNED);
   CHECK(cobalt_session_store_sign_out() == COBALT_SIGN_OUT_DONE);
   CHECK(!have_file(dir, "session.dat"));
   CHECK(!have_file(dir, "device.key"));
}

static void
test_userdata_unknown_user(const char *root)
{
   begin("per-user storage: an unidentified user reads and writes nothing");
   char dir[512];
   fresh_userdata_root(root, "unknown", dir, sizeof(dir));
   make_older_signin(dir, "older.test");

   CHECK(cobalt_userdata_init(0) == COBALT_USERDATA_NO_USER);
   CHECK(cobalt_userdata_profile() == -1);
   char path[512];
   CHECK(!cobalt_user_path(path, sizeof(path), "settings.dat"));
   /* Asked every frame by Diagnostics, so it must not log. */
   cobalt_test_log_capture_start();
   CHECK(!cobalt_session_store_exists());
   CHECK(cobalt_test_log_capture_stop()[0] == '\0');
   cobalt_stored_session s;
   CHECK(!cobalt_session_store_load(&s));
   fill_session(&s);
   CHECK(!cobalt_session_store_save(&s));
   (void) cobalt_session_store_clear();
   CHECK(cobalt_session_store_sign_out() == COBALT_SIGN_OUT_DONE);

   CHECK(have_file(dir, "session.dat"));
   CHECK(have_file(dir, "device.key"));
   CHECK(!have_file(dir, "users/legacy-claim"));
}

static void
test_userdata_does_not_take_another_directory(const char *root)
{
   begin("per-user storage: a directory that may be someone's is left alone");
   char dir[512];
   fresh_userdata_root(root, "occupied", dir, sizeof(dir));
   char path[1024];
   snprintf(path, sizeof(path), "%s/users", dir);
   CHECK(mkdir(path, 0777) == 0);
   /* A damaged owner file, files with no owner, and an empty leftover. */
   for (int i = 0; i < 3; i++) {
      snprintf(path, sizeof(path), "%s/users/%d", dir, i);
      CHECK(mkdir(path, 0777) == 0);
   }
   put_file(dir, "users/0/owner", "cobalt-owner 1 nonsense\n");
   put_file(dir, "users/1/session.dat", "somebody's");

   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(cobalt_userdata_profile() == 2);
   CHECK(!cobalt_session_store_exists());

   /* A damaged claim means nobody adopts. */
   fresh_userdata_root(root, "badclaim", dir, sizeof(dir));
   snprintf(path, sizeof(path), "%s/users", dir);
   CHECK(mkdir(path, 0777) == 0);
   put_file(dir, "users/legacy-claim", "garbage");
   put_file(dir, "settings.dat", "older");
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(have_file(dir, "settings.dat"));
   CHECK(!have_file(dir, "users/0/settings.dat"));
}

static void
make_dir(const char *dir, const char *rel)
{
   char path[1024];
   snprintf(path, sizeof(path), "%s/%s", dir, rel);
   CHECK(mkdir(path, 0777) == 0);
}

static void
remove_dir(const char *dir, const char *rel)
{
   char path[1024];
   snprintf(path, sizeof(path), "%s/%s", dir, rel);
   CHECK(rmdir(path) == 0);
}

static void
move_within(const char *dir, const char *from_rel, const char *to_rel)
{
   char from[1024];
   char to[1024];
   snprintf(from, sizeof(from), "%s/%s", dir, from_rel);
   snprintf(to, sizeof(to), "%s/%s", dir, to_rel);
   CHECK(rename(from, to) == 0);
}

static bool
older_intact(const char *dir)
{
   return have_file(dir, "session.dat") && have_file(dir, "device.key");
}

static void
sign_in(const char *handle)
{
   cobalt_stored_session s;
   fill_session(&s);
   snprintf(s.handle, sizeof(s.handle), "%s", handle);
   CHECK(cobalt_session_store_save(&s));
}

/* A claim that cannot be read or written: the older sign-in is neither wiped
 * nor adopted, for anyone, until the marks are removed by hand. */
static void
test_userdata_unverified_signin(const char *root)
{
   begin("per-user storage: an unverified older sign-in is held");
   char dir[512];

   /* A damaged claim. */
   fresh_userdata_root(root, "held-bad", dir, sizeof(dir));
   make_older_signin(dir, "older.test");
   make_dir(dir, "users");
   put_file(dir, "users/legacy-claim", "garbage");
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(cobalt_userdata_legacy_held());
   CHECK(!cobalt_session_store_exists());
   sign_in("fresh.test");
   CHECK(cobalt_session_store_sign_out() == COBALT_SIGN_OUT_LEGACY_HELD);
   CHECK(!cobalt_session_store_exists());
   CHECK(older_intact(dir));

   /* A claim that reads well later does not bring it back by itself. */
   char claim[1024];
   snprintf(claim, sizeof(claim), "%s/users/legacy-claim", dir);
   CHECK(remove(claim) == 0);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(cobalt_userdata_legacy_held());
   CHECK(!cobalt_session_store_exists());
   CHECK(older_intact(dir));
   CHECK(!have_file(dir, "users/legacy-claim"));

   /* Recovery by hand: remove the marks. */
   remove_dir(dir, "users/legacy-quarantine");
   remove_dir(dir, "users/0/legacy-refused");
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(!cobalt_userdata_legacy_held());
   CHECK(signed_in_as("older.test"));

   /* A claim that cannot be written. */
   fresh_userdata_root(root, "held-unwritten", dir, sizeof(dir));
   make_older_signin(dir, "older.test");
   make_dir(dir, "users");
   make_dir(dir, "users/legacy-claim.tmp");
   CHECK(cobalt_userdata_init(TEST_USER_B) == COBALT_USERDATA_READY);
   CHECK(cobalt_userdata_legacy_held());
   CHECK(!cobalt_session_store_exists());
   sign_in("fresh.test");
   CHECK(cobalt_session_store_clear());
   CHECK(older_intact(dir));
   CHECK(cobalt_session_store_sign_out() == COBALT_SIGN_OUT_LEGACY_HELD);
   CHECK(older_intact(dir));
   /* Nor is it handed to the next person once the card writes again. */
   remove_dir(dir, "users/legacy-claim.tmp");
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(cobalt_userdata_legacy_held());
   CHECK(!cobalt_session_store_exists());
   CHECK(!have_file(dir, "users/legacy-claim"));
   CHECK(older_intact(dir));

   /* Unreadable only at the moment of signing out: its owner does not get it
    * back automatically, but can still wipe it. */
   fresh_userdata_root(root, "held-transient", dir, sizeof(dir));
   make_older_signin(dir, "older.test");
   s_refuse_name = "device.key";
   cobalt_userdata_set_rename_for_test(refusing_rename);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   cobalt_userdata_set_rename_for_test(NULL);
   move_within(dir, "users/legacy-claim", "users/claim.kept");
   put_file(dir, "users/legacy-claim", "garbage");
   CHECK(cobalt_session_store_sign_out() == COBALT_SIGN_OUT_LEGACY_HELD);
   snprintf(claim, sizeof(claim), "%s/users/legacy-claim", dir);
   CHECK(remove(claim) == 0);
   move_within(dir, "users/claim.kept", "users/legacy-claim");
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(cobalt_userdata_legacy_held());
   CHECK(!cobalt_session_store_exists());
   CHECK(older_intact(dir));
   CHECK(cobalt_session_store_sign_out() == COBALT_SIGN_OUT_DONE);
   CHECK(!have_file(dir, "session.dat"));
   CHECK(!have_file(dir, "device.key"));
   CHECK(!cobalt_userdata_legacy_held());

   /* The marks cannot be written either: said, and still not wiped. */
   fresh_userdata_root(root, "held-unmarked", dir, sizeof(dir));
   make_older_signin(dir, "older.test");
   make_dir(dir, "users");
   put_file(dir, "users/legacy-claim", "garbage");
   cobalt_userdata_set_marks_fail_for_test(true);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(cobalt_session_store_sign_out() == COBALT_SIGN_OUT_LEGACY_UNSAFE);
   CHECK(older_intact(dir));
   cobalt_userdata_set_marks_fail_for_test(false);
}

static void
test_userdata_automatic_failure_leaves_older(const char *root)
{
   begin("per-user storage: an automatic clear never touches the older sign-in");
   char dir[512];

   /* Proven this user's and still waiting: kept by a failed sign-in. */
   fresh_userdata_root(root, "auto-owned", dir, sizeof(dir));
   make_older_signin(dir, "older.test");
   s_refuse_name = "device.key";
   cobalt_userdata_set_rename_for_test(refusing_rename);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(cobalt_session_store_clear());
   CHECK(older_intact(dir));
   cobalt_userdata_set_rename_for_test(NULL);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(signed_in_as("older.test"));

   /* Half moved: the profile's key is all that opens the older session. */
   fresh_userdata_root(root, "auto-halfway", dir, sizeof(dir));
   make_older_signin(dir, "older.test");
   s_refuse_name = "session.dat";
   cobalt_userdata_set_rename_for_test(refusing_rename);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   sign_in("fresh.test");
   cobalt_userdata_supersede_legacy(); /* as a successful sign-in does */
   CHECK(cobalt_session_store_clear());
   CHECK(have_file(dir, "session.dat"));
   CHECK(have_file(dir, "users/0/device.key"));
   cobalt_userdata_set_rename_for_test(NULL);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(!cobalt_session_store_exists());
   CHECK(cobalt_userdata_legacy_held());
   CHECK(have_file(dir, "session.dat"));
   /* Still this user's to wipe, with the key that opens it. */
   CHECK(cobalt_session_store_sign_out() == COBALT_SIGN_OUT_DONE);
   CHECK(!have_file(dir, "session.dat"));
   CHECK(!have_file(dir, "users/0/device.key"));

   /* Someone else signing out leaves it, and is told nothing about it. */
   fresh_userdata_root(root, "auto-other", dir, sizeof(dir));
   make_older_signin(dir, "older.test");
   s_refuse_name = "device.key";
   cobalt_userdata_set_rename_for_test(refusing_rename);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   cobalt_userdata_set_rename_for_test(NULL);
   CHECK(cobalt_userdata_init(TEST_USER_B) == COBALT_USERDATA_READY);
   CHECK(!cobalt_userdata_legacy_held());
   sign_in("bob.test");
   CHECK(cobalt_session_store_sign_out() == COBALT_SIGN_OUT_DONE);
   CHECK(older_intact(dir));

   /* Reading a sign-in never replaces a damaged key. */
   fresh_userdata_root(root, "shortkey", dir, sizeof(dir));
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   sign_in("fresh.test");
   put_file(dir, "users/0/device.key", "short");
   cobalt_stored_session s;
   CHECK(!cobalt_session_store_load(&s));
   char path[1024];
   snprintf(path, sizeof(path), "%s/users/0/device.key", dir);
   struct stat st;
   CHECK(stat(path, &st) == 0 && st.st_size == 5);
}

static void
test_userdata_key_of_unfinished_save(const char *root)
{
   begin("per-user storage: a key that sealed only an unfinished save is kept");
   char dir[512];
   fresh_userdata_root(root, "tmpkey", dir, sizeof(dir));
   make_older_signin(dir, "older.test");
   s_refuse_name = "device.key";
   cobalt_userdata_set_rename_for_test(refusing_rename);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   put_file(dir, "users/0/device.key", "the unfinished save's key");
   put_file(dir, "users/0/session.dat.tmp", "an unfinished save");
   cobalt_userdata_set_rename_for_test(NULL);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(have_file(dir, "device.key"));
   CHECK(have_file(dir, "session.dat"));
   CHECK(have_file(dir, "users/0/device.key"));
}

static void
test_userdata_stranded_key(const char *root)
{
   begin("per-user storage: a key that sealed nothing does not strand the older sign-in");
   char dir[512];
   fresh_userdata_root(root, "strandedkey", dir, sizeof(dir));
   make_older_signin(dir, "older.test");
   s_refuse_name = "device.key";
   cobalt_userdata_set_rename_for_test(refusing_rename);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   put_file(dir, "users/0/device.key", "a key that sealed nothing");
   cobalt_userdata_set_rename_for_test(NULL);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(signed_in_as("older.test"));
}

static void
make_older_signin_done(const char *dir)
{
   put_file(dir, "users/legacy-done", "cobalt-claim 1 8000abcd\n");
}

static void
test_userdata_signout_cannot_resurrect(const char *root)
{
   begin("per-user storage: nothing brings a signed-out sign-in back");
   char dir[512];
   char path[1024];

   /* Power lost after the verdict and before anything was wiped. */
   fresh_userdata_root(root, "powercut", dir, sizeof(dir));
   make_older_signin(dir, "older.test");
   s_refuse_name = "device.key";
   cobalt_userdata_set_rename_for_test(refusing_rename);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(cobalt_userdata_legacy_sign_out() == COBALT_LEGACY_OWNED);
   cobalt_userdata_set_rename_for_test(NULL);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(!cobalt_session_store_exists());
   CHECK(older_intact(dir));

   /* A file that will not open is reported, and not adopted afterwards. */
   fresh_userdata_root(root, "readonly", dir, sizeof(dir));
   make_older_signin(dir, "older.test");
   cobalt_userdata_set_rename_for_test(refusing_rename);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   cobalt_userdata_set_rename_for_test(NULL);
   snprintf(path, sizeof(path), "%s/session.dat", dir);
   CHECK(chmod(path, 0400) == 0);
   CHECK(cobalt_session_store_sign_out() == COBALT_SIGN_OUT_FAILED);
   CHECK(have_file(dir, "session.dat"));
   CHECK(chmod(path, 0600) == 0);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(!cobalt_session_store_exists());

   /* The card will not say whether adoption finished. */
   fresh_userdata_root(root, "nodone", dir, sizeof(dir));
   make_older_signin(dir, "older.test");
   cobalt_userdata_set_rename_for_test(refusing_rename);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   cobalt_userdata_set_rename_for_test(NULL);
   snprintf(path, sizeof(path), "%s/users/legacy-done", dir);
   CHECK(symlink("legacy-done", path) == 0);
   CHECK(cobalt_session_store_sign_out() == COBALT_SIGN_OUT_LEGACY_HELD);
   CHECK(remove(path) == 0);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(!cobalt_session_store_exists());
   CHECK(older_intact(dir));

   /* A leftover temporary file after adoption finished keeps no key alive. */
   fresh_userdata_root(root, "leftover", dir, sizeof(dir));
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   make_older_signin_done(dir);
   sign_in("fresh.test");
   put_file(dir, "session.dat.tmp", "left by an old save");
   CHECK(cobalt_session_store_sign_out() == COBALT_SIGN_OUT_DONE);
   CHECK(!have_file(dir, "users/0/device.key"));

   /* An unfinished save of this user's own goes too. */
   sign_in("fresh.test");
   put_file(dir, "users/0/session.dat.tmp", "an unfinished save");
   CHECK(cobalt_session_store_clear());
   CHECK(!have_file(dir, "users/0/session.dat.tmp"));
}

static void
test_userdata_adopts_unfinished_save(const char *root)
{
   begin("per-user storage: an unfinished save moves with its key");
   char dir[512];
   fresh_userdata_root(root, "tmpadopt", dir, sizeof(dir));
   make_older_signin(dir, "older.test");
   char from[1024];
   char to[1024];
   snprintf(from, sizeof(from), "%s/session.dat", dir);
   snprintf(to, sizeof(to), "%s/session.dat.tmp", dir);
   CHECK(rename(from, to) == 0);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(!have_file(dir, "session.dat.tmp"));
   CHECK(signed_in_as("older.test"));
}

static void
half_moved(const char *root, const char *name, char *dir, size_t dir_size)
{
   fresh_userdata_root(root, name, dir, dir_size);
   make_older_signin(dir, "older.test");
   s_refuse_name = "session.dat";
   cobalt_userdata_set_rename_for_test(refusing_rename);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
}

static void
test_userdata_half_moved_unfinished_save(const char *root)
{
   begin("per-user storage: a moved unfinished save does not refuse the session behind it");
   char dir[512];
   fresh_userdata_root(root, "tmp-moved", dir, sizeof(dir));
   make_older_signin(dir, "older.test");
   put_file(dir, "session.dat.tmp", "half a save");
   s_refuse_name = "session.dat";
   cobalt_userdata_set_rename_for_test(refusing_rename);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(have_file(dir, "users/0/session.dat.tmp"));
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   cobalt_userdata_set_rename_for_test(NULL);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(signed_in_as("older.test"));

   /* The same, with the resume that runs after start-up: the half save does
    * not decode, is cleared, and the session behind it still arrives. */
   fresh_userdata_root(root, "tmp-moved-resume", dir, sizeof(dir));
   make_older_signin(dir, "older.test");
   put_file(dir, "session.dat.tmp", "half a save");
   cobalt_userdata_set_rename_for_test(refusing_rename);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   cobalt_stored_session out;
   CHECK(!cobalt_session_store_load(&out));
   CHECK(cobalt_session_store_exists());
   CHECK(cobalt_session_store_clear());
   CHECK(have_file(dir, "users/0/device.key"));
   CHECK(have_file(dir, "session.dat"));
   cobalt_userdata_set_rename_for_test(NULL);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(signed_in_as("older.test"));
}

static void
test_userdata_takeover_ends(const char *root)
{
   begin("per-user storage: the sign-in take-over happens once");
   char dir[512];
   char path[1024];

   /* A sign-in that failed, and was cleared, replaces nothing. */
   half_moved(root, "failed-signin", dir, sizeof(dir));
   sign_in("rejected.test");
   CHECK(cobalt_session_store_clear());
   cobalt_userdata_set_rename_for_test(NULL);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(signed_in_as("older.test"));

   /* One still saved at the next start does, even if nothing said so. */
   half_moved(root, "found-signin", dir, sizeof(dir));
   sign_in("fresh.test");
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(cobalt_session_store_clear());
   cobalt_userdata_set_rename_for_test(NULL);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(!cobalt_session_store_exists());
   CHECK(have_file(dir, "session.dat"));

   /* Wiped by its owner: what an older build writes later is not theirs. */
   half_moved(root, "after-wipe", dir, sizeof(dir));
   CHECK(cobalt_session_store_sign_out() == COBALT_SIGN_OUT_DONE);
   cobalt_userdata_set_rename_for_test(NULL);
   put_file(dir, "session.dat", "another user's, from an older build");
   put_file(dir, "device.key", "their key");
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(!cobalt_userdata_legacy_held());
   CHECK(cobalt_session_store_sign_out() == COBALT_SIGN_OUT_DONE);
   CHECK(older_intact(dir));

   /* Whether it finished cannot be read at start-up: held, and said. */
   fresh_userdata_root(root, "nodone-start", dir, sizeof(dir));
   make_older_signin(dir, "older.test");
   s_refuse_name = "device.key";
   cobalt_userdata_set_rename_for_test(refusing_rename);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   cobalt_userdata_set_rename_for_test(NULL);
   snprintf(path, sizeof(path), "%s/users/legacy-done", dir);
   CHECK(symlink("legacy-done", path) == 0);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(cobalt_userdata_legacy_held());
   CHECK(!cobalt_session_store_exists());
   CHECK(remove(path) == 0);
}

static void
test_userdata_unfinished_save_goes_first(const char *root)
{
   begin("per-user storage: an older session does not move ahead of a newer unfinished save");
   char dir[512];
   fresh_userdata_root(root, "tmp-first", dir, sizeof(dir));
   make_older_signin(dir, "older.test");
   put_file(dir, "session.dat.tmp", "a newer unfinished save");
   s_refuse_name = "session.dat.tmp";
   cobalt_userdata_set_rename_for_test(refusing_rename);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   cobalt_userdata_set_rename_for_test(NULL);
   CHECK(have_file(dir, "session.dat"));
   CHECK(!have_file(dir, "users/0/session.dat"));
}

static void
half_taken(const char *root, const char *name, const char *stuck, char *dir,
           size_t dir_size)
{
   fresh_userdata_root(root, name, dir, dir_size);
   make_older_signin(dir, "older.test");
   s_refuse_name = stuck;
   cobalt_userdata_set_rename_for_test(refusing_rename);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   cobalt_userdata_set_rename_for_test(NULL);
}

static bool
reads_as(const char *dir, const char *rel, const char *text)
{
   char path[1024];
   char got[256];
   snprintf(path, sizeof(path), "%s/%s", dir, rel);
   FILE *f = fopen(path, "rb");
   if (!f) {
      return false;
   }
   const size_t n = fread(got, 1, sizeof(got) - 1, f);
   fclose(f);
   got[n] = '\0';
   return strcmp(got, text) == 0;
}

static void
test_userdata_files_held(const char *root)
{
   begin("per-user storage: older files held with no sign-in beside them");
   char dir[512];
   char path[1024];
   static const char *const FILES[] = { "drafts.dat", "queue.dat",
                                        "settings.dat", "postlang.txt" };

   for (int i = 0; i < 4; i++) {
      char name[32];
      snprintf(name, sizeof(name), "files-held-%d", i);
      fresh_userdata_root(root, name, dir, sizeof(dir));
      make_older_signin(dir, "older.test");
      put_file(dir, FILES[i], "left by an older build");
      s_refuse_name = FILES[i];
      cobalt_userdata_set_rename_for_test(refusing_rename);
      CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
      cobalt_userdata_set_rename_for_test(NULL);
      /* Only not moved yet: nothing is holding it. */
      CHECK(!cobalt_userdata_legacy_files_held());

      /* A sign-in written since the claim, then gone again. */
      put_file(dir, "session.dat", "another user's session");
      CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
      CHECK(cobalt_userdata_legacy_files_held());
      snprintf(path, sizeof(path), "%s/session.dat", dir);
      CHECK(remove(path) == 0);
      CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
      CHECK(!cobalt_userdata_legacy_held());
      CHECK(cobalt_userdata_legacy_files_held());
      CHECK(have_file(dir, FILES[i]));

      /* Someone else's claim is not this user's business. */
      CHECK(cobalt_userdata_init(TEST_USER_B) == COBALT_USERDATA_READY);
      CHECK(!cobalt_userdata_legacy_files_held());

      /* Signing out does not end it. */
      CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
      (void) cobalt_session_store_sign_out();
      CHECK(cobalt_userdata_legacy_files_held());

      /* A claim that cannot be read holds them from anyone. */
      put_file(dir, "users/legacy-claim", "not a claim");
      CHECK(cobalt_userdata_init(TEST_USER_B) == COBALT_USERDATA_READY);
      CHECK(cobalt_userdata_legacy_files_held());

      /* Taken by hand, there is nothing left to hold. */
      snprintf(path, sizeof(path), "%s/%s", dir, FILES[i]);
      CHECK(remove(path) == 0);
      cobalt_userdata_refresh_held();
      CHECK(!cobalt_userdata_legacy_files_held());
   }
}

/* An interrupted take-over that still has `file` to move. */
static void
file_still_waiting(const char *root, const char *name, const char *file,
                   char *dir, size_t dir_size)
{
   fresh_userdata_root(root, name, dir, dir_size);
   make_older_signin(dir, "older.test");
   put_file(dir, file, "as it was claimed");
   s_refuse_name = file;
   cobalt_userdata_set_rename_for_test(refusing_rename);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   cobalt_userdata_set_rename_for_test(NULL);
}

/* rename() as the Wii U's FAT has it: it will not replace a file. */
static int
fat_rename(const char *from, const char *to)
{
   struct stat st;
   return stat(to, &st) == 0 ? -1 : rename(from, to);
}

static void
test_userdata_files_written_after_claim(const char *root)
{
   begin("per-user storage: older files written since the claim are left alone");
   char dir[512];
   char path[1024];
   char moved[64];
   char name[32];
   static const char *const FILES[] = { "settings.dat", "queue.dat",
                                        "queue.dat.bad", "drafts.dat",
                                        "drafts.dat.bad", "postlang.txt" };

   for (int i = 0; i < 6; i++) {
      snprintf(moved, sizeof(moved), "users/0/%s", FILES[i]);

      /* As claimed, it moves on the next start. */
      snprintf(name, sizeof(name), "same-%d", i);
      file_still_waiting(root, name, FILES[i], dir, sizeof(dir));
      CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
      CHECK(reads_as(dir, moved, "as it was claimed"));

      /* Written since, it stays and is reported; the sign-in is not affected. */
      snprintf(name, sizeof(name), "written-%d", i);
      file_still_waiting(root, name, FILES[i], dir, sizeof(dir));
      put_file(dir, FILES[i], "someone else's since");
      for (int again = 0; again < 2; again++) {
         CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
         CHECK(reads_as(dir, FILES[i], "someone else's since"));
         CHECK(!have_file(dir, moved));
         CHECK(cobalt_userdata_legacy_files_held());
         CHECK(signed_in_as("older.test"));
         CHECK(!have_file(dir, "users/legacy-done"));
      }
      /* Put back as it was, it is the user's again. */
      put_file(dir, FILES[i], "as it was claimed");
      CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
      CHECK(reads_as(dir, moved, "as it was claimed"));
      CHECK(!cobalt_userdata_legacy_files_held());
   }

   /* One that was not there when the claim was made. */
   file_still_waiting(root, "late", "drafts.dat", dir, sizeof(dir));
   put_file(dir, "queue.dat", "queued later");
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(reads_as(dir, "queue.dat", "queued later"));
   CHECK(!have_file(dir, "users/0/queue.dat"));
   CHECK(have_file(dir, "users/0/drafts.dat"));

   /* Where the user has their own by now, the older one is simply not wanted:
    * it is not held, and the take-over finishes. */
   file_still_waiting(root, "own-copy", "settings.dat", dir, sizeof(dir));
   put_file(dir, "users/0/settings.dat", "mine");
   put_file(dir, "settings.dat", "someone else's since");
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(reads_as(dir, "users/0/settings.dat", "mine"));
   CHECK(reads_as(dir, "settings.dat", "someone else's since"));
   CHECK(!cobalt_userdata_legacy_files_held());
   CHECK(have_file(dir, "users/legacy-done"));

   /* A card that will not say whether there is an own copy does not let a
    * changed one through. */
   file_still_waiting(root, "own-unknown", "queue.dat", dir, sizeof(dir));
   put_file(dir, "queue.dat", "someone else's since");
   snprintf(path, sizeof(path), "%s/users/0/queue.dat", dir);
   CHECK(symlink("queue.dat", path) == 0);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(reads_as(dir, "queue.dat", "someone else's since"));
   CHECK(cobalt_userdata_legacy_files_held());
   CHECK(remove(path) == 0);

   /* Zeros at the front mean a wiped sign-in, not a wiped draft. */
   file_still_waiting(root, "zero-front", "drafts.dat", dir, sizeof(dir));
   static const char FRONT[32] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                   0, 0, 0, 0, 0, 'x' };
   spill(dir, "drafts.dat", FRONT, sizeof(FRONT));
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(!have_file(dir, "users/0/drafts.dat"));

   /* With no record, or a damaged one, nothing can be shown to be unchanged. */
   for (int i = 0; i < 2; i++) {
      snprintf(name, sizeof(name), "no-record-%d", i);
      file_still_waiting(root, name, "queue.dat", dir, sizeof(dir));
      snprintf(path, sizeof(path), "%s/users/legacy-claim-files", dir);
      CHECK(remove(path) == 0);
      if (i) {
         put_file(dir, "users/legacy-claim-files", "cobalt-claim-files 1 junk\n");
      }
      CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
      CHECK(have_file(dir, "queue.dat"));
      CHECK(cobalt_userdata_legacy_files_held());
   }

   /* A record left with no claim, by a power cut or the recovery steps, is
    * replaced. */
   fresh_userdata_root(root, "left-over", dir, sizeof(dir));
   make_older_signin(dir, "older.test");
   put_file(dir, "queue.dat", "queued");
   snprintf(path, sizeof(path), "%s/users", dir);
   (void) mkdir(path, 0700);
   put_file(dir, "users/legacy-claim-files", "from a take-over before");
   cobalt_userdata_set_record_rename_for_test(fat_rename);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   cobalt_userdata_set_record_rename_for_test(NULL);
   CHECK(reads_as(dir, "users/0/queue.dat", "queued"));
   CHECK(signed_in_as("older.test"));

   /* A record that cannot be made: nothing is claimed. */
   fresh_userdata_root(root, "record-fails", dir, sizeof(dir));
   make_older_signin(dir, "older.test");
   put_file(dir, "queue.dat", "queued");
   snprintf(path, sizeof(path), "%s/users/legacy-claim-files", dir);
   char users[1024];
   snprintf(users, sizeof(users), "%s/users", dir);
   (void) mkdir(users, 0700);
   CHECK(mkdir(path, 0700) == 0);
   put_file(dir, "users/legacy-claim-files/in-the-way", "");
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(have_file(dir, "queue.dat"));
   CHECK(have_file(dir, "session.dat"));
   CHECK(!have_file(dir, "users/legacy-claim"));
}

/* A card that takes every record but the claim itself. */
static int
no_claim_rename(const char *from, const char *to)
{
   const size_t n = strlen(to);
   return n >= 13 && strcmp(to + n - 13, "/legacy-claim") == 0 ? -1
                                                            : rename(from, to);
}

static void
test_userdata_unclaimed_files_held(const char *root)
{
   begin("per-user storage: older files no one could claim are held");
   char dir[512];
   char path[1024];
   char name[32];
   static const char *const FILES[] = { "settings.dat", "queue.dat",
                                        "queue.dat.bad", "drafts.dat",
                                        "drafts.dat.bad", "postlang.txt" };

   /* Each file, with the record or the claim failing to be written, and with a
    * claim that cannot be read. No older sign-in is there. */
   for (int i = 0; i < 6; i++) {
      for (int how = 0; how < 3; how++) {
         snprintf(name, sizeof(name), "unclaimed-%d-%d", i, how);
         fresh_userdata_root(root, name, dir, sizeof(dir));
         put_file(dir, FILES[i], "left by an older build");
         snprintf(path, sizeof(path), "%s/users", dir);
         (void) mkdir(path, 0700);
         if (how == 0) {
            snprintf(path, sizeof(path), "%s/users/legacy-claim-files", dir);
            CHECK(mkdir(path, 0700) == 0);
            put_file(dir, "users/legacy-claim-files/in-the-way", "");
         } else if (how == 1) {
            cobalt_userdata_set_record_rename_for_test(no_claim_rename);
         } else {
            put_file(dir, "users/legacy-claim", "not a claim");
         }
         CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
         CHECK(cobalt_userdata_legacy_files_held());
         CHECK(!cobalt_userdata_legacy_held());

         /* The card is well again, and someone else starts. */
         cobalt_userdata_set_record_rename_for_test(NULL);
         if (how == 0) {
            snprintf(path, sizeof(path), "%s/users/legacy-claim-files/in-the-way",
                     dir);
            CHECK(remove(path) == 0);
            snprintf(path, sizeof(path), "%s/users/legacy-claim-files", dir);
            (void) rmdir(path);
         } else if (how == 2) {
            snprintf(path, sizeof(path), "%s/users/legacy-claim", dir);
            CHECK(remove(path) == 0);
         }
         for (int user = 0; user < 2; user++) {
            CHECK(cobalt_userdata_init(user ? TEST_USER_A : TEST_USER_B) ==
                  COBALT_USERDATA_READY);
            CHECK(cobalt_userdata_legacy_files_held());
            CHECK(reads_as(dir, FILES[i], "left by an older build"));
            CHECK(!have_file(dir, "users/legacy-claim"));
         }

         /* By hand, as the README says, they come back. */
         snprintf(path, sizeof(path), "%s/users/legacy-quarantine", dir);
         CHECK(rmdir(path) == 0);
         for (int k = 0; k < 2; k++) {
            snprintf(path, sizeof(path), "%s/users/%d/legacy-refused", dir, k);
            (void) rmdir(path);
         }
         CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
         CHECK(!have_file(dir, FILES[i]));
         CHECK(!cobalt_userdata_legacy_files_held());
      }
   }

   /* With nothing older there, a failed claim holds nothing. */
   fresh_userdata_root(root, "unclaimed-none", dir, sizeof(dir));
   cobalt_userdata_set_record_rename_for_test(no_claim_rename);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   cobalt_userdata_set_record_rename_for_test(NULL);
   CHECK(!cobalt_userdata_legacy_files_held());
   CHECK(!have_file(dir, "users/legacy-quarantine"));
   snprintf(path, sizeof(path), "%s/users/legacy-quarantine", dir);
   struct stat st;
   CHECK(stat(path, &st) != 0);

   /* A mark that cannot be written either: still said, this time round. */
   fresh_userdata_root(root, "unclaimed-nomark", dir, sizeof(dir));
   put_file(dir, "queue.dat", "queued");
   cobalt_userdata_set_record_rename_for_test(no_claim_rename);
   cobalt_userdata_set_marks_fail_for_test(true);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   cobalt_userdata_set_marks_fail_for_test(false);
   cobalt_userdata_set_record_rename_for_test(NULL);
   CHECK(cobalt_userdata_legacy_files_held());
   CHECK(reads_as(dir, "queue.dat", "queued"));
}

static void
test_userdata_unknown_done_held(const char *root)
{
   begin("per-user storage: held when the card cannot say the take-over is done");
   char dir[512];
   char path[1024];
   char name[32];
   static const char *const FILES[] = { "settings.dat", "queue.dat",
                                        "drafts.dat", "postlang.txt" };

   for (int i = 0; i < 4; i++) {
      snprintf(name, sizeof(name), "unknown-done-%d", i);
      fresh_userdata_root(root, name, dir, sizeof(dir));
      put_file(dir, FILES[i], "left by an older build");
      snprintf(path, sizeof(path), "%s/users", dir);
      (void) mkdir(path, 0700);
      snprintf(path, sizeof(path), "%s/users/legacy-done", dir);
      CHECK(symlink("legacy-done", path) == 0);
      CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
      CHECK(cobalt_userdata_legacy_files_held());
      CHECK(!have_file(dir, "users/legacy-claim"));

      /* The card answers again, and someone else starts. */
      CHECK(remove(path) == 0);
      CHECK(cobalt_userdata_init(TEST_USER_B) == COBALT_USERDATA_READY);
      CHECK(cobalt_userdata_legacy_files_held());
      CHECK(reads_as(dir, FILES[i], "left by an older build"));
      CHECK(!have_file(dir, "users/legacy-claim"));

      /* By hand they come back. */
      snprintf(path, sizeof(path), "%s/users/legacy-quarantine", dir);
      CHECK(rmdir(path) == 0);
      for (int k = 0; k < 2; k++) {
         snprintf(path, sizeof(path), "%s/users/%d/legacy-refused", dir, k);
         (void) rmdir(path);
      }
      CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
      CHECK(!have_file(dir, FILES[i]));
   }

   /* With a claim already made, only the claimant could take them anyway, and
    * does once the card answers. */
   file_still_waiting(root, "unknown-done-claimed", "queue.dat", dir,
                      sizeof(dir));
   snprintf(path, sizeof(path), "%s/users/legacy-done", dir);
   CHECK(symlink("legacy-done", path) == 0);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(cobalt_userdata_legacy_files_held());
   CHECK(remove(path) == 0);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(!have_file(dir, "queue.dat"));
   snprintf(path, sizeof(path), "%s/users/legacy-quarantine", dir);
   struct stat st;
   CHECK(stat(path, &st) != 0);

   /* Nothing older there: nothing to mark. */
   fresh_userdata_root(root, "unknown-done-none", dir, sizeof(dir));
   snprintf(path, sizeof(path), "%s/users", dir);
   (void) mkdir(path, 0700);
   snprintf(path, sizeof(path), "%s/users/legacy-done", dir);
   CHECK(symlink("legacy-done", path) == 0);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(!cobalt_userdata_legacy_files_held());
   snprintf(path, sizeof(path), "%s/users/legacy-quarantine", dir);
   CHECK(stat(path, &st) != 0);
}

/* The claim says who took the older files over, not who wrote them: one written
 * since is neither taken nor wiped. */
static void
test_userdata_rewritten_after_claim(const char *root)
{
   begin("per-user storage: an older sign-in written since the claim is left alone");
   char dir[512];
   char path[1024];

   /* Whichever file was stuck, and whether or not the marks can be written. */
   const char *const stuck[] = { "device.key", "session.dat" };
   for (int i = 0; i < 4; i++) {
      char name[32];
      snprintf(name, sizeof(name), "rewritten-%d", i);
      half_taken(root, name, stuck[i % 2], dir, sizeof(dir));
      put_file(dir, "session.dat", "another user's session");
      if (i % 2 == 0) {
         put_file(dir, "device.key", "their key");
      }
      cobalt_userdata_set_marks_fail_for_test(i >= 2);
      CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
      CHECK(cobalt_userdata_legacy_held());
      CHECK(!cobalt_userdata_legacy_may_return());
      CHECK(!cobalt_session_store_exists());
      CHECK(cobalt_session_store_sign_out() == COBALT_SIGN_OUT_LEGACY_HELD);
      CHECK(reads_as(dir, "session.dat", "another user's session"));
      if (i % 2 == 0) {
         CHECK(reads_as(dir, "device.key", "their key"));
      }
      cobalt_userdata_set_marks_fail_for_test(false);
   }

   /* Nothing else of theirs moves either: a queue would post as the claimant. */
   half_taken(root, "rewritten-queue", "device.key", dir, sizeof(dir));
   put_file(dir, "session.dat", "another user's session");
   put_file(dir, "queue.dat", "their queued posts");
   put_file(dir, "drafts.dat", "their drafts");
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(reads_as(dir, "queue.dat", "their queued posts"));
   CHECK(reads_as(dir, "drafts.dat", "their drafts"));
   CHECK(!have_file(dir, "users/0/queue.dat"));
   CHECK(!have_file(dir, "users/0/drafts.dat"));
   CHECK(!have_file(dir, "users/legacy-done"));
   /* Nor once the rewritten sign-in has gone. */
   snprintf(path, sizeof(path), "%s/session.dat", dir);
   CHECK(remove(path) == 0);
   snprintf(path, sizeof(path), "%s/device.key", dir);
   CHECK(remove(path) == 0);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(reads_as(dir, "queue.dat", "their queued posts"));
   CHECK(!have_file(dir, "users/0/queue.dat"));

   /* The sign-in moved, a later file did not, and someone else signed in. */
   fresh_userdata_root(root, "rewritten-after-signin", dir, sizeof(dir));
   make_older_signin(dir, "older.test");
   put_file(dir, "queue.dat", "older queue");
   s_refuse_name = "queue.dat";
   cobalt_userdata_set_rename_for_test(refusing_rename);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   cobalt_userdata_set_rename_for_test(NULL);
   CHECK(have_file(dir, "users/legacy-signin-over"));
   put_file(dir, "session.dat", "another user's session");
   put_file(dir, "queue.dat", "their queued posts");
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(reads_as(dir, "queue.dat", "their queued posts"));
   CHECK(!have_file(dir, "users/0/queue.dat"));
   CHECK(!have_file(dir, "users/legacy-done"));

   /* A key left after a rewritten sign-in went is not wiped either. */
   half_taken(root, "rewritten-key", "device.key", dir, sizeof(dir));
   put_file(dir, "session.dat", "another user's session");
   put_file(dir, "device.key", "their key");
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   snprintf(path, sizeof(path), "%s/session.dat", dir);
   CHECK(remove(path) == 0);
   CHECK(cobalt_session_store_sign_out() == COBALT_SIGN_OUT_LEGACY_HELD);
   CHECK(reads_as(dir, "device.key", "their key"));

   /* A claim with no record stays held on every start, with no sign-in too. */
   fresh_userdata_root(root, "unprinted-queue", dir, sizeof(dir));
   make_dir(dir, "users");
   char old_claim[64];
   snprintf(old_claim, sizeof(old_claim), "cobalt-claim 1 %08x\n",
            (unsigned) TEST_USER_A);
   put_file(dir, "users/legacy-claim", old_claim);
   put_file(dir, "queue.dat", "older queue");
   for (int i = 0; i < 2; i++) {
      CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
      CHECK(!have_file(dir, "users/0/queue.dat"));
   }

   /* Rewritten between start-up and signing out. */
   half_taken(root, "rewritten-later", "device.key", dir, sizeof(dir));
   put_file(dir, "session.dat", "another user's session");
   CHECK(cobalt_session_store_sign_out() == COBALT_SIGN_OUT_LEGACY_HELD);
   CHECK(reads_as(dir, "session.dat", "another user's session"));
   CHECK(have_file(dir, "device.key"));

   /* An unfinished save that was not there when claimed. */
   half_taken(root, "added-tmp", "device.key", dir, sizeof(dir));
   put_file(dir, "session.dat.tmp", "written since");
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(!cobalt_session_store_exists());
   CHECK(cobalt_session_store_sign_out() == COBALT_SIGN_OUT_LEGACY_HELD);
   CHECK(reads_as(dir, "session.dat.tmp", "written since"));
   CHECK(have_file(dir, "session.dat"));

   /* One written after the claimed one had already moved. */
   fresh_userdata_root(root, "tmp-again", dir, sizeof(dir));
   make_older_signin(dir, "older.test");
   put_file(dir, "session.dat.tmp", "half a save");
   s_refuse_name = "session.dat";
   cobalt_userdata_set_rename_for_test(refusing_rename);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   cobalt_userdata_set_rename_for_test(NULL);
   CHECK(have_file(dir, "users/0/session.dat.tmp"));
   put_file(dir, "session.dat.tmp", "written since");
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(cobalt_userdata_legacy_held());
   CHECK(reads_as(dir, "session.dat.tmp", "written since"));
   CHECK(have_file(dir, "session.dat"));

   /* With nothing rewritten, the moved one does not stop its owner wiping. */
   fresh_userdata_root(root, "tmp-gone", dir, sizeof(dir));
   make_older_signin(dir, "older.test");
   put_file(dir, "session.dat.tmp", "half a save");
   s_refuse_name = "session.dat";
   cobalt_userdata_set_rename_for_test(refusing_rename);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   cobalt_userdata_set_rename_for_test(NULL);
   CHECK(cobalt_session_store_sign_out() == COBALT_SIGN_OUT_DONE);
   CHECK(!have_file(dir, "session.dat"));

   /* A new key alone is enough, and stays enough once the session has gone:
    * it is neither moved into the profile nor wiped. */
   half_taken(root, "new-key", "session.dat", dir, sizeof(dir));
   put_file(dir, "device.key", "their key");
   snprintf(path, sizeof(path), "%s/session.dat", dir);
   CHECK(remove(path) == 0);
   for (int i = 0; i < 2; i++) {
      CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
      CHECK(reads_as(dir, "device.key", "their key"));
      CHECK(cobalt_userdata_legacy_held());
   }
   CHECK(cobalt_session_store_sign_out() == COBALT_SIGN_OUT_LEGACY_HELD);
   CHECK(reads_as(dir, "device.key", "their key"));

   /* Beside the claimed session, it does not replace the profile's own key. */
   half_taken(root, "new-key-beside", "session.dat", dir, sizeof(dir));
   put_file(dir, "device.key", "their key");
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(reads_as(dir, "device.key", "their key"));
   CHECK(have_file(dir, "session.dat"));
   CHECK(have_file(dir, "users/0/device.key"));

   /* A claim from before files were recorded proves nothing about them. */
   half_taken(root, "unprinted", "device.key", dir, sizeof(dir));
   char claim[64];
   snprintf(claim, sizeof(claim), "cobalt-claim 1 %08x\n", (unsigned) TEST_USER_A);
   put_file(dir, "users/legacy-claim", claim);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(cobalt_userdata_legacy_held());
   CHECK(!cobalt_session_store_exists());
   CHECK(cobalt_session_store_sign_out() == COBALT_SIGN_OUT_LEGACY_HELD);
   CHECK(older_intact(dir));

   /* The files cannot be read now. */
   half_taken(root, "unreadable", "device.key", dir, sizeof(dir));
   snprintf(path, sizeof(path), "%s/session.dat", dir);
   CHECK(chmod(path, 0000) == 0);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(cobalt_userdata_legacy_held());
   CHECK(cobalt_session_store_sign_out() == COBALT_SIGN_OUT_LEGACY_HELD);
   CHECK(chmod(path, 0600) == 0);
   CHECK(older_intact(dir));

   /* Nor when the claim is made: nobody is named, and nothing moves. */
   fresh_userdata_root(root, "unreadable-claim", dir, sizeof(dir));
   make_older_signin(dir, "older.test");
   snprintf(path, sizeof(path), "%s/session.dat", dir);
   CHECK(chmod(path, 0000) == 0);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(chmod(path, 0600) == 0);
   CHECK(!have_file(dir, "users/legacy-claim"));
   CHECK(cobalt_userdata_legacy_held());
   CHECK(older_intact(dir));
   /* A later start, with the card reading again, does not take it over. */
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(!cobalt_session_store_exists());
   CHECK(cobalt_userdata_legacy_held());
   CHECK(older_intact(dir));
}

/* Marks that will not write, on a sign-in proven to be this user's. */
static void
test_userdata_unwritable_marks(const char *root)
{
   begin("per-user storage: a mark that cannot be written");
   char dir[512];
   char path[1024];

   /* Signing out still wipes it, and nothing comes back. */
   half_taken(root, "nomark-wipe", "device.key", dir, sizeof(dir));
   cobalt_userdata_set_marks_fail_for_test(true);
   CHECK(cobalt_session_store_sign_out() == COBALT_SIGN_OUT_DONE);
   CHECK(!have_file(dir, "session.dat"));
   CHECK(!have_file(dir, "device.key"));
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(!cobalt_session_store_exists());
   cobalt_userdata_set_marks_fail_for_test(false);

   /* If the wipe fails too, that is what is reported. */
   half_taken(root, "nomark-stuck", "device.key", dir, sizeof(dir));
   snprintf(path, sizeof(path), "%s/session.dat", dir);
   cobalt_userdata_set_marks_fail_for_test(true);
   CHECK(chmod(path, 0400) == 0);
   CHECK(cobalt_session_store_sign_out() == COBALT_SIGN_OUT_FAILED);
   CHECK(chmod(path, 0600) == 0);
   cobalt_userdata_set_marks_fail_for_test(false);

   /* Not knowing whether a change was seen, with no mark to be had, is said. */
   half_taken(root, "nomark-unknown", "device.key", dir, sizeof(dir));
   snprintf(path, sizeof(path), "%s/users/legacy-changed", dir);
   CHECK(symlink("legacy-changed", path) == 0);
   cobalt_userdata_set_marks_fail_for_test(true);
   CHECK(cobalt_session_store_sign_out() == COBALT_SIGN_OUT_LEGACY_UNSAFE);
   CHECK(older_intact(dir));
   cobalt_userdata_set_marks_fail_for_test(false);
   CHECK(remove(path) == 0);

   /* A newer sign-in that cannot be recorded as replacing it is said. */
   half_taken(root, "nomark-replace", "session.dat", dir, sizeof(dir));
   CHECK(!cobalt_userdata_legacy_may_return());
   cobalt_userdata_set_marks_fail_for_test(true);
   sign_in("fresh.test");
   cobalt_userdata_supersede_legacy();
   CHECK(cobalt_userdata_legacy_may_return());
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(cobalt_userdata_legacy_may_return()); /* found again at start-up */
   CHECK(signed_in_as("fresh.test"));
   CHECK(have_file(dir, "session.dat"));

   /* A mark the card will not report on does not end the warning. */
   snprintf(path, sizeof(path), "%s/users/0/legacy-refused", dir);
   CHECK(symlink("legacy-refused", path) == 0);
   cobalt_userdata_refresh_held();
   CHECK(cobalt_userdata_legacy_may_return());
   CHECK(remove(path) == 0);

   /* Once the mark can be written after all, it cannot come back. */
   cobalt_userdata_set_marks_fail_for_test(false);
   cobalt_userdata_supersede_legacy();
   CHECK(!cobalt_userdata_legacy_may_return());
   CHECK(cobalt_userdata_legacy_held());

   /* Signing out wipes it, and the warning goes with it. */
   half_taken(root, "nomark-gone", "session.dat", dir, sizeof(dir));
   cobalt_userdata_set_marks_fail_for_test(true);
   sign_in("fresh.test");
   cobalt_userdata_supersede_legacy();
   CHECK(cobalt_userdata_legacy_may_return());
   CHECK(cobalt_session_store_sign_out() == COBALT_SIGN_OUT_DONE);
   CHECK(!cobalt_userdata_legacy_may_return());
   cobalt_userdata_set_marks_fail_for_test(false);

   /* A wipe that got part way can be finished; an emptied file is not one. */
   for (int i = 0; i < 2; i++) {
      half_taken(root, i ? "emptied" : "zeroed", "device.key", dir, sizeof(dir));
      snprintf(path, sizeof(path), "%s/session.dat", dir);
      FILE *f = fopen(path, "r+b");
      CHECK(f != NULL);
      static const char zeros[16];
      CHECK(f && fwrite(zeros, 1, sizeof(zeros), f) == sizeof(zeros));
      if (f) {
         fclose(f);
      }
      if (i) {
         put_file(dir, "session.dat", "");
      }
      CHECK(cobalt_session_store_sign_out() ==
            (i ? COBALT_SIGN_OUT_LEGACY_HELD : COBALT_SIGN_OUT_DONE));
      CHECK(have_file(dir, "session.dat") == (i != 0));
   }
}


static long
slurp(const char *dir, const char *rel, char out[SLURP_MAX])
{
   char path[1024];
   snprintf(path, sizeof(path), "%s/%s", dir, rel);
   FILE *f = fopen(path, "rb");
   if (!f) {
      return -1;
   }
   const size_t n = fread(out, 1, SLURP_MAX, f);
   fclose(f);
   return n < SLURP_MAX ? (long) n : -1; /* -1: did not fit */
}

static void
spill(const char *dir, const char *rel, const char *bytes, long n)
{
   char path[1024];
   snprintf(path, sizeof(path), "%s/%s", dir, rel);
   FILE *f = fopen(path, "wb");
   CHECK(f != NULL);
   if (f) {
      CHECK(n > 0 && fwrite(bytes, 1, (size_t) n, f) == (size_t) n);
      fclose(f);
   }
}

/* The good key is in the profile, and somebody else's is in the data directory
 * beside the older session. */
static void
test_userdata_keeps_sealing_key(const char *root)
{
   begin("per-user storage: the key that opens a waiting session is kept");
   char dir[512];
   char path[1024];
   half_taken(root, "sealing-key", "session.dat", dir, sizeof(dir));
   put_file(dir, "device.key", "their key");

   /* A sign-in that fails and is cleared, then a sign-out, both keep it. */
   sign_in("rejected.test");
   CHECK(cobalt_session_store_clear());
   CHECK(have_file(dir, "users/0/device.key"));
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(cobalt_session_store_sign_out() == COBALT_SIGN_OUT_LEGACY_HELD);
   CHECK(have_file(dir, "users/0/device.key"));
   CHECK(have_file(dir, "session.dat"));

   /* The documented recovery: the first try picks up the other key. */
   static char keep_session[SLURP_MAX];
   static char keep_key[SLURP_MAX];
   const long session_size = slurp(dir, "session.dat", keep_session);
   const long key_size = slurp(dir, "users/0/device.key", keep_key);
   CHECK(session_size > 0 && key_size > 0);
   snprintf(path, sizeof(path), "%s/users/legacy-claim", dir);
   CHECK(remove(path) == 0);
   snprintf(path, sizeof(path), "%s/users/legacy-changed", dir);
   (void) rmdir(path);
   snprintf(path, sizeof(path), "%s/users/legacy-quarantine", dir);
   (void) rmdir(path);
   snprintf(path, sizeof(path), "%s/users/0/legacy-refused", dir);
   (void) rmdir(path);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(!signed_in_as("older.test"));
   CHECK(cobalt_session_store_clear());

   /* Then the pair, put straight into the profile from the copy. */
   spill(dir, "users/0/session.dat", keep_session, session_size);
   spill(dir, "users/0/device.key", keep_key, key_size);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(signed_in_as("older.test"));

   /* A zeroed key is replaced even while a session waits: what was sealed
    * under zeros opens without it. */
   half_taken(root, "sealing-zeros", "session.dat", dir, sizeof(dir));
   static const char ZEROS[32];
   spill(dir, "users/0/device.key", ZEROS, sizeof(ZEROS));
   spill(dir, "users/0/session.dat", (const char *) SEALED, sizeof(SEALED));
   static char now_key[SLURP_MAX];
   CHECK(cobalt_session_store_reseal());
   CHECK(slurp(dir, "users/0/device.key", now_key) == sizeof(ZEROS) &&
         memcmp(now_key, ZEROS, sizeof(ZEROS)) != 0);
   CHECK(signed_in_as("someone.bsky.social"));

   /* A full card: the key file stays for the waiting session, which would not
    * open with none. */
   half_taken(root, "sealing-full", "session.dat", dir, sizeof(dir));
   spill(dir, "users/0/device.key", ZEROS, sizeof(ZEROS));
   cobalt_stored_session next;
   fill_session(&next);
   struct rlimit limit;
   CHECK(getrlimit(RLIMIT_FSIZE, &limit) == 0);
   struct rlimit none = limit;
   none.rlim_cur = 0;
   (void) fflush(NULL);
   void (*on_full)(int) = signal(SIGXFSZ, SIG_IGN);
   const int limited = setrlimit(RLIMIT_FSIZE, &none);
   const bool saved = cobalt_session_store_save(&next);
   const int restored = setrlimit(RLIMIT_FSIZE, &limit);
   (void) signal(SIGXFSZ, on_full);
   clearerr(stdout);
   CHECK(limited == 0 && restored == 0 && !saved);
   CHECK(have_file(dir, "users/0/device.key"));
}

static bool
same_bytes(const char *dir, const char *rel, const char *bytes, long n)
{
   static char now[SLURP_MAX];
   return n > 0 && slurp(dir, rel, now) == n && memcmp(now, bytes, (size_t) n) == 0;
}

/* The unfinished save will not move, and the session will not move back. */
static int
refusing_return(const char *from, const char *to)
{
   const size_t n = strlen(from);
   static const char *const REFUSED[] = { "session.dat.tmp", "kept-0/session.dat" };
   for (int i = 0; i < 2; i++) {
      const size_t m = strlen(REFUSED[i]);
      if (n >= m && strcmp(from + n - m, REFUSED[i]) == 0) {
         return -1;
      }
   }
   return rename(from, to);
}

/* A recovery that picks up the wrong key: nothing it moved may be erased. */
static void
test_userdata_keeps_unreadable(const char *root)
{
   begin("per-user storage: a session that cannot be read is kept, not erased");
   char dir[512];
   char path[1024];
   static char session[SLURP_MAX];
   static char key[SLURP_MAX];
   half_taken(root, "kept", "session.dat", dir, sizeof(dir));
   put_file(dir, "device.key", "their key");
   const long session_size = slurp(dir, "session.dat", session);
   const long key_size = slurp(dir, "users/0/device.key", key);
   snprintf(path, sizeof(path), "%s/users/legacy-claim", dir);
   CHECK(remove(path) == 0);
   snprintf(path, sizeof(path), "%s/users/legacy-changed", dir);
   (void) rmdir(path);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(same_bytes(dir, "users/0/kept-0/device.key", key, key_size));

   /* The automatic clear that follows a failed resume. */
   CHECK(!signed_in_as("older.test"));
   CHECK(cobalt_session_store_clear());
   CHECK(!cobalt_session_store_exists());
   CHECK(reads_as(dir, "users/0/kept-1/device.key", "their key"));
   CHECK(same_bytes(dir, "users/0/kept-1/session.dat", session, session_size));
   CHECK(same_bytes(dir, "users/0/kept-0/device.key", key, key_size));

   /* Signing out leaves what was kept, and says something was left. */
   sign_in("fresh.test");
   CHECK(cobalt_session_store_sign_out() == COBALT_SIGN_OUT_KEPT);
   CHECK(!cobalt_session_store_exists());
   CHECK(have_file(dir, "users/0/kept-1/session.dat"));

   /* A sign-in that can be read is still erased. */
   fresh_userdata_root(root, "kept-none", dir, sizeof(dir));
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   sign_in("fresh.test");
   CHECK(cobalt_session_store_clear());
   CHECK(!have_file(dir, "users/0/session.dat"));
   CHECK(!have_file(dir, "users/0/device.key"));
   CHECK(!have_file(dir, "users/0/kept-0/session.dat"));

   /* With no folder left to keep it in, it stays where it is. */
   for (int i = 0; i < 9; i++) {
      put_file(dir, "users/0/session.dat", "cannot be read");
      CHECK(cobalt_session_store_clear() == (i < 8));
   }
   CHECK(reads_as(dir, "users/0/session.dat", "cannot be read"));
   /* Nor does a new sign-in write over it. */
   cobalt_stored_session next;
   fill_session(&next);
   CHECK(!cobalt_session_store_save(&next));
   CHECK(reads_as(dir, "users/0/session.dat", "cannot be read"));

   /* A sign-in over one that cannot be read keeps it first. */
   fresh_userdata_root(root, "kept-save", dir, sizeof(dir));
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   put_file(dir, "users/0/session.dat", "cannot be read");
   sign_in("fresh.test");
   CHECK(reads_as(dir, "users/0/kept-0/session.dat", "cannot be read"));
   CHECK(signed_in_as("fresh.test"));

   /* A key that must stay for an older session is copied beside it too. */
   half_taken(root, "kept-shared", "session.dat", dir, sizeof(dir));
   const long shared_size = slurp(dir, "users/0/device.key", key);
   put_file(dir, "users/0/session.dat", "cannot be read");
   CHECK(cobalt_session_store_clear());
   CHECK(same_bytes(dir, "users/0/device.key", key, shared_size));
   CHECK(same_bytes(dir, "users/0/kept-0/device.key", key, shared_size));
   CHECK(reads_as(dir, "users/0/kept-0/session.dat", "cannot be read"));

   /* A move that fails puts back what had moved, and uses no folder. */
   fresh_userdata_root(root, "kept-fail", dir, sizeof(dir));
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   put_file(dir, "users/0/session.dat", "cannot be read");
   put_file(dir, "users/0/device.key", "a key");
   put_file(dir, "users/0/session.dat.tmp", "nor this");
   snprintf(path, sizeof(path), "%s/users/0/session.dat.tmp", dir);
   CHECK(chmod(path, 0000) == 0);
   s_refuse_name = "session.dat.tmp";
   cobalt_userdata_set_rename_for_test(refusing_rename);
   CHECK(!cobalt_session_store_clear());
   CHECK(reads_as(dir, "users/0/session.dat", "cannot be read"));
   CHECK(reads_as(dir, "users/0/device.key", "a key"));
   struct stat st;
   CHECK(stat(path, &st) == 0); /* unreadable, so not have_file() */
   snprintf(path, sizeof(path), "%s/users/0/kept-0", dir);
   CHECK(stat(path, &st) != 0);

   /* One that cannot be read is still moved where the card will rename it. */
   cobalt_userdata_set_rename_for_test(NULL);
   CHECK(cobalt_session_store_clear());
   snprintf(path, sizeof(path), "%s/users/0/kept-0/session.dat.tmp", dir);
   CHECK(stat(path, &st) == 0);
   CHECK(reads_as(dir, "users/0/kept-0/device.key", "a key"));

   /* And a card that will not rename has it copied. */
   put_file(dir, "users/0/session.dat", "cannot be read either");
   put_file(dir, "users/0/device.key", "another key");
   s_refuse_name = "session.dat";
   cobalt_userdata_set_rename_for_test(refusing_rename);
   CHECK(cobalt_session_store_clear());
   cobalt_userdata_set_rename_for_test(NULL);
   CHECK(reads_as(dir, "users/0/kept-1/session.dat", "cannot be read either"));
   CHECK(reads_as(dir, "users/0/kept-1/device.key", "another key"));
   CHECK(!have_file(dir, "users/0/session.dat"));

   /* A restore that fails stops there: the key does not go back without its
    * session, for a later sign-out to erase. */
   fresh_userdata_root(root, "kept-stuck", dir, sizeof(dir));
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   put_file(dir, "users/0/session.dat", "cannot be read");
   put_file(dir, "users/0/device.key", "a key");
   put_file(dir, "users/0/session.dat.tmp", "nor this");
   char stuck[1024];
   snprintf(stuck, sizeof(stuck), "%s/users/0/session.dat", dir);
   CHECK(chmod(stuck, 0000) == 0);
   snprintf(path, sizeof(path), "%s/users/0/session.dat.tmp", dir);
   CHECK(chmod(path, 0000) == 0);
   cobalt_userdata_set_rename_for_test(refusing_return);
   CHECK(!cobalt_session_store_clear());
   cobalt_userdata_set_rename_for_test(NULL);
   CHECK(!have_file(dir, "users/0/device.key"));
   CHECK(reads_as(dir, "users/0/kept-0/device.key", "a key"));
   snprintf(path, sizeof(path), "%s/users/0/kept-0/session.dat", dir);
   CHECK(stat(path, &st) == 0);

   /* A folder holding only what was kept is still somebody's. */
   snprintf(path, sizeof(path), "%s/users/0/session.dat.tmp", dir);
   CHECK(chmod(path, 0600) == 0 && remove(path) == 0);
   snprintf(path, sizeof(path), "%s/users/0/owner", dir);
   CHECK(remove(path) == 0);
   CHECK(cobalt_userdata_init(TEST_USER_B) == COBALT_USERDATA_READY);
   CHECK(cobalt_userdata_profile() == 1);
}

/* A wipe that was cut short leaves zeros. That is no sign-in to move in. */
static void
test_userdata_leaves_wiped(const char *root)
{
   begin("per-user storage: a part-wiped session is not moved in");
   char dir[512];
   static const char zeros[64];
   fresh_userdata_root(root, "wiped", dir, sizeof(dir));
   make_older_signin(dir, "older.test");
   spill(dir, "session.dat", zeros, sizeof(zeros));
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(have_file(dir, "session.dat"));
   CHECK(!have_file(dir, "users/0/session.dat"));
   CHECK(!cobalt_session_store_exists());
   /* Signing out finishes the wipe. */
   CHECK(cobalt_session_store_sign_out() == COBALT_SIGN_OUT_DONE);
   CHECK(!have_file(dir, "session.dat"));

   /* Nor does a part-wiped unfinished save hold the session behind it back. */
   fresh_userdata_root(root, "wiped-tmp", dir, sizeof(dir));
   make_older_signin(dir, "older.test");
   spill(dir, "session.dat.tmp", zeros, sizeof(zeros));
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(have_file(dir, "session.dat.tmp"));
   CHECK(!have_file(dir, "users/0/session.dat.tmp"));
   CHECK(signed_in_as("older.test"));

   /* Nor is it an older sign-in that a newer one replaces, or one held. */
   fresh_userdata_root(root, "wiped-own", dir, sizeof(dir));
   make_older_signin(dir, "older.test");
   spill(dir, "session.dat", zeros, sizeof(zeros));
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   sign_in("fresh.test");
   cobalt_userdata_supersede_legacy();
   CHECK(!cobalt_userdata_legacy_held());
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(!cobalt_userdata_legacy_held());
   char mark[1024];
   struct stat st;
   snprintf(mark, sizeof(mark), "%s/users/0/legacy-refused", dir);
   CHECK(stat(mark, &st) != 0);
   CHECK(cobalt_session_store_sign_out() == COBALT_SIGN_OUT_DONE);
   CHECK(!have_file(dir, "session.dat"));
}

/* A card that will not rename, and a save cut short. */
static void
test_userdata_leftovers(const char *root)
{
   begin("per-user storage: what cards and power cuts leave behind");
   char dir[512];
   char path[1024];
   char shadow[1024];

   /* Where the card will not rename, keeping one aside copies it and removes
    * the original: the original is never written over. */
   fresh_userdata_root(root, "no-rename", dir, sizeof(dir));
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   put_file(dir, "users/0/session.dat", "cannot be read");
   snprintf(path, sizeof(path), "%s/users/0/session.dat", dir);
   snprintf(shadow, sizeof(shadow), "%s/shadow", dir);
   CHECK(link(path, shadow) == 0); /* a second name for the same bytes */
   s_refuse_name = "session.dat";
   cobalt_userdata_set_rename_for_test(refusing_rename);
   sign_in("fresh.test");
   cobalt_userdata_set_rename_for_test(NULL);
   CHECK(reads_as(dir, "users/0/kept-0/session.dat", "cannot be read"));
   CHECK(reads_as(dir, "shadow", "cannot be read"));
   CHECK(signed_in_as("fresh.test"));

   /* An unfinished save with no session is kept, and sign-out says so. */
   fresh_userdata_root(root, "tmp-only", dir, sizeof(dir));
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   put_file(dir, "users/0/session.dat.tmp", "half a save");
   sign_in("fresh.test");
   CHECK(reads_as(dir, "users/0/kept-0/session.dat.tmp", "half a save"));
   CHECK(cobalt_session_store_sign_out() == COBALT_SIGN_OUT_KEPT);
   CHECK(have_file(dir, "users/0/kept-0/session.dat.tmp"));
}

/* Keeping one through a sign-out would leave the user not signed out. */
static void
test_userdata_signout_erases_unreadable(const char *root)
{
   begin("per-user storage: signing out erases an unreadable session");
   char dir[512];
   /* With room to keep it, and with none. */
   for (int full = 0; full < 2; full++) {
      fresh_userdata_root(root, full ? "out-full" : "out", dir, sizeof(dir));
      CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
      for (int i = 0; full && i < 8; i++) {
         put_file(dir, "users/0/session.dat", "kept earlier");
         CHECK(cobalt_session_store_clear());
      }
      put_file(dir, "users/0/session.dat", "cannot be read");
      put_file(dir, "users/0/session.dat.tmp", "nor this");
      put_file(dir, "users/0/device.key", "a key");
      CHECK(cobalt_session_store_sign_out() ==
            (full ? COBALT_SIGN_OUT_KEPT : COBALT_SIGN_OUT_DONE));
      CHECK(!have_file(dir, "users/0/session.dat"));
      CHECK(!have_file(dir, "users/0/session.dat.tmp"));
      CHECK(!have_file(dir, "users/0/device.key"));
      /* What was kept earlier is not touched. */
      CHECK(have_file(dir, "users/0/kept-0/session.dat") == (full != 0));
      CHECK(have_file(dir, "users/0/kept-7/session.dat") == (full != 0));
   }
}

/* The older key is zeros and the user already has a key of their own. */
static void
test_userdata_zeroed_older_key(const char *root)
{
   begin("per-user storage: a zeroed older key does not displace a good one");
   static const char ZEROS[32];
   static const char OTHER[] = "another key, thirty-two bytes ok";
   static char now[SLURP_MAX];
   static char own[SLURP_MAX];
   static char half[32];
   char dir[512];
   /* What opens the older session: the user's own key, nothing (finished or
    * not), or the zeros. Last, a key only half zeroed is still a key. */
   enum { OWN, NOTHING, UNFINISHED, THE_ZEROS, HALF, CASES };
   static const char *const NAMES[CASES] = { "zeros-own", "zeros-neither",
                                             "zeros-tmp", "zeros-open",
                                             "zeros-half" };
   memcpy(half + 16, OTHER, 16);
   for (int kind = OWN; kind < CASES; kind++) {
      fresh_userdata_root(root, NAMES[kind], dir, sizeof(dir));
      make_older_signin(dir, "older.test");
      const long own_size = slurp(dir, "device.key", own);
      CHECK(own_size == 32);
      spill(dir, "device.key", kind == HALF ? half : ZEROS, sizeof(ZEROS));
      if (kind == THE_ZEROS) {
         spill(dir, "session.dat", (const char *) SEALED, sizeof(SEALED));
      }
      if (kind == UNFINISHED) {
         char from[768];
         char to[768];
         snprintf(from, sizeof(from), "%s/session.dat", dir);
         snprintf(to, sizeof(to), "%s/session.dat.tmp", dir);
         CHECK(rename(from, to) == 0);
      }
      s_refuse_name = "device.key";
      cobalt_userdata_set_rename_for_test(refusing_rename);
      CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
      cobalt_userdata_set_rename_for_test(NULL);
      if (kind == OWN) {
         spill(dir, "users/0/device.key", own, own_size);
      } else {
         spill(dir, "users/0/device.key", OTHER, 32);
      }
      const char *saved = kind == UNFINISHED ? "users/0/session.dat.tmp"
                                             : "users/0/session.dat";
      for (int again = 0; again < 2; again++) {
         CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
         CHECK(!have_file(dir, "device.key"));
         CHECK(!have_file(dir, "session.dat"));
         CHECK(!have_file(dir, "session.dat.tmp"));
         CHECK(have_file(dir, saved));
      }

      if (kind == THE_ZEROS || kind == HALF) {
         CHECK(reads_as(dir, "users/0/kept-0/device.key", OTHER));
         CHECK(slurp(dir, "users/0/device.key", now) == 32);
         CHECK(memcmp(now, kind == HALF ? half : ZEROS, 32) == 0);
         if (kind == THE_ZEROS) {
            CHECK(signed_in_as("someone.bsky.social"));
         }
         continue;
      }
      CHECK(!have_file(dir, "users/0/kept-0/device.key"));
      CHECK(slurp(dir, "users/0/device.key", now) == 32);
      CHECK(memcmp(now, kind == OWN ? own : OTHER, 32) == 0);
      if (kind == OWN) {
         CHECK(signed_in_as("older.test"));
      } else {
         /* The clear after a failed resume keeps both together. */
         CHECK(!signed_in_as("older.test"));
         CHECK(cobalt_session_store_clear());
         CHECK(have_file(dir, kind == UNFINISHED
                                 ? "users/0/kept-0/session.dat.tmp"
                                 : "users/0/kept-0/session.dat"));
         CHECK(reads_as(dir, "users/0/kept-0/device.key", OTHER));
      }
   }

   /* A read the card refuses is not an answer, so no key is removed on it. */
   char path[768];
   fresh_userdata_root(root, "zeros-probe", dir, sizeof(dir));
   snprintf(path, sizeof(path), "%s/absent", dir);
   CHECK(cobalt_session_store_zeros_open(path) == 0);
   spill(dir, "junk", "junk", 4);
   snprintf(path, sizeof(path), "%s/junk", dir);
   CHECK(cobalt_session_store_zeros_open(path) == 0);
   spill(dir, "sealed", (const char *) SEALED, sizeof(SEALED));
   snprintf(path, sizeof(path), "%s/sealed", dir);
   CHECK(cobalt_session_store_zeros_open(path) == 1);
   snprintf(path, sizeof(path), "%s/refused", dir);
   CHECK(mkdir(path, 0700) == 0); /* opens, then will not be read */
   CHECK(cobalt_session_store_zeros_open(path) == -1);

   /* With every kept folder used, an unreadable session stays where it is. */
   fresh_userdata_root(root, "zeros-full", dir, sizeof(dir));
   make_older_signin(dir, "older.test");
   spill(dir, "device.key", ZEROS, sizeof(ZEROS));
   s_refuse_name = "device.key";
   cobalt_userdata_set_rename_for_test(refusing_rename);
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   cobalt_userdata_set_rename_for_test(NULL);
   spill(dir, "users/0/device.key", OTHER, 32);
   for (int k = 0; k < 8; k++) {
      snprintf(path, sizeof(path), "%s/users/0/kept-%d", dir, k);
      CHECK(mkdir(path, 0700) == 0);
   }
   CHECK(cobalt_userdata_init(TEST_USER_A) == COBALT_USERDATA_READY);
   CHECK(have_file(dir, "device.key"));
   CHECK(have_file(dir, "session.dat"));
   CHECK(!have_file(dir, "users/0/session.dat"));
   CHECK(slurp(dir, "users/0/device.key", now) == 32 &&
         memcmp(now, OTHER, 32) == 0);
}

static void
test_userdata(const char *root)
{
   test_userdata_users_are_separate(root);
   test_userdata_zeroed_older_key(root);
   test_userdata_adopts_once(root);
   test_userdata_fresh_install_claims(root);
   test_userdata_interrupted_adoption(root);
   test_userdata_signout_while_pending(root);
   test_userdata_unknown_user(root);
   test_userdata_does_not_take_another_directory(root);
   test_userdata_unverified_signin(root);
   test_userdata_automatic_failure_leaves_older(root);
   test_userdata_signout_cannot_resurrect(root);
   test_userdata_takeover_ends(root);
   test_userdata_half_moved_unfinished_save(root);
   test_userdata_unfinished_save_goes_first(root);
   test_userdata_adopts_unfinished_save(root);
   test_userdata_key_of_unfinished_save(root);
   test_userdata_stranded_key(root);
   test_userdata_rewritten_after_claim(root);
   test_userdata_unwritable_marks(root);
   test_userdata_files_held(root);
   test_userdata_files_written_after_claim(root);
   test_userdata_unclaimed_files_held(root);
   test_userdata_unknown_done_held(root);
   test_userdata_keeps_sealing_key(root);
   test_userdata_keeps_unreadable(root);
   test_userdata_leaves_wiped(root);
   test_userdata_leftovers(root);
   test_userdata_signout_erases_unreadable(root);

   /* Back to the directory and user the other tests use. */
   cobalt_test_set_root(root);
   CHECK(cobalt_userdata_init(TEST_USER) == COBALT_USERDATA_READY);
}

int
main(int argc, char **argv)
{
   const char *root = (argc > 1) ? argv[1] : "build-test-scratch";

   if (getenv("COBALT_TEST_VERBOSE")) {
      cobalt_test_log_verbose(1);
   }
   cobalt_test_set_root(root);

   /* Start from a clean slate so a previous run cannot mask a failure. */
   char path[512];
   const char *const stale[] = { "session.dat", "device.key",
                                 "users/0/session.dat", "users/0/device.key" };
   for (size_t i = 0; i < sizeof(stale) / sizeof(stale[0]); i++) {
      snprintf(path, sizeof(path), "%s/%s", root, stale[i]);
      remove(path);
   }
   /* The stores are per console user; the tests run as this one. */
   CHECK(cobalt_userdata_init(TEST_USER) == COBALT_USERDATA_READY);
   CHECK(cobalt_userdata_profile() == 0);

   printf("cobalt host tests\n");

   test_normalise_service();
   test_rng();
   test_session_store_roundtrip(root);
   test_session_store_zeroed_key(root);
   test_session_store_unflushed_reseal(root);
   test_session_store_copy_read_error(root);
   test_session_store_clear(root);
   test_session_store_rejects_damage(root);
   test_session_store_needs_entropy();
   test_session_store_oauth(root);
   test_signin_oauth_handle();
   test_userdata(root);
   test_memreport();
   test_keyboard_typing();
   test_keyboard_multiline();
   test_keyboard_bounds();
   test_keyboard_multibyte();
   test_keyboard_display();
   test_feed_text();
   test_feed_counts();
   test_feed_embeds();
   test_feed_link_domain();
   test_external_cards();
   test_video_duration_format();
   test_video_master_variant();
   test_video_master_fetch_count();
   test_prefs();
   test_entropy_gather(root);
   test_entropy_boot_seed(root);
   test_entropy_provisioning(root);
   test_actor_list_remove();
   test_interactions();
   test_bookmarks();
   test_delete_post_helpers();
   test_quote_helpers();
   test_follow_lists();
   test_likes_lists();
   test_profile_tabs();
   test_quote_compose();
   test_image_attach(root);
   test_picker_paths(root);
   test_search_mode_toggle();
   test_starter_pack_links();
   test_pinned_prepend();
   test_compose();
   test_compose_thread();
   test_both_sticks_navigate();
   test_shoulder_buttons();
   test_refresh_rewinds_detail();
   test_touch_drag_scrolls_a_list();
   test_popup_touch();
   test_thread_root_selection();
   test_reports();
   test_list_management();
   test_profile_edit_validation();
   test_popup_link_qr();
   test_listnav();
   test_listnav_restore();
   test_post_queue();
   test_queue_store();
   test_drafts();
   test_compose_drafts();
   test_settings_store();
   test_palette_contrast();
   test_post_refuses_partial_refs();
   test_notification_wording();
   test_notification_grouping();
   test_chat_inbox_counterpart();
#ifdef COBALT_HAS_WOLFRAM
   test_chat_inbox_group_rows();
   test_chat_thread_skips_textless();
#endif
   test_chat_requests_count_label();
   test_chat_request_rows();
   test_chat_join_request_rows();
   test_message_decision_states();
   test_chat_thread_decision_states();
   test_chat_thread_state();
   test_messages_group();
   test_messages_start();
   test_chat_start_target();
   test_session_init_twice();
   test_paging_stops_when_the_window_fills();
   test_selection_survives_a_shrinking_list();
   test_session_request_handshake();
   test_signin_validation();
  test_signin_show_password_toggle();
   test_image_fit_geometry();
   test_image_resample();
   test_image_circle_mask();
   test_postcard_contain_fit();
   test_imageview();
   test_live_follows();
   test_live_commit_filter();
   test_live_queue();
   test_live_updates_setting();

   printf("\n%d checks, %d failures\n", s_checks, s_failures);
   return s_failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
