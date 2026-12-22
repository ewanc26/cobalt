/*
 * Host stand-ins for the two modules that cannot leave the console.
 *
 * util/paths.c talks to WHBMountSdCard and util/log.c to Cafe OS, the Aroma
 * logging module and a UDP socket — none of which exist off-hardware. Every
 * other module under test is platform-independent by construction, which is the
 * property AGENTS.md §10 asks for, so these two stubs are all it takes to run
 * the rest on a build machine.
 */

#include "util/heap.h"
#include "util/log.h"
#include "util/paths.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

static char s_root[COBALT_PATH_MAX] = ".";
static int s_log_verbose = 0;

/* Point both roots at a scratch directory for the duration of a test. */
void
cobalt_test_set_root(const char *path)
{
   snprintf(s_root, sizeof(s_root), "%s", path);
   mkdir(s_root, 0777);
}

void
cobalt_test_log_verbose(int on)
{
   s_log_verbose = on;
}

static bool
join(char *out, size_t out_size, const char *rel)
{
   int written = snprintf(out, out_size, "%s/%s", s_root, rel ? rel : "");
   return written > 0 && (size_t) written < out_size;
}

bool
cobalt_paths_init(void)
{
   return true;
}

void
cobalt_paths_shutdown(void)
{
}

void
cobalt_paths_log(void)
{
}

bool
cobalt_content_path(char *out, size_t out_size, const char *rel)
{
   return join(out, out_size, rel);
}

bool
cobalt_data_path(char *out, size_t out_size, const char *rel)
{
   return join(out, out_size, rel);
}

bool
cobalt_sd_path(char *out, size_t out_size, const char *rel)
{
   (void) out; (void) out_size; (void) rel;
   return false;
}

const char *
cobalt_content_root(void)
{
   return s_root;
}

const char *
cobalt_data_root(void)
{
   return s_root;
}

void
cobalt_log_init(void)
{
}

void
cobalt_log_shutdown(void)
{
}

void
cobalt_log_set_level(cobalt_log_level level)
{
   (void) level;
}

/* Every line logged since the last start, so a test can assert on what must
 * not appear in one. */
static char s_capture[16384];
static size_t s_capture_len = 0;
static int s_capturing = 0;

void
cobalt_test_log_capture_start(void)
{
   s_capture[0] = '\0';
   s_capture_len = 0;
   s_capturing = 1;
}

const char *
cobalt_test_log_capture_stop(void)
{
   s_capturing = 0;
   return s_capture;
}

void
cobalt_log_write(cobalt_log_level level, const char *file, int line,
                 const char *fmt, ...)
{
   if (s_capturing && s_capture_len < sizeof(s_capture) - 2) {
      va_list copy;
      va_start(copy, fmt);
      int n = vsnprintf(s_capture + s_capture_len,
                        sizeof(s_capture) - 1 - s_capture_len, fmt, copy);
      va_end(copy);
      if (n > 0) {
         s_capture_len += (size_t) n;
         if (s_capture_len > sizeof(s_capture) - 2) {
            s_capture_len = sizeof(s_capture) - 2;
         }
         s_capture[s_capture_len++] = '\n';
         s_capture[s_capture_len] = '\0';
      }
   }

   if (!s_log_verbose) {
      return;
   }

   static const char *const NAMES[] = { "E", "W", "I", "D" };
   const char *base = strrchr(file, '/');
   fprintf(stderr, "  [%s] %s:%d ", NAMES[level], base ? base + 1 : file, line);

   va_list ap;
   va_start(ap, fmt);
   vfprintf(stderr, fmt, ap);
   va_end(ap);
   fputc('\n', stderr);
}

/* The console's memory numbers: whatever a test sets, otherwise none. */
static cobalt_heap_numbers s_heap;
static bool s_have_heap = false;

void
cobalt_test_set_heap(const cobalt_heap_numbers *numbers)
{
   s_have_heap = numbers != NULL;
   if (numbers) {
      s_heap = *numbers;
   }
}

bool
cobalt_heap_read(cobalt_heap_numbers *out)
{
   if (!s_have_heap || !out) {
      return false;
   }
   *out = s_heap;
   return true;
}
