#pragma once

/*
 * Persisted PDS credentials.
 *
 * AGENTS.md §7 asks for the session/refresh token to be stored on the SD card
 * "encrypted or at minimum not in plaintext next to other save data", with a
 * sign-out that wipes it. This module is that.
 *
 * What the encryption is, and is not
 * ----------------------------------
 * The payload is AES-256-CTR under a 32-byte key held in `device.key`, which is
 * generated once per console user and lives in the same directory (see
 * util/userdata.h). That is
 * deliberate and it is worth being blunt about what it buys:
 *
 *   - It does defend against the credential leaking incidentally: a log dump, a
 *     screenshot of the card's contents, a stray copy of session.dat, someone
 *     opening the file in a text editor. That is the realistic exposure for a
 *     token sitting on a removable card in a console.
 *   - It does NOT defend against anyone who has the whole SD card. Both files
 *     are right there. The Wii U gives homebrew no keystore, no secure element
 *     and no per-title secret to bind to, so there is nothing to derive a key
 *     from that an attacker with the card would not also have.
 *
 * Treating this as real at-rest encryption would be wrong. Treating it as
 * "not plaintext", which is exactly the bar §7 sets, is accurate.
 *
 * Sign-out overwrites both files before unlinking them, so the tokens do not
 * survive as recoverable data in the directory entry.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ATProto access/refresh JWTs run to a few hundred bytes; this leaves room for
 * a PDS that is more generous with claims without going anywhere near the
 * console's memory budget. */
#define COBALT_JWT_MAX      1024
#define COBALT_HANDLE_MAX    128
#define COBALT_DID_MAX       128
#define COBALT_SERVICE_MAX   192
/* An OAuth issuer: 255 characters, as the drafted relay allows. */
#define COBALT_ISSUER_MAX    256
/*
 * The OAuth core's whole serialised session: both tokens, the DPoP private key
 * and the granted scope. Against the reference PDS the access token alone is
 * 3.7 kB, since it repeats Cobalt's 2.1 kB scope list, so about 6 kB in all.
 * The rest is room for a longer list and a more generous server.
 */
#define COBALT_SESSION_JSON_MAX 16384

typedef enum {
   /* App password (legacy) or an OAuth node's bearer; the node one is told
    * apart by its empty refresh_jwt. */
   COBALT_SESSION_LEGACY = 0,
   /* AT Protocol OAuth on the console: tokens bound to a DPoP key. */
   COBALT_SESSION_OAUTH,
} cobalt_session_kind;

typedef struct {
   cobalt_session_kind kind;
   /* The PDS these tokens are valid for. Stored because an account's real PDS
    * is discovered at login (from didDoc#atproto_pds) and is often not the
    * entry-point host the user typed. */
   char service[COBALT_SERVICE_MAX];
   char handle[COBALT_HANDLE_MAX];
   char did[COBALT_DID_MAX];
   char access_jwt[COBALT_JWT_MAX];
   char refresh_jwt[COBALT_JWT_MAX];
   /* OAuth only: the authorisation server, needed to refresh and to revoke,
    * and the session as the OAuth core serialised it, which only the core
    * reads. access_jwt and refresh_jwt are not used: the tokens are in there. */
   char issuer[COBALT_ISSUER_MAX];
   char session_json[COBALT_SESSION_JSON_MAX];
} cobalt_stored_session;
/* Too big for a console thread's stack: give it static or heap storage. */

/*
 * Write the credentials to the current user's directory: a temporary file, then
 * a swap. The Wii U's rename() will not replace a file, so the swap is remove
 * then rename (or, if that fails, a copy) and is not atomic on its own; a
 * complete temporary file left by an interruption is newer than session.dat and
 * the next load or save takes it.
 * That matters for OAuth, whose refresh tokens work once. True therefore means
 * the session is on the card, swapped in or not. A save is refused rather than
 * overwrite a temporary file that is the only copy.
 *
 * A field that is not NUL-terminated inside its buffer is refused, as is an
 * OAuth session missing its DID, issuer or serialised session.
 */
bool cobalt_session_store_save(const cobalt_stored_session *session);
/* Save and load work in static buffers: call them from one thread at a time. */

/*
 * Read the credentials back. Returns false — with `out` fully zeroed — if the
 * file is absent, truncated, from a different format version, or does not
 * decrypt cleanly under the current device key. One sealed under zeros by an
 * earlier build opens under any device.key file, though not without one.
 */
bool cobalt_session_store_load(cobalt_stored_session *out);
/* Seal a session that is under a key of zeros again, under a new key. Call at
 * start-up, after a load. True if it was sealed again; false if there was no
 * need, or it could not be done, as when the card does not confirm a write,
 * and then it still loads. */
bool cobalt_session_store_reseal(void);

/* Whether the file at `path` was sealed under a key of zeros, which is what a
 * cut-short erase leaves behind: 1 yes, 0 no, -1 the card would not say. */
int cobalt_session_store_zeros_open(const char *path);

/* Test seam: replace rename() in the swap. NULL restores it. */
void cobalt_session_store_set_rename_for_test(int (*fn)(const char *, const char *));
/* Stands in for fsync(); NULL restores it. */
void cobalt_session_store_set_fsync_for_test(int (*fn)(int));
/* Stands in for fread() when a swap falls back to copying; NULL restores it. */
void cobalt_session_store_set_copy_read_for_test(
   size_t (*fn)(void *, size_t, size_t, FILE *));

/* True if a stored session file is present. Does not attempt to decrypt it. */
bool cobalt_session_store_exists(void);

/*
 * Wipe this user's saved sign-in, and nothing outside their own folder. This is
 * what every automatic failure uses. A session that cannot be read is moved into
 * a `kept-<k>` folder with its key instead; false if that could not be done, and
 * then nothing was erased.
 */
bool cobalt_session_store_clear(void);

typedef enum {
   COBALT_SIGN_OUT_DONE = 0,
   COBALT_SIGN_OUT_LEGACY_HELD,   /* an unverified older sign-in was left */
   COBALT_SIGN_OUT_LEGACY_UNSAFE, /* left, and it could not be marked */
   COBALT_SIGN_OUT_KEPT,          /* a session that could not be read is kept */
   COBALT_SIGN_OUT_FAILED,        /* a file could not be erased */
} cobalt_sign_out_result;

/* The user asked to sign out: also wipes an older sign-in proven to be theirs
 * (util/userdata.h). */
cobalt_sign_out_result cobalt_session_store_sign_out(void);

#ifdef __cplusplus
}
#endif
