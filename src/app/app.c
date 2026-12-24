#include "app/app_internal.h"
#include "app/label_settings_view.h"
#include "app/account_view.h"
#include "app/settings_view.h"
#include "app/queue_store.h"
#include "app/draft_store.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

/* The offline queue's file in the current user's directory. */
static bool
queue_file(char *out, size_t size)
{
   return cobalt_user_path(out, size, "queue.dat");
}

/* Composer drafts have their own file, separate from the send queue. */
static bool
drafts_file(char *out, size_t size)
{
   return cobalt_user_path(out, size, "drafts.dat");
}

/* The preferences file in the current user's directory. */
static bool
settings_file(char *out, size_t size)
{
   return cobalt_user_path(out, size, "settings.dat");
}

/* Restore the theme before the first frame, so a dark-theme console never
 * flashes the light palette on boot. A damaged file is refused and defaults
 * are used; unlike the post queue, a setting is not worth stopping for. */
static void
load_settings(cobalt_app *app)
{
   char path[256];

   cobalt_settings_defaults(&app->settings);
   if (settings_file(path, sizeof(path)) &&
       !cobalt_settings_load(path, &app->settings)) {
      COBALT_LOGW("settings: could not read %s; using defaults", path);
      cobalt_settings_defaults(&app->settings);
   }
   cobalt_theme_apply(app->settings.theme);
   cobalt_theme_set_high_contrast(app->settings.high_contrast);
}

/* Restore the queue from the SD card at start. A damaged file is kept beside
 * the new one as queue.dat.bad rather than overwritten, so nothing the person
 * saved is destroyed by a bad write. */
static void
load_queue(cobalt_app *app)
{
   char path[256];
   char bad[272];

   cobalt_post_queue_init(&app->queue);
   if (!queue_file(path, sizeof(path))) {
      return;
   }
   if (!cobalt_queue_load(path, &app->queue)) {
      snprintf(bad, sizeof(bad), "%s.bad", path);
      rename(path, bad);
   }
}

/* A damaged drafts file is kept as drafts.dat.bad, like a damaged queue: it
 * may still be someone's writing, and it must not stop the app from starting. */
static void
load_drafts(cobalt_app *app)
{
   char path[256];
   char bad[272];

   cobalt_drafts_init(&app->drafts);
   if (!drafts_file(path, sizeof(path))) {
      return;
   }
   if (!cobalt_drafts_load(path, &app->drafts)) {
      snprintf(bad, sizeof(bad), "%s.bad", path);
      rename(path, bad);
   }
}

/* Focus animation, in units of "fraction of the way there per frame". */
#define FOCUS_RATE 0.25f

cobalt_app *
cobalt_app_create(void)
{
   cobalt_app *app = (cobalt_app *) calloc(1, sizeof(cobalt_app));
   if (!app) {
      COBALT_LOGE("out of memory allocating app state");
      cobalt_mem_alloc_failed("app state", sizeof(cobalt_app));
      return NULL;
   }

   app->screen = COBALT_SCREEN_HOME;
   app->display = COBALT_DISPLAY_DUAL;
   app->selected = 1; /* Sign in — the one thing worth doing on run one. */
   load_settings(app);

   cobalt_signin_init(&app->signin);

   /* An install made without `make bundle` has no entropy seed, and without one
    * Cobalt will not use the network: ask for one before anything else. */
   {
      char seed_path[256];
      if (cobalt_atproto_needs_seed() && cobalt_atproto_seed_path(seed_path, sizeof(seed_path))) {
         const uint64_t extra[2] = {(uint64_t) SDL_GetPerformanceCounter(), (uint64_t) SDL_GetTicks()};
         cobalt_entropy_view_init(&app->entropy, seed_path, extra, sizeof(extra));
         app->screen = COBALT_SCREEN_ENTROPY;
      }
   }
   cobalt_timeline_init(&app->timeline);
   cobalt_timeline_init(&app->bookmarks);
   cobalt_thread_view_init(&app->thread);
   cobalt_notify_view_init(&app->notify);
   cobalt_messages_view_init(&app->messages);
   cobalt_chat_thread_view_init(&app->chat_view);
   cobalt_profile_view_init(&app->profile);
   cobalt_graph_view_init(&app->graph);
   cobalt_search_view_init(&app->search);
   cobalt_lists_view_init(&app->lists);
   cobalt_feed_discovery_view_init(&app->feed_discovery);
   cobalt_starter_pack_view_init(&app->starter_pack);
   app->feed_back = COBALT_SCREEN_FEEDS;
   cobalt_queue_view_open(&app->queue_view);
   load_queue(app);
   cobalt_draft_view_open(&app->draft_view);
   app->draft_origin = -1;
   load_drafts(app);

   /* Said up front: otherwise a sign-in or a setting that is gone on the next
    * start looks like a fault in it. */
   if (cobalt_userdata_status() == COBALT_USERDATA_NO_USER) {
      cobalt_app_set_notice(app, "Console user not identified, so sign-in, "
                                 "settings and drafts will not be saved.", true);
   } else if (cobalt_userdata_status() == COBALT_USERDATA_NO_STORAGE) {
      cobalt_app_set_notice(app, "No folder on the SD card for this user, so "
                                 "sign-in, settings and drafts will not be "
                                 "saved.", true);
   }

   curl_version_info_data *curl_info = curl_version_info(CURLVERSION_NOW);
   snprintf(app->curl_version, sizeof(app->curl_version), "curl %s / %s",
            curl_info ? curl_info->version : "?",
            (curl_info && curl_info->ssl_version) ? curl_info->ssl_version : "no TLS");

   SDL_version linked;
   SDL_GetVersion(&linked);
   snprintf(app->sdl_version, sizeof(app->sdl_version), "SDL %u.%u.%u",
            linked.major, linked.minor, linked.patch);

   COBALT_LOGI("app up: %s, %s", app->sdl_version, app->curl_version);
   return app;
}

/* A thread or profile opened from `from` pushes it, so B from the new screen
 * goes back to it. When the stack is full the oldest return is dropped rather
 * than the newest, which is the one B is about to need. */
/* The uri of the post the thread on screen was opened on, which is what
 * cobalt_session_begin_thread takes to fetch that conversation again. Empty
 * when no thread is loaded. Read it before a new thread is requested, since
 * the request replaces the one on screen. */
void
cobalt_app_current_thread_uri(char *out, size_t cap)
{
   const cobalt_thread *thread = cobalt_session_thread();

   if (!out || cap == 0) {
      return;
   }
   out[0] = '\0';
   if (thread->focus >= 0 && thread->focus < thread->count) {
      snprintf(out, cap, "%s", thread->posts[thread->focus].uri);
   }
}

/* A thread or profile opened from `from` pushes it, so B from the new screen
 * goes back to it. `thread_uri` is the conversation `from` showed, when it was
 * a thread. When the stack is full the oldest return is dropped rather than the
 * newest, which is the one B is about to need. */
void
cobalt_app_push_return(cobalt_app *app, cobalt_screen from, const char *thread_uri)
{
   cobalt_return *entry;

   if (!app) {
      return;
   }
   if (app->return_depth == COBALT_RETURN_DEPTH) {
      memmove(app->return_stack, app->return_stack + 1,
              (COBALT_RETURN_DEPTH - 1) * sizeof(app->return_stack[0]));
      app->return_depth--;
   }
   entry = &app->return_stack[app->return_depth++];
   entry->screen = from;
   snprintf(entry->thread_uri, sizeof entry->thread_uri, "%s", thread_uri ? thread_uri : "");
}

/* Returns the screen to go back to. Going back to a thread also fetches that
 * conversation again, since the session may hold another one by now. */
cobalt_screen
cobalt_app_pop_return(cobalt_app *app)
{
   const cobalt_return *entry;

   if (!app || app->return_depth == 0) {
      return COBALT_SCREEN_HOME;
   }
   entry = &app->return_stack[--app->return_depth];
   if (entry->screen == COBALT_SCREEN_THREAD && entry->thread_uri[0]) {
      cobalt_session_begin_thread(entry->thread_uri);
   }
   return entry->screen;
}

cobalt_display_mode
cobalt_app_display(const cobalt_app *app)
{
   return app ? app->display : COBALT_DISPLAY_DUAL;
}

cobalt_screen
cobalt_app_screen(const cobalt_app *app)
{
   return app ? app->screen : COBALT_SCREEN_HOME;
}

void
cobalt_app_view_position(const cobalt_app *app, cobalt_screen screen, int *selected,
                         int *scroll)
{
   int sel = 0;
   int scr = 0;

   if (app) {
      switch (screen) {
         case COBALT_SCREEN_TIMELINE:
            sel = app->timeline.nav.selected;
            scr = app->timeline.nav.scroll;
            break;
         case COBALT_SCREEN_BOOKMARKS:
            sel = app->bookmarks.nav.selected;
            scr = app->bookmarks.nav.scroll;
            break;
         case COBALT_SCREEN_NOTIFICATIONS:
            sel = app->notify.nav.selected;
            scr = app->notify.nav.scroll;
            break;
         case COBALT_SCREEN_PROFILE:
            sel = app->profile.nav.selected;
            scr = app->profile.nav.scroll;
            break;
         case COBALT_SCREEN_FEEDS:
            sel = app->feeds_selected;
            scr = app->feeds_scroll;
            break;
         case COBALT_SCREEN_FEED_DISCOVERY:
            sel = app->feed_discovery.nav.selected;
            scr = app->feed_discovery.nav.scroll;
            break;
         default:
            break;
      }
   }
   if (selected) {
      *selected = sel;
   }
   if (scroll) {
      *scroll = scr;
   }
}

void
cobalt_app_timeline_position(const cobalt_app *app, int *selected, int *scroll)
{
   cobalt_app_view_position(app, COBALT_SCREEN_TIMELINE, selected, scroll);
}

int
cobalt_app_chat_offset(const cobalt_app *app)
{
   return app ? app->chat_view.offset : 0;
}

const cobalt_popup *
cobalt_app_popup(const cobalt_app *app)
{
   return app && app->popup.open ? &app->popup : NULL;
}

int
cobalt_app_home_selection(const cobalt_app *app)
{
   return app ? app->selected : 0;
}

bool
cobalt_app_live_updates(const cobalt_app *app)
{
   return app && app->settings.live_updates;
}

void
cobalt_app_destroy(cobalt_app *app)
{
   if (app) {
      /* The password buffer lives in this allocation; do not hand it back to
       * the heap still holding one. */
      cobalt_signin_clear_password(&app->signin);
   }
   free(app);
}

bool
cobalt_app_should_quit(const cobalt_app *app)
{
   return app && app->quit;
}

static void
set_notice(cobalt_app *app, const char *message, bool is_error)
{
   snprintf(app->notice, sizeof(app->notice), "%s", message ? message : "");
   app->notice_is_error = is_error;
}

void
cobalt_app_set_notice(cobalt_app *app, const char *message, bool is_error)
{
   set_notice(app, message, is_error);
}

/* --- session plumbing --- */

/* Mirror the queue to the SD card. A failed write is said out loud, because the
 * post then lives only until the app closes and the person should know that. */
static void
persist_queue(cobalt_app *app)
{
   char path[256];

   if (!queue_file(path, sizeof(path)) || !cobalt_queue_save(path, &app->queue)) {
      set_notice(app, "Could not save the queue to the SD card.", true);
   }
}

static bool
persist_drafts(cobalt_app *app)
{
   char path[256];

   if (!drafts_file(path, sizeof(path)) || !cobalt_drafts_save(path, &app->drafts)) {
      set_notice(app, "Could not save drafts to the SD card.", true);
      return false;
   }
   return true;
}

/* Save the composition as a draft, replacing the one it was resumed from when
 * there is one. The list and the screen are local: no request is started. */static void
compose_save_draft(cobalt_app *app)
{
   cobalt_draft draft;
   cobalt_draft previous;
   const bool update = app->draft_origin >= 0;
   const unsigned index = app->draft_origin >= 0 ? (unsigned) app->draft_origin : 0;
   bool had_previous = false;

   if (!cobalt_compose_to_draft(&app->compose, &draft, (long long) time(NULL))) {
      set_notice(app, "Only a single text post can be saved as a draft. "
                       "Post or discard this one first.", true);
      return;
   }
   if (update) {
      const cobalt_draft *old = cobalt_drafts_get(&app->drafts, index);

      if (old) {
         previous = *old;
         had_previous = true;
      }
      if (!cobalt_drafts_replace(&app->drafts, index, &draft)) {
         set_notice(app, "Could not update that draft.", true);
         return;
      }
   } else if (!cobalt_drafts_add(&app->drafts, &draft)) {
      set_notice(app, app->drafts.count >= COBALT_DRAFT_MAX
                         ? "Drafts are full. Delete one first."
                         : "Could not save that draft.", true);
      return;
   }
   if (!persist_drafts(app)) {
      /* Keep the composer exactly as it was: a failed write is not permission
       * to throw away what someone typed. Put the in-memory list back too, so
       * a retry does not leave a duplicate if the card recovers. */
      if (update && had_previous) {
         cobalt_drafts_replace(&app->drafts, index, &previous);
      } else if (!update) {
         cobalt_drafts_remove(&app->drafts, app->drafts.count - 1);
      }
      return;
   }
   app->draft_origin = -1;
   cobalt_compose_init(&app->compose);
   cobalt_draft_view_open(&app->draft_view);
   app->screen = COBALT_SCREEN_DRAFTS;
   set_notice(app, "Draft saved.", false);
}

/* Leaving a resumed draft writes the current text back before the screen goes
 * away. Clearing a draft on screen leaves the saved copy alone: deleting one is
 * a deliberate action on the Drafts screen, not a side effect of an empty box. */
static void
compose_leave(cobalt_app *app)
{
   if (app->draft_origin >= 0) {
      cobalt_draft draft;
      if (cobalt_compose_to_draft(&app->compose, &draft, (long long) time(NULL)) &&
          cobalt_drafts_replace(&app->drafts, (unsigned) app->draft_origin, &draft)) {
         persist_drafts(app);
      }
      app->draft_origin = -1;
   }
   app->screen = app->compose_return;
}

static void
resume_draft(cobalt_app *app, unsigned index)
{
   const cobalt_draft *draft = cobalt_drafts_get(&app->drafts, index);

   if (!draft) {
      return;
   }
   cobalt_compose_restore_draft(&app->compose, draft);
   app->draft_origin = (int) index;
   app->compose_return = COBALT_SCREEN_DRAFTS;
   app->screen = COBALT_SCREEN_COMPOSE;
}

static void
delete_draft(cobalt_app *app, unsigned index)
{
   if (cobalt_drafts_remove(&app->drafts, index)) {
      if (app->draft_view.selected >= app->drafts.count) {
         app->draft_view.selected = app->drafts.count ? app->drafts.count - 1 : 0;
      }
      app->draft_view.scroll =
         (app->draft_view.selected / COBALT_DRAFT_ROWS) * COBALT_DRAFT_ROWS;
      persist_drafts(app);
      set_notice(app, "Draft deleted.", false);
   }
}

static void
cobalt_app_update_drafts(cobalt_app *app, const cobalt_input *in)
{
   unsigned index = 0;

   switch (cobalt_draft_view_update(&app->draft_view, &app->drafts, in, &index)) {
      case COBALT_DRAFT_VIEW_BACK:
         app->screen = COBALT_SCREEN_HOME;
         break;
      case COBALT_DRAFT_VIEW_RESUME:
         resume_draft(app, index);
         break;
      case COBALT_DRAFT_VIEW_DELETE:
         delete_draft(app, index);
         break;
      case COBALT_DRAFT_VIEW_STAY:
      default:
         break;
   }
}

/* Start sending the queued post at `index`. It is held in queue_inflight until
 * the post's result arrives, and the SD copy is only rewritten then: if the app
 * closes mid-send, the post is still in the file and comes back to the queue. */
static void
queue_send(cobalt_app *app, unsigned index)
{
   cobalt_queued_post post;

   if (app->queue_send_pending) {
      set_notice(app, "A queued post is already being sent.", true);
      return;
   }
   if (!cobalt_post_queue_take(&app->queue, index, &post)) {
      return;
   }
   if (!cobalt_session_begin_post(post.text, "", "", "", "", 0, "", "")) {
      /* It never started, so it goes back where the queue can still hold it. */
      cobalt_post_queue_add(&app->queue, post.text, post.queued_at);
      set_notice(app, "Could not start that post. It is still queued.", true);
      return;
   }
   app->queue_inflight = post;
   app->queue_send_pending = true;
   set_notice(app, "Sending...", false);
}

static void
cobalt_app_update_queue(cobalt_app *app, const cobalt_input *in)
{
   unsigned index = 0;

   switch (cobalt_queue_view_update(&app->queue_view, &app->queue, in, &index)) {
      case COBALT_QUEUE_BACK:
         app->screen = COBALT_SCREEN_HOME;
         break;
      case COBALT_QUEUE_SEND:
         queue_send(app, index);
         break;
      case COBALT_QUEUE_DISCARD:
         if (cobalt_post_queue_discard(&app->queue, index)) {
            persist_queue(app);
            set_notice(app, "Discarded.", false);
         }
         break;
      default:
         break;
   }
}

/* Reset the screens that showed the account that is no longer signed in. */
static void
forget_account_views(cobalt_app *app)
{
   cobalt_signin_init(&app->signin);
   cobalt_timeline_init(&app->timeline);
   cobalt_timeline_init(&app->bookmarks);
   cobalt_thread_view_init(&app->thread);
   cobalt_notify_view_init(&app->notify);
   cobalt_messages_view_init(&app->messages);
   cobalt_chat_thread_view_init(&app->chat_view);
   cobalt_profile_view_init(&app->profile);
   cobalt_graph_view_init(&app->graph);
   cobalt_search_view_init(&app->search);
   cobalt_lists_view_init(&app->lists);
   cobalt_feed_discovery_view_init(&app->feed_discovery);
   cobalt_starter_pack_view_init(&app->starter_pack);
   app->feed_back = COBALT_SCREEN_FEEDS;
}

/*
 * The server ended the session under whatever was running. The job's own case
 * has already run, so a queued post is back in the queue. `composing` says the
 * composer was up before that, as a queued send moves off it: what is in it is
 * kept as a draft, since "New post" would start it afresh.
 */
static void
handle_session_ended(cobalt_app *app, const cobalt_job_result *result,
                     bool composing)
{
   app->popup.open = false;
   app->imageview.open = false;
   const bool unsent = app->chat_view.reply[0] != '\0';
   forget_account_views(app);
   app->selected = 1;
   /* A thread or a picture can be all there is: the text box is then empty. */
   if (composing &&
       (app->compose.text[0] || app->compose.thread_count > 0 ||
        app->compose.attach_path[0])) {
      app->screen = COBALT_SCREEN_COMPOSE;
      compose_save_draft(app);
      if (app->screen == COBALT_SCREEN_COMPOSE) {
         /* Where B leads must not be a screen of the account that has gone. */
         app->compose_return = COBALT_SCREEN_HOME;
         /* It could not be saved, so it stays where it was typed. Why the
          * draft failed matters less than why the post did. */
         set_notice(app, "Your sign-in is no longer valid. This post is not saved.", true);
         return;
      }
      set_notice(app, "Your sign-in is no longer valid. The post is saved in Drafts.", true);
   } else if (unsent) {
      set_notice(app, "Your sign-in is no longer valid. Your unsent message is not saved.",
                 true);
   } else {
      set_notice(app, result->message, true);
   }
   app->screen = COBALT_SCREEN_HOME;
}

static void
handle_job_result(cobalt_app *app, const cobalt_job_result *result)
{
   switch (result->kind) {
      case COBALT_JOB_OAUTH:
      case COBALT_JOB_OAUTH_DIRECT:
      case COBALT_JOB_LOGIN:
         if (result->ok) {
            /* Wolfram has its own copy now, so this one has no reason to live
             * any longer — and it is about to sit in an idle screen's state. */
            cobalt_signin_clear_password(&app->signin);
            cobalt_signin_set_status(&app->signin, "", false);

            /* Land on the feed, not on a confirmation screen. Signing in is a
             * means to an end, and the account details are one menu entry
             * away for anyone who wants them. */
            cobalt_timeline_rewind(&app->timeline);
            app->screen = COBALT_SCREEN_TIMELINE;
            cobalt_session_begin_timeline(false);
            app->viewing_custom_feed = false;
            app->viewing_search = false;

            char message[COBALT_MESSAGE_MAX];
            if (result->message[0]) {
               /* Signed in, but with a caveat worth repeating verbatim. */
               snprintf(message, sizeof(message), "%s", result->message);
               set_notice(app, message, true);
            } else {
               snprintf(message, sizeof(message), "Signed in as %s",
                        cobalt_session_handle());
               set_notice(app, message, false);
            }
         } else {
            cobalt_signin_set_status(&app->signin, result->message, true);
         }
         break;

      case COBALT_JOB_RESUME:
         if (result->ok) {
            char message[COBALT_MESSAGE_MAX];
            snprintf(message, sizeof(message), "Signed in as %s",
                     cobalt_session_handle());
            set_notice(app, message, false);
            /* Warm the feed while the user is still looking at the menu, so
             * opening it is instant rather than a spinner. */
            cobalt_timeline_rewind(&app->timeline);
            cobalt_session_begin_timeline(false);
            app->viewing_custom_feed = false;
            app->viewing_search = false;
         } else {
            /* A failed resume is not an error the user asked for, so it lands
             * on the home screen as a notice rather than throwing them into
             * the sign-in form. */
            set_notice(app, result->message, true);
         }
         break;

      case COBALT_JOB_LOGOUT:
         /* The message is there when the server could not be told. */
         set_notice(app, result->message[0] ? result->message : "Signed out.",
                    result->message[0] != '\0');
         forget_account_views(app);
         app->screen = COBALT_SCREEN_HOME;
         app->selected = 1;
         break;

      case COBALT_JOB_POST:
         if (app->queue_send_pending) {
            /* A queued post, not one from the compose screen: the queue decides
             * what happens to it, and the compose screen is left alone. */
            app->queue_send_pending = false;
            if (result->ok) {
               persist_queue(app);
               set_notice(app, "Sent from the queue.", false);
            } else {
               cobalt_post_queue_add(&app->queue, app->queue_inflight.text,
                                     app->queue_inflight.queued_at);
               persist_queue(app);
               set_notice(app, result->message[0]
                                  ? result->message
                                  : "That post did not send. It is still queued.",
                          true);
            }
            app->screen = COBALT_SCREEN_QUEUE;
            break;
         }
         if (result->ok) {
            if (result->partial) {
               set_notice(app, result->message, true);
            } else {
               set_notice(app, cobalt_compose_is_reply(&app->compose)
                                  ? "Reply posted."
                               : cobalt_compose_is_quote(&app->compose)
                                  ? "Quote posted."
                               : app->compose.thread_count > 0
                                  ? "Thread posted." : "Posted.", false);
            }
            /* A resumed draft is done once its post is live. */
            if (app->draft_origin >= 0) {
               cobalt_drafts_remove(&app->drafts, (unsigned) app->draft_origin);
               app->draft_origin = -1;
               persist_drafts(app);
            }
            /* Back to where composing started, and refresh so the new post is
             * actually visible rather than only claimed. */
            app->screen = app->compose_return;
            if (app->compose_return == COBALT_SCREEN_THREAD &&
                app->compose.parent_uri[0]) {
               /* The refetch re-roots on the parent, which is usually a much
                * shorter conversation than the one being read — without this
                * the cursor stays where it was and lands past the end. */
               cobalt_thread_view_reset(&app->thread);
               cobalt_session_begin_thread(app->compose.parent_uri);
            } else if (app->compose_return == COBALT_SCREEN_BOOKMARKS) {
               /* A new post does not go into the bookmarks list, but returning
                * to it must not silently replace it with the home timeline. */
               cobalt_session_begin_bookmarks(false);
               cobalt_timeline_rewind(&app->bookmarks);
            } else if (app->compose_return == COBALT_SCREEN_DRAFTS) {
               /* The list is local and was updated above; do not replace the
                * screen with a feed fetch it never showed. */
            } else {
               cobalt_session_begin_timeline(false);
               app->viewing_custom_feed = false;
               app->viewing_search = false;
               cobalt_timeline_rewind(&app->timeline);
            }
            app->draft_origin = -1;
            cobalt_compose_init(&app->compose);
         } else {
            /* Stay on the compose screen with the text intact — a failed post
             * must not silently eat something someone typed on a D-pad. */
            set_notice(app, result->message, true);
         }
         break;

      case COBALT_JOB_DELETE_POST:
         if (result->ok) {
            set_notice(app, "Post deleted.", false);
            /* The loaded conversation was cleared if it held the post, so a
             * thread screen has nothing left to show. */
            if (app->screen == COBALT_SCREEN_THREAD) {
               app->screen = cobalt_app_pop_return(app);
            }
         } else {
            set_notice(app, result->message, true);
         }
         break;

      case COBALT_JOB_THREAD_MUTE:
         if (result->ok) {
            set_notice(app, result->thread_muted ? "Thread muted."
                                                 : "Thread unmuted.", false);
         } else {
            set_notice(app, result->message, true);
         }
         break;

      case COBALT_JOB_REPORT:
         if (result->ok) {
            set_notice(app, "Report sent. Thank you.", false);
         } else {
            set_notice(app, result->message[0] ? result->message
                                               : "Could not send the report.",
                       true);
         }
         break;

      case COBALT_JOB_CHAT_SEND:
         /* A sent reply clears the draft and reloads the thread so it shows. A
          * failed one keeps the draft, so the person can send it again. */
         if (result->ok) {
            cobalt_chat_thread_view_sent(&app->chat_view);
            cobalt_session_begin_chat_messages(app->chat_view.convo_id);
         } else {
            set_notice(app, result->message, true);
         }
         break;

      case COBALT_JOB_CHAT_GROUP_INFO:
         if (!result->ok) {
            set_notice(app, result->message, true);
         }
         break;

      case COBALT_JOB_CHAT_GROUP_RENAME:
      case COBALT_JOB_CHAT_GROUP_ADD:
      case COBALT_JOB_CHAT_GROUP_REMOVE:
      case COBALT_JOB_CHAT_JOIN_LINK: {
         const bool ours = cobalt_chat_thread_group_finished(&app->chat_view, result->ok);
         if (!result->ok) {
            set_notice(app, result->message[0] ? result->message
                                               : "Could not update that group.",
                       true);
         } else if (ours) {
            set_notice(app, result->kind == COBALT_JOB_CHAT_JOIN_LINK
                                ? "Join link updated."
                                : "Group updated.",
                       false);
         }
         break;
      }

      case COBALT_JOB_CHAT_GROUP_CREATE: {
         char name[COBALT_CHAT_GROUP_NAME_MAX];
         snprintf(name, sizeof(name), "%s", app->messages.group.name);
         const cobalt_messages_group_outcome outcome =
            cobalt_messages_group_finished(&app->messages.group, result->ok,
                                           cobalt_session_chat_group_started());
         if (outcome == COBALT_MESSAGES_GROUP_CREATED) {
            const char *convo = cobalt_session_chat_group_started();
            if (app->screen != COBALT_SCREEN_MESSAGES) {
               set_notice(app, "Group created. Open Messages to see it.", false);
            } else if (cobalt_session_begin_chat_messages(convo)) {
               cobalt_chat_thread_view_open(&app->chat_view, name, convo, true);
               app->screen = COBALT_SCREEN_CHAT_THREAD;
               COBALT_LOGI("messages: opened a new group");
            } else {
               set_notice(app, "Group created, but it could not be opened. "
                               "Refresh Messages, then open it.", true);
            }
         } else if (outcome == COBALT_MESSAGES_GROUP_FAILED) {
            set_notice(app, result->message[0] ? result->message
                                               : "Could not create that group.",
                       true);
         }
         break;
      }

      case COBALT_JOB_CHAT_START: {
         /* The name is read first: a finished start clears the field. */
         char name[COBALT_CHAT_TARGET_MAX];
         cobalt_messages_start_name(&app->messages.start, name, sizeof(name));
         const cobalt_messages_start_outcome outcome =
            cobalt_messages_start_finished(&app->messages.start, result->ok,
                                           cobalt_session_chat_started_convo());
         if (outcome == COBALT_MESSAGES_START_OPEN) {
            const char *convo = cobalt_session_chat_started_convo();
            if (app->screen != COBALT_SCREEN_MESSAGES) {
               /* The person left Messages while the job ran. Do not pull them
                * into a thread they did not ask to see. */
               set_notice(app, "Conversation started. Refresh Messages to see it.", false);
            } else if (cobalt_session_begin_chat_messages(convo)) {
               /* A conversation started from the inbox is one-to-one. */
               cobalt_chat_thread_view_open(&app->chat_view, name, convo, false);
               app->screen = COBALT_SCREEN_CHAT_THREAD;
               COBALT_LOGI("messages: opened a new conversation");
            } else {
               set_notice(app, "Conversation started, but it could not be opened. "
                               "Refresh Messages, then open it.", true);
            }
         } else if (outcome == COBALT_MESSAGES_START_FAILED) {
            set_notice(app, result->message[0] ? result->message
                                               : "Could not open a conversation with that account.",
                       true);
         }
         break;
      }

      case COBALT_JOB_CHAT_ACCEPT:
      case COBALT_JOB_CHAT_DECLINE: {
         /* The name and id are copied out first: a finished decision clears
          * nothing, but the request is gone from the list by now. */
         char id[COBALT_CHAT_ID_MAX];
         char name[COBALT_POST_NAME_MAX];
         snprintf(id, sizeof(id), "%s", app->messages.decision.convo_id);
         snprintf(name, sizeof(name), "%s", app->messages.decision.name);
         const cobalt_messages_decision_outcome outcome =
            cobalt_messages_decision_finished(&app->messages, result->ok);
         if (outcome == COBALT_MESSAGES_DECISION_ACCEPTED) {
            if (app->screen != COBALT_SCREEN_MESSAGES) {
               set_notice(app, "Request accepted. Open Messages to see it.", false);
            } else if (cobalt_session_begin_chat_messages(id)) {
               cobalt_chat_thread_view_open(&app->chat_view, name, id,
                                            app->messages.decision.group);
               app->screen = COBALT_SCREEN_CHAT_THREAD;
               COBALT_LOGI("messages: accepted a request and opened it");
            } else {
               set_notice(app, "Request accepted, but it could not be opened. "
                               "Open Messages, then open it.", true);
            }
         } else if (outcome == COBALT_MESSAGES_DECISION_DECLINED) {
            set_notice(app, "Request declined.", false);
         } else if (outcome == COBALT_MESSAGES_DECISION_FAILED) {
            set_notice(app, result->message[0] ? result->message
                                               : "Could not update that request.",
                       true);
         }
         break;
      }

      case COBALT_JOB_CHAT_JOIN_APPROVE:
      case COBALT_JOB_CHAT_JOIN_REJECT: {
         /* The row has already left the loaded list; this only says which way
          * the decision went, or why it did not. */
         const cobalt_chat_thread_decision_outcome outcome =
            cobalt_chat_thread_decision_finished(&app->chat_view, result->ok);
         if (outcome == COBALT_CHAT_THREAD_DECISION_APPROVED) {
            set_notice(app, "Request approved.", false);
         } else if (outcome == COBALT_CHAT_THREAD_DECISION_REJECTED) {
            set_notice(app, "Request rejected.", false);
         } else if (outcome == COBALT_CHAT_THREAD_DECISION_FAILED) {
            set_notice(app, result->message[0] ? result->message
                                               : "Could not update that join request.",
                       true);
         }
         break;
      }

      case COBALT_JOB_LIST_CREATE:
      case COBALT_JOB_LIST_UPDATE:
      case COBALT_JOB_LIST_ADD_MEMBER:
      case COBALT_JOB_LIST_REMOVE_MEMBER:
         cobalt_lists_view_result(&app->lists, result->kind, result->ok,
                                  result->message);
         if (app->screen != COBALT_SCREEN_LISTS &&
             (result->message[0] || !result->ok)) {
            set_notice(app, result->message, !result->ok);
         }
         break;

      case COBALT_JOB_SAVED_FEEDS:
         /* The v2 list (pinned flags) rides on the v1 fetch: one request at a
          * time, so chain it from this result. */
         if (!result->ok) {
            set_notice(app, result->message, true);
         } else if (cobalt_session_saved_feeds_v2()->count == 0) {
            cobalt_session_begin_saved_feeds_v2();
         }
         break;


      case COBALT_JOB_FEED_DISCOVERY:
      case COBALT_JOB_FEED_GENERATOR:
      case COBALT_JOB_SAVED_FEEDS_V2:
         /* The lists on screen show these results; only failures are worth a
          * notice. */
         cobalt_feed_discovery_view_result(&app->feed_discovery, result->kind,
                                           result->ok, result->message);
         if (!result->ok) {
            set_notice(app, result->message, true);
         } else if (result->kind == COBALT_JOB_SAVED_FEEDS_V2) {
            /* A mutation marked the v1 list stale; otherwise just make sure
             * both lists have landed once. */
            if (app->feeds_dirty) {
               app->feeds_dirty = false;
               cobalt_session_begin_saved_feeds();
            } else if (cobalt_session_saved_feeds()->count == 0) {
               cobalt_session_begin_saved_feeds();
            }
         } else if (cobalt_session_saved_feeds_v2()->count == 0) {
            cobalt_session_begin_saved_feeds_v2();
         }
         break;

      case COBALT_JOB_SAVE_FEED:
      case COBALT_JOB_REMOVE_FEED:
      case COBALT_JOB_PIN_FEED:
         cobalt_feed_discovery_view_result(&app->feed_discovery, result->kind,
                                           result->ok, result->message);
         if (app->screen != COBALT_SCREEN_FEED_DISCOVERY &&
             (result->message[0] || !result->ok)) {
            set_notice(app, result->message, !result->ok);
         }
         if (result->ok) {
            /* Refresh both saved lists; the v1 fetch chains off the v2 one. */
            app->feeds_dirty = true;
            cobalt_session_begin_saved_feeds_v2();
         }
         break;

      case COBALT_JOB_PROFILE_UPDATE:
         app->profile_edit.saving = false;
         if (result->ok) {
            set_notice(app, "Profile updated.", false);
            app->screen = COBALT_SCREEN_PROFILE;
         } else {
            set_notice(app, result->message, true);
         }
         break;

      case COBALT_JOB_NOTIFICATIONS:
      case COBALT_JOB_CHAT_INBOX:
      case COBALT_JOB_CHAT_MESSAGES:
      case COBALT_JOB_CHAT_JOIN_REQUESTS:
      case COBALT_JOB_PROFILE:
      case COBALT_JOB_FOLLOW:
      case COBALT_JOB_THREAD:
      case COBALT_JOB_LIKE:
      case COBALT_JOB_REPOST:
         /* Success is visible in the card itself — the count moved and the
          * marker appeared — so only failures are worth saying out loud. */
         if (!result->ok) {
            set_notice(app, result->message, true);
         } else if (result->message[0]) {
            set_notice(app, result->message, false);
         }
         break;

      case COBALT_JOB_TIMELINE:
         if (!result->ok) {
            /* A notice rather than an error screen: a failed refresh should
             * leave whatever was already on screen readable. */
            set_notice(app, result->message, true);
         } else {
            /* Carries the "your timeline is empty" explanation on success. */
            set_notice(app, result->message, result->message[0] != '\0');
         }
         break;

      case COBALT_JOB_BOOKMARKS:
         if (!result->ok) {
            set_notice(app, result->message, true);
         } else {
            set_notice(app, result->message, result->message[0] != '\0');
         }
         break;

      case COBALT_JOB_BOOKMARK:
         if (!result->ok) {
            set_notice(app, result->message, true);
         } else {
            app->bookmark_target = result->bookmarked;
            set_notice(app, result->bookmarked ? "Bookmark saved."
                                               : "Bookmark removed.", false);
         }
         break;

      case COBALT_JOB_NONE:
      default:
         break;
   }
}


/* The header's back pill, the Miiverse corner button. Screens where B types
 * (compose, sign-in, search) keep the keyboard's own Cancel instead. */
static SDL_Rect s_back_hit;
static bool s_back_hit_valid = false;

static bool
screen_has_back_pill(cobalt_screen s)
{
   return s != COBALT_SCREEN_HOME && s != COBALT_SCREEN_COMPOSE &&
          s != COBALT_SCREEN_SIGN_IN && s != COBALT_SCREEN_SEARCH &&
          /* Strokes land anywhere on the panel; a corner pill would end setup. */
          s != COBALT_SCREEN_ENTROPY;
}

static void
draw_back_pill(cobalt_render *r, cobalt_surface_id surface)
{
   const cobalt_metrics *m = cobalt_render_metrics(r);
   const int w = cobalt_pill_width(r, "B", "Back");
   const int pill_h = cobalt_pill_height(r);
   const int band = cobalt_header_height(r);
   /* Centred in the band: a fingertip-sized pill is taller than the one-line
    * band is at its top edge, and hanging it off m->pad_edge would push it out
    * over the content. */
   const int y = (band > pill_h) ? (band - pill_h) / 2 : m->pad_edge / 4;
   SDL_Rect pill = { m->width - m->pad_edge - w, y, w, pill_h };
   cobalt_draw_pill(r, "B", "Back", pill.x, pill.y);
   if (surface == COBALT_SURFACE_DRC) {
      s_back_hit = pill;
      s_back_hit_valid = true;
   }
}

static void
app_update_inner(cobalt_app *app, const cobalt_input *in, uint32_t now_ms)
{
   if (!app || !in) {
      return;
   }

   (void) now_ms;
   app->frames++;

   cobalt_input tapped_back;
   if (s_back_hit_valid && screen_has_back_pill(app->screen) &&
       cobalt_input_tapped(in, &s_back_hit)) {
      tapped_back = *in;
      tapped_back.pressed[COBALT_BTN_BACK] = true;
      tapped_back.touch_ended = false;
      in = &tapped_back;
   }

   /* A tap on a hint pill (the "A: thread" style prompts) is that button.
    * Routed after the overlay gates below, not here: the image viewer and the
    * popup are both drawn over the screen's own footer, so a tap on a pill
    * while one of them is up belongs to the overlay. Pressing the button as
    * well would dismiss the popup *and* act on what was underneath it. */
   cobalt_input tapped_hint;
   const cobalt_input *hint_in = in;

   if (in->quit_requested) {
      app->quit = true;
      return;
   }

   if (!app->resume_attempted) {
      app->resume_attempted = true;
      if (cobalt_session_available() && cobalt_session_has_saved()) {
         COBALT_LOGI("app: stored session found, resuming");
         cobalt_session_begin_resume();
      }
   }

   cobalt_job_result result;
   if (cobalt_session_poll(&result)) {
      COBALT_LOGI("app: job %d finished ok=%d", (int) result.kind, (int) result.ok);
      const bool composing = app->screen == COBALT_SCREEN_COMPOSE;
      handle_job_result(app, &result);
      if (result.session_ended) {
         handle_session_ended(app, &result, composing);
      }
   }

   /*
    * Screens read the worker's feed, thread and notification buffers directly,
    * and the worker rewrites them in place while they are on screen — a like
    * moves a count, a refresh clears and refills the list. Holding the session
    * lock across the whole update is what makes that safe; the lock is never
    * held across network I/O, so this costs nothing.
    */
   cobalt_session_lock();

   /* The viewer is an overlay over whatever screen opened it, so it takes
    * the input before the popup and the screen both. Its update returns
    * whether it consumed the frame; the screen underneath must not also act
    * on the same presses. */
   if (app->imageview.open) {
      cobalt_imageview_update(&app->imageview, in);
      cobalt_session_unlock();
      return;
   }

   if (app->popup.open) {
      const int chosen = cobalt_popup_update(&app->popup, in);
      if (chosen >= 0) {
         cobalt_app_popup_choose(app, chosen);
      }
      cobalt_session_unlock();
      return;
   }

   {
      cobalt_button btns[4];
      const int n = cobalt_hints_tapped(in, btns, 4);
      if (n > 0) {
         tapped_hint = *in;
         for (int i = 0; i < n; i++) {
            tapped_hint.pressed[btns[i]] = true;
         }
         tapped_hint.touch_ended = false;
         hint_in = &tapped_hint;
      }
   }
   in = hint_in;

   switch (app->screen) {
      case COBALT_SCREEN_ENTROPY:
         switch (cobalt_entropy_view_update(&app->entropy, in, (uint32_t) SDL_GetPerformanceCounter())) {
            case COBALT_ENTROPY_VIEW_SKIP:
               app->screen = COBALT_SCREEN_HOME;
               break;
            case COBALT_ENTROPY_VIEW_QUIT:
               app->quit = true;
               break;
            case COBALT_ENTROPY_VIEW_STAY:
               break;
         }
         break;

      case COBALT_SCREEN_DIAGNOSTICS:
         if (cobalt_input_pressed(in, COBALT_BTN_BACK)) {
            app->screen = COBALT_SCREEN_HOME;
         }
         break;

      case COBALT_SCREEN_PROFILE_EDIT:
         switch (cobalt_profile_edit_update(&app->profile_edit, in)) {
            case COBALT_PROFILE_EDIT_BACK:
               app->screen = COBALT_SCREEN_PROFILE;
               break;
            case COBALT_PROFILE_EDIT_SAVE:
               if (cobalt_session_begin_profile_update(
                      app->profile_edit.display_name,
                      app->profile_edit.description)) {
                  app->profile_edit.saving = true;
               } else {
                  set_notice(app, "Could not start the profile update.", true);
               }
               break;
            case COBALT_PROFILE_EDIT_STAY:
            default:
               break;
         }
         break;

      case COBALT_SCREEN_PROFILE:
         switch (cobalt_profile_view_update(&app->profile, in)) {
            case COBALT_PROFILE_VIEW_BACK:
               app->screen = cobalt_app_pop_return(app);
               break;
            case COBALT_PROFILE_VIEW_OPEN_THREAD:
               cobalt_thread_view_reset(&app->thread);
               cobalt_app_push_return(app, COBALT_SCREEN_PROFILE, NULL);
               app->screen = COBALT_SCREEN_THREAD;
               break;
            case COBALT_PROFILE_VIEW_MENU:
               cobalt_app_open_profile_menu(app);
               break;
            case COBALT_PROFILE_VIEW_STAY:
            default:
               break;
         }
         break;

      case COBALT_SCREEN_TIMELINE:
         switch (cobalt_timeline_update(&app->timeline, in)) {
            case COBALT_TIMELINE_BACK:
               app->screen = app->viewing_custom_feed ? app->feed_back
                                                      : COBALT_SCREEN_HOME;
               break;
            case COBALT_TIMELINE_OPEN_THREAD:
               cobalt_thread_view_reset(&app->thread);
               cobalt_app_push_return(app, COBALT_SCREEN_TIMELINE, NULL);
               app->screen = COBALT_SCREEN_THREAD;
               break;
            case COBALT_TIMELINE_OPEN_PROFILE:
               cobalt_profile_view_rewind(&app->profile);
               cobalt_app_push_return(app, COBALT_SCREEN_TIMELINE, NULL);
               app->screen = COBALT_SCREEN_PROFILE;
               break;
            case COBALT_TIMELINE_COMPOSE:
               cobalt_compose_init(&app->compose);
               app->draft_origin = -1;
               app->compose_return = COBALT_SCREEN_TIMELINE;
               app->screen = COBALT_SCREEN_COMPOSE;
               break;
            case COBALT_TIMELINE_MENU: {
               const cobalt_feed *feed = cobalt_session_feed();
               if (app->timeline.nav.selected < feed->count) {
                  cobalt_app_open_post_menu(app, &feed->posts[app->timeline.nav.selected], false);
               }
               break;
            }
            case COBALT_TIMELINE_STAY:
            default:
               break;
         }
         break;

      case COBALT_SCREEN_BOOKMARKS:
         switch (cobalt_timeline_update_feed(&app->bookmarks, in,
                                             cobalt_session_bookmarks(),
                                             cobalt_session_begin_bookmarks)) {
            case COBALT_TIMELINE_BACK:
               app->screen = COBALT_SCREEN_HOME;
               break;
            case COBALT_TIMELINE_OPEN_THREAD:
               cobalt_thread_view_reset(&app->thread);
               cobalt_app_push_return(app, COBALT_SCREEN_BOOKMARKS, NULL);
               app->screen = COBALT_SCREEN_THREAD;
               break;
            case COBALT_TIMELINE_COMPOSE:
               cobalt_compose_init(&app->compose);
               app->draft_origin = -1;
               app->compose_return = COBALT_SCREEN_BOOKMARKS;
               app->screen = COBALT_SCREEN_COMPOSE;
               break;
            case COBALT_TIMELINE_MENU: {
               const cobalt_feed *feed = cobalt_session_bookmarks();
               if (app->bookmarks.nav.selected < feed->count) {
                  cobalt_app_open_post_menu(
                     app, &feed->posts[app->bookmarks.nav.selected], false);
               }
               break;
            }
            case COBALT_TIMELINE_STAY:
            default:
               break;
         }
         break;

      case COBALT_SCREEN_THREAD:
         switch (cobalt_thread_view_update(&app->thread, in)) {
            case COBALT_THREAD_VIEW_BACK:
               app->screen = cobalt_app_pop_return(app);
               break;
            case COBALT_THREAD_VIEW_QUOTE: {
               const cobalt_thread *conv = cobalt_session_thread();
               if (app->thread.nav.selected < conv->count) {
                  cobalt_compose_quote(&app->compose,
                                       &conv->posts[app->thread.nav.selected]);
                  app->draft_origin = -1;
                  if (cobalt_compose_is_quote(&app->compose)) {
                     app->compose_return = COBALT_SCREEN_THREAD;
                     app->screen = COBALT_SCREEN_COMPOSE;
                  }
               }
               break;
            }
            case COBALT_THREAD_VIEW_REPLY: {
               const cobalt_thread *conv = cobalt_session_thread();
               if (app->thread.nav.selected < conv->count) {
                  cobalt_compose_reply_to(&app->compose,
                                          &conv->posts[app->thread.nav.selected]);
                  app->draft_origin = -1;
                  app->compose_return = COBALT_SCREEN_THREAD;
                  app->screen = COBALT_SCREEN_COMPOSE;
               }
               break;
            }
            case COBALT_THREAD_VIEW_MENU: {
               const cobalt_thread *conv = cobalt_session_thread();
               if (app->thread.nav.selected < conv->count) {
                  cobalt_app_open_post_menu(app, &conv->posts[app->thread.nav.selected], true);
               }
               break;
            }
            case COBALT_THREAD_VIEW_STAY:
            default:
               break;
         }
         break;

      case COBALT_SCREEN_NOTIFICATIONS:
         switch (cobalt_notify_view_update(&app->notify, in)) {
            case COBALT_NOTIFY_BACK:
               app->screen = COBALT_SCREEN_HOME;
               break;
            case COBALT_NOTIFY_OPEN_THREAD:
               cobalt_thread_view_reset(&app->thread);
               cobalt_app_push_return(app, COBALT_SCREEN_NOTIFICATIONS, NULL);
               app->screen = COBALT_SCREEN_THREAD;
               break;
            case COBALT_NOTIFY_OPEN_PROFILE:
               cobalt_profile_view_rewind(&app->profile);
               cobalt_app_push_return(app, COBALT_SCREEN_NOTIFICATIONS, NULL);
               app->screen = COBALT_SCREEN_PROFILE;
               break;
            case COBALT_NOTIFY_MENU: {
               const cobalt_notifications *list = cobalt_session_notifications();
               if (app->notify.nav.selected < list->count) {
                  cobalt_app_open_notification_menu(app, &list->items[app->notify.nav.selected]);
               }
               break;
            }
            case COBALT_NOTIFY_STAY:
            default:
               break;
         }
         break;

      case COBALT_SCREEN_MESSAGES:
         switch (cobalt_messages_view_update(&app->messages, in)) {
            case COBALT_MESSAGES_BACK:
               app->screen = COBALT_SCREEN_HOME;
               break;
            case COBALT_MESSAGES_OPEN: {
               const cobalt_chat_inbox *inbox = cobalt_session_chat_inbox();
               const int sel = (int) app->messages.nav.selected;
               if (sel < inbox->count &&
                   cobalt_session_begin_chat_messages(inbox->items[sel].id)) {
                  cobalt_chat_thread_view_open(&app->chat_view, inbox->items[sel].name,
                                               inbox->items[sel].id,
                                               inbox->items[sel].group);
                  app->screen = COBALT_SCREEN_CHAT_THREAD;
                  COBALT_LOGI("messages: opened a conversation");
               }
               break;
            }
            case COBALT_MESSAGES_START: {
               const bool began = cobalt_session_begin_chat_start(app->messages.start.target);
               cobalt_messages_start_began(&app->messages.start, began);
               if (!began) {
                  set_notice(app, "Could not start that conversation. Check the handle or DID.",
                             true);
               }
               break;
            }
            case COBALT_MESSAGES_GROUP_CREATE: {
               const bool began = cobalt_session_begin_chat_group_create(
                  app->messages.group.name, app->messages.group.members);
               cobalt_messages_group_began(&app->messages.group, began);
               if (!began) {
                  set_notice(app, "Could not create that group. Check the name and members.",
                             true);
               }
               break;
            }
            case COBALT_MESSAGES_ACCEPT:
            case COBALT_MESSAGES_DECLINE: {
               /* The view has filled in the target. A refused begin changes
                * nothing, so the request stays where it is. */
               const bool accept = app->messages.decision.accept;
               const bool began = accept
                  ? cobalt_session_begin_chat_accept(app->messages.decision.convo_id)
                  : cobalt_session_begin_chat_decline(app->messages.decision.convo_id);
               cobalt_messages_decision_began(&app->messages, began);
               if (!began) {
                  set_notice(app, "Could not update that request. Wait for the last request to finish.",
                             true);
               }
               break;
            }
            case COBALT_MESSAGES_STAY:
            default:
               break;
         }
         break;

      case COBALT_SCREEN_CHAT_THREAD:
         switch (cobalt_chat_thread_view_update(&app->chat_view, in)) {
            case COBALT_CHAT_THREAD_BACK:
               app->screen = COBALT_SCREEN_MESSAGES;
               break;
            case COBALT_CHAT_THREAD_GROUP_RENAME: {
               const bool began = cobalt_session_begin_chat_group_rename(
                  app->chat_view.convo_id, app->chat_view.edit_text);
               cobalt_chat_thread_group_began(&app->chat_view, began);
               if (!began) {
                  set_notice(app, "Could not rename the group. Wait for the last request to finish.",
                             true);
               }
               break;
            }
            case COBALT_CHAT_THREAD_GROUP_ADD: {
               const bool began = cobalt_session_begin_chat_group_add(
                  app->chat_view.convo_id, app->chat_view.edit_text);
               cobalt_chat_thread_group_began(&app->chat_view, began);
               if (!began) {
                  set_notice(app, "Could not add those members. Check the handles or DIDs.",
                             true);
               }
               break;
            }
            case COBALT_CHAT_THREAD_GROUP_REMOVE: {
               const cobalt_chat_group *group = cobalt_session_chat_group();
               const int sel = (int) app->chat_view.member_nav.selected;
               const bool began = sel < group->member_count &&
                  cobalt_session_begin_chat_group_remove(app->chat_view.convo_id,
                                                         group->members[sel].did);
               cobalt_chat_thread_group_began(&app->chat_view, began);
               if (!began) {
                  set_notice(app, "Could not remove that member. Wait for the last request to finish.",
                             true);
               }
               break;
            }
            case COBALT_CHAT_THREAD_JOIN_LINK: {
               const cobalt_chat_group *group = cobalt_session_chat_group();
               const bool began = group->join_link_code[0]
                  ? cobalt_session_begin_chat_join_link_toggle(
                       app->chat_view.convo_id, group->join_link_enabled)
                  : cobalt_session_begin_chat_join_link_create(app->chat_view.convo_id);
               cobalt_chat_thread_group_began(&app->chat_view, began);
               if (!began) {
                  set_notice(app, "Could not update the join link. Wait for the last request to finish.",
                             true);
               }
               break;
            }
            case COBALT_CHAT_THREAD_JOIN_APPROVE:
            case COBALT_CHAT_THREAD_JOIN_REJECT: {
               /* The view has filled in the target. A refused begin changes
                * nothing, so the request stays where it is. */
               const bool approve = app->chat_view.join_decision.approve;
               const bool began = approve
                  ? cobalt_session_begin_chat_join_approve(
                       app->chat_view.convo_id, app->chat_view.join_decision.did)
                  : cobalt_session_begin_chat_join_reject(
                       app->chat_view.convo_id, app->chat_view.join_decision.did);
               cobalt_chat_thread_decision_began(&app->chat_view, began);
               if (!began) {
                  set_notice(app, "Could not update that join request. Wait for the "
                                  "last request to finish.", true);
               }
               break;
            }
            case COBALT_CHAT_THREAD_STAY:
            default:
               break;
         }
         break;

      case COBALT_SCREEN_COMPOSE:
         switch (cobalt_compose_update(&app->compose, in)) {
            case COBALT_COMPOSE_CANCELLED:
               compose_leave(app);
               break;
            case COBALT_COMPOSE_SUBMIT:
               if (app->compose.thread_count > 0) {
                  const char *texts[COBALT_THREAD_POSTS_MAX];
                  const int n = cobalt_compose_thread_texts(&app->compose, texts);
                  if (!cobalt_session_begin_post_thread(
                         texts, n, (int) app->compose.reply_gate)) {
                     set_notice(app, "Could not start that thread.", true);
                  }
                  break;
               }
               if (!(cobalt_compose_is_quote(&app->compose)
                        ? cobalt_session_begin_quote(
                             app->compose.text, app->compose.quote_uri,
                             app->compose.quote_cid,
                             (int) app->compose.reply_gate,
                             app->compose.attach_path, app->compose.attach_alt)
                        : cobalt_session_begin_post(
                             app->compose.text, app->compose.parent_uri,
                             app->compose.parent_cid, app->compose.root_uri,
                             app->compose.root_cid,
                             (int) app->compose.reply_gate,
                             app->compose.attach_path, app->compose.attach_alt))) {
                  set_notice(app, "Could not start that post.", true);
               }
               break;
            case COBALT_COMPOSE_SAVE_LATER:
               if (app->queue_send_pending) {
                  set_notice(app, "Wait for the queued post to finish sending.", true);
                  break;
               }
               if (app->compose.text[0] == '\0') {
                  set_notice(app, "Nothing to save.", true);
                  break;
               }
               if (strlen(app->compose.text) >= COBALT_POST_QUEUE_TEXT_MAX) {
                  set_notice(app, "That post is too long to save for later.", true);
                  break;
               }
               if (!cobalt_post_queue_add(&app->queue, app->compose.text,
                                          (long long) time(NULL))) {
                  set_notice(app, "The queue is full. Send or discard a post first.",
                             true);
                  break;
               }
               persist_queue(app);
               app->draft_origin = -1;
               cobalt_compose_init(&app->compose);
               cobalt_queue_view_open(&app->queue_view);
               app->screen = COBALT_SCREEN_QUEUE;
               set_notice(app, "Saved for later.", false);
               break;
            case COBALT_COMPOSE_SAVE_DRAFT:
               compose_save_draft(app);
               break;
            case COBALT_COMPOSE_STAY:
            default:
               break;
         }
         break;

      case COBALT_SCREEN_DRAFTS:
         cobalt_app_update_drafts(app, in);
         break;

      case COBALT_SCREEN_QUEUE:
         cobalt_app_update_queue(app, in);
         break;

      case COBALT_SCREEN_SIGN_IN:
         cobalt_app_update_signin(app, in);
         break;

      case COBALT_SCREEN_ACCOUNT:
         cobalt_app_update_account(app, in);
         break;

      case COBALT_SCREEN_LABEL_SETTINGS:
         cobalt_app_update_label_settings(app, in);
         break;

      case COBALT_SCREEN_SETTINGS:
         cobalt_settings_view_update(app, in);
         break;

      case COBALT_SCREEN_CREDITS:
         if (cobalt_input_pressed(in, COBALT_BTN_BACK)) {
            app->screen = COBALT_SCREEN_HOME;
         }
         break;

      case COBALT_SCREEN_FEEDS:
         cobalt_app_update_feeds(app, in);
         break;

      case COBALT_SCREEN_FEED_DISCOVERY:
         switch (cobalt_feed_discovery_view_update(&app->feed_discovery, in)) {
            case COBALT_FEED_DISCOVERY_VIEW_BACK:
               if (!cobalt_session_busy()) {
                  cobalt_session_begin_saved_feeds();
               }
               app->screen = COBALT_SCREEN_FEEDS;
               break;
            case COBALT_FEED_DISCOVERY_VIEW_OPEN_FEED:
               if (app->feed_discovery.open_uri[0]) {
                  cobalt_timeline_rewind(&app->timeline);
                  cobalt_session_begin_feed(app->feed_discovery.open_uri, false);
                  app->viewing_custom_feed = true;
                  app->viewing_search = false;
                  app->feed_back = COBALT_SCREEN_FEED_DISCOVERY;
                  app->screen = COBALT_SCREEN_TIMELINE;
               }
               break;
            case COBALT_FEED_DISCOVERY_VIEW_STAY:
            default:
               break;
         }
         break;

      case COBALT_SCREEN_MUTED_LIST:
      case COBALT_SCREEN_BLOCKED_LIST:
         switch (cobalt_graph_view_update(&app->graph, in)) {
            case COBALT_GRAPH_VIEW_BACK:
               app->screen = COBALT_SCREEN_ACCOUNT;
               break;
            case COBALT_GRAPH_VIEW_STAY:
            default:
               break;
         }
         break;

      case COBALT_SCREEN_FOLLOWS_LIST:
         switch (cobalt_graph_view_update(&app->graph, in)) {
            case COBALT_GRAPH_VIEW_BACK:
               /* The profile on screen may have been replaced by one opened
                * from this list, so go back to the one the list belongs to. */
               cobalt_session_begin_profile(app->graph.actor);
               cobalt_listnav_restore(&app->profile.nav, app->follows_profile_selected,
                                      app->follows_profile_scroll);
               app->screen = COBALT_SCREEN_PROFILE;
               break;
            case COBALT_GRAPH_VIEW_OPEN_PROFILE:
               cobalt_profile_view_rewind(&app->profile);
               cobalt_app_push_return(app, COBALT_SCREEN_FOLLOWS_LIST, NULL);
               app->screen = COBALT_SCREEN_PROFILE;
               break;
            case COBALT_GRAPH_VIEW_STAY:
            default:
               break;
         }
         break;

      case COBALT_SCREEN_LIKES_LIST:
         switch (cobalt_graph_view_update(&app->graph, in)) {
            case COBALT_GRAPH_VIEW_BACK:
               app->screen = app->likes_return;
               break;
            case COBALT_GRAPH_VIEW_OPEN_PROFILE:
               cobalt_profile_view_rewind(&app->profile);
               cobalt_app_push_return(app, COBALT_SCREEN_LIKES_LIST, NULL);
               app->screen = COBALT_SCREEN_PROFILE;
               break;
            case COBALT_GRAPH_VIEW_STAY:
            default:
               break;
         }
         break;

      case COBALT_SCREEN_SEARCH:
         switch (cobalt_search_view_update(&app->search, in)) {
            case COBALT_SEARCH_VIEW_BACK:
               app->screen = COBALT_SCREEN_HOME;
               break;
            case COBALT_SEARCH_VIEW_OPEN_PROFILE:
               cobalt_profile_view_rewind(&app->profile);
               cobalt_app_push_return(app, COBALT_SCREEN_SEARCH, NULL);
               app->screen = COBALT_SCREEN_PROFILE;
               break;
            case COBALT_SEARCH_VIEW_OPEN_POSTS:
               cobalt_timeline_rewind(&app->timeline);
               app->viewing_search = true;
               app->screen = COBALT_SCREEN_TIMELINE;
               break;
            case COBALT_SEARCH_VIEW_STAY:
            default:
               break;
         }
         break;

      case COBALT_SCREEN_LISTS:
         switch (cobalt_lists_view_update(&app->lists, in)) {
            case COBALT_LISTS_VIEW_BACK:
               app->screen = COBALT_SCREEN_HOME;
               break;
            case COBALT_LISTS_VIEW_OPEN_PROFILE:
               cobalt_profile_view_rewind(&app->profile);
               cobalt_app_push_return(app, COBALT_SCREEN_LISTS, NULL);
               app->screen = COBALT_SCREEN_PROFILE;
               break;
            case COBALT_LISTS_VIEW_STAY:
            default:
               break;
         }
         break;

      case COBALT_SCREEN_STARTER_PACK:
         switch (cobalt_starter_pack_view_update(&app->starter_pack, in)) {
            case COBALT_STARTER_PACK_VIEW_BACK:
               app->screen = cobalt_app_pop_return(app);
               break;
            case COBALT_STARTER_PACK_VIEW_OPEN_PROFILE:
               cobalt_profile_view_rewind(&app->profile);
               cobalt_app_push_return(app, COBALT_SCREEN_STARTER_PACK, NULL);
               app->screen = COBALT_SCREEN_PROFILE;
               break;
            case COBALT_STARTER_PACK_VIEW_OPEN_FEED:
               cobalt_timeline_rewind(&app->timeline);
               app->viewing_custom_feed = true;
               app->viewing_search = false;
               app->feed_back = COBALT_SCREEN_STARTER_PACK;
               app->screen = COBALT_SCREEN_TIMELINE;
               break;
            case COBALT_STARTER_PACK_VIEW_STAY:
            default:
               break;
         }
         break;

      case COBALT_SCREEN_HOME:
      default:
         cobalt_app_update_home(app, in);
         break;
   }

   cobalt_session_unlock();

   /* Ease focus toward the selection so tiles settle rather than snap. */
   for (int i = 0; i < COBALT_HOME_MENU_COUNT; i++) {
      float target = (i == app->selected) ? 1.0f : 0.0f;
      app->focus[i] += (target - app->focus[i]) * FOCUS_RATE;
   }
}

/* UI sounds are derived from what the frame did, not sprinkled through every
 * screen: a screen change is a select or a back, a held-direction step is a
 * tick, and a like or repost press on a post list is its own chime. */
void
cobalt_app_update(cobalt_app *app, const cobalt_input *in, uint32_t now_ms)
{
   if (!app || !in) {
      return;
   }
   const cobalt_screen before = app->screen;
   const bool had_notice = app->notice[0] != '\0';
   const bool was_busy = cobalt_session_busy();
   const bool back_tap = s_back_hit_valid && screen_has_back_pill(before) &&
                         cobalt_input_tapped(in, &s_back_hit);

   app_update_inner(app, in, now_ms);

   if (app->screen != before) {
      cobalt_sound_play(in->pressed[COBALT_BTN_BACK] || back_tap
                           ? COBALT_SFX_BACK : COBALT_SFX_SELECT);
   } else if (!was_busy && (before == COBALT_SCREEN_TIMELINE ||
                            before == COBALT_SCREEN_THREAD) &&
              (in->pressed[COBALT_BTN_LEFT] || in->pressed[COBALT_BTN_RIGHT])) {
      cobalt_sound_play(in->pressed[COBALT_BTN_LEFT] ? COBALT_SFX_LIKE
                                                     : COBALT_SFX_REPOST);
   } else if (in->pressed[COBALT_BTN_UP] || in->pressed[COBALT_BTN_DOWN]) {
      cobalt_sound_play(COBALT_SFX_MOVE);
   }
   if (!had_notice && app->notice[0]) {
      cobalt_sound_play(COBALT_SFX_NOTICE);
   }
}

/* --- drawing --- */

void
cobalt_app_draw_header(cobalt_render *r, const char *subtitle)
{
   char note[128];

   snprintf(note, sizeof note, "v%s  \xC2\xB7  %s", cobalt_version(),
            subtitle ? subtitle : "");
   cobalt_draw_page_title_colour(r, "Cobalt", note,
                                 (SDL_Color) { 0xFF, 0xFF, 0xFF, 0xB0 });
}

/* The one-line status the home and account screens share. */
void
cobalt_app_draw_notice(const cobalt_app *app, cobalt_render *r, int y, int width)
{
   const cobalt_metrics *m = cobalt_render_metrics(r);

   if (cobalt_session_busy()) {
      cobalt_draw_text(r, COBALT_FONT_CAPTION, "Working...", m->pad_edge, y,
                       COBALT_COLOUR_TEXT_DIM);
      return;
   }

   if (app->notice[0] == '\0') {
      return;
   }

   cobalt_draw_text_wrapped(r, COBALT_FONT_CAPTION, app->notice, m->pad_edge, y,
                            width, 2,
                            app->notice_is_error ? COBALT_COLOUR_ERROR
                                                 : COBALT_COLOUR_TEXT_DIM);
}

void
cobalt_app_draw(cobalt_app *app, cobalt_render *r, cobalt_surface_id surface)
{
   if (!app || !r) {
      return;
   }

   /*
    * Split play gives each screen a job: the TV reads, the GamePad picks and
    * acts on what the TV is showing. Off-TV play sets FULL, which is what
    * makes the GamePad alone the complete app — no screen has a second code
    * path for it, they only ask whether this surface is the remote.
    */
   cobalt_render_set_role(r, app->display == COBALT_DISPLAY_GAMEPAD
                                ? COBALT_ROLE_FULL
                                : (surface == COBALT_SURFACE_DRC ? COBALT_ROLE_REMOTE
                                                                : COBALT_ROLE_READER));
   /* Cheap when unchanged. Both surfaces are drawn every frame, so this is
    * how a scale chosen on the GamePad reaches the TV in the same frame. */
   cobalt_render_set_text_scale(r, (int) app->settings.text_scale);

   if (surface == COBALT_SURFACE_TV && app->display == COBALT_DISPLAY_GAMEPAD) {
      cobalt_app_draw_tv_idle(r);
      return;
   }

   /* Same reason as cobalt_app_update: the buffers being drawn belong to the
    * worker and it edits them in place. Both surfaces are drawn per frame, so
    * this is taken twice. */
   cobalt_session_lock();

   /* Drawn after the screen switch so it covers whatever is underneath, on
    * both surfaces — the TV and the GamePad show the same picture, which is
    * the point of looking at one. */
   if (app->imageview.open) {
      cobalt_imageview_draw(&app->imageview, r);
      cobalt_session_unlock();
      return;
   }

   switch (app->screen) {
      case COBALT_SCREEN_ENTROPY:
         cobalt_draw_page_title(r, "Set up", "Build this console's seed");
         cobalt_entropy_view_draw(&app->entropy, r, surface, cobalt_content_top(r));
         break;

      case COBALT_SCREEN_DIAGNOSTICS:
         cobalt_app_draw_diagnostics(app, r, surface);
         break;

      case COBALT_SCREEN_TIMELINE:
         cobalt_timeline_draw(&app->timeline, r, surface);
         break;

      case COBALT_SCREEN_BOOKMARKS:
         cobalt_timeline_draw_feed(
            &app->bookmarks, r, surface, cobalt_session_bookmarks(), "Bookmarks",
            "No bookmarks yet",
            "Open a post's More menu and choose Bookmark to save it here.",
            "A: thread  Y: more  Left: like  Right: repost",
            "A: thread  Y: more  Left: like  Right: repost  L/R: scroll text");
         break;

      case COBALT_SCREEN_THREAD:
         cobalt_thread_view_draw(&app->thread, r, surface);
         break;

      case COBALT_SCREEN_COMPOSE:
         cobalt_compose_draw(&app->compose, r, surface);
         break;

      case COBALT_SCREEN_NOTIFICATIONS:
         cobalt_notify_view_draw(&app->notify, r, surface);
         break;

      case COBALT_SCREEN_MESSAGES:
         cobalt_messages_view_draw(&app->messages, r, surface);
         break;

      case COBALT_SCREEN_CHAT_THREAD:
         cobalt_chat_thread_view_draw(&app->chat_view, r, surface);
         break;

      case COBALT_SCREEN_PROFILE:
         cobalt_profile_view_draw(&app->profile, r, surface);
         break;

      case COBALT_SCREEN_PROFILE_EDIT:
         cobalt_draw_page_title(r, "Edit profile", "Display name and bio");
         cobalt_profile_edit_draw(&app->profile_edit, r, surface);
         break;

      case COBALT_SCREEN_SIGN_IN:
         cobalt_signin_draw(&app->signin, r, surface);
         break;

      case COBALT_SCREEN_ACCOUNT:
         cobalt_app_draw_account(app, r, surface);
         break;

      case COBALT_SCREEN_LABEL_SETTINGS:
         cobalt_app_draw_label_settings(app, r, surface);
         break;

      case COBALT_SCREEN_SETTINGS:
         cobalt_settings_view_draw(app, r, surface);
         break;

      case COBALT_SCREEN_CREDITS:
         cobalt_credits_view_draw(r);
         break;

      case COBALT_SCREEN_FEEDS:
         cobalt_app_draw_feeds(app, r, surface);
         break;

      case COBALT_SCREEN_FEED_DISCOVERY:
         cobalt_feed_discovery_view_draw(&app->feed_discovery, r, surface);
         break;

      case COBALT_SCREEN_MUTED_LIST:
      case COBALT_SCREEN_BLOCKED_LIST:
      case COBALT_SCREEN_FOLLOWS_LIST:
      case COBALT_SCREEN_LIKES_LIST:
         cobalt_graph_view_draw(&app->graph, r, surface);
         break;

      case COBALT_SCREEN_SEARCH:
         cobalt_search_view_draw(&app->search, r, surface);
         break;

      case COBALT_SCREEN_DRAFTS:
         cobalt_draft_view_draw(&app->draft_view, &app->drafts, r);
         break;

      case COBALT_SCREEN_QUEUE:
         cobalt_queue_view_draw(&app->queue_view, &app->queue, r);
         break;

      case COBALT_SCREEN_LISTS:
         cobalt_lists_view_draw(&app->lists, r, surface);
         break;

      case COBALT_SCREEN_STARTER_PACK:
         cobalt_starter_pack_view_draw(&app->starter_pack, r, surface);
         break;

      case COBALT_SCREEN_HOME:
      default:
         if (surface == COBALT_SURFACE_DRC) {
            cobalt_app_draw_home_drc(app, r);
         } else {
            cobalt_app_draw_home_tv(app, r);
         }
         break;
   }

   if (screen_has_back_pill(app->screen)) {
      draw_back_pill(r, surface);
   } else if (surface == COBALT_SURFACE_DRC) {
      s_back_hit_valid = false;
   }

   cobalt_popup_draw(&app->popup, r, surface);

   cobalt_session_unlock();
}
