#pragma once

/* The Wolfram-backed OAuth ops (atproto/oauth_wolfram.h) against a fake
 * identity, data and authorization server. Adds to the run's totals. Needs the
 * random generator up and no saved session; leaves neither ops nor session. */
void e2e_oauth_wolfram(int *checks, int *failures);
