/* The diagnostics screen. */

#include "app/app_internal.h"
#include "net/http.h"

void
cobalt_app_draw_diagnostics(cobalt_app *app, cobalt_render *r, cobalt_surface_id surface)
{
   const cobalt_metrics *m = cobalt_render_metrics(r);
   cobalt_draw_page_title(r, "Diagnostics", "Paths, network and libraries");

   /*
    * This screen exists because there is no emulator (AGENTS.md §10). It is
    * the fastest way to confirm, on the console itself, that asset paths
    * resolved, the network came up, the TLS trust store is present and the
    * session layer can run — the things that block everything downstream.
    */
   const cobalt_net_status net = cobalt_net_get_status();
   const char *ca = cobalt_session_ca_path();
   const char *blocker = cobalt_session_blocker();
   const cobalt_http_state http = cobalt_http_get_state();

   /* One label and one value per row. A row is flagged when its value is the
    * thing that blocks everything downstream, and only the value turns red. */
   struct diag_row {
      const char *label;
      char value[160];
      bool bad;
   };
   struct diag_row rows[24];
   int count = 0;
#define ROW(lbl, isbad, ...)                                                      \
   do {                                                                         \
      if (count < (int) (sizeof rows / sizeof rows[0])) {                       \
         rows[count].label = (lbl);                                             \
         snprintf(rows[count].value, sizeof rows[count].value, __VA_ARGS__);    \
         rows[count].bad = (isbad);                                             \
         count++;                                                               \
      }                                                                         \
   } while (0)

   ROW("Cobalt", false, "%s", cobalt_build_describe());
   ROW("Surface", false, "%s (%dx%d) frame %u",
       surface == COBALT_SURFACE_DRC ? "GamePad" : "TV", m->width, m->height,
       (unsigned) app->frames);
   ROW("Content", !cobalt_content_root(), "%s",
       cobalt_content_root() ? cobalt_content_root() : "NOT FOUND");
   ROW("Data", !cobalt_data_root(), "%s", cobalt_data_root() ? cobalt_data_root() : "NOT FOUND");
   /* Cobalt's own directory number, never the console's user ID. */
   if (cobalt_userdata_status() == COBALT_USERDATA_READY) {
      const bool held = cobalt_userdata_legacy_held();
      const bool back = cobalt_userdata_legacy_may_return();
      const bool files = cobalt_userdata_legacy_files_held();
      ROW("Profile", held || back || files, "users/%d%s",
          cobalt_userdata_profile(),
          back ? " - older sign-in may return"
               : held ? " - older sign-in held"
                      : files ? " - older files held" : "");
   } else {
      ROW("Profile", true, "%s - nothing personal is saved",
          cobalt_userdata_status() == COBALT_USERDATA_NO_STORAGE
             ? "no storage" : "user not identified");
   }
   ROW("Network", net != COBALT_NET_UP, "%s (%s)", cobalt_net_status_string(net),
       cobalt_net_local_address());
   ROW("Trust store", !ca, "%s", ca ? ca : "MISSING - run `make cacert`");
   ROW("Fetch client", http != COBALT_HTTP_STATE_READY, "%s", cobalt_http_reason());
   ROW("Libraries", false, "%s / %s", app->sdl_version, app->curl_version);
   ROW("ATProto SDK", false, "%s", cobalt_atproto_sdk_version());
   ROW("SDK status", false, "%s", cobalt_atproto_status_string());
   ROW("Sign-in", blocker != NULL, "%s", blocker ? blocker : "available");
   ROW("Net worker", !cobalt_session_threaded(), "%s",
       cobalt_session_threaded() ? "background thread" : "SYNCHRONOUS - requests stall the frame");

   /*
    * Avatars fail quietly by design — a card falls back to its initial — so
    * without a counter here there is no way to tell "nobody has set one" from
    * "every fetch is failing", which are very different problems.
    */
   cobalt_imagecache *images = cobalt_render_images(r);
   if (!images) {
      ROW("Avatars", false, "off (%s)",
          cobalt_imagecache_supported() ? "cache unavailable" : "no SDL2_image");
   } else {
      int ready = 0, loading = 0, failed = 0;
      cobalt_imagecache_stats(images, &ready, &loading, &failed);
      ROW("Avatars", false, "%d ready, %d loading, %d failed", ready, loading, failed);
   }

   /* Same reasoning, same cache implementation, different instance — see
    * ui/render.h's cobalt_render_set_thumbs(). Reported separately because
    * the two caches can legitimately disagree: post images are far more
    * likely to be large or slow than an avatar. */
   cobalt_imagecache *thumbs = cobalt_render_thumbs(r);
   if (!thumbs) {
      ROW("Thumbnails", false, "off (%s)",
          cobalt_imagecache_supported() ? "cache unavailable" : "no SDL2_image");
   } else {
      int ready = 0, loading = 0, failed = 0;
      cobalt_imagecache_stats(thumbs, &ready, &loading, &failed);
      ROW("Thumbnails", false, "%d ready, %d loading, %d failed", ready, loading, failed);
   }

   switch (cobalt_session_state()) {
      case COBALT_AUTH_SIGNED_IN:
         ROW("Session", false, "%s at %s", cobalt_session_handle(), cobalt_session_service());
         break;
      case COBALT_AUTH_WORKING:
         ROW("Session", false, "request in flight");
         break;
      case COBALT_AUTH_SIGNED_OUT:
      default:
         ROW("Session", false, "signed out%s",
             cobalt_session_has_saved() ? " (credentials stored)" : "");
         break;
   }
   ROW("Font", !cobalt_render_has_font(r), "%s", cobalt_render_has_font(r) ? "loaded" : "MISSING");

   /* Sampled once a second, not per frame: see util/memreport.h. */
   char heap[160];
   cobalt_mem_format(cobalt_mem_sample_cached(SDL_GetTicks()), heap, sizeof(heap));
   ROW("Heap", false, "%s", heap);

   const char *failed_what = NULL;
   size_t failed_bytes = 0;
   const unsigned failures = cobalt_mem_failures(&failed_what, &failed_bytes);
   if (failures > 0) {
      ROW("Failed allocs", true, "%u, last: %s (%lu bytes)", failures,
          failed_what, (unsigned long) failed_bytes);
   }
#undef ROW

   /* The GamePad panel is 480px tall and this list is long, so it drops to the
    * caption scale there rather than scrolling. The TV keeps body size. */
   const cobalt_font_id font = (surface == COBALT_SURFACE_DRC) ? COBALT_FONT_CAPTION
                                                               : COBALT_FONT_BODY;

   const int top = cobalt_content_top(r);
   SDL_Rect panel = { m->pad_edge, top, m->width - 2 * m->pad_edge,
                      cobalt_content_bottom(r) - top };
   cobalt_draw_tile(r, &panel, 0.0f);

   /* Squeeze the pitch so every row fits the panel instead of spilling. */
   int line_h = cobalt_font_line_height(r, font) + m->line_gap;
   const int fit = (panel.h - 2 * m->pad_tile) / (count > 0 ? count : 1);
   if (fit < line_h) {
      line_h = fit;
   }
   int label_w = 0;
   for (int i = 0; i < count; i++) {
      int w = 0;
      cobalt_text_size(r, font, rows[i].label, &w, NULL);
      if (w > label_w) {
         label_w = w;
      }
   }
   const int label_x = panel.x + m->pad_tile;
   const int value_x = label_x + label_w + m->gap;
   const int value_w = panel.x + panel.w - m->pad_tile - value_x;
   for (int i = 0; i < count; i++) {
      const int y = panel.y + m->pad_tile + i * line_h;
      cobalt_draw_text(r, font, rows[i].label, label_x, y, COBALT_COLOUR_TEXT_DIM);
      cobalt_draw_text_fitted(r, font, rows[i].value, value_x, y, value_w,
                              rows[i].bad ? COBALT_COLOUR_ERROR : COBALT_COLOUR_TEXT);
   }
}
