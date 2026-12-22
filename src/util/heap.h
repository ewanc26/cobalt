#pragma once

/*
 * Raw numbers about the console's memory. util/heap.c reads them on a Wii U;
 * the host tests supply their own. util/memreport.h turns them into the report.
 *
 * Where malloc lives here: WUT takes what is allocatable in MEM2 as one block
 * at start-up and newlib's malloc works inside it through sbrk. So the system
 * heap's own "free" figure reads near zero however little Cobalt uses, and
 * WUT's sbrk arena is what has to be measured.
 *
 * Only memory that stays readable in the background is looked at, because a
 * sample can be taken after the foreground has been given up.
 */

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
   size_t capacity;        /* the whole arena; 0 if it could not be read */
   size_t claimed;         /* the part malloc has taken from it so far */
   size_t in_use;          /* bytes malloc has handed out */
   size_t free_in_claimed; /* free bytes within the claimed part */
   size_t top_chunk;       /* the free run at the end of the claimed part */
} cobalt_heap_numbers;

/* Costs a walk of malloc's free lists under its lock, so sample it now and
 * then, never every frame. */
bool cobalt_heap_read(cobalt_heap_numbers *out);

#ifdef __cplusplus
}
#endif
