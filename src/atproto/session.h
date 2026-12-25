#pragma once

/*
 * PDS session: sign in, resume, sign out.
 *
 * This is AGENTS.md §12's step 2 — the networking spike everything downstream
 * is blocked on. It sits behind atproto/ (§8) and drives Wolfram rather than
 * speaking XRPC itself.
 *
 * Everything here is asynchronous, and that is not a stylistic choice. Wolfram's
 * transport is blocking libcurl: a sign-in against a cold PDS can take several
 * seconds including DNS, the TLS handshake and the server's own password
 * hashing. Doing that on the frame loop would stop the app pumping SDL events,
 * and since SDL owns ProcUI on this platform (§13), a stalled event pump is a
 * stalled ProcUI message queue — the console would sit on a frozen frame and
 * refuse to go back to the Wii U Menu. So calls are handed to a worker thread
 * and the UI polls for the result while continuing to draw.
 *
 * Usage from a screen:
 *
 *     if (cobalt_session_begin_login(service, id, password)) {
 *        // draw a "signing in" state; keep calling cobalt_session_poll()
 *     }
 *
 *     cobalt_job_result result;
 *     if (cobalt_session_poll(&result)) {
 *        // exactly one completion, once
 *     }
 */

#include "atproto/actors.h"
#include "atproto/feed.h"
#include "atproto/curated_lists.h"
#include "atproto/starter_packs.h"
#include "atproto/notifications.h"
#include "atproto/chat.h"
#include "atproto/actor_profile.h"
#include "atproto/report.h"
#include "cache/session_store.h"

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define COBALT_IDENTIFIER_MAX 256
#define COBALT_PASSWORD_MAX   128
#define COBALT_OAUTH_URL_MAX   512
#define COBALT_OAUTH_CODE_MAX   64
/* What is typed by hand: up to a 512-character code, a dot and a check. */
#define COBALT_OAUTH_TYPED_MAX 522
#define COBALT_MESSAGE_MAX    192
/* Bluesky's 300-grapheme limit, in bytes, plus a terminator. Kept here rather
 * than taken from app/compose.h so the protocol layer does not depend on a
 * screen. */
#define COBALT_COMPOSE_TEXT_MAX 3001
/* Posts in one thread, counting the first. */
#define COBALT_THREAD_POSTS_MAX 8

typedef enum {
   COBALT_AUTH_SIGNED_OUT = 0,
   COBALT_AUTH_WORKING,      /* a request is in flight */
   COBALT_AUTH_SIGNED_IN,
} cobalt_auth_state;

typedef enum {
   COBALT_JOB_NONE = 0,
   COBALT_JOB_LOGIN,
   COBALT_JOB_OAUTH,
   /* OAuth on the console, through atproto/oauth_ops.h. */
   COBALT_JOB_OAUTH_DIRECT,
   COBALT_JOB_RESUME,
   COBALT_JOB_LOGOUT,
   COBALT_JOB_TIMELINE,
   COBALT_JOB_BOOKMARKS,
   COBALT_JOB_BOOKMARK,
   COBALT_JOB_THREAD,
   COBALT_JOB_LIKE,
   COBALT_JOB_REPOST,
   COBALT_JOB_POST,
   COBALT_JOB_NOTIFICATIONS,
   COBALT_JOB_PROFILE,
   COBALT_JOB_FOLLOW,
   COBALT_JOB_MUTE,
   COBALT_JOB_BLOCK,
   COBALT_JOB_MUTED_LIST,
   COBALT_JOB_BLOCKED_LIST,
   COBALT_JOB_SEARCH_ACTORS,
   COBALT_JOB_FEED,
   COBALT_JOB_LISTS,
   COBALT_JOB_LIST_MEMBERS,
   COBALT_JOB_LIST_CREATE,
   COBALT_JOB_LIST_UPDATE,
   COBALT_JOB_LIST_ADD_MEMBER,
   COBALT_JOB_LIST_REMOVE_MEMBER,
   COBALT_JOB_STARTER_PACK,
   COBALT_JOB_DELETE_POST,
   COBALT_JOB_THREAD_MUTE,
   COBALT_JOB_REPORT,
   COBALT_JOB_PROFILE_UPDATE,
   COBALT_JOB_PROFILE_TAB,
   COBALT_JOB_FOLLOWERS,
   COBALT_JOB_FOLLOWING,
   COBALT_JOB_LIVE_FOLLOWS,
   COBALT_JOB_SEARCH_POSTS,
   COBALT_JOB_SAVED_FEEDS,
   COBALT_JOB_FEED_DISCOVERY,
   COBALT_JOB_FEED_GENERATOR,
   COBALT_JOB_SAVED_FEEDS_V2,
   COBALT_JOB_SAVE_FEED,
   COBALT_JOB_REMOVE_FEED,
   COBALT_JOB_PIN_FEED,
   COBALT_JOB_LIKES,
   COBALT_JOB_REPOSTED_BY,
   COBALT_JOB_CHAT_INBOX,
   COBALT_JOB_CHAT_MESSAGES,
   COBALT_JOB_CHAT_SEND,
   COBALT_JOB_CHAT_START,
   COBALT_JOB_CHAT_REQUESTS,
   COBALT_JOB_CHAT_ACCEPT,
   COBALT_JOB_CHAT_DECLINE,
   COBALT_JOB_CHAT_JOIN_REQUESTS,
   COBALT_JOB_CHAT_JOIN_APPROVE,
   COBALT_JOB_CHAT_JOIN_REJECT,
   COBALT_JOB_CHAT_GROUP_INFO,
   COBALT_JOB_CHAT_GROUP_CREATE,
   COBALT_JOB_CHAT_GROUP_RENAME,
   COBALT_JOB_CHAT_GROUP_ADD,
   COBALT_JOB_CHAT_GROUP_REMOVE,
   COBALT_JOB_CHAT_JOIN_LINK,
   COBALT_JOB_LABEL_PREF,
} cobalt_job_kind;

typedef struct {
   cobalt_job_kind kind;
   bool ok;
   /* A thread that went out only in part: ok is true because the first posts
    * are public, and `message` says how far it got. Nothing else sets this. */
   bool partial;
   /* COBALT_JOB_THREAD_MUTE: the state now in effect, so the screen can name
    * it after the request rather than re-deriving it. */
   bool thread_muted;
   /* COBALT_JOB_BOOKMARK: the state now in effect. */
   bool bookmarked;
   /* Written for the user, not for a log: says what happened and what to do
    * about it. Empty on success. */
   char message[COBALT_MESSAGE_MAX];
} cobalt_job_result;

/*
 * Brings up the session layer: locates the bundled CA bundle and starts the
 * worker thread. Returns false if sign-in cannot work at all (no Wolfram, or
 * no trust store) — the app still runs, and cobalt_session_blocker() says why.
 * Called again, it shuts the running session down first.
 */
bool cobalt_session_init(void);
void cobalt_session_shutdown(void);
/* Test seam: how many of those workers have been started and not yet joined. */
int cobalt_session_workers_for_test(void);

/* --- capability reporting, for the diagnostics screen --- */

/* True when a sign-in could actually be attempted. */
bool cobalt_session_available(void);

/*
 * NULL when sign-in is possible, otherwise a short phrase naming the first
 * thing standing in the way ("no TLS trust store", "Wolfram not built in").
 */
const char *cobalt_session_blocker(void);

/* Path to the bundled CA bundle, or NULL if it was not found. */
const char *cobalt_session_ca_path(void);

/*
 * False if SDL could not create the worker thread, in which case requests run
 * synchronously on the caller and the app visibly stalls for their duration.
 * Worth surfacing rather than silently degrading, since it is the difference
 * between "slow" and "looks hung".
 */
bool cobalt_session_threaded(void);

/* --- state --- */

cobalt_auth_state cobalt_session_state(void);
bool cobalt_session_busy(void);

/* Empty strings rather than NULL when signed out, so callers can print them. */
const char *cobalt_session_handle(void);
const char *cobalt_session_did(void);
const char *cobalt_session_service(void);
const char *cobalt_session_pair_url(void);
const char *cobalt_session_pair_code(void);

/* True if credentials from a previous run are on the card. */
bool cobalt_session_has_saved(void);

/* --- requests --- */

/*
 * `service` may be empty, in which case the default PDS is used. It is
 * normalised (see cobalt_session_normalise_service) before use.
 * Returns false if a request is already in flight or sign-in is unavailable.
 */
bool cobalt_session_begin_login(const char *service, const char *identifier,
                                const char *password);

/* Start OAuth pairing through the hosted Wolfram OAuth node. The supplied
 * service is the node URL, not the user's PDS. */
bool cobalt_session_begin_oauth(const char *oauth_node, const char *handle);

/* Resume the stored session, refreshing its tokens. */
bool cobalt_session_begin_resume(void);

/* Delete the session server-side and wipe the stored credentials. */
bool cobalt_session_begin_logout(void);

/* Whether this build can sign in with OAuth on the console: something has
 * installed atproto/oauth_ops.h. */
bool cobalt_session_oauth_direct_available(void);
/* Handle only, never a DID. */
bool cobalt_session_begin_oauth_direct(const char *handle);

/* True while either OAuth sign-in (node or console) is in flight. */
bool cobalt_session_signing_in_with_oauth(void);
/* Stop waiting for approval. Takes effect at the worker's next look. */
void cobalt_session_cancel_sign_in(void);
/* Console OAuth: hand over what the user typed instead of scanning. */
bool cobalt_session_submit_code(const char *text);
/* The fallback URL, and a note about the last code typed ("" for none). */
const char *cobalt_session_pair_short_url(void);
const char *cobalt_session_code_note(void);
/* True while the sign-in in flight can take a typed code. */
bool cobalt_session_code_entry(void);

/*
 * Fetch the timeline. `paging` appends the next page using the cursor from the
 * last one; false replaces the feed with the top of it. Paging past the end is
 * not an error — it completes with nothing added.
 */
bool cobalt_session_begin_timeline(bool paging);

/*
 * Fetch a custom feed (app.bsky.feed.getFeed) by its generator AT-URI,
 * replacing or paging the same feed storage `cobalt_session_feed()` exposes —
 * a custom feed is "the timeline, sourced elsewhere," so it reuses the
 * timeline's rendering and storage rather than getting its own. Switching
 * back to the home timeline via `cobalt_session_begin_timeline` overwrites
 * this feed's posts the same way opening it overwrote the home timeline's.
 */
bool cobalt_session_begin_feed(const char *feed_uri, bool paging);

/* Post search (app.bsky.feed.searchPosts); results land in the shared feed
 * window, so the timeline screen shows and pages them. */
bool cobalt_session_begin_search_posts(const char *query, bool paging);

/* Refresh or page whatever the shared feed window currently holds — home
 * timeline, a custom feed, or post search — rather than always the home one. */
bool cobalt_session_begin_feed_current(bool paging);

/*
 * Fetch the account's private bookmarks. Each page costs two requests: the
 * bookmark list, then getPosts for the URIs it names. The second request is
 * how the view is rendered without reimplementing the bookmarkView union in
 * the app, and deleted records drop out of the list naturally.
 */
bool cobalt_session_begin_bookmarks(bool paging);

/* The bookmarks page, kept separate from the shared feed so opening Bookmarks
 * cannot replace the home timeline behind it. */
const cobalt_feed *cobalt_session_bookmarks(void);

/* Add or remove a private bookmark. The target state is explicit rather than a
 * toggle so two presses cannot disagree about what was last fetched. */
bool cobalt_session_begin_bookmark(const char *uri, bool bookmarked);

/*
 * The feed, thread, notifications and profile as last fetched. Never NULL.
 *
 * These are the worker's own buffers, not copies, so a caller MUST hold the
 * session lock across every read — including the whole of a draw, since the
 * worker rewrites them in place while a screen is still on screen (a like
 * updates a count; a refresh clears and refills the list). See
 * cobalt_session_lock().
 */
const cobalt_feed *cobalt_session_feed(void);

/* True when the shared feed window holds the home timeline, not a custom feed
 * or search. Live updates admit only the followed accounts' posts, so only the
 * home timeline can show them. Read on the UI thread. */
bool cobalt_session_feed_is_home(void);

/*
 * Fetch the conversation around `uri`. Replaces whatever thread was loaded.
 */
bool cobalt_session_begin_thread(const char *uri);
int cobalt_session_thread_requests(void);

/* The thread as last fetched; never NULL. */
const cobalt_thread *cobalt_session_thread(void);

/*
 * Toggle a like or repost on a post.
 *
 * The direction is decided from the post's current viewer state rather than
 * passed in, so a screen cannot get out of step with what the server thinks.
 * `uri` and `cid` identify the post; both are required to create a record.
 * The change is applied locally on success — see cobalt_feed_apply_like.
 */
bool cobalt_session_begin_like(const char *uri, const char *cid);
bool cobalt_session_begin_repost(const char *uri, const char *cid);

/*
 * Publish a post. `parent_uri`/`parent_cid` and `root_uri`/`root_cid` make it
 * a reply; pass NULL for all four for a top-level post. Both refs are required
 * for a reply — a reply naming the wrong root lands in the wrong conversation
 * for every other client, so a partial set is refused rather than guessed at.
 *
 * `reply_gate` is ignored for a reply (see `cobalt_reply_gate`'s doc comment
 * in app/compose.h — kept as a plain int here rather than pulling the app
 * layer's enum into atproto/, which sits below app/). For a top-level post,
 * anything other than 0 (everyone) writes a threadgate record right after the
 * post succeeds; a failure there is logged but does not undo the post — the
 * post exists ungated rather than silently vanishing. 0 = everyone,
 * 1 = followed/mentioned only, 2 = nobody.
 */
/*
 * An optional image (`attach_path`, NULL or "" for none, with `attach_alt` text) is uploaded and
 * embedded, on new posts, quotes and replies. Limits and MIME mapping: wolfram/attach.h.
 */
#define COBALT_ATTACH_PATH_MAX  256
#define COBALT_ATTACH_ALT_MAX   1001

bool cobalt_session_begin_post(const char *text, const char *parent_uri,
                               const char *parent_cid, const char *root_uri,
                               const char *root_cid, int reply_gate,
                               const char *attach_path,
                               const char *attach_alt);

/*
 * Publish `count` texts (2 to COBALT_THREAD_POSTS_MAX) as a thread of new
 * top-level posts, the first as the root; `reply_gate` applies to the first. The
 * texts are copied. If a later post fails the earlier ones stay published and
 * the result says how many; nothing is rolled back or retried.
 */
bool cobalt_session_begin_post_thread(const char *const *texts, int count,
                                      int reply_gate);

/*
 * Language tag written to new posts ("" for none) and a step to the next
 * choice. The choice persists across launches. Callers must not change it while
 * a job is in flight.
 */
const char *cobalt_session_post_lang(void);
void cobalt_session_cycle_post_lang(void);

/*
 * Publish a new post that quotes another (`quote_uri`/`quote_cid`, both
 * required). It is a top-level post, so `reply_gate` applies as for
 * cobalt_session_begin_post.
 */
bool cobalt_session_begin_quote(const char *text, const char *quote_uri,
                                const char *quote_cid, int reply_gate,
                                const char *attach_path,
                               const char *attach_alt);

/*
 * Delete one of the viewer's own posts. Refused (false) unless `uri` is in the
 * signed-in account's own repository — the server would refuse it anyway, but
 * a button that can only ever fail is worse than one that is absent. On
 * success the post is removed from the loaded feed, author feed and thread.
 */
bool cobalt_session_begin_delete_post(const char *uri);

/*
 * Fetch notifications. `paging` appends the next page; false replaces the list.
 * A successful non-paging fetch also tells the server everything up to now has
 * been seen, which is what clears the unread badge everywhere else.
 */
bool cobalt_session_begin_notifications(bool paging);

/* Notifications as last fetched; never NULL. */
const cobalt_notifications *cobalt_session_notifications(void);

/*
 * Fetch the direct message inbox. `paging` appends the next page; false
 * replaces the list. Read-only: nothing here marks a convo as read.
 */
bool cobalt_session_begin_chat_inbox(bool paging);

/* The inbox as last fetched; never NULL. */
const cobalt_chat_inbox *cobalt_session_chat_inbox(void);

/*
 * Fetch the request inbox: conversations someone else started that the viewer
 * has not accepted. `paging` appends the next page; false replaces the list.
 * Read-only: nothing here accepts a request.
 */
bool cobalt_session_begin_chat_requests(bool paging);

/* The request inbox as last fetched; never NULL. */
const cobalt_chat_inbox *cobalt_session_chat_requests(void);

/*
 * Accept the request for `convo_id`. On success the conversation moves to the
 * inbox, which is refreshed by hand only when it is already loaded, and leaves
 * the request list. Refused, without a job, when the id is not a valid convo id
 * or another request is in flight. Never retried: a failure leaves the request.
 */
bool cobalt_session_begin_chat_accept(const char *convo_id);

/*
 * Decline the request for `convo_id`, by leaving the conversation. Same rules
 * as cobalt_session_begin_chat_accept. The server keeps the membership but
 * stops listing the conversation for the viewer.
 */
bool cobalt_session_begin_chat_decline(const char *convo_id);

/*
 * Fetch the pending join requests of the group `convo_id` (a group's owner can
 * list these; anyone else is refused by the server). `paging` appends the next
 * page; false replaces the list. Read-only, and nothing is approved or rejected
 * until a button is pressed on a row.
 */
bool cobalt_session_begin_chat_join_requests(const char *convo_id, bool paging);

/* The group join requests as last fetched; never NULL. */
const cobalt_chat_join_requests *cobalt_session_chat_join_requests(void);

/*
 * Approve or reject `did`'s request to join the group `convo_id`. On success
 * the request leaves the loaded list, so no refetch is needed. Refused, without
 * a job, for an invalid convo id or DID, or while another request is in flight.
 * Never retried: a failure leaves the request where it is.
 */
bool cobalt_session_begin_chat_join_approve(const char *convo_id, const char *did);
bool cobalt_session_begin_chat_join_reject(const char *convo_id, const char *did);

/* --- a group's name, members and join link --- */

/* Fetch the group's name, join link and full member list. Refused for an empty
 * or malformed convo id, or while another request is in flight. */
bool cobalt_session_begin_chat_group_info(const char *convo_id);

/* The group state as last fetched or changed; never NULL. `loaded` is false
 * until the first info request answers. */
const cobalt_chat_group *cobalt_session_chat_group(void);

/*
 * Create a group named `name` with the accounts in `members` — a comma or
 * newline separated list of handles and DIDs. At least one member has to
 * resolve. On success cobalt_session_chat_group_started() holds the new convo
 * id until the next group job. Refused, without a job, for an empty name or
 * member list, or while another request is in flight.
 */
bool cobalt_session_begin_chat_group_create(const char *name, const char *members);

/* The convo id of the last group created, or "" while none is. */
const char *cobalt_session_chat_group_started(void);

/* Rename a group, add members (same list syntax as create), or remove one
 * member by DID. Each updates the held group state on success. */
bool cobalt_session_begin_chat_group_rename(const char *convo_id, const char *name);
bool cobalt_session_begin_chat_group_add(const char *convo_id, const char *members);
bool cobalt_session_begin_chat_group_remove(const char *convo_id, const char *did);

/* Create, disable or enable the group's join link. `disable` chooses which way
 * an existing link is toggled; a new link is created for anyone to join. */
bool cobalt_session_begin_chat_join_link_create(const char *convo_id);
bool cobalt_session_begin_chat_join_link_toggle(const char *convo_id, bool disable);

/*
 * Fetch the newest messages of one conversation, by its convo id. Read-only.
 */
bool cobalt_session_begin_chat_messages(const char *convo_id);

/* The thread as last fetched; never NULL. */
const cobalt_chat_thread *cobalt_session_chat_thread(void);

/*
 * Send `text` to a conversation. Refused, without a job, if the text is not a
 * reply the service will take (see cobalt_chat_reply_valid).
 */
bool cobalt_session_begin_chat_send(const char *convo_id, const char *text);

/*
 * Find or create the direct conversation with `handle_or_did` (a handle, with
 * or without a leading '@', or a DID). Refused, without a job, when the text is
 * empty or is neither a handle nor a DID. On success the convo id is held for
 * cobalt_session_chat_started_convo(), so the caller can open it.
 */
bool cobalt_session_begin_chat_start(const char *handle_or_did);

/* The convo id of the last conversation started, or "" while none is. */
const char *cobalt_session_chat_started_convo(void);

/*
 * Fetch an actor's profile and their posts together. `actor` is a handle or a
 * DID. One job rather than two: they are one screen, and a worker that takes
 * one request at a time would serialise them anyway.
 */
bool cobalt_session_begin_profile(const char *actor);

/*
 * Replace the signed-in account's display name and bio. Both are required;
 * pass "" to clear one. Text only — avatar and banner uploads are separate.
 * Succeeds locally only after the service accepts the record, and the loaded
 * profile is updated from the same values so returning to it shows the edit.
 */
bool cobalt_session_begin_profile_update(const char *display_name,
                                         const char *description);

/* The profile and author feed as last fetched; never NULL. */
const cobalt_profile *cobalt_session_profile(void);
const cobalt_feed *cobalt_session_author_feed(void);

/* Switch the loaded profile to another tab (cobalt_profile_tab) and refetch
 * only its posts. Refuses Likes on anyone else's profile. */
bool cobalt_session_begin_profile_tab(int tab);
int cobalt_session_profile_tab(void);

/*
 * Toggle following the loaded profile. Like the post interactions, the
 * direction comes from the profile's own viewer state rather than the caller's.
 */
bool cobalt_session_begin_follow(void);

/* Same shape, for mute and block. Neither is available on the viewer's own
 * profile, matching cobalt_session_begin_follow — the caller (app/profile.c)
 * already gates all three the same way. */
bool cobalt_session_begin_mute(void);
bool cobalt_session_begin_block(void);

/*
 * Mute or unmute notifications for one conversation, by its root AT-URI
 * (app.bsky.graph.muteThread/unmuteThread). The root is the one the loaded
 * thread's post carries — cobalt_post_thread_root() chooses it — not the reply
 * whose menu was opened.
 *
 * The protocol exposes no read for which threads are muted, so
 * cobalt_session_thread_is_muted() knows only the roots this client has muted
 * during the run. A mute made elsewhere is invisible until this client mutes
 * or unmutes the same root; on success the result's `thread_muted` reports the
 * state now in effect. The record is cleared on sign-out.
 */
bool cobalt_session_begin_thread_mute(const char *root_uri, bool mute);
bool cobalt_session_thread_is_muted(const char *root_uri);

/*
 * Send a moderation report. The target and the reason are checked before any
 * request is made; exactly one subject form reaches Wolfram, and the success
 * notice is shown only after the service confirms the report.
 */
bool cobalt_session_begin_report(const cobalt_report *report);

/*
 * Muted and blocked accounts: fetch the list, and remove a row from it.
 *
 * Unlike begin_mute/begin_block above, these always undo — every row on
 * either list is, by definition, already muted or blocked, so there is no
 * toggle direction to read off a loaded profile. `did` is enough to unmute;
 * unblocking additionally needs the row's own block record URI, since
 * wf_agent_unblock takes a record rather than a subject.
 */
bool cobalt_session_begin_muted_list(bool paging);
bool cobalt_session_begin_blocked_list(bool paging);
bool cobalt_session_begin_unmute_actor(const char *did);
bool cobalt_session_begin_unblock_actor(const char *record_uri, const char *did);

const cobalt_actor_list *cobalt_session_muted_list(void);
const cobalt_actor_list *cobalt_session_blocked_list(void);

/*
 * Who follows `actor` / who `actor` follows (DID or handle). A fresh call
 * empties the held list first, so a different account's list is never shown
 * while the new one loads; paging appends to the list for the same actor.
 */
bool cobalt_session_begin_followers(const char *actor, bool paging);
bool cobalt_session_begin_following(const char *actor, bool paging);

/* Fetch the signed-in account's follows, up to COBALT_LIVE_DIDS_MAX, into the
 * session's live follow set. A job, so it never runs on the frame loop; the
 * result is read back with cobalt_session_live_follows_copy(). */
bool cobalt_session_begin_live_follows(void);
struct cobalt_live_follows;
void cobalt_session_live_follows_copy(struct cobalt_live_follows *out);

/* Who liked or reposted the post at `uri` (app.bsky.feed.getLikes /
 * getRepostedBy). Results land in the shared likes list exposed by
 * cobalt_session_likes_list(); the two share one list because only one is
 * on screen at a time, same rule as followers/following. */
bool cobalt_session_begin_likes(const char *uri, bool paging);
bool cobalt_session_begin_reposted_by(const char *uri, bool paging);

/* The likes/reposted-by list as last fetched; never NULL. */
const cobalt_actor_list *cobalt_session_likes_list(void);
const cobalt_actor_list *cobalt_session_followers_list(void);
const cobalt_actor_list *cobalt_session_following_list(void);
const char *cobalt_session_follow_list_actor(void);

/*
 * Actor search (app.bsky.actor.searchActors). `query` is a handle/display-name
 * fragment, not a post query — Cobalt does not implement post search. A fresh
 * (non-paging) call replaces the held results; paging appends, same as the
 * muted/blocked lists above.
 */
bool cobalt_session_begin_search_actors(const char *query, bool paging);
const cobalt_actor_list *cobalt_session_search_results(void);

/*
 * Curated lists (app.bsky.graph.list). Read-only — see atproto/curated_lists.h.
 * `cobalt_session_begin_lists` fetches the signed-in account's own lists;
 * `cobalt_session_begin_list_members` fetches one list's members by its AT
 * URI. A fresh (non-paging) call replaces the held results; paging appends.
 */
bool cobalt_session_begin_lists(bool paging);
const cobalt_list_summary_list *cobalt_session_lists(void);

#define COBALT_SAVED_FEEDS_MAX 16

typedef struct {
   int count;
   struct {
      char label[COBALT_POST_NAME_MAX];
      char uri[COBALT_POST_URI_MAX];
   } feeds[COBALT_SAVED_FEEDS_MAX];
} cobalt_saved_feeds;

/* The account's saved custom feeds (getPreferences + getFeedGenerators).
 * Empty until cobalt_session_begin_saved_feeds() has completed. */
const cobalt_saved_feeds *cobalt_session_saved_feeds(void);
bool cobalt_session_begin_saved_feeds(void);
bool cobalt_session_begin_list_members(const char *list_uri, bool paging);

/* Set one content-label preference: `label` is a label identifier (for example
 * "porn") with `visibility` "hide", "warn" or "ignore"; or `label` is "adult"
 * with `visibility` "on" or "off" for the adult-content switch. Only that one
 * preference is written. On failure the account keeps its previous value, and
 * the label context is left as it was. */
bool cobalt_session_begin_label_pref(const char *label, const char *visibility);

/* Create or edit a list's name, description and purpose. Names are required;
 * an empty description clears it. Editing replaces the whole record, keeping
 * its createdAt. */
bool cobalt_session_begin_list_create(const char *name, const char *description,
                                      const char *purpose);
bool cobalt_session_begin_list_update(const char *list_uri, const char *name,
                                      const char *description,
                                      const char *purpose);

/* Add an account to a list, or remove the member record at `list_item_uri`.
 * `subject` may be a handle or a DID; Wolfram resolves the handle. */
bool cobalt_session_begin_list_add_member(const char *list_uri, const char *subject);
bool cobalt_session_begin_list_remove_member(const char *list_item_uri);

/* The listitem record URI for a member row in cobalt_session_list_members(),
 * or "" when the row has none. Valid until the next member fetch. */
const char *cobalt_session_list_member_uri(int index);
const cobalt_actor_list *cobalt_session_list_members(void);

/*
 * Starter packs. A fresh call fetches the pack record and the first page of
 * its members; paging fetches the next member page from the pack's list. Both
 * results are bounded by the fixed actor window and eight feed references.
 */
bool cobalt_session_begin_starter_pack(const char *pack_uri, bool paging);
const cobalt_starter_pack *cobalt_session_starter_pack(void);
const cobalt_actor_list *cobalt_session_starter_pack_members(void);

/*
 * Guard for the shared snapshots above.
 *
 * The worker mutates the feed, thread, notification list and profile in place
 * while the UI is drawing them — that is the whole point of applying an
 * interaction locally rather than refetching. Without this the UI can read a
 * counts line mid-rewrite, which is not a one-frame flicker: the text cache
 * keys on string contents, so a torn read gets stored under the wrong key and
 * renders wrongly until it is evicted.
 *
 * The lock is never held across network I/O, so a screen blocks on it for the
 * length of a memcpy at worst. It is reentrant (SDL mutexes are), so the
 * accessors that take it internally are safe to call while it is held.
 *
 * Bracket the whole of update-and-draw, not each accessor.
 */
void cobalt_session_lock(void);
void cobalt_session_unlock(void);

/*
 * True exactly once per completed request, handing back its outcome. Call it
 * every frame; it never blocks on the network.
 */
bool cobalt_session_poll(cobalt_job_result *out);

/* --- pure helpers (unit tested on the host, see tests/) --- */

/*
 * Turn what someone typed on a games console keyboard into a service URL:
 * trims surrounding whitespace, adds the https:// scheme when it is missing,
 * drops a trailing slash, and substitutes the default PDS for empty input.
 * Returns false (leaving `out` empty) if the result would not fit.
 */
bool cobalt_session_normalise_service(const char *input, char *out, size_t out_size);

/* The service used when the user does not name one. */
const char *cobalt_session_default_service(void);
const char *cobalt_session_entry_service(const char *typed);

#ifdef __cplusplus
}
#endif
