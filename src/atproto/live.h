/*
 * live.h — the pure half of live timeline updates (cobalt#299).
 *
 * A Jetstream subscription delivers every new post from the accounts it is
 * told to watch. Nothing here touches the network or SDL: the follow set, the
 * rule that decides which commits matter, and the bounded queue that holds
 * what has arrived but is not on screen yet. The stream thread that feeds the
 * queue lives in live_stream.c, where Wolfram is available.
 *
 * Every bound is fixed so a hostile or busy stream cannot make the client
 * allocate: the follow set is capped at COBALT_LIVE_DIDS_MAX accounts and the
 * queue at COBALT_LIVE_QUEUE_MAX items. A follow beyond the cap is not
 * watched, and the diagnostics say how many were left out.
 */
#ifndef COBALT_ATPROTO_LIVE_H
#define COBALT_ATPROTO_LIVE_H

#include <stddef.h>

#define COBALT_LIVE_DIDS_MAX 100
#define COBALT_LIVE_DID_MAX 80
#define COBALT_LIVE_QUEUE_MAX 32
#define COBALT_LIVE_URI_MAX 200

/* The accounts whose new posts are wanted: the signed-in account's follows, up
 * to the cap. */
typedef struct cobalt_live_follows {
   char dids[COBALT_LIVE_DIDS_MAX][COBALT_LIVE_DID_MAX];
   int count;
   /* Follows that did not fit, or whose DID was too long to hold. */
   int left_out;
} cobalt_live_follows;

void cobalt_live_follows_clear(cobalt_live_follows *f);

/* Returns 1 when the DID is now in the set, 0 when it was already there, empty,
 * too long for COBALT_LIVE_DID_MAX (not truncated: a truncated DID would
 * match the wrong account), or the set is full. The last two are counted in
 * left_out. */
int cobalt_live_follows_add(cobalt_live_follows *f, const char *did);
int cobalt_live_follows_has(const cobalt_live_follows *f, const char *did);

/* True only for a new feed post (operation "create", collection
 * app.bsky.feed.post) by an account in the set. Deletes, edits, other
 * collections, unfollowed accounts and NULL or empty fields are all refused. */
int cobalt_live_commit_wanted(const cobalt_live_follows *f,
                              const char *operation, const char *collection,
                              const char *did);

/* A new post that has arrived but is not on screen yet. */
typedef struct cobalt_live_item {
   char uri[COBALT_LIVE_URI_MAX];
   char did[COBALT_LIVE_DID_MAX];
} cobalt_live_item;

/* Bounded, oldest first. Duplicates are coalesced, so a burst from one account
 * or a replayed event counts once. */
typedef struct cobalt_live_queue {
   cobalt_live_item items[COBALT_LIVE_QUEUE_MAX];
   int count;
   /* Posts dropped because the queue was full. The pill reads "32+" when this
    * is non-zero, since the true number is unknown. */
   int overflowed;
} cobalt_live_queue;

void cobalt_live_queue_clear(cobalt_live_queue *q);

/* Returns 1 when queued. Returns 0 for a duplicate URI or an empty URI. When
 * the queue is full the oldest item is dropped and `overflowed` counts it, so
 * the newest post is always kept. */
int cobalt_live_queue_push(cobalt_live_queue *q, const char *uri,
                           const char *did);

/* How many new posts the pill should claim, counting dropped ones. */
int cobalt_live_queue_pending(const cobalt_live_queue *q);

#endif
