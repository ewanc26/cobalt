#pragma once

/*
 * The timeline, in a shape the UI can draw.
 *
 * Wolfram hands back `wf_agent_feed_list`, which keeps `record`, `embed` and
 * `reason` as owned cJSON subtrees so it stays bounded whatever a PDS sends.
 * That is the right choice for an SDK and the wrong one for a render loop: the
 * UI would be walking JSON on every frame, and AGENTS.md §9 asks for no
 * allocation on that path at all.
 *
 * So a fetch flattens the list once, into fixed-size structs with everything
 * already formatted — relative timestamp, counts, repost attribution. Drawing a
 * frame then touches nothing but plain char arrays. Fixed sizes rather than
 * heap strings for the same reason: one allocation for the whole feed, and no
 * way for a hostile display name to make the client allocate unboundedly.
 *
 * Text that does not fit is truncated on a UTF-8 boundary. Post content is
 * arbitrary user input in any script (§5), so a truncation that split a
 * multi-byte sequence would render as tofu.
 */

#include "util/clock.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * One screen shows three posts; this holds enough for a long scroll without a
 * refetch, at a few hundred KB for the whole feed (including embedded image
 * and link-card metadata below — no pixels, just URLs and short strings; the
 * pixels live in ui/imagecache.c's bounded texture cache instead). The Wii U
 * has room for far more, but a bigger window mostly buys memory pressure
 * during rendering.
 */
#define COBALT_FEED_MAX_POSTS 60

#define COBALT_POST_TEXT_MAX   1024
#define COBALT_POST_NAME_MAX    96
#define COBALT_POST_URI_MAX    192
#define COBALT_POST_CID_MAX     96
#define COBALT_POST_META_MAX    96
#define COBALT_CURSOR_MAX      256

/*
 * Long enough for the CDN URLs Bluesky serves avatars from, which run to about
 * 130 bytes, with room for a self-hosted PDS that is less terse. Sized to match
 * COBALT_IMAGECACHE_URL_MAX: truncating here would produce a URL that fetches
 * the wrong image or nothing at all, and either is worse than the placeholder.
 */
#define COBALT_POST_AVATAR_MAX 256

/*
 * Image embeds and link cards.
 *
 * `app.bsky.embed.images` allows up to four images per post, and a gallery
 * embed can carry more; Cobalt draws the first four of either. Both this and
 * the link-card fields below are read straight from the view's already-
 * resolved CDN URLs (`thumb`/`thumbnail`, `external.thumb`) — the view shape
 * carries no blob refs to reconstruct, unlike a record fetched directly from a
 * repo.
 */
#define COBALT_POST_IMAGES_MAX     4
#define COBALT_POST_THUMB_MAX    256
#define COBALT_POST_ALT_MAX      160
#define COBALT_POST_LINK_TITLE_MAX 96
#define COBALT_POST_LINK_DESC_MAX 192
#define COBALT_POST_LINK_URI_MAX  256

typedef struct {
   char thumb[COBALT_POST_THUMB_MAX];

   /*
    * The author's own description of the image. This is the accessibility
    * affordance available on this platform for image content — the Wii U has
    * no screen reader for homebrew to hand it to instead, so the card draws
    * it directly (see cobalt_postcard_draw). Empty when the author set none,
    * which is legitimate and common; not every image embed carries alt text.
    */
   char alt[COBALT_POST_ALT_MAX];

   /*
    * From the embed's own aspectRatio, not the decoded texture — that arrives
    * later, off the frame loop, and a card's height has to be known before
    * then or every image would cause the scroll list to jump as it settles.
    * Zero when the view sent none, which callers treat as "unknown".
    */
   int aspect_w;
   int aspect_h;
} cobalt_post_image;

typedef struct {
   /* Empty uri means the post carries no link card, unless `video` is set: a
    * video's poster frame is drawn on the same card (title "Video", the alt
    * text as the description) with no address to show. */
   bool video;
   /* A video's HLS playlist, empty when absent. Its duration is not known
    * here: the poster looks it up when drawn (ui/videoduration.h), so the
    * playlist is only fetched for a video that is on screen. */
   char video_playlist[COBALT_POST_LINK_URI_MAX];
   char uri[COBALT_POST_LINK_URI_MAX];
   char title[COBALT_POST_LINK_TITLE_MAX];
   char description[COBALT_POST_LINK_DESC_MAX];
   char thumb[COBALT_POST_THUMB_MAX];
   /* Minutes, from an external view's `readingTime`; 0 when the view did not
    * carry one. Only articles and similar long-form sources set it. */
   int reading_time;
   /* The publication or site behind an enhanced external card, from
    * `external.source.title`; empty when absent. Drawn in place of the bare
    * host so a Standard.site article names its publication. */
   char source_title[COBALT_POST_NAME_MAX];

   /* The first `external.associatedRefs` record, empty for a plain link. This
    * is the canonical record `app.bsky.embed.getEmbedExternalView` resolves;
    * without it there is no richer article/gallery/livestream card to ask for,
    * so atproto/external_card.c leaves the plain card alone. */
   char canonical_uri[COBALT_POST_URI_MAX];
} cobalt_post_link;

#define COBALT_POST_QUOTE_TEXT_MAX 256

/*
 * The post a quote post embeds, flattened to what a nested card draws. `present`
 * is false for a blocked, deleted or detached quote, which keeps its "[quote]"
 * note rather than drawing an empty box.
 */
typedef struct {
   int present;
   char author[COBALT_POST_NAME_MAX];
   char handle[COBALT_POST_NAME_MAX];
   char text[COBALT_POST_QUOTE_TEXT_MAX];
} cobalt_post_quote;

/* A rich-text facet (app.bsky.richtext.facet): a byte range of the post text
 * that is a link, a mention or a hashtag. Offsets are UTF-8 bytes into `text`. */
#define COBALT_POST_FACETS_MAX 16
typedef enum {
   COBALT_FACET_LINK,
   COBALT_FACET_MENTION,
   COBALT_FACET_TAG,
} cobalt_facet_kind;

typedef struct {
   cobalt_facet_kind kind;
   int start;
   int end;
   char target[96];   /* mention DID, link URI (cut to fit) or tag text */
} cobalt_post_facet;

/*
 * What a post's content labels make a card do, decided once by
 * atproto/labels.c from Wolfram's moderation engine. Zeroed means "nothing":
 * a post with no labels, or one whose labels the account ignores.
 */
typedef enum {
   COBALT_MOD_NONE = 0,
   COBALT_MOD_BLUR_MEDIA,    /* text shown; images and link thumbnails covered */
   COBALT_MOD_BLUR_CONTENT,  /* the whole post behind a cover */
   COBALT_MOD_FILTER,        /* dropped from lists altogether */
} cobalt_mod_action;

#define COBALT_POST_MOD_REASON_MAX 48
#define COBALT_POST_MOD_UNSUPPORTED_MAX 64

typedef struct {
   unsigned char action;   /* cobalt_mod_action */
   /* The cover cannot be lifted: an adult label with adult content off, or a
    * moderator's !hide. */
   bool no_override;
   char reason[COBALT_POST_MOD_REASON_MAX];
   /* Label values Cobalt was given but has no definition for, comma
    * separated, so they are named on the card rather than silently dropped.
    * Empty when there are none. */
   char unsupported[COBALT_POST_MOD_UNSUPPORTED_MAX];
} cobalt_post_mod;

typedef struct {
   char author[COBALT_POST_NAME_MAX];   /* display name, or the handle */
   char handle[COBALT_POST_NAME_MAX];   /* always the handle, with a leading @ */

   /*
    * Where the author's avatar lives, empty when they have not set one. Only a
    * URL: fetching and decoding happen in ui/imagecache.c, off the frame loop,
    * and the card draws a lettered placeholder until one arrives.
    */
   char avatar[COBALT_POST_AVATAR_MAX];

   char text[COBALT_POST_TEXT_MAX];
   cobalt_post_facet facets[COBALT_POST_FACETS_MAX];
   int facet_count;
   char age[COBALT_RELATIVE_MAX];       /* "3h" */
   char meta[COBALT_POST_META_MAX];     /* "12 replies · 30 reposts · 88 likes" */

   /* Empty unless the post is in the feed because someone reposted it. */
   char reposted_by[COBALT_POST_NAME_MAX];

   /* An author's pinned post, shown first on their profile. */
   bool pinned;

   /*
    * A short note standing in for content Cobalt cannot draw — "[video]",
    * "[quote]", "[quote + media]". Showing a marker is a deliberate choice
    * over dropping the embed silently: a post that is only an image would
    * otherwise render as a blank card with no explanation. Left empty for an
    * `images` or `external` embed once `images`/`link` below actually carries
    * it — the drawn thumbnail or link card is the explanation at that point,
    * and repeating "[image]" beside it would only be clutter.
    */
   char embed_note[32];

   /* Populated for an `app.bsky.embed.images` or `app.bsky.embed.gallery`
    * embed, or the image/gallery half of a `recordWithMedia` one. image_count
    * is 0 for any other embed. */
   cobalt_post_image images[COBALT_POST_IMAGES_MAX];
   int image_count;

   /* Populated for an `app.bsky.embed.external` embed, or the external half
    * of a `recordWithMedia` one, including an enhanced view's reading time and
    * source publication. link.uri[0] == '\0' otherwise. */
   cobalt_post_link link;

   /* Populated for an `app.bsky.embed.record` or `recordWithMedia` embed whose
    * record is a viewable post. */
   cobalt_post_quote quote;

   /*
    * Raw counts as well as the formatted line, because an interaction updates
    * them locally before the server has been asked again — reformatting needs
    * the numbers back.
    */
   int reply_count;
   int repost_count;
   int like_count;

   /*
    * The viewer's own like/repost record URIs, empty when they have not done
    * either. These are what an "unlike" deletes, so they are the difference
    * between an interaction being reversible and not.
    */
   char viewer_like[COBALT_POST_URI_MAX];
   char viewer_repost[COBALT_POST_URI_MAX];

   /* Private bookmark state. Bookmarks are a boolean on the viewer, not a
    * record URI like likes and reposts, so the post menu only needs to know
    * which verb to send. */
   bool bookmarked;

   /* Kept for interactions and thread view, not drawn. */
   char uri[COBALT_POST_URI_MAX];
   char cid[COBALT_POST_CID_MAX];

   /*
    * The conversation this post belongs to. A reply record must name both its
    * parent and the thread root; getting the root wrong produces a reply that
    * every other client renders in the wrong place. When the post is itself a
    * root these mirror uri/cid, so a caller never has to special-case it.
    */
   char root_uri[COBALT_POST_URI_MAX];
   char root_cid[COBALT_POST_CID_MAX];

   cobalt_post_mod mod;

   bool following_author;   /* the reader follows who wrote it */
} cobalt_post;

typedef struct {
   cobalt_post posts[COBALT_FEED_MAX_POSTS];
   int count;

   /* Paging cursor from the last response. Empty when the server indicated
    * there is nothing further. */
   char cursor[COBALT_CURSOR_MAX];
   bool has_more;
} cobalt_feed;

/*
 * A post and its surrounding conversation.
 *
 * Flattened from Wolfram's recursive node tree into a list with an indent
 * level per row, because that is what a scrolling list can draw and what the
 * D-pad can move through. The tree shape is preserved only as far as the
 * indent conveys it — beyond a few levels the GamePad runs out of width, so
 * deeper replies are pinned at the maximum indent rather than disappearing.
 */
#define COBALT_THREAD_MAX_POSTS 40
#define COBALT_THREAD_MAX_DEPTH 4

typedef struct {
   cobalt_post posts[COBALT_THREAD_MAX_POSTS];
   unsigned char depth[COBALT_THREAD_MAX_POSTS];
   int count;

   /* Index of the post the thread was opened on, so the view can start there
    * rather than at the top of a long ancestor chain. */
   int focus;

   /* Set when the conversation did not fit. Shown to the user: a thread that
    * silently stops looks like the end of the conversation. */
   bool truncated;
} cobalt_thread;

/* Drop every post. Does not touch the cursor. */
void cobalt_feed_reset(cobalt_feed *feed);

void cobalt_thread_reset(cobalt_thread *thread);

/*
 * Whether `uri` is a record in `did`'s own repository (at://<did>/...). This
 * is how a post is known to be the viewer's own: the feed view carries no
 * author DID, but the URI always does.
 */
bool cobalt_post_uri_is_by(const char *uri, const char *did);

/*
 * The root of the conversation `post` belongs to: its own reply root when the
 * record carried one, otherwise its own URI (a top-level post is its own
 * thread). Muting a thread is a server call about the root, not about the row
 * the menu was opened on, so the selection is kept here and host-tested.
 */
const char *cobalt_post_thread_root(const cobalt_post *post);

/*
 * Drop every row showing `uri` — a timeline can hold the same post more than
 * once, as an original and as someone's repost of it. Returns how many were
 * removed. Used after a delete, so the post leaves the screen without a
 * refetch.
 */
int cobalt_feed_remove_post(cobalt_feed *feed, const char *uri);

/*
 * Put `post` first and mark it pinned, dropping any other row for the same
 * URI so it is not shown twice. Returns false (and changes nothing) when
 * `post` has no URI.
 */
bool cobalt_feed_prepend_pinned(cobalt_feed *feed, const cobalt_post *post);

/*
 * Bring a list cursor back into range after the list may have shrunk.
 *
 * Every list screen needs this and none of them can derive it from the scroll
 * maths, which only ever raises `scroll` to meet `selected` and so cannot
 * recover from a cursor past the end — the symptom is a screen that draws
 * nothing and takes one press of UP per row to escape. Shared rather than
 * repeated four times, and pure so it can be tested.
 *
 * `selected` lands on the last row, or -1 for an empty list, which callers
 * already guard before indexing.
 */
void cobalt_list_clamp(int *selected, int *scroll, int count);

/*
 * Whether a screen should ask for another page.
 *
 * Not simply `has_more`: the window is fixed, so once it is full every further
 * page appends nothing while the server still returns a cursor. A screen that
 * auto-pages on reaching the last row would then request forever, holding the
 * worker busy so no interaction ever ran.
 */
bool cobalt_feed_can_page(const cobalt_feed *feed);

/*
 * Apply a like or repost locally, without refetching.
 *
 * Interactions are reflected immediately and reconciled by the next refresh,
 * which is what every other client does and what makes a button on a console
 * feel connected to anything. `record_uri` is the created record's URI, or
 * NULL when undoing. Returns false if the post is no longer in the feed —
 * a refresh can replace it while the request is in flight.
 */
bool cobalt_feed_apply_like(cobalt_feed *feed, const char *post_uri,
                            const char *record_uri);
bool cobalt_feed_apply_repost(cobalt_feed *feed, const char *post_uri,
                              const char *record_uri);

/* Apply a bookmark toggle locally. Every loaded copy of the post moves with
 * it, so the menu says the same thing on the timeline, a profile and a thread. */
bool cobalt_feed_apply_bookmark(cobalt_feed *feed, const char *post_uri,
                                bool bookmarked);
bool cobalt_thread_apply_bookmark(cobalt_thread *thread, const char *post_uri,
                                  bool bookmarked);

/* The same, for a loaded thread. A post is frequently on screen in both the
 * feed and a thread at once, and both copies have to move together. */
bool cobalt_thread_apply_like(cobalt_thread *thread, const char *post_uri,
                              const char *record_uri);
bool cobalt_thread_apply_repost(cobalt_thread *thread, const char *post_uri,
                                const char *record_uri);

/*
 * Copy `text` into `out`, truncating on a UTF-8 boundary and appending an
 * ellipsis if it did not fit. Exposed for testing — the truncation rule is the
 * part worth pinning down, since it runs over arbitrary post content.
 */
void cobalt_feed_copy_text(char *out, size_t out_size, const char *text);

/*
 * Build the counts line. Zero counts are omitted rather than shown as "0
 * replies", which is how every other client reads and keeps the line short on
 * a GamePad. Produces an empty string when a post has no engagement at all.
 */
void cobalt_feed_format_counts(char *out, size_t out_size, int replies,
                               int reposts, int likes);

/*
 * Map an embed's `$type` to the short note above. Returns an empty string for
 * an unrecognised type rather than guessing, so a new embed kind shows as
 * nothing rather than as the wrong thing.
 */
const char *cobalt_feed_embed_note(const char *type);

/*
 * Record the quoted post on `post`, truncating long text like any post text, and
 * drop the "[quote]" note: the drawn card replaces it. Other notes, such as
 * "[quote + media]", are left alone.
 */
void cobalt_feed_set_quote(cobalt_post *post, const char *display_name,
                           const char *handle, const char *text);

/*
 * A short host to show under a link card — "bsky.app" rather than the full
 * "https://bsky.app/profile/...", which would not fit a GamePad card and
 * tells the user nothing the full URI doesn't. Strips scheme, userinfo, port,
 * path and a leading "www.". Empty output for an empty or schemeless-looking
 * URI. Pure string handling, exposed for testing the same way
 * cobalt_feed_copy_text is.
 */
/* True when the post has a card to draw: a link, or a video's poster. */
bool cobalt_post_has_card(const cobalt_post *post);
void cobalt_feed_link_domain(const char *uri, char *out, size_t out_size);

#ifdef COBALT_HAS_WOLFRAM
/*
 * Flatten a Wolfram feed list onto the end of `feed`, stopping at
 * COBALT_FEED_MAX_POSTS. Returns how many posts were actually appended, which
 * is how the caller learns the window is full.
 *
 * Forward-declared rather than including <wolfram/feed_typed.h>, so this header
 * stays usable from a build without the SDK — and so the UI, which includes it
 * to draw, never pulls in the SDK's headers at all.
 */
struct wf_agent_feed_list;
int cobalt_feed_append_from_wolfram(cobalt_feed *feed,
                                    const struct wf_agent_feed_list *list,
                                    int64_t now);

/* Flatten a searchPosts page onto `feed`; `next_cursor` is the page's cursor
 * (NULL or empty means no further page). Returns how many posts were added. */
struct wf_agent_post_list;
int cobalt_feed_append_posts_from_wolfram(cobalt_feed *feed,
                                          const struct wf_agent_post_list *list,
                                          const char *next_cursor, int64_t now);

/* Resolve a page of bookmarks into post rows, keeping the server's bookmark
 * order even though getPosts may return the views in any order. A bookmarked
 * post that is now blocked or deleted simply has no view and is skipped; the
 * bookmark cursor still advances past it. */
struct wf_bookmark_list;
int cobalt_feed_append_bookmarks_from_wolfram(cobalt_feed *feed,
                                              const struct wf_bookmark_list *bookmarks,
                                              const struct wf_agent_post_list *posts,
                                              int64_t now);

/* Fetch result of getPosts for one pinned post; prepends it via
 * cobalt_feed_prepend_pinned. Returns whether a post was added. */
struct wf_agent_post_list;
bool cobalt_feed_pin_from_wolfram(cobalt_feed *feed,
                                  const struct wf_agent_post_list *list,
                                  int64_t now);

/* Flatten a getPostThread tree. Ancestors first, then the requested post
 * (recorded in `focus`), then replies depth-first. */
struct wf_agent_thread;
void cobalt_thread_from_wolfram(cobalt_thread *out,
                                const struct wf_agent_thread *src, int64_t now);
#endif

#ifdef __cplusplus
}
#endif
