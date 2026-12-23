# What OAuth on the console asks for

For [#335](https://github.com/ewanc26/cobalt/issues/335). The list is
`cobalt_oauth_scope()` in `src/atproto/oauth_scope.c`, and the hosted client
metadata has to declare the same one.

**Not yet tried against a real authorisation server.** It was derived from the
calls Cobalt makes and the [permission specification](https://atproto.com/specs/permission).
In particular it is not confirmed that preferences and chat are accepted in this
form. `transition:generic` and `transition:chat.bsky` are not used and must not
be added.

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

The relay, callback page and client metadata are drafted in
[murmur#46](https://github.com/ewanc26/murmur/pull/46) and are not deployed.
That draft notes that the protocol limits an untrusted public client's session
to two weeks, so expect to approve the console again at least that often.
