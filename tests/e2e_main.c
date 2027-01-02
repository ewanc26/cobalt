/*
 * Host end-to-end: drives the real session worker and Wolfram against mock PDS
 * servers on localhost, through the same entry points the UI uses. Covers
 * sign-in (app password and OAuth), the timeline, post search and custom feeds,
 * notifications and their paging, direct messages, groups and their join
 * requests, and the failure paths that keep the last good page. Not run by
 * `make test`; see `make e2e`.
 */
#include "app/chat_thread.h"
#include "app/messages.h"
#include "atproto/prefs.h"
#include <cJSON.h>
#include "atproto/labels.h"
#include "ui/postcard.h"
#include "atproto/session.h"
#include "atproto/oauth_ops.h"
#include "app/signin.h"
#include "cache/session_store.h"
#include "util/entropy.h"
#include "util/rng.h"
#include <wolfram/agent.h>
#include <wolfram/oauth_pairing.h>
#include <dlfcn.h>
#include "atproto/feeds.h"
#include "input/input.h"
#include "../../wolfram/test/mock_pds.h"
#include "util/paths.h"
#include "util/userdata.h"

void cobalt_test_set_root(const char *path);

/* The app's calls resolve here ahead of Wolfram's library, so what it asked for
 * can be seen. A host libcurl has no hook, hence the default answer. */
static wf_tls_rng_fn s_client_rng;
static unsigned s_client_rng_calls;
static const wf_xrpc_client *s_rng_client;
static bool s_paired_as_set_up;
static wf_status s_client_rng_status = WF_ERR_UNSUPPORTED;

wf_status
wf_xrpc_client_set_tls_rng(wf_xrpc_client *client, wf_tls_rng_fn fn, void *userdata)
{
   (void) userdata;
   s_rng_client = client;
   s_client_rng = fn;
   s_client_rng_calls++;
   return s_client_rng_status;
}

/* Notes whether the client that pairs is the one that was set up, then hands on
 * to Wolfram's own pairing. */
wf_status
wf_oauth_pair_run(wf_xrpc_client *client, const char *handle,
                  const wf_oauth_pair_hooks *hooks, wf_oauth_pair_poll *out)
{
   wf_status (*real)(wf_xrpc_client *, const char *, const wf_oauth_pair_hooks *,
                     wf_oauth_pair_poll *);
   *(void **) &real = dlsym(RTLD_NEXT, "wf_oauth_pair_run");
   s_paired_as_set_up = client == s_rng_client && s_client_rng == cobalt_rng_mbedtls;
   return real ? real(client, handle, hooks, out) : WF_ERR_UNSUPPORTED;
}

static int
refuse_all_renames(const char *from, const char *to)
{
   (void) from;
   (void) to;
   return -1;
}
#include <wolfram/actor_prefs_typed.h>
#include <wolfram/feed_typed.h>
#include <wolfram/labeler_typed.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures, checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; \
   printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_STR(a, b) do { checks++; if (strcmp((a), (b)) != 0) { failures++; \
   printf("FAIL %s:%d \"%s\" != \"%s\"\n", __FILE__, __LINE__, (a), (b)); } } while (0)

static bool
wait_job(cobalt_job_result *r)
{
   for (int i = 0; i < 2000; i++) {
      if (cobalt_session_poll(r)) return true;
      SDL_Delay(5);
   }
   return false;
}

static const char *
post_json(const char *n, const char *text)
{
   static char buf[4][1024];
   static int k;
   char *b = buf[k++ & 3];
   snprintf(b, 1024,
      "{\"uri\":\"at://did:plc:abc/app.bsky.feed.post/%s\",\"cid\":\"bafy%s\","
      "\"author\":{\"did\":\"did:plc:abc\",\"handle\":\"ewancroft.uk\","
      "\"displayName\":\"Ewan\"},\"record\":{\"$type\":\"app.bsky.feed.post\","
      "\"text\":\"%s\",\"createdAt\":\"2026-10-01T10:00:00.000Z\"},"
      "\"indexedAt\":\"2026-10-01T10:00:00.000Z\"}", n, n, text);
   return b;
}

/* Muted-word matching is Wolfram's wf_mod_match_mute_words; these pin the
 * behaviour Cobalt relies on, so a Wolfram change that breaks it shows here. */
static void
test_muted_words(void)
{
   cobalt_prefs p;
   const char *tags[] = {"Spoilers"};

   cobalt_prefs_clear(&p);
   CHECK(!cobalt_prefs_text_is_muted(&p, "anything", NULL, 0));
   CHECK(wf_muted_list_add(&p.muted, "cat", true, false, false, NULL));
   CHECK(cobalt_prefs_text_is_muted(&p, "I like my Cat.", NULL, 0));
   CHECK(cobalt_prefs_text_is_muted(&p, "cat", NULL, 0));
   CHECK(!cobalt_prefs_text_is_muted(&p, "a category of things", NULL, 0));
   CHECK(!cobalt_prefs_text_is_muted(&p, "concatenate", NULL, 0));

   cobalt_prefs_clear(&p);
   CHECK(wf_muted_list_add(&p.muted, "good morning", true, false, false, NULL));
   CHECK(cobalt_prefs_text_is_muted(&p, "oh, GOOD MORNING all", NULL, 0));
   CHECK(!cobalt_prefs_text_is_muted(&p, "good evening", NULL, 0));

   cobalt_prefs_clear(&p);
   CHECK(wf_muted_list_add(&p.muted, "#spoilers", false, true, false, NULL));
   CHECK(cobalt_prefs_text_is_muted(&p, "text", tags, 1));
   CHECK(!cobalt_prefs_text_is_muted(&p, "spoilers in text", NULL, 0));

   /* And through the feed filter, which is what the timeline calls. */
   static cobalt_feed feed;
   memset(&feed, 0, sizeof(feed));
   cobalt_prefs_clear(&p);
   CHECK(wf_muted_list_add(&p.muted, "ban", true, false, false, NULL));
   for (int i = 0; i < 4; i++) snprintf(feed.posts[i].text, sizeof(feed.posts[i].text), "post %d", i);
   snprintf(feed.posts[1].text, sizeof(feed.posts[1].text), "a BAN here");
   feed.count = 4;
   CHECK(cobalt_prefs_filter_feed(&p, &feed, 1, false) == 1);
   CHECK(feed.count == 3);
   CHECK(strcmp(feed.posts[1].text, "post 2") == 0);
}

/* Content labels: Wolfram's engine decides, atproto/labels.c flattens the
 * decision onto the post, and the card draws the cover. */
static const char *
labelled_item(const char *n, const char *post_labels, const char *author_labels)
{
   static char buf[8][1024];
   static int k;
   char *b = buf[k++ & 7];
   snprintf(b, 1024,
      "{\"post\":{\"uri\":\"at://did:plc:author/app.bsky.feed.post/%s\",\"cid\":\"bafy%s\","
      "\"author\":{\"did\":\"did:plc:author\",\"handle\":\"a.test\"%s%s},"
      "\"record\":{\"$type\":\"app.bsky.feed.post\",\"text\":\"post %s\","
      "\"createdAt\":\"2026-10-01T10:00:00.000Z\"},%s%s"
      "\"indexedAt\":\"2026-10-01T10:00:00.000Z\"}}",
      n, n, author_labels ? ",\"labels\":" : "", author_labels ? author_labels : "",
      n, post_labels ? "\"labels\":" : "", post_labels ? post_labels : "");
   return b;
}

#define BSKY_MOD "did:plc:ar7c4by46qjdydhdevvrndac"
#define LBL(src, val) "{\"src\":\"" src "\",\"uri\":\"at://x\",\"val\":\"" val "\"}"

static void
fill_labelled_feed(cobalt_feed *feed)
{
   char json[8192];
   snprintf(json, sizeof json, "{\"feed\":[%s,%s,%s,%s,%s,%s,%s]}",
      labelled_item("0", NULL, NULL),
      labelled_item("1", "[" LBL("did:plc:author", "porn") "],", NULL),
      labelled_item("2", "[" LBL(BSKY_MOD, "graphic-media") "],", NULL),
      labelled_item("3", "[" LBL(BSKY_MOD, "!hide") "],", NULL),
      labelled_item("4", "[" LBL(BSKY_MOD, "made-up") "," LBL("did:plc:stranger", "porn") "],", NULL),
      labelled_item("5", "[{\"src\":7},\"junk\"],", NULL),
      labelled_item("6", NULL, "[" LBL(BSKY_MOD, "!warn") "]"));
   wf_agent_feed_list list;
   memset(&list, 0, sizeof(list));
   CHECK(wf_agent_parse_feed(json, strlen(json), &list) == WF_OK);
   memset(feed, 0, sizeof(*feed));
   CHECK(cobalt_feed_append_from_wolfram(feed, &list, 0) == 7);
   wf_agent_feed_list_free(&list);
}

static void
test_labels(void)
{
   static cobalt_feed feed;
   static cobalt_post shown;

   /* The safe default: adult content off, Bluesky's labeler counted. */
   cobalt_labels_reset();
   CHECK(!cobalt_labels_adult_enabled());
   fill_labelled_feed(&feed);
   CHECK(feed.count == 7);

   CHECK(feed.posts[0].mod.action == COBALT_MOD_NONE);
   CHECK(!cobalt_postcard_covered(&feed.posts[0]));

   /* An author's own porn label, adult content off: the adult gate forces
    * "hide", which in a list means the post is dropped, as upstream does. */
   CHECK(feed.posts[1].mod.action == COBALT_MOD_FILTER);
   CHECK_STR(feed.posts[1].mod.reason, "Adult content");

   /* graphic-media from the moderation labeler is adult-only too. */
   CHECK(feed.posts[2].mod.action == COBALT_MOD_FILTER);
   CHECK_STR(feed.posts[2].mod.reason, "Graphic media");

   CHECK(feed.posts[3].mod.action == COBALT_MOD_FILTER);
   CHECK(feed.posts[3].mod.no_override);
   CHECK_STR(feed.posts[3].mod.reason, "Hidden by moderators");

   /* Unknown value from a counted labeler is named; a stranger's label is not
    * a label the account sees at all. */
   CHECK(feed.posts[4].mod.action == COBALT_MOD_NONE);
   CHECK_STR(feed.posts[4].mod.unsupported, "made-up");
   cobalt_postcard_cover(&feed.posts[4], &shown);
   CHECK(strstr(shown.text, "post 4") != NULL);
   CHECK(strstr(shown.text, "Labelled made-up") != NULL);

   /* Malformed label items are skipped, not trusted and not fatal. */
   CHECK(feed.posts[5].mod.action == COBALT_MOD_NONE);
   CHECK(feed.posts[5].mod.unsupported[0] == '\0');

   /* A moderator's !warn on the account covers its posts, and can be lifted. */
   CHECK(feed.posts[6].mod.action == COBALT_MOD_BLUR_CONTENT);
   CHECK(!feed.posts[6].mod.no_override);
   CHECK_STR(feed.posts[6].mod.reason, "Content warning");

   /* Covers: the whole post for content, only media for media. */
   cobalt_postcard_reveal(NULL);
   CHECK(cobalt_postcard_covered(&feed.posts[6]));
   CHECK(cobalt_postcard_can_reveal(&feed.posts[6]));
   cobalt_postcard_cover(&feed.posts[6], &shown);
   CHECK_STR(shown.text, "Content warning. A: show it.");
   cobalt_postcard_reveal(feed.posts[6].uri);
   CHECK(!cobalt_postcard_covered(&feed.posts[6]));
   cobalt_postcard_cover(&feed.posts[6], &shown);
   CHECK_STR(shown.text, "post 6");
   /* Revealing another post covers this one again. */
   cobalt_postcard_reveal(feed.posts[0].uri);
   CHECK(cobalt_postcard_covered(&feed.posts[6]));

   /* no_override ignores a reveal. */
   cobalt_postcard_reveal(feed.posts[3].uri);
   CHECK(cobalt_postcard_covered(&feed.posts[3]));
   CHECK(!cobalt_postcard_can_reveal(&feed.posts[3]));
   cobalt_postcard_cover(&feed.posts[3], &shown);
   CHECK_STR(shown.text, "Hidden by moderators. Cobalt will not show it.");
   /* A filtered post a list shows anyway (a profile) keeps its cover. */
   cobalt_postcard_reveal(feed.posts[1].uri);
   CHECK(cobalt_postcard_covered(&feed.posts[1]));
   CHECK(!cobalt_postcard_can_reveal(&feed.posts[1]));
   cobalt_postcard_cover(&feed.posts[1], &shown);
   CHECK_STR(shown.text, "Adult content. Cobalt will not show it.");
   CHECK(shown.image_count == 0 && shown.link.uri[0] == '\0');
   cobalt_postcard_reveal(NULL);

   /* The account's preferences: adult content on, graphic media shown, and a
    * hide on sexual. */
   wf_actor_pref_content_label cl[3];
   memset(cl, 0, sizeof(cl));
   cl[0].label = "graphic-media";
   cl[0].visibility = "ignore";
   cl[1].label = "porn";
   cl[1].visibility = "warn";
   cl[2].label = "sexual";
   cl[2].visibility = "not-a-visibility";
   wf_actor_preferences prefs;
   memset(&prefs, 0, sizeof(prefs));
   prefs.adult_content.has_enabled = true;
   prefs.adult_content.enabled = true;
   prefs.content_labels = cl;
   prefs.content_label_count = 3;
   CHECK(cobalt_labels_from_prefs(&prefs));
   CHECK(cobalt_labels_adult_enabled());
   fill_labelled_feed(&feed);
   CHECK(feed.posts[1].mod.action == COBALT_MOD_BLUR_MEDIA);
   CHECK(!feed.posts[1].mod.no_override);
   CHECK(feed.posts[2].mod.action == COBALT_MOD_NONE);
   /* Media covered, text kept, and the cover can be lifted. */
   cobalt_postcard_reveal(NULL);
   CHECK(cobalt_postcard_can_reveal(&feed.posts[1]));
   cobalt_postcard_cover(&feed.posts[1], &shown);
   CHECK(strstr(shown.text, "post 1") == shown.text);
   CHECK(strstr(shown.text, "Adult content: media hidden. A: show it.") != NULL);
   CHECK(shown.image_count == 0);
   CHECK(feed.posts[3].mod.no_override);   /* !hide is not configurable */

   /* A hidden label drops the post from a filtered list. */
   cl[1].visibility = "hide";
   CHECK(cobalt_labels_from_prefs(&prefs));
   fill_labelled_feed(&feed);
   CHECK(feed.posts[1].mod.action == COBALT_MOD_FILTER);
   cobalt_prefs p;
   cobalt_prefs_clear(&p);
   const int before = feed.count;
   CHECK(cobalt_prefs_filter_feed(&p, &feed, 0, false) >= 2);   /* porn and !hide */
   CHECK(feed.count < before);
   for (int i = 0; i < feed.count; i++) {
      CHECK(feed.posts[i].mod.action != COBALT_MOD_FILTER);
   }

   /* Signed out, an author's "hide me from logged-out viewers" applies. */
   {
      char json[2048];
      snprintf(json, sizeof json, "{\"feed\":[%s]}",
               labelled_item("7", NULL, "[" LBL("did:plc:author", "!no-unauthenticated") "]"));
      wf_agent_feed_list list;
      memset(&list, 0, sizeof(list));
      CHECK(wf_agent_parse_feed(json, strlen(json), &list) == WF_OK);
      static cobalt_feed one;
      memset(&one, 0, sizeof(one));
      CHECK(cobalt_feed_append_from_wolfram(&one, &list, 0) == 1);
      CHECK(one.posts[0].mod.action == COBALT_MOD_FILTER);
      wf_agent_feed_list_free(&list);
   }

   /* The accept-labelers value: Bluesky's labeler first, with ;redact, then
    * the account's subscriptions, bounded. */
   {
      wf_actor_preferences lp;
      memset(&lp, 0, sizeof(lp));
      char *subs[25];
      char dids[25][32];
      for (int i = 0; i < 25; i++) {
         snprintf(dids[i], sizeof dids[i], "did:plc:labeler%02d", i);
         subs[i] = dids[i];
      }
      lp.labelers.labelers = subs;
      lp.labelers.labeler_count = 2;
      CHECK(cobalt_labels_from_prefs(&lp));
      char value[2048];
      CHECK(cobalt_labels_accept_value(value, sizeof value) == 3);
      CHECK_STR(value, BSKY_MOD ";redact, did:plc:labeler00, did:plc:labeler01");
      lp.labelers.labeler_count = 25;
      CHECK(cobalt_labels_from_prefs(&lp));
      CHECK(cobalt_labels_accept_value(value, sizeof value) ==
            COBALT_LABELS_ACCEPT_MAX);
      char small[40];
      CHECK(cobalt_labels_accept_value(small, sizeof small) == 1);
      CHECK_STR(small, BSKY_MOD ";redact");
   }

   /* The profile's avatar is decided in the avatar context, from the account's
    * labels and its profile-record labels together. Graphic media covers it
    * (it blurs media, so the account's avatar too); a stranger's label and a
    * profile with no labels never do. Which other labels blur the avatar
    * depends on the global definitions, and is not asserted here. */
   {
      const char *did = "did:plc:author";
      char reason[64];
      cJSON *none = NULL;
      cJSON *gm = cJSON_Parse("[{\"src\":\"" BSKY_MOD "\",\"uri\":\"did:plc:author\",\"val\":\"graphic-media\"}]");
      cJSON *porn = cJSON_Parse("[{\"src\":\"did:plc:author\",\"uri\":\"did:plc:author\",\"val\":\"porn\"}]");
      cJSON *stranger = cJSON_Parse("[{\"src\":\"did:plc:stranger\",\"uri\":\"did:plc:author\",\"val\":\"graphic-media\"}]");
      CHECK(gm && porn && stranger);
      cobalt_labels_reset();
      CHECK(!cobalt_labels_avatar_covered(did, none, reason, sizeof reason));
      CHECK(reason[0] == '\0');
      CHECK(cobalt_labels_avatar_covered(did, gm, reason, sizeof reason));
      CHECK_STR(reason, "Graphic media");
      (void) porn;
      CHECK(!cobalt_labels_avatar_covered(did, stranger, reason, sizeof reason));
      cJSON_Delete(gm);
      cJSON_Delete(porn);
      cJSON_Delete(stranger);
   }

   /* A labeler's own definitions: its custom value is decided by its
    * definition and named by its own English name; before they load, the
    * same value is listed as unsupported. Malformed definitions are skipped. */
   {
      cobalt_labels_reset();
      static cobalt_feed one;
      char json[2048];
      snprintf(json, sizeof json, "{\"feed\":[%s]}",
               labelled_item("8", "[" LBL(BSKY_MOD, "spoiler") "],", NULL));
      wf_agent_feed_list list;
      memset(&list, 0, sizeof(list));
      CHECK(wf_agent_parse_feed(json, strlen(json), &list) == WF_OK);
      memset(&one, 0, sizeof(one));
      CHECK(cobalt_feed_append_from_wolfram(&one, &list, 0) == 1);
      CHECK(one.posts[0].mod.action == COBALT_MOD_NONE);
      CHECK_STR(one.posts[0].mod.unsupported, "spoiler");

      const char *services =
         "{\"views\":[{\"$type\":\"app.bsky.labeler.defs#labelerViewDetailed\","
         "\"uri\":\"at://" BSKY_MOD "/app.bsky.labeler.service/self\",\"cid\":\"c\","
         "\"creator\":{\"did\":\"" BSKY_MOD "\",\"handle\":\"moderation.bsky.app\"},"
         "\"indexedAt\":\"2026-01-01T00:00:00Z\",\"policies\":{\"labelValues\":[\"spoiler\"],"
         "\"labelValueDefinitions\":[{\"identifier\":\"spoiler\",\"severity\":\"inform\","
         "\"blurs\":\"content\",\"defaultSetting\":\"warn\",\"adultOnly\":false,"
         "\"locales\":[{\"lang\":\"de\",\"name\":\"Spoiler (de)\",\"description\":\"x\"},"
         "{\"lang\":\"en\",\"name\":\"Spoilers\",\"description\":\"x\"}]},"
         "{\"severity\":\"alert\",\"blurs\":\"none\",\"locales\":[]}]}}]}";
      wf_labeler_service_list sl;
      memset(&sl, 0, sizeof(sl));
      CHECK(wf_labeler_parse_services(services, strlen(services), &sl) == WF_OK);
      CHECK(cobalt_labels_add_services(&sl) == 1);
      CHECK(cobalt_labels_add_services(&sl) == 0);   /* no duplicates */
      wf_labeler_service_list_free(&sl);

      memset(&one, 0, sizeof(one));
      CHECK(cobalt_feed_append_from_wolfram(&one, &list, 0) == 1);
      CHECK(one.posts[0].mod.action == COBALT_MOD_BLUR_CONTENT);
      CHECK(!one.posts[0].mod.no_override);
      CHECK_STR(one.posts[0].mod.reason, "Spoilers");
      CHECK(one.posts[0].mod.unsupported[0] == '\0');
      wf_agent_feed_list_free(&list);
   }

   /* Absent adult preference reads as off; back to the default for the
    * rest of the run. */
   memset(&prefs, 0, sizeof(prefs));
   CHECK(cobalt_labels_from_prefs(&prefs));
   CHECK(!cobalt_labels_adult_enabled());
   cobalt_labels_reset();
}

/* Signed in (as did:plc:abc), the viewer DID reaches the engine: the
 * logged-out label no longer hides anyone, and the account's own self-labelled
 * post is not filtered from its own view. */
static void
test_labels_signed_in(void)
{
   CHECK_STR(cobalt_session_did(), "did:plc:abc");
   cobalt_labels_reset();
   char own[1024];
   snprintf(own, sizeof own,
      "{\"post\":{\"uri\":\"at://did:plc:abc/app.bsky.feed.post/o\",\"cid\":\"bafyo\","
      "\"author\":{\"did\":\"did:plc:abc\",\"handle\":\"ewancroft.uk\"},"
      "\"record\":{\"$type\":\"app.bsky.feed.post\",\"text\":\"mine\","
      "\"createdAt\":\"2026-10-01T10:00:00.000Z\"},"
      "\"labels\":[" LBL("did:plc:abc", "porn") "],"
      "\"indexedAt\":\"2026-10-01T10:00:00.000Z\"}}");
   char json[4096];
   snprintf(json, sizeof json, "{\"feed\":[%s,%s]}",
            labelled_item("7", NULL, "[" LBL("did:plc:author", "!no-unauthenticated") "]"),
            own);
   wf_agent_feed_list list;
   memset(&list, 0, sizeof(list));
   CHECK(wf_agent_parse_feed(json, strlen(json), &list) == WF_OK);
   static cobalt_feed feed;
   memset(&feed, 0, sizeof(feed));
   CHECK(cobalt_feed_append_from_wolfram(&feed, &list, 0) == 2);
   CHECK(feed.posts[0].mod.action == COBALT_MOD_NONE);
   CHECK(feed.posts[1].mod.action != COBALT_MOD_FILTER);
   printf("own self-labelled post: action %d no_override %d\n",
          feed.posts[1].mod.action, feed.posts[1].mod.no_override);
   wf_agent_feed_list_free(&list);
}

/* --- a counting loopback server for the message request tests ---
 *
 * Wolfram's mock PDS keeps only the last request and keys by NSID, so a test
 * that must say how many accepts were sent needs its own server. Each
 * connection is one request, answered with Connection: close. A route can be
 * held: its request is counted on arrival, and the answer waits until
 * cs_release, which is how a test keeps a job in flight on purpose. */
#define CS_ROUTES 12

typedef struct {
   char nsid[80];
   int status;
   char body[1024];
   char request[1024];   /* the last request body, for argument checks */
   char path[256];       /* its path and query, where a GET cursor arrives */
   int hits;
   bool hold;
} cs_route;

typedef struct {
   int fd;
   int port;
   SDL_Thread *thread;
   SDL_mutex *lock;
   bool stop;
   bool release;
   cs_route routes[CS_ROUTES];
   int route_count;
} cs_server;

static cs_route *
cs_find_locked(cs_server *s, const char *nsid)
{
   for (int i = 0; i < s->route_count; i++) {
      if (strcmp(s->routes[i].nsid, nsid) == 0) {
         return &s->routes[i];
      }
   }
   return NULL;
}

/* Set the answer for an NSID. A held route stops at its next request. */
static void
cs_set(cs_server *s, const char *nsid, int status, const char *body)
{
   SDL_LockMutex(s->lock);
   cs_route *rt = cs_find_locked(s, nsid);
   if (!rt && s->route_count < CS_ROUTES) {
      rt = &s->routes[s->route_count++];
      memset(rt, 0, sizeof(*rt));
      snprintf(rt->nsid, sizeof(rt->nsid), "%s", nsid);
   }
   if (rt) {
      rt->status = status;
      snprintf(rt->body, sizeof(rt->body), "%s", body);
   }
   SDL_UnlockMutex(s->lock);
}

/* The next request to this NSID is held until cs_release. */
static void
cs_hold(cs_server *s, const char *nsid)
{
   SDL_LockMutex(s->lock);
   cs_route *rt = cs_find_locked(s, nsid);
   if (rt) {
      rt->hold = true;
   }
   s->release = false;
   SDL_UnlockMutex(s->lock);
}

static void
cs_release(cs_server *s)
{
   SDL_LockMutex(s->lock);
   for (int i = 0; i < s->route_count; i++) {
      s->routes[i].hold = false;
   }
   s->release = true;
   SDL_UnlockMutex(s->lock);
}

static int
cs_hits(cs_server *s, const char *nsid)
{
   SDL_LockMutex(s->lock);
   cs_route *rt = cs_find_locked(s, nsid);
   const int hits = rt ? rt->hits : 0;
   SDL_UnlockMutex(s->lock);
   return hits;
}

/* True when the last request to an NSID carried `needle` in its body. */
static bool
cs_request_contains(cs_server *s, const char *nsid, const char *needle)
{
   SDL_LockMutex(s->lock);
   const cs_route *rt = cs_find_locked(s, nsid);
   const bool found = rt && strstr(rt->request, needle) != NULL;
   SDL_UnlockMutex(s->lock);
   return found;
}

/* True when its path or query carried `needle` (GET parameters such as a page
 * cursor arrive there, not in a body). */
static bool
cs_request_path_contains(cs_server *s, const char *nsid, const char *needle)
{
   SDL_LockMutex(s->lock);
   const cs_route *rt = cs_find_locked(s, nsid);
   const bool found = rt && strstr(rt->path, needle) != NULL;
   SDL_UnlockMutex(s->lock);
   return found;
}

/* Wait until an NSID has been requested `n` times, or give up after two seconds. */
static bool
cs_wait_hits(cs_server *s, const char *nsid, int n)
{
   for (int i = 0; i < 400; i++) {
      if (cs_hits(s, nsid) >= n) {
         return true;
      }
      SDL_Delay(5);
   }
   return false;
}

static void
cs_handle(cs_server *s, int fd)
{
   char buf[8192];
   size_t len = 0;
   for (;;) {
      const ssize_t got = recv(fd, buf + len, sizeof(buf) - 1 - len, 0);
      if (got <= 0) {
         break;
      }
      len += (size_t) got;
      buf[len] = '\0';
      const char *end = strstr(buf, "\r\n\r\n");
      if (!end) {
         continue;
      }
      const size_t head = (size_t) (end - buf) + 4;
      const char *cl = strstr(buf, "Content-Length:");
      const size_t want = cl ? strtoul(cl + 15, NULL, 10) : 0;
      if (len >= head + want) {
         break;
      }
   }
   buf[len] = '\0';

   const char *hdr_end = strstr(buf, "\r\n\r\n");
   const char *req_body = hdr_end ? hdr_end + 4 : "";

   char method[8], path[256];
   if (sscanf(buf, "%7s %255s", method, path) != 2) {
      return;
   }
   char nsid[80] = "";
   const char *prefix = "/xrpc/";
   if (strncmp(path, prefix, strlen(prefix)) == 0) {
      const size_t n = strcspn(path + strlen(prefix), "?");
      if (n < sizeof(nsid)) {
         memcpy(nsid, path + strlen(prefix), n);
         nsid[n] = '\0';
      }
   }

   int status = 400;
   char body[1024];
   snprintf(body, sizeof(body), "%s", "{\"error\":\"InvalidRequest\",\"message\":\"unknown NSID\"}");
   bool hold = false;
   SDL_LockMutex(s->lock);
   cs_route *rt = cs_find_locked(s, nsid);
   if (rt) {
      rt->hits++;
      status = rt->status;
      snprintf(body, sizeof(body), "%s", rt->body);
      snprintf(rt->request, sizeof(rt->request), "%s", req_body);
      snprintf(rt->path, sizeof(rt->path), "%s", path);
      hold = rt->hold;
   }
   SDL_UnlockMutex(s->lock);

   for (;;) {
      if (!hold) {
         break;
      }
      SDL_LockMutex(s->lock);
      const bool go = s->release || s->stop;
      SDL_UnlockMutex(s->lock);
      if (go) {
         break;
      }
      SDL_Delay(5);
   }

   char head[256];
   const int n = snprintf(head, sizeof(head),
      "HTTP/1.1 %d %s\r\nContent-Type: application/json\r\nContent-Length: %zu\r\n"
      "Connection: close\r\n\r\n", status, status == 200 ? "OK" : "Error", strlen(body));
   send(fd, head, (size_t) n, 0);
   send(fd, body, strlen(body), 0);
}

static int
cs_thread(void *arg)
{
   cs_server *s = arg;
   for (;;) {
      SDL_LockMutex(s->lock);
      const bool stop = s->stop;
      SDL_UnlockMutex(s->lock);
      if (stop) {
         break;
      }
      fd_set rf;
      FD_ZERO(&rf);
      FD_SET(s->fd, &rf);
      struct timeval tv = { 0, 50000 };
      if (select(s->fd + 1, &rf, NULL, NULL, &tv) <= 0) {
         continue;
      }
      const int c = accept(s->fd, NULL, NULL);
      if (c < 0) {
         continue;
      }
      cs_handle(s, c);
      close(c);
   }
   return 0;
}

static bool
cs_start(cs_server *s)
{
   memset(s, 0, sizeof(*s));
   s->fd = socket(AF_INET, SOCK_STREAM, 0);
   if (s->fd < 0) {
      return false;
   }
   int one = 1;
   setsockopt(s->fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
   struct sockaddr_in addr;
   socklen_t len = sizeof(addr);
   memset(&addr, 0, sizeof(addr));
   addr.sin_family = AF_INET;
   addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
   addr.sin_port = 0;
   if (bind(s->fd, (struct sockaddr *) &addr, sizeof(addr)) != 0 || listen(s->fd, 8) != 0 ||
       getsockname(s->fd, (struct sockaddr *) &addr, &len) != 0) {
      close(s->fd);
      return false;
   }
   s->port = ntohs(addr.sin_port);
   s->lock = SDL_CreateMutex();
   s->thread = SDL_CreateThread(cs_thread, "cs", s);
   return s->lock && s->thread;
}

static void
cs_stop(cs_server *s)
{
   SDL_LockMutex(s->lock);
   s->stop = true;
   SDL_UnlockMutex(s->lock);
   if (s->thread) {
      SDL_WaitThread(s->thread, NULL);
   }
   close(s->fd);
   SDL_DestroyMutex(s->lock);
}

/* A convo view with the viewer and one other member, for the chat list routes. */
static const char *
convo_json(const char *id, const char *name, int unread)
{
   static char buf[4][512];
   static int k;
   char *b = buf[k++ & 3];
   snprintf(b, 512,
      "{\"id\":\"%s\",\"rev\":\"1\",\"unreadCount\":%d,\"members\":["
      "{\"did\":\"did:plc:abc\",\"handle\":\"ewancroft.uk\"},"
      "{\"did\":\"did:plc:%s\",\"handle\":\"%s.test\",\"displayName\":\"%s\"}]}",
      id, unread, name, name, name);
   return b;
}

/* A request list with one convo, for the request route. */
static const char *
convo_list_one(const char *id, const char *name)
{
   static char buf[640];
   snprintf(buf, sizeof buf, "{\"requests\":[%s]}", convo_json(id, name, 0));
   return buf;
}

/* Accepting or declining a request: one job at a time, and only on a button. */
static cobalt_input
press(cobalt_button btn)
{
   cobalt_input in;
   memset(&in, 0, sizeof(in));
   in.pressed[btn] = true;
   in.held[btn] = true;
   return in;
}

/* Notifications: the wording and the URI each row opens (a like points at
 * reasonSubject, a reply at itself), the unread marks, paging by cursor, the
 * seen mark sent once for the first page only, and failures that keep what is
 * readable. */
static void
test_notifications(void)
{
   cs_server s;
   CHECK(cs_start(&s));
   char svc[64];
   snprintf(svc, sizeof svc, "http://127.0.0.1:%d", s.port);

   cs_set(&s, "com.atproto.server.createSession", 200,
      "{\"did\":\"did:plc:abc\",\"handle\":\"ewancroft.uk\","
      "\"accessJwt\":\"a.b.c\",\"refreshJwt\":\"d.e.f\",\"active\":true}");
   cs_set(&s, "app.bsky.notification.listNotifications", 200,
      "{\"notifications\":["
      "{\"uri\":\"at://did:plc:abc/app.bsky.feed.post/n1\",\"cid\":\"c1\","
      "\"author\":{\"did\":\"did:plc:bob\",\"handle\":\"bob.test\",\"displayName\":\"bob\"},"
      "\"reason\":\"like\",\"reasonSubject\":\"at://did:plc:abc/app.bsky.feed.post/p1\","
      "\"record\":{},\"isRead\":false,\"indexedAt\":\"2026-10-01T10:00:00.000Z\"},"
      "{\"uri\":\"at://did:plc:abc/app.bsky.feed.post/n2\",\"cid\":\"c2\","
      "\"author\":{\"did\":\"did:plc:carol\",\"handle\":\"carol.test\"},"
      "\"reason\":\"reply\",\"record\":{\"$type\":\"app.bsky.feed.post\","
      "\"text\":\"nice post\",\"createdAt\":\"2026-10-01T10:00:00.000Z\"},\"isRead\":true},"
      "{\"uri\":\"at://did:plc:abc/app.bsky.feed.post/n3\",\"cid\":\"c3\","
      "\"author\":{\"did\":\"did:plc:dave\",\"handle\":\"dave.test\"},"
      "\"reason\":\"follow\",\"record\":{},\"isRead\":true}],"
      "\"cursor\":\"n2\"}");
   cs_set(&s, "app.bsky.notification.updateSeen", 200, "{}");

   cobalt_job_result r;
   CHECK(cobalt_session_begin_login(svc, "ewancroft.test", "app-pass"));
   CHECK(wait_job(&r) && r.ok);

   CHECK(cobalt_session_begin_notifications(false));
   CHECK(wait_job(&r) && r.ok);
   const cobalt_notifications *n = cobalt_session_notifications();
   CHECK(n->count == 3);
   CHECK(n->unread == 1);
   CHECK_STR(n->items[0].summary, "liked your post");
   CHECK_STR(n->items[0].subject_uri, "at://did:plc:abc/app.bsky.feed.post/p1");
   CHECK_STR(n->items[0].actor_did, "did:plc:bob");
   CHECK(n->items[0].unread);
   CHECK_STR(n->items[1].summary, "replied to you");
   CHECK_STR(n->items[1].text, "nice post");
   CHECK_STR(n->items[1].subject_uri, "at://did:plc:abc/app.bsky.feed.post/n2");
   CHECK(!n->items[1].unread);
   CHECK_STR(n->items[2].summary, "followed you");
   CHECK(n->items[2].subject_uri[0] == '\0');
   CHECK(n->has_more);
   CHECK(cs_hits(&s, "app.bsky.notification.listNotifications") == 1);
   /* Seen once, for the first page, with the time in the body. */
   CHECK(cs_hits(&s, "app.bsky.notification.updateSeen") == 1);
   CHECK(cs_request_contains(&s, "app.bsky.notification.updateSeen", "\"seenAt\":\""));

   /* The next page appends, is asked for by the cursor it was given, and is
    * not marked seen. */
   cs_set(&s, "app.bsky.notification.listNotifications", 200,
      "{\"notifications\":["
      "{\"uri\":\"at://did:plc:abc/app.bsky.feed.post/n4\",\"cid\":\"c4\","
      "\"author\":{\"did\":\"did:plc:erin\",\"handle\":\"erin.test\"},"
      "\"reason\":\"mention\",\"record\":{\"$type\":\"app.bsky.feed.post\","
      "\"text\":\"hey you\",\"createdAt\":\"2026-10-01T09:00:00.000Z\"},\"isRead\":true}]}");
   CHECK(cobalt_session_begin_notifications(true));
   CHECK(wait_job(&r) && r.ok);
   n = cobalt_session_notifications();
   CHECK(n->count == 4);
   CHECK_STR(n->items[3].text, "hey you");
   CHECK(!n->has_more);
   CHECK(cs_request_path_contains(&s, "app.bsky.notification.listNotifications",
                                  "cursor=n2"));
   CHECK(cs_hits(&s, "app.bsky.notification.listNotifications") == 2);
   CHECK(cs_hits(&s, "app.bsky.notification.updateSeen") == 1);

   /* With no cursor left, a paging job finishes without a request rather than
    * asking for the same page again. */
   CHECK(cobalt_session_begin_notifications(true));
   CHECK(wait_job(&r) && r.ok);
   CHECK(cs_hits(&s, "app.bsky.notification.listNotifications") == 2);
   CHECK(cobalt_session_notifications()->count == 4);

   /* A failed fetch surfaces the failure, keeps the list and is not marked
    * seen. */
   cs_set(&s, "app.bsky.notification.listNotifications", 500,
      "{\"error\":\"InternalServerError\",\"message\":\"try later\"}");
   CHECK(cobalt_session_begin_notifications(false));
   CHECK(wait_job(&r));
   CHECK(!r.ok);
   CHECK(r.message[0] != '\0');
   CHECK(cobalt_session_notifications()->count == 4);
   CHECK(cs_hits(&s, "app.bsky.notification.updateSeen") == 1);

   cs_stop(&s);
}

static void
test_message_requests(void)
{
   cs_server s;
   CHECK(cs_start(&s));
   char svc[64];
   snprintf(svc, sizeof svc, "http://127.0.0.1:%d", s.port);

   cs_set(&s, "com.atproto.server.createSession", 200,
      "{\"did\":\"did:plc:abc\",\"handle\":\"ewancroft.uk\","
      "\"accessJwt\":\"a.b.c\",\"refreshJwt\":\"d.e.f\",\"active\":true}");
   cs_set(&s, "chat.bsky.convo.listConvos", 200, "{\"convos\":[]}");
   cs_set(&s, "chat.bsky.convo.acceptConvo", 200, "{\"rev\":\"r1\"}");
   cs_set(&s, "chat.bsky.convo.leaveConvo", 200, "{\"convoId\":\"c2\",\"rev\":\"r2\"}");

   char two[1100];
   snprintf(two, sizeof two, "{\"requests\":[%s,%s]}", convo_json("c1", "alice", 2),
            convo_json("c2", "bob", 0));
   cs_set(&s, "chat.bsky.convo.listConvoRequests", 200, two);

   cobalt_job_result r;
   CHECK(cobalt_session_begin_login(svc, "ewancroft.test", "app-pass"));
   CHECK(wait_job(&r) && r.ok);

   /* One accepted conversation, so an accepted request has an inbox to join. */
   cs_set(&s, "chat.bsky.convo.listConvos", 200,
          "{\"convos\":[" "{\"id\":\"c9\",\"rev\":\"1\",\"unreadCount\":0,\"members\":["
          "{\"did\":\"did:plc:abc\",\"handle\":\"ewancroft.uk\"},"
          "{\"did\":\"did:plc:carol\",\"handle\":\"carol.test\",\"displayName\":\"carol\"}]}]}");
   CHECK(cobalt_session_begin_chat_inbox(false));
   CHECK(wait_job(&r) && r.ok);
   CHECK(cobalt_session_chat_inbox()->count == 1);

   cobalt_messages_view view;
   cobalt_messages_view_init(&view);
   cobalt_input none;
   memset(&none, 0, sizeof(none));

   /* Y opens the request list. Entering it fetches the list and nothing else:
    * no accept and no decline, however many frames pass. */
   cobalt_input y = press(COBALT_BTN_ALT_Y);
   CHECK(cobalt_messages_view_update(&view, &y) == COBALT_MESSAGES_STAY);
   CHECK(view.mode == COBALT_MESSAGES_MODE_REQUESTS);
   CHECK(wait_job(&r) && r.ok);
   CHECK(cobalt_session_chat_requests()->count == 2);
   for (int i = 0; i < 5; i++) {
      cobalt_messages_view_update(&view, &none);
   }
   CHECK(cs_hits(&s, "chat.bsky.convo.listConvoRequests") == 1);
   CHECK(cs_hits(&s, "chat.bsky.convo.acceptConvo") == 0);
   CHECK(cs_hits(&s, "chat.bsky.convo.leaveConvo") == 0);

   /* Leaving and re-entering with the list already loaded sends nothing but a
    * fetch: the first entry above saw an empty list. */
   cobalt_input back0 = press(COBALT_BTN_BACK);
   CHECK(cobalt_messages_view_update(&view, &back0) == COBALT_MESSAGES_STAY);
   CHECK(view.mode == COBALT_MESSAGES_MODE_INBOX);
   CHECK(cobalt_messages_view_update(&view, &y) == COBALT_MESSAGES_STAY);
   CHECK(view.mode == COBALT_MESSAGES_MODE_REQUESTS);
   CHECK(wait_job(&r) && r.ok);
   CHECK(cobalt_session_chat_requests()->count == 2);
   for (int i = 0; i < 5; i++) {
      cobalt_messages_view_update(&view, &none);
   }
   CHECK(cs_hits(&s, "chat.bsky.convo.listConvoRequests") == 2);
   CHECK(cs_hits(&s, "chat.bsky.convo.acceptConvo") == 0);
   CHECK(cs_hits(&s, "chat.bsky.convo.leaveConvo") == 0);

   /* A accepts the first request. The accept is held in flight: a second A is
    * inert, and no other accept or decline can start. */
   cs_hold(&s, "chat.bsky.convo.acceptConvo");
   cobalt_input a = press(COBALT_BTN_CONFIRM);
   CHECK(cobalt_messages_view_update(&view, &a) == COBALT_MESSAGES_ACCEPT);
   CHECK_STR(view.decision.convo_id, "c1");
   CHECK(view.decision.accept);
   const bool began = cobalt_session_begin_chat_accept(view.decision.convo_id);
   cobalt_messages_decision_began(&view, began);
   CHECK(began);
   CHECK(view.decision.pending);
   CHECK(cobalt_messages_view_update(&view, &a) == COBALT_MESSAGES_STAY);
   CHECK(!cobalt_session_begin_chat_accept("c2"));
   CHECK(!cobalt_session_begin_chat_decline("c2"));
   CHECK(cs_wait_hits(&s, "chat.bsky.convo.acceptConvo", 1));
   cs_release(&s);
   CHECK(wait_job(&r) && r.ok);
   CHECK(cobalt_messages_decision_finished(&view, r.ok) == COBALT_MESSAGES_DECISION_ACCEPTED);
   CHECK(cs_hits(&s, "chat.bsky.convo.acceptConvo") == 1);
   CHECK(cs_hits(&s, "chat.bsky.convo.leaveConvo") == 0);

   /* The accepted row left the requests and joined the front of the inbox. */
   CHECK(cobalt_session_chat_requests()->count == 1);
   CHECK_STR(cobalt_session_chat_requests()->items[0].id, "c2");
   CHECK(cobalt_session_chat_inbox()->count == 2);
   CHECK_STR(cobalt_session_chat_inbox()->items[0].id, "c1");

   /* X declines the remaining request. That is one leave, no accept, and the
    * inbox is left alone. */
   cobalt_input x = press(COBALT_BTN_ALT_X);
   CHECK(cobalt_messages_view_update(&view, &x) == COBALT_MESSAGES_DECLINE);
   CHECK_STR(view.decision.convo_id, "c2");
   CHECK(!view.decision.accept);
   const bool declined = cobalt_session_begin_chat_decline(view.decision.convo_id);
   cobalt_messages_decision_began(&view, declined);
   CHECK(declined);
   CHECK(wait_job(&r) && r.ok);
   CHECK(cobalt_messages_decision_finished(&view, r.ok) == COBALT_MESSAGES_DECISION_DECLINED);
   CHECK(cs_hits(&s, "chat.bsky.convo.leaveConvo") == 1);
   CHECK(cs_hits(&s, "chat.bsky.convo.acceptConvo") == 1);
   CHECK(cobalt_session_chat_requests()->count == 0);
   CHECK(cobalt_session_chat_inbox()->count == 2);

   /* With no requests left, A has nothing to press. B returns to the inbox. */
   cobalt_input enter = press(COBALT_BTN_CONFIRM);
   CHECK(cobalt_messages_view_update(&view, &enter) == COBALT_MESSAGES_STAY);
   CHECK(!view.decision.pending);
   cobalt_input back = press(COBALT_BTN_BACK);
   CHECK(cobalt_messages_view_update(&view, &back) == COBALT_MESSAGES_STAY);
   CHECK(view.mode == COBALT_MESSAGES_MODE_INBOX);

   /* A failure keeps the request, says why, and is not retried by itself. */
   cs_set(&s, "chat.bsky.convo.listConvoRequests", 200,
          "{\"requests\":[" "{\"id\":\"c3\",\"rev\":\"1\",\"unreadCount\":0,\"members\":["
          "{\"did\":\"did:plc:abc\",\"handle\":\"ewancroft.uk\"},"
          "{\"did\":\"did:plc:dave\",\"handle\":\"dave.test\",\"displayName\":\"dave\"}]}]}");
   cs_set(&s, "chat.bsky.convo.acceptConvo", 500,
          "{\"error\":\"InternalServerError\",\"message\":\"try later\"}");
   cobalt_input y2 = press(COBALT_BTN_ALT_Y);
   CHECK(cobalt_messages_view_update(&view, &y2) == COBALT_MESSAGES_STAY);
   CHECK(wait_job(&r) && r.ok);
   CHECK(cobalt_session_chat_requests()->count == 1);

   cobalt_input a3 = press(COBALT_BTN_CONFIRM);
   CHECK(cobalt_messages_view_update(&view, &a3) == COBALT_MESSAGES_ACCEPT);
   const bool failing = cobalt_session_begin_chat_accept(view.decision.convo_id);
   cobalt_messages_decision_began(&view, failing);
   CHECK(failing);
   CHECK(wait_job(&r));
   CHECK(!r.ok);
   CHECK(r.message[0] != '\0');
   CHECK(cobalt_messages_decision_finished(&view, r.ok) == COBALT_MESSAGES_DECISION_FAILED);
   CHECK(cobalt_session_chat_requests()->count == 1);
   CHECK_STR(cobalt_session_chat_requests()->items[0].id, "c3");
   SDL_Delay(300);
   for (int i = 0; i < 3; i++) {
      cobalt_messages_view_update(&view, &none);
   }
   CHECK(cs_hits(&s, "chat.bsky.convo.acceptConvo") == 2);

   /* Pressed again on purpose, and the server now answers with an empty object,
    * which is a success. */
   cs_set(&s, "chat.bsky.convo.acceptConvo", 200, "{}");
   CHECK(cobalt_messages_view_update(&view, &a3) == COBALT_MESSAGES_ACCEPT);
   const bool retried = cobalt_session_begin_chat_accept(view.decision.convo_id);
   cobalt_messages_decision_began(&view, retried);
   CHECK(retried);
   CHECK(wait_job(&r) && r.ok);
   CHECK(cobalt_messages_decision_finished(&view, r.ok) == COBALT_MESSAGES_DECISION_ACCEPTED);
   CHECK_STR(view.decision.name, "dave");
   CHECK(cs_hits(&s, "chat.bsky.convo.acceptConvo") == 3);
   CHECK(cobalt_session_chat_requests()->count == 0);
   CHECK(cobalt_session_chat_inbox()->count == 3);
   CHECK_STR(cobalt_session_chat_inbox()->items[0].id, "c3");

   /* With the inbox not loaded, an accepted request is not joined to it: the
    * inbox is fetched when Messages opens, and one row would hide the rest. */
   cs_set(&s, "chat.bsky.convo.listConvos", 200, "{\"convos\":[]}");
   CHECK(cobalt_session_begin_chat_inbox(false));
   CHECK(wait_job(&r) && r.ok);
   CHECK(cobalt_session_chat_inbox()->count == 0);
   cs_set(&s, "chat.bsky.convo.listConvoRequests", 200,
          convo_list_one("c4", "erin"));
   CHECK(cobalt_session_begin_chat_requests(false));
   CHECK(wait_job(&r) && r.ok);
   CHECK(cobalt_session_begin_chat_accept("c4"));
   CHECK(wait_job(&r) && r.ok);
   CHECK(cobalt_session_chat_requests()->count == 0);
   CHECK(cobalt_session_chat_inbox()->count == 0);

   cs_stop(&s);
}

/* A group convo view: the viewer and two others, so it is more than a pair and
 * so the inbox marks it a group. */
static const char *
group_convo_json(const char *id)
{
   static char buf[640];
   snprintf(buf, sizeof buf,
      "{\"id\":\"%s\",\"rev\":\"1\",\"unreadCount\":0,\"members\":["
      "{\"did\":\"did:plc:abc\",\"handle\":\"ewancroft.uk\"},"
      "{\"did\":\"did:plc:bob\",\"handle\":\"bob.test\",\"displayName\":\"bob\"},"
      "{\"did\":\"did:plc:carol\",\"handle\":\"carol.test\",\"displayName\":\"carol\"}]}",
      id);
   return buf;
}

/* A group's two pending join requests, for the listJoinRequests route. */
static const char *
join_requests_two(void)
{
   return "{\"requests\":["
      "{\"convoId\":\"g1\",\"requestedBy\":{\"did\":\"did:plc:bob\","
      "\"handle\":\"bob.test\",\"displayName\":\"bob\"},"
      "\"requestedAt\":\"2026-10-01T10:00:00.000Z\"},"
      "{\"convoId\":\"g1\",\"requestedBy\":{\"did\":\"did:plc:dave\","
      "\"handle\":\"dave.test\",\"displayName\":\"dave\"},"
      "\"requestedAt\":\"2026-10-01T10:00:00.000Z\"}]}";
}

/* A group's join requests: opened from the conversation, one decision per press,
 * and only a group offers it at all. */
static void
test_group_join_requests(void)
{
   cs_server s;
   CHECK(cs_start(&s));
   char svc[64];
   snprintf(svc, sizeof svc, "http://127.0.0.1:%d", s.port);

   cs_set(&s, "com.atproto.server.createSession", 200,
      "{\"did\":\"did:plc:abc\",\"handle\":\"ewancroft.uk\","
      "\"accessJwt\":\"a.b.c\",\"refreshJwt\":\"d.e.f\",\"active\":true}");
   char convos[700];
   snprintf(convos, sizeof convos, "{\"convos\":[%s]}", group_convo_json("g1"));
   cs_set(&s, "chat.bsky.convo.listConvos", 200, convos);
   cs_set(&s, "chat.bsky.group.listJoinRequests", 200, join_requests_two());

   char approved[720];
   snprintf(approved, sizeof approved, "{\"convo\":%s}", group_convo_json("g1"));
   cs_set(&s, "chat.bsky.group.approveJoinRequest", 200, approved);
   cs_set(&s, "chat.bsky.group.rejectJoinRequest", 200, "{}");

   cobalt_job_result r;
   CHECK(cobalt_session_begin_login(svc, "ewancroft.test", "app-pass"));
   CHECK(wait_job(&r) && r.ok);

   cobalt_chat_thread_view view;
   cobalt_chat_thread_view_init(&view);
   cobalt_input none;
   memset(&none, 0, sizeof none);

   /* X opens the join requests and fetches them once. Entering decides nothing,
    * however many frames pass. */
   cobalt_chat_thread_view_open(&view, "Group", "g1", true);
   CHECK(view.group);
   cobalt_input x = press(COBALT_BTN_ALT_X);
   CHECK(cobalt_chat_thread_view_update(&view, &x) == COBALT_CHAT_THREAD_STAY);
   CHECK(view.mode == COBALT_CHAT_THREAD_MODE_JOIN_REQUESTS);
   CHECK(wait_job(&r) && r.ok);
   CHECK(cobalt_session_chat_join_requests()->count == 2);
   CHECK_STR(cobalt_session_chat_join_requests()->items[0].did, "did:plc:bob");
   CHECK_STR(cobalt_session_chat_join_requests()->items[0].name, "bob");
   CHECK_STR(cobalt_session_chat_join_requests()->items[1].did, "did:plc:dave");
   for (int i = 0; i < 5; i++) {
      cobalt_chat_thread_view_update(&view, &none);
   }
   CHECK(cs_hits(&s, "chat.bsky.group.listJoinRequests") == 1);
   CHECK(cs_hits(&s, "chat.bsky.group.approveJoinRequest") == 0);
   CHECK(cs_hits(&s, "chat.bsky.group.rejectJoinRequest") == 0);

   /* A approves the highlighted request, which then leaves the list. */
   cobalt_input a = press(COBALT_BTN_CONFIRM);
   CHECK(cobalt_chat_thread_view_update(&view, &a) == COBALT_CHAT_THREAD_JOIN_APPROVE);
   CHECK_STR(view.join_decision.did, "did:plc:bob");
   CHECK(view.join_decision.approve);
   const bool began = cobalt_session_begin_chat_join_approve(view.convo_id,
                                                             view.join_decision.did);
   cobalt_chat_thread_decision_began(&view, began);
   CHECK(began);
   CHECK(view.join_decision.pending);
   CHECK(wait_job(&r) && r.ok);
   CHECK(cobalt_chat_thread_decision_finished(&view, r.ok) == COBALT_CHAT_THREAD_DECISION_APPROVED);
   CHECK(cs_hits(&s, "chat.bsky.group.approveJoinRequest") == 1);
   CHECK(cobalt_session_chat_join_requests()->count == 1);
   CHECK_STR(cobalt_session_chat_join_requests()->items[0].did, "did:plc:dave");

   /* X rejects what is left: one reject, no further approve. */
   CHECK(cobalt_chat_thread_view_update(&view, &x) == COBALT_CHAT_THREAD_JOIN_REJECT);
   CHECK_STR(view.join_decision.did, "did:plc:dave");
   CHECK(!view.join_decision.approve);
   const bool rejected = cobalt_session_begin_chat_join_reject(view.convo_id,
                                                               view.join_decision.did);
   cobalt_chat_thread_decision_began(&view, rejected);
   CHECK(rejected);
   CHECK(wait_job(&r) && r.ok);
   CHECK(cobalt_chat_thread_decision_finished(&view, r.ok) == COBALT_CHAT_THREAD_DECISION_REJECTED);
   CHECK(cs_hits(&s, "chat.bsky.group.rejectJoinRequest") == 1);
   CHECK(cs_hits(&s, "chat.bsky.group.approveJoinRequest") == 1);
   CHECK(cobalt_session_chat_join_requests()->count == 0);

   /* B leaves the sub-mode for the conversation, not out of it. */
   cobalt_input back = press(COBALT_BTN_BACK);
   CHECK(cobalt_chat_thread_view_update(&view, &back) == COBALT_CHAT_THREAD_STAY);
   CHECK(view.mode == COBALT_CHAT_THREAD_MODE_MESSAGES);

   /* A one-to-one conversation has no join requests, so its X does nothing. */
   cobalt_chat_thread_view_open(&view, "bob", "d1", false);
   CHECK(!view.group);
   CHECK(cobalt_chat_thread_view_update(&view, &x) == COBALT_CHAT_THREAD_STAY);
   CHECK(view.mode == COBALT_CHAT_THREAD_MODE_MESSAGES);
   CHECK(cs_hits(&s, "chat.bsky.group.listJoinRequests") == 1);

   /* A failed approve keeps the request, says why, and is not retried by
    * itself. */
   cs_set(&s, "chat.bsky.group.listJoinRequests", 200, join_requests_two());
   cs_set(&s, "chat.bsky.group.approveJoinRequest", 500,
          "{\"error\":\"InternalServerError\",\"message\":\"try later\"}");
   cobalt_chat_thread_view_open(&view, "Group", "g1", true);
   CHECK(cobalt_chat_thread_view_update(&view, &x) == COBALT_CHAT_THREAD_STAY);
   CHECK(wait_job(&r) && r.ok);
   CHECK(cobalt_session_chat_join_requests()->count == 2);
   CHECK(cobalt_chat_thread_view_update(&view, &a) == COBALT_CHAT_THREAD_JOIN_APPROVE);
   const bool failing = cobalt_session_begin_chat_join_approve(view.convo_id,
                                                               view.join_decision.did);
   cobalt_chat_thread_decision_began(&view, failing);
   CHECK(failing);
   CHECK(wait_job(&r));
   CHECK(!r.ok);
   CHECK(r.message[0] != '\0');
   CHECK(cobalt_chat_thread_decision_finished(&view, r.ok) == COBALT_CHAT_THREAD_DECISION_FAILED);
   CHECK(cobalt_session_chat_join_requests()->count == 2);
   SDL_Delay(300);
   for (int i = 0; i < 3; i++) {
      cobalt_chat_thread_view_update(&view, &none);
   }
   CHECK(cs_hits(&s, "chat.bsky.group.approveJoinRequest") == 2);

   cs_stop(&s);
}

/* The createGroup/getConvo answer: a group convo, with `code` NULL while it has
 * no join link. */
static const char *
group_view_json(const char *id, const char *name, int member_count,
                const char *code, const char *status)
{
   static char buf[4][1024];
   static int k;
   char *b = buf[k++ & 3];
   char link[192] = "";

   if (code) {
      snprintf(link, sizeof link,
         ",\"joinLink\":{\"code\":\"%s\",\"enabledStatus\":\"%s\","
         "\"requireApproval\":false,\"joinRule\":\"anyone\"}",
         code, status ? status : "enabled");
   }
   snprintf(b, 1024,
      "{\"convo\":{\"id\":\"%s\",\"rev\":\"1\",\"unreadCount\":0,"
      "\"members\":[{\"did\":\"did:plc:abc\",\"handle\":\"ewancroft.uk\"},"
      "{\"did\":\"did:plc:bob\",\"handle\":\"bob.test\",\"displayName\":\"bob\"},"
      "{\"did\":\"did:plc:carol\",\"handle\":\"carol.test\",\"displayName\":\"carol\"}],"
      "\"kind\":{\"$type\":\"chat.bsky.convo.defs#groupConvo\",\"name\":\"%s\","
      "\"memberCount\":%d,\"memberLimit\":50,\"joinRequestCount\":0%s}}}",
      id, name, member_count, link);
   return b;
}

/* The full member list getConvoMembers returns. */
static const char *
group_members_json(void)
{
   return "{\"members\":["
      "{\"did\":\"did:plc:abc\",\"handle\":\"ewancroft.uk\"},"
      "{\"did\":\"did:plc:bob\",\"handle\":\"bob.test\",\"displayName\":\"bob\"},"
      "{\"did\":\"did:plc:carol\",\"handle\":\"carol.test\",\"displayName\":\"carol\"}]}";
}

/* A join-link answer with the given state. */
static const char *
join_link_json(const char *status)
{
   static char buf[2][256];
   static int k;
   char *b = buf[k++ & 1];

   snprintf(b, 256,
      "{\"joinLink\":{\"code\":\"join-code\",\"enabledStatus\":\"%s\","
      "\"requireApproval\":false,\"joinRule\":\"anyone\","
      "\"createdAt\":\"2026-10-01T10:00:00.000Z\"}}",
      status);
   return b;
}

/* Creating a group resolves its member list through Wolfram, and its join link
 * is created and toggled from the conversation, one request per press. */
static void
test_group_create_and_join_link(void)
{
   cs_server s;
   CHECK(cs_start(&s));
   char svc[64];
   snprintf(svc, sizeof svc, "http://127.0.0.1:%d", s.port);

   cs_set(&s, "com.atproto.server.createSession", 200,
      "{\"did\":\"did:plc:abc\",\"handle\":\"ewancroft.uk\","
      "\"accessJwt\":\"a.b.c\",\"refreshJwt\":\"d.e.f\",\"active\":true}");
   cs_set(&s, "com.atproto.identity.resolveHandle", 200,
          "{\"did\":\"did:plc:alice\"}");
   cs_set(&s, "chat.bsky.group.createGroup", 200,
          group_view_json("g1", "Weekend crew", 3, NULL, NULL));
   cs_set(&s, "chat.bsky.convo.getConvo", 200,
          group_view_json("g1", "Weekend crew", 3, NULL, NULL));
   cs_set(&s, "chat.bsky.convo.getConvoMembers", 200, group_members_json());
   cs_set(&s, "chat.bsky.group.createJoinLink", 200, join_link_json("enabled"));
   cs_set(&s, "chat.bsky.group.disableJoinLink", 200, join_link_json("disabled"));
   cs_set(&s, "chat.bsky.group.enableJoinLink", 200, join_link_json("enabled"));

   cobalt_job_result r;
   CHECK(cobalt_session_begin_login(svc, "ewancroft.test", "app-pass"));
   CHECK(wait_job(&r) && r.ok);

   /* An entry that is neither a handle nor a DID stops before any request:
    * Wolfram's resolver names it back and the group is not created. */
   CHECK(cobalt_session_begin_chat_group_create("Weekend crew", "not a handle"));
   CHECK(wait_job(&r));
   CHECK(!r.ok);
   CHECK(strstr(r.message, "not a handle") != NULL);
   CHECK(cs_hits(&s, "chat.bsky.group.createGroup") == 0);

   /* The handle is resolved to a DID, the viewer and a duplicate are dropped,
    * and the request carries DIDs rather than the text that was typed. */
   CHECK(cobalt_session_begin_chat_group_create(
      "Weekend crew", "@alice.test, did:plc:bob, did:plc:abc, did:plc:bob"));
   CHECK(wait_job(&r) && r.ok);
   CHECK(cs_hits(&s, "com.atproto.identity.resolveHandle") == 1);
   CHECK(cs_hits(&s, "chat.bsky.group.createGroup") == 1);
   CHECK(cs_request_contains(&s, "chat.bsky.group.createGroup",
      "{\"members\":[\"did:plc:alice\",\"did:plc:bob\"],\"name\":\"Weekend crew\"}"));
   CHECK(!cs_request_contains(&s, "chat.bsky.group.createGroup", "alice.test"));
   CHECK(!cs_request_contains(&s, "chat.bsky.group.createGroup", "did:plc:abc"));
   CHECK_STR(cobalt_session_chat_group_started(), "g1");

   const cobalt_chat_group *g = cobalt_session_chat_group();
   CHECK(g->loaded);
   CHECK_STR(g->name, "Weekend crew");
   CHECK(g->total_members == 3);
   CHECK(g->member_count == 3);
   CHECK(g->join_link_code[0] == '\0');
   CHECK(g->join_link_url[0] == '\0');
   CHECK(cs_hits(&s, "chat.bsky.convo.getConvo") == 1);
   CHECK(cs_hits(&s, "chat.bsky.convo.getConvoMembers") == 1);

   /* Creating the link makes it, reads the group back and shows the public URL. */
   cs_set(&s, "chat.bsky.convo.getConvo", 200,
          group_view_json("g1", "Weekend crew", 3, "join-code", "enabled"));
   CHECK(cobalt_session_begin_chat_join_link_create("g1"));
   CHECK(wait_job(&r) && r.ok);
   CHECK(cs_hits(&s, "chat.bsky.group.createJoinLink") == 1);
   g = cobalt_session_chat_group();
   CHECK(g->join_link_enabled);
   CHECK_STR(g->join_link_code, "join-code");
   CHECK_STR(g->join_link_url, "https://bsky.app/chat/join-code");
   CHECK(cs_hits(&s, "chat.bsky.convo.getConvo") == 2);

   /* Disabling toggles the existing link; it never creates a second one. */
   cs_set(&s, "chat.bsky.convo.getConvo", 200,
          group_view_json("g1", "Weekend crew", 3, "join-code", "disabled"));
   CHECK(cobalt_session_begin_chat_join_link_toggle("g1", true));
   CHECK(wait_job(&r) && r.ok);
   CHECK(cs_hits(&s, "chat.bsky.group.disableJoinLink") == 1);
   CHECK(cs_hits(&s, "chat.bsky.group.createJoinLink") == 1);
   CHECK(!cobalt_session_chat_group()->join_link_enabled);
   CHECK_STR(cobalt_session_chat_group()->join_link_url,
             "https://bsky.app/chat/join-code");

   /* A failed toggle keeps the last known state and is not retried. */
   cs_set(&s, "chat.bsky.group.enableJoinLink", 500,
          "{\"error\":\"InternalServerError\",\"message\":\"try later\"}");
   CHECK(cobalt_session_begin_chat_join_link_toggle("g1", false));
   CHECK(wait_job(&r));
   CHECK(!r.ok);
   CHECK(!cobalt_session_chat_group()->join_link_enabled);
   CHECK_STR(cobalt_session_chat_group()->join_link_code, "join-code");
   CHECK(cs_hits(&s, "chat.bsky.group.enableJoinLink") == 1);

   /* The next press enables it, one request, and the URL is unchanged. */
   cs_set(&s, "chat.bsky.group.enableJoinLink", 200, join_link_json("enabled"));
   cs_set(&s, "chat.bsky.convo.getConvo", 200,
          group_view_json("g1", "Weekend crew", 3, "join-code", "enabled"));
   CHECK(cobalt_session_begin_chat_join_link_toggle("g1", false));
   CHECK(wait_job(&r) && r.ok);
   CHECK(cobalt_session_chat_group()->join_link_enabled);
   CHECK_STR(cobalt_session_chat_group()->join_link_url,
             "https://bsky.app/chat/join-code");
   CHECK(cs_hits(&s, "chat.bsky.group.enableJoinLink") == 2);

   cs_stop(&s);
}

/* A member list with alice added, for the step after addMembers. */
static const char *
group_members_four_json(void)
{
   return "{\"members\":["
      "{\"did\":\"did:plc:abc\",\"handle\":\"ewancroft.uk\"},"
      "{\"did\":\"did:plc:bob\",\"handle\":\"bob.test\",\"displayName\":\"bob\"},"
      "{\"did\":\"did:plc:carol\",\"handle\":\"carol.test\",\"displayName\":\"carol\"},"
      "{\"did\":\"did:plc:alice\",\"handle\":\"alice.test\"}]}";
}

/* ...and without carol, for the step after removeMembers. */
static const char *
group_members_three_json(void)
{
   return "{\"members\":["
      "{\"did\":\"did:plc:abc\",\"handle\":\"ewancroft.uk\"},"
      "{\"did\":\"did:plc:bob\",\"handle\":\"bob.test\",\"displayName\":\"bob\"},"
      "{\"did\":\"did:plc:alice\",\"handle\":\"alice.test\"}]}";
}

/* A group's settings are read, renamed and edited one member at a time, each
 * change one request and the group read back afterwards. A refused edit sends
 * nothing. */
static void
test_group_management(void)
{
   cs_server s;
   CHECK(cs_start(&s));
   char svc[64];
   snprintf(svc, sizeof svc, "http://127.0.0.1:%d", s.port);

   cs_set(&s, "com.atproto.server.createSession", 200,
      "{\"did\":\"did:plc:abc\",\"handle\":\"ewancroft.uk\","
      "\"accessJwt\":\"a.b.c\",\"refreshJwt\":\"d.e.f\",\"active\":true}");
   cs_set(&s, "com.atproto.identity.resolveHandle", 200,
          "{\"did\":\"did:plc:alice\"}");
   cs_set(&s, "chat.bsky.convo.getConvo", 200,
          group_view_json("g1", "Weekend crew", 3, "join-code", "enabled"));
   cs_set(&s, "chat.bsky.convo.getConvoMembers", 200, group_members_json());
   cs_set(&s, "chat.bsky.group.editGroup", 200,
          group_view_json("g1", "Friday crew", 3, "join-code", "enabled"));
   cs_set(&s, "chat.bsky.group.addMembers", 200,
          group_view_json("g1", "Friday crew", 4, "join-code", "enabled"));
   cs_set(&s, "chat.bsky.group.removeMembers", 200,
          group_view_json("g1", "Friday crew", 3, "join-code", "enabled"));

   cobalt_job_result r;
   CHECK(cobalt_session_begin_login(svc, "ewancroft.test", "app-pass"));
   CHECK(wait_job(&r) && r.ok);

   /* Opening the settings reads the conversation and its full member list. */
   CHECK(cobalt_session_begin_chat_group_info("g1"));
   CHECK(wait_job(&r) && r.ok);
   CHECK(cs_hits(&s, "chat.bsky.convo.getConvo") == 1);
   CHECK(cs_hits(&s, "chat.bsky.convo.getConvoMembers") == 1);
   const cobalt_chat_group *g = cobalt_session_chat_group();
   CHECK(g->loaded);
   CHECK_STR(g->convo_id, "g1");
   CHECK_STR(g->name, "Weekend crew");
   CHECK(g->member_count == 3);
   CHECK(g->total_members == 3);
   CHECK(g->join_link_enabled);
   CHECK_STR(g->join_link_url, "https://bsky.app/chat/join-code");
   CHECK(cobalt_chat_group_member_index(g, "did:plc:bob") == 1);
   CHECK(cobalt_chat_group_member_index(g, "did:plc:nobody") == -1);

   /* A rename is one editGroup with the new name, then the group read back. */
   cs_set(&s, "chat.bsky.convo.getConvo", 200,
          group_view_json("g1", "Friday crew", 3, "join-code", "enabled"));
   CHECK(cobalt_session_begin_chat_group_rename("g1", "Friday crew"));
   CHECK(wait_job(&r) && r.ok);
   CHECK(cs_hits(&s, "chat.bsky.group.editGroup") == 1);
   CHECK(cs_request_contains(&s, "chat.bsky.group.editGroup", "\"convoId\":\"g1\""));
   CHECK(cs_request_contains(&s, "chat.bsky.group.editGroup", "\"name\":\"Friday crew\""));
   g = cobalt_session_chat_group();
   CHECK_STR(g->name, "Friday crew");
   CHECK(cs_hits(&s, "chat.bsky.convo.getConvo") == 2);
   CHECK(cs_hits(&s, "chat.bsky.convo.getConvoMembers") == 2);

   /* Adding resolves the typed handle and sends a DID, never the text. */
   cs_set(&s, "chat.bsky.convo.getConvo", 200,
          group_view_json("g1", "Friday crew", 4, "join-code", "enabled"));
   cs_set(&s, "chat.bsky.convo.getConvoMembers", 200, group_members_four_json());
   CHECK(cobalt_session_begin_chat_group_add("g1", "@alice.test"));
   CHECK(wait_job(&r) && r.ok);
   CHECK(cs_hits(&s, "com.atproto.identity.resolveHandle") == 1);
   CHECK(cs_hits(&s, "chat.bsky.group.addMembers") == 1);
   CHECK(cs_request_contains(&s, "chat.bsky.group.addMembers", "\"members\":[\"did:plc:alice\"]"));
   CHECK(!cs_request_contains(&s, "chat.bsky.group.addMembers", "alice.test"));
   g = cobalt_session_chat_group();
   CHECK(g->member_count == 4);
   CHECK(g->total_members == 4);
   CHECK(cobalt_chat_group_member_index(g, "did:plc:alice") == 3);

   /* Removing sends the selected DID and the list loses it. */
   cs_set(&s, "chat.bsky.convo.getConvo", 200,
          group_view_json("g1", "Friday crew", 3, "join-code", "enabled"));
   cs_set(&s, "chat.bsky.convo.getConvoMembers", 200, group_members_three_json());
   CHECK(cobalt_session_begin_chat_group_remove("g1", "did:plc:carol"));
   CHECK(wait_job(&r) && r.ok);
   CHECK(cs_hits(&s, "chat.bsky.group.removeMembers") == 1);
   CHECK(cs_request_contains(&s, "chat.bsky.group.removeMembers", "\"did:plc:carol\""));
   g = cobalt_session_chat_group();
   CHECK(g->member_count == 3);
   CHECK(cobalt_chat_group_member_index(g, "did:plc:carol") == -1);

   /* A refused edit changes nothing and sends nothing: no member chosen, and a
    * list with nothing usable in it. */
   CHECK(!cobalt_session_begin_chat_group_remove("g1", ""));
   CHECK(cobalt_session_begin_chat_group_add("g1", "not a handle"));
   CHECK(wait_job(&r));
   CHECK(!r.ok);
   CHECK(cs_hits(&s, "chat.bsky.group.removeMembers") == 1);
   CHECK(cs_hits(&s, "chat.bsky.group.addMembers") == 1);
   CHECK(cobalt_session_chat_group()->member_count == 3);

   cs_stop(&s);
}

/* List writes through the same session entry points the screen uses: the
 * create/put bodies, the handle resolution behind an add, the record key behind
 * a remove, and an update that keeps the fields it did not edit. */
static void
test_list_writes(void)
{
   cs_server s;
   CHECK(cs_start(&s));
   char svc[64];
   snprintf(svc, sizeof svc, "http://127.0.0.1:%d", s.port);

   cs_set(&s, "com.atproto.server.createSession", 200,
      "{\"did\":\"did:plc:abc\",\"handle\":\"ewancroft.uk\","
      "\"accessJwt\":\"a.b.c\",\"refreshJwt\":\"d.e.f\",\"active\":true}");
   cs_set(&s, "com.atproto.repo.createRecord", 200,
      "{\"uri\":\"at://did:plc:abc/app.bsky.graph.list/new\",\"cid\":\"c1\"}");
   cs_set(&s, "com.atproto.repo.getRecord", 200,
      "{\"uri\":\"at://did:plc:abc/app.bsky.graph.list/1\",\"cid\":\"c2\","
      "\"value\":{\"$type\":\"app.bsky.graph.list\",\"name\":\"Old\","
      "\"description\":\"old text\",\"purpose\":\"app.bsky.graph.defs#curatelist\","
      "\"createdAt\":\"2026-10-01T10:00:00.000Z\",\"extra\":\"keep\"}}");
   cs_set(&s, "com.atproto.repo.putRecord", 200,
      "{\"uri\":\"at://did:plc:abc/app.bsky.graph.list/1\",\"cid\":\"c3\"}");
   cs_set(&s, "com.atproto.identity.resolveHandle", 200,
      "{\"did\":\"did:plc:bob\"}");
   cs_set(&s, "com.atproto.repo.deleteRecord", 200, "{}");

   cobalt_job_result r;
   CHECK(cobalt_session_begin_login(svc, "ewancroft.test", "app-pass"));
   CHECK(wait_job(&r) && r.ok);

   CHECK(cobalt_session_begin_list_create("Friends", "People I know",
                                           "app.bsky.graph.defs#curatelist"));
   CHECK(wait_job(&r) && r.ok);
   CHECK(cs_hits(&s, "com.atproto.repo.createRecord") == 1);
   CHECK(cs_request_contains(&s, "com.atproto.repo.createRecord",
                             "\"name\":\"Friends\""));
   CHECK(cs_request_contains(&s, "com.atproto.repo.createRecord",
                             "\"purpose\":\"app.bsky.graph.defs#curatelist\""));

   CHECK(cobalt_session_begin_list_update(
      "at://did:plc:abc/app.bsky.graph.list/1", "Close friends", "",
      "app.bsky.graph.defs#curatelist"));
   CHECK(wait_job(&r) && r.ok);
   CHECK(cs_hits(&s, "com.atproto.repo.getRecord") == 1);
   CHECK(cs_hits(&s, "com.atproto.repo.putRecord") == 1);
   CHECK(cs_request_contains(&s, "com.atproto.repo.putRecord",
                             "\"name\":\"Close friends\""));
   CHECK(cs_request_contains(&s, "com.atproto.repo.putRecord",
                             "\"createdAt\":\"2026-10-01T10:00:00.000Z\""));
   CHECK(cs_request_contains(&s, "com.atproto.repo.putRecord",
                             "\"extra\":\"keep\""));

   CHECK(cobalt_session_begin_list_add_member(
      "at://did:plc:abc/app.bsky.graph.list/1", "bob.test"));
   CHECK(wait_job(&r) && r.ok);
   CHECK(cs_hits(&s, "com.atproto.identity.resolveHandle") == 1);
   CHECK(cs_hits(&s, "com.atproto.repo.createRecord") == 2);
   CHECK(cs_request_contains(&s, "com.atproto.repo.createRecord",
                             "\"subject\":\"did:plc:bob\""));
   CHECK(cs_request_contains(&s, "com.atproto.repo.createRecord",
                             "\"list\":\"at://did:plc:abc/app.bsky.graph.list/1\""));

   CHECK(cobalt_session_begin_list_remove_member(
      "at://did:plc:abc/app.bsky.graph.listitem/1"));
   CHECK(wait_job(&r) && r.ok);
   CHECK(cs_hits(&s, "com.atproto.repo.deleteRecord") == 1);
   CHECK(cs_request_contains(&s, "com.atproto.repo.deleteRecord",
                             "\"rkey\":\"1\""));

   /* A refused save is a failure, not a success message, and the read it
    * replaced is still the one the next edit starts from. */
   cs_set(&s, "com.atproto.repo.putRecord", 500,
      "{\"error\":\"InternalServerError\",\"message\":\"try later\"}");
   CHECK(cobalt_session_begin_list_update(
      "at://did:plc:abc/app.bsky.graph.list/1", "Again", "",
      "app.bsky.graph.defs#curatelist"));
   CHECK(wait_job(&r));
   CHECK(!r.ok);
   CHECK(cs_hits(&s, "com.atproto.repo.getRecord") == 2);
   CHECK(cs_hits(&s, "com.atproto.repo.putRecord") == 2);

   cs_stop(&s);
}

/* Feed discovery and management: suggested generators, one generator's
 * detail, the v2 saved-feeds list, and save/pin/remove round-trips including
 * their failure messages. */
static void
test_feeds(void)
{
   cs_server s;
   CHECK(cs_start(&s));
   char svc[64];
   snprintf(svc, sizeof svc, "http://127.0.0.1:%d", s.port);
   cs_set(&s, "com.atproto.server.createSession", 200,
      "{\"did\":\"did:plc:abc\",\"handle\":\"ewancroft.uk\","
      "\"accessJwt\":\"a.b.c\",\"refreshJwt\":\"d.e.f\",\"active\":true}");
   cs_set(&s, "app.bsky.unspecced.getSuggestedFeeds", 200,
      "{\"feeds\":["
      "{\"uri\":\"at://did:plc:x/app.bsky.feed.generator/cats\",\"cid\":\"g1\","
      "\"did\":\"did:web:x\",\"creator\":{\"did\":\"did:plc:x\",\"handle\":\"x.test\"},"
      "\"displayName\":\"Cat Pics\",\"description\":\"Nothing but cats.\","
      "\"likeCount\":4200,\"indexedAt\":\"2026-10-01T10:00:00.000Z\"},"
      "{\"uri\":\"at://did:plc:y/app.bsky.feed.generator/dogs\",\"cid\":\"g2\","
      "\"did\":\"did:web:y\",\"creator\":{\"did\":\"did:plc:y\",\"handle\":\"y.test\"},"
      "\"displayName\":\"Dog Spotting\",\"description\":\"Good dogs only.\","
      "\"likeCount\":980,\"indexedAt\":\"2026-10-02T10:00:00.000Z\"}]}");
   cs_set(&s, "app.bsky.feed.getFeedGenerator", 200,
      "{\"view\":{\"uri\":\"at://did:plc:x/app.bsky.feed.generator/cats\",\"cid\":\"g1\","
      "\"did\":\"did:web:x\",\"creator\":{\"did\":\"did:plc:x\",\"handle\":\"x.test\"},"
      "\"displayName\":\"Cat Pics\",\"description\":\"Nothing but cats, all day.\","
      "\"likeCount\":4200,\"indexedAt\":\"2026-10-01T10:00:00.000Z\"},"
      "\"isOnline\":true,\"isValid\":true}");
   cs_set(&s, "app.bsky.actor.getPreferences", 200,
      "{\"preferences\":[{\"$type\":\"app.bsky.actor.defs#savedFeedsPrefV2\",\"items\":["
      "{\"type\":\"timeline\",\"value\":\"following\",\"pinned\":true,\"id\":\"a\"},"
      "{\"type\":\"feed\",\"value\":\"at://did:plc:x/app.bsky.feed.generator/cats\",\"pinned\":true,\"id\":\"b\"},"
      "{\"type\":\"feed\",\"value\":\"at://did:plc:x/app.bsky.feed.generator/poetry\",\"pinned\":false,\"id\":\"c\"}]}]}");
   cs_set(&s, "app.bsky.actor.putPreferences", 200, "{}");

   cobalt_job_result r;
   CHECK(cobalt_session_begin_login(svc, "ewancroft.test", "app-pass"));
   CHECK(wait_job(&r) && r.ok);

   /* Discovery lists the suggested generators. */
   CHECK(cobalt_session_begin_feed_discovery(NULL));
   CHECK(wait_job(&r) && r.ok);
   const cobalt_feed_discovery_page *page = cobalt_session_feed_discovery_results();
   CHECK(page->count == 2);
   CHECK_STR(page->generators[0].display_name, "Cat Pics");
   CHECK_STR(page->generators[1].uri, "at://did:plc:y/app.bsky.feed.generator/dogs");
   CHECK(page->generators[0].has_like_count && page->generators[0].like_count == 4200);
   CHECK(!page->has_more);

   /* One generator's detail, asked for by its URI. */
   CHECK(cobalt_session_begin_feed_generator(page->generators[0].uri));
   CHECK(wait_job(&r));
   if (!r.ok) printf("feed generator failed: %s\n", r.message);
   CHECK(r.ok);
   const cobalt_feed_generator *g = cobalt_session_feed_generator();
   CHECK(g != NULL);
   CHECK_STR(g->display_name, "Cat Pics");
   CHECK(g->has_like_count && g->like_count == 4200);
   CHECK(cs_request_path_contains(&s, "app.bsky.feed.getFeedGenerator", "feed="));

   /* The v2 saved-feeds list: two feeds, the first pinned. */
   CHECK(cobalt_session_begin_saved_feeds_v2());
   CHECK(wait_job(&r) && r.ok);
   const cobalt_saved_feeds_v2 *v2 = cobalt_session_saved_feeds_v2();
   CHECK(v2->count == 2);
   CHECK_STR(v2->entries[0].uri, "at://did:plc:x/app.bsky.feed.generator/cats");
   CHECK(v2->entries[0].pinned);
   CHECK(!v2->entries[1].pinned);

   /* Saving a feed round-trips the whole preferences array through
    * putPreferences and invalidates the cached list. */
   CHECK(cobalt_session_begin_save_feed("at://did:plc:y/app.bsky.feed.generator/dogs", false));
   CHECK(wait_job(&r));
   if (!r.ok) printf("save feed failed: %s\n", r.message);
   CHECK(r.ok);
   CHECK(cs_hits(&s, "app.bsky.actor.putPreferences") == 1);
   CHECK(cs_request_contains(&s, "app.bsky.actor.putPreferences", "dogs"));
   CHECK(cs_request_contains(&s, "app.bsky.actor.putPreferences", "savedFeedsPrefV2"));
   /* A newly saved feed carries the id app.bsky.actor.defs#savedFeed requires,
    * and the account's other preferences ride along untouched. */
   CHECK(cs_request_contains(&s, "app.bsky.actor.putPreferences", "\"id\":\"3"));
   CHECK(cobalt_session_saved_feeds_v2()->count == 0);
   CHECK(cobalt_session_begin_saved_feeds_v2());
   CHECK(wait_job(&r) && r.ok);
   CHECK(cobalt_session_saved_feeds_v2()->count == 2);

   /* Pin and remove are also putPreferences round-trips. */
   CHECK(cobalt_session_begin_pin_feed("at://did:plc:x/app.bsky.feed.generator/poetry", true));
   CHECK(wait_job(&r) && r.ok);
   CHECK(cobalt_session_begin_remove_feed("at://did:plc:x/app.bsky.feed.generator/poetry"));
   CHECK(wait_job(&r) && r.ok);
   CHECK(cs_hits(&s, "app.bsky.actor.putPreferences") == 3);

   /* When the preferences cannot be read, nothing is written: a write built
    * from nothing would replace everything the account has saved. */
   cs_set(&s, "app.bsky.actor.getPreferences", 500,
      "{\"error\":\"InternalServerError\",\"message\":\"boom\"}");
   const int puts_before = cs_hits(&s, "app.bsky.actor.putPreferences");
   CHECK(cobalt_session_begin_save_feed("at://did:plc:y/app.bsky.feed.generator/dogs", false));
   CHECK(wait_job(&r));
   CHECK(!r.ok);
   CHECK(strstr(r.message, "nothing was changed") != NULL);
   CHECK(cobalt_session_begin_remove_feed("at://did:plc:x/app.bsky.feed.generator/cats"));
   CHECK(wait_job(&r));
   CHECK(!r.ok);
   CHECK(cs_hits(&s, "app.bsky.actor.putPreferences") == puts_before);
   cs_set(&s, "app.bsky.actor.getPreferences", 200,
      "{\"preferences\":[{\"$type\":\"app.bsky.actor.defs#savedFeedsPrefV2\",\"items\":[]}]}");

   /* A failing mutation reports the failure. */
   cs_set(&s, "app.bsky.actor.putPreferences", 400,
      "{\"error\":\"InvalidRequest\",\"message\":\"too many feeds\"}");
   CHECK(cobalt_session_begin_save_feed("at://did:plc:y/app.bsky.feed.generator/dogs", false));
   CHECK(wait_job(&r));
   CHECK(!r.ok);
   CHECK(r.message[0] != '\0');

   /* A failed discovery reports too, and the previous page is still held. */
   cs_set(&s, "app.bsky.unspecced.getSuggestedFeeds", 500,
      "{\"error\":\"InternalServerError\",\"message\":\"boom\"}");
   CHECK(cobalt_session_begin_feed_discovery(NULL));
   CHECK(wait_job(&r));
   CHECK(!r.ok);
   CHECK(r.message[0] != '\0');
   CHECK(cobalt_session_feed_discovery_results()->count == 2);

   /* Content-label settings: one preference is written, the label context is
    * rebuilt from the server's copy, and a refused read or write changes
    * nothing. The account is signed in as did:plc:abc above. */
   cs_set(&s, "app.bsky.actor.getPreferences", 200,
      "{\"preferences\":[{\"$type\":\"app.bsky.actor.defs#adultContentPref\",\"enabled\":true},"
      "{\"$type\":\"app.bsky.actor.defs#contentLabelPref\",\"label\":\"porn\",\"visibility\":\"hide\"},"
      "{\"$type\":\"app.bsky.actor.defs#savedFeedsPrefV2\",\"items\":[]}]}");
   cs_set(&s, "app.bsky.actor.putPreferences", 200, "{}");
   {
      const int puts = cs_hits(&s, "app.bsky.actor.putPreferences");
      CHECK(cobalt_session_begin_label_pref("porn", "warn"));
      CHECK(wait_job(&r) && r.ok);
      CHECK(cs_hits(&s, "app.bsky.actor.putPreferences") == puts + 1);
      CHECK(cs_request_contains(&s, "app.bsky.actor.putPreferences", "\"label\":\"porn\""));
      CHECK(cs_request_contains(&s, "app.bsky.actor.putPreferences", "\"visibility\":\"warn\""));
      /* The old porn entry is replaced, not kept beside the new one. */
      CHECK(!cs_request_contains(&s, "app.bsky.actor.putPreferences", "\"visibility\":\"hide\""));
      /* The adult switch and the saved feeds ride along untouched. */
      CHECK(cs_request_contains(&s, "app.bsky.actor.putPreferences", "adultContentPref"));
      CHECK(cs_request_contains(&s, "app.bsky.actor.putPreferences", "savedFeedsPrefV2"));
   }
   /* After the write the server reports the new value; the context follows it. */
   cs_set(&s, "app.bsky.actor.getPreferences", 200,
      "{\"preferences\":[{\"$type\":\"app.bsky.actor.defs#adultContentPref\",\"enabled\":true},"
      "{\"$type\":\"app.bsky.actor.defs#contentLabelPref\",\"label\":\"porn\",\"visibility\":\"warn\"}]}");
   CHECK(cobalt_session_begin_label_pref("porn", "warn"));
   CHECK(wait_job(&r) && r.ok);
   CHECK(strcmp(cobalt_labels_visibility("porn"), "warn") == 0);
   CHECK(cobalt_labels_adult_enabled());

   /* A refused read writes nothing and says so. */
   cs_set(&s, "app.bsky.actor.getPreferences", 500,
      "{\"error\":\"InternalServerError\",\"message\":\"boom\"}");
   {
      const int puts = cs_hits(&s, "app.bsky.actor.putPreferences");
      CHECK(cobalt_session_begin_label_pref("sexual", "hide"));
      CHECK(wait_job(&r));
      CHECK(!r.ok);
      CHECK(strstr(r.message, "nothing was changed") != NULL);
      CHECK(cs_hits(&s, "app.bsky.actor.putPreferences") == puts);
   }

   /* A refused write leaves the account's previous setting in force. */
   cs_set(&s, "app.bsky.actor.getPreferences", 200,
      "{\"preferences\":[{\"$type\":\"app.bsky.actor.defs#adultContentPref\",\"enabled\":true},"
      "{\"$type\":\"app.bsky.actor.defs#contentLabelPref\",\"label\":\"porn\",\"visibility\":\"warn\"}]}");
   cs_set(&s, "app.bsky.actor.putPreferences", 400,
      "{\"error\":\"InvalidRequest\",\"message\":\"nope\"}");
   CHECK(cobalt_session_begin_label_pref("porn", "hide"));
   CHECK(wait_job(&r));
   CHECK(!r.ok);
   CHECK(strstr(r.message, "It is unchanged") != NULL);
   CHECK(strcmp(cobalt_labels_visibility("porn"), "warn") == 0);

   /* A fresh context reads the global defaults before any post is decided:
    * nudity is ignored by default, porn is hidden with adult content off. */
   cobalt_labels_reset();
   CHECK(strcmp(cobalt_labels_visibility("nudity"), "ignore") == 0);
   CHECK(strcmp(cobalt_labels_visibility("porn"), "hide") == 0);

   /* A value that is not a visibility is refused before any request. */
   {
      const int puts = cs_hits(&s, "app.bsky.actor.putPreferences");
      CHECK(cobalt_session_begin_label_pref("porn", "maybe"));
      CHECK(wait_job(&r));
      CHECK(!r.ok);
      CHECK(cs_hits(&s, "app.bsky.actor.putPreferences") == puts);
   }

   cs_stop(&s);
}

/* --- console OAuth, against a mock of atproto/oauth_ops.h --- */

static struct {
   char pds[64];
   SDL_atomic_t approve, polls, ends, attaches, revokes;
   SDL_atomic_t detaches;
   cobalt_oauth_status poll_status, attach_status, revoke_status;
   char revoked_token[COBALT_JWT_MAX];
   bool saved_at_revoke;
   char token[32];
} mock;

static cobalt_oauth_status
mock_begin(void *ctx, const char *handle, const char *scope,
           cobalt_oauth_prompt *prompt, void **pending)
{
   (void) ctx;
   CHECK(strcmp(handle, "ewancroft.uk") == 0);
   CHECK(scope == cobalt_oauth_scope());
   snprintf(prompt->url, sizeof prompt->url,
            "https://auth.example.com/authorize?request_uri=urn:x:1");
   snprintf(prompt->short_url, sizeof prompt->short_url, "https://x.test/go");
   snprintf(prompt->code, sizeof prompt->code, "WXYZ");
   *pending = &mock;
   return COBALT_OAUTH_OK;
}

static cobalt_oauth_status
mock_poll(void *pending, cobalt_oauth_callback *cb)
{
   (void) pending;
   SDL_AtomicAdd(&mock.polls, 1);
   if (SDL_AtomicGet(&mock.approve)) {
      snprintf(cb->code, sizeof cb->code, "from-relay");
      return COBALT_OAUTH_OK;
   }
   return mock.poll_status;
}

static SDL_atomic_t mock_longest;

static cobalt_oauth_status
mock_typed(void *pending, const char *text, cobalt_oauth_callback *cb)
{
   (void) pending;
   if ((int) strlen(text) > SDL_AtomicGet(&mock_longest)) {
      SDL_AtomicSet(&mock_longest, (int) strlen(text));
   }
   if (strcmp(text, "offline") == 0) {
      return COBALT_OAUTH_TRANSPORT;
   }
   if (strcmp(text, "stale") == 0) {
      return COBALT_OAUTH_EXPIRED;
   }
   if (strcmp(text, "right") != 0) {
      return COBALT_OAUTH_BAD_INPUT;
   }
   snprintf(cb->code, sizeof cb->code, "typed");
   return COBALT_OAUTH_OK;
}

static cobalt_oauth_status
mock_complete(void *pending, const cobalt_oauth_callback *cb, cobalt_stored_session *s)
{
   (void) pending;
   CHECK(cb->code[0] != '\0');
   snprintf(s->service, sizeof s->service, "%s", mock.pds);
   snprintf(s->handle, sizeof s->handle, "ewancroft.uk");
   snprintf(s->did, sizeof s->did, "did:plc:abcdefghijklmnopqrstuvwx");
   snprintf(s->issuer, sizeof s->issuer, "https://auth.example.com");
   snprintf(s->session_json, sizeof s->session_json, "%s", mock.token);
   return COBALT_OAUTH_OK;
}

static void
mock_end(void *pending)
{
   (void) pending;
   SDL_AtomicAdd(&mock.ends, 1);
}

static cobalt_oauth_status
mock_attach(void *ctx, void *agent, const cobalt_stored_session *s,
            cobalt_oauth_persist_fn persist, void *userdata)
{
   (void) ctx;
   const int n = SDL_AtomicAdd(&mock.attaches, 1) + 1;
   if (mock.attach_status != COBALT_OAUTH_OK) {
      return mock.attach_status;
   }
   /* The first use rotates the token, saved before anything uses it. */
   static cobalt_stored_session next;
   next = *s;
   snprintf(next.session_json, sizeof next.session_json, "rotated-%d", n);
   if (!persist(&next, userdata)) {
      return COBALT_OAUTH_FAILED;
   }
   return wf_agent_set_bearer(agent, "access", s->handle, s->did) == WF_OK
             ? COBALT_OAUTH_OK : COBALT_OAUTH_FAILED;
}

static cobalt_oauth_status
mock_revoke(void *ctx, const cobalt_stored_session *s)
{
   (void) ctx;
   SDL_AtomicAdd(&mock.revokes, 1);
   snprintf(mock.revoked_token, sizeof mock.revoked_token, "%.*s",
            (int) sizeof mock.revoked_token - 1, s->session_json);
   mock.saved_at_revoke = cobalt_session_store_exists();
   return mock.revoke_status;
}

static void
mock_detach(void *ctx)
{
   (void) ctx;
   SDL_AtomicAdd(&mock.detaches, 1);
}

static const cobalt_oauth_ops MOCK_OPS = {
   NULL, mock_begin, mock_poll, mock_typed, mock_complete, mock_end,
   mock_attach, mock_revoke, mock_detach,
};

static bool
wait_prompt(void)
{
   for (int i = 0; i < 1000; i++) {
      if (cobalt_session_pair_url()[0]) return true;
      SDL_Delay(5);
   }
   return false;
}

static bool
stored_is(cobalt_session_kind kind, const char *refresh)
{
   cobalt_stored_session s;
   return cobalt_session_store_load(&s) && s.kind == kind &&
          (!refresh || strcmp(kind == COBALT_SESSION_OAUTH ? s.session_json : s.refresh_jwt, refresh) == 0);
}

static void
test_console_oauth(const char *svc)
{
   cobalt_job_result r;
   snprintf(mock.pds, sizeof mock.pds, "%s", svc);
   snprintf(mock.token, sizeof mock.token, "first");
   mock.poll_status = COBALT_OAUTH_PENDING;
   /* The store needs the generator; the host run has no seed of its own. */
   unsigned char seed[COBALT_ENTROPY_SEED_SIZE];
   memset(seed, 0x5a, sizeof seed);
   CHECK(cobalt_rng_init(seed, sizeof seed));

   /* Nothing installed: not offered, and nothing starts. */
   CHECK(!cobalt_session_oauth_direct_available());
   CHECK(!cobalt_session_begin_oauth_direct("ewancroft.uk"));

   cobalt_oauth_set_ops(&MOCK_OPS);
   CHECK(cobalt_session_oauth_direct_available());
   CHECK(!cobalt_session_begin_oauth_direct("did:plc:abc"));

   cobalt_signin screen;
   cobalt_signin_init(&screen);
   const cobalt_input x = press(COBALT_BTN_ALT_X);
   const cobalt_input b = press(COBALT_BTN_BACK);

   /* B on the waiting screen cancels, and nothing is kept. */
   cobalt_session_store_clear();
   CHECK(cobalt_session_begin_oauth_direct("ewancroft.uk"));
   CHECK(wait_prompt());
   CHECK(cobalt_session_code_entry());
   CHECK_STR(cobalt_session_pair_short_url(), "https://x.test/go");
   CHECK_STR(cobalt_session_pair_code(), "WXYZ");
   CHECK(cobalt_signin_update(&screen, &b) == COBALT_SIGNIN_STAY);
   CHECK(wait_job(&r));
   CHECK(!r.ok);
   CHECK(strstr(r.message, "cancelled") != NULL);
   CHECK(!cobalt_session_store_exists());
   CHECK(cobalt_session_pair_url()[0] == '\0');
   CHECK(SDL_AtomicGet(&mock.ends) == 1);
   CHECK(!cobalt_session_submit_code("right"));

   /* X opens the keyboard while polling goes on; a wrong code is said so and
    * the wait continues, the right one finishes it. */
   CHECK(cobalt_session_begin_oauth_direct("ewancroft.uk"));
   CHECK(wait_prompt());
   CHECK(cobalt_signin_update(&screen, &x) == COBALT_SIGNIN_STAY);
   CHECK(screen.typing_code);
   CHECK(cobalt_session_submit_code("wrong"));
   for (int i = 0; i < 1000 && !cobalt_session_code_note()[0]; i++) SDL_Delay(5);
   CHECK(strstr(cobalt_session_code_note(), "not accepted") != NULL);
   CHECK(cobalt_session_busy());
   CHECK(cobalt_session_submit_code("right"));
   CHECK(wait_job(&r));
   CHECK(r.ok);
   CHECK(cobalt_session_state() == COBALT_AUTH_SIGNED_IN);
   CHECK_STR(cobalt_session_handle(), "ewancroft.uk");
   /* The screen drops the keyboard once the wait is over. */
   const cobalt_input none = { 0 };
   cobalt_signin_update(&screen, &none);
   CHECK(!screen.typing_code);
   CHECK(stored_is(COBALT_SESSION_OAUTH, "rotated-1"));

   /* A job after sign-in must not overwrite the OAuth session. */
   CHECK(cobalt_session_begin_timeline(false));
   CHECK(wait_job(&r) && r.ok);
   CHECK(stored_is(COBALT_SESSION_OAUTH, "rotated-1"));

   /* Resume goes through attach; a dropped network keeps the session. */
   CHECK(cobalt_session_begin_resume());
   CHECK(wait_job(&r) && r.ok);
   CHECK(stored_is(COBALT_SESSION_OAUTH, "rotated-2"));
   mock.attach_status = COBALT_OAUTH_TRANSPORT;
   CHECK(cobalt_session_begin_resume());
   CHECK(wait_job(&r) && !r.ok);
   CHECK(stored_is(COBALT_SESSION_OAUTH, "rotated-2"));
   /* Each attached agent freed was detached; the failed attach was not. */
   CHECK(SDL_AtomicGet(&mock.detaches) == 2);

   /* A build without the core leaves it alone. */
   cobalt_oauth_set_ops(NULL);
   CHECK(cobalt_session_begin_resume());
   CHECK(wait_job(&r) && !r.ok);
   CHECK(stored_is(COBALT_SESSION_OAUTH, "rotated-2"));
   cobalt_oauth_set_ops(&MOCK_OPS);

   /* A definite refusal does not. */
   mock.attach_status = COBALT_OAUTH_REJECTED;
   CHECK(cobalt_session_begin_resume());
   CHECK(wait_job(&r) && !r.ok);
   CHECK(!cobalt_session_store_exists());
   mock.attach_status = COBALT_OAUTH_OK;

   /* An expired request says so. */
   mock.poll_status = COBALT_OAUTH_EXPIRED;
   CHECK(cobalt_session_begin_oauth_direct("ewancroft.uk"));
   CHECK(wait_job(&r) && !r.ok);
   CHECK(strstr(r.message, "expired") != NULL);
   mock.poll_status = COBALT_OAUTH_PENDING;

   /* Approval through the relay, then sign-out revokes what is saved, while it
    * is still saved. */
   SDL_AtomicSet(&mock.approve, 1);
   SDL_AtomicSet(&mock.revokes, 0);
   CHECK(cobalt_session_begin_oauth_direct("ewancroft.uk"));
   CHECK(wait_job(&r) && r.ok);
   char token[COBALT_JWT_MAX];
   snprintf(token, sizeof token, "rotated-%d", SDL_AtomicGet(&mock.attaches));
   CHECK(cobalt_session_begin_logout());
   CHECK(wait_job(&r) && r.ok);
   CHECK(r.message[0] == '\0');
   CHECK(SDL_AtomicGet(&mock.revokes) == 1);
   CHECK(mock.saved_at_revoke);
   CHECK_STR(mock.revoked_token, token);
   CHECK(!cobalt_session_store_exists());

   /* A revoke that fails still signs out here, and says so. */
   mock.revoke_status = COBALT_OAUTH_TRANSPORT;
   CHECK(cobalt_session_begin_oauth_direct("ewancroft.uk"));
   CHECK(wait_job(&r) && r.ok);
   CHECK(cobalt_session_begin_logout());
   CHECK(wait_job(&r) && r.ok);
   CHECK(strstr(r.message, "not told") != NULL);
   CHECK(!cobalt_session_store_exists());
   CHECK(cobalt_session_state() == COBALT_AUTH_SIGNED_OUT);
   mock.revoke_status = COBALT_OAUTH_OK;

   /* An older sign-in whose owner cannot be checked is left, and said. */
   {
      const char *root = cobalt_data_root();
      char before[512];
      snprintf(before, sizeof(before), "%s", root);
      char cmd[2048];
      snprintf(cmd, sizeof(cmd),
               "rm -rf '%s/held' && mkdir -p '%s/held/users' && "
               "printf garbage > '%s/held/users/legacy-claim' && "
               "printf older > '%s/held/session.dat'",
               before, before, before, before);
      CHECK(system(cmd) == 0);
      char held[600];
      snprintf(held, sizeof(held), "%s/held", before);
      cobalt_test_set_root(held);
      CHECK(cobalt_userdata_init(0x80000001u) == COBALT_USERDATA_READY);
      CHECK(cobalt_session_begin_logout());
      CHECK(wait_job(&r) && r.ok);
      CHECK(strstr(r.message, "Signed out. An older sign-in on the card was left") != NULL);
      char older[700];
      snprintf(older, sizeof(older), "%s/session.dat", held);
      CHECK(access(older, F_OK) == 0);
      cobalt_test_set_root(before);
      CHECK(cobalt_userdata_init(0x80000001u) == COBALT_USERDATA_READY);
   }

   /* A sign-in that is kept replaces an older one still waiting to move. */
   {
      char before[512];
      snprintf(before, sizeof(before), "%s", cobalt_data_root());
      char cmd[2048];
      snprintf(cmd, sizeof(cmd),
               "rm -rf '%s/kept' && mkdir -p '%s/kept' && "
               "printf older > '%s/kept/session.dat'", before, before, before);
      CHECK(system(cmd) == 0);
      char kept[600];
      snprintf(kept, sizeof(kept), "%s/kept", before);
      cobalt_test_set_root(kept);
      cobalt_userdata_set_rename_for_test(refuse_all_renames);
      CHECK(cobalt_userdata_init(0x80000001u) == COBALT_USERDATA_READY);
      cobalt_userdata_set_rename_for_test(NULL);
      char mark[700];
      snprintf(mark, sizeof(mark), "%s/users/0/legacy-refused", kept);
      CHECK(access(mark, F_OK) != 0);
      CHECK(cobalt_session_begin_oauth_direct("ewancroft.uk"));
      CHECK(wait_job(&r) && r.ok);
      CHECK(access(mark, F_OK) == 0);
      CHECK(cobalt_session_begin_logout());
      CHECK(wait_job(&r) && r.ok);
      cobalt_test_set_root(before);
      CHECK(cobalt_userdata_init(0x80000001u) == COBALT_USERDATA_READY);
   }

   /* A typed code that hits a dead network or a dead request says which. */
   SDL_AtomicSet(&mock.approve, 0);
   CHECK(cobalt_session_begin_oauth_direct("ewancroft.uk"));
   CHECK(wait_prompt());
   CHECK(cobalt_session_submit_code("offline"));
   for (int i = 0; i < 1000 && !cobalt_session_code_note()[0]; i++) SDL_Delay(5);
   CHECK(strstr(cobalt_session_code_note(), "Could not reach") != NULL);
   CHECK(cobalt_session_submit_code("stale"));
   CHECK(wait_job(&r) && !r.ok);
   CHECK(strstr(r.message, "expired") != NULL);

   /* A lost relay reply asks for the typed code and keeps waiting. */
   mock.poll_status = COBALT_OAUTH_REPLY_LOST;
   CHECK(cobalt_session_begin_oauth_direct("ewancroft.uk"));
   for (int i = 0; i < 1000 && !cobalt_session_code_note()[0]; i++) SDL_Delay(5);
   CHECK(strstr(cobalt_session_code_note(), "reply was lost") != NULL);
   /* The relay is not asked again, so what is said about a typed code stays. */
   const int polled = SDL_AtomicGet(&mock.polls);
   CHECK(cobalt_session_submit_code("wrong"));
   SDL_Delay(3500);
   CHECK(strstr(cobalt_session_code_note(), "not accepted") != NULL);
   CHECK(SDL_AtomicGet(&mock.polls) == polled);
   /* The longest string the relay draft can ask someone to type. */
   char longest[COBALT_OAUTH_TYPED_MAX];
   memset(longest, 'c', sizeof longest - 1);
   longest[sizeof longest - 1] = '\0';
   CHECK(cobalt_session_submit_code(longest));
   for (int i = 0; i < 1000 && SDL_AtomicGet(&mock_longest) < (int) strlen(longest); i++) {
      SDL_Delay(5);
   }
   CHECK(SDL_AtomicGet(&mock_longest) == (int) strlen(longest));
   CHECK(cobalt_session_submit_code("right"));
   CHECK(wait_job(&r) && r.ok);
   mock.poll_status = COBALT_OAUTH_PENDING;

   /* Approved but unusable for now: kept, and said so. */
   SDL_AtomicSet(&mock.approve, 1);
   mock.attach_status = COBALT_OAUTH_TRANSPORT;
   CHECK(cobalt_session_begin_oauth_direct("ewancroft.uk"));
   CHECK(wait_job(&r) && !r.ok);
   CHECK(strstr(r.message, "saved") != NULL);
   CHECK(stored_is(COBALT_SESSION_OAUTH, "first"));
   mock.attach_status = COBALT_OAUTH_OK;

   /* Replacing a sign-in the server cannot be told about is not silent. */
   mock.revoke_status = COBALT_OAUTH_TRANSPORT;
   CHECK(cobalt_session_begin_oauth_direct("ewancroft.uk"));
   CHECK(wait_job(&r) && r.ok);
   CHECK(strstr(r.message, "not revoked") != NULL);
   mock.revoke_status = COBALT_OAUTH_OK;
   SDL_AtomicSet(&mock.approve, 1);

   /* An app-password sign-in over an OAuth session revokes it. */
   CHECK(cobalt_session_begin_oauth_direct("ewancroft.uk"));
   CHECK(wait_job(&r) && r.ok);
   SDL_AtomicSet(&mock.revokes, 0);
   CHECK(cobalt_session_begin_login(svc, "ewancroft.test", "app-pass"));
   CHECK(wait_job(&r) && r.ok);
   CHECK(SDL_AtomicGet(&mock.revokes) == 1);
   CHECK(stored_is(COBALT_SESSION_LEGACY, "d.e.f"));

   /* An app-password sign-in that cannot be saved still ends the OAuth one, so
    * it does not come back at the next start. */
   CHECK(cobalt_session_begin_oauth_direct("ewancroft.uk"));
   CHECK(wait_job(&r) && r.ok);
   char blocked[512];
   CHECK(cobalt_user_path(blocked, sizeof blocked, "session.dat.tmp"));
   CHECK(mkdir(blocked, 0700) == 0);
   SDL_AtomicSet(&mock.revokes, 0);
   CHECK(cobalt_session_begin_login(svc, "ewancroft.test", "app-pass"));
   CHECK(wait_job(&r) && r.ok);
   CHECK(strstr(r.message, "could not be saved") != NULL);
   CHECK(SDL_AtomicGet(&mock.revokes) == 1);
   (void) rmdir(blocked);
   CHECK(!cobalt_session_store_exists());

   SDL_AtomicSet(&mock.approve, 0);
   cobalt_oauth_set_ops(NULL);
   /* The rest of the run expects no saved session and no generator. */
   cobalt_session_store_clear();
   cobalt_rng_shutdown();
}

/* A start-up resume keeps the saved sign-in through a temporary failure, and
 * clears it only when the server refuses the credentials. */
static bool
resume_keeps(const char *service)
{
   static cobalt_stored_session s;
   memset(&s, 0, sizeof(s));
   s.kind = COBALT_SESSION_LEGACY;
   snprintf(s.service, sizeof(s.service), "%s", service);
   snprintf(s.handle, sizeof(s.handle), "ewancroft.uk");
   snprintf(s.did, sizeof(s.did), "did:plc:abc");
   snprintf(s.access_jwt, sizeof(s.access_jwt), "a.b.c");
   snprintf(s.refresh_jwt, sizeof(s.refresh_jwt), "d.e.f");
   CHECK(cobalt_session_store_save(&s));

   cobalt_job_result r;
   CHECK(cobalt_session_begin_resume());
   CHECK(wait_job(&r) && !r.ok);
   return stored_is(COBALT_SESSION_LEGACY, "d.e.f");
}

static void
test_resume_failures(void)
{
   static const struct {
      int status;
      const char *body;
      bool keep;
   } CASES[] = {
      { 500, "{\"error\":\"InternalServerError\"}", true },
      { 502, "<html>bad gateway</html>", true },
      { 503, "{\"error\":\"NotEnoughResources\"}", true },
      { 504, "", true },
      { 408, "", true },
      { 429, "{\"error\":\"RateLimitExceeded\"}", true },
      { 401, "{\"error\":\"AuthenticationRequired\"}", false },
      { 400, "{\"error\":\"ExpiredToken\"}", false },
      { 400, "{\"error\":\"AccountTakedown\"}", false },
      { 403, "{\"error\":\"AccountDeactivated\"}", false },
   };

   unsigned char seed[COBALT_ENTROPY_SEED_SIZE];
   memset(seed, 0x5a, sizeof seed);
   CHECK(cobalt_rng_init(seed, sizeof seed));

   wf_mock_pds *pds = NULL;
   int port = 0;
   char svc[64];
   CHECK(wf_mock_pds_start(&pds, &port) == WF_OK);
   snprintf(svc, sizeof svc, "http://127.0.0.1:%d", port);

   for (size_t i = 0; i < sizeof(CASES) / sizeof(CASES[0]); i++) {
      CHECK(wf_mock_pds_register_status(pds, "com.atproto.server.refreshSession",
                                        (unsigned) CASES[i].status,
                                        CASES[i].body) == WF_OK);
      const bool kept = resume_keeps(svc);
      /* Gone from the card, not merely unreadable. */
      if (!CASES[i].keep) {
         CHECK(!cobalt_session_store_exists());
      }
      checks++;
      if (kept != CASES[i].keep) {
         failures++;
         printf("FAIL resume after HTTP %d %s: sign-in %s\n", CASES[i].status,
                CASES[i].body, kept ? "kept" : "deleted");
      }
   }

   /* What a server error kept still signs in once the server is back. */
   CHECK(wf_mock_pds_register_status(pds, "com.atproto.server.refreshSession", 503,
                                     "") == WF_OK);
   CHECK(resume_keeps(svc));
   CHECK(wf_mock_pds_register(pds, "com.atproto.server.refreshSession",
      "{\"did\":\"did:plc:abc\",\"handle\":\"ewancroft.uk\","
      "\"accessJwt\":\"g.h.i\",\"refreshJwt\":\"j.k.l\",\"active\":true}") == WF_OK);
   cobalt_job_result r;
   CHECK(cobalt_session_begin_resume());
   CHECK(wait_job(&r) && r.ok);
   CHECK(stored_is(COBALT_SESSION_LEGACY, "j.k.l"));

   /* No answer at all. */
   wf_mock_pds_stop(pds);
   CHECK(resume_keeps(svc));
   wf_mock_pds_free(pds);

   cobalt_session_store_clear();
   cobalt_rng_shutdown();
}

int
main(int argc, char **argv)
{
   /* A scratch data directory and a made-up console user, so the per-user
    * paths run here as they do on a console. */
   cobalt_test_set_root(argc > 1 ? argv[1] : "build/e2e-data");
   CHECK(cobalt_userdata_init(0x80000001u) == COBALT_USERDATA_READY);
   test_muted_words();
   test_labels();
   /* Init reports a blocker on the host (no CA file, no console entropy, no
    * mbedTLS RNG hook). Those gate HTTPS on the console and are irrelevant to
    * plain HTTP against localhost; the worker runs regardless. */
   (void) cobalt_session_init();
   printf("session blocker: %s\n", cobalt_session_blocker() ? cobalt_session_blocker() : "none");

   wf_mock_pds *pds = NULL;
   int port = 0;
   CHECK(wf_mock_pds_start(&pds, &port) == WF_OK);

   wf_mock_pds_register(pds, "com.atproto.server.createSession",
      "{\"did\":\"did:plc:abc\",\"handle\":\"ewancroft.uk\","
      "\"accessJwt\":\"a.b.c\",\"refreshJwt\":\"d.e.f\",\"active\":true}");

   char tl[2048];
   snprintf(tl, sizeof tl, "{\"feed\":[{\"post\":%s},{\"post\":%s}],\"cursor\":\"c1\"}",
            post_json("1", "hello timeline"), post_json("2", "second"));
   wf_mock_pds_register(pds, "app.bsky.feed.getTimeline", tl);

   char sr[1024];
   snprintf(sr, sizeof sr, "{\"posts\":[{\"uri\":\"at://did:plc:abc/app.bsky.feed.post/3\","
      "\"cid\":\"bafy3\",\"author\":{\"did\":\"did:plc:abc\",\"handle\":\"ewancroft.uk\"},"
      "\"record\":{\"text\":\"found by search\",\"createdAt\":\"2026-10-01T10:00:00.000Z\","
      "\"facets\":[{\"index\":{\"byteStart\":9,\"byteEnd\":15},\"features\":"
      "[{\"$type\":\"app.bsky.richtext.facet#link\",\"uri\":\"https://x.io\"}]},"
      "{\"index\":{\"byteStart\":3,\"byteEnd\":99},\"features\":"
      "[{\"$type\":\"app.bsky.richtext.facet#tag\",\"tag\":\"t\"}]},"
      "{\"index\":{\"byteStart\":40,\"byteEnd\":50},\"features\":"
      "[{\"$type\":\"app.bsky.richtext.facet#mention\",\"did\":\"did:plc:b\"}]}]},"
      "\"likeCount\":0,\"repostCount\":0,\"replyCount\":0,"
      "\"indexedAt\":\"2026-10-01T10:00:00.000Z\"}],\"cursor\":\"s1\"}");
   wf_mock_pds_register(pds, "app.bsky.feed.searchPosts", sr);

   char fd[1024];
   snprintf(fd, sizeof fd, "{\"feed\":[{\"post\":%s}]}",
            post_json("4", "from a custom feed"));
   wf_mock_pds_register(pds, "app.bsky.feed.getFeed", fd);

   char svc[64];
   snprintf(svc, sizeof svc, "http://127.0.0.1:%d", port);

   cobalt_job_result r;

   /* A PDS with no createSession answers with an error envelope; its message
    * should reach the sign-in screen. */
   {
      wf_mock_pds *bad = NULL;
      int bad_port = 0;
      char bad_svc[64];
      CHECK(wf_mock_pds_start(&bad, &bad_port) == WF_OK);
      snprintf(bad_svc, sizeof bad_svc, "http://127.0.0.1:%d", bad_port);
      CHECK(cobalt_session_begin_login(bad_svc, "ewancroft.test", "nope"));
      CHECK(wait_job(&r));
      CHECK(!r.ok);
      printf("failed login message: %s\n", r.message);
      CHECK(strstr(r.message, "Server said:") != NULL);
      wf_mock_pds_stop(bad);
      wf_mock_pds_free(bad);
   }

   /* OAuth through a node, driven by Wolfram's pairing client. A node that
    * reports a terminal error ends the attempt with its message; one that
    * completes yields a signed-in session for the handle it names. */
   {
      wf_mock_pds *node = NULL;
      int node_port = 0;
      char node_url[64];
      CHECK(wf_mock_pds_start(&node, &node_port) == WF_OK);
      snprintf(node_url, sizeof node_url, "http://127.0.0.1:%d", node_port);
      wf_mock_pds_register(node, "uk.ewancroft.oauth.begin",
         "{\"pair_code\":\"abc123\",\"pair_url\":\"https://auth.example.com/pair/abc123\"}");
      wf_mock_pds_register(node, "uk.ewancroft.oauth.poll",
         "{\"status\":\"error\",\"message\":\"This pairing request expired.\"}");
      s_client_rng = NULL;
      s_rng_client = NULL;
      s_paired_as_set_up = false;
      const unsigned before_pairing = s_client_rng_calls;
      CHECK(cobalt_session_begin_oauth(node_url, "ewancroft.uk"));
      CHECK(wait_job(&r));
      CHECK(!r.ok);
      CHECK(strstr(r.message, "expired") != NULL);
      CHECK(cobalt_session_pair_url()[0] == '\0');
      CHECK(s_client_rng_calls == before_pairing + 1);
      CHECK(s_client_rng == cobalt_rng_mbedtls);
      CHECK(s_paired_as_set_up);
      /* The mock does record a pairing that goes ahead. */
      const char *asked = NULL, *how = NULL, *sent = NULL;
      CHECK(wf_mock_pds_get_last_request(node, &asked, &how, &sent) == WF_OK);
      CHECK(asked != NULL && strcmp(asked, "uk.ewancroft.oauth.poll") == 0);

      /* A client that cannot be set up is not used: a node that has served
       * nothing stays that way. */
      wf_mock_pds *quiet = NULL;
      int quiet_port = 0;
      char quiet_url[64];
      CHECK(wf_mock_pds_start(&quiet, &quiet_port) == WF_OK);
      snprintf(quiet_url, sizeof quiet_url, "http://127.0.0.1:%d", quiet_port);
      wf_mock_pds_register(quiet, "uk.ewancroft.oauth.begin",
         "{\"pair_code\":\"abc123\",\"pair_url\":\"https://auth.example.com/pair/abc123\"}");
      wf_mock_pds_register(quiet, "uk.ewancroft.oauth.poll",
         "{\"status\":\"error\",\"message\":\"This pairing request expired.\"}");
      s_client_rng_status = WF_ERR_INVALID_ARG;
      CHECK(cobalt_session_begin_oauth(quiet_url, "ewancroft.uk"));
      CHECK(wait_job(&r));
      CHECK(!r.ok);
      CHECK(strcmp(r.message, "Could not set up the OAuth-node client.") == 0);
      const char *served = NULL, *method = NULL, *body = NULL;
      CHECK(wf_mock_pds_get_last_request(quiet, &served, &method, &body) == WF_OK);
      CHECK(served == NULL);
      s_client_rng_status = WF_ERR_UNSUPPORTED;
      wf_mock_pds_stop(quiet);
      wf_mock_pds_free(quiet);

      char done[512];
      snprintf(done, sizeof done,
         "{\"status\":\"complete\",\"token\":\"node-bearer\",\"handle\":\"ewancroft.uk\","
         "\"did\":\"did:plc:abcdefghijklmnopqrstuvwx\",\"service\":\"%s\"}", node_url);
      wf_mock_pds_register(node, "uk.ewancroft.oauth.poll", done);
      CHECK(cobalt_session_begin_oauth(node_url, "ewancroft.uk"));
      CHECK(wait_job(&r));
      if (!r.ok) printf("oauth failed: %s\n", r.message);
      CHECK(r.ok);
      CHECK(cobalt_session_state() == COBALT_AUTH_SIGNED_IN);
      CHECK(strcmp(cobalt_session_handle(), "ewancroft.uk") == 0);
      CHECK(cobalt_session_pair_code()[0] == '\0');
      wf_mock_pds_stop(node);
      wf_mock_pds_free(node);
   }

   test_console_oauth(svc);

   CHECK(cobalt_session_begin_login(svc, "ewancroft.test", "app-pass"));
   CHECK(wait_job(&r));
   if (!r.ok) printf("login failed: %s\n", r.message);
   CHECK(r.ok);
   CHECK(cobalt_session_state() == COBALT_AUTH_SIGNED_IN);

   CHECK(cobalt_session_begin_timeline(false));
   CHECK(wait_job(&r) && r.ok);
   CHECK(cobalt_session_feed()->count == 2);
   test_labels_signed_in();
   /* The timeline request carried the default accept-labelers value. */
   CHECK(wf_mock_pds_get_last_labelers(pds) != NULL &&
         strstr(wf_mock_pds_get_last_labelers(pds), BSKY_MOD ";redact") != NULL);
   CHECK(strcmp(cobalt_session_feed()->posts[0].text, "hello timeline") == 0);

   CHECK(cobalt_session_begin_search_posts("found", false));
   CHECK(wait_job(&r) && r.ok);
   CHECK(cobalt_session_feed()->count == 1);
   CHECK(strcmp(cobalt_session_feed()->posts[0].text, "found by search") == 0);
   /* Facets: link kept, end clipped to the text, out-of-range start dropped. */
   CHECK(cobalt_session_feed()->posts[0].facet_count == 2);
   CHECK(cobalt_session_feed()->posts[0].facets[0].kind == COBALT_FACET_LINK);
   CHECK(cobalt_session_feed()->posts[0].facets[1].kind == COBALT_FACET_TAG);
   CHECK(cobalt_session_feed()->posts[0].facets[1].end == 15);
   CHECK(strcmp(cobalt_session_feed()->posts[0].facets[0].target, "https://x.io") == 0);
   CHECK(strcmp(cobalt_session_feed()->posts[0].facets[1].target, "t") == 0);
   CHECK(cobalt_session_feed()->has_more);

   /* Refresh follows the search, not the home timeline. */
   CHECK(cobalt_session_begin_feed_current(false));
   CHECK(wait_job(&r) && r.ok);
   CHECK(strcmp(cobalt_session_feed()->posts[0].text, "found by search") == 0);

   CHECK(cobalt_session_begin_feed("at://did:plc:abc/app.bsky.feed.generator/g", false));
   CHECK(wait_job(&r) && r.ok);
   CHECK(strcmp(cobalt_session_feed()->posts[0].text, "from a custom feed") == 0);
   CHECK(cobalt_session_begin_feed_current(false));
   CHECK(wait_job(&r) && r.ok);
   CHECK(strcmp(cobalt_session_feed()->posts[0].text, "from a custom feed") == 0);

   CHECK(cobalt_session_begin_timeline(false));
   CHECK(wait_job(&r) && r.ok);
   CHECK(cobalt_session_feed()->count == 2);

   test_notifications();
   test_message_requests();

   test_group_join_requests();
   test_group_create_and_join_link();
   test_group_management();
   test_list_writes();
   test_feeds();
   test_resume_failures();

   wf_mock_pds_free(pds);
   printf("%d checks, %d failures\n", checks, failures);
   return failures ? 1 : 0;
}
