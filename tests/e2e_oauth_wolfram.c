/*
 * Cobalt's ops over Wolfram's console sign-in, with Wolfram's transport handler
 * answering for every host. No network is used.
 *
 * The same handler plays the relay, which is not deployed.
 */

#include "e2e_oauth_wolfram.h"

#include "atproto/oauth_wolfram.h"
#include "atproto/session.h"
#include "cache/session_store.h"

#include <wolfram/agent.h>
#include <wolfram/identity.h>
#include <wolfram/oauth/relay.h>
#include <wolfram/oauth/clock.h>
#include <wolfram/sha384.h>

#include <SDL.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int *g_checks, *g_failures;
#define CHECK(c) do { ++*g_checks; if (!(c)) { ++*g_failures; \
   printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_STR_EMPTY(a) CHECK((a)[0] == '\0')

static struct {
   int offline;
   int refuse_token; /* invalid_grant */
   int no_refresh_token;
   int expires_in;
   int narrow; /* grant less than asked */
   int token_down; /* the token endpoint answers 500 */
   int xrpc_status; /* what the data server answers; 0 is 200 */
   int tokens, revokes;
   char state[COBALT_OAUTH_STATE_MAX];
   char scope[4096];
   char revoked[64];
   int relay; /* what the relay answers, below */
   int takes;
   int relay_authorised; /* a take that carried a token */
   int cancel_on_take; /* B pressed while the answer is on its way */
} world;

enum {
   RELAY_COMPLETE,
   RELAY_PENDING,
   RELAY_CONSUMED,
   RELAY_DENIED,
   RELAY_BUSY, /* 429 */
   RELAY_DOWN,
   RELAY_GARBLED,
   RELAY_OTHER_ISSUER,
};

/* One form field, percent-decoded. */
static void
form_get(const char *body, size_t len, const char *name, char *out, size_t cap)
{
   const size_t name_len = strlen(name);
   size_t n = 0;
   out[0] = '\0';
   for (size_t i = 0; i < len;) {
      size_t end = i;
      while (end < len && body[end] != '&') end++;
      if (end - i > name_len && memcmp(body + i, name, name_len) == 0 &&
          body[i + name_len] == '=') {
         for (size_t j = i + name_len + 1; j < end && n + 1 < cap; j++) {
            if (body[j] == '%' && j + 2 < end) {
               const char hex[3] = { body[j + 1], body[j + 2], 0 };
               out[n++] = (char) strtol(hex, NULL, 16);
               j += 2;
            } else {
               out[n++] = body[j] == '+' ? ' ' : body[j];
            }
         }
         out[n] = '\0';
         return;
      }
      i = end + 1;
   }
}

static wf_status
reply(wf_response *out, long status, const char *body)
{
   out->status = status;
   out->body = strdup(body);
   out->body_len = strlen(body);
   return status < 300 ? WF_OK : WF_ERR_HTTP;
}

static wf_status
handler(void *userdata, const char *method, const char *url,
        const char *content_type, const char *body, size_t body_len,
        const wf_http_header *headers, size_t header_count, wf_response *out)
{
   (void) userdata;
   (void) method;
   (void) content_type;
   if (world.offline) return WF_ERR_NETWORK;
   if (strstr(url, WF_OAUTH_RELAY_TAKE_NSID)) {
      CHECK(strncmp(url, WF_OAUTH_RELAY_SERVICE "/", sizeof(WF_OAUTH_RELAY_SERVICE)) == 0);
      /* Only for the sign-in that asked. */
      CHECK(body && world.state[0] && strstr(body, world.state) != NULL);
      for (size_t i = 0; i < header_count; i++) {
         if (SDL_strcasecmp(headers[i].name, "Authorization") == 0) world.relay_authorised++;
      }
      world.takes++;
      if (world.cancel_on_take) cobalt_session_cancel_sign_in();
      switch (world.relay) {
         case RELAY_PENDING:
            return reply(out, 200, "{\"status\":\"pending\"}");
         case RELAY_CONSUMED:
            return reply(out, 200, "{\"status\":\"consumed\"}");
         case RELAY_DENIED:
            return reply(out, 200, "{\"status\":\"complete\",\"error\":\"access_denied\","
                                   "\"iss\":\"https://auth.example\"}");
         case RELAY_BUSY:
            return reply(out, 429, "{\"error\":\"RateLimitExceeded\"}");
         case RELAY_DOWN:
            return reply(out, 500, "{}");
         case RELAY_GARBLED:
            return reply(out, 200, "{\"status\":\"complete\"}");
         case RELAY_OTHER_ISSUER:
            return reply(out, 200, "{\"status\":\"complete\",\"code\":\"CODE\","
                                   "\"iss\":\"https://elsewhere.example\"}");
         default:
            return reply(out, 200, "{\"status\":\"complete\",\"code\":\"CODE\","
                                   "\"iss\":\"https://auth.example\"}");
      }
   }
   if (strstr(url, "/.well-known/atproto-did")) {
      return reply(out, 200, "did:plc:alice\n");
   }
   if (strstr(url, "plc.directory")) {
      return reply(out, 200,
                   "{\"id\":\"did:plc:alice\",\"alsoKnownAs\":[\"at://alice.example\"],"
                   "\"service\":[{\"id\":\"#atproto_pds\",\"type\":"
                   "\"AtprotoPersonalDataServer\",\"serviceEndpoint\":"
                   "\"https://pds.example\"}]}");
   }
   if (strstr(url, "oauth-protected-resource")) {
      return reply(out, 200,
                   "{\"resource\":\"https://pds.example\","
                   "\"authorization_servers\":[\"https://auth.example\"]}");
   }
   if (strstr(url, "oauth-authorization-server")) {
      return reply(out, 200,
         "{\"issuer\":\"https://auth.example\","
         "\"authorization_endpoint\":\"https://auth.example/authorize\","
         "\"token_endpoint\":\"https://auth.example/token\","
         "\"revocation_endpoint\":\"https://auth.example/revoke\","
         "\"pushed_authorization_request_endpoint\":\"https://auth.example/par\","
         "\"response_types_supported\":[\"code\"],"
         "\"grant_types_supported\":[\"authorization_code\",\"refresh_token\"],"
         "\"code_challenge_methods_supported\":[\"S256\"],"
         "\"token_endpoint_auth_methods_supported\":[\"none\",\"private_key_jwt\"],"
         "\"token_endpoint_auth_signing_alg_values_supported\":[\"ES256\"],"
         "\"scopes_supported\":[\"atproto\"],"
         "\"dpop_signing_alg_values_supported\":[\"ES256\"],"
         "\"authorization_response_iss_parameter_supported\":true,"
         "\"require_pushed_authorization_requests\":true,"
         "\"client_id_metadata_document_supported\":true}");
   }
   if (strcmp(url, COBALT_OAUTH_CLIENT_ID) == 0) {
      static char document[8192];
      snprintf(document, sizeof(document),
         "{\"client_id\":\"%s\",\"application_type\":\"native\",\"scope\":\"%s\","
         "\"redirect_uris\":[\"%s\"],\"response_types\":[\"code\"],"
         "\"grant_types\":[\"authorization_code\",\"refresh_token\"],"
         "\"token_endpoint_auth_method\":\"none\",\"dpop_bound_access_tokens\":true}",
         COBALT_OAUTH_CLIENT_ID, cobalt_oauth_scope(), COBALT_OAUTH_REDIRECT_URI);
      return reply(out, 200, document);
   }
   if (strstr(url, "/par")) {
      form_get(body, body_len, "state", world.state, sizeof(world.state));
      form_get(body, body_len, "scope", world.scope, sizeof(world.scope));
      return reply(out, 201,
                   "{\"request_uri\":\"urn:ietf:params:oauth:request_uri:x\","
                   "\"expires_in\":90}");
   }
   if (strstr(url, "/xrpc/")) {
      if (world.xrpc_status == 401) {
         return reply(out, 401, "{\"error\":\"InvalidToken\"}");
      }
      if (world.xrpc_status) {
         return reply(out, world.xrpc_status, "{\"error\":\"InvalidRequest\"}");
      }
      return reply(out, 200, "{\"did\":\"did:plc:alice\",\"feed\":[]}");
   }
   if (strstr(url, "/token")) {
      if (world.token_down) {
         return reply(out, 500, "{\"error\":\"server_error\"}");
      }
      if (world.refuse_token) {
         return reply(out, 400, "{\"error\":\"invalid_grant\"}");
      }
      world.tokens++;
      static char token[8192];
      snprintf(token, sizeof(token),
         "{\"access_token\":\"ACCESS%d\",\"token_type\":\"DPoP\","
         "\"sub\":\"did:plc:alice\",\"scope\":\"%s\",%s%s%s\"expires_in\":%d}",
         world.tokens, world.narrow ? "atproto" : cobalt_oauth_scope(), world.no_refresh_token ? "" : "\"refresh_token\":\"REFRESH",
         world.no_refresh_token ? "" : (world.tokens > 1 ? "2" : "1"),
         world.no_refresh_token ? "" : "\",", world.expires_in);
      return reply(out, 200, token);
   }
   if (strstr(url, "/revoke")) {
      world.revokes++;
      form_get(body, body_len, "token", world.revoked, sizeof(world.revoked));
      return reply(out, 200, "{}");
   }
   return reply(out, 404, "{}");
}

static bool
prepare(wf_xrpc_client *transport, void *userdata)
{
   (void) userdata;
   wf_xrpc_set_handler(transport, handler, NULL);
   return true;
}

static bool
refuse(wf_xrpc_client *transport, void *userdata)
{
   (void) transport;
   (void) userdata;
   return false;
}

static void
fill_callback(cobalt_oauth_callback *callback)
{
   memset(callback, 0, sizeof(*callback));
   snprintf(callback->code, sizeof(callback->code), "CODE");
   snprintf(callback->state, sizeof(callback->state), "%s", world.state);
   snprintf(callback->iss, sizeof(callback->iss), "https://auth.example");
}

/* What the callback page would show for this sign-in: the relay contract's
 * `<code>.<check>`. */
static void
typed_string(const char *code, char *out, size_t cap)
{
   char text[1024];
   unsigned char digest[WF_SHA384_DIGEST_LEN];
   const int n = snprintf(text, sizeof(text), "console-manual\n%s\n%s\nhttps://auth.example",
                          code, world.state);
   wf_sha384 ctx;
   wf_sha384_init(&ctx);
   wf_sha384_update(&ctx, text, (size_t) n);
   wf_sha384_final(&ctx, digest);
   snprintf(out, cap, "%s.%02x%02x%02x%02x", code, digest[0], digest[1], digest[2], digest[3]);
}

static cobalt_stored_session persisted;
static int persists;
static bool card_full;
static int fail_saves; /* this many, then they work */

static bool
keep(const cobalt_stored_session *session, void *userdata)
{
   (void) userdata;
   if (card_full) return false;
   if (fail_saves > 0) {
      fail_saves--;
      return false;
   }
   persisted = *session;
   persists++;
   return true;
}

static void
start(void)
{
   memset(&world, 0, sizeof(world));
   world.expires_in = 3600;
   wf_did_cache_clear();
   wf_oauth_clock_reset();
}

/* Sign in through the ops alone. */
static cobalt_oauth_status
sign_in(const cobalt_oauth_ops *ops, cobalt_stored_session *session)
{
   static cobalt_oauth_prompt prompt;
   memset(&prompt, 0, sizeof(prompt));
   void *pending = NULL;
   cobalt_oauth_status st = ops->begin(ops->ctx, "alice.example",
                                       cobalt_oauth_scope(), &prompt, &pending);
   if (st != COBALT_OAUTH_OK) return st;
   cobalt_oauth_callback callback;
   fill_callback(&callback);
   st = ops->complete(pending, &callback, session);
   ops->end(pending);
   return st;
}

static void
test_ops(cobalt_oauth_ops *ops)
{
   static cobalt_stored_session session;
   static cobalt_oauth_prompt prompt;
   void *pending = NULL;
   cobalt_oauth_callback callback;

   start();
   memset(&prompt, 0, sizeof(prompt));
   CHECK(ops->begin(ops->ctx, "alice.example", cobalt_oauth_scope(), &prompt,
                    &pending) == COBALT_OAUTH_OK);
   CHECK(strncmp(prompt.url, "https://auth.example/authorize?", 31) == 0);
   CHECK(strcmp(world.scope, cobalt_oauth_scope()) == 0);
   CHECK(prompt.expires_in == 90);
   char match[WF_OAUTH_MATCH_CODE_SIZE];
   CHECK(wf_oauth_match_code(world.state, match) == WF_OK);
   CHECK(strcmp(prompt.code, match) == 0);
   CHECK(prompt.short_url[0] == '\0'); /* the relay offers none */
   if (pending) {
      /* Another sign-in's response is not exchanged. */
      fill_callback(&callback);
      callback.state[0] ^= 1;
      CHECK(ops->complete(pending, &callback, &session) == COBALT_OAUTH_FAILED);
      CHECK(world.tokens == 0);
      ops->end(pending);
   }

   start();
   world.offline = 1;
   CHECK(sign_in(ops, &session) == COBALT_OAUTH_TRANSPORT);
   start();
   world.no_refresh_token = 1;
   memset(&session, 0, sizeof(session));
   CHECK(sign_in(ops, &session) == COBALT_OAUTH_FAILED);
   CHECK(session.session_json[0] == '\0');
   CHECK(world.revokes == 1); /* what was issued is not left live */

   start();
   CHECK(sign_in(ops, &session) == COBALT_OAUTH_OK);
   CHECK(session.kind == COBALT_SESSION_OAUTH);
   CHECK(strcmp(session.service, "https://pds.example") == 0);
   CHECK(strcmp(session.did, "did:plc:alice") == 0);
   CHECK(strcmp(session.handle, "alice.example") == 0);
   CHECK(strcmp(session.issuer, "https://auth.example") == 0);
   CHECK(strstr(session.session_json, "REFRESH1") != NULL);

   /* A live token: attach makes no token request and saves nothing. */
   wf_agent *agent = wf_agent_new(session.service);
   persists = 0;
   CHECK(ops->attach(ops->ctx, agent, &session, keep, NULL) == COBALT_OAUTH_OK);
   CHECK(world.tokens == 1 && persists == 0);
   /* One at a time: a second is refused and leaves the first alone. */
   CHECK(ops->attach(ops->ctx, agent, &session, keep, NULL) == COBALT_OAUTH_FAILED);
   wf_agent_free(agent);
   ops->detach(ops->ctx);

   CHECK(ops->revoke(ops->ctx, &session) == COBALT_OAUTH_OK);
   CHECK(world.revokes == 1 && strcmp(world.revoked, "REFRESH1") == 0);
   world.offline = 1;
   CHECK(ops->revoke(ops->ctx, &session) == COBALT_OAUTH_TRANSPORT);

   /* Offline attach: the network, not the session. */
   agent = wf_agent_new(session.service);
   CHECK(ops->attach(ops->ctx, agent, &session, keep, NULL) == COBALT_OAUTH_TRANSPORT);
   wf_agent_free(agent);

   /* An expired token is refreshed during attach, and the new one saved. */
   start();
   world.expires_in = 1;
   CHECK(sign_in(ops, &session) == COBALT_OAUTH_OK);
   SDL_Delay(2100);
   agent = wf_agent_new(session.service);
   persists = 0;
   CHECK(ops->attach(ops->ctx, agent, &session, keep, NULL) == COBALT_OAUTH_OK);
   CHECK(persists == 1);
   CHECK(strstr(persisted.session_json, "REFRESH2") != NULL);
   CHECK(strcmp(persisted.did, "did:plc:alice") == 0);
   CHECK(strcmp(persisted.service, "https://pds.example") == 0);
   CHECK(strcmp(persisted.issuer, "https://auth.example") == 0);
   wf_agent_free(agent);
   ops->detach(ops->ctx);

   /* A save that fails once is tried again. */
   fail_saves = 1;
   persists = 0;
   agent = wf_agent_new(session.service);
   CHECK(ops->attach(ops->ctx, agent, &session, keep, NULL) == COBALT_OAUTH_OK);
   CHECK(persists == 1 && world.revokes == 0);
   wf_agent_free(agent);
   ops->detach(ops->ctx);

   /* One that keeps failing ends the grant: nothing would hold it. */
   card_full = true;
   agent = wf_agent_new(session.service);
   CHECK(ops->attach(ops->ctx, agent, &session, keep, NULL) == COBALT_OAUTH_REJECTED);
   CHECK(world.revokes == 1 && strcmp(world.revoked, "REFRESH2") == 0);
   card_full = false;
   wf_agent_free(agent);

   /* A refused refresh ends the session. */
   world.refuse_token = 1;
   agent = wf_agent_new(session.service);
   CHECK(ops->attach(ops->ctx, agent, &session, keep, NULL) == COBALT_OAUTH_REJECTED);
   wf_agent_free(agent);

   /* Less than was asked for is not a sign-in, and is not left live. */
   start();
   world.narrow = 1;
   CHECK(sign_in(ops, &session) == COBALT_OAUTH_FAILED);
   CHECK(world.revokes == 1);

   /* Nor is a handle the store cannot hold ever sent for approval. */
   start();
   static char long_handle[COBALT_HANDLE_MAX + 8];
   memset(long_handle, 'a', COBALT_HANDLE_MAX);
   memcpy(long_handle + COBALT_HANDLE_MAX, ".test", 6);
   memset(&prompt, 0, sizeof(prompt));
   CHECK(ops->begin(ops->ctx, long_handle, cobalt_oauth_scope(), &prompt,
                    &pending) == COBALT_OAUTH_FAILED);
   CHECK(world.state[0] == '\0');

   /* A transport that cannot be secured is not used. */
   start();
   cobalt_oauth_wolfram_fill(ops, refuse, NULL);
   CHECK(sign_in(ops, &session) == COBALT_OAUTH_FAILED);
   CHECK(world.state[0] == '\0');
   cobalt_oauth_wolfram_fill(ops, prepare, NULL);
}

/* One ask of the relay, and what was typed instead. */
static void
test_relay(const cobalt_oauth_ops *ops)
{
   static cobalt_stored_session session;
   static cobalt_oauth_prompt prompt;
   static cobalt_oauth_callback callback;
   static const struct {
      int relay;
      cobalt_oauth_status status;
   } answers[] = {
      { RELAY_PENDING, COBALT_OAUTH_PENDING },
      { RELAY_DOWN, COBALT_OAUTH_TRANSPORT },
      { RELAY_GARBLED, COBALT_OAUTH_TRANSPORT },
      { RELAY_CONSUMED, COBALT_OAUTH_REPLY_LOST },
      { RELAY_DENIED, COBALT_OAUTH_REJECTED },
      { RELAY_OTHER_ISSUER, COBALT_OAUTH_FAILED },
   };
   void *pending = NULL;
   start();
   memset(&prompt, 0, sizeof(prompt));
   CHECK(ops->begin(ops->ctx, "alice.example", cobalt_oauth_scope(), &prompt,
                    &pending) == COBALT_OAUTH_OK);
   if (!pending) return;

   for (size_t i = 0; i < sizeof(answers) / sizeof(answers[0]); i++) {
      world.relay = answers[i].relay;
      memset(&callback, 0, sizeof(callback));
      CHECK(ops->poll(pending, &callback) == answers[i].status);
      CHECK(callback.code[0] == '\0');
   }
   world.offline = 1;
   CHECK(ops->poll(pending, &callback) == COBALT_OAUTH_TRANSPORT);
   world.offline = 0;

   /* A rate limit is not asked again at once. */
   world.relay = RELAY_BUSY;
   world.takes = 0;
   CHECK(ops->poll(pending, &callback) == COBALT_OAUTH_PENDING);
   world.relay = RELAY_COMPLETE;
   CHECK(ops->poll(pending, &callback) == COBALT_OAUTH_PENDING);
   CHECK(world.takes == 1);
   SDL_Delay(2 * WF_OAUTH_RELAY_POLL_INTERVAL_MS + 100);
   CHECK(ops->poll(pending, &callback) == COBALT_OAUTH_OK);
   CHECK(world.takes == 2 && world.relay_authorised == 0);
   CHECK(strcmp(callback.code, "CODE") == 0);
   CHECK(strcmp(callback.state, world.state) == 0);
   CHECK(strcmp(callback.iss, "https://auth.example") == 0);
   CHECK(ops->complete(pending, &callback, &session) == COBALT_OAUTH_OK);

   /* Typed by hand: spaces do not matter, a wrong character does. */
   char typed[128], spaced[160];
   typed_string("cod-0123", typed, sizeof(typed));
   snprintf(spaced, sizeof(spaced), " %.4s %s ", typed, typed + 4);
   memset(&callback, 0, sizeof(callback));
   CHECK(ops->typed(pending, spaced, &callback) == COBALT_OAUTH_OK);
   CHECK(strcmp(callback.code, "cod-0123") == 0);
   CHECK(strcmp(callback.state, world.state) == 0);
   CHECK(strcmp(callback.iss, "https://auth.example") == 0);
   typed[0] = 'x';
   memset(&callback, 0, sizeof(callback));
   CHECK(ops->typed(pending, typed, &callback) == COBALT_OAUTH_BAD_INPUT);
   CHECK(ops->typed(pending, "nonsense", &callback) == COBALT_OAUTH_BAD_INPUT);
   CHECK(callback.code[0] == '\0');
   ops->end(pending);
}

/* Only the server refusing the grant says the session is over. */
static void
test_ended(const cobalt_oauth_ops *ops)
{
   static cobalt_stored_session session;
   start();
   CHECK(!ops->ended(ops->ctx)); /* nothing attached */
   CHECK(sign_in(ops, &session) == COBALT_OAUTH_OK);
   wf_agent *agent = wf_agent_new(session.service);
   CHECK(ops->attach(ops->ctx, agent, &session, keep, NULL) == COBALT_OAUTH_OK);
   CHECK(!ops->ended(ops->ctx));
   world.xrpc_status = 403;
   CHECK(!ops->ended(ops->ctx));
   world.xrpc_status = 500;
   CHECK(!ops->ended(ops->ctx));
   world.offline = 1;
   CHECK(!ops->ended(ops->ctx));
   world.offline = 0;

   /* The access token is refused: the refresh decides. */
   world.xrpc_status = 401;
   world.token_down = 1;
   CHECK(!ops->ended(ops->ctx));
   world.token_down = 0;
   card_full = true;
   CHECK(!ops->ended(ops->ctx));
   card_full = false;
   CHECK(!ops->ended(ops->ctx)); /* refreshes; still 401 is not the session's */
   world.refuse_token = 1;
   CHECK(ops->ended(ops->ctx));
   wf_agent_free(agent);
   ops->detach(ops->ctx);
   card_full = false;
}

static bool
wait_job(cobalt_job_result *r)
{
   for (int i = 0; i < 2000; i++) {
      if (cobalt_session_poll(r)) return true;
      SDL_Delay(5);
   }
   return false;
}

static cobalt_oauth_status (*real_attach)(void *, void *, const cobalt_stored_session *,
                                          cobalt_oauth_persist_fn, void *);

/* The real attach, then the agent's own requests answered by the fake server. */
static cobalt_oauth_status
attach_to_fake(void *ctx, void *agent, const cobalt_stored_session *session,
               cobalt_oauth_persist_fn persist, void *userdata)
{
   const cobalt_oauth_status st = real_attach(ctx, agent, session, persist, userdata);
   if (st == COBALT_OAUTH_OK) {
      wf_xrpc_set_handler(wf_agent_get_xrpc_client(agent), handler, NULL);
   }
   return st;
}

/* The same ops under Cobalt's session: sign in, save, sign out. */
static void
test_under_the_session(const cobalt_oauth_ops *filled)
{
   static cobalt_oauth_ops ops;
   ops = *filled;
   real_attach = filled->attach;
   ops.attach = attach_to_fake;
   cobalt_oauth_set_ops(&ops);
   start();

   cobalt_job_result r;
   CHECK(cobalt_session_begin_oauth_direct("alice.example"));
   CHECK(wait_job(&r));
   if (!r.ok) printf("oauth over Wolfram failed: %s\n", r.message);
   CHECK(r.ok);
   CHECK(cobalt_session_state() == COBALT_AUTH_SIGNED_IN);
   CHECK(strcmp(cobalt_session_handle(), "alice.example") == 0);
   static cobalt_stored_session stored;
   CHECK(cobalt_session_store_load(&stored));
   CHECK(stored.kind == COBALT_SESSION_OAUTH);
   CHECK(strstr(stored.session_json, "REFRESH1") != NULL);

   CHECK(cobalt_session_begin_logout());
   CHECK(wait_job(&r) && r.ok);
   CHECK(!cobalt_session_store_exists());
   CHECK(world.revokes == 1 && strcmp(world.revoked, "REFRESH1") == 0);

   /* A refusal on the phone ends the wait. */
   start();
   world.relay = RELAY_DENIED;
   CHECK(cobalt_session_begin_oauth_direct("alice.example"));
   CHECK(wait_job(&r) && !r.ok);
   CHECK(strcmp(r.message, "The server refused the sign-in.") == 0);
   CHECK(world.tokens == 0 && !cobalt_session_store_exists());

   /* Cancelled with the code already coming back: nothing is exchanged. */
   start();
   world.cancel_on_take = 1;
   CHECK(cobalt_session_begin_oauth_direct("alice.example"));
   CHECK(wait_job(&r) && !r.ok);
   CHECK(strcmp(r.message, "Sign-in was cancelled.") == 0);
   CHECK(world.takes == 1 && world.tokens == 0 && !cobalt_session_store_exists());

   /* The relay's one reply was lost: the typed code signs in. */
   start();
   world.relay = RELAY_CONSUMED;
   CHECK(cobalt_session_begin_oauth_direct("alice.example"));
   for (int i = 0; i < 1000 && !cobalt_session_code_note()[0]; i++) SDL_Delay(5);
   CHECK(strstr(cobalt_session_code_note(), "reply was lost") != NULL);
   char typed[128];
   typed_string("CODE", typed, sizeof(typed));
   CHECK(cobalt_session_submit_code(typed));
   CHECK(wait_job(&r) && r.ok);
   CHECK(world.takes == 1);
   CHECK(cobalt_session_begin_logout());
   CHECK(wait_job(&r) && r.ok);

   /* A refused refresh on an ordinary request ends it: a runner that reports
    * its own status (the timeline) and one that does not (a like), with the
    * access token refused by the server or merely run out. */
   for (int i = 0; i < 3; i++) {
      start();
      world.expires_in = i == 2 ? 2 : 3600;
      CHECK(cobalt_session_begin_oauth_direct("alice.example"));
      CHECK(wait_job(&r) && r.ok);
      if (i == 2) SDL_Delay(3100);
      else world.xrpc_status = 401;
      world.refuse_token = 1;
      if (i == 0) CHECK(cobalt_session_begin_timeline(false));
      else CHECK(cobalt_session_begin_like(
              "at://did:plc:alice/app.bsky.feed.post/1", "bafy1"));
      CHECK(wait_job(&r) && !r.ok && r.session_ended);
      CHECK(strstr(r.message, "no longer valid") != NULL);
      CHECK(cobalt_session_state() == COBALT_AUTH_SIGNED_OUT);
      CHECK(!cobalt_session_store_exists());
      CHECK_STR_EMPTY(cobalt_session_handle());
   }
   cobalt_oauth_set_ops(NULL);
}

void
e2e_oauth_wolfram(int *checks, int *failures)
{
   g_checks = checks;
   g_failures = failures;
   static cobalt_oauth_ops ops;
   cobalt_oauth_wolfram_fill(&ops, prepare, NULL);
   CHECK(ops.poll != NULL && ops.typed != NULL);
   test_ops(&ops);
   test_relay(&ops);
   test_ended(&ops);
   test_under_the_session(&ops);
}
