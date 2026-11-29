/*
 * live_stream.c — the Jetstream thread behind live updates. See live_stream.h.
 *
 * Threading: the thread reads `g_follows`, `g_ca` and the RNG, which are written
 * only before it starts, and writes `g_queue`, which the UI reads under
 * `g_lock`. Everything else is touched from one thread at a time.
 */
#include "atproto/live_stream.h"

#include <SDL.h>
#include <string.h>

#include "util/log.h"
#include "util/threadprio.h"

#ifdef COBALT_HAS_WOLFRAM

#include "wolfram/jetstream.h"

#define LIVE_POST_COLLECTION "app.bsky.feed.post"
/* A long run of hard errors stops the stream rather than retrying forever.
 * Transient disconnects are Wolfram's to reconnect (with its own backoff), and
 * they show up as WF_ERR_WOULD_BLOCK, not here. */
#define LIVE_MAX_HARD_ERRORS 5

static SDL_Thread *g_thread;
static SDL_mutex *g_lock;
static SDL_atomic_t g_stop;
static cobalt_live_state g_state;
static cobalt_live_queue g_queue;
/* Written before the thread starts, read only by the thread: no lock needed. */
static cobalt_live_follows g_follows;
static const char *g_ca;
static cobalt_live_rng_fn g_rng;
static void *g_rng_userdata;

static void set_state(cobalt_live_state s) {
   SDL_LockMutex(g_lock);
   g_state = s;
   SDL_UnlockMutex(g_lock);
}

/* One Jetstream commit. Only a new feed post by a followed account is queued;
 * the filter is cobalt_live_commit_wanted, which is what the tests cover. */
static void admit(const wf_jetstream_event *ev) {
   wf_jetstream_event_typed typed;
   memset(&typed, 0, sizeof(typed));
   if (wf_jetstream_event_parse_typed(ev->json, ev->json_len, &typed) != WF_OK) {
      return;
   }
   if (typed.commit.operation == WF_JETSTREAM_COMMIT_CREATE && typed.did &&
       typed.commit.collection && typed.commit.rkey &&
       cobalt_live_commit_wanted(&g_follows, "create", typed.commit.collection,
                                 typed.did)) {
      char uri[COBALT_LIVE_URI_MAX];
      const int n = snprintf(uri, sizeof(uri), "at://%s/%s/%s", typed.did,
                             typed.commit.collection, typed.commit.rkey);
      if (n > 0 && (size_t) n < sizeof(uri)) {
         SDL_LockMutex(g_lock);
         cobalt_live_queue_push(&g_queue, uri, typed.did);
         SDL_UnlockMutex(g_lock);
      }
   }
   wf_jetstream_event_typed_free(&typed);
}

static int live_thread(void *unused) {
   (void) unused;
   cobalt_thread_make_background();

   const char *collections[] = {LIVE_POST_COLLECTION};
   const char *dids[COBALT_LIVE_DIDS_MAX];
   for (int i = 0; i < g_follows.count; i++) dids[i] = g_follows.dids[i];

   wf_jetstream_options opts;
   memset(&opts, 0, sizeof(opts));
   opts.endpoint = COBALT_LIVE_JETSTREAM_URL;
   opts.protocol_version = 1;
   opts.wanted_collections = collections;
   opts.wanted_collections_count = 1;
   /* Hold delivery until the account list is sent below, so nothing is
    * admitted against an unset filter. The DIDs are sent after connecting,
    * not in the URL: a few hundred DIDs would be tens of KB of query string. */
   opts.require_hello = 1;
   opts.ca_bundle = g_ca;
   opts.tls_rng = g_rng;
   opts.tls_rng_userdata = g_rng_userdata;

   wf_jetstream *js = NULL;
   if (wf_jetstream_connect(&opts, &js) != WF_OK) {
      COBALT_LOGW("live: Jetstream connect failed");
      set_state(COBALT_LIVE_PAUSED);
      return 0;
   }

   wf_jetstream_options_update upd;
   memset(&upd, 0, sizeof(upd));
   upd.wanted_collections = collections;
   upd.wanted_collections_count = 1;
   upd.wanted_dids = dids;
   upd.wanted_dids_count = (size_t) g_follows.count;
   for (;;) {
      if (SDL_AtomicGet(&g_stop)) goto done;
      const wf_status st = wf_jetstream_update_options(js, &upd);
      if (st == WF_OK) break;
      if (st != WF_ERR_WOULD_BLOCK) {
         COBALT_LOGW("live: sending the follow list failed (%d)", (int) st);
         set_state(COBALT_LIVE_PAUSED);
         goto done;
      }
      SDL_Delay(50);
   }
   set_state(COBALT_LIVE_RUNNING);
   COBALT_LOGI("live: watching %d accounts", g_follows.count);

   int hard_errors = 0;
   while (!SDL_AtomicGet(&g_stop)) {
      wf_jetstream_event ev;
      memset(&ev, 0, sizeof(ev));
      const wf_status st = wf_jetstream_next(js, &ev);
      if (st == WF_ERR_WOULD_BLOCK) {
         /* Nothing yet, or Wolfram is waiting out a reconnect. Do not spin. */
         SDL_Delay(100);
         continue;
      }
      if (st != WF_OK) {
         if (++hard_errors >= LIVE_MAX_HARD_ERRORS) {
            COBALT_LOGW("live: stopping after %d errors (last %d)", hard_errors,
                        (int) st);
            set_state(COBALT_LIVE_PAUSED);
            wf_jetstream_event_free(&ev);
            break;
         }
         SDL_Delay(1000);
         continue;
      }
      hard_errors = 0;
      if (ev.kind == WF_JETSTREAM_EVENT_COMMIT) admit(&ev);
      wf_jetstream_event_free(&ev);
   }

done:
   wf_jetstream_free(js);
   SDL_LockMutex(g_lock);
   if (g_state != COBALT_LIVE_PAUSED) g_state = COBALT_LIVE_STOPPED;
   SDL_UnlockMutex(g_lock);
   return 0;
}

bool cobalt_live_start(const cobalt_live_follows *follows, const char *ca_bundle,
                       cobalt_live_rng_fn rng, void *rng_userdata) {
   if (!follows) return false;
   if (!g_lock) g_lock = SDL_CreateMutex();
   if (!g_lock) return false;
   if (g_thread) return false;
   if (follows->count == 0) return false; /* nothing to watch */

   g_follows = *follows;
   g_ca = ca_bundle;
   g_rng = rng;
   g_rng_userdata = rng_userdata;
   SDL_AtomicSet(&g_stop, 0);
   set_state(COBALT_LIVE_CONNECTING);
   g_thread = SDL_CreateThread(live_thread, "cobalt-live", NULL);
   if (!g_thread) {
      COBALT_LOGE("live: SDL_CreateThread failed (%s)", SDL_GetError());
      set_state(COBALT_LIVE_STOPPED);
      return false;
   }
   return true;
}

void cobalt_live_stop(void) {
   if (!g_thread) return;
   SDL_AtomicSet(&g_stop, 1);
   SDL_WaitThread(g_thread, NULL);
   g_thread = NULL;
   set_state(COBALT_LIVE_STOPPED);
}

cobalt_live_state cobalt_live_status(void) {
   if (!g_lock) return COBALT_LIVE_STOPPED;
   SDL_LockMutex(g_lock);
   const cobalt_live_state s = g_state;
   SDL_UnlockMutex(g_lock);
   return s;
}

int cobalt_live_pending(void) {
   if (!g_lock) return 0;
   SDL_LockMutex(g_lock);
   const int n = cobalt_live_queue_pending(&g_queue);
   SDL_UnlockMutex(g_lock);
   return n;
}

void cobalt_live_take_pending(void) {
   if (!g_lock) return;
   SDL_LockMutex(g_lock);
   cobalt_live_queue_clear(&g_queue);
   SDL_UnlockMutex(g_lock);
}

#else /* !COBALT_HAS_WOLFRAM: no transport, so live updates are never on. */

bool cobalt_live_start(const cobalt_live_follows *follows, const char *ca_bundle,
                       cobalt_live_rng_fn rng, void *rng_userdata) {
   (void) follows; (void) ca_bundle; (void) rng; (void) rng_userdata;
   return false;
}
void cobalt_live_stop(void) {}
cobalt_live_state cobalt_live_status(void) { return COBALT_LIVE_STOPPED; }
int cobalt_live_pending(void) { return 0; }
void cobalt_live_take_pending(void) {}

#endif
