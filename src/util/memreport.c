#include "util/memreport.h"
#include "util/heap.h"
#include "util/log.h"

#include <SDL.h>

#include <stdio.h>
#include <string.h>

/* malloc takes more from the arena in rounded-up steps with a header of its
 * own, so the last few kilobytes of a free run are not all allocatable. */
#define BLOCK_SLACK (8u * 1024u)
/* Every failure up to this many is logged, then one in every FAIL_LOG_EVERY. */
#define FAIL_LOG_FIRST 8u
#define FAIL_LOG_EVERY 64u
#define CACHE_MS 1000u

static SDL_SpinLock s_lock;
static size_t s_peak_used;
static unsigned s_failures;
static const char *s_last_what;
static size_t s_last_bytes;

bool
cobalt_mem_sample_now(cobalt_mem_sample *out)
{
   if (!out) {
      return false;
   }
   memset(out, 0, sizeof(*out));

   cobalt_heap_numbers n;
   if (!cobalt_heap_read(&n)) {
      return false;
   }

   out->used = n.in_use;

   /* A request is met by the free run at the end of the claimed part or by new
    * arena: newlib asks sbrk for the whole of it, so the two do not add. */
   size_t run = n.top_chunk;
   if (n.capacity != 0 && n.capacity >= n.claimed && n.capacity >= n.in_use) {
      out->capacity = n.capacity;
      out->free = n.capacity - n.in_use;
      if (n.capacity - n.claimed > run) {
         run = n.capacity - n.claimed;
      }
   } else {
      out->free = n.free_in_claimed;
   }
   out->block = run > BLOCK_SLACK ? run - BLOCK_SLACK : 0;

   SDL_AtomicLock(&s_lock);
   if (out->used > s_peak_used) {
      s_peak_used = out->used;
   }
   out->peak_used = s_peak_used;
   SDL_AtomicUnlock(&s_lock);
   return true;
}

const cobalt_mem_sample *
cobalt_mem_sample_cached(uint32_t now_ms)
{
   static cobalt_mem_sample sample;
   static uint32_t taken_ms;
   static bool have;

   if (!have || now_ms - taken_ms >= CACHE_MS) {
      have = cobalt_mem_sample_now(&sample);
      taken_ms = now_ms;
   }
   return have ? &sample : NULL;
}

/* "12.3" mebibytes, in integers: printing a float may itself allocate. */
#define MIB_FMT "%lu.%lu"
#define MIB(v)                                                                 \
   (unsigned long) ((v) >> 20),                                                \
      (unsigned long) ((((v) & 0xFFFFFu) * 10u) >> 20)

void
cobalt_mem_format(const cobalt_mem_sample *s, char *out, size_t size)
{
   if (!out || size == 0) {
      return;
   }
   if (!s) {
      snprintf(out, size, "unavailable");
      return;
   }

   snprintf(out, size,
            "used " MIB_FMT ", free " MIB_FMT "%s, block >= " MIB_FMT
            ", peak " MIB_FMT " MiB",
            MIB(s->used), MIB(s->free),
            s->capacity ? "" : " (claimed only)", MIB(s->block),
            MIB(s->peak_used));
}

void
cobalt_mem_log(const char *when)
{
   cobalt_mem_sample s;
   if (!cobalt_mem_sample_now(&s)) {
      return;
   }
   char line[160];
   cobalt_mem_format(&s, line, sizeof(line));
   if (s.capacity == 0) {
      COBALT_LOGI("heap (%s): %s, arena unknown", when, line);
      return;
   }
   COBALT_LOGI("heap (%s): %s, arena " MIB_FMT, when, line, MIB(s.capacity));
}

void
cobalt_mem_alloc_failed(const char *what, size_t bytes)
{
   SDL_AtomicLock(&s_lock);
   const unsigned count = ++s_failures;
   s_last_what = what;
   s_last_bytes = bytes;
   SDL_AtomicUnlock(&s_lock);

   if (count > FAIL_LOG_FIRST && count % FAIL_LOG_EVERY != 0) {
      return;
   }
   /* SDL's error says why a surface or texture was refused, which is not
    * always memory; for a plain malloc it may be left over from earlier. */
   COBALT_LOGE("allocation failed: %s, %lu bytes (failure %u); last SDL "
               "error: %s", what, (unsigned long) bytes, count, SDL_GetError());
   cobalt_mem_log("after a failed allocation");
}

unsigned
cobalt_mem_failures(const char **last_what, size_t *last_bytes)
{
   SDL_AtomicLock(&s_lock);
   const unsigned count = s_failures;
   if (last_what) {
      *last_what = s_last_what;
   }
   if (last_bytes) {
      *last_bytes = s_last_bytes;
   }
   SDL_AtomicUnlock(&s_lock);
   return count;
}
