#include "app/live_sync.h"

#include "atproto/live.h"
#include "atproto/live_stream.h"
#include "atproto/session.h"
#include "util/log.h"
#include "util/rng.h"

#include <string.h>

/* True once the follow-list job has been started for the current sign-in, so
 * a list that comes back empty is not requested again every frame. */
static bool s_requested;

static bool
signed_in(void)
{
   const char *did = cobalt_session_did();
   return did && did[0] != '\0';
}

void
cobalt_live_sync(bool enabled, bool foreground)
{
   const bool want = enabled && foreground && signed_in();

   if (!want) {
      if (cobalt_live_status() != COBALT_LIVE_STOPPED) {
         cobalt_live_stop();
      }
      s_requested = false;
      return;
   }

   if (cobalt_live_status() != COBALT_LIVE_STOPPED) {
      return; /* connecting, running or paused: let the thread own it */
   }

   cobalt_live_follows follows;
   cobalt_session_live_follows_copy(&follows);
   if (follows.count == 0) {
      /* Nothing loaded yet: fetch the follow list once per sign-in. A refused
       * begin (a job already in flight) changes nothing and is retried. */
      if (!s_requested) {
#ifdef COBALT_HAS_WOLFRAM
         s_requested = cobalt_session_begin_live_follows();
#endif
      }
      return;
   }

   if (cobalt_live_start(&follows, cobalt_session_ca_path(), cobalt_rng_mbedtls,
                         NULL)) {
      COBALT_LOGI("live: stream started for %d accounts", follows.count);
   }
}
