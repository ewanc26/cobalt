# What OAuth on the console asks for

For [#335](https://github.com/ewanc26/cobalt/issues/335). The list is
`cobalt_oauth_scope()` in `src/atproto/oauth_scope.c`, and the hosted client
metadata has to declare the same one. That document is
[`oauth-client-metadata.json`](oauth-client-metadata.json), to be served as it is
from `https://croft.click/oauth/cobalt/client-metadata.json`
([pkgs#338](https://github.com/ewanc26/pkgs/issues/338)); it is not hosted yet.
A host test fails if its scope and the code's differ.

It was derived from the calls Cobalt makes and the
[permission specification](https://atproto.com/specs/permission), then tried
against the reference PDS (below). `transition:generic` and
`transition:chat.bsky` are not used and must not be added.

| Scope | What Cobalt does with it |
|---|---|
| `atproto` | Required by the protocol |
| `blob:image/*` | Attaching a JPEG or PNG to a post |
| `repo:app.bsky.feed.post`, `.like`, `.repost`, `.threadgate` | Post, reply, quote, delete, like, repost, reply controls |
| `repo:app.bsky.graph.follow`, `.block`, `.list`, `.listitem` | Follow, block, curate lists |
| `repo:app.bsky.actor.profile` | Edit display name and bio |
| `rpc` on `did:web:api.bsky.app#bsky_appview` | Timelines, feeds, threads, profiles, search, notifications, bookmarks, mutes, preferences and saved feeds, labelers |
| `rpc` on `did:web:api.bsky.chat#bsky_chat` | Direct messages and group chats |
| `rpc:com.atproto.moderation.createReport`, any audience | Reports go to the labeler the report is for |

The `rpc` entries name each method, which makes the list long. Adding a feature
that calls a new one means adding it here, in the code and in the metadata.
Existing sign-ins will not have it until the user signs in again.

One entry is not a call Cobalt makes: the PDS refuses `getFeed` unless
`getFeedSkeleton` is granted too, because it serves a custom feed by asking the
feed generator for the skeleton.

## What has been tried

`tools/oauth-scope-check` runs Bluesky's reference PDS (`@atproto/pds` 0.7.3,
through `@atproto/dev-env` 0.10.3) and a PLC directory on the same machine,
signs in to a throwaway account with this list through PAR, consent and the
token exchange, and makes each call Cobalt makes.

```sh
cd tools/oauth-scope-check && npm ci && npm run check
```

It needs Node 24 or later; `package-lock.json` fixes every dependency. It passes
when the whole list is granted and every method and collection in it is tried, every call is refused with `atproto`
alone and not refused for its scope with the list, the calls that need no
permission work with `atproto` alone, and an unlisted method, an
unlisted collection and a video upload are refused, and the same PDS accepts the
metadata document above as served from its `client_id`. It is run by hand, not in CI,
and its list of calls is written out, so a new call has to be added there too.

It does **not** show that bsky.social or another host behaves the same, that the
AppView or chat service accepts the forwarded call (both are a local stub), or
anything about the published client metadata (it uses the protocol's `localhost`
development client). The document above is not fetched by that sign-in; the
check hands it to the same PDS's metadata validator instead.

The relay, callback page and metadata layout are described in
[murmur's `docs/oauth.md`](https://github.com/ewanc26/murmur/blob/main/docs/oauth.md)
and are not deployed. That document notes that the protocol limits an untrusted public client's session
to two weeks, so expect to approve the console again at least that often.
