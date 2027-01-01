#include "util/heap.h"

#include <coreinit/memexpheap.h>
#include <coreinit/memheap.h>
#include <coreinit/memory.h>

#include <malloc.h>
#include <stdint.h>
#include <string.h>

/* Where newlib's malloc began: the first address sbrk gave it, which is the
 * start of the block WUT took for the arena. (char *)-1 before any malloc. */
extern char *__malloc_sbrk_base;

/*
 * WUT does not publish the arena's size, so ask the heap it came from how big
 * that block is. If the address is not inside an expanded heap, or the answer
 * is larger than MEM2 itself, the capacity reads as unknown rather than as a
 * made-up number.
 */
static size_t
arena_capacity(void)
{
   char *base = __malloc_sbrk_base;
   if (!base || base == (char *) -1) {
      return 0;
   }
   MEMHeapHandle heap = MEMFindContainHeap(base);
   if (!heap || heap->tag != MEM_EXPANDED_HEAP_TAG) {
      return 0;
   }
   const uint32_t size = MEMGetSizeForMBlockExpHeap(base);
   uint32_t mem2_start = 0;
   uint32_t mem2_size = 0;
   /* Judged by what it wrote, not what it returned: Cemu 2.6.0 fills in both
    * figures but hands the request's own number back in place of 0. */
   OSGetMemBound(OS_MEM2, &mem2_start, &mem2_size);
   if (size > mem2_size) {
      return 0;
   }
   return size;
}

bool
cobalt_heap_read(cobalt_heap_numbers *out)
{
   if (!out) {
      return false;
   }
   memset(out, 0, sizeof(*out));

   /* The arena never changes size once taken. */
   static size_t capacity;
   if (capacity == 0) {
      capacity = arena_capacity();
   }

   const struct mallinfo info = mallinfo();
   out->claimed = (size_t) info.arena;
   out->in_use = (size_t) info.uordblks;
   out->free_in_claimed = (size_t) info.fordblks;
   out->top_chunk = (size_t) info.keepcost;
   out->capacity = capacity;
   return true;
}
