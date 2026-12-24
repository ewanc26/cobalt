#pragma once

/*
 * THE INTEGRATION POINT for AT Protocol OAuth on the console (cobalt#335).
 *
 * Cobalt does not speak OAuth itself. Discovery, PKCE, PAR, DPoP, the token
 * exchange, refresh, revocation and every iss/state/sub check belong to
 * Wolfram (AGENTS.md §13), and reaching the relay belongs with them. This
 * table is all Cobalt asks for; whatever implements it is installed once with
 * cobalt_oauth_set_ops().
 *
 * The relay and the typed string it expects are described in ewanc26/murmur
 * (docs/oauth.md), and Wolfram has their client (wolfram/oauth/relay.h). The
 * relay is not deployed.
 *
 * NOTHING INSTALLS IT YET. Until something does, the handle sign-in button is
 * not shown, and app-password and OAuth-node sign-in are unaffected. The tests
 * install a mock (tests/e2e_main.c).
 *
 * Every call runs on the session's worker thread and may block on the network.
 * Implementations never log the authorisation URL, codes, tokens or keys, and
 * fail rather than truncate a value that does not fit its buffer.
 */

#include "atproto/session.h"
#include "cache/session_store.h"

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Cobalt's public client: docs/oauth-client-metadata.json, which says the same.
 * Not hosted yet (cobalt#337). */
#define COBALT_OAUTH_CLIENT_ID "https://croft.click/oauth/cobalt/client-metadata.json"
#define COBALT_OAUTH_REDIRECT_URI "https://croft.click/oauth/cobalt/callback"

/* Each holds the longest the relay allows, plus the terminator. */
#define COBALT_OAUTH_AUTH_CODE_MAX 513
#define COBALT_OAUTH_STATE_MAX 129

typedef enum {
   COBALT_OAUTH_OK = 0,
   COBALT_OAUTH_PENDING,   /* nothing has come back yet */
   COBALT_OAUTH_EXPIRED,   /* the request ran out of time */
   COBALT_OAUTH_REJECTED,  /* the server said no; retrying will not help */
   COBALT_OAUTH_TRANSPORT, /* network trouble; the credentials may be fine */
   COBALT_OAUTH_BAD_INPUT, /* what was typed cannot be a code */
   COBALT_OAUTH_FAILED,
   /* poll() only: the relay says the response was already collected, so the
    * reply carrying it never arrived. It has to be typed. */
   COBALT_OAUTH_REPLY_LOST,
} cobalt_oauth_status;

/* What the user is shown while they approve on another device. */
typedef struct {
   /* The authorisation URL, for the QR code. Over 271 bytes there is no code,
    * only the text (wolfram/qr.h). */
   char url[COBALT_OAUTH_URL_MAX];
   char short_url[COBALT_OAUTH_URL_MAX]; /* typed by hand if scanning fails; may be "" */
   /* The match code the callback page shows after approval, before anything is
    * sent, so that nobody sends a sign-in that is not in front of them; may
    * be "". The server's approval page does not show it. */
   char code[COBALT_OAUTH_CODE_MAX];
   /* Seconds the server takes a first visit to `url` for; 0 if unknown. */
   long expires_in;
} cobalt_oauth_prompt;

/* The authorisation response. complete() verifies state and iss. */
typedef struct {
   char code[COBALT_OAUTH_AUTH_CODE_MAX];
   char state[COBALT_OAUTH_STATE_MAX];
   char iss[COBALT_ISSUER_MAX];
} cobalt_oauth_callback;

/*
 * Save a session, returning false if it did not reach the card. The session's
 * session_json is the implementation's own serialisation, stored as it comes;
 * one longer than the field must be refused, never cut, and one that lacks the
 * refresh token or DPoP key must not be handed over, since Cobalt cannot look
 * inside. An implementation that cannot hand over a session the server has
 * already issued revokes it before reporting failure. A refresh token
 * works once, so an implementation must call this with each new one BEFORE
 * using anything issued alongside it, and must not use them if it returns
 * false.
 */
typedef bool (*cobalt_oauth_persist_fn)(const cobalt_stored_session *session,
                                        void *userdata);

typedef struct {
   void *ctx;

   /* Resolve the handle (never a DID), generate the verifier, state and DPoP
    * key, push the request. On OK, *pending holds them until end(). */
   cobalt_oauth_status (*begin)(void *ctx, const char *handle, const char *scope,
                                cobalt_oauth_prompt *prompt, void **pending);
   /* A relay client that is given the link's lifetime ends the wait on it: give
    * it none, since Cobalt only warns at that point (session_auth.c).
    *
    * Ask the relay once. Cobalt calls this every three seconds; return
    * PENDING without asking while backing off from a rate limit. */
   cobalt_oauth_status (*poll)(void *pending, cobalt_oauth_callback *callback);
   /* The same response from what the user typed instead. The format of that
    * text is the relay's, so parsing it is the implementation's. */
   cobalt_oauth_status (*typed)(void *pending, const char *text,
                                cobalt_oauth_callback *callback);
   /* Verify and exchange. On OK, `session` is a complete OAuth session. */
   cobalt_oauth_status (*complete)(void *pending,
                                   const cobalt_oauth_callback *callback,
                                   cobalt_stored_session *session);
   /* Wipe and free what begin() made. */
   void (*end)(void *pending);

   /* Make `agent` (a wf_agent *) use this session, refreshing as needed and
    * reporting every rotation to `persist`. */
   cobalt_oauth_status (*attach)(void *ctx, void *agent,
                                 const cobalt_stored_session *session,
                                 cobalt_oauth_persist_fn persist, void *userdata);
   /* Revoke at the authorisation server. */
   cobalt_oauth_status (*revoke)(void *ctx, const cobalt_stored_session *session);
   /* The agent an attach() succeeded on has been freed: release what that
    * attach made for it, which the agent used until now. May be NULL. Called
    * on the thread that made the agent's requests or, at exit, after it has
    * stopped. */
   void (*detach)(void *ctx);
   /* Asked after a failed job on the attached session: true only when the
    * server has refused it for good, so it must be deleted. A network or
    * server error is false. May ask the server. May be NULL. */
   bool (*ended)(void *ctx);
} cobalt_oauth_ops;

/* NULL removes it. The table is not copied, and must outlive its use. Call
 * before the worker has an OAuth job. */
void cobalt_oauth_set_ops(const cobalt_oauth_ops *ops);
const cobalt_oauth_ops *cobalt_oauth_get_ops(void);

/*
 * The scopes Cobalt asks for. The hosted client metadata must declare the same
 * set. Never transition:generic.
 */
const char *cobalt_oauth_scope(void);

#ifdef __cplusplus
}
#endif
