# Using Cobalt

This is what each screen does and which buttons do it, written from the code (`src/app/*.c`), not from memory. The screenshots are rendered on a PC by the host snapshot renderer from fixture data (an invented account), not captured on a Wii U, and they show the TV layout.

With both screens on, they divide the work. The TV shows the screen in full — every line of a post, its pictures, its quoted post — and the GamePad is the remote: the same items as a short touch list, one line of text each, with the actions on its footer and the keyboards on the pad. While you are typing, the TV shows the draft, not a second copy of the keys. Choosing Off-TV Play gives the GamePad the whole interface on its own, pictures and all; nothing is trimmed there.

![The GamePad as a remote](screenshots/gamepad-home.png)

The rest of the screenshots here are the TV's layout, since that is the one with the words in it; the GamePad's is the compact list above.

I have not walked through all of this on my console since I wrote it down, so if a button here does something else on yours, [open an issue](https://github.com/ewanc26/cobalt/issues).

## Buttons

| Button | Does |
|---|---|
| D-pad, either stick | Move. Up and Down go through lists; Left and Right are used for actions on a post (below). |
| A | Open or choose the highlighted thing. |
| B | Back. On the keyboard screens B types a backspace instead; leave with the keyboard's Cancel key. |
| X | A second action: new post on the timeline, quote on a thread, followers on a profile. |
| Y | The "More" menu for the highlighted post, notification or profile row. |
| L, R | On the TV, scroll the text of the selected post in the right-hand column when it is longer than the column (timeline and thread). The list does not move. Nothing on the GamePad. |
| + | Refresh, or on a profile, the next tab. |
| GamePad touch | Tap what you would press. Rows, the Back pill in the corner and the footer prompts are all tappable. Drag a finger up or down a list to scroll it; a drag never also counts as a tap. |

HOME never reaches Cobalt: Aroma keeps it. Leave with Quit on the home screen.

The footer names the buttons that work on the current screen. A prompt that names one button (for example "A: thread") is a button you can tap on the GamePad; one that names a range ("Up/Down: choose") is only a hint.

## Home

![Home](screenshots/home-signedin.png)

Timeline, Bookmarks, Drafts, New post, Search, Feeds, Lists, Notifications, Messages, Queued posts, Account (or Sign in), Diagnostics, TV display, Settings, Credits and Quit. Timeline, Bookmarks, New post, Search, Feeds, Lists, Notifications and Messages need you signed in; Drafts, Queued posts and the rest do not.

TV display switches between TV plus GamePad and Off-TV Play, where the TV goes idle and everything happens on the GamePad.

## Signing in

Account, then Sign in. There are two ways:

- **App password** (legacy, still supported). Fill in the server (`https://bsky.social` unless your account lives elsewhere), your handle and an [app password](https://bsky.app/settings/app-passwords), then choose Sign in. Not your account password.
- **OAuth, through a node.** Put the URL of a Wolfram OAuth node in the server field, your handle in the next, leave the app password empty. Cobalt shows a QR code, the link and a code; scan it or open the link on a phone or computer, sign in there, and Cobalt carries on by itself. The waiting screen is on both the TV and the GamePad. Press B (or tap Cancel) to stop waiting.

A third way, OAuth on the console itself, is not working yet and no button for it is shown ([#335](https://github.com/ewanc26/cobalt/issues/335)).

Your sign-in is kept on the SD card. Anyone with the card can use it, so if you lose the card, revoke the app password or remove the connected app in your account settings.

Each Wii U user signs in separately, and has their own settings, drafts and queued posts. The first user to start a version with this takes over the sign-in and settings an earlier version saved. If Cobalt cannot tell which user is playing, the Home menu says so and nothing personal is saved. If it cannot check who the earlier sign-in belongs to, it says so, leaves it unused and asks you to sign in again; the README says how to recover it.

The first time Cobalt runs without a seed file it asks you to scribble on the GamePad before anything else; see the README.

## Timeline

![Timeline](screenshots/timeline.png)

| Button | Does |
|---|---|
| Up, Down | Previous and next post. Reaching the bottom loads more. |
| A | Open the thread. On a post behind a content-label cover, A shows it first; press A again to open it. |
| Left | Like (again to undo). |
| Right | Repost (again to undo). |
| X | New post. |
| Y | The More menu. |
| + | Refresh. |
| L, R | On the TV, scroll the selected post's text when it is longer than the right-hand column. The footer shows "L/R: scroll text" while it is. |
| B | Back to home. |

![The More menu](screenshots/more-menu.png)

The More menu lists, for the highlighted post: the author's profile, View image, every link, mention and hashtag in the text (a link only shows its address, since Cobalt cannot open a browser), Bookmark or Remove bookmark, New post, Refresh, Liked by and Reposted by.

A post can carry up to four pictures, a gallery row (the first four of a larger gallery), a link-card preview naming its publication or host, or a video's poster with its length and a note that it cannot play.

![A gallery post](screenshots/timeline-gallery.png)

![A link card naming its publication and reading time](screenshots/timeline-external.png)

When a link points at an Atmosphere record, Cobalt asks the AppView for the richer card and keeps the answer for the session: an article names its publication and reading time, a gallery shows up to four pictures, and a livestream says whether it is live or has ended. A link without such a record stays the plain card above.

![A hydrated article card](screenshots/timeline-hydrated-article.png)

![A hydrated gallery card](screenshots/timeline-hydrated-gallery.png)

![A hydrated livestream card](screenshots/timeline-hydrated-livestream.png)

**Live updates.** While Cobalt is open and you are signed in, new posts from the accounts you follow are noticed as they are posted. On the Home timeline, when you are at the top of the list, it refreshes itself a few seconds after the first one arrives, at most about once a minute. If you are further down, a pill at the top right says how many new posts there are; press + to show them. Live updates reads the first 100 accounts you follow, and it uses Bluesky's own Jetstream service, so it stops if that service is unreachable (the timeline then refreshes only when you ask). Turn it off in Settings; it stops as soon as Cobalt goes to the background.

## Thread

![Thread](screenshots/thread.png)

Shows the conversation around a post. Like and repost work as on the timeline. A on the post you opened is Reply; A on any other post opens the conversation from that post. X quotes, + replies, Y opens the More menu, which here also has Quote post and, on your own posts, Delete post (it asks first).

On the TV the conversation is a column on the left, and the post you have selected is shown on the right. When its text is longer than the column it ends with a "More below" line, and L and R scroll the text, one line at a time, without moving the selection. A scrollbar shows where you are. Moving to another post starts its text at the top. The GamePad keeps the full-width view.

## Bookmarks

![Bookmarks](screenshots/bookmarks.png)

Bookmarks is the account's private saved-post list, kept apart from the timeline: opening it does not replace Home, and Back returns to wherever it was opened from. A opens the selected post's thread. Up and Down move, + refreshes, and reaching the bottom loads the next page. The list is in the order the service returns and a post deleted since it was saved is left out.

Use **Bookmark** or **Remove bookmark** in a post's More menu to change the list. Only the service's answer changes the menu: a failed save or removal leaves the last confirmed state and says why on the status line. The protocol has no public view of a bookmark, so the list is never shown to anyone but the signed-in account.

## Drafts

![Drafts](screenshots/drafts.png)

Drafts are compositions you stopped writing but did not post. In the confirmation list for a new post, reply or quote, choose **Save draft**. Nothing is sent or queued: the text waits in its own list until you return. Open **Drafts** on the home menu, then A to continue the selected one, X twice to delete it, or Up and Down to choose. Back returns without changing anything.

The list is kept on the SD card, so drafts survive closing the app. A resumed draft is put back into the composer with its reply or quote context intact, and saving or posting it replaces that copy rather than making another. Images and multi-post threads cannot be saved as drafts yet: Cobalt says so and keeps you in the composer rather than saving part of one.

## Queued posts

On a new post, choose **Save for later** in the confirm list to keep the text on the console instead of posting it. Queued posts are kept on the SD card, so they survive closing the app. Open **Queued posts** from the home menu to send or discard them. A send is only ever started by you: A sends the selected post, X discards it, and Up and Down choose. If a send fails, the post stays in the queue with the reason shown. If the app closes while a post is sending, that post may show up in the queue again, so check before sending it twice.

## Writing a post

![New post](screenshots/compose.png)

You type on Cobalt's own keyboard on the GamePad: move with the D-pad or tap the keys. The TV shows the draft at reading size while you type. **Ret** starts a new line, and a post keeps the breaks you type — the cards on the timeline and in a thread show them too.

![Typing on the GamePad](screenshots/gamepad-compose.png)

Posting asks before it sends, and B from that screen goes back to editing rather than throwing the text away. A new post (not a reply) also lets you choose who can reply: everyone, people you follow and mention, or nobody. You can attach one picture from the SD card to a new post or quote and type its description. The picker lists the images in Cobalt's own folder (`sd:/wiiu/apps/cobalt/images`) and the console's camera folder (`sd:/DCIM`, with photos one folder down), and each row says which one it came from.

## Notifications

![Notifications](screenshots/notifications.png)

Replies, mentions, quotes, likes, reposts and follows. A opens the post or the follower's profile. Y opens the More menu: the account's profile, the post, and refresh. + also refreshes.

## Messages

Messages lists your conversations with the last message and any unread count. A opens one. X starts a new conversation with a handle or DID you type.

Opening a conversation shows its messages as bubbles: yours on the right, the other person's on the left. Up and Down move back through the messages held. A writes a reply and Y sends it; a reply that fails to send stays as the draft. In a group, X opens the group's join requests: A approves the highlighted one and X rejects it, and B returns to the conversation. Only a group's owner can list them, and nothing is approved or rejected until you press a button on a row.

Y lists message requests, from people you have not talked with yet. A accepts the highlighted request: it moves to your conversations and opens. X declines it: it leaves the list. Nothing is sent on entering the list, and a request is accepted or declined only by its own press. B goes back to the conversations. A request cannot be pressed again until the one in progress has finished.

## Profiles

![Profile](screenshots/profile.png)

A on a name or avatar opens a profile. On the header row: A follows or unfollows, Left mutes, Right blocks (none of these on your own profile). Y opens the More menu on any row. It lists followers, following and the next tab (posts, replies, media and, on your own profile, likes) and, on a post, the same entries as on the timeline. Posts work like the timeline.

On someone else's post, More also offers Report post; on their profile menu it offers Report account. Choose one of the reason types, then Send report. Nothing is sent by choosing a reason alone: the confirmation names the action, Cancel or B closes it without sending, and the notice saying the report was sent appears only when the service has confirmed it. The entry is absent on your own post and account.

## Search, feeds and lists

![Feeds](screenshots/feeds.png)

Search finds accounts and posts (switch with Y). Feeds lists the custom feeds your account has saved. Lists shows your curated lists and their members. In all of them A opens the thing and B goes back.

A starter-pack link in a post's More menu opens the pack instead of the link page. The pack screen names its creator and lists the suggested accounts and included feeds; A opens the selected profile or feed, and B returns to where you opened the pack. Creating a pack is not offered.

## Account

Muted accounts and Blocked accounts (A on one undoes it), Content labels, the post language setting and Sign out, which wipes the saved session from the SD card.

A labelled profile's avatar is covered by a lettered placeholder, and the counts line names the reason. Content labels sets the adult-content switch and what each label does: Hide, Warn or Show. A changes the value, and the screen shows the value Bluesky now holds. While adult content is off, the adult labels read as hidden and cannot be changed.

## Settings

![Settings](screenshots/settings.png)

Theme switches between Light, the Wii U menu's grey-white look, and Dark. Text scale sets post text to 100%, 115% (the default) or 130% without changing labels or buttons. High contrast uses a black ground, white text and brighter accents, and takes precedence over the theme. Live updates (On by default) controls whether new posts from the accounts you follow are picked up while Cobalt is open; see the Timeline section. Reset to defaults puts Light, 115%, contrast off and live updates on.

Up and Down choose a row; A or a tap changes it. Every change applies immediately on both screens and is saved to the SD card, so it survives closing Cobalt. B goes back to the home menu. A failed save is reported under the rows and the setting still changes for this run.

## Credits

![Credits](screenshots/credits.png)

Credits lists the repositories behind the stack: Cobalt, Indigo, the Wolfram SDK both console clients use, Platinum, and Channel Blue. Each address is printed in full instead of being a button, because a console cannot open a browser; read it here and type it on a machine that can. B or the Back pill returns to the home menu.

## Updates

Cobalt does not update itself, and there is no Updates screen. New versions come from the Homebrew App Store, which offers one when its package `version` moves on, or from a release `.wuhb` you copy over the old one yourself. Nothing is downloaded from inside Cobalt; see the README.

## Diagnostics

Paths, which of Cobalt's per-user folders is in use, network state, the trust store, the Wolfram SDK, the session, how many avatars and thumbnails have loaded, and memory use, one per row. Anything that would stop Cobalt working is shown in red. It is the first place to look when something does not work.

The Heap row is in MiB: memory in use, memory free, the size of a single allocation that is certain to fit, and the most seen in use. It updates once a second. If an allocation has failed, another row says how many times and what for; a picture or piece of text SDL could not create is counted too, whatever the reason, and the log gives SDL's error. The same figures go to `cobalt.log` at start-up, once a minute, at shutdown and after a failure.
