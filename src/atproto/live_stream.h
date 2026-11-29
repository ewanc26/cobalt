/*
 * live_stream.h — the Jetstream subscription behind live timeline updates
 * (cobalt#299).
 *
 * A background thread keeps one WebSocket open to Bluesky's Jetstream service
 * and admits each new post from the followed accounts into the pending queue
 * (live.h). The thread never touches the UI and never draws: the UI reads the
 * pending count with cobalt_live_pending() and decides when to refresh.
 *
 * The endpoint is operated by Bluesky, not by the account's PDS, so live
 * updates depend on that service being reachable. It is not the full firehose:
 * the stream is told which accounts to watch, and only those are delivered.
 */
#ifndef COBALT_ATPROTO_LIVE_STREAM_H
#define COBALT_ATPROTO_LIVE_STREAM_H

#include <stdbool.h>
#include <stddef.h>

#include "atproto/live.h"

/* Same type as Wolfram's wf_tls_rng_fn, so the header reads the same in a
 * build without Wolfram, where it only needs to exist. */
#ifdef COBALT_HAS_WOLFRAM
#include "wolfram/xrpc.h"
typedef wf_tls_rng_fn cobalt_live_rng_fn;
#else
typedef int (*cobalt_live_rng_fn)(void *userdata, unsigned char *output, size_t len);
#endif

/* Bluesky's own Jetstream instance. One named constant so a change of
 * endpoint is a one-line change, and so the docs can point at it. */
#define COBALT_LIVE_JETSTREAM_URL "wss://jetstream2.us-east.bsky.network/subscribe"

typedef enum cobalt_live_state {
   COBALT_LIVE_STOPPED = 0,
   COBALT_LIVE_CONNECTING,
   COBALT_LIVE_RUNNING,
   /* Stopped itself after repeated failures; the UI falls back to manual
    * refresh and says so. It is not retried in a tight loop. */
   COBALT_LIVE_PAUSED,
} cobalt_live_state;

/* Start the stream for `follows`, copied at start. `ca_bundle` and `rng` are
 * used as the XRPC transport uses them (see wf_websocket_connect_with_tls) and
 * must outlive the stream. Returns false if the thread could not start or the
 * stream is already running. Without Wolfram it always returns false. */
bool cobalt_live_start(const cobalt_live_follows *follows, const char *ca_bundle,
                       cobalt_live_rng_fn rng, void *rng_userdata);

/* Ask the thread to stop and wait for it. Safe when not running. Called before
 * sign-out, on backgrounding, and before Wolfram is torn down. */
void cobalt_live_stop(void);

cobalt_live_state cobalt_live_status(void);

/* New posts waiting for the user, counting any the queue had to drop. */
int cobalt_live_pending(void);

/* Empty the queue. Called once the UI has refreshed the timeline. */
void cobalt_live_take_pending(void);

#endif
