#pragma once

/*
 * What the app's files share and nothing else may use: the application state,
 * and the screens' update and draw entry points that app.c dispatches to.
 * The public interface is app/app.h.
 *
 * app.c owns the lifecycle, the job results and the per-frame dispatch;
 * app_home.c the home menu and the small menu screens (feeds, sign in);
 * account_view.c the Account screen; settings_view.c the Settings screen;
 * app_menus.c the More menus and what choosing from them does; app_diag.c
 * the diagnostics screen.
 */

#include "app/post_queue.h"
#include "app/queue_view.h"
#include "app/drafts.h"
#include "app/draft_view.h"
#include "app/app.h"
#include "app/compose.h"
#include "app/credits_view.h"
#include "app/entropyview.h"
#include "app/graph.h"
#include "app/lists.h"
#include "app/feed_discovery.h"
#include "app/starter_pack.h"
#include "app/notify.h"
#include "app/messages.h"
#include "app/chat_thread.h"
#include "app/profile.h"
#include "app/search.h"
#include "app/settings_store.h"
#include "app/signin.h"
#include "app/thread.h"
#include "audio/sound.h"
#include "util/buildinfo.h"
#include "app/timeline.h"
#include "atproto/atproto.h"
#include "atproto/session.h"
#include "net/net.h"
#include "ui/imagecache.h"
#include "ui/popup.h"
#include "ui/imageview.h"
#include "util/log.h"
#include "util/memreport.h"
#include "util/paths.h"
#include "util/userdata.h"

#include <curl/curl.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Entries on the home menu; app_home.c checks its table against this. */
#define COBALT_HOME_MENU_COUNT 16
/* One grid on both surfaces: the TV and the GamePad keep the same order. */
#define COBALT_HOME_COLS 4
/* How deep a chain of thread and profile screens can nest before the oldest
 * return is dropped. */
#define COBALT_RETURN_DEPTH 16

/* A screen to return to, with the conversation it showed when it was left.
 * The session keeps only the last thread it fetched, so returning to a thread
 * fetches it again from this uri rather than showing whatever came after. */
typedef struct {
   cobalt_screen screen;
   char thread_uri[COBALT_POST_URI_MAX];
} cobalt_return;

struct cobalt_app {
   cobalt_screen screen;
   cobalt_display_mode display;
   int selected;
   float focus[COBALT_HOME_MENU_COUNT];

   cobalt_signin signin;
   cobalt_entropy_view entropy;
   cobalt_timeline timeline;
   cobalt_timeline bookmarks;
   cobalt_thread_view thread;
   cobalt_compose compose;
   cobalt_notify_view notify;
   cobalt_messages_view messages;
   cobalt_chat_thread_view chat_view;
   cobalt_profile_view profile;
   cobalt_profile_edit profile_edit;
   cobalt_graph_view graph;
   cobalt_search_view search;
   cobalt_lists_view lists;
   cobalt_feed_discovery_view feed_discovery;
   cobalt_starter_pack_view starter_pack;
   /* The link the open post menu would turn into a pack. Kept out of the popup
    * row because an AT-URI can exceed the popup's 128-byte argument. */
   char starter_pack_uri[COBALT_POST_URI_MAX];
   /* Offline posts saved with "Save for later". The queue is held here and
    * mirrored to the SD card; a post being sent is held in queue_inflight until
    * the send's result says whether it went. */
   cobalt_post_queue queue;
   cobalt_queue_view queue_view;
   bool queue_send_pending;
   cobalt_queued_post queue_inflight;
   /* Composer drafts are local and separate from the queue. draft_origin is
    * the list index being edited, or -1 for a new composition. */
   cobalt_drafts drafts;
   cobalt_draft_view draft_view;
   int draft_origin;
   cobalt_popup popup;
   cobalt_screen popup_screen;
   bool popup_in_thread;
   /* The post the open More menu would bookmark. The popup's own argument is
    * too small for an at-uri, and the request needs the whole thing. */
   char bookmark_uri[COBALT_POST_URI_MAX];
   bool bookmark_target;
   /* The targets the open More menu offers to report, and the one chosen. A
    * report is held across the reason and confirmation popups, then copied
    * into the session request when the person presses Send. */
   cobalt_report report_post_target;
   cobalt_report report_account_target;
   cobalt_report report;
   cobalt_imageview imageview;
   /* Which row is highlighted on the account screen's small menu. */
   int account_selected;
   /* Which row is highlighted on the feed-picker screen's small menu. */
   int feeds_selected;
   /* Persisted preferences, and the row highlighted on the Settings screen. */
   cobalt_settings settings;
   int settings_selected;
   int feeds_scroll;
   /* The shared feed window holds a custom feed, not the home timeline. */
   bool viewing_custom_feed;
   /* Where B from a custom feed goes: the feed picker normally, or the starter
    * pack whose included feed was opened. */
   cobalt_screen feed_back;
   /* A feed mutation finished: the v1 saved-feeds list is refreshed from the
    * v2 result (one request at a time). */
   bool feeds_dirty;
   /* ...or the results of a post search, which also must not pass for home. */
   bool viewing_search;
   /* The profile's selection and scroll when that list was opened, so backing
    * out of it puts the profile back where it was rather than at the top. */
   int follows_profile_selected;
   int follows_profile_scroll;
   /* Where to return after composing — the timeline or the thread. */
   cobalt_screen compose_return;
   /* Where B from the thread or profile screen returns to. Each screen that
    * opens a thread or profile pushes the one it came from, so a chain such as
    * timeline -> thread -> profile -> thread unwinds one step at a time. */
   cobalt_return return_stack[COBALT_RETURN_DEPTH];
   int return_depth;
   /* Where B from a likes/reposts list returns to — the timeline or the
    * thread. The post it belongs to is already in app->graph.actor. */
   cobalt_screen likes_return;

   /* Last completed request's message, shown on the home and account screens
    * so an auto-resume that failed while nobody was looking is not silent. */
   char notice[COBALT_MESSAGE_MAX];
   bool notice_is_error;

   /* The resume attempt is fired from the first update rather than from
    * startup, so the app has already drawn a frame and a slow PDS shows a live
    * screen instead of a black one. */
   bool resume_attempted;

   bool quit;
   uint32_t frames;

   /* Cached once — curl_version() returns a static string but formatting it
    * every frame would allocate in the render loop. */
   char curl_version[64];
   char sdl_version[32];
};

/* app.c */
void cobalt_app_draw_header(cobalt_render *r, const char *subtitle);
void cobalt_app_draw_notice(const cobalt_app *app, cobalt_render *r, int y, int width);
void cobalt_app_set_notice(cobalt_app *app, const char *message, bool is_error);

/* app_home.c */
void cobalt_app_update_home(cobalt_app *app, const cobalt_input *in);
void cobalt_app_update_feeds(cobalt_app *app, const cobalt_input *in);
void cobalt_app_update_signin(cobalt_app *app, const cobalt_input *in);
void cobalt_app_draw_home_tv(cobalt_app *app, cobalt_render *r);
void cobalt_app_draw_home_drc(cobalt_app *app, cobalt_render *r);
void cobalt_app_draw_feeds(cobalt_app *app, cobalt_render *r, cobalt_surface_id surface);
void cobalt_app_draw_tv_idle(cobalt_render *r);

/* app_menus.c */
void cobalt_app_open_post_menu(cobalt_app *app, const cobalt_post *post, bool in_thread);
void cobalt_app_open_profile_menu(cobalt_app *app);
void cobalt_app_push_return(cobalt_app *app, cobalt_screen from, const char *thread_uri);
cobalt_screen cobalt_app_pop_return(cobalt_app *app);
void cobalt_app_current_thread_uri(char *out, size_t cap);
void cobalt_app_open_notification_menu(cobalt_app *app, const cobalt_notification *item);
void cobalt_app_popup_choose(cobalt_app *app, int index);

/* app_diag.c */
void cobalt_app_draw_diagnostics(cobalt_app *app, cobalt_render *r, cobalt_surface_id surface);
