#include "app/timeline.h"
#include "atproto/live_stream.h"
#include "atproto/session.h"
#include "ui/postcard.h"
#include "util/log.h"

#include <stdio.h>
#include <string.h>

/* Lines of post text a card shows before truncating. Two is what fits on the
 * GamePad without dropping to a font size that is uncomfortable at arm's
 * length; the full post belongs in a thread view, which is not built yet. */
#define TEXT_LINES 2

/* Live updates: wait this long after a new post is first seen before refreshing
 * by itself, because the AppView indexes a post after Jetstream announces it and
 * a refresh straight away can miss it. At most one automatic refresh per
 * LIVE_REFRESH_MS, so a busy account cannot make the timeline refresh constantly. */
#define LIVE_SETTLE_MS 5000u
#define LIVE_REFRESH_MS 45000u

void
cobalt_timeline_init(cobalt_timeline *view)
{
   if (!view) {
      return;
   }
   memset(view, 0, sizeof(*view));
   cobalt_listnav_init(&view->nav);
}

void
cobalt_timeline_rewind(cobalt_timeline *view)
{
   if (!view) {
      return;
   }
   cobalt_listnav_rewind(&view->nav);
   view->detail_scroll = 0;
}

/* --- input --- */

static bool
load_current_feed(bool paging)
{
   return cobalt_session_begin_feed_current(paging);
}

cobalt_timeline_action
cobalt_timeline_update(cobalt_timeline *view, const cobalt_input *in)
{
   return cobalt_timeline_update_feed(view, in, cobalt_session_feed(), load_current_feed);
}

cobalt_timeline_action
cobalt_timeline_update_feed(cobalt_timeline *view, const cobalt_input *in,
                            const cobalt_feed *feed, cobalt_timeline_load_fn load)
{
   if (!view || !in || !feed) {
      return COBALT_TIMELINE_STAY;
   }

   if (cobalt_input_pressed(in, COBALT_BTN_BACK)) {
      return COBALT_TIMELINE_BACK;
   }

   const bool busy = cobalt_session_busy();

   /* Start refreshes even with an empty feed — that is exactly the state where
    * someone wants one. */
   if (cobalt_input_pressed(in, COBALT_BTN_MENU) && !busy) {
      COBALT_LOGI("timeline: refresh requested");
      if (load && load(false)) {
         cobalt_live_take_pending(); /* the fetch brings those posts in */
         cobalt_timeline_rewind(view);
      }
      return COBALT_TIMELINE_STAY;
   }

   /* Live updates (cobalt#299). Only the home timeline can hold followed
    * accounts' posts, so a custom feed never refreshes for them. At the top,
    * after a short settle, refresh by itself, at most once per LIVE_REFRESH_MS.
    * Anywhere else the pill waits for the Menu button, so the view never moves
    * under someone reading further down. */
   if (cobalt_session_feed_is_home() && cobalt_live_pending() > 0) {
      const uint32_t now = SDL_GetTicks();
      if (view->live_seen_ms == 0) {
         view->live_seen_ms = now;
      }
      const bool settled = now - view->live_seen_ms >= LIVE_SETTLE_MS;
      const bool spaced = view->live_refreshed_ms == 0 ||
                          now - view->live_refreshed_ms >= LIVE_REFRESH_MS;
      if (!busy && load && view->nav.selected == 0 && settled && spaced) {
         COBALT_LOGI("timeline: refreshing for live updates");
         if (load(false)) {
            cobalt_live_take_pending();
            cobalt_timeline_rewind(view);
            view->live_refreshed_ms = now;
            view->live_seen_ms = 0;
         }
      }
   } else if (cobalt_live_pending() == 0) {
      view->live_seen_ms = 0;
   }

   if (feed->count == 0) {
      return COBALT_TIMELINE_STAY;
   }

   /* A refresh can return fewer posts than were on screen. Every current path
    * that shrinks the feed also rewinds the view, but that is a property of
    * the call graph rather than an invariant, so clamp here too. */
   cobalt_listnav_move(&view->nav, in, feed->count);

   /*
    * Left and right are free on a vertical list, so they carry the two
    * interactions. Putting them on the D-pad rather than behind a menu is what
    * makes them usable one-handed with the GamePad resting on a lap, and the
    * footer names them so they are discoverable.
    */
   if (!busy && view->nav.selected < feed->count) {
      const cobalt_post *post = &feed->posts[view->nav.selected];
      if (cobalt_input_pressed(in, COBALT_BTN_LEFT)) {
         cobalt_session_begin_like(post->uri, post->cid);
      } else if (cobalt_input_pressed(in, COBALT_BTN_RIGHT)) {
         cobalt_session_begin_repost(post->uri, post->cid);
      } else if (cobalt_input_pressed(in, COBALT_BTN_CONFIRM) &&
                 cobalt_postcard_can_reveal(post)) {
         /* A on a labelled post lifts its cover first; a second A opens it,
          * as on any other post. */
         cobalt_postcard_reveal(post->uri);
      } else if (cobalt_input_pressed(in, COBALT_BTN_CONFIRM)) {
         COBALT_LOGI("timeline: opening thread %s", post->uri);
         cobalt_session_begin_thread(post->uri);
         return COBALT_TIMELINE_OPEN_THREAD;
      } else if (cobalt_input_pressed(in, COBALT_BTN_ALT_Y)) {
         return COBALT_TIMELINE_MENU;
      } else if (cobalt_input_pressed(in, COBALT_BTN_ALT_X)) {
         return COBALT_TIMELINE_COMPOSE;
      }
   }

   /* Keep the selection in view. Scrolling back is exact; scrolling forward
    * uses what the last frame actually fitted, since card heights vary and are
    * only known after a draw. */
   cobalt_listnav_follow(&view->nav);

   /* The detail column belongs to the selected post. Moving the selection, by
    * D-pad, touch or refresh, starts it at the top; L and R only move the text
    * and never the selection. */
   if (view->detail_for != view->nav.selected) {
      view->detail_for = view->nav.selected;
      view->detail_scroll = 0;
   }
   if (cobalt_input_pressed(in, COBALT_BTN_SHOULDER_R) &&
       view->detail_scroll < view->detail_max) {
      view->detail_scroll++;
   }
   if (cobalt_input_pressed(in, COBALT_BTN_SHOULDER_L) && view->detail_scroll > 0) {
      view->detail_scroll--;
   }

   /*
    * Reaching the last loaded post fetches the next page. Doing it on arrival
    * rather than behind a "load more" button is the right trade on a console:
    * the request is already asynchronous, and a D-pad is a slow way to reach a
    * button that exists only to say "yes, continue".
    */
   if (!busy && load && cobalt_feed_can_page(feed) &&
       view->nav.selected >= feed->count - 1) {
      COBALT_LOGI("timeline: reached the end, fetching the next page");
      load(true);
   }

   return COBALT_TIMELINE_STAY;
}

/* --- drawing --- */

void
cobalt_timeline_draw_feed(cobalt_timeline *view, cobalt_render *r,
                          cobalt_surface_id surface, const cobalt_feed *feed,
                          const char *title, const char *empty_headline,
                          const char *empty_detail, const char *footer,
                          const char *footer_scroll)
{
   if (!view || !r || !feed) {
      return;
   }

   const cobalt_metrics *m = cobalt_render_metrics(r);
   const bool touchable = (surface == COBALT_SURFACE_DRC);

   /* Header. */
   {
      char subtitle[96];
      if (cobalt_session_busy()) {
         snprintf(subtitle, sizeof(subtitle), "Loading...");
      } else if (feed->count > 0) {
         snprintf(subtitle, sizeof(subtitle), "%d of %d", view->nav.selected + 1,
                  feed->count);
      } else {
         snprintf(subtitle, sizeof(subtitle), "%s", cobalt_session_handle());
      }
      cobalt_draw_page_title(r, title, subtitle);
   }

   const int top = cobalt_content_top(r);
   /* Stop where the footer strip starts, so a card is never fitted under the
    * hints and then painted over by them. */
   const int bottom = cobalt_content_bottom(r);

   if (feed->count == 0) {
      const bool busy = cobalt_session_busy();
      cobalt_draw_empty_state(r, top, bottom,
                              busy ? "Loading..." : empty_headline,
                              busy ? "" : empty_detail);
      cobalt_listnav_draw_begin(&view->nav, touchable);
      cobalt_listnav_draw_empty(&view->nav, touchable);
      return;
   }

   cobalt_listnav_draw_begin(&view->nav, touchable);

   /* On the TV the list is a column and the selected post is shown in full
    * beside it, so the width of the screen is used rather than left as margin
    * around one narrow card. The GamePad keeps the full-width list. */
   const bool split = (surface == COBALT_SURFACE_TV);
   const int list_w = split ? (m->width - 2 * m->pad_edge - m->gap) * 2 / 5
                            : m->width - 2 * m->pad_edge;

   /* Only the TV draws the detail column, so only the TV sets its state: the
    * GamePad draws after the TV in the same frame and must not clear it. */
   if (split) {
      view->detail_more = (SDL_Rect){ 0, 0, 0, 0 };
   }

   int y = top;
   int last_fitted = view->nav.scroll;

   for (int i = view->nav.scroll; i < feed->count; i++) {
      const cobalt_post *post = &feed->posts[i];
      int lines = cobalt_postcard_text_total(r, post, list_w, 0);
      if (lines > TEXT_LINES) {
         lines = TEXT_LINES;
      } else if (lines < 1) {
         lines = 1;
      }
      const int h = cobalt_postcard_height(r, post, lines, i == view->nav.selected);

      /* Stop before drawing a card that would run off the bottom. Always draw
       * at least one, so a card taller than the viewport is still readable
       * rather than the screen going blank. */
      if (y + h > bottom && i > view->nav.scroll) {
         break;
      }

      SDL_Rect rect = { m->pad_edge, y, list_w, h };
      cobalt_postcard_draw(r, post, &rect, i == view->nav.selected, lines, 0);

      cobalt_listnav_draw_add(&view->nav, touchable, &rect, i);

      last_fitted = i;
      y += h + m->gap;
   }

   if (split && view->nav.selected < feed->count) {
      /* The selected post in the right-hand column, showing as many of its
       * lines as fit from detail_scroll on. When the text is longer than that
       * the column ends in a "more" line, and L and R move the window. */
      const cobalt_post *sel = &feed->posts[view->nav.selected];
      const int x = m->pad_edge + list_w + m->gap;
      const int w = m->width - m->pad_edge - x;
      const int avail = bottom - top;
      const int total = cobalt_postcard_text_total(r, sel, w, 0);
      /* One body line is kept free for the marker when the text overflows. */
      const int more_h = cobalt_font_line_height(r, COBALT_FONT_POST) + m->gap;
      int lines = total < 1 ? 1 : total;

      while (lines > 1 && cobalt_postcard_height(r, sel, lines, true) >
                             avail - (lines < total ? more_h : 0)) {
         lines--;
      }

      int max = total - lines;
      if (max < 0) {
         max = 0;
      }
      /* Update owns the offset and keeps it within detail_max. The draw only
       * clamps what it shows, so a stale offset is never silently rewritten. */
      view->detail_max = max;
      const int first = view->detail_scroll > max ? max : view->detail_scroll;
      {
         const SDL_Rect rect = { x, top, w,
                                 cobalt_postcard_height(r, sel, lines, true) };
         cobalt_postcard_draw_scrolled(r, sel, &rect, true, lines, 0, first);
      }
      if (max > 0) {
         const SDL_Rect column = { x, top, w, avail };
         view->detail_more = cobalt_postcard_draw_more(r, &column, bottom);
      }
   }

   cobalt_listnav_draw_end(&view->nav, touchable, last_fitted);

   /* The live-updates pill (cobalt#299). It is drawn over the corner of the list
    * rather than inserted into it, so no card moves under a reader. */
   if (cobalt_session_feed_is_home()) {
      const int pending = cobalt_live_pending();
      if (pending > 0) {
         char label[48];
         snprintf(label, sizeof(label), "%d new post%s  +: show", pending,
                  pending == 1 ? "" : "s");
         int text_w = 0;
         cobalt_text_size(r, COBALT_FONT_CAPTION, label, &text_w, NULL);
         const int text_h = cobalt_font_line_height(r, COBALT_FONT_CAPTION);
         const int pad = m->pad_tile;
         const SDL_Rect pill = { m->width - m->pad_edge - text_w - 2 * pad, top,
                                 text_w + 2 * pad, text_h + pad };
         cobalt_fill_rect(r, &pill, COBALT_COLOUR_PILL);
         cobalt_draw_text(r, COBALT_FONT_CAPTION, label, pill.x + pad,
                          pill.y + (pill.h - text_h) / 2, COBALT_COLOUR_TEXT);
      }
   }

   /* A card taller than the viewport is still drawn whole; the strip keeps the
    * hint legible instead of printing it across the card. */
   const int strip_top = cobalt_content_bottom(r);
   const SDL_Rect strip = { 0, strip_top, m->width, m->height - strip_top };
   cobalt_fill_rect(r, &strip, COBALT_COLOUR_BG_BOTTOM);

   if (cobalt_session_busy()) {
      cobalt_draw_hints(r, "Working...");
   } else if (view->nav.selected < feed->count &&
              cobalt_postcard_can_reveal(&feed->posts[view->nav.selected])) {
      /* A lifts a label's cover before it opens anything, so say so. */
      cobalt_draw_hints(r, "A: show  Y: more  Left: like  Right: repost");
   } else if (split && view->detail_more.w > 0) {
      cobalt_draw_hints(r, footer_scroll);
   } else {
      cobalt_draw_hints(r, footer);
   }
}

void
cobalt_timeline_draw(cobalt_timeline *view, cobalt_render *r,
                     cobalt_surface_id surface)
{
   cobalt_timeline_draw_feed(
      view, r, surface, cobalt_session_feed(), "Timeline", "Nothing here yet",
      "Press + to refresh. If this stays empty, follow some accounts and they "
      "will show up here.",
      "A: thread  Y: more  Left: like  Right: repost",
      "A: thread  Y: more  Left: like  Right: repost  L/R: scroll text");
}
