/*
 * Host render snapshot: drives the real app and renderer on SDL's dummy video
 * driver with the software renderer and writes the TV and GamePad frames as
 * BMPs. Checks the frames are drawn, not that they are pretty. See `make snapshot`.
 */
#include "app/app.h"
#include "app/app_internal.h"
#include "atproto/session.h"
#include "atproto/oauth_ops.h"
#include "atproto/session_internal.h"
#include "atproto/feed.h"
#include "atproto/feeds.h"
#include "atproto/external_card.h"
#include "ui/videoduration.h"
#include "../../wolfram/test/mock_pds.h"
#include <wolfram/feed_typed.h>
#include "input/input.h"
#include "ui/render.h"
#include "ui/postcard.h"
#include "fixtures.h"
#include "util/userdata.h"
#include "util/heap.h"
#include <SDL_ttf.h>

#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures, checks;

void cobalt_test_set_heap(const cobalt_heap_numbers *numbers);

/* Settings belong to the console user; the harness runs as one. */
static const char *
settings_file(void)
{
   static char path[256];
   return cobalt_user_path(path, sizeof(path), "settings.dat") ? path : "";
}
#define CHECK(c) do { checks++; if (!(c)) { failures++; \
   printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_STR(actual, expected) do { checks++; \
   if (!(actual) || strcmp((actual), (expected)) != 0) { failures++; \
   printf("FAIL %s:%d got \"%s\", wanted \"%s\"\n", __FILE__, __LINE__, \
          (actual) ? (actual) : "(null)", (expected)); } } while (0)

/*
 * Video durations (ui/videoduration.h). The playlist fetch is replaced by a
 * fake, and no loader thread is started, so drain() resolves the queue on this
 * thread. The chain under test is real: a postView JSON is parsed by Wolfram,
 * flattened into a post, drawn (lookup), and then resolved.
 */
static const char *s_fake_body;
/* Answers any URL under /var/ (a master's variant), when set. */
static const char *s_fake_variant_body;
static int s_fake_calls;
static char s_fake_url[256];

static bool
fake_fetch(const char *url, cobalt_http_response *out)
{
   s_fake_calls++;
   snprintf(s_fake_url, sizeof s_fake_url, "%s", url);
   const char *body = (s_fake_variant_body && strstr(url, "/var/"))
                         ? s_fake_variant_body : s_fake_body;
   if (!body) return false;
   size_t n = strlen(body);
   out->data = malloc(n + 1);
   if (!out->data) return false;
   memcpy(out->data, body, n + 1);
   out->size = n;
   out->status = 200;
   return true;
}

static const char *const VOD_PLAYLIST =
   "#EXTM3U\n#EXT-X-VERSION:3\n#EXT-X-TARGETDURATION:60\n"
   "#EXTINF:60.000,\nseg0.ts\n#EXTINF:23.400,\nseg1.ts\n#EXT-X-ENDLIST\n";
static const char *const LIVE_PLAYLIST =
   "#EXTM3U\n#EXT-X-VERSION:3\n#EXT-X-TARGETDURATION:60\n"
   "#EXTINF:60.000,\nseg0.ts\n#EXTINF:23.400,\nseg1.ts\n";
static const char *const MASTER_PLAYLIST =
   "#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=800000,RESOLUTION=640x360\n"
   "var/360p.m3u8\n";

/* getEmbedExternalView responses for the three associated-link fixtures. The
 * query URL keeps the canonical collection readable (only its slashes and
 * colons are encoded), so one fake can answer all three. */
static const char *const HYDRATED_ARTICLE =
   "{\"data\":{\"$type\":\"app.bsky.embed.external#viewArticle\","
   "\"uri\":\"https://example.com/article\",\"title\":\"AppView article\","
   "\"description\":\"It names its publication and reading time.\","
   "\"image\":\"https://127.0.0.1:1/article.jpg\","
   "\"publisher\":{\"title\":\"Example Press\"},\"readingTime\":6}}";

static const char *const HYDRATED_GALLERY =
   "{\"data\":{\"$type\":\"app.bsky.embed.external#viewGallery\","
   "\"title\":\"Grain gallery\","
   "\"description\":\"Four pictures from one link.\","
   "\"items\":["
   "{\"thumbnail\":\"https://127.0.0.1:1/hg1.jpg\",\"alt\":\"Gallery picture one\",\"aspectRatio\":{\"width\":4,\"height\":3}},"
   "{\"thumbnail\":\"https://127.0.0.1:1/hg2.jpg\",\"alt\":\"Gallery picture two\"},"
   "{\"thumbnail\":\"https://127.0.0.1:1/hg3.jpg\",\"alt\":\"Gallery picture three\"},"
   "{\"thumbnail\":\"https://127.0.0.1:1/hg4.jpg\"}]}}";

static const char *const HYDRATED_LIVESTREAM =
   "{\"data\":{\"$type\":\"app.bsky.embed.external#viewLivestream\","
   "\"title\":\"Live from the studio\","
   "\"description\":\"A hydrated livestream card.\","
   "\"image\":\"https://127.0.0.1:1/live.jpg\",\"active\":true}}";

static int s_external_calls;

static bool
fake_external_fetch(const char *url, cobalt_http_response *out)
{
   s_external_calls++;
   const char *body = NULL;
   if (strstr(url, "site.standard.document")) {
      body = HYDRATED_ARTICLE;
   } else if (strstr(url, "social.grain.gallery")) {
      body = HYDRATED_GALLERY;
   } else if (strstr(url, "app.bsky.video.livestream")) {
      body = HYDRATED_LIVESTREAM;
   }
   if (!body) {
      return false;
   }
   const size_t n = strlen(body);
   out->data = malloc(n + 1);
   if (!out->data) {
      return false;
   }
   memcpy(out->data, body, n + 1);
   out->size = n;
   out->status = 200;
   return true;
}

static const char *
video_post_json(const char *n, const char *playlist)
{
   static char buf[2400];
   snprintf(buf, sizeof buf,
      "{\"posts\":[{\"uri\":\"at://did:plc:abc/app.bsky.feed.post/%s\","
      "\"cid\":\"bafy%s\",\"author\":{\"did\":\"did:plc:abc\",\"handle\":\"ewancroft.uk\"},"
      "\"record\":{\"$type\":\"app.bsky.feed.post\",\"text\":\"clip\","
      "\"createdAt\":\"2026-10-01T10:00:00.000Z\"},"
      "\"embed\":{\"$type\":\"app.bsky.embed.video#view\",\"cid\":\"bafyvid\","
      "\"playlist\":\"%s\",\"thumbnail\":\"https://video.test/th/%s.jpg\","
      "\"alt\":\"a clip\"},"
      "\"likeCount\":0,\"repostCount\":0,\"replyCount\":0,"
      "\"indexedAt\":\"2026-10-01T10:00:00.000Z\"}]}", n, n, playlist, n);
   return buf;
}

static void
check_video_durations(void)
{
   cobalt_video_duration_set_fetcher(fake_fetch);
   cobalt_video_duration_reset_for_test();

   /* Parsing: the duration of a finished playlist is its EXTINF sum, and a
    * master or live playlist has none. Wolfram does the parsing. */
   double seconds = 0.0;
   CHECK(cobalt_video_duration_parse(VOD_PLAYLIST, strlen(VOD_PLAYLIST), &seconds));
   CHECK(seconds > 83.39 && seconds < 83.41);
   CHECK(!cobalt_video_duration_parse(MASTER_PLAYLIST, strlen(MASTER_PLAYLIST), &seconds));
   CHECK(!cobalt_video_duration_parse(LIVE_PLAYLIST, strlen(LIVE_PLAYLIST), &seconds));

   /* A feed flatten fetches nothing: the playlist URI is only recorded. */
   static cobalt_feed feed;
   static wf_agent_post_list list;
   memset(&feed, 0, sizeof feed);
   memset(&list, 0, sizeof list);
   const char *json = video_post_json("v1", "https://video.test/pl/v1.m3u8");
   CHECK(wf_agent_parse_posts(json, strlen(json), &list) == WF_OK);
   CHECK(cobalt_feed_append_posts_from_wolfram(&feed, &list, NULL, 0) == 1);
   CHECK(feed.count == 1);
   CHECK(feed.posts[0].link.video);
   CHECK_STR(feed.posts[0].link.video_playlist, "https://video.test/pl/v1.m3u8");
   CHECK(cobalt_video_duration_drain() == 0);
   CHECK(s_fake_calls == 0);

   /* The first draw queues the fetch, and nothing shows until it resolves. */
   s_fake_body = VOD_PLAYLIST;
   CHECK(cobalt_video_duration_lookup(feed.posts[0].link.video_playlist) == NULL);
   CHECK(s_fake_calls == 0);
   CHECK(cobalt_video_duration_drain() == 1);
   CHECK(s_fake_calls == 1);
   CHECK_STR(s_fake_url, "https://video.test/pl/v1.m3u8");
   CHECK_STR(cobalt_video_duration_lookup(feed.posts[0].link.video_playlist), "1:23");

   /* Later draws, frame after frame, read the stored text and fetch nothing. */
   for (int i = 0; i < 5; i++) {
      CHECK_STR(cobalt_video_duration_lookup(feed.posts[0].link.video_playlist), "1:23");
   }
   CHECK(cobalt_video_duration_drain() == 0);
   CHECK(s_fake_calls == 1);

   /* A master playlist shows no duration, and is not fetched again. */
   static cobalt_feed master_feed;
   static wf_agent_post_list master_list;
   memset(&master_feed, 0, sizeof master_feed);
   memset(&master_list, 0, sizeof master_list);
   const char *master_json = video_post_json("v2", "https://video.test/pl/v2.m3u8");
   CHECK(wf_agent_parse_posts(master_json, strlen(master_json), &master_list) == WF_OK);
   CHECK(cobalt_feed_append_posts_from_wolfram(&master_feed, &master_list, NULL, 0) == 1);
   s_fake_body = MASTER_PLAYLIST;
   CHECK(cobalt_video_duration_lookup(master_feed.posts[0].link.video_playlist) == NULL);
   CHECK(cobalt_video_duration_drain() == 1);
   CHECK(cobalt_video_duration_lookup(master_feed.posts[0].link.video_playlist) == NULL);
   CHECK(cobalt_video_duration_lookup(master_feed.posts[0].link.video_playlist) == NULL);
   CHECK(cobalt_video_duration_drain() == 0);
   /* The master is fetched, then its one variant, and nothing below that. */
   CHECK(s_fake_calls == 3);
   CHECK_STR(s_fake_url, "https://video.test/pl/var/360p.m3u8");

   /* A master whose variant is a finished playlist shows that variant's duration. */
   static cobalt_feed var_feed;
   static wf_agent_post_list var_list;
   memset(&var_feed, 0, sizeof var_feed);
   memset(&var_list, 0, sizeof var_list);
   const char *var_json = video_post_json("v5", "https://video.test/pl/v5.m3u8");
   CHECK(wf_agent_parse_posts(var_json, strlen(var_json), &var_list) == WF_OK);
   CHECK(cobalt_feed_append_posts_from_wolfram(&var_feed, &var_list, NULL, 0) == 1);
   s_fake_variant_body = VOD_PLAYLIST;
   CHECK(cobalt_video_duration_lookup(var_feed.posts[0].link.video_playlist) == NULL);
   CHECK(cobalt_video_duration_drain() == 1);
   CHECK_STR(cobalt_video_duration_lookup(var_feed.posts[0].link.video_playlist), "1:23");
   CHECK(s_fake_calls == 5);
   s_fake_variant_body = NULL;

   /* A failed fetch and a live playlist both leave the duration unknown. */
   s_fake_body = NULL;
   CHECK(cobalt_video_duration_lookup("https://video.test/pl/v3.m3u8") == NULL);
   CHECK(cobalt_video_duration_drain() == 1);
   CHECK(cobalt_video_duration_lookup("https://video.test/pl/v3.m3u8") == NULL);
   CHECK(s_fake_calls == 6);
   s_fake_body = LIVE_PLAYLIST;
   CHECK(cobalt_video_duration_lookup("https://video.test/pl/v4.m3u8") == NULL);
   CHECK(cobalt_video_duration_drain() == 1);
   CHECK(cobalt_video_duration_lookup("https://video.test/pl/v4.m3u8") == NULL);
   CHECK(s_fake_calls == 7);

   wf_agent_post_list_free(&list);
   wf_agent_post_list_free(&master_list);
   cobalt_video_duration_set_fetcher(NULL);
   cobalt_video_duration_reset_for_test();
}

static int
distinct_colours(SDL_Surface *s)
{
   int n = 0;
   uint32_t seen[64];
   const uint8_t *p = s->pixels;
   for (int y = 0; y < s->h; y += 3)
      for (int x = 0; x < s->w; x += 3) {
         uint32_t v = *(const uint32_t *) (p + y * s->pitch + x * 4);
         int k = 0;
         while (k < n && seen[k] != v) k++;
         if (k == n && n < 64) seen[n++] = v;
      }
   return n;
}

static cobalt_render *g_tv, *g_drc;
static cobalt_app *g_app;
static cobalt_input g_in;
static const char *g_dir;

static void
draw_frame(void)
{
   cobalt_render_begin(g_tv);
   cobalt_app_draw(g_app, g_tv, COBALT_SURFACE_TV);
   cobalt_render_end(g_tv);
   cobalt_render_begin(g_drc);
   cobalt_app_draw(g_app, g_drc, COBALT_SURFACE_DRC);
   cobalt_render_end(g_drc);
}

static void
frame(cobalt_button press)
{
   uint32_t now = SDL_GetTicks();
   cobalt_input_begin_frame(&g_in, now);
   if (press != COBALT_BTN_COUNT) g_in.pressed[press] = true;
   cobalt_input_end_frame(&g_in, now);
   cobalt_app_update(g_app, &g_in, now);
   draw_frame();
}

static void
settle(int n)
{
   for (int i = 0; i < n; i++) { frame(COBALT_BTN_COUNT); SDL_Delay(16); }
}

/* Pumps frames until `cond` is true, or `timeout_ms` of wall clock passes.
 *
 * Scene transitions wait on a network job, and a fixed settle raced it: when
 * the mock PDS answered slower than the settle, the check below read the old
 * screen and every later key went to the wrong one, turning one slow fetch
 * into dozens of failures. Waiting for the state the next check needs removes
 * that race; a timeout names the condition that never became true. */
#define WAIT_UNTIL(cond, timeout_ms) do {                                      \
   const uint32_t wait_deadline = SDL_GetTicks() + (uint32_t) (timeout_ms);    \
   int wait_frames = 0;                                                        \
   while (!(cond) && SDL_GetTicks() < wait_deadline) {                         \
      frame(COBALT_BTN_COUNT);                                                 \
      SDL_Delay(16);                                                           \
      wait_frames++;                                                           \
   }                                                                           \
   if (!(cond)) {                                                              \
      printf("wait: %s still false after %d ms (%d frames)\n", #cond,          \
             (int) (timeout_ms), wait_frames);                                 \
   }                                                                           \
} while (0)

static void
shoot(const char *scene)
{
   /* WAIT_UNTIL can change state without drawing again, so read the current
    * state here rather than the last frame that happened to be presented. */
   draw_frame();
   cobalt_render *rs[2] = { g_tv, g_drc };
   const char *names[2] = { "tv", "drc" };
   for (int i = 0; i < 2; i++) {
      SDL_Renderer *rd = cobalt_render_sdl_renderer(rs[i]);
      CHECK(rd != NULL);
      if (!rd) continue;
      int w, h;
      SDL_GetRendererOutputSize(rd, &w, &h);
      SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888);
      CHECK(SDL_RenderReadPixels(rd, NULL, SDL_PIXELFORMAT_ARGB8888, s->pixels, s->pitch) == 0);
      int dc = distinct_colours(s);
      printf("%s/%s: %dx%d distinct colours (sampled) %d\n", scene, names[i], w, h, dc);
      CHECK(dc > 4);
      char path[512];
      snprintf(path, sizeof path, "%s/%s-%s.bmp", g_dir, scene, names[i]);
      SDL_SaveBMP(s, path);
      SDL_FreeSurface(s);
   }
}

/* One pixel from the last presented frame, for checks that a palette change
 * actually reached the baked background rather than only the new text. */
static uint32_t
read_pixel(cobalt_render *r, int x, int y)
{
   SDL_Renderer *rd = cobalt_render_sdl_renderer(r);
   const SDL_Rect one = { x, y, 1, 1 };
   uint32_t pixel = 0;

   CHECK(rd != NULL);
   if (!rd) return 0;
   CHECK(SDL_RenderReadPixels(rd, &one, SDL_PIXELFORMAT_ARGB8888, &pixel,
                              (int) sizeof(pixel)) == 0);
   return pixel;
}

/* Back is a no-op on home, so spamming it reaches home from anywhere. */
static void
go_home(void)
{
   for (int i = 0; i < 8; i++) {
      frame(COBALT_BTN_BACK);
      settle(4);
   }
}

/* A finger released at (x, y) in GamePad coordinates for one frame. */
static void
tap(int x, int y)
{
   uint32_t now = SDL_GetTicks();
   cobalt_input_begin_frame(&g_in, now);
   g_in.touch_x = x;
   g_in.touch_y = y;
   g_in.touch_ended = true;
   cobalt_input_end_frame(&g_in, now);
   cobalt_app_update(g_app, &g_in, now);
   cobalt_render_begin(g_tv);
   cobalt_app_draw(g_app, g_tv, COBALT_SURFACE_TV);
   cobalt_render_end(g_tv);
   cobalt_render_begin(g_drc);
   cobalt_app_draw(g_app, g_drc, COBALT_SURFACE_DRC);
   cobalt_render_end(g_drc);
}

static void
tap_rect_centre(const SDL_Rect *r)
{
   tap(r->x + r->w / 2, r->y + r->h / 2);
}

/* Taps the Cancel key of an open keyboard, using the rects recorded while it
 * was drawn. Cancel is the key before Emoji on both function rows, so this
 * works for a handle field and a multiline reply alike. Fixed coordinates
 * drifted as soon as the typing panel was sized to its content. */
static void
tap_keyboard_cancel(const cobalt_keyboard *kb)
{
   CHECK(kb->hit_valid && kb->hit_count >= 2);
   if (kb->hit_valid && kb->hit_count >= 2) {
      tap_rect_centre(&kb->hit[kb->hit_count - 2]);
   }
}

/* A finger pressed at (x, from), dragged to (x, to) and lifted. The touch state
 * lives across frames, which is what the screens read to drag a list. */
static void
drag_to(int x, int from, int to)
{
   const float sx = 1.0f / (float) COBALT_DRC_WIDTH;
   const float sy = 1.0f / (float) COBALT_DRC_HEIGHT;
   SDL_Event e;
   memset(&e, 0, sizeof e);
   e.tfinger.x = (float) x * sx;

   e.type = SDL_FINGERDOWN;
   e.tfinger.y = (float) from * sy;
   cobalt_input_handle_event(&g_in, &e);
   frame(COBALT_BTN_COUNT);

   e.type = SDL_FINGERMOTION;
   e.tfinger.y = (float) to * sy;
   cobalt_input_handle_event(&g_in, &e);
   frame(COBALT_BTN_COUNT);

   e.type = SDL_FINGERUP;
   cobalt_input_handle_event(&g_in, &e);
   frame(COBALT_BTN_COUNT);
}

/* Home selection is linear and wraps; the app remembers it across screens.
 * Must match COBALT_HOME_MENU_COUNT in app/app_internal.h. */
#define HOME_MENU_COUNT 16

static void
open_home_item(int idx)
{
   go_home();
   {
      /* Both screens use the same four-column grid, so up and down move one
       * whole row and left and right move within it. */
      const int start = cobalt_app_home_selection(g_app);
      frame(COBALT_BTN_DOWN); settle(2);
      CHECK(cobalt_app_home_selection(g_app) ==
            (start + COBALT_HOME_COLS) % COBALT_HOME_MENU_COUNT);
      frame(COBALT_BTN_UP); settle(2);
      CHECK(cobalt_app_home_selection(g_app) == start);
   }
   for (int n = (idx - cobalt_app_home_selection(g_app) + COBALT_HOME_MENU_COUNT) % COBALT_HOME_MENU_COUNT; n > 0; n--) {
      frame(COBALT_BTN_RIGHT);
      settle(2);
   }
   if (cobalt_app_home_selection(g_app) != idx) printf("nav: wanted %d got %d\n", idx, cobalt_app_home_selection(g_app));
   CHECK(cobalt_app_home_selection(g_app) == idx);
   /* Most entries open a screen; "TV display" changes the display mode and
    * stays on Home, so either change means the press was accepted. */
   const cobalt_display_mode display_before = cobalt_app_display(g_app);
   frame(COBALT_BTN_CONFIRM);
   {
      const uint32_t deadline = SDL_GetTicks() + 5000;
      while (cobalt_app_screen(g_app) == COBALT_SCREEN_HOME &&
             cobalt_app_display(g_app) == display_before &&
             SDL_GetTicks() < deadline) {
         frame(COBALT_BTN_COUNT);
         SDL_Delay(16);
      }
      if (cobalt_app_screen(g_app) == COBALT_SCREEN_HOME &&
          cobalt_app_display(g_app) == display_before) {
         printf("open_home_item(%d): nothing opened (selection %d, state %d, popup %p)\n",
                idx, cobalt_app_home_selection(g_app), (int) cobalt_session_state(),
                (const void *) cobalt_app_popup(g_app));
      }
   }
}


static const cobalt_popup *
popup(void)
{
   return cobalt_app_popup(g_app);
}

/* The row of the first open-popup item of this kind, or -1. */
static int
popup_index(cobalt_popup_kind kind)
{
   const cobalt_popup *p = popup();
   for (int i = 0; p && i < p->count; i++)
      if (p->items[i].kind == kind) return i;
   return -1;
}

/* Presses DOWN until the open popup's cursor sits on row idx. */
static void
popup_select(int idx)
{
   const cobalt_popup *p = popup();
   CHECK(p != NULL && idx >= 0 && idx < p->count);
   for (int n = 0; p && p->selected != idx && n < COBALT_POPUP_MAX; n++) {
      frame(COBALT_BTN_DOWN); settle(2);
      p = popup();
   }
   CHECK(p != NULL && p->selected == idx);
}

/* Reaches the timeline from anywhere, with no popup open. */
static void
open_timeline(void)
{
   go_home();
   open_home_item(0);
   WAIT_UNTIL(cobalt_app_screen(g_app) == COBALT_SCREEN_TIMELINE, 5000);
   CHECK(cobalt_app_screen(g_app) == COBALT_SCREEN_TIMELINE);
   CHECK(popup() == NULL);
}

/* Moves the timeline cursor to card idx, one row at a time, and checks it. */
static void
select_timeline(int idx)
{
   int sel, scr;
   cobalt_app_timeline_position(g_app, &sel, &scr);
   for (int n = sel; n < idx; n++) { frame(COBALT_BTN_DOWN); settle(3); }
   for (int n = sel; n > idx; n--) { frame(COBALT_BTN_UP); settle(3); }
   cobalt_app_timeline_position(g_app, &sel, &scr);
   CHECK(sel == idx);
}

/* Opens the More menu on timeline card idx, checking the state first. */
static void
open_post_menu(int idx)
{
   open_timeline();
   select_timeline(idx);
   frame(COBALT_BTN_ALT_Y); settle(5);
   CHECK(popup() != NULL && popup()->open);
   CHECK(cobalt_app_screen(g_app) == COBALT_SCREEN_TIMELINE);
}

/* Centre of a Settings row on the GamePad, matching app_home.c's draw: a
 * fingertip-height row (body * 2 + 2) with half a gap between rows. */
static int
settings_row_y(int row)
{
   const cobalt_metrics *m = cobalt_render_metrics(g_drc);
   const int row_h = m->font_body * 2 + 2;
   return cobalt_content_top(g_drc) + row * (row_h + m->gap / 2) + row_h / 2;
}

/* A checksum of the TV frame inside `rect`, and how many of its pixels are
 * dark enough to be text. Reads the frame the last update drew. */
static void
tv_region(const SDL_Rect *rect, uint32_t *sum, int *dark)
{
   SDL_Renderer *rd = cobalt_render_sdl_renderer(g_tv);
   int w, h;
   SDL_GetRendererOutputSize(rd, &w, &h);
   SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888);
   CHECK(SDL_RenderReadPixels(rd, NULL, SDL_PIXELFORMAT_ARGB8888, s->pixels, s->pitch) == 0);
   *sum = 2166136261u;
   *dark = 0;
   for (int y = rect->y; y < rect->y + rect->h && y < h; y++)
      for (int x = rect->x; x < rect->x + rect->w && x < w; x++) {
         const uint32_t v = *(const uint32_t *) ((const uint8_t *) s->pixels + y * s->pitch + x * 4);
         *sum = (*sum ^ v) * 16777619u;
         const int lum = (int) ((v >> 16) & 255) + (int) ((v >> 8) & 255) + (int) (v & 255);
         if (lum < 450) (*dark)++;
      }
   SDL_FreeSurface(s);
}

/* The TV's right-hand detail column, from the same metrics the draw uses. */
static SDL_Rect
tv_detail_column(void)
{
   const cobalt_metrics *m = cobalt_render_metrics(g_tv);
   const int list_w = (m->width - 2 * m->pad_edge - m->gap) * 2 / 5;
   const int x = m->pad_edge + list_w + m->gap;
   const int top = cobalt_content_top(g_tv);
   const SDL_Rect r = { x, top, m->width - m->pad_edge - x, m->height - top - m->pad_edge - 24 };
   return r;
}

/* Presses one button n times, a frame each. */
static void
press_n(cobalt_button btn, int n)
{
   for (int i = 0; i < n; i++) { frame(btn); settle(1); }
}

/* A console-OAuth request that is never answered, to draw the waiting screen
 * with a URL as long as a real pushed request's. */
static bool g_shot_long_url; /* one too long for a QR code */

static cobalt_oauth_status
shot_begin(void *ctx, const char *handle, const char *scope,
           cobalt_oauth_prompt *prompt, void **pending)
{
   (void) ctx; (void) handle; (void) scope;
   snprintf(prompt->url, sizeof prompt->url,
            "https://bsky.social/oauth/authorize?client_id=https%%3A%%2F%%2Fcroft.click"
            "%%2Foauth%%2Fcobalt%%2Fclient-metadata.json&request_uri=urn%%3Aietf%%3A"
            "params%%3Aoauth%%3Arequest_uri%%3Areq-0123456789abcdef0123456789abcdef");
   if (g_shot_long_url) {
      const size_t used = strlen(prompt->url);
      memset(prompt->url + used, 'a', sizeof prompt->url - used - 1);
      prompt->url[sizeof prompt->url - 1] = '\0';
   }
   snprintf(prompt->code, sizeof prompt->code, "D21F-0EDF");
   *pending = prompt;
   return COBALT_OAUTH_OK;
}

static cobalt_oauth_status
shot_poll(void *pending, cobalt_oauth_callback *callback)
{
   (void) pending; (void) callback;
   return COBALT_OAUTH_PENDING;
}

static cobalt_oauth_status
shot_typed(void *pending, const char *text, cobalt_oauth_callback *callback)
{
   (void) pending; (void) text; (void) callback;
   return COBALT_OAUTH_BAD_INPUT;
}

static void
shot_end(void *pending)
{
   (void) pending;
}

static const cobalt_oauth_ops SHOT_OPS = {
   NULL, shot_begin, shot_poll, shot_typed, NULL, shot_end, NULL, NULL, NULL,
};

static void
shoot_oauth_signin(void)
{
   cobalt_oauth_set_ops(&SHOT_OPS);
   g_app->screen = COBALT_SCREEN_SIGN_IN;
   settle(2);
   cobalt_signin_set_status(&g_app->signin, "Enter your handle, not a DID.", true);
   shoot("signin-oauth-offered");
   CHECK(cobalt_session_begin_oauth_direct("ewancroft.test"));
   WAIT_UNTIL(cobalt_session_pair_url()[0] != '\0', 5000);
   settle(3);
   CHECK(g_app->signin.qr_size > 0);
   shoot("signin-oauth-waiting");
   /* The fullest the screen gets: long URL, match code and a note. */
   CHECK(cobalt_session_submit_code("nope"));
   WAIT_UNTIL(cobalt_session_code_note()[0] != '\0', 5000);
   shoot("signin-oauth-note");
   frame(COBALT_BTN_ALT_X);
   settle(2);
   CHECK(g_app->signin.typing_code);
   shoot("signin-oauth-code");
   cobalt_session_cancel_sign_in();
   WAIT_UNTIL(!cobalt_session_busy(), 5000);
   settle(3);
   /* The longest URL Cobalt holds has no QR code, and is spelled out. */
   g_shot_long_url = true;
   g_app->screen = COBALT_SCREEN_SIGN_IN;
   CHECK(cobalt_session_begin_oauth_direct("ewancroft.test"));
   WAIT_UNTIL(cobalt_session_pair_url()[0] != '\0', 5000);
   settle(3);
   CHECK(g_app->signin.qr_size == 0);
   shoot("signin-oauth-long-url");
   CHECK(cobalt_session_submit_code("nope"));
   WAIT_UNTIL(cobalt_session_code_note()[0] != '\0', 5000);
   shoot("signin-oauth-long-url-note");
   cobalt_session_cancel_sign_in();
   WAIT_UNTIL(!cobalt_session_busy(), 5000);
   settle(3);
   g_shot_long_url = false;
   cobalt_oauth_set_ops(NULL);
   g_app->screen = COBALT_SCREEN_HOME;
   settle(3);
}

int
main(int argc, char **argv)
{
   /* A redirected stdout is block buffered, which loses the FAIL lines that
    * would explain a crash. */
   setvbuf(stdout, NULL, _IOLBF, 0);
   g_dir = argc > 1 ? argv[1] : ".";
   const char *font = argc > 2 ? argv[2] : "../romfs/font.ttf";
   SDL_setenv("SDL_VIDEODRIVER", "dummy", 1);
   SDL_SetHint(SDL_HINT_RENDER_DRIVER, "software");
   CHECK(SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER) == 0);
   if (TTF_Init() != 0) { printf("TTF_Init failed\n"); return 1; }
   CHECK(cobalt_userdata_init(0x80000001u) == COBALT_USERDATA_READY);
   /* Large, four-figure values, so Diagnostics shows its longest heap line. */
   const cobalt_heap_numbers heap = { 1000u << 20, 900u << 20, 888u << 20,
                                      12u << 20,   8u << 20 };
   cobalt_test_set_heap(&heap);
   (void) cobalt_session_init();
   check_video_durations();
   cobalt_external_card_set_fetcher(fake_external_fetch);
   cobalt_external_card_reset_for_test();

   g_tv = cobalt_render_create(COBALT_SURFACE_TV, font, false);
   g_drc = cobalt_render_create(COBALT_SURFACE_DRC, font, false);
   CHECK(g_tv && g_drc);
   if (!g_tv || !g_drc) return 1;
   CHECK(cobalt_render_has_font(g_tv));
   g_app = cobalt_app_create();
   CHECK(g_app != NULL);
   cobalt_input_init(&g_in);

   /* A line break in a post is a break, not a space: three lines, not one
    * long one, and a blank line still counts as a line of its own. */
   CHECK(cobalt_text_wrapped_lines(g_tv, COBALT_FONT_BODY, "one\ntwo\nthree", 400) == 3);
   CHECK(cobalt_text_wrapped_lines(g_tv, COBALT_FONT_BODY, "one\n\ntwo", 400) == 3);

   /* The post face is a real separate font: changing the scale reopens it and
    * drops the wrap cache, so both the glyph height and the line breaks move
    * on the very next measurement. */
   {
      static const char *const long_text =
         "word word word word word word word word word word word word "
         "word word word word word word word word word word word word "
         "word word word word word word word word word word word word";
      cobalt_post sample;

      memset(&sample, 0, sizeof sample);
      snprintf(sample.author, sizeof sample.author, "Author");
      snprintf(sample.handle, sizeof sample.handle, "@author.test");
      snprintf(sample.text, sizeof sample.text, "%s", long_text);

      CHECK(cobalt_render_text_scale(g_drc) == (int) COBALT_TEXT_SCALE_NORMAL);
      const int normal_h = cobalt_font_line_height(g_drc, COBALT_FONT_POST);

      cobalt_render_set_text_scale(g_drc, COBALT_TEXT_SCALE_SMALL);
      const int small_h = cobalt_font_line_height(g_drc, COBALT_FONT_POST);
      const int small_lines = cobalt_text_wrapped_lines(g_drc, COBALT_FONT_POST,
                                                        long_text, 260);
      const int small_card = cobalt_postcard_height(g_drc, &sample, 3, false);

      cobalt_render_set_text_scale(g_drc, COBALT_TEXT_SCALE_LARGE);
      const int large_h = cobalt_font_line_height(g_drc, COBALT_FONT_POST);
      const int large_lines = cobalt_text_wrapped_lines(g_drc, COBALT_FONT_POST,
                                                        long_text, 260);
      const int large_card = cobalt_postcard_height(g_drc, &sample, 3, false);

      CHECK(small_h > 0 && normal_h > 0 && large_h > 0);
      CHECK(small_h < normal_h && normal_h < large_h);
      CHECK(large_lines > small_lines);
      CHECK(large_card > small_card);
      CHECK(cobalt_render_text_scale(g_drc) == (int) COBALT_TEXT_SCALE_LARGE);

      /* Out-of-range callers are clamped to the menu's own values. */
      cobalt_render_set_text_scale(g_drc, 1);
      CHECK(cobalt_render_text_scale(g_drc) == (int) COBALT_TEXT_SCALE_SMALL);
      cobalt_render_set_text_scale(g_drc, 400);
      CHECK(cobalt_render_text_scale(g_drc) == (int) COBALT_TEXT_SCALE_LARGE);
      cobalt_render_set_text_scale(g_drc, COBALT_TEXT_SCALE_NORMAL);
   }

   settle(5);
   shoot("home-signedout");
   shoot_oauth_signin();

   wf_mock_pds *pds = NULL;
   int port = 0;
   CHECK(wf_mock_pds_start(&pds, &port) == WF_OK);
   register_fixtures(pds);

   char svc[64];
   snprintf(svc, sizeof svc, "http://127.0.0.1:%d", port);
   CHECK(cobalt_session_begin_login(svc, "ewancroft.test", "app-pass"));
   /* Bounded by time, not by poll count: a loaded machine can take well over
    * a second to finish the login against the mock PDS (cobalt#226). */
   const uint32_t signin_deadline = SDL_GetTicks() + 10000;
   while (cobalt_session_state() != COBALT_AUTH_SIGNED_IN && SDL_GetTicks() < signin_deadline) {
      cobalt_job_result jr;
      (void) cobalt_session_poll(&jr);
      SDL_Delay(5);
   }
   if (cobalt_session_state() != COBALT_AUTH_SIGNED_IN)
      printf("sign-in did not finish within 10 s against the mock PDS (state %d)\n",
             (int) cobalt_session_state());
   CHECK(cobalt_session_state() == COBALT_AUTH_SIGNED_IN);
   WAIT_UNTIL(cobalt_session_feed()->count >= 11 && !cobalt_session_busy(), 5000);
   settle(2);
   shoot("timeline");
   /* The gallery and enhanced external views are separate embed shapes, not
    * extra fields on the images/link shapes the older parser reads. */
   {
      const cobalt_feed *feed = cobalt_session_feed();
      CHECK(feed->count >= 7);
      const cobalt_post *link = &feed->posts[5];
      CHECK(link->link.reading_time == 4);
      CHECK_STR(link->link.source_title, "Example Press");
      const cobalt_post *gallery = &feed->posts[6];
      CHECK(gallery->image_count == 3);
      CHECK_STR(gallery->images[0].alt, "Gallery one");
      CHECK(gallery->images[0].aspect_w == 4 && gallery->images[0].aspect_h == 3);
      CHECK(gallery->embed_note[0] == '\0');

      /* The first associatedRef is what the hydrated-card request resolves. */
      CHECK(feed->count >= 11);
      CHECK_STR(feed->posts[7].link.canonical_uri,
                "at://did:plc:abc/site.standard.document/article");
      CHECK_STR(feed->posts[8].link.canonical_uri,
                "at://did:plc:abc/social.grain.gallery/3g");
      CHECK_STR(feed->posts[9].link.canonical_uri,
                "at://did:plc:abc/app.bsky.video.livestream/3live");
   }
   for (int k = 2; k <= 5; k++) {
      frame(COBALT_BTN_DOWN); settle(25);
      char nm[24]; snprintf(nm, sizeof nm, "timeline-%d", k);
      shoot(nm);
   }
   /* The source/reading-time footer and the gallery row are drawn shapes, so
    * keep a frame of each beside the other timeline cases. */
   select_timeline(5);
   settle(8);
   shoot("timeline-external");
   select_timeline(6);
   settle(8);
   shoot("timeline-gallery");

   /* The richer cards are fetched only after their card is drawn, and the
    * first draw queues rather than waits. Drain the three fixtures, then draw
    * again so the screenshots show the hydrated form. */
   select_timeline(7);
   settle(8);
   cobalt_external_card_drain();
   settle(8);
   CHECK(cobalt_external_card_lookup("https://example.com/article",
      "at://did:plc:abc/site.standard.document/article") != NULL);
   shoot("timeline-external-article");
   select_timeline(8);
   settle(8);
   cobalt_external_card_drain();
   settle(8);
   CHECK(cobalt_external_card_lookup("https://example.com/gallery",
      "at://did:plc:abc/social.grain.gallery/3g") != NULL);
   shoot("timeline-external-gallery");
   select_timeline(9);
   settle(8);
   cobalt_external_card_drain();
   settle(8);
   CHECK(cobalt_external_card_lookup("https://example.com/live",
      "at://did:plc:abc/app.bsky.video.livestream/3live") != NULL);
   shoot("timeline-external-livestream");
   CHECK(s_external_calls == 3);

   select_timeline(5);
   settle(8);
   /* Backing out of a thread must return to the same card, not the top. */
   {
      int sel0, scr0, sel1, scr1;
      cobalt_app_timeline_position(g_app, &sel0, &scr0);
      CHECK(sel0 > 0);
      frame(COBALT_BTN_CONFIRM);
      WAIT_UNTIL(cobalt_app_screen(g_app) == COBALT_SCREEN_THREAD, 5000);
      CHECK(cobalt_app_screen(g_app) == COBALT_SCREEN_THREAD);
      frame(COBALT_BTN_BACK); settle(10);
      CHECK(cobalt_app_screen(g_app) == COBALT_SCREEN_TIMELINE);
      cobalt_app_timeline_position(g_app, &sel1, &scr1);
      CHECK(sel1 == sel0 && scr1 == scr0);
      /* And through the More menu to a profile and back. */
      frame(COBALT_BTN_ALT_Y); settle(5);
      frame(COBALT_BTN_CONFIRM);
      WAIT_UNTIL(cobalt_app_screen(g_app) == COBALT_SCREEN_PROFILE, 5000);
      frame(COBALT_BTN_BACK); settle(10);
      cobalt_app_timeline_position(g_app, &sel1, &scr1);
      printf("timeline position %d/%d -> %d/%d, screen %d\n", sel0, scr0, sel1, scr1,
             (int) cobalt_app_screen(g_app));
      CHECK(sel1 == sel0 && scr1 == scr0);
   }
   for (int k = 0; k < 5; k++) { frame(COBALT_BTN_UP); settle(3); }
   settle(20);

   frame(COBALT_BTN_CONFIRM);
   WAIT_UNTIL(cobalt_app_screen(g_app) == COBALT_SCREEN_THREAD, 5000);
   settle(2);
   shoot("thread");
   /* The thread's More menu offers the conversation mute, chosen from the
    * root rather than the reply the cursor is on. */
   frame(COBALT_BTN_ALT_Y);
   settle(5);
   CHECK(popup_index(COBALT_POPUP_THREAD_MUTE) >= 0);
   shoot("thread-menu");
   frame(COBALT_BTN_BACK);
   settle(5);
   CHECK(popup() == NULL);
   for (int k = 0; k < 2; k++) { frame(COBALT_BTN_DOWN); settle(5); }
   shoot("thread-scrolled");
   for (int k = 0; k < 2; k++) { frame(COBALT_BTN_UP); settle(5); }

   frame(COBALT_BTN_BACK);
   settle(10);
   frame(COBALT_BTN_ALT_Y);
   settle(5);
   shoot("timeline-menu");

   /* A tap outside the popup's panel closes it without choosing anything. */
   {
      const cobalt_popup *p = cobalt_app_popup(g_app);
      CHECK(p != NULL && p->open && p->count >= 2);
      tap(5, 5);
      settle(3);
      CHECK(cobalt_app_popup(g_app) == NULL);
      CHECK(cobalt_app_screen(g_app) == COBALT_SCREEN_TIMELINE);

      /* A tap on a row picks it: row 0 is "View profile", which navigates. */
      frame(COBALT_BTN_ALT_Y);
      settle(5);
      p = cobalt_app_popup(g_app);
      CHECK(p != NULL && p->open && p->hit_valid);
      /* CHECK carries on, so no popup must not be read. */
      if (p != NULL) {
         CHECK(p->hit[0].w > 0 && p->hit[0].h > 0);
         tap_rect_centre(&p->hit[0]);
      }
      WAIT_UNTIL(cobalt_app_screen(g_app) == COBALT_SCREEN_PROFILE, 5000);
      CHECK(cobalt_app_popup(g_app) == NULL);
      CHECK(cobalt_app_screen(g_app) == COBALT_SCREEN_PROFILE);
      /* The profile's More menu carries what X, Y and + used to do (cobalt#109). */
      {
         frame(COBALT_BTN_ALT_Y); settle(5);
         const cobalt_popup *p = cobalt_app_popup(g_app);
         CHECK(p != NULL && p->open);
         bool followers = false, following = false, tab = false;
         for (int i = 0; p && i < p->count; i++) {
            followers |= p->items[i].kind == COBALT_POPUP_FOLLOWERS;
            following |= p->items[i].kind == COBALT_POPUP_FOLLOWING;
            tab |= p->items[i].kind == COBALT_POPUP_TAB;
         }
         CHECK(followers && following && tab);
         shoot("profile-menu");
         frame(COBALT_BTN_BACK); settle(5);
         CHECK(cobalt_app_popup(g_app) == NULL);
         CHECK(cobalt_app_screen(g_app) == COBALT_SCREEN_PROFILE);
      }
      frame(COBALT_BTN_BACK);
      settle(10);
      CHECK(cobalt_app_screen(g_app) == COBALT_SCREEN_TIMELINE);

      /* The bottom-most row picks too, by its own rect. */
      frame(COBALT_BTN_ALT_Y);
      settle(5);
      p = cobalt_app_popup(g_app);
      CHECK(p != NULL && p->count >= 2);
      if (p != NULL && p->count > 0) {
         tap_rect_centre(&p->hit[p->count - 1]);
      }
      settle(40);
      CHECK(cobalt_app_popup(g_app) == NULL);
      /* Reposted-by opens the actor-list screen; back returns to the timeline. */
      if (cobalt_app_screen(g_app) != COBALT_SCREEN_TIMELINE) {
         frame(COBALT_BTN_BACK);
         settle(10);
      }
      CHECK(cobalt_app_screen(g_app) == COBALT_SCREEN_TIMELINE);
   }

   /* Nested routes: timeline -> thread -> profile -> thread must unwind one
    * step at a time, back through each screen it came from, to the timeline.
    * A single return slot used to be overwritten by the inner thread, so B
    * bounced between the profile and the outer thread and never got back. */
   {
      frame(COBALT_BTN_CONFIRM); settle(30);
      CHECK(cobalt_app_screen(g_app) == COBALT_SCREEN_THREAD);
      frame(COBALT_BTN_ALT_Y); settle(5);
      const int prof = popup_index(COBALT_POPUP_PROFILE);
      CHECK(prof >= 0);
      if (prof >= 0) {
         popup_select(prof);
         frame(COBALT_BTN_CONFIRM);
         WAIT_UNTIL(cobalt_app_screen(g_app) == COBALT_SCREEN_PROFILE, 5000);
      }
      CHECK(cobalt_app_screen(g_app) == COBALT_SCREEN_PROFILE);
      frame(COBALT_BTN_DOWN); settle(5);
      frame(COBALT_BTN_CONFIRM);
      WAIT_UNTIL(cobalt_app_screen(g_app) == COBALT_SCREEN_THREAD, 5000);
      CHECK(cobalt_app_screen(g_app) == COBALT_SCREEN_THREAD);
      frame(COBALT_BTN_BACK); settle(10);
      CHECK(cobalt_app_screen(g_app) == COBALT_SCREEN_PROFILE);
      /* Going back to the outer thread fetches it again: the session held the
       * inner conversation, so without the refetch the outer screen showed it. */
      const int requests = cobalt_session_thread_requests();
      frame(COBALT_BTN_BACK);
      CHECK(cobalt_session_thread_requests() == requests + 1);
      settle(10);
      CHECK(cobalt_app_screen(g_app) == COBALT_SCREEN_THREAD);
      frame(COBALT_BTN_BACK); settle(10);
      CHECK(cobalt_app_screen(g_app) == COBALT_SCREEN_TIMELINE);
   }

   /* The TV's detail column (cobalt#111). A short post fits and has no "more"
    * line. A long one gets the line, and L and R scroll its text while the
    * selection stays where it is. */
   {
      int sel, scr;
      select_timeline(2); /* "third post with unicode": short */
      settle(3);
      CHECK(g_app->timeline.detail_max == 0);
      CHECK(g_app->timeline.detail_more.w == 0);

      select_timeline(3); /* the long post */
      settle(3);
      const int tmax = g_app->timeline.detail_max;
      const SDL_Rect more = g_app->timeline.detail_more;
      printf("timeline detail: max %d, more at %d,%d %dx%d\n", tmax, more.x, more.y, more.w, more.h);
      CHECK(tmax > 0);
      CHECK(more.w > 0 && more.h > 0);
      uint32_t more_sum; int more_dark;
      tv_region(&more, &more_sum, &more_dark);
      CHECK(more_dark >= 20); /* the marker's words are drawn, not just its rect recorded */

      const SDL_Rect col = tv_detail_column();
      uint32_t h0, h1, h2; int d0, d1, d2;
      tv_region(&col, &h0, &d0);

      /* (c) L and R scroll the text; the list selection does not move. */
      press_n(COBALT_BTN_SHOULDER_R, 2);
      cobalt_app_timeline_position(g_app, &sel, &scr);
      CHECK(g_app->timeline.detail_scroll == 2);
      CHECK(sel == 3);
      tv_region(&col, &h1, &d1);
      CHECK(h1 != h0);
      shoot("timeline-detail-scrolled");

      /* The offset stops at the text's end, and the list still does not move. */
      press_n(COBALT_BTN_SHOULDER_R, 20);
      CHECK(g_app->timeline.detail_scroll == tmax);
      cobalt_app_timeline_position(g_app, &sel, &scr);
      CHECK(sel == 3);
      /* One press back from the end is one line, not a jump: the state was
       * kept within the bound, not just clamped on the way to the screen. */
      press_n(COBALT_BTN_SHOULDER_L, 1);
      CHECK(g_app->timeline.detail_scroll == tmax - 1);
      press_n(COBALT_BTN_SHOULDER_L, 20);
      CHECK(g_app->timeline.detail_scroll == 0);
      tv_region(&col, &h2, &d2);
      CHECK(h2 == h0); /* back at the top, the same pixels as before */

      /* (d) Moving the selection starts the detail at the top again. */
      press_n(COBALT_BTN_SHOULDER_R, 20);
      CHECK(g_app->timeline.detail_scroll == tmax);
      frame(COBALT_BTN_DOWN); settle(3);
      cobalt_app_timeline_position(g_app, &sel, &scr);
      CHECK(sel == 4);
      CHECK(g_app->timeline.detail_scroll == 0);
      press_n(COBALT_BTN_SHOULDER_R, 20);
      frame(COBALT_BTN_UP); settle(3);
      cobalt_app_timeline_position(g_app, &sel, &scr);
      CHECK(sel == 3);
      CHECK(g_app->timeline.detail_scroll == 0);
      /* Leave the timeline on the long post's top, for the thread below. */
   }

   /* The thread's TV column scrolls the same way (cobalt#111). The fixture's
    * focused post is long, and its reply is what DOWN reaches. */
   {
      int sel0, sel;
      select_timeline(0);
      frame(COBALT_BTN_CONFIRM);
      WAIT_UNTIL(cobalt_app_screen(g_app) == COBALT_SCREEN_THREAD, 5000);
      CHECK(cobalt_app_screen(g_app) == COBALT_SCREEN_THREAD);
      settle(5);
      const int tmax = g_app->thread.detail_max;
      printf("thread detail: max %d\n", tmax);
      CHECK(tmax > 0);
      CHECK(g_app->thread.detail_more.w > 0);
      {
         uint32_t ms; int md;
         tv_region(&g_app->thread.detail_more, &ms, &md);
         CHECK(md >= 20);
      }

      const SDL_Rect col = tv_detail_column();
      uint32_t h0, h1; int d0, d1;
      tv_region(&col, &h0, &d0);
      sel0 = g_app->thread.nav.selected; /* no THREAD case in cobalt_app_view_position */
      press_n(COBALT_BTN_SHOULDER_R, 2);
      CHECK(g_app->thread.detail_scroll == 2);
      sel = g_app->thread.nav.selected;
      CHECK(sel == sel0);
      tv_region(&col, &h1, &d1);
      CHECK(h1 != h0);
      shoot("thread-detail-scrolled");
      press_n(COBALT_BTN_SHOULDER_R, 20);
      CHECK(g_app->thread.detail_scroll == tmax);
      press_n(COBALT_BTN_SHOULDER_L, 1);
      CHECK(g_app->thread.detail_scroll == tmax - 1);

      /* Moving to the reply, with DOWN, starts its column at the top. Up/Down
       * read the GamePad card's text before they leave a post, so keep pressing
       * until the selection has moved. */
      press_n(COBALT_BTN_SHOULDER_R, 20);
      CHECK(g_app->thread.detail_scroll == tmax);
      for (int k = 0; k < 200; k++) {
         sel = g_app->thread.nav.selected;
         if (sel != sel0) break;
         frame(COBALT_BTN_DOWN); settle(1);
      }
      sel = g_app->thread.nav.selected;
      CHECK(sel != sel0);
      CHECK(g_app->thread.detail_scroll == 0);

      frame(COBALT_BTN_BACK); settle(10);
      CHECK(cobalt_app_screen(g_app) == COBALT_SCREEN_TIMELINE);
   }

   /* Facets: timeline card 1 carries a mention, a link and a tag. */
   open_post_menu(1);
   {
      const int link = popup_index(COBALT_POPUP_LINK);
      CHECK(popup_index(COBALT_POPUP_MENTION) >= 0);
      CHECK(popup_index(COBALT_POPUP_TAG) >= 0);
      CHECK(link >= 0);
      shoot("timeline-menu-facets");
      popup_select(link);
      frame(COBALT_BTN_CONFIRM); settle(3);
      const cobalt_popup *p = popup();
      CHECK(p != NULL && p->text_mode);
      CHECK(p != NULL && strstr(p->text, "example.com/page") != NULL);
      shoot("timeline-menu-link");
      frame(COBALT_BTN_BACK); settle(3);
      CHECK(popup() == NULL);
      CHECK(cobalt_app_screen(g_app) == COBALT_SCREEN_TIMELINE);
   }

   /* Reports: the post menu, the reason picker and the explicit send/cancel
    * confirmation. The fixture's posts all belong to the signed-in account,
    * where the action is correctly absent, so this one scene borrows another
    * author and restores it afterwards. Cancel is chosen so nothing is sent. */
   {
      cobalt_feed *feed = (cobalt_feed *) cobalt_session_feed();
      char saved_uri[COBALT_POST_URI_MAX];
      char saved_handle[COBALT_POST_NAME_MAX];
      bool saved_self;

      CHECK(feed->count > 0);
      snprintf(saved_uri, sizeof saved_uri, "%s", feed->posts[0].uri);
      snprintf(saved_handle, sizeof saved_handle, "%s", feed->posts[0].handle);
      saved_self = cobalt_post_uri_is_by(feed->posts[0].uri, cobalt_session_did());
      snprintf(feed->posts[0].uri, sizeof feed->posts[0].uri,
               "at://did:plc:other/app.bsky.feed.post/1");
      snprintf(feed->posts[0].handle, sizeof feed->posts[0].handle, "bob.test");
      open_post_menu(0);
      {
         const int report = popup_index(COBALT_POPUP_REPORT_POST);

         CHECK(report >= 0);
         shoot("timeline-menu-report");
         popup_select(report);
         frame(COBALT_BTN_CONFIRM); settle(3);
         CHECK(popup() != NULL && popup()->items[0].kind == COBALT_POPUP_REPORT_REASON);
         shoot("report-reasons");
         popup_select(0);
         frame(COBALT_BTN_CONFIRM); settle(3);
         CHECK(popup_index(COBALT_POPUP_REPORT_SEND) >= 0);
         CHECK(popup_index(COBALT_POPUP_CANCEL) >= 0);
         shoot("report-confirm");
         popup_select(popup_index(COBALT_POPUP_CANCEL));
         frame(COBALT_BTN_CONFIRM); settle(3);
         CHECK(popup() == NULL);
         CHECK(cobalt_app_screen(g_app) == COBALT_SCREEN_TIMELINE);
      }
      snprintf(feed->posts[0].uri, sizeof feed->posts[0].uri, "%s", saved_uri);
      snprintf(feed->posts[0].handle, sizeof feed->posts[0].handle, "%s", saved_handle);
      CHECK(cobalt_post_uri_is_by(feed->posts[0].uri, cobalt_session_did()) == saved_self);
   }

   /* Profile: card 0's menu opens the author's profile as its first row. */
   open_post_menu(0);
   {
      const int prof = popup_index(COBALT_POPUP_PROFILE);
      CHECK(prof >= 0);
      popup_select(prof);
      frame(COBALT_BTN_CONFIRM);
      WAIT_UNTIL(cobalt_app_screen(g_app) == COBALT_SCREEN_PROFILE, 5000);
      CHECK(popup() == NULL);
      CHECK(cobalt_app_screen(g_app) == COBALT_SCREEN_PROFILE);
   }
   shoot("profile");

   /* The profile's tabs are a visible strip: R steps Posts -> Replies ->
    * Media, each switch fetching the tab and rewinding the cursor. The mock
    * serves the same posts for every filter, so the strip is what is checked. */
   {
      const int before = cobalt_session_profile_tab();
      frame(COBALT_BTN_SHOULDER_R);
      WAIT_UNTIL(cobalt_session_profile_tab() != before && !cobalt_session_busy(), 5000);
      shoot("profile-replies");
      frame(COBALT_BTN_SHOULDER_R);
      WAIT_UNTIL(cobalt_session_profile_tab() == WF_PROFILE_TAB_MEDIA &&
                 !cobalt_session_busy(), 5000);
      shoot("profile-media");
   }

   /* The profile editor on the host, with the write not yet sent. */
   {
      cobalt_profile own;

      memset(&own, 0, sizeof own);
      snprintf(own.display_name, sizeof own.display_name, "Ewan Croft");
      snprintf(own.description, sizeof own.description,
               "Writes C for the Wii U and the 3DS. Sometimes both at once.");
      cobalt_profile_edit_open(&g_app->profile_edit, &own);
      g_app->screen = COBALT_SCREEN_PROFILE_EDIT;
      settle(3);
      shoot("profile-edit");
      g_app->screen = COBALT_SCREEN_PROFILE;
   }

   frame(COBALT_BTN_BACK); settle(10);
   CHECK(cobalt_app_screen(g_app) == COBALT_SCREEN_TIMELINE);
   go_home();
   CHECK(cobalt_app_screen(g_app) == COBALT_SCREEN_HOME);
   shoot("home-signedin");

   /* Bookmarks: the same cards as the timeline, from their own paged list.
    * The mock PDS has no bookmark fixtures, so the page is copied from the
    * loaded timeline here and the layout itself is what is checked. */
   {
      cobalt_feed *marks = (cobalt_feed *) cobalt_session_bookmarks();
      *marks = *cobalt_session_feed();
      for (int i = 0; i < marks->count; i++) {
         marks->posts[i].bookmarked = true;
      }
      g_app->screen = COBALT_SCREEN_BOOKMARKS;
      cobalt_timeline_rewind(&g_app->bookmarks);
      settle(3);
      CHECK(popup() == NULL);
      shoot("bookmarks");
      frame(COBALT_BTN_ALT_Y); settle(5);
      CHECK(popup_index(COBALT_POPUP_BOOKMARK) >= 0);
      CHECK_STR(popup()->items[popup_index(COBALT_POPUP_BOOKMARK)].label,
                "Remove bookmark");
      shoot("bookmarks-menu");
      frame(COBALT_BTN_BACK); settle(3);
      go_home();
   }

   /* Content labels: a covered post, the same post after A lifts the cover,
    * and a media-only cover beside it (cobalt#275). The decisions are set
    * directly; e2e covers how labels become them. */
   {
      cobalt_feed *marks = (cobalt_feed *) cobalt_session_bookmarks();
      *marks = *cobalt_session_feed();
      CHECK(marks->count >= 2);
      marks->posts[0].mod.action = COBALT_MOD_BLUR_CONTENT;
      snprintf(marks->posts[0].mod.reason, sizeof marks->posts[0].mod.reason,
               "Content warning");
      marks->posts[1].mod.action = COBALT_MOD_BLUR_MEDIA;
      snprintf(marks->posts[1].mod.reason, sizeof marks->posts[1].mod.reason,
               "Graphic media");
      snprintf(marks->posts[1].mod.unsupported,
               sizeof marks->posts[1].mod.unsupported, "made-up");
      cobalt_postcard_reveal(NULL);
      g_app->screen = COBALT_SCREEN_BOOKMARKS;
      cobalt_timeline_rewind(&g_app->bookmarks);
      settle(3);
      CHECK(cobalt_postcard_covered(&marks->posts[0]));
      shoot("labels-covered");
      frame(COBALT_BTN_CONFIRM); settle(3);
      CHECK(cobalt_app_screen(g_app) == COBALT_SCREEN_BOOKMARKS);
      CHECK(!cobalt_postcard_covered(&marks->posts[0]));
      shoot("labels-revealed");
      cobalt_postcard_reveal(NULL);
      for (int i = 0; i < marks->count; i++) {
         memset(&marks->posts[i].mod, 0, sizeof marks->posts[i].mod);
      }
      go_home();
   }

   open_home_item(7);
   WAIT_UNTIL(cobalt_app_screen(g_app) == COBALT_SCREEN_NOTIFICATIONS, 5000);
   shoot("notifications");

   /* Y opens the More menu here as it does on the timeline (cobalt#109). */
   {
      frame(COBALT_BTN_ALT_Y); settle(5);
      const cobalt_popup *p = cobalt_app_popup(g_app);
      CHECK(p != NULL && p->open && p->count >= 2);
      bool has_profile = false, has_refresh = false;
      for (int i = 0; p && i < p->count; i++) {
         has_profile |= p->items[i].kind == COBALT_POPUP_PROFILE;
         has_refresh |= p->items[i].kind == COBALT_POPUP_REFRESH;
      }
      CHECK(has_profile && has_refresh);
      shoot("notifications-menu");
      frame(COBALT_BTN_BACK); settle(5);
      CHECK(cobalt_app_popup(g_app) == NULL);
      CHECK(cobalt_app_screen(g_app) == COBALT_SCREEN_NOTIFICATIONS);
   }

   /* Opening a notification's thread or profile and backing out keeps the cursor
    * and scroll (cobalt#110). */
   {
      int sel0, scr0, sel1, scr1;
      frame(COBALT_BTN_DOWN); settle(3);
      cobalt_app_view_position(g_app, COBALT_SCREEN_NOTIFICATIONS, &sel0, &scr0);
      frame(COBALT_BTN_CONFIRM); settle(30);
      if (cobalt_app_screen(g_app) != COBALT_SCREEN_NOTIFICATIONS) {
         frame(COBALT_BTN_BACK); settle(10);
      }
      CHECK(cobalt_app_screen(g_app) == COBALT_SCREEN_NOTIFICATIONS);
      cobalt_app_view_position(g_app, COBALT_SCREEN_NOTIFICATIONS, &sel1, &scr1);
      printf("notifications position %d/%d -> %d/%d\n", sel0, scr0, sel1, scr1);
      CHECK(sel1 == sel0 && scr1 == scr0);
   }

   /* The DM inbox is read-only: the screen opens and says what it can do. */
   open_home_item(8);
   /* The inbox fetch starts when the screen opens. X and Enter are refused
    * while it runs, so wait for it to finish before driving the list. */
   WAIT_UNTIL(cobalt_app_screen(g_app) == COBALT_SCREEN_MESSAGES &&
              !cobalt_session_busy() &&
              cobalt_session_chat_inbox()->count > 0, 5000);
   CHECK(cobalt_app_screen(g_app) == COBALT_SCREEN_MESSAGES);
   shoot("messages");
   /* X starts a conversation: the keyboard takes the list's place. */
   frame(COBALT_BTN_ALT_X);
   settle(5);
   shoot("messages-start");
   /* Cancel, on the keyboard's function row. The rect comes from the last
    * draw, so it follows the content-sized panel. Leaving the keyboard is how
    * the test gets back to the list it opens from — an empty target does not
    * leave it, by design. */
   tap_keyboard_cancel(&g_app->messages.start.kb);
   WAIT_UNTIL(!g_app->messages.start.editing, 1000);
   settle(2);
   /* Opening the conversation fetches its messages and shows them as bubbles. */
   frame(COBALT_BTN_CONFIRM);
   WAIT_UNTIL(cobalt_app_screen(g_app) == COBALT_SCREEN_CHAT_THREAD, 5000);
   CHECK(cobalt_app_screen(g_app) == COBALT_SCREEN_CHAT_THREAD);
   shoot("chat-thread");
   /* Dragging the conversation goes back through it, as Up does: a finger
    * moving down the panel reveals an older message. */
   {
      const int before = cobalt_app_chat_offset(g_app);
      drag_to(300, 120, 120 + 80);
      settle(3);
      if (cobalt_app_chat_offset(g_app) != before + 1) {
         printf("chat drag: %d -> %d\n", before, cobalt_app_chat_offset(g_app));
      }
      CHECK(cobalt_app_chat_offset(g_app) == before + 1);
      drag_to(300, 200, 200 - 80);
      settle(3);
      CHECK(cobalt_app_chat_offset(g_app) == before);
   }
   /* A opens the keyboard for a reply. On the keyboard B is backspace, so it is
    * left by touching its Cancel key, which sits on the bottom row of the GamePad. */
   frame(COBALT_BTN_CONFIRM);
   settle(5);
   shoot("chat-reply");
   /* Cancel on the reply keyboard, from the rect its last draw recorded. */
   tap_keyboard_cancel(&g_app->chat_view.kb);
   WAIT_UNTIL(!g_app->chat_view.replying, 1000);
   settle(2);

   frame(COBALT_BTN_BACK);
   settle(10);
   open_home_item(11); /* diagnostics, after the Updates entry was removed */
   settle(10);
   shoot("diagnostics");

   frame(COBALT_BTN_BACK);
   settle(10);
   open_home_item(3);
   settle(10);
   shoot("compose");

   /* A draft can hold a paragraph break: a post's keyboard has a Ret key, and
    * the break has to show in the box on the pad and in the draft on the TV.
    * The function row is Shift, #+=, Space, Del, Ret, OK, Cancel, Emoji, so
    * Ret is the fifth key. */
   frame(COBALT_BTN_CONFIRM);          /* 'a', the focused key on the home row */
   settle(2);
   for (int k = 0; k < 2; k++) {
      frame(COBALT_BTN_DOWN);          /* down to the function row */
      settle(2);
   }
   for (int k = 0; k < 4; k++) {
      frame(COBALT_BTN_RIGHT);         /* across to Ret */
      settle(2);
   }
   frame(COBALT_BTN_CONFIRM);
   settle(2);
   frame(COBALT_BTN_UP);               /* the row beneath holds 'b' */
   settle(2);
   frame(COBALT_BTN_CONFIRM);
   settle(4);
   shoot("compose-newline");

   /* Back to the home row's first key for the walk out below. */
   frame(COBALT_BTN_UP);
   settle(2);
   for (int k = 0; k < 4; k++) {
      frame(COBALT_BTN_LEFT);
      settle(2);
   }

   /* B is backspace on the keyboard, so leave through its Cancel key: the
    * focus is on row 2, so two Downs reach the function row and Left
    * wraps from column 0 to Cancel. */
   for (int k = 0; k < 2; k++) {
      frame(COBALT_BTN_DOWN);
      settle(2);
   }
   frame(COBALT_BTN_LEFT);   /* wraps to Emoji, the last key */
   settle(2);
   frame(COBALT_BTN_LEFT);   /* then Cancel */
   settle(2);
   frame(COBALT_BTN_CONFIRM);
   settle(5);
   open_home_item(10);
   settle(10);
   shoot("account");

   /* Content labels: opened from Account, then back out to it. */
   frame(COBALT_BTN_DOWN); settle(2);
   frame(COBALT_BTN_DOWN); settle(2);
   frame(COBALT_BTN_DOWN); settle(2);
   frame(COBALT_BTN_CONFIRM); settle(3);
   CHECK(cobalt_app_screen(g_app) == COBALT_SCREEN_LABEL_SETTINGS);
   shoot("label-settings");
   frame(COBALT_BTN_BACK); settle(3);
   CHECK(cobalt_app_screen(g_app) == COBALT_SCREEN_ACCOUNT);

   /* Drafts: a list, then resuming the first one into compose and coming back.
    * The saved text survives the round trip; nothing is sent. */
   {
      cobalt_draft d;

      cobalt_drafts_init(&g_app->drafts);
      memset(&d, 0, sizeof(d));
      snprintf(d.text, sizeof(d.text), "Draft: a thought I want to finish later.");
      d.saved_at = 1700001000;
      d.kind = COBALT_DRAFT_POST;
      CHECK(cobalt_drafts_add(&g_app->drafts, &d));
      memset(&d, 0, sizeof(d));
      snprintf(d.text, sizeof(d.text), "A reply I started, with the thread still here.");
      d.saved_at = 1700001600;
      d.kind = COBALT_DRAFT_REPLY;
      snprintf(d.parent_uri, sizeof(d.parent_uri), "at://a/p/parent");
      snprintf(d.parent_cid, sizeof(d.parent_cid), "parentcid");
      snprintf(d.root_uri, sizeof(d.root_uri), "at://a/p/root");
      snprintf(d.root_cid, sizeof(d.root_cid), "rootcid");
      snprintf(d.reply_to, sizeof(d.reply_to), "alice.test");
      CHECK(cobalt_drafts_add(&g_app->drafts, &d));

      open_home_item(2);
      settle(10);
      CHECK(cobalt_app_screen(g_app) == COBALT_SCREEN_DRAFTS);
      shoot("drafts");
      frame(COBALT_BTN_CONFIRM);
      settle(10);
      CHECK(cobalt_app_screen(g_app) == COBALT_SCREEN_COMPOSE);
      shoot("drafts-resume");
      /* The restored draft opens the keyboard; rather than drive its Cancel
       * key from this scene, put the list back directly and go Home. */
      g_app->screen = COBALT_SCREEN_DRAFTS;
      cobalt_draft_view_open(&g_app->draft_view);
      settle(3);
      CHECK(cobalt_app_screen(g_app) == COBALT_SCREEN_DRAFTS);
      go_home();
   }

   /* Queued posts: an empty queue, then one with two saved posts. */
   frame(COBALT_BTN_BACK);
   settle(10);
   open_home_item(9);
   settle(20);
   CHECK(cobalt_app_screen(g_app) == COBALT_SCREEN_QUEUE);
   shoot("queue-empty");
   frame(COBALT_BTN_BACK);
   settle(10);
   CHECK(cobalt_app_screen(g_app) == COBALT_SCREEN_HOME);
   cobalt_post_queue_add(&g_app->queue, "Saved for later: a draft I wrote on the bus.", 1700000000);
   cobalt_post_queue_add(&g_app->queue, "Second post, waiting until I am online.", 1700000600);
   open_home_item(9);
   settle(20);
   shoot("queue");

   frame(COBALT_BTN_BACK);
   settle(10);
   open_home_item(4);
   settle(10);
   shoot("search");

   for (int k = 0; k < 2; k++) { frame(COBALT_BTN_DOWN); settle(2); }
   frame(COBALT_BTN_LEFT);
   settle(2);
   frame(COBALT_BTN_LEFT);
   settle(2);
   frame(COBALT_BTN_CONFIRM);
   settle(5);
   open_home_item(5);
   WAIT_UNTIL(cobalt_app_screen(g_app) == COBALT_SCREEN_FEEDS &&
              !cobalt_session_busy() &&
              cobalt_session_saved_feeds()->count == 2, 5000);
   CHECK(cobalt_session_saved_feeds()->count == 2);
   CHECK(strcmp(cobalt_session_saved_feeds()->feeds[0].label, "Cat Pics") == 0);
   CHECK(strcmp(cobalt_session_saved_feeds()->feeds[1].label, "poetry") == 0);
   shoot("feeds");

   /* Dragging the feed list moves the highlight a row per row of travel. */
   {
      int sel0 = -1, scr0 = -1;
      cobalt_app_view_position(g_app, COBALT_SCREEN_FEEDS, &sel0, &scr0);
      CHECK(sel0 == 0);
      drag_to(300, 300, 300 - 44);
      settle(3);
      int sel1 = -1, scr1 = -1;
      cobalt_app_view_position(g_app, COBALT_SCREEN_FEEDS, &sel1, &scr1);
      if (sel1 != 1) {
         printf("feeds drag: %d -> %d\n", sel0, sel1);
      }
      CHECK(sel1 == 1);
      drag_to(300, 100, 100 + 44);
      settle(3);
      cobalt_app_view_position(g_app, COBALT_SCREEN_FEEDS, &sel1, &scr1);
      CHECK(sel1 == 0);
   }

   /* Feed discovery: X from the picker lists the suggested generators. */
   frame(COBALT_BTN_ALT_X);
   WAIT_UNTIL(cobalt_app_screen(g_app) == COBALT_SCREEN_FEED_DISCOVERY &&
              !cobalt_session_busy() &&
              cobalt_session_feed_discovery_results()->count == 2 &&
              cobalt_session_saved_feeds_v2()->count == 2, 5000);
   CHECK(cobalt_session_feed_discovery_results()->count == 2);
   CHECK(cobalt_session_saved_feeds_v2()->count == 2);
   CHECK(strcmp(cobalt_session_feed_discovery_results()->generators[0].display_name,
                "Cat Pics") == 0);
   settle(2);
   shoot("feed-discovery");

   /* Confirm inspects the selected generator. */
   frame(COBALT_BTN_CONFIRM);
   WAIT_UNTIL(!cobalt_session_busy() && cobalt_session_feed_generator() != NULL,
              5000);
   CHECK(cobalt_session_feed_generator() != NULL);
   CHECK(strcmp(cobalt_session_feed_generator()->display_name, "Cat Pics") == 0);
   CHECK(cobalt_session_feed_generator()->like_count == 4200);
   settle(2);
   shoot("feed-detail");

   /* The fixture pins "cats", so Y reports it is already saved and R toggles
    * the pin through a putPreferences round-trip. */
   CHECK(cobalt_feed_saved_state(
            "at://did:plc:x/app.bsky.feed.generator/cats") == 1);
   frame(COBALT_BTN_ALT_Y);
   settle(5);
   CHECK(strstr(g_app->feed_discovery.status, "Already") != NULL);
   frame(COBALT_BTN_SHOULDER_R);
   WAIT_UNTIL(!cobalt_session_busy(), 5000);
   settle(5);
   shoot("feed-detail-pinned");

   /* B from the detail returns to the browse list; B again leaves the screen
    * and the picker has refreshed. */
   frame(COBALT_BTN_BACK);
   settle(5);
   CHECK(g_app->feed_discovery.browsing_detail == false);
   shoot("feed-discovery-return");
   frame(COBALT_BTN_BACK);
   WAIT_UNTIL(cobalt_app_screen(g_app) == COBALT_SCREEN_FEEDS &&
              !cobalt_session_busy(), 5000);
   CHECK(cobalt_app_screen(g_app) == COBALT_SCREEN_FEEDS);
   shoot("feeds-after-discovery");

   frame(COBALT_BTN_BACK);
   settle(10);
   open_home_item(6);
   WAIT_UNTIL(cobalt_app_screen(g_app) == COBALT_SCREEN_LISTS &&
              !cobalt_session_busy(), 5000);
   settle(2);
   shoot("lists");

   /* Tapping the header's Back pill on the GamePad leaves the screen. */
   {
      tap(800, 38);
      settle(3);
      CHECK(cobalt_app_screen(g_app) == COBALT_SCREEN_HOME);
   }

   /* Go back in for the inline editor and member actions. */
   open_home_item(6);
   WAIT_UNTIL(cobalt_app_screen(g_app) == COBALT_SCREEN_LISTS &&
              !cobalt_session_busy(), 5000);
   settle(2);
   frame(COBALT_BTN_ALT_Y);
   settle(5);
   shoot("lists-edit");
   frame(COBALT_BTN_BACK);
   settle(5);
   frame(COBALT_BTN_CONFIRM);
   settle(80);
   shoot("lists-members");
   frame(COBALT_BTN_ALT_Y);
   settle(5);
   shoot("lists-add-member");
   /* The add keyboard is modal over the member list; the scene is the last
    * thing this screen needs to show, so return directly rather than relying
    * on the keyboard's cancel path here (it has its own tests). */
   g_app->screen = COBALT_SCREEN_HOME;
   g_app->lists.add_active = false;
   settle(5);

   /* A starter pack is a header, its bounded member rows and the feeds that
    * follow them. The session snapshot is written directly because this scene
    * exists to render the screen, not to repeat the worker's fetch. */
   {
      cobalt_starter_pack *pack = &g_session.starter_pack;
      cobalt_actor_list *members = &g_session.starter_pack_members;

      cobalt_starter_pack_reset(pack);
      cobalt_actor_list_reset(members);
      snprintf(pack->uri, sizeof pack->uri,
               "at://did:plc:me/app.bsky.graph.starterpack/borders");
      snprintf(pack->name, sizeof pack->name, "Welsh borders");
      snprintf(pack->description, sizeof pack->description,
               "Walkers, readers and people who know which lane the old stones are on.");
      snprintf(pack->creator.handle, sizeof pack->creator.handle, "@rhi.example.social");
      snprintf(pack->creator.display_name, sizeof pack->creator.display_name, "Rhiannon");
      pack->member_count = 2;
      snprintf(pack->feeds[0], sizeof pack->feeds[0],
               "at://did:plc:me/app.bsky.feed.generator/borders");
      snprintf(pack->feeds[1], sizeof pack->feeds[1],
               "at://did:plc:me/app.bsky.feed.generator/quiet");
      pack->feed_count = 2;
      members->count = 2;
      snprintf(members->actors[0].handle, sizeof members->actors[0].handle,
               "@rhi.example.social");
      snprintf(members->actors[0].display_name,
               sizeof members->actors[0].display_name, "Rhiannon");
      snprintf(members->actors[0].did, sizeof members->actors[0].did,
               "did:plc:rhiannon7wvx2m4qz6kbyt");
      snprintf(members->actors[1].handle, sizeof members->actors[1].handle,
               "@rhibear.example.social");
      snprintf(members->actors[1].display_name,
               sizeof members->actors[1].display_name, "Rhiannon Bear");
      snprintf(members->actors[1].did, sizeof members->actors[1].did,
               "did:plc:bear4kq8vz2n7xwm3");

      cobalt_starter_pack_view_open(&g_app->starter_pack, pack->uri);
      g_app->screen = COBALT_SCREEN_STARTER_PACK;
      settle(2);
      shoot("starter-pack");
      go_home();
   }

   /* The Back pill is drawn on every screen that does not give B to the
    * keyboard, and tapping it must leave each one (cobalt#112). The home items
    * are: timeline 0, notifications 5, dms 6, queue 7, account 8, diagnostics
    * 9, and the two lists, feeds 3 and lists 4. Compose and search are left
    * out on purpose: B types there, so they have no pill. */
   {
      static const int items[] = {0, 2, 5, 6, 7, 8, 9, 10, 11, 14};
      for (size_t k = 0; k < sizeof items / sizeof items[0]; k++) {
         open_home_item(items[k]);
         settle(20);
         CHECK(cobalt_app_screen(g_app) != COBALT_SCREEN_HOME);
         tap(800, 38);
         settle(3);
         if (cobalt_app_screen(g_app) != COBALT_SCREEN_HOME) {
            printf("back pill did not leave home item %d\n", items[k]);
         }
         CHECK(cobalt_app_screen(g_app) == COBALT_SCREEN_HOME);
      }
   }

   /* A tap where the Back pill would be does nothing on a screen without one:
    * the sign-in-style keyboard screens own B, and home has nowhere to go. */
   {
      go_home();
      settle(4);
      tap(800, 38);
      settle(3);
      CHECK(cobalt_app_screen(g_app) == COBALT_SCREEN_HOME);
   }

   /* Tapping a hint pill is the button it names. The timeline footer carries
    * "A: thread  Y: more  Left: like  Right: repost", so a tap on "Y" opens
    * the post menu and a tap on "A" opens the thread. */
   {
      SDL_Rect r;
      char key[8];

      /* Home's own footer is "TV + GamePad": a status word, not a prompt, so
       * it names no button and must not be tappable. Checked here because
       * that is the case a mappable-key assumption would get wrong. */
      go_home();
      settle(4);
      CHECK(cobalt_hints_pill(0, &r, key, sizeof key) == 0);

      open_home_item(0); /* timeline */
      settle(40);

      int a = -1, y = -1;
      int pills = 0;
      for (int i = 0; i < 16; i++) {
         if (cobalt_hints_pill(i, &r, key, sizeof key) != 1) break;
         /* Every prompt on the pad is a fingertip tall — they are buttons. */
         if (r.h < 44) {
            printf("hint pill %d is %d px tall\n", i, r.h);
         }
         CHECK(r.h >= 44);
         pills++;
         if (a < 0 && strcmp(key, "A") == 0) a = i;
         if (y < 0 && strcmp(key, "Y") == 0) y = i;
      }
      CHECK(pills == 4);
      CHECK(a >= 0);
      CHECK(y >= 0);

      if (y >= 0) {
         cobalt_hints_pill(y, &r, key, sizeof key);
         tap_rect_centre(&r);
         settle(5);
         CHECK(cobalt_app_popup(g_app) != NULL);
         /* While the popup is up it owns the frame: the tap that opened it
          * must not also have pressed the button underneath. */
         CHECK(cobalt_app_screen(g_app) == COBALT_SCREEN_TIMELINE);
         frame(COBALT_BTN_BACK);
         settle(3);
         CHECK(cobalt_app_popup(g_app) == NULL);
      }

      if (a >= 0) {
         cobalt_hints_pill(a, &r, key, sizeof key);
         tap_rect_centre(&r);
         settle(10);
         CHECK(cobalt_app_screen(g_app) != COBALT_SCREEN_TIMELINE);
         frame(COBALT_BTN_BACK);
         settle(10);
         CHECK(cobalt_app_screen(g_app) == COBALT_SCREEN_TIMELINE);
      }
   }

   /* Split play gives each screen a job, and the roles follow the display
    * mode: the TV reads, the GamePad is the remote. The same screen compacts
    * itself for the pad, without changing what the TV shows. */
   {
      open_home_item(0); /* timeline */
      settle(40);
      CHECK(cobalt_app_display(g_app) == COBALT_DISPLAY_DUAL);
      CHECK(cobalt_render_role(g_tv) == COBALT_ROLE_READER);
      CHECK(cobalt_render_role(g_drc) == COBALT_ROLE_REMOTE);

      const cobalt_post *post = &cobalt_session_feed()->posts[0];
      cobalt_render_set_role(g_drc, COBALT_ROLE_FULL);
      const int full_h = cobalt_postcard_height(g_drc, post, 3, false);
      cobalt_render_set_role(g_drc, COBALT_ROLE_REMOTE);
      const int remote_h = cobalt_postcard_height(g_drc, post, 3, false);
      /* One line of text and no media, so a remote row is a pick target where
       * the full card is a read target. */
      if (!(remote_h > 0 && remote_h < full_h)) {
         printf("remote card: %d vs full %d\n", remote_h, full_h);
      }
      CHECK(remote_h > 0 && remote_h < full_h);
   }

   /* Off-TV play: the GamePad alone must still draw the whole app. The home
    * menu's "TV display" entry is the toggle; the TV drops to its idle card. */
   {
      open_home_item(12);
      settle(4);
      CHECK(cobalt_app_display(g_app) == COBALT_DISPLAY_GAMEPAD);
      CHECK(cobalt_app_screen(g_app) == COBALT_SCREEN_HOME);
      CHECK(cobalt_render_role(g_drc) == COBALT_ROLE_FULL);
      shoot("offtv-home");

      open_home_item(0); /* timeline */
      settle(40);
      CHECK(cobalt_app_screen(g_app) == COBALT_SCREEN_TIMELINE);
      CHECK(cobalt_render_role(g_drc) == COBALT_ROLE_FULL);
      shoot("offtv-timeline");

      open_home_item(12); /* back to TV + GamePad */
      settle(4);
      CHECK(cobalt_app_display(g_app) == COBALT_DISPLAY_DUAL);
      CHECK(cobalt_render_role(g_drc) == COBALT_ROLE_REMOTE);
   }

   /* Settings: each row changes its setting in place, the post face follows
    * the text scale on both surfaces, and every change is written to the SD
    * card. The D-pad walks the rows first, then each row is tapped on the
    * GamePad; Reset puts all three back and is checked from both paths. */
   {
      /* Start from known values so the pictures are comparable even if an
       * earlier run left a settings file in the working directory. */
      g_app->settings.theme = COBALT_THEME_LIGHT;
      g_app->settings.text_scale = COBALT_TEXT_SCALE_NORMAL;
      g_app->settings.high_contrast = false;
      cobalt_theme_apply(COBALT_THEME_LIGHT);
      cobalt_theme_set_high_contrast(false);
      open_home_item(13); /* settings */
      settle(4);
      CHECK(cobalt_app_screen(g_app) == COBALT_SCREEN_SETTINGS);
      shoot("settings-light");

      /* Theme. */
      const uint32_t light_bg = read_pixel(g_tv, 2, 200);
      const cobalt_theme before = cobalt_theme_current();
      frame(COBALT_BTN_CONFIRM);
      settle(4);
      CHECK(cobalt_theme_current() != before);
      CHECK(cobalt_theme_current() == COBALT_THEME_DARK);
      CHECK(read_pixel(g_tv, 2, 200) != light_bg);
      shoot("settings-dark");

      /* Text scale. Both renderers must have reopened their post face by the
       * time the frame is on screen, not only on the next restart. */
      frame(COBALT_BTN_DOWN);
      settle(2);
      frame(COBALT_BTN_CONFIRM);
      settle(4);
      CHECK(g_app->settings.text_scale == COBALT_TEXT_SCALE_LARGE);
      CHECK(cobalt_render_text_scale(g_tv) == (int) COBALT_TEXT_SCALE_LARGE);
      CHECK(cobalt_render_text_scale(g_drc) == (int) COBALT_TEXT_SCALE_LARGE);
      shoot("settings-text-large");

      /* All three values are on disk together, not one setting per file. */
      {
         cobalt_settings saved;
         CHECK(cobalt_settings_load(settings_file(), &saved));
         CHECK(saved.theme == COBALT_THEME_DARK);
         CHECK(saved.text_scale == COBALT_TEXT_SCALE_LARGE);
         CHECK(!saved.high_contrast);
      }

      /* The scale cycles through all three values. */
      frame(COBALT_BTN_CONFIRM);
      settle(4);
      CHECK(g_app->settings.text_scale == COBALT_TEXT_SCALE_SMALL);
      CHECK(cobalt_render_text_scale(g_drc) == (int) COBALT_TEXT_SCALE_SMALL);

      /* High contrast, over the dark theme. */
      frame(COBALT_BTN_DOWN);
      settle(2);
      frame(COBALT_BTN_CONFIRM);
      settle(4);
      CHECK(g_app->settings.high_contrast);
      CHECK(cobalt_theme_high_contrast());
      CHECK((read_pixel(g_tv, 2, 200) & 0x00FFFFFFu) == 0);
      shoot("settings-high-contrast");
      {
         cobalt_settings saved;
         CHECK(cobalt_settings_load(settings_file(), &saved));
         CHECK(saved.theme == COBALT_THEME_DARK);
         CHECK(saved.text_scale == COBALT_TEXT_SCALE_SMALL);
         CHECK(saved.high_contrast);
      }

      /* Reset from a non-default state. It restores all three, including the
       * light palette and the normal post size, and saves that. Live updates
       * sits between High contrast and Reset, so Reset is two rows down. */
      frame(COBALT_BTN_DOWN);
      settle(2);
      frame(COBALT_BTN_DOWN);
      settle(2);
      frame(COBALT_BTN_CONFIRM);
      settle(4);
      CHECK(g_app->settings.theme == COBALT_THEME_LIGHT);
      CHECK(g_app->settings.text_scale == COBALT_TEXT_SCALE_NORMAL);
      CHECK(!g_app->settings.high_contrast);
      CHECK(g_app->settings.live_updates);
      CHECK(cobalt_theme_current() == COBALT_THEME_LIGHT);
      CHECK(!cobalt_theme_high_contrast());
      CHECK(cobalt_render_text_scale(g_drc) == (int) COBALT_TEXT_SCALE_NORMAL);
      CHECK(read_pixel(g_tv, 2, 200) == light_bg);
      shoot("settings-reset");
      {
         cobalt_settings saved;
         CHECK(cobalt_settings_load(settings_file(), &saved));
         CHECK(saved.theme == COBALT_THEME_LIGHT);
         CHECK(saved.text_scale == COBALT_TEXT_SCALE_NORMAL);
         CHECK(!saved.high_contrast);
      }

      /* Every row is a touch target on the GamePad, not only a D-pad item. */
      tap(100, settings_row_y(1));
      settle(4);
      CHECK(g_app->settings.text_scale == COBALT_TEXT_SCALE_LARGE);
      CHECK(cobalt_render_text_scale(g_drc) == (int) COBALT_TEXT_SCALE_LARGE);

      tap(100, settings_row_y(2));
      settle(4);
      CHECK(g_app->settings.high_contrast);
      CHECK((read_pixel(g_tv, 2, 200) & 0x00FFFFFFu) == 0);

      tap(100, settings_row_y(0));
      settle(4);
      CHECK(cobalt_theme_current() == COBALT_THEME_DARK);

      /* Reset is row 4 now that Live updates sits above it. */
      tap(100, settings_row_y(4));
      settle(4);
      CHECK(g_app->settings.theme == COBALT_THEME_LIGHT);
      CHECK(g_app->settings.text_scale == COBALT_TEXT_SCALE_NORMAL);
      CHECK(!g_app->settings.high_contrast);
      CHECK(cobalt_render_text_scale(g_drc) == (int) COBALT_TEXT_SCALE_NORMAL);
      CHECK(read_pixel(g_tv, 2, 200) == light_bg);

      {
         cobalt_settings saved;
         CHECK(cobalt_settings_load(settings_file(), &saved));
         CHECK(saved.theme == COBALT_THEME_LIGHT);
         CHECK(saved.text_scale == COBALT_TEXT_SCALE_NORMAL);
         CHECK(!saved.high_contrast);
      }

      frame(COBALT_BTN_BACK);
      settle(4);
      CHECK(cobalt_app_screen(g_app) == COBALT_SCREEN_HOME);

      /* The toggles save to the working directory under the host stub; do not
       * leave that file behind for the next snapshot run. */
      remove(settings_file());
   }

   /* Credits prints the full repository addresses rather than hiding them
    * behind buttons a console cannot open. The screen is passive: B or the
    * Back pill leaves it. */
   {
      open_home_item(14); /* credits */
      settle(4);
      CHECK(cobalt_app_screen(g_app) == COBALT_SCREEN_CREDITS);
      CHECK(cobalt_credits_repo_count() == 5);
      CHECK(strcmp(cobalt_credits_repo(0)->url,
                   "https://github.com/ewanc26/cobalt") == 0);
      CHECK(strcmp(cobalt_credits_repo(4)->url,
                   "https://github.com/ewanc26/channel-blue") == 0);
      shoot("credits");
      frame(COBALT_BTN_BACK);
      settle(4);
      CHECK(cobalt_app_screen(g_app) == COBALT_SCREEN_HOME);
   }

   /* High contrast is a whole-palette state, so it is checked on the surfaces
    * that are painted rather than laid out: the popup, the image viewer and a
    * conversation. Each frame also has to stay black behind its text. */
   {
      g_app->settings.high_contrast = true;
      cobalt_theme_set_high_contrast(true);

      open_post_menu(1);
      {
         const cobalt_popup *p = popup();
         CHECK(p != NULL && p->open);
         const uint32_t paper = read_pixel(g_tv, p->panel.x + 8,
                                          p->panel.y + p->panel.h / 2);
         CHECK(((paper >> 16) & 0xFF) < 0x40);
         CHECK(((paper >> 8) & 0xFF) < 0x40);
         CHECK((paper & 0xFF) < 0x40);
         shoot("high-contrast-popup");
      }
      frame(COBALT_BTN_BACK);
      settle(3);
      CHECK(popup() == NULL);

      open_timeline();
      select_timeline(4); /* the image post */
      frame(COBALT_BTN_ALT_Y);
      settle(5);
      {
         const int image = popup_index(COBALT_POPUP_IMAGE);
         CHECK(image >= 0);
         if (image >= 0) {
            popup_select(image);
            frame(COBALT_BTN_CONFIRM);
            settle(5);
         }
      }
      CHECK(g_app->imageview.open);
      /* The placeholder frame fills the picture box until the texture arrives,
       * so the corner outside that box is the part that must stay black. */
      CHECK((read_pixel(g_tv, COBALT_TV_WIDTH - 1, COBALT_TV_HEIGHT - 1) &
             0x00FFFFFFu) == 0);
      shoot("high-contrast-image-viewer");
      frame(COBALT_BTN_BACK);
      settle(3);
      CHECK(!g_app->imageview.open);

      open_home_item(8);
      settle(40);
      WAIT_UNTIL(cobalt_app_screen(g_app) == COBALT_SCREEN_MESSAGES &&
                 !cobalt_session_busy() &&
                 cobalt_session_chat_inbox()->count > 0, 5000);
      CHECK(cobalt_app_screen(g_app) == COBALT_SCREEN_MESSAGES);
      frame(COBALT_BTN_CONFIRM);
      WAIT_UNTIL(cobalt_app_screen(g_app) == COBALT_SCREEN_CHAT_THREAD, 5000);
      CHECK(cobalt_app_screen(g_app) == COBALT_SCREEN_CHAT_THREAD);
      CHECK((read_pixel(g_tv, 2, 200) & 0x00FFFFFFu) == 0);
      shoot("high-contrast-chat");

      frame(COBALT_BTN_BACK);
      settle(10);
      g_app->settings.high_contrast = false;
      cobalt_theme_set_high_contrast(false);
      go_home();
   }

   wf_mock_pds_free(pds);
   cobalt_app_destroy(g_app);
   cobalt_render_destroy(g_tv);
   cobalt_render_destroy(g_drc);
   SDL_Quit();
   printf("snapshot: %d checks, %d failures\n", checks, failures);
   return failures ? 1 : 0;
}
