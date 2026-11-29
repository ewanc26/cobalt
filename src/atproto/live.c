/*
 * live.c — the pure half of live timeline updates. See live.h.
 *
 * Nothing in this file allocates or does I/O, so the host tests run it as is.
 */
#include "atproto/live.h"

#include <string.h>

#define LIVE_POST_COLLECTION "app.bsky.feed.post"

static int live_fits(const char *s, size_t cap) {
   return s && s[0] && strlen(s) < cap;
}

void cobalt_live_follows_clear(cobalt_live_follows *f) {
   if (!f) return;
   f->count = 0;
   f->left_out = 0;
}

int cobalt_live_follows_has(const cobalt_live_follows *f, const char *did) {
   if (!f || !live_fits(did, COBALT_LIVE_DID_MAX)) return 0;
   for (int i = 0; i < f->count; i++) {
      if (strcmp(f->dids[i], did) == 0) return 1;
   }
   return 0;
}

int cobalt_live_follows_add(cobalt_live_follows *f, const char *did) {
   if (!f) return 0;
   if (!live_fits(did, COBALT_LIVE_DID_MAX)) {
      f->left_out++;
      return 0;
   }
   if (cobalt_live_follows_has(f, did)) return 0;
   if (f->count >= COBALT_LIVE_DIDS_MAX) {
      f->left_out++;
      return 0;
   }
   memcpy(f->dids[f->count], did, strlen(did) + 1);
   f->count++;
   return 1;
}

int cobalt_live_commit_wanted(const cobalt_live_follows *f,
                              const char *operation, const char *collection,
                              const char *did) {
   if (!f || !operation || !collection || !did) return 0;
   if (strcmp(operation, "create") != 0) return 0;
   if (strcmp(collection, LIVE_POST_COLLECTION) != 0) return 0;
   return cobalt_live_follows_has(f, did);
}

void cobalt_live_queue_clear(cobalt_live_queue *q) {
   if (!q) return;
   q->count = 0;
   q->overflowed = 0;
}

static int live_queue_has(const cobalt_live_queue *q, const char *uri) {
   for (int i = 0; i < q->count; i++) {
      if (strcmp(q->items[i].uri, uri) == 0) return 1;
   }
   return 0;
}

int cobalt_live_queue_push(cobalt_live_queue *q, const char *uri,
                           const char *did) {
   if (!q || !live_fits(uri, COBALT_LIVE_URI_MAX)) return 0;
   if (live_queue_has(q, uri)) return 0;
   if (!did || strlen(did) >= COBALT_LIVE_DID_MAX) did = "";
   if (q->count >= COBALT_LIVE_QUEUE_MAX) {
      /* Full: drop the oldest so the newest post is kept, and count it. */
      memmove(&q->items[0], &q->items[1],
              sizeof(q->items[0]) * (COBALT_LIVE_QUEUE_MAX - 1));
      q->count = COBALT_LIVE_QUEUE_MAX - 1;
      q->overflowed++;
   }
   cobalt_live_item *item = &q->items[q->count];
   memcpy(item->uri, uri, strlen(uri) + 1);
   memcpy(item->did, did, strlen(did) + 1);
   q->count++;
   return 1;
}

int cobalt_live_queue_pending(const cobalt_live_queue *q) {
   if (!q) return 0;
   return q->count + q->overflowed;
}
