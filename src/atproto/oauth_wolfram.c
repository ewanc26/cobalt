/*
 * The console OAuth ops over Wolfram (atproto/oauth_wolfram.h). The protocol is
 * Wolfram's; this moves its results into Cobalt's session store and back.
 */

#include "atproto/oauth_wolfram.h"

#ifdef COBALT_HAS_WOLFRAM

#include <wolfram/agent.h>
#include <wolfram/auth_client.h>
#include <wolfram/oauth.h>
#include <wolfram/oauth/relay.h>
#include <wolfram/oauth/scope.h>
#include <wolfram/oauth/signin.h>

#include <SDL.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Every request here names its whole URL; this only has to be a valid base. */
#define ENTRY "https://plc.directory"
/* A cancel waits for the relay call in hand. */
#define RELAY_TIMEOUT_MS 8000

typedef struct {
   cobalt_oauth_prepare_fn prepare;
   void *userdata;

   /* What attach() made, all of it used by the agent until detach(). */
   wf_xrpc_client *transport;
   wf_auth_client *auth;
   wf_oauth_session_state state;
   wf_oauth_server_metadata server;
   wf_oauth_client_auth client;
   /* The attached account; session_json is what the card was last known to
    * hold, which trails `state` after a save that failed. */
   cobalt_stored_session identity;
   bool unsaved;
   cobalt_oauth_persist_fn persist;
   void *persist_userdata;
} backend;

typedef struct {
   wf_xrpc_client *transport;
   wf_oauth_signin signin;
   wf_xrpc_client *relay; /* holds no token */
   /* Zero until the relay says it is rate limiting; then the least time
    * between asks. */
   uint32_t backoff_ms, asked_at;
   /* Holds the authorisation code. Too big for the worker's stack. */
   wf_oauth_relay_answer answer;
} sign_in;

/* One of each: these are too big for a console thread's stack. */
static backend the_backend;

/* A connection holding no token, or NULL. */
static wf_xrpc_client *
connect_to(const char *url)
{
   wf_xrpc_client *transport = wf_xrpc_client_new(url);
   if (transport && (!the_backend.prepare ||
                     !the_backend.prepare(transport, the_backend.userdata))) {
      wf_xrpc_client_free(transport);
      return NULL;
   }
   return transport;
}

static cobalt_oauth_status
status_of(wf_status status)
{
   switch (status) {
      case WF_OK:
         return COBALT_OAUTH_OK;
      case WF_ERR_AUTH:
      case WF_ERR_PERMISSION:
         return COBALT_OAUTH_REJECTED;
      case WF_ERR_NETWORK:
      case WF_ERR_TIMEOUT:
         return COBALT_OAUTH_TRANSPORT;
      default:
         return COBALT_OAUTH_FAILED;
   }
}

static bool
fits(const char *value, size_t size)
{
   return value && value[0] && strlen(value) < size;
}

static void
wipe(char *secret)
{
   if (secret) {
      memset(secret, 0, strlen(secret));
   }
}

/* True when `granted` covers every permission Cobalt asked for. A server may
 * grant less, and what was left out would only fail later, when used. */
static bool
covers(const char *granted, const char *subject)
{
   const char *next = cobalt_oauth_scope();
   while (*next) {
      const size_t len = strcspn(next, " ");
      /* One permission can name many methods. Static: the worker's stack is
       * small, and only the worker signs in. */
      static char wanted[2048];
      int allowed = 0;
      if (!granted || len >= sizeof(wanted)) {
         return false;
      }
      memcpy(wanted, next, len);
      wanted[len] = '\0';
      /* Named by every grant that works at all; not a permission to ask about. */
      if (strcmp(wanted, "atproto") != 0 &&
          (wf_oauth_scope_allows(granted, wanted, subject, &allowed) != WF_OK || !allowed)) {
         return false;
      }
      next += len + (next[len] == ' ');
   }
   return true;
}

static void
end_sign_in(void *pending)
{
   sign_in *s = pending;
   if (!s) {
      return;
   }
   wipe(s->signin.state_json); /* the verifier and DPoP private key */
   wf_oauth_signin_free(&s->signin);
   wf_xrpc_client_free(s->transport);
   wf_xrpc_client_free(s->relay);
   wf_oauth_relay_answer_wipe(&s->answer);
   free(s);
}

static cobalt_oauth_status
begin_sign_in(void *ctx, const char *handle, const char *scope,
              cobalt_oauth_prompt *prompt, void **pending)
{
   (void) ctx;
   /* Refused now rather than after the user has approved it. */
   if (strlen(handle + (handle[0] == '@')) >= COBALT_HANDLE_MAX) {
      return COBALT_OAUTH_FAILED;
   }
   sign_in *s = calloc(1, sizeof(*s));
   if (!s) {
      return COBALT_OAUTH_FAILED;
   }
   s->transport = connect_to(ENTRY);
   s->relay = connect_to(WF_OAUTH_RELAY_SERVICE);
   if (!s->transport || !s->relay) {
      end_sign_in(s);
      return COBALT_OAUTH_FAILED;
   }
   wf_xrpc_client_set_https_only(s->relay, 1);
   wf_xrpc_client_set_total_timeout_ms(s->relay, RELAY_TIMEOUT_MS);

   wf_oauth_signin_options options;
   memset(&options, 0, sizeof(options));
   options.handle = handle;
   options.client_id = COBALT_OAUTH_CLIENT_ID;
   options.redirect_uri = COBALT_OAUTH_REDIRECT_URI;
   options.scope = scope;
   options.prefer_fragment = 1; /* keeps the code out of the web server's logs */
   const wf_status status = wf_oauth_signin_begin(s->transport, &options, &s->signin);
   if (status != WF_OK) {
      end_sign_in(s);
      return status_of(status);
   }
   if (!fits(s->signin.authorization_url, sizeof(prompt->url)) ||
       wf_oauth_match_code(s->signin.state, prompt->code) != WF_OK) {
      end_sign_in(s);
      return COBALT_OAUTH_FAILED;
   }
   snprintf(prompt->url, sizeof(prompt->url), "%s", s->signin.authorization_url);
   prompt->expires_in = s->signin.url_expires_in > 0 &&
                              s->signin.url_expires_in <= INT32_MAX
                           ? (long) s->signin.url_expires_in
                           : 0;
   *pending = s;
   return COBALT_OAUTH_OK;
}

/* The response the relay or the person gave, for complete() to verify. */
static cobalt_oauth_status
fill_response(const sign_in *s, const char *code, const char *issuer,
              cobalt_oauth_callback *callback)
{
   if (!fits(code, sizeof(callback->code)) ||
       !fits(s->signin.state, sizeof(callback->state)) ||
       !fits(issuer, sizeof(callback->iss))) {
      return COBALT_OAUTH_FAILED;
   }
   snprintf(callback->code, sizeof(callback->code), "%s", code);
   snprintf(callback->state, sizeof(callback->state), "%s", s->signin.state);
   snprintf(callback->iss, sizeof(callback->iss), "%s", issuer);
   return COBALT_OAUTH_OK;
}

/* One takeCallback. Cobalt paces the calls; a rate limit slows them more. */
static cobalt_oauth_status
poll_relay(void *pending, cobalt_oauth_callback *callback)
{
   sign_in *s = pending;
   if (s->backoff_ms && SDL_GetTicks() - s->asked_at < s->backoff_ms) {
      return COBALT_OAUTH_PENDING;
   }
   const wf_status status = wf_oauth_relay_take(s->relay, s->signin.state, &s->answer);
   s->asked_at = SDL_GetTicks();

   cobalt_oauth_status result = COBALT_OAUTH_PENDING;
   if (status != WF_OK) {
      result = COBALT_OAUTH_TRANSPORT; /* passing: the next ask may work */
   } else if (s->answer.state == WF_OAUTH_RELAY_CONSUMED) {
      result = COBALT_OAUTH_REPLY_LOST;
   } else if (s->answer.state == WF_OAUTH_RELAY_RATE_LIMITED) {
      uint32_t next = (s->backoff_ms ? s->backoff_ms : WF_OAUTH_RELAY_POLL_INTERVAL_MS) * 2u;
      s->backoff_ms = next < WF_OAUTH_RELAY_POLL_MAX_INTERVAL_MS
                         ? next
                         : WF_OAUTH_RELAY_POLL_MAX_INTERVAL_MS;
   } else if (s->answer.state == WF_OAUTH_RELAY_COMPLETE) {
      if (strcmp(s->answer.issuer, s->signin.issuer) != 0) {
         result = COBALT_OAUTH_FAILED; /* another server's answer */
      } else if (s->answer.error[0]) {
         result = COBALT_OAUTH_REJECTED;
      } else {
         result = fill_response(s, s->answer.code, s->answer.issuer, callback);
      }
   }
   wf_oauth_relay_answer_wipe(&s->answer);
   return result;
}

/* The `<code>.<check>` a person typed from the approval page. */
static cobalt_oauth_status
typed_response(void *pending, const char *text, cobalt_oauth_callback *callback)
{
   sign_in *s = pending;
   const wf_status status = wf_oauth_typed_code_check(
      text, s->signin.state, s->signin.issuer, s->answer.code, sizeof(s->answer.code));
   const cobalt_oauth_status result =
      status == WF_OK ? fill_response(s, s->answer.code, s->signin.issuer, callback)
                      : COBALT_OAUTH_BAD_INPUT;
   wf_oauth_relay_answer_wipe(&s->answer);
   return result;
}

static cobalt_oauth_status
complete_sign_in(void *pending, const cobalt_oauth_callback *callback,
                 cobalt_stored_session *session)
{
   sign_in *s = pending;
   wf_oauth_callback_params params;
   memset(&params, 0, sizeof(params));
   params.state = callback->state;
   params.code = callback->code;
   params.issuer = callback->iss;

   wf_oauth_authorization_complete_result done;
   memset(&done, 0, sizeof(done));
   const wf_status status = wf_oauth_signin_complete(
      s->transport, COBALT_OAUTH_CLIENT_ID, COBALT_OAUTH_REDIRECT_URI, &params,
      s->signin.state, s->signin.state_json, strlen(s->signin.state_json), &done);

   cobalt_oauth_status result = status_of(status);
   if (status == WF_ERR_HTTP && done.error) {
      result = COBALT_OAUTH_REJECTED; /* the user, or the server, said no */
   }
   if (status == WF_OK) {
      const wf_oauth_session_state *got = &done.session;
      if (got->refresh_token && got->dpop_key && covers(got->scope, got->subject) &&
          fits(done.session_json, sizeof(session->session_json)) &&
          fits(got->audience, sizeof(session->service)) &&
          fits(got->subject, sizeof(session->did)) &&
          fits(got->issuer, sizeof(session->issuer)) &&
          fits(s->signin.handle, sizeof(session->handle))) {
         memset(session, 0, sizeof(*session));
         session->kind = COBALT_SESSION_OAUTH;
         snprintf(session->service, sizeof(session->service), "%s", got->audience);
         snprintf(session->did, sizeof(session->did), "%s", got->subject);
         snprintf(session->issuer, sizeof(session->issuer), "%s", got->issuer);
         snprintf(session->handle, sizeof(session->handle), "%s", s->signin.handle);
         snprintf(session->session_json, sizeof(session->session_json), "%s",
                  done.session_json);
      } else {
         /* Issued, but not something Cobalt can keep. */
         (void) wf_oauth_signout(s->transport, COBALT_OAUTH_CLIENT_ID, got);
         result = COBALT_OAUTH_FAILED;
      }
   }
   wipe(done.session_json);
   wf_oauth_authorization_complete_result_free(&done);
   return result;
}

/* Wolfram calls this with each rotated session, before using it. */
static wf_status
persist_rotated(void *userdata, const char *session_json)
{
   backend *b = userdata;
   static cobalt_stored_session rotated;
   b->unsaved = true; /* until the card has it */
   if (!fits(session_json, sizeof(rotated.session_json))) {
      return WF_ERR_VALIDATION;
   }
   rotated = b->identity;
   /* The account may have moved to another data server. */
   if (fits(b->state.audience, sizeof(rotated.service))) {
      snprintf(rotated.service, sizeof(rotated.service), "%s", b->state.audience);
   }
   snprintf(rotated.session_json, sizeof(rotated.session_json), "%s", session_json);
   const bool saved = b->persist(&rotated, b->persist_userdata);
   b->unsaved = !saved;
   if (saved) {
      b->identity = rotated;
   }
   memset(&rotated, 0, sizeof(rotated));
   return saved ? WF_OK : WF_ERR_STATE;
}

static void
detach_session(void *ctx)
{
   backend *b = ctx;
   /* A rotated token the card never got is lost with this, and the card's is
    * spent: end the grant rather than leave it live with no holder. */
   if (b->unsaved) {
      (void) wf_oauth_signout(b->transport, COBALT_OAUTH_CLIENT_ID, &b->state);
      b->unsaved = false;
   }
   wf_auth_client_free(b->auth);
   wf_oauth_server_metadata_free(&b->server);
   wf_oauth_session_state_free(&b->state);
   wf_xrpc_client_free(b->transport);
   b->auth = NULL;
   b->transport = NULL;
   memset(&b->identity, 0, sizeof(b->identity));
}

static wf_status
read_stored(const cobalt_stored_session *session, wf_oauth_session_state *state)
{
   return wf_oauth_session_state_parse(session->session_json,
                                       strlen(session->session_json),
                                       session->did, state);
}

static cobalt_oauth_status
attach_session(void *ctx, void *agent, const cobalt_stored_session *session,
               cobalt_oauth_persist_fn persist, void *userdata)
{
   backend *b = ctx;
   if (b->auth) {
      return COBALT_OAUTH_FAILED;
   }
   b->persist = persist;
   b->persist_userdata = userdata;
   b->identity = *session;
   b->unsaved = false;

   wf_status status = read_stored(session, &b->state);
   if (status == WF_OK) {
      b->transport = connect_to(b->state.audience);
      status = b->transport ? WF_OK : WF_ERR_STATE;
   }
   if (status == WF_OK) {
      status = wf_oauth_server_metadata_get(b->transport, b->state.issuer, &b->server);
   }
   if (status == WF_OK) {
      b->client.client_id = COBALT_OAUTH_CLIENT_ID;
      b->auth = wf_auth_client_new(b->transport, &b->state, &b->server, &b->client);
      status = b->auth ? WF_OK : WF_ERR_ALLOC;
   }
   if (status == WF_OK) {
      wf_auth_client_set_persist(b->auth, persist_rotated, b);
      /* Refreshes an expired token now, so a dead session is found here. */
      status = wf_auth_client_ensure_valid(b->auth);
      if (status != WF_OK && b->unsaved) {
         /* Once more: Wolfram stores what it holds before anything else. */
         status = wf_auth_client_ensure_valid(b->auth);
         if (status != WF_OK && b->unsaved) {
            status = WF_ERR_AUTH; /* detach_session() ends the grant */
         }
      }
   }
   if (status == WF_OK) {
      status = wf_agent_set_oauth(agent, b->auth, session->handle);
   }
   if (status != WF_OK) {
      detach_session(b);
   }
   return status_of(status);
}

/*
 * Wolfram keeps no record of a refused session, so ask the server with the
 * cheapest authenticated call. Only WF_ERR_AUTH says it is over
 * (wolfram/auth_client.h): not status_of(), which counts other refusals too.
 */
static bool
session_ended(void *ctx)
{
   backend *b = ctx;
   if (!b->auth) {
      return false;
   }
   wf_response response;
   memset(&response, 0, sizeof(response));
   const wf_status status = wf_auth_client_query(
      b->auth, "com.atproto.server.getSession", NULL, &response);
   wf_response_free(&response);
   return status == WF_ERR_AUTH;
}

static cobalt_oauth_status
revoke_session(void *ctx, const cobalt_stored_session *session)
{
   backend *b = ctx;
   /* The attached session, as the card knows it: revoke the newest token, which
    * a failed save leaves only in memory. */
   if (b->auth && strcmp(session->session_json, b->identity.session_json) == 0) {
      return status_of(wf_oauth_signout(b->transport, COBALT_OAUTH_CLIENT_ID, &b->state));
   }
   wf_oauth_session_state state;
   memset(&state, 0, sizeof(state));
   wf_status status = read_stored(session, &state);
   if (status != WF_OK) {
      return COBALT_OAUTH_FAILED;
   }
   wf_xrpc_client *transport = connect_to(ENTRY);
   status = transport ? wf_oauth_signout(transport, COBALT_OAUTH_CLIENT_ID, &state)
                      : WF_ERR_STATE;
   wf_xrpc_client_free(transport);
   wf_oauth_session_state_free(&state);
   return status_of(status);
}

void
cobalt_oauth_wolfram_fill(cobalt_oauth_ops *ops, cobalt_oauth_prepare_fn prepare,
                          void *userdata)
{
   the_backend.prepare = prepare;
   the_backend.userdata = userdata;
   ops->ctx = &the_backend;
   ops->begin = begin_sign_in;
   ops->poll = poll_relay;
   ops->typed = typed_response;
   ops->complete = complete_sign_in;
   ops->end = end_sign_in;
   ops->attach = attach_session;
   ops->revoke = revoke_session;
   ops->detach = detach_session;
   ops->ended = session_ended;
}

#endif /* COBALT_HAS_WOLFRAM */
