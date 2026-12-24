#include "atproto/oauth_ops.h"

#include <stddef.h>

static const cobalt_oauth_ops *installed;

void
cobalt_oauth_set_ops(const cobalt_oauth_ops *ops)
{
   installed = ops;
}

const cobalt_oauth_ops *
cobalt_oauth_get_ops(void)
{
   return installed;
}

/*
 * One entry per thing Cobalt does (docs/oauth-scopes.md). Add a call that needs
 * a new one here, in that file and in the hosted client metadata together.
 * Tried against the reference PDS running locally, not bsky.social:
 * tools/oauth-scope-check.
 */
#define APPVIEW "&aud=did:web:api.bsky.app%23bsky_appview"
#define CHAT "&aud=did:web:api.bsky.chat%23bsky_chat"

static const char SCOPE[] =
   "atproto"
   " blob:image/*"
   /* Records Cobalt writes in the user's own repository. */
   " repo:app.bsky.actor.profile"
   " repo:app.bsky.feed.like"
   " repo:app.bsky.feed.post"
   " repo:app.bsky.feed.repost"
   " repo:app.bsky.feed.threadgate"
   " repo:app.bsky.graph.block"
   " repo:app.bsky.graph.follow"
   " repo:app.bsky.graph.list"
   " repo:app.bsky.graph.listitem"
   /* Calls the PDS forwards to the AppView. */
   " rpc?lxm=app.bsky.actor.getPreferences"
   "&lxm=app.bsky.actor.getProfile"
   "&lxm=app.bsky.actor.putPreferences"
   "&lxm=app.bsky.actor.searchActors"
   "&lxm=app.bsky.bookmark.createBookmark"
   "&lxm=app.bsky.bookmark.deleteBookmark"
   "&lxm=app.bsky.bookmark.getBookmarks"
   "&lxm=app.bsky.feed.getActorLikes"
   "&lxm=app.bsky.feed.getAuthorFeed"
   "&lxm=app.bsky.feed.getFeed"
   "&lxm=app.bsky.feed.getFeedGenerator"
   "&lxm=app.bsky.feed.getFeedGenerators"
   /* Cobalt never calls this: the PDS wants it beside getFeed, which it
    * serves by asking the feed generator for the skeleton. */
   "&lxm=app.bsky.feed.getFeedSkeleton"
   "&lxm=app.bsky.feed.getLikes"
   "&lxm=app.bsky.feed.getPostThread"
   "&lxm=app.bsky.feed.getPosts"
   "&lxm=app.bsky.feed.getRepostedBy"
   "&lxm=app.bsky.feed.getTimeline"
   "&lxm=app.bsky.feed.searchPosts"
   "&lxm=app.bsky.graph.getBlocks"
   "&lxm=app.bsky.graph.getFollowers"
   "&lxm=app.bsky.graph.getFollows"
   "&lxm=app.bsky.graph.getList"
   "&lxm=app.bsky.graph.getLists"
   "&lxm=app.bsky.graph.getMutes"
   "&lxm=app.bsky.graph.getStarterPack"
   "&lxm=app.bsky.graph.muteActor"
   "&lxm=app.bsky.graph.muteThread"
   "&lxm=app.bsky.graph.unmuteActor"
   "&lxm=app.bsky.graph.unmuteThread"
   "&lxm=app.bsky.labeler.getServices"
   "&lxm=app.bsky.notification.listNotifications"
   "&lxm=app.bsky.notification.updateSeen"
   "&lxm=app.bsky.unspecced.getSuggestedFeeds" APPVIEW
   /* Direct messages and group chats. */
   " rpc?lxm=chat.bsky.convo.acceptConvo"
   "&lxm=chat.bsky.convo.getConvo"
   "&lxm=chat.bsky.convo.getConvoForMembers"
   "&lxm=chat.bsky.convo.getConvoMembers"
   "&lxm=chat.bsky.convo.getMessages"
   "&lxm=chat.bsky.convo.leaveConvo"
   "&lxm=chat.bsky.convo.listConvoRequests"
   "&lxm=chat.bsky.convo.listConvos"
   "&lxm=chat.bsky.convo.sendMessage"
   "&lxm=chat.bsky.group.addMembers"
   "&lxm=chat.bsky.group.approveJoinRequest"
   "&lxm=chat.bsky.group.createGroup"
   "&lxm=chat.bsky.group.createJoinLink"
   "&lxm=chat.bsky.group.disableJoinLink"
   "&lxm=chat.bsky.group.editGroup"
   "&lxm=chat.bsky.group.enableJoinLink"
   "&lxm=chat.bsky.group.listJoinRequests"
   "&lxm=chat.bsky.group.rejectJoinRequest"
   "&lxm=chat.bsky.group.removeMembers" CHAT
   /* A report goes to whichever labeler the account sends it to. */
   " rpc:com.atproto.moderation.createReport?aud=*";

const char *
cobalt_oauth_scope(void)
{
   return SCOPE;
}
