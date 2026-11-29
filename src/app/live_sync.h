#pragma once

/*
 * Keeps the live-updates stream (atproto/live_stream.h) in step with what the
 * console is doing: running only while the app is in the foreground, the
 * setting is on and an account is signed in.
 *
 * Called once a frame from main.c. The follow list is fetched as a job the
 * first time the stream is wanted for a sign-in, and not again until the
 * stream is turned off, the app is backgrounded or the account changes.
 */

#include <stdbool.h>

/* `enabled` is the Live updates setting; `foreground` is ProcUI's state. */
void cobalt_live_sync(bool enabled, bool foreground);
