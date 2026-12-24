#pragma once

/*
 * What the session's files share and nothing else may use: the job a request
 * carries in, the one state block behind the lock, and the few helpers the
 * job runners call back into. The public interface is atproto/session.h.
 *
 * The session is split by what a job is about, not by layer: session.c owns
 * the worker thread, the lock, init and the queue; session_auth.c signs in and
 * out; session_read.c reads feeds, threads, notifications and post search;
 * session_profile.c is a profile and what you do to it; session_lists.c is
 * people lists, curated lists and saved feeds; session_post.c writes. Each
 * holds the runner (off the frame loop, Wolfram only) and the begin_ call (on
 * it) for its jobs.
 */

#include "atproto/session.h"
#include "atproto/oauth_ops.h"
#include "atproto/actors.h"
#include "atproto/feed.h"
#include "atproto/feeds.h"
#include "atproto/prefs.h"
#include "atproto/labels.h"
#include "atproto/notifications.h"
#include "atproto/chat.h"
#include "atproto/actor_profile.h"
#include "atproto/live.h"
#include "atproto/starter_packs.h"
#include "cache/session_store.h"
#include "util/clock.h"
#include "util/log.h"
#include "util/memreport.h"
#include "util/paths.h"
#include "util/userdata.h"
#include "util/rng.h"

#ifdef COBALT_HAS_WOLFRAM
#include <wolfram/actor_prefs_typed.h>
#include <wolfram/actor_typed.h>
#include <wolfram/agent.h>
#include <wolfram/attach.h>
#include <wolfram/bookmark_typed.h>
#include <wolfram/chat_group.h>
#include <wolfram/embed.h>
#include <wolfram/failure.h>
#include <wolfram/feed_gen_typed.h>
#include <wolfram/feedgen_typed.h>
#include <wolfram/feed_typed.h>
#include <wolfram/unspecced_trends_typed.h>
#include <wolfram/graph_typed.h>
#include <wolfram/graph_write.h>
#include <wolfram/identity_typed.h>
#include <wolfram/repo_typed.h>
#include <wolfram/graph_social_typed.h>
#include <wolfram/list_typed.h>
#include <wolfram/moderation_report_typed.h>
#include <wolfram/moderation_typed.h>
#include <wolfram/oauth_pairing.h>
#include <wolfram/profile_tab.h>
#include <wolfram/saved_feeds.h>
#include <wolfram/session.h>
#include <wolfram/thread_typed.h>
#include <wolfram/threadgate_postgate.h>
#include <wolfram/time.h>
#include <wolfram/xrpc.h>
#endif

#include <SDL.h>
#include <cJSON.h>

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

/* What a job carries in. Copied out of the request under the lock so the
 * worker never reads a buffer the main thread might be rewriting. */
typedef struct {
    char service[COBALT_SERVICE_MAX];
    char identifier[COBALT_IDENTIFIER_MAX];
    char password[COBALT_PASSWORD_MAX];
    /* Timeline only: append the next page rather than replacing the feed. */
    bool paging;

    /* Interactions and thread fetches: which post, and for an undo, which
     * record of the viewer's own to delete. */
    char uri[COBALT_POST_URI_MAX];
    char cid[COBALT_POST_CID_MAX];
    char record_uri[COBALT_POST_URI_MAX];

    /* Mute only: the target state (true = mute, false = unmute). Unlike
     * follow/block, mute has no record URI for record_uri's emptiness to
     * signal an undo with, so the direction is carried explicitly. */
    bool flag;

    /* Report only: `uri` is the subject post's AT-URI or, when this is true,
     * the subject account's DID. `report_reason` is a moderation reason NSID. */
    bool report_account;
    char report_reason[COBALT_REPORT_REASON_MAX];

    /* A thread of new posts: how many, with the texts in s.thread_texts (too big
     * to copy with every job; only one job runs at a time and a new one is
     * refused while one is in flight). Zero for everything else. */
    int thread_count;

    /* Composing. `text` is the post body; the refs are empty for a new post. */
    char text[COBALT_COMPOSE_TEXT_MAX];
    char root_uri[COBALT_POST_URI_MAX];
    char root_cid[COBALT_POST_CID_MAX];

    /* Reply-control for a new top-level post; ignored on a reply. Matches
     * `cobalt_reply_gate`: 0 everyone, 1 followed/mentioned, 2 nobody. */
    int reply_gate;

    /* Profile tab switches: a cobalt_profile_tab. */
    int tab;

    /* Profile editing: the two text fields. Empty strings clear them. */
    char display_name[COBALT_PROFILE_NAME_MAX + 1];
    char description[COBALT_PROFILE_BIO_MAX];

    /* Composing a quote post: `uri`/`cid` name the quoted post, not a parent. */
    bool quote;

    /* Optional image to attach (SD path); empty for none. */
    char attach_path[COBALT_ATTACH_PATH_MAX];
    char attach_alt[COBALT_ATTACH_ALT_MAX];

    /* Group join requests: the requester's DID, alongside `uri` = the convo id
     * of the group. Empty for everything else. */
    char member_did[COBALT_CHAT_TARGET_MAX];

    /* Group creation: the group's name. Member handles and DIDs travel in
     * `text`; rename and add use `text` for the new name or member list. */
    char name[COBALT_CHAT_GROUP_NAME_MAX];

    /* List writes: `uri` is the list URI, `list_item_uri` the member record
     * being removed, and `member_did` the handle or DID being added. */
    char list_name[COBALT_POST_NAME_MAX];
    char list_description[COBALT_POST_NAME_MAX];
    char list_purpose[COBALT_LIST_PURPOSE_MAX];
    char list_item_uri[COBALT_POST_URI_MAX];

    /* Join-link jobs: create a new link, or toggle the existing one off/on. */
    bool link_create;
    bool link_disable;
    /* Feed discovery: cursor for paging. */
    char cursor[COBALT_CURSOR_MAX];
    /* Label preference jobs: the visibility or "on"/"off" to set for the label
     * in `uri` ("adult" for the adult-content switch). */
    char label_value[16];
} cobalt_job_input;

/* How many thread roots one run remembers as muted. The server has no read
 * for this, so it is a screen's worth of recent choices rather than a durable
 * account list. */
#define COBALT_MUTED_THREADS_MAX 16

typedef struct {
    bool initialised;

    /* The texts of a thread being posted; see job_input.thread_count. */
    char thread_texts[COBALT_THREAD_POSTS_MAX][COBALT_COMPOSE_TEXT_MAX];

    /* Set once at init and read-only afterwards, so no locking. */
    char ca_path[COBALT_PATH_MAX];
    bool have_ca;

    /* The loaded profile's pinned post, so a tab switch can re-add it. */
    char pinned_uri[COBALT_POST_URI_MAX];

    /* Index into POST_LANGS; 0 is "none". Applied to each new agent. */
    int post_lang;
    const char *blocker;

    SDL_mutex *lock;
    SDL_cond *wake;
    SDL_Thread *thread;
    bool stop;

    cobalt_job_kind pending;
    cobalt_job_input input;

    bool busy;
    bool have_result;
    cobalt_job_result result;

    /* Published by the worker, read by the UI. Guarded by `lock`. */
    cobalt_auth_state state;
    /* What `state` was before the in-flight request set it to WORKING. A job
     * that fails leaves it alone, so a failed refresh does not sign the user
     * out and a failed sign-in does not claim they are signed in. */
    cobalt_auth_state resting_state;
    char handle[COBALT_HANDLE_MAX];
    char did[COBALT_DID_MAX];
    char service[COBALT_SERVICE_MAX];
    char pair_url[COBALT_OAUTH_URL_MAX];
    char pair_code[COBALT_OAUTH_CODE_MAX];
    char pair_short_url[COBALT_OAUTH_URL_MAX];
    /* While an OAuth sign-in waits: asked to stop, what was typed, and what to
     * say about it. All under `lock`. */
    cobalt_job_kind oauth_job; /* which OAuth sign-in is in flight, or NONE */
    bool auth_cancel;
    char auth_typed[COBALT_OAUTH_TYPED_MAX];
    char code_note[128];
    /* The live session is console OAuth: the ops persist it, not publish. */
    bool oauth_session;
    /* Worker-only: the running job's last described failure was the network. */
    bool job_unreachable;

    /* Published by the worker alongside the auth state, and read by the
     * timeline screen. Guarded by `lock` on write, read while idle. */
    cobalt_feed feed;
    /* Private bookmarks, kept out of the shared feed window. */
    cobalt_feed bookmarks;
    /* Named to stay clear of `thread`, which is the worker. */
    cobalt_thread conversation;
    cobalt_notifications notifications;
    cobalt_chat_inbox chat;
    /* Conversations the viewer has not accepted yet. Same shape as `chat`. */
    cobalt_chat_inbox requests;
    cobalt_chat_thread chat_thread;
    /* A group's pending join requests, for the conversation last opened. */
    cobalt_chat_join_requests join_requests;
    /* The group whose management screen is open, or reset. */
    cobalt_chat_group group;
    /* Set by a successful CHAT_START, read by the app once it has ok. */
    char chat_started[COBALT_CHAT_ID_MAX];
    /* Set by a successful CHAT_GROUP_CREATE, read the same way. */
    char chat_group_started[COBALT_CHAT_ID_MAX];
    cobalt_profile profile;
    cobalt_feed author_feed;
    int profile_tab;
    cobalt_actor_list muted;
    cobalt_actor_list blocked;
    /* Thread roots this client has muted in this run, so the Thread window's
     * menu can name the state. The protocol has no "which threads are muted"
     * read — app.bsky.feed.defs#threadContext carries no such flag — so a mute
     * made on another client cannot be seen here. Cleared on sign-out, because
     * the server-side mute belongs to the account. Guarded by `lock`. */
    char muted_threads[COBALT_MUTED_THREADS_MAX][COBALT_POST_URI_MAX];
    int muted_thread_count;
    cobalt_actor_list followers;
    cobalt_actor_list following;
    /* The account's own follows as the live-updates filter reads them. Filled
     * by COBALT_JOB_LIVE_FOLLOWS, copied out under `lock`, never edited in
     * place by the UI. */
    cobalt_live_follows live_follows;
    char follow_actor[COBALT_POST_URI_MAX];
    /* getLikes/getRepostedBy share this one list: only one is on screen at
     * a time, and a fetch always resets it, so there is no cross-talk. */
    cobalt_actor_list likes;
    char likes_uri[COBALT_POST_URI_MAX];
    /* What the shared feed window holds, so refresh and paging re-fetch the
     * same source. Written and read on the UI thread only. */
    int feed_source;            /* 0 home, 1 custom feed, 2 post search */
    char feed_arg[COBALT_POST_URI_MAX];
    cobalt_actor_list search;
    cobalt_list_summary_list lists;
    cobalt_saved_feeds saved_feeds;
    cobalt_actor_list list_members;
    /* The listitem record for each member row, filled by the same fetch. */
    char list_member_uris[COBALT_ACTORS_MAX][COBALT_POST_URI_MAX];
    cobalt_starter_pack starter_pack;
    cobalt_actor_list starter_pack_members;

#ifdef COBALT_HAS_WOLFRAM
    /* Owned by the worker while a job runs; only touched off-thread when idle. */
    wf_agent *wf;
#endif

    /* Worker-only: the account's muted words and hide-reposts, fetched once per
     * sign-in. */
    cobalt_prefs prefs;
    bool prefs_loaded;
} cobalt_session_core;

extern cobalt_session_core g_session;

/*
 * How many posts to ask for per page. The window holds 60, and a smaller page
 * gets something on screen sooner on a console whose upstream is often a slow
 * wireless link — the cost of a second request is far less than the cost of
 * staring at a blank feed.
 */
#define COBALT_SESSION_PAGE 20

/* Core, for the runners. */
void cobalt_session_set_message(cobalt_job_result *r, const char *fmt, ...)
   __attribute__((format(printf, 2, 3)));
bool cobalt_session_submit(cobalt_job_kind kind, const cobalt_job_input *in);
void cobalt_session_run_label_pref(const cobalt_job_input *in, cobalt_job_result *r,
                                   cobalt_auth_state *state);
/* Re-read the account's label preferences and rebuild the label context from
 * them, with the labelers' definitions. Worker thread only. */
void cobalt_session_refresh_label_context(void);

#ifdef COBALT_HAS_WOLFRAM
/* Core, for the runners (they need Wolfram's status type). */
void cobalt_session_describe_failure(cobalt_job_result *r, wf_status status, cobalt_job_kind kind);
bool cobalt_session_publish(void);

/* The runners, called by the worker through run_job in session.c. Each runs
 * off the frame loop and takes `state` in and out; see run_job. */
void cobalt_session_run_block(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_blocked_list(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_delete_post(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_bookmark(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_bookmarks(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_feed(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_follow(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_followers(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_following(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_live_follows(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_interaction(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state, bool is_like);
void cobalt_session_run_likes(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_list_members(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_lists(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_list_create(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_list_update(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_list_add_member(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_list_remove_member(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_starter_pack(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_chat_group_info(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_chat_group_create(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_chat_group_rename(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_chat_group_add(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_chat_group_remove(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_chat_join_link(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_mute(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_thread_mute(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_report(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_muted_list(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_notifications(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_chat_inbox(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_chat_requests(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_chat_accept(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_chat_decline(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_chat_messages(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_chat_join_requests(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_chat_join_approve(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_chat_join_reject(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_chat_send(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_chat_start(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_post(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_profile(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_profile_update(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_profile_tab(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_reposted_by(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_saved_feeds(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_feed_discovery(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_feed_generator(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_saved_feeds_v2(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_save_feed(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_remove_feed(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_pin_feed(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_search_actors(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_search_posts(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_thread(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_timeline(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);

/* session_auth.c: sign-in, sign-out and the agent they build. */
void cobalt_session_run_login(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_oauth(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_oauth_direct(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_resume(cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_run_logout(cobalt_job_result *r, cobalt_auth_state *state);
void cobalt_session_teardown_agent(void);
/* After a failed job: if the server has ended the console OAuth session,
 * delete it and sign out, rewriting `r` and `state`. */
void cobalt_session_check_ended(cobalt_job_result *r, cobalt_auth_state *state);
#endif