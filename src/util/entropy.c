#include "util/entropy.h"
#include "util/log.h"

#include <wolfram/update.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* A memset just before returning may be dropped by the compiler. */
static void
wipe(void *p, size_t n)
{
   volatile unsigned char *q = (volatile unsigned char *) p;
   while (n--) {
      *q++ = 0;
   }
}

bool
cobalt_entropy_seed_load(const char *path, unsigned char seed[COBALT_ENTROPY_SEED_SIZE])
{
   if (!path || !path[0] || !seed) {
      return false;
   }

   FILE *file = fopen(path, "rb");
   if (!file) {
      /* Absent on a first run, or on an install that never got a seed. Not an
       * error here; the caller decides how loudly to complain. */
      return false;
   }

   long size = -1;
   if (fseek(file, 0, SEEK_END) != 0 ||
       (size = ftell(file)) != COBALT_ENTROPY_SEED_SIZE ||
       fseek(file, 0, SEEK_SET) != 0) {
      fclose(file);
      memset(seed, 0, COBALT_ENTROPY_SEED_SIZE);
      COBALT_LOGE("entropy: %s is %ld bytes, expected %d — refusing to use it",
                  path, size, COBALT_ENTROPY_SEED_SIZE);
      return false;
   }

   size_t count = fread(seed, 1, COBALT_ENTROPY_SEED_SIZE, file);
   if (fclose(file) != 0 || count != COBALT_ENTROPY_SEED_SIZE) {
      /* A short read must never be padded out and used. */
      memset(seed, 0, COBALT_ENTROPY_SEED_SIZE);
      COBALT_LOGE("entropy: short read from %s", path);
      return false;
   }

   return true;
}

bool
cobalt_entropy_seed_begin(const char *path, uint64_t time, uint64_t tick,
                         unsigned char seed[COBALT_ENTROPY_SEED_SIZE])
{
   static const char label[] = "cobalt.boot-seed.v1";
   unsigned char input[sizeof(label) + 1 + COBALT_ENTROPY_SEED_SIZE + 16];
   unsigned char mixed[COBALT_ENTROPY_SEED_SIZE];
   unsigned char *const half = input + sizeof(label);
   unsigned char *const stored = half + 1;
   unsigned char *const clock = stored + COBALT_ENTROPY_SEED_SIZE;

   if (!seed) {
      return false;
   }
   if (!cobalt_entropy_seed_load(path, stored)) {
      memset(seed, 0, COBALT_ENTROPY_SEED_SIZE);
      wipe(input, sizeof(input));
      return false;
   }

   memcpy(input, label, sizeof(label));
   for (int i = 0; i < 8; i++) {
      clock[i] = (unsigned char) (time >> (56 - 8 * i));
      clock[8 + i] = (unsigned char) (tick >> (56 - 8 * i));
   }

   /* Two domain-separated SHA-256 halves make the 64 bytes. */
   for (int i = 0; i < 2; i++) {
      wf_sha256 sha;
      *half = (unsigned char) i;
      wf_sha256_init(&sha);
      wf_sha256_update(&sha, input, sizeof(input));
      wf_sha256_final(&sha, mixed + 32 * i);
      wipe(&sha, sizeof(sha));
   }
   memcpy(seed, mixed, sizeof(mixed));
   wipe(input, sizeof(input));
   wipe(mixed, sizeof(mixed));
   return true;
}

bool
cobalt_entropy_seed_exists(const char *path)
{
   FILE *file = path && path[0] ? fopen(path, "rb") : NULL;
   if (file) {
      fclose(file);
   }
   return file != NULL;
}

bool
cobalt_entropy_seed_save(const char *path,
                         const unsigned char seed[COBALT_ENTROPY_SEED_SIZE])
{
   if (!path || !path[0] || !seed) {
      return false;
   }

   size_t path_length = strlen(path);
   char *temporary = (char *) malloc(path_length + 5);
   if (!temporary) {
      return false;
   }
   memcpy(temporary, path, path_length);
   memcpy(temporary + path_length, ".tmp", 5);

   FILE *file = fopen(temporary, "wb");
   if (!file) {
      COBALT_LOGE("entropy: cannot open %s for writing", temporary);
      free(temporary);
      return false;
   }

   bool failed = fwrite(seed, 1, COBALT_ENTROPY_SEED_SIZE, file) !=
                 COBALT_ENTROPY_SEED_SIZE;
   if (fflush(file) != 0) {
      failed = true;
   }

   /*
    * Push the bytes to the card before the rename makes them visible. fflush
    * only clears stdio's buffer; without this barrier a power loss can land
    * the rename while the data is still cached, leaving a zero-length or
    * stale seed. The next boot would then reuse the previous seed and
    * regenerate identical key material — the exact failure the rotate cycle
    * exists to prevent.
    *
    * wut routes fsync through __wut_fsa_fsync to FSAFlushFile, so this is
    * real on hardware. A failure is deliberately not fatal: the data is
    * already flushed, and refusing to save on a platform that cannot provide
    * the barrier would lose the seed entirely rather than merely risk it.
    */
   if (!failed) {
      (void) fsync(fileno(file));
   }

   if (fclose(file) != 0) {
      failed = true;
   }

   /* Rename only after the bytes are known to be on the card: an interrupted
    * write then leaves the old seed in place instead of a truncated one. */
   if (!failed && rename(temporary, path) != 0) {
      /* The Wii U's FAT-backed SD mount refuses to rename over an existing
       * file, so clear the old seed and try once more. */
      if (remove(path) != 0 || rename(temporary, path) != 0) {
         failed = true;
      }
   }
   if (failed) {
      remove(temporary);
      COBALT_LOGE("entropy: failed to persist a rotated seed to %s", path);
   }

   free(temporary);
   return !failed;
}
