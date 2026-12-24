#pragma once

/*
 * The console OAuth ops (atproto/oauth_ops.h) over Wolfram's client.
 *
 * NOTHING INSTALLS THEM. The relay poll() asks is not deployed (cobalt#336)
 * and the client metadata is not hosted (cobalt#337).
 */

#include "atproto/oauth_ops.h"

#ifdef COBALT_HAS_WOLFRAM

#include <wolfram/xrpc.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Give a new connection its CA bundle and TLS RNG. False stops it being used. */
typedef bool (*cobalt_oauth_prepare_fn)(wf_xrpc_client *transport, void *userdata);

/*
 * Set the whole table. One attached session at a time, on one thread.
 */
void cobalt_oauth_wolfram_fill(cobalt_oauth_ops *ops,
                               cobalt_oauth_prepare_fn prepare, void *userdata);

#ifdef __cplusplus
}
#endif

#endif /* COBALT_HAS_WOLFRAM */
