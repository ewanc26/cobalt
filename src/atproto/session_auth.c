/* Signing in, resuming and signing out: the runners that build and tear down the Wolfram agent, and the calls that start them. */

#include "atproto/session_internal.h"

#ifdef COBALT_HAS_WOLFRAM

void
cobalt_session_teardown_agent(void)
{
   /* The follow set is the account's: it must not decide which posts the next
    * account's live updates admit. */
   SDL_LockMutex(g_session.lock);
   cobalt_live_follows_clear(&g_session.live_follows);
   SDL_UnlockMutex(g_session.lock);
   const bool attached = g_session.oauth_session;
   g_session.oauth_session = false;
   if (g_session.wf) {
      wf_agent_free(g_session.wf);
      const cobalt_oauth_ops *ops = cobalt_oauth_get_ops();
      if (attached && ops && ops->detach) {
         ops->detach(ops->ctx);
      }
      g_session.wf = NULL;
      g_session.prefs_loaded = false;
      /* The label context is the account's: its adult setting, labelers and
       * DID must not outlive it into the next sign-in. */
      cobalt_labels_set_viewer(NULL);
      cobalt_labels_reset();
   }
}

/*
 * Create the agent and apply the settings every job needs.
 *
 * wf_agent rather than wf_session: the agent installs its own transparent
 * refresh-and-retry, re-points itself at the account's real PDS after login,
 * and carries the whole read/write surface — timeline, threads, likes, posting
 * — that this client is being built out towards. It only became usable here
 * once Wolfram grew wf_agent_set_ca_bundle and wf_agent_set_tls_rng, since
 * neither is reachable through an opaque agent and neither has a working
 * default on this console.
 */
static wf_agent *
new_wf_agent(const char *service)
{
   wf_agent *agent = wf_agent_new(service);
   if (!agent) {
      return NULL;
   }

   if (g_session.have_ca && wf_agent_set_ca_bundle(agent, g_session.ca_path) != WF_OK) {
      COBALT_LOGE("session: could not set the CA bundle");
      wf_agent_free(agent);
      return NULL;
   }

   /*
    * Hand libcurl's mbedTLS backend the application's DRBG for the handshake.
    * Without this it draws client randoms and ephemeral key-agreement material
    * from devkitPro's mbedtls_hardware_poll, which is the console's tick
    * counter — see util/rng.h. cobalt_session_init() has already refused to
    * come up if this could not work, so a failure here is a real surprise.
    */
   wf_status rng = wf_agent_set_tls_rng(agent, cobalt_rng_mbedtls, NULL);
#ifdef COBALT_E2E_HOST
   /* Host end-to-end only (tests/Makefile `e2e`): plain HTTP to a localhost
    * mock, and a host curl has no mbedTLS hook to install. Never defined in a
    * Wii U build. */
   rng = WF_OK;
#endif
   if (rng != WF_OK) {
      COBALT_LOGE("session: could not install the TLS RNG (%d) — refusing to "
                  "hand the handshake to a tick-seeded generator", (int) rng);
      wf_agent_free(agent);
      return NULL;
   }

   if (wf_agent_set_post_langs(agent, cobalt_session_post_lang()) != WF_OK) {
      COBALT_LOGW("session: could not set the post language");
   }

   /* Bluesky's moderation labeler from the first request; the account's own
    * subscriptions join it once its preferences load (ensure_prefs). */
   cobalt_labels_send_accept(agent);

   return agent;
}

/* Revoke a console OAuth session. True when there was nothing to revoke. */
static bool
revoke_session(const cobalt_stored_session *session)
{
   if (session->kind != COBALT_SESSION_OAUTH) {
      return true;
   }
   const cobalt_oauth_ops *ops = cobalt_oauth_get_ops();
   const bool revoked = ops && ops->revoke(ops->ctx, session) == COBALT_OAUTH_OK;
   if (!revoked) {
      COBALT_LOGW("session: could not revoke an OAuth session");
   }
   return revoked;
}

/* The stored sign-in a new one is about to replace. */
typedef struct {
   cobalt_stored_session session;
   bool unreadable; /* there is one, and nothing can revoke it */
} replaced_session;

static void
load_replaced(replaced_session *old)
{
   const bool existed = cobalt_session_store_exists();
   old->unreadable = !cobalt_session_store_load(&old->session) && existed;
}

static bool
revoke_replaced(const replaced_session *old)
{
   return !old->unreadable && revoke_session(&old->session);
}

/*
 * An app-password or node sign-in that could not be saved still replaces a
 * console OAuth one: left on the card it would come back at the next start.
 */
static bool
drop_replaced_oauth(const replaced_session *old)
{
   if (old->session.kind != COBALT_SESSION_OAUTH) {
      return true;
   }
   const bool revoked = revoke_session(&old->session);
   cobalt_session_store_clear();
   return revoked;
}

/* What a replaced sign-in leaves behind when the server could not be told. */
static void
note_unrevoked(cobalt_job_result *r)
{
   cobalt_session_set_message(r, "Signed in, but the old sign-in was not revoked. Remove it "
                                 "from your account's connected apps.");
}

void
cobalt_session_run_login(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state)
{
   cobalt_session_teardown_agent();

   const char *entry = cobalt_session_entry_service(in->service);
   SDL_LockMutex(g_session.lock);
   snprintf(g_session.service, sizeof(g_session.service), "%s", entry);
   SDL_UnlockMutex(g_session.lock);
   g_session.wf = new_wf_agent(entry);
   g_session.prefs_loaded = false;
   if (!g_session.wf) {
      cobalt_session_set_message(r, "Could not create the client.");
      return;
   }

   /* The account's PDS is discovered from its handle, so the user never has to
    * name the host it lives on (wf_agent_login_discovered). */
   COBALT_LOGI("session: discovering the PDS for %s", in->identifier);
   char *pds = NULL;
   wf_status status = wf_agent_login_discovered(g_session.wf, in->identifier, in->password, &pds);
   if (status == WF_OK && pds) {
      COBALT_LOGI("session: signed in at %s", pds);
      SDL_LockMutex(g_session.lock);
      snprintf(g_session.service, sizeof(g_session.service), "%s", pds);
      SDL_UnlockMutex(g_session.lock);
   }
   free(pds);
   if (status != WF_OK) {
      COBALT_LOGW("session: login failed (%d)", (int) status);
      cobalt_session_describe_failure(r, status, COBALT_JOB_LOGIN);
      /* The PDS's own wording ("Invalid identifier or password", "A sign in
       * code has been sent to your email") says more than our guess does. */
      const char *why = wf_agent_last_error(g_session.wf);
      if (why && *why) {
         char hint[COBALT_MESSAGE_MAX];
         snprintf(hint, sizeof hint, "%s", r->message);
         cobalt_session_set_message(r, "Server said: %.160s\n%s", why, hint);
      }
      cobalt_session_teardown_agent();
      return;
   }

   /* A console OAuth session being replaced is revoked, but only once its
    * replacement is safely on the card. */
   static replaced_session replaced;
   load_replaced(&replaced);
   const bool saved = cobalt_session_publish();
   if (!saved) {
      /* Signed in, but the credentials will not outlive this run. Worth saying
       * out loud rather than silently making the user retype next boot. */
      cobalt_session_set_message(r, "Signed in, but the session could not be saved to the SD "
                     "card — you will need to sign in again next time.");
      if (!drop_replaced_oauth(&replaced)) {
         COBALT_LOGW("session: the replaced sign-in was not revoked");
      }
   } else if (!revoke_replaced(&replaced)) {
      note_unrevoked(r);
   }
   memset(&replaced, 0, sizeof(replaced));

   *state = COBALT_AUTH_SIGNED_IN;
   r->ok = true;
   COBALT_LOGI("session: signed in as %s (%s)", g_session.handle, g_session.did);
}

/* Hooks for Wolfram's pairing driver. They run on this worker thread. */
static void
pair_on_code(const wf_oauth_pair_begin *begin, void *userdata)
{
   (void) userdata;
   SDL_LockMutex(g_session.lock);
   snprintf(g_session.pair_url, sizeof(g_session.pair_url), "%s", begin->pair_url);
   snprintf(g_session.pair_code, sizeof(g_session.pair_code), "%s", begin->pair_code);
   SDL_UnlockMutex(g_session.lock);
}

/* Quitting, or B on the waiting screen. */
static bool
auth_cancelled(void)
{
   SDL_LockMutex(g_session.lock);
   const bool stop = g_session.stop || g_session.auth_cancel;
   SDL_UnlockMutex(g_session.lock);
   return stop;
}

/*
 * The point after which a sign-in is no longer cancellable: false if it was
 * cancelled first. Clearing oauth_job takes the Cancel button off the screen.
 */
static bool
commit_sign_in(void)
{
   SDL_LockMutex(g_session.lock);
   const bool go = !g_session.stop && !g_session.auth_cancel;
   if (go) {
      g_session.oauth_job = COBALT_JOB_NONE;
   }
   SDL_UnlockMutex(g_session.lock);
   return go;
}

static int
pair_cancel(void *userdata)
{
   (void) userdata;
   return auth_cancelled() ? 1 : 0;
}

static void
pair_sleep(unsigned ms, void *userdata)
{
   (void) userdata;
   /* In slices, so cancelling does not wait out the poll interval. */
   for (unsigned waited = 0; waited < ms && !auth_cancelled(); waited += 100) {
      SDL_Delay(100);
   }
}

/*
 * Browser sign-in through a hosted Wolfram OAuth node. The begin/poll contract,
 * its parsing and the polling loop are Wolfram's (wolfram/oauth_pairing.h);
 * Cobalt keeps only what is its own: showing the pairing URL and code, and
 * turning the node's bearer into a session. The token is never logged.
 */
void
cobalt_session_run_oauth(const cobalt_job_input *in, cobalt_job_result *r, cobalt_auth_state *state)
{
   if (strcmp(in->service, cobalt_session_default_service()) == 0) {
      cobalt_session_set_message(r, "Enter the OAuth node URL in Server / OAuth node.");
      return;
   }

   wf_xrpc_client *client = wf_xrpc_client_new(in->service);
   if (!client) {
      cobalt_session_set_message(r, "Could not create the OAuth-node client.");
      return;
   }
   if (g_session.have_ca) {
      wf_xrpc_client_set_ca_bundle(client, g_session.ca_path);
   }
   wf_status hook = wf_xrpc_client_set_tls_rng(client, cobalt_rng_mbedtls, NULL);
#ifdef COBALT_E2E_HOST
   /* A host curl has no mbedTLS hook to install. */
   if (hook == WF_ERR_UNSUPPORTED) {
      hook = WF_OK;
   }
#endif
   if (hook != WF_OK) {
      COBALT_LOGE("session: could not set up the OAuth-node client (%d)", (int) hook);
      wf_xrpc_client_free(client);
      cobalt_session_set_message(r, "Could not set up the OAuth-node client.");
      return;
   }

   wf_oauth_pair_hooks hooks;
   memset(&hooks, 0, sizeof(hooks));
   hooks.on_code = pair_on_code;
   hooks.cancel = pair_cancel;
   hooks.sleep_ms = pair_sleep;

   wf_oauth_pair_poll poll;
   memset(&poll, 0, sizeof(poll));
   const wf_status st = wf_oauth_pair_run(client, in->identifier, &hooks, &poll);
   wf_xrpc_client_free(client);

   SDL_LockMutex(g_session.lock);
   g_session.pair_url[0] = '\0';
   g_session.pair_code[0] = '\0';
   SDL_UnlockMutex(g_session.lock);

   switch (st) {
      case WF_OK:
         break;
      case WF_ERR_AUTH:
         if (poll.message[0]) {
            cobalt_session_set_message(r, "%s", poll.message);
         } else {
            cobalt_session_set_message(r, "OAuth sign-in failed.");
         }
         wf_oauth_pair_poll_wipe(&poll);
         return;
      case WF_ERR_TIMEOUT:
         cobalt_session_set_message(r, "The web sign-in request expired. Start it again.");
         return;
      case WF_ERR_STATE:
         cobalt_session_set_message(r, "Sign-in was cancelled.");
         return;
      case WF_ERR_PARSE:
         cobalt_session_set_message(r, "The OAuth node sent a response Cobalt could not use.");
         return;
      default:
         cobalt_session_set_message(r, "Could not reach the OAuth node. Check Server / OAuth node "
                                       "and the network connection, or use an app password instead.");
         return;
   }

   if (!commit_sign_in()) {
      wf_oauth_pair_poll_wipe(&poll);
      cobalt_session_set_message(r, "Sign-in was cancelled.");
      return;
   }

   cobalt_session_teardown_agent();
   g_session.wf = new_wf_agent(poll.service);
   if (!g_session.wf) {
      wf_oauth_pair_poll_wipe(&poll);
      cobalt_session_set_message(r, "Could not create a session for the OAuth node.");
      return;
   }
   const wf_status bearer = wf_agent_set_bearer(g_session.wf, poll.token, poll.handle, poll.did);
   if (bearer != WF_OK) {
      COBALT_LOGW("session: the node's session was refused (%d)", (int) bearer);
      wf_oauth_pair_poll_wipe(&poll);
      cobalt_session_teardown_agent();
      cobalt_session_set_message(r, "The OAuth node returned an unusable session.");
      return;
   }
   static replaced_session replaced;
   load_replaced(&replaced);
   const bool saved = cobalt_session_publish();
   *state = COBALT_AUTH_SIGNED_IN;
   r->ok = true;
   snprintf(r->message, sizeof(r->message), "Signed in as %.160s", poll.handle);
   if (!saved) {
      cobalt_session_set_message(r, "Signed in, but the session could not be saved to the SD "
                                    "card. Sign in again next time.");
      if (!drop_replaced_oauth(&replaced)) {
         COBALT_LOGW("session: the replaced sign-in was not revoked");
      }
   } else if (!revoke_replaced(&replaced)) {
      note_unrevoked(r);
   }
   memset(&replaced, 0, sizeof(replaced));
   wf_oauth_pair_poll_wipe(&poll);
}

#define OAUTH_POLL_MS 3000
/* The longest Cobalt waits for approval; a server's own limit is shorter. */
#define OAUTH_WAIT_MS (5u * 60u * 1000u)

static void
clear_prompt(void)
{
   SDL_LockMutex(g_session.lock);
   g_session.pair_url[0] = '\0';
   g_session.pair_short_url[0] = '\0';
   g_session.pair_code[0] = '\0';
   g_session.code_note[0] = '\0';
   memset(g_session.auth_typed, 0, sizeof(g_session.auth_typed));
   SDL_UnlockMutex(g_session.lock);
}

static void
set_code_note(const char *note)
{
   SDL_LockMutex(g_session.lock);
   snprintf(g_session.code_note, sizeof(g_session.code_note), "%s", note);
   SDL_UnlockMutex(g_session.lock);
}

/* Wait for the relay or a typed code. */
static cobalt_oauth_status
await_callback(const cobalt_oauth_ops *ops, void *pending,
               cobalt_oauth_callback *callback)
{
   const uint32_t started = SDL_GetTicks();
   uint32_t next_poll = started;
   bool relay_spent = false; /* it will only say "collected" from now on */
   for (;;) {
      if (auth_cancelled()) {
         return COBALT_OAUTH_PENDING;
      }

      char typed[COBALT_OAUTH_TYPED_MAX];
      SDL_LockMutex(g_session.lock);
      memcpy(typed, g_session.auth_typed, sizeof(typed));
      memset(g_session.auth_typed, 0, sizeof(g_session.auth_typed));
      SDL_UnlockMutex(g_session.lock);
      if (typed[0]) {
         const cobalt_oauth_status st = ops->typed(pending, typed, callback);
         memset(typed, 0, sizeof(typed));
         if (st == COBALT_OAUTH_BAD_INPUT) {
            set_code_note("That code was not accepted. Check it and try again.");
         } else if (st == COBALT_OAUTH_TRANSPORT) {
            set_code_note("Could not reach the server. Type the code again.");
         } else if (st != COBALT_OAUTH_PENDING) {
            return st;
         }
      }

      const uint32_t now = SDL_GetTicks();
      if (now - started >= OAUTH_WAIT_MS) {
         return COBALT_OAUTH_EXPIRED;
      }
      if (!relay_spent && (int32_t) (now - next_poll) >= 0) {
         const cobalt_oauth_status st = ops->poll(pending, callback);
         /* A dropped poll is not the end: the relay is asked again, and the
          * code can still be typed. */
         if (st == COBALT_OAUTH_REPLY_LOST) {
            set_code_note("The reply was lost. Type the code your phone shows.");
            relay_spent = true;
         } else if (st != COBALT_OAUTH_PENDING && st != COBALT_OAUTH_TRANSPORT) {
            return st;
         }
         next_poll = SDL_GetTicks() + OAUTH_POLL_MS;
      }
      SDL_Delay(50);
   }
}

static void
describe_oauth_failure(cobalt_job_result *r, cobalt_oauth_status st)
{
   switch (st) {
      case COBALT_OAUTH_EXPIRED:
         cobalt_session_set_message(r, "The sign-in request expired. Start it again.");
         break;
      case COBALT_OAUTH_REJECTED:
         cobalt_session_set_message(r, "The server refused the sign-in.");
         break;
      case COBALT_OAUTH_TRANSPORT:
         cobalt_session_set_message(r, "Could not reach the server. Check the network connection.");
         break;
      default:
         cobalt_session_set_message(r, "OAuth sign-in failed.");
         break;
   }
}

static bool
persist_oauth(const cobalt_stored_session *session, void *userdata)
{
   (void) userdata;
   static cobalt_stored_session copy;
   copy = *session;
   copy.kind = COBALT_SESSION_OAUTH;
   const bool saved = cobalt_session_store_save(&copy);
   memset(&copy, 0, sizeof(copy));
   return saved;
}

/* Give a fresh agent the stored session. Sets no message and keeps the store. */
static cobalt_oauth_status
attach_oauth(const cobalt_oauth_ops *ops, const cobalt_stored_session *session)
{
   cobalt_session_teardown_agent();
   SDL_LockMutex(g_session.lock);
   snprintf(g_session.service, sizeof(g_session.service), "%s", session->service);
   SDL_UnlockMutex(g_session.lock);

   g_session.wf = new_wf_agent(session->service);
   g_session.prefs_loaded = false;
   if (!g_session.wf) {
      return COBALT_OAUTH_FAILED;
   }
   const cobalt_oauth_status st =
      ops->attach(ops->ctx, g_session.wf, session, persist_oauth, NULL);
   if (st != COBALT_OAUTH_OK) {
      cobalt_session_teardown_agent();
      return st;
   }
   g_session.oauth_session = true;
   SDL_LockMutex(g_session.lock);
   snprintf(g_session.handle, sizeof(g_session.handle), "%s", session->handle);
   snprintf(g_session.did, sizeof(g_session.did), "%s", session->did);
   SDL_UnlockMutex(g_session.lock);
   return COBALT_OAUTH_OK;
}

void
cobalt_session_run_oauth_direct(const cobalt_job_input *in, cobalt_job_result *r,
                                cobalt_auth_state *state)
{
   const cobalt_oauth_ops *ops = cobalt_oauth_get_ops();
   if (!ops) {
      cobalt_session_set_message(r, "This build cannot sign in with OAuth on the console.");
      return;
   }

   cobalt_oauth_prompt prompt;
   memset(&prompt, 0, sizeof(prompt));
   void *pending = NULL;
   cobalt_oauth_status st =
      ops->begin(ops->ctx, in->identifier, cobalt_oauth_scope(), &prompt, &pending);
   if (st != COBALT_OAUTH_OK) {
      describe_oauth_failure(r, st);
      return;
   }

   SDL_LockMutex(g_session.lock);
   snprintf(g_session.pair_url, sizeof(g_session.pair_url), "%s", prompt.url);
   snprintf(g_session.pair_short_url, sizeof(g_session.pair_short_url), "%s", prompt.short_url);
   snprintf(g_session.pair_code, sizeof(g_session.pair_code), "%s", prompt.code);
   SDL_UnlockMutex(g_session.lock);

   cobalt_oauth_callback callback;
   static cobalt_stored_session session;
   memset(&callback, 0, sizeof(callback));
   memset(&session, 0, sizeof(session));
   st = await_callback(ops, pending, &callback);
   if (st == COBALT_OAUTH_OK) {
      st = ops->complete(pending, &callback, &session);
   }
   ops->end(pending);
   memset(&callback, 0, sizeof(callback));
   clear_prompt();

   const bool failed = st != COBALT_OAUTH_OK && st != COBALT_OAUTH_PENDING;
   if (failed && !auth_cancelled()) {
      memset(&session, 0, sizeof(session));
      describe_oauth_failure(r, st);
      return;
   }
   if (!commit_sign_in()) {
      /* Cancelled while the exchange was in flight: do not keep what it gave. */
      if (st == COBALT_OAUTH_OK) {
         ops->revoke(ops->ctx, &session);
      }
      memset(&session, 0, sizeof(session));
      cobalt_session_set_message(r, "Sign-in was cancelled.");
      return;
   }
   if (st != COBALT_OAUTH_OK) {
      memset(&session, 0, sizeof(session));
      describe_oauth_failure(r, st);
      return;
   }

   /* Saved before it is used: its refresh token works once. The one it
    * replaces is revoked only after that. */
   static replaced_session replaced;
   load_replaced(&replaced);
   session.kind = COBALT_SESSION_OAUTH;
   if (!cobalt_session_store_save(&session)) {
      ops->revoke(ops->ctx, &session);
      memset(&session, 0, sizeof(session));
      memset(&replaced, 0, sizeof(replaced));
      cobalt_session_set_message(r, "The sign-in could not be saved to the SD card, so it was "
                                    "not kept.");
      return;
   }
   const bool revoked = revoke_replaced(&replaced);
   memset(&replaced, 0, sizeof(replaced));

   st = attach_oauth(ops, &session);
   memset(&session, 0, sizeof(session));
   if (st == COBALT_OAUTH_REJECTED) {
      cobalt_session_store_clear();
      cobalt_session_set_message(r, "The server refused the sign-in.%s",
                                 revoked ? "" : " The old one was not revoked: check your "
                                                "account's connected apps.");
      return;
   }
   if (st != COBALT_OAUTH_OK) {
      cobalt_session_set_message(r, "Approved and saved; Cobalt tries the server again next "
                                    "start.%s",
                                 revoked ? "" : " The old sign-in was not revoked: check "
                                                "connected apps.");
      return;
   }
   if (!revoked) {
      note_unrevoked(r);
   }
   *state = COBALT_AUTH_SIGNED_IN;
   r->ok = true;
   COBALT_LOGI("session: signed in with OAuth as %s", g_session.handle);
}

static void
resume_oauth(const cobalt_stored_session *stored, cobalt_job_result *r,
             cobalt_auth_state *state)
{
   const cobalt_oauth_ops *ops = cobalt_oauth_get_ops();
   if (!ops) {
      /* Not this build's to throw away. */
      cobalt_session_set_message(r, "This build cannot use the saved OAuth sign-in.");
      return;
   }
   const cobalt_oauth_status st = attach_oauth(ops, stored);
   if (st != COBALT_OAUTH_OK) {
      describe_oauth_failure(r, st);
      /* Only a definite refusal: anything else may work next time. */
      if (st == COBALT_OAUTH_REJECTED) {
         cobalt_session_store_clear();
         cobalt_session_set_message(r, "The saved sign-in is no longer valid. Sign in again.");
      }
      return;
   }
   *state = COBALT_AUTH_SIGNED_IN;
   r->ok = true;
   COBALT_LOGI("session: resumed as %s", g_session.handle);
}

void
cobalt_session_run_resume(cobalt_job_result *r, cobalt_auth_state *state)
{
   static cobalt_stored_session stored;
   if (!cobalt_session_store_load(&stored)) {
      /*
       * Present but undecodable is unrecoverable by construction — a missing
       * or replaced device.key, or a corrupt file. Clearing it stops
       * cobalt_session_has_saved() firing a doomed resume on every boot with a
       * message that says nothing is stored.
       */
      if (cobalt_session_store_exists()) {
         COBALT_LOGW("session: stored credentials could not be decoded, clearing");
         cobalt_session_store_clear();
         cobalt_session_set_message(r, "The saved session could not be read, and was not "
                                       "erased. Sign in again.");
      } else {
         cobalt_session_set_message(r, "No saved session was found.");
      }
      return;
   }

   /* One an earlier build left readable without a key, before anything else
    * can go wrong. It resumes either way. */
   (void) cobalt_session_store_reseal();

   if (stored.kind == COBALT_SESSION_OAUTH) {
      resume_oauth(&stored, r, state);
      memset(&stored, 0, sizeof(stored));
      return;
   }

   cobalt_session_teardown_agent();

   char service[COBALT_SERVICE_MAX];
   snprintf(service, sizeof(service), "%s",
            stored.service[0] ? stored.service : cobalt_session_default_service());

   SDL_LockMutex(g_session.lock);
   snprintf(g_session.service, sizeof(g_session.service), "%s", service);
   SDL_UnlockMutex(g_session.lock);

   g_session.wf = new_wf_agent(service);
   g_session.prefs_loaded = false;
   if (!g_session.wf) {
      memset(&stored, 0, sizeof(stored));
      cobalt_session_set_message(r, "Could not create the client.");
      return;
   }

   /* Wolfram deep-copies this, so the stored copy can be wiped straight after. */
   wf_status status;
   if (stored.refresh_jwt[0] == '\0') {
      COBALT_LOGI("session: resuming OAuth-node session for %s at %s",
                  stored.handle, service);
      status = wf_agent_set_bearer(g_session.wf, stored.access_jwt,
                                   stored.handle, stored.did);
   } else {
      wf_session_data data;
      memset(&data, 0, sizeof(data));
      data.access_jwt = stored.access_jwt;
      data.refresh_jwt = stored.refresh_jwt;
      data.handle = stored.handle;
      data.did = stored.did;
      data.email_confirmed = -1;
      data.email_auth_factor = -1;
      data.active = -1;
      COBALT_LOGI("session: resuming %s at %s", stored.handle, service);
      status = wf_agent_resume(g_session.wf, &data);
   }
   memset(&stored, 0, sizeof(stored));

   if (status != WF_OK) {
      COBALT_LOGW("session: resume failed (%d)", (int) status);
      cobalt_session_describe_failure(r, status, COBALT_JOB_RESUME);
      /* Read before the agent goes. */
      const long http = wf_agent_session_http_status(g_session.wf);
      cobalt_session_teardown_agent();
      /* A refresh JWT the server has rejected is never coming back, so do not
       * leave it on the card to fail again on the next boot. No answer, a rate
       * limit, a server error or a request timeout say nothing about the
       * token: those are worth retrying with the same credentials. */
      const bool temporary = http == 408 || (http >= 500 && http <= 599);
      if (status == WF_ERR_AUTH || (status == WF_ERR_HTTP && !temporary)) {
         cobalt_session_store_clear();
      }
      return;
   }

   /* Resuming refreshes as part of resuming, so the tokens in hand are already
    * newer than the ones just read off the card. */
   cobalt_session_publish();

   *state = COBALT_AUTH_SIGNED_IN;
   r->ok = true;
   COBALT_LOGI("session: resumed as %s", g_session.handle);
}

/* Anything signing out left on the card is said, after whatever the message
 * already says. */
static void
say_left(cobalt_job_result *r, cobalt_sign_out_result signed_out)
{
   const char *left = NULL;
   switch (signed_out) {
      case COBALT_SIGN_OUT_LEGACY_HELD:
         left = "An older sign-in on the card was left: its owner could not be checked.";
         break;
      case COBALT_SIGN_OUT_KEPT:
         left = "A sign-in that could not be read is still on the card: see the README.";
         break;
      case COBALT_SIGN_OUT_LEGACY_UNSAFE:
         left = "An older sign-in on the card could not be locked and may come back: see the README.";
         break;
      case COBALT_SIGN_OUT_FAILED:
         left = "A saved sign-in could not be erased from the SD card and may come back: see the README.";
         break;
      case COBALT_SIGN_OUT_DONE:
      default:
         return;
   }
   char said[sizeof(r->message)];
   snprintf(said, sizeof(said), "%s", r->message[0] ? r->message : "Signed out.");
   cobalt_session_set_message(r, "%s %s", said, left);
}

void
cobalt_session_run_logout(cobalt_job_result *r, cobalt_auth_state *state)
{
   /* While the credentials are still on the card. An OAuth session that
    * cannot be read back cannot be revoked, and that is not success. */
   static cobalt_stored_session stored;
   const bool loaded = cobalt_session_store_load(&stored);
   const bool revoked = loaded ? revoke_session(&stored) : !g_session.oauth_session;
   memset(&stored, 0, sizeof(stored));

   if (g_session.wf && g_session.oauth_session) {
      cobalt_session_teardown_agent();
   } else if (g_session.wf) {
      /* Best effort. Wolfram clears the local session either way, and a user
       * who asked to sign out must end up signed out even if the PDS is
       * unreachable — so a failure here is logged, not surfaced. */
      wf_status status = wf_agent_logout(g_session.wf);
      if (status != WF_OK) {
         COBALT_LOGW("session: deleteSession failed (%d) — clearing locally anyway",
                     (int) status);
      }
      cobalt_session_teardown_agent();
   }

   const cobalt_sign_out_result signed_out = cobalt_session_store_sign_out();

   SDL_LockMutex(g_session.lock);
   g_session.handle[0] = '\0';
   g_session.did[0] = '\0';
   /* The feed belongs to the account that just signed out. */
   cobalt_feed_reset(&g_session.feed);
   g_session.feed.cursor[0] = '\0';
   g_session.feed.has_more = false;
   cobalt_thread_reset(&g_session.conversation);
   cobalt_notifications_reset(&g_session.notifications);
   cobalt_chat_inbox_reset(&g_session.chat);
   cobalt_chat_inbox_reset(&g_session.requests);
   cobalt_chat_thread_reset(&g_session.chat_thread);
   cobalt_chat_join_requests_reset(&g_session.join_requests);
   g_session.chat_started[0] = '\0';
   cobalt_profile_reset(&g_session.profile);
   cobalt_feed_reset(&g_session.author_feed);
   cobalt_actor_list_reset(&g_session.muted);
   cobalt_actor_list_reset(&g_session.blocked);
   cobalt_actor_list_reset(&g_session.followers);
   cobalt_actor_list_reset(&g_session.following);
   /* Thread mutes are the account's server-side state; the local record must
    * not follow the next person who signs in on this console. */
   g_session.muted_thread_count = 0;
   g_session.follow_actor[0] = '\0';
   cobalt_actor_list_reset(&g_session.search);
   SDL_UnlockMutex(g_session.lock);

   *state = COBALT_AUTH_SIGNED_OUT;
   r->ok = true;
   if (!revoked) {
      cobalt_session_set_message(r, "Signed out here, but the server was not told. Remove "
                                    "Cobalt from your account's connected apps.");
   }
   say_left(r, signed_out);
   COBALT_LOGI("session: signed out");
}

#endif /* COBALT_HAS_WOLFRAM */

bool
cobalt_session_begin_login(const char *service, const char *identifier,
                           const char *password)
{
   if (!identifier || !identifier[0] || !password || !password[0]) {
      return false;
   }

   cobalt_job_input in;
   memset(&in, 0, sizeof(in));

   if (!cobalt_session_normalise_service(service, in.service, sizeof(in.service))) {
      COBALT_LOGW("session: service URL too long");
      return false;
   }
   snprintf(in.identifier, sizeof(in.identifier), "%s", identifier);
   snprintf(in.password, sizeof(in.password), "%s", password);

   bool ok = cobalt_session_submit(COBALT_JOB_LOGIN, &in);
   memset(&in, 0, sizeof(in));
   return ok;
}

bool
cobalt_session_begin_oauth(const char *oauth_node, const char *handle)
{
   bool available = cobalt_session_available();
#ifdef COBALT_E2E_HOST
   /* Host end-to-end only: the host has no trust store or console entropy, and
    * talks plain HTTP to a localhost mock node. Never defined in a Wii U build. */
   available = g_session.initialised;
#endif
   if (!oauth_node || !oauth_node[0] || !handle || !handle[0] ||
       cobalt_session_busy() || !available) {
      return false;
   }

   char service[COBALT_SERVICE_MAX];
   if (!cobalt_session_normalise_service(oauth_node, service, sizeof(service))) {
      return false;
   }

   SDL_LockMutex(g_session.lock);
   /* The wait cannot run on the frame loop, which draws its Cancel button. */
   if (g_session.busy || !g_session.thread) {
      SDL_UnlockMutex(g_session.lock);
      return false;
   }
   memset(&g_session.input, 0, sizeof(g_session.input));
   snprintf(g_session.input.service, sizeof(g_session.input.service), "%s", service);
   snprintf(g_session.input.identifier, sizeof(g_session.input.identifier), "%s", handle);
   g_session.pending = COBALT_JOB_OAUTH;
   g_session.oauth_job = COBALT_JOB_OAUTH;
   g_session.busy = true;
   g_session.have_result = false;
   g_session.resting_state = g_session.state;
   g_session.state = COBALT_AUTH_WORKING;
   g_session.pair_url[0] = '\0';
   g_session.pair_short_url[0] = '\0';
   g_session.pair_code[0] = '\0';
   g_session.code_note[0] = '\0';
   g_session.auth_cancel = false;
   memset(g_session.auth_typed, 0, sizeof(g_session.auth_typed));
   SDL_CondSignal(g_session.wake);
   SDL_UnlockMutex(g_session.lock);
   return true;
}

bool
cobalt_session_oauth_direct_available(void)
{
   return cobalt_oauth_get_ops() != NULL;
}

bool
cobalt_session_begin_oauth_direct(const char *handle)
{
   bool available = cobalt_session_available();
#ifdef COBALT_E2E_HOST
   available = g_session.initialised;
#endif
   if (!cobalt_session_oauth_direct_available() || !handle || !handle[0] ||
       !strncmp(handle, "did:", 4) || strlen(handle) >= COBALT_IDENTIFIER_MAX ||
       !available) {
      return false;
   }

   SDL_LockMutex(g_session.lock);
   /* The wait cannot run on the frame loop, which draws its Cancel button. */
   if (g_session.busy || !g_session.thread) {
      SDL_UnlockMutex(g_session.lock);
      return false;
   }
   memset(&g_session.input, 0, sizeof(g_session.input));
   snprintf(g_session.input.identifier, sizeof(g_session.input.identifier), "%s", handle);
   g_session.pending = COBALT_JOB_OAUTH_DIRECT;
   g_session.oauth_job = COBALT_JOB_OAUTH_DIRECT;
   g_session.busy = true;
   g_session.have_result = false;
   g_session.resting_state = g_session.state;
   g_session.state = COBALT_AUTH_WORKING;
   g_session.pair_url[0] = '\0';
   g_session.pair_short_url[0] = '\0';
   g_session.pair_code[0] = '\0';
   g_session.code_note[0] = '\0';
   g_session.auth_cancel = false;
   memset(g_session.auth_typed, 0, sizeof(g_session.auth_typed));
   SDL_CondSignal(g_session.wake);
   SDL_UnlockMutex(g_session.lock);
   return true;
}

bool
cobalt_session_signing_in_with_oauth(void)
{
   if (!g_session.lock) {
      return false;
   }
   SDL_LockMutex(g_session.lock);
   const bool yes = g_session.busy && g_session.oauth_job != COBALT_JOB_NONE;
   SDL_UnlockMutex(g_session.lock);
   return yes;
}

bool
cobalt_session_code_entry(void)
{
   if (!g_session.lock) {
      return false;
   }
   SDL_LockMutex(g_session.lock);
   const bool yes = g_session.busy && g_session.oauth_job == COBALT_JOB_OAUTH_DIRECT;
   SDL_UnlockMutex(g_session.lock);
   return yes;
}

void
cobalt_session_cancel_sign_in(void)
{
   if (!g_session.lock) {
      return;
   }
   SDL_LockMutex(g_session.lock);
   g_session.auth_cancel = true;
   SDL_UnlockMutex(g_session.lock);
}

bool
cobalt_session_submit_code(const char *text)
{
   if (!g_session.lock || !text || !text[0] ||
       strlen(text) >= sizeof(g_session.auth_typed)) {
      return false;
   }
   SDL_LockMutex(g_session.lock);
   if (!g_session.busy || g_session.oauth_job != COBALT_JOB_OAUTH_DIRECT) {
      SDL_UnlockMutex(g_session.lock);
      return false;
   }
   snprintf(g_session.auth_typed, sizeof(g_session.auth_typed), "%s", text);
   g_session.code_note[0] = '\0';
   SDL_UnlockMutex(g_session.lock);
   return true;
}

bool
cobalt_session_begin_resume(void)
{
   cobalt_job_input in;
   memset(&in, 0, sizeof(in));
   return cobalt_session_submit(COBALT_JOB_RESUME, &in);
}

bool
cobalt_session_begin_logout(void)
{
   cobalt_job_input in;
   memset(&in, 0, sizeof(in));
   return cobalt_session_submit(COBALT_JOB_LOGOUT, &in);
}
