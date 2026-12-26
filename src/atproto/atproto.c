#include "atproto/atproto.h"
#include "util/entropy.h"
#include "util/log.h"
#include "util/paths.h"
#include "util/rng.h"

#ifdef COBALT_HAS_WOLFRAM
#include <wolfram/platform.h>
#include <wolfram/tid.h>
#include <wolfram/wiiu.h>
#endif

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#ifdef __WIIU__
#include <coreinit/time.h>
#endif

/* Not distributable — one per installation. See util/entropy.h. */
#define ENTROPY_SEED_FILE "entropy.bin"

static cobalt_atproto_status s_status = COBALT_ATPROTO_ABSENT;
static bool s_needs_seed = false;
static bool s_seed_failed = false;

bool
cobalt_atproto_needs_seed(void)
{
   return s_needs_seed;
}

bool
cobalt_atproto_seed_failed(void)
{
   return s_seed_failed;
}

bool
cobalt_atproto_seed_path(char *out, size_t out_size)
{
   return cobalt_data_path(out, out_size, ENTROPY_SEED_FILE);
}

/*
 * Provision every generator that needs real entropy, from the one seed file on
 * the SD card, and rotate it for the next boot.
 *
 * Two consumers, deliberately kept distinct:
 *
 *   - Cobalt's own DRBG (util/rng.h), which backs the TLS handshake and the
 *     credential store. It exists because devkitPro's mbedTLS has no usable
 *     entropy source and cannot be fixed at link time — see util/rng.h.
 *   - Wolfram's DRBG, which backs P-256 signing and key generation, and keeps
 *     its own rotate/commit protocol.
 *
 * The ordering is load -> seed both -> rotate -> save -> commit, and it
 * matters. The load mixes the console's clock into what the card holds. The
 * clock is not secret and can repeat, so the seed must still be replaced on
 * every start: both DRBGs are deterministic, and the same input would
 * regenerate identical key material and identical TLS client randoms. Wolfram
 * therefore hands back a replacement seed and refuses to sign until commit
 * confirms it reached storage.
 *
 * Unless every step succeeds, neither Wolfram's commit nor this app's own
 * generator is left in service: with the latter off there is no HTTPS and
 * nothing new is sealed to the card.
 *
 * This mirrors Channel Blue's provision_wolfram_entropy() on the Wii, so the
 * two projects keep the same discipline on a security-sensitive path.
 */
static bool
provision_generators(void)
{
#ifdef __WIIU__
   const uint64_t time_now = (uint64_t) OSGetTime();
   const uint64_t tick_now = (uint64_t) OSGetSystemTick();
#else
   const uint64_t time_now = (uint64_t) time(NULL);
   const uint64_t tick_now = (uint64_t) clock();
#endif

   char path[COBALT_PATH_MAX];
   if (!cobalt_data_path(path, sizeof(path), ENTROPY_SEED_FILE)) {
      COBALT_LOGW("entropy: no writable data root — cannot provision a seed");
      return false;
   }

   unsigned char seed[COBALT_ENTROPY_SEED_SIZE];
   if (!cobalt_entropy_seed_begin(path, time_now, tick_now, seed)) {
      /* Absent is the normal state of an install made without `make bundle`;
       * a file that exists but is the wrong size is damage, and is not
       * silently replaced. */
      s_needs_seed = !cobalt_entropy_seed_exists(path);
      COBALT_LOGW("entropy: no usable seed at %s — %s", path,
                  s_needs_seed ? "Cobalt will ask for one on the GamePad"
                               : "the file is damaged; remove it to make a new one");
      memset(seed, 0, sizeof(seed));
      return false;
   }

   /* Cobalt's generator first: without it there is no HTTPS at all, so it is
    * the one whose failure matters most. */
   bool app_rng = cobalt_rng_init(seed, sizeof(seed));

#ifdef COBALT_HAS_WOLFRAM
   wf_status status = wf_wiiu_set_entropy_seed(seed, sizeof(seed));
   /* Wipe our copy as soon as both generators have it, regardless of outcome. */
   memset(seed, 0, sizeof(seed));
   if (status != WF_OK) {
      COBALT_LOGE("entropy: wf_wiiu_set_entropy_seed failed (%d)", (int) status);
      return false;
   }

   status = wf_wiiu_rotate_entropy_seed(seed, sizeof(seed));
   if (status != WF_OK) {
      COBALT_LOGE("entropy: seed rotation failed (%d)", (int) status);
      memset(seed, 0, sizeof(seed));
      return false;
   }

   bool saved = cobalt_entropy_seed_save(path, seed);
   memset(seed, 0, sizeof(seed));
   if (!saved) {
      /* Deliberately do not commit: Wolfram stays failed-closed rather than
       * running on a seed the next boot would reuse. */
      COBALT_LOGE("entropy: rotated seed could not be persisted — signing stays "
                  "disabled to avoid reusing the previous seed");
      return false;
   }

   if (wf_wiiu_commit_entropy_rotation() != WF_OK) {
      COBALT_LOGE("entropy: commit failed after a successful save");
      return false;
   }
#else
   memset(seed, 0, sizeof(seed));

   /* No Wolfram to rotate the seed, so Cobalt's own generator produces the
    * replacement. Same requirement either way: the next boot must not come up
    * on the bytes this one just used. */
   if (app_rng) {
      unsigned char next[COBALT_ENTROPY_SEED_SIZE];
      bool rotated = cobalt_rng_bytes(next, sizeof(next)) &&
                     cobalt_entropy_seed_save(path, next);
      memset(next, 0, sizeof(next));
      if (!rotated) {
         COBALT_LOGE("entropy: could not rotate the seed for the next boot");
         return false;
      }
   }
#endif

   COBALT_LOGI("entropy: seed provisioned and rotated (app rng %s)",
               app_rng ? "ready" : "UNAVAILABLE");
   return app_rng;
}

static bool
provision_entropy(void)
{
   char path[COBALT_PATH_MAX];
   s_seed_failed = false;
   if (provision_generators()) {
      return true;
   }

   /* A seed that is there but could not be used to the end. */
   s_seed_failed = cobalt_data_path(path, sizeof(path), ENTROPY_SEED_FILE) &&
                   cobalt_entropy_seed_exists(path);
   cobalt_rng_shutdown();
   return false;
}

#ifdef COBALT_HAS_WOLFRAM

bool
cobalt_atproto_init(void)
{
   wf_status status = wf_platform_init();
   if (status != WF_OK) {
      COBALT_LOGE("wolfram: wf_platform_init failed (%d)", (int) status);
      s_status = COBALT_ATPROTO_ERROR;
      return false;
   }

   /*
    * Smoke-test the platform layer on the way up. A TID is generated from
    * wf_platform_time_micros() and the platform mutex, so a plausible value
    * here means both are actually wired to wut rather than stubbed — worth
    * confirming in the log on the first hardware run, since a stubbed clock
    * silently produces record keys dated 1970.
    */
   char tid[15] = {0};
   if (wf_tid_now(tid) == WF_OK) {
      COBALT_LOGI("wolfram: platform up, sample TID %s (%llu us)", tid,
                  (unsigned long long) wf_platform_time_micros());
   } else {
      COBALT_LOGW("wolfram: wf_tid_now failed — platform clock or mutex is not working");
   }

   /*
    * Everything that needs unpredictable bytes fails closed until a real seed
    * is provisioned, because devkitPro's mbedTLS for Wii U backs
    * mbedtls_hardware_poll with srand(OSGetSystemTick())/rand() and offers
    * nothing behind it.
    *
    * A missing seed is a bigger problem than it first appears, and bigger than
    * this comment used to claim: it disables Wolfram's P-256 signing *and*
    * leaves libcurl's TLS handshake drawing its client randoms and ephemeral
    * keys from that same broken poll. So a missing seed takes networking down
    * with it — cobalt_session_init() refuses to come up. See util/rng.h.
    */
   provision_entropy();

   if (!wf_wiiu_entropy_ready()) {
      COBALT_LOGW("wolfram: entropy not available — P-256 signing and key "
                  "generation will fail closed");
      s_status = COBALT_ATPROTO_NO_ENTROPY;
      return true;
   }

   s_status = COBALT_ATPROTO_READY;
   return true;
}

void
cobalt_atproto_shutdown(void)
{
   if (s_status != COBALT_ATPROTO_ABSENT) {
      wf_platform_shutdown();
   }
   cobalt_rng_shutdown();
   s_status = COBALT_ATPROTO_ABSENT;
}

#ifndef COBALT_WOLFRAM_VERSION
#define COBALT_WOLFRAM_VERSION "unknown" /* builds that do not pass it from the Makefile */
#endif

const char *
cobalt_atproto_sdk_version(void)
{
   /*
    * COBALT_WOLFRAM_VERSION comes from the Makefile, which reads the checkout's
    * CMakeLists.txt. Wolfram's WOLFRAM_VERSION_STRING is a CMake usage
    * requirement and cannot reach this plain Makefile build, and no
    * wolfram/version.h exists, so the Makefile is the source of the number.
    */
   return "wolfram " COBALT_WOLFRAM_VERSION " (linked)";
}

#else /* !COBALT_HAS_WOLFRAM */

bool
cobalt_atproto_init(void)
{
   COBALT_LOGW("built without wolfram — ATProto features are unavailable "
               "(build ../wolfram for Wii U, see the Makefile)");

   /* Still worth doing: the credential store draws from the same generator,
    * and provisioning here keeps the seed's rotate-on-boot cycle intact
    * whichever way the app was built. */
   provision_entropy();

   s_status = COBALT_ATPROTO_ABSENT;
   return false;
}

void
cobalt_atproto_shutdown(void)
{
   cobalt_rng_shutdown();
   s_status = COBALT_ATPROTO_ABSENT;
}

const char *
cobalt_atproto_sdk_version(void)
{
   return "not built in";
}

#endif /* COBALT_HAS_WOLFRAM */

const char *
cobalt_atproto_status_string(void)
{
   switch (s_status) {
      case COBALT_ATPROTO_READY:      return "ready";
      case COBALT_ATPROTO_NO_ENTROPY: return "ready (no signing key entropy)";
      case COBALT_ATPROTO_ERROR:      return "failed to initialise";
      case COBALT_ATPROTO_ABSENT:
      default:                        return "not built in";
   }
}
