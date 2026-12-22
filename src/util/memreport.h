#pragma once

/*
 * Memory measurements and allocation-failure context, so questions about
 * ceilings are answered from a console's log rather than guessed.
 *
 * Nothing here runs per frame: a sample is taken at start-up, at shutdown,
 * once a minute, once a second while Diagnostics is open, and when an
 * allocation fails.
 */

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
   size_t used;
   size_t free;
   /* The whole arena, or 0 if unknown. When it is unknown, `free` counts only
    * what is free inside the part malloc already holds. */
   size_t capacity;
   /* One allocation of at least this many bytes fits. There may be a larger
    * hole among the freed blocks; newlib does not say. */
   size_t block;
   /* The most seen used by any sample: not a true high-water mark. */
   size_t peak_used;
} cobalt_mem_sample;

/* False, with `out` zeroed, where the platform gives no numbers. */
bool cobalt_mem_sample_now(cobalt_mem_sample *out);

/* The last sample, taken again if it is a second or more old. NULL if there
 * are no numbers. Main thread only. */
const cobalt_mem_sample *cobalt_mem_sample_cached(uint32_t now_ms);

void cobalt_mem_format(const cobalt_mem_sample *sample, char *out, size_t size);

/* One line in the log: "heap (<when>): ...". */
void cobalt_mem_log(const char *when);

/*
 * Call where an allocation has just failed. `what` must be a string literal and
 * `bytes` is the size asked for, or 0 if unknown. Allocates nothing, is safe
 * from any thread, and stops logging every one once they come in a flood.
 */
void cobalt_mem_alloc_failed(const char *what, size_t bytes);

/* How many have failed; the latest one's purpose and size if wanted. */
unsigned cobalt_mem_failures(const char **last_what, size_t *last_bytes);

#ifdef __cplusplus
}
#endif
