# Changelog

All notable changes to Cobalt. Versions follow [Semantic Versioning](https://semver.org/)
(pre-1.0: minor bumps for features, patch bumps for fixes and polish).
`tools/release.sh` reads the section for a version out of this file to build
the GitHub release notes, so keep the `## [x.y.z] - date` headings exact.

## [Unreleased]

### Added

- While a sign-in through an OAuth node waits for you, the TV and GamePad show a QR code to scan along with the link and code, and B (or Cancel) stops waiting. ([#335](https://github.com/ewanc26/cobalt/issues/335))

- Groundwork for OAuth on the console itself: the handle-only flow, the waiting screen with typed-code fallback, storage for its session, revocation on sign-out and the scope list. It does not work yet and is not offered: no build includes the protocol code. ([#335](https://github.com/ewanc26/cobalt/issues/335))

- Console OAuth, which is not offered yet, now has its client metadata document in `docs/`, ready to be hosted. ([#337](https://github.com/ewanc26/cobalt/issues/337))

- Each Wii U user now has their own sign-in, settings, drafts, queued posts and post language. The first user to start this version takes over what was saved before. If Cobalt cannot tell which user is playing, it says so and saves nothing personal. If it cannot check who the earlier files belong to, it leaves them unused and asks for a fresh sign-in; a failed sign-in never removes the older sign-in, and signing out removes it only for its owner. If an earlier sign-in or its key has been rewritten since it was claimed, it is neither used nor erased, and the files saved beside it are left where they are. The entropy seed is still shared by the console. ([#334](https://github.com/ewanc26/cobalt/pull/334))

- Diagnostics shows memory use: in use, free and the largest block certain to fit, and any failed allocations with what they were for. The same figures go to the log at start-up, once a minute, at shutdown and after a failure. ([#334](https://github.com/ewanc26/cobalt/pull/334))

### Fixed

- A server error or request timeout while Cobalt starts up no longer deletes your saved sign-in, so you do not have to type your app password again. ([wolfram#466](https://github.com/ewanc26/wolfram/pull/466))
- A muted word set to skip accounts you follow now leaves their posts in your feeds. ([#379](https://github.com/ewanc26/cobalt/issues/379))
- The Wolfram pin moves from v0.57.0 to v0.62.0. Handle and identity lookups no longer carry your access token. ([#379](https://github.com/ewanc26/cobalt/issues/379))

- The log no longer warns that image loaders failed to start when a cache only asked for one, and the memory report shows the total in Cemu as well. ([#388](https://github.com/ewanc26/cobalt/pull/388))
- If the SD card stops part way through reading a saved sign-in back while it is being copied into place, the part copy no longer counts as a good one: the complete temporary file is kept and still loads, instead of being removed. ([#352](https://github.com/ewanc26/cobalt/issues/352))

- `make bundle` now refuses a `dist/wiiu/apps/cobalt/entropy.bin` that is not 64 bytes and says to delete it. It also puts the `.wuhb` in `dist/` only once a good seed is there. ([#382](https://github.com/ewanc26/cobalt/pull/382))

- A failed `openssl rand` during `make bundle` no longer leaves an empty or partial `entropy.bin` that later runs keep. One already left behind is not replaced: `make bundle` now says to delete it (see above); then bundle again and copy the new one over the copy on your SD card. ([#380](https://github.com/ewanc26/cobalt/issues/380))

- A failed or refused `make bundle` no longer leaves the earlier `dist/wiiu/apps/cobalt.wuhb` in place; it is moved to `build/`. An interrupted certificate fetch no longer leaves temporary files in the top of the repository (any already there can be deleted by hand). ([#378](https://github.com/ewanc26/cobalt/pull/378))

- `make bundle` now refuses to package without a usable certificate bundle, instead of producing an app that cannot connect. A plain `make` still builds offline, with a warning. ([#377](https://github.com/ewanc26/cobalt/pull/377))
- A refreshed certificate bundle is now repacked into the `.wuhb`, and a killed fetch no longer leaves temporary files where they would be packaged. ([#377](https://github.com/ewanc26/cobalt/pull/377))
- `make cacert` no longer deletes the certificate bundle before fetching a new one. A failed or refused fetch now stops with an error and keeps the old bundle. ([#376](https://github.com/ewanc26/cobalt/pull/376))
- Building from this machine's own certificate store (`COBALT_CACERT_SOURCE=system`) works again: the store is kept whole instead of being trimmed to nothing. ([#376](https://github.com/ewanc26/cobalt/pull/376))
- If the SD card cannot say on a first start whether earlier files were already taken over, they are now held rather than left for another user to claim, provided the card accepts the mark that records it. ([#368](https://github.com/ewanc26/cobalt/pull/368))

- If Cobalt cannot record who takes over earlier drafts, queued posts or settings, they are now held rather than left for another user to claim, provided the SD card accepts the mark that records it. ([#367](https://github.com/ewanc26/cobalt/pull/367))

- A changed older file is no longer moved in when the SD card will not say whether you already have your own. ([#366](https://github.com/ewanc26/cobalt/pull/366))

- Earlier drafts, queued posts, settings and post language written since the take-over was recorded are now left on the card instead of moving to you. ([#365](https://github.com/ewanc26/cobalt/pull/365))

- Diagnostics now shows `older files held` when earlier drafts, a queue or settings are being held back and no held sign-in is reported. ([#364](https://github.com/ewanc26/cobalt/pull/364))

- A saved sign-in sealed under an all-zero key, which could be read without any key, is now sealed again under a new one. ([#362](https://github.com/ewanc26/cobalt/pull/362))

- Sealing that sign-in again now stops if the card reports that writing the new key or copy failed. The sign-in still loads. ([#363](https://github.com/ewanc26/cobalt/pull/363))

- Taking over an older sign-in no longer lets an all-zero `device.key`, left by a cut-short erase, push your own key aside. ([#361](https://github.com/ewanc26/cobalt/pull/361))

- A key file left as all zeros by an interrupted erase is replaced before a sign-in is saved. ([#360](https://github.com/ewanc26/cobalt/pull/360))

- A half-erased earlier sign-in is no longer moved into your folder or reported as held. ([#356](https://github.com/ewanc26/cobalt/pull/356))

- A saved session that cannot be read is now kept on the card, with its key, instead of being erased or written over. Signing out erases one still in your folder but not kept copies, and says they are there unless it has another warning to give. ([#355](https://github.com/ewanc26/cobalt/pull/355))

- A failed sign-in or a sign-out no longer erases the key that an earlier sign-in still waiting on the card needs. ([#354](https://github.com/ewanc26/cobalt/pull/354))

- Signing out now warns that an older sign-in may come back when the SD card cannot say whether it had changed and it could not be marked. ([#350](https://github.com/ewanc26/cobalt/pull/350))

- The permission list for console OAuth, which is not offered yet, left out what a PDS needs to serve a custom feed. ([#338](https://github.com/ewanc26/cobalt/issues/338))

- On the GamePad the sign-in form ran off the bottom of the screen, hiding the Sign in button's lower half and every error message. ([#340](https://github.com/ewanc26/cobalt/pull/340))

- Signing out also removes a temporary session file left by an interrupted save, and an interrupted save is now finished on the next start instead of losing the sign-in. ([#340](https://github.com/ewanc26/cobalt/pull/340))

### Changed

- Signing in through an OAuth node stops with "Could not set up the OAuth-node client." if its connection cannot be set up. ([#389](https://github.com/ewanc26/cobalt/pull/389))

- If Cobalt cannot finish setting up its entropy seed on the SD card, it stays offline and says so. ([#385](https://github.com/ewanc26/cobalt/pull/385))

- The entropy seed on the SD card is now combined with the console's clock before it is used, and `make bundle` writes a new seed each time it runs. ([#384](https://github.com/ewanc26/cobalt/pull/384))

- Fetching the certificate bundle now names any wanted root that is no longer in Mozilla's set, instead of leaving it out silently, and refuses a source holding fewer than 50 certificates. The README says what TLS Cobalt uses, and that it has no post-quantum key exchange. ([#332](https://github.com/ewanc26/cobalt/issues/332))
- The Wolfram pin moves from v0.50.1 to v0.57.0, the newest Wolfram release, in CI, the release check and the flow check. ([#327](https://github.com/ewanc26/cobalt/issues/327))

- Diagnostics lists each item with its label in a column of its own, and only the part that is wrong turns red. ([#326](https://github.com/ewanc26/cobalt/pull/326))

## [0.23.0] - 2026-11-29

### Added

- Live updates. While Cobalt is open and you are signed in, new posts from the accounts you follow are picked up as they are posted. On the Home timeline, at the top of the list, it refreshes by itself a few seconds after the first one arrives, at most about once a minute. Further down, a pill at the top right says how many new posts there are; press + to show them. It reads the first 100 accounts you follow, through Bluesky's Jetstream service, and stops when Cobalt goes to the background. Turn it off under Settings, Live updates. ([#299](https://github.com/ewanc26/cobalt/issues/299))

## [0.22.1] - 2026-11-28

### Fixed

- The content-label state is now read and rebuilt under the session lock. Opening the Content labels screen while the worker refreshed the labels could read the context while it was being freed and rebuilt, which could crash. ([#275](https://github.com/ewanc26/cobalt/issues/275))

## [0.22.0] - 2026-11-28

### Added

- A profile's avatar is covered when a label on the account asks for it, for example graphic media from a labeler you subscribe to. The image is not downloaded; the lettered placeholder is drawn, and the counts line says "Avatar hidden: <reason>". Cobalt does not draw profile banners, so banners are not covered. ([#275](https://github.com/ewanc26/cobalt/issues/275))

## [0.21.0] - 2026-11-28

### Added

- Content-label settings. Account now has a Content labels screen with the adult-content switch and each label's visibility (hide, warn or show). Changes are written to your Bluesky preferences, one preference at a time, and the screen shows what the server now holds, so a refused change leaves the previous setting in place. Adult labels are read as hidden while adult content is off, and the screen says so. ([#275](https://github.com/ewanc26/cobalt/issues/275))

## [0.20.1] - 2026-11-28

### Fixed

- Saving, pinning or removing a feed can no longer erase your Bluesky preferences. If Cobalt could not read your current preferences first (a dropped connection, a server error), it wrote back a list holding only the feed change, which replaced every other preference the account had saved: muted words, saved and pinned feeds, label and adult-content choices. It now refuses and says nothing was changed. A newly saved feed also carries the `id` every saved feed must have; Cobalt's were missing it, so other clients could reject or mishandle them. ([#312](https://github.com/ewanc26/cobalt/pull/312))

## [0.20.0] - 2026-11-27

### Added

- Labelers' own labels now work. Once your preferences load, Cobalt fetches the label definitions each of your labelers publishes, including Bluesky's, so their custom labels cover or hide posts as each labeler intends. A cover names the label as the labeler does (in English where it offers it), for example "Spoilers". Those labels were previously listed as unsupported. ([#275](https://github.com/ewanc26/cobalt/issues/275))

## [0.19.0] - 2026-11-27

### Added

- Labels from the labelers you subscribe to now reach Cobalt. Every request names Bluesky's moderation labeler and, once your preferences load, your own subscriptions (up to 20), in the `atproto-accept-labelers` header. Before, the AppView attached only its defaults. Labels whose definitions Cobalt has not loaded yet are named on the post as unsupported rather than ignored. ([#275](https://github.com/ewanc26/cobalt/issues/275))

## [0.18.1] - 2026-11-27

### Fixed

- Posts from accounts that ask to be hidden from logged-out viewers are no longer hidden from you. 0.18.0 never told Wolfram's moderation engine who was signed in, so it treated everyone as logged out: those accounts' posts were dropped from Home and shown as "Signed-in users only" everywhere else. Your own self-labelled posts are now recognised as yours, as in the official client. Signing out also resets the label preferences, so the next account starts from the safe default. ([#275](https://github.com/ewanc26/cobalt/issues/275))

## [0.18.0] - 2026-11-27

### Added

- Posts with content labels are no longer shown as if they had none. Wolfram's moderation engine now decides each post from its own labels and its author's, using the account's adult-content setting, subscribed labelers and per-label choices, with Bluesky's moderation labeler always counted. A post the account hides is dropped from the timeline. A warned post is drawn as a cover naming the reason ("Content warning", "Graphic media"); A lifts it, and A again opens the thread. Covers for adult content with adult content off, and for a moderator's hide, cannot be lifted. Labels Cobalt has no definition for are named on the card instead of being ignored. There is no settings screen for labels yet, and third-party labelers' own definitions are not loaded. ([#275](https://github.com/ewanc26/cobalt/issues/275))

## [0.17.0] - 2026-11-25

### Fixed

- Group conversations in Messages now carry the group's own name in the inbox, instead of every group showing as "Group": the name a group convo always sends (`chat.bsky.convo.defs#groupConvo`) was parsed by Wolfram but dropped by the inbox, so groups could not be told apart and opened under a placeholder title. A group thread no longer draws the entries that are not messages anyone sent — a group's system messages (a member joined, the group was renamed) and deleted messages arrived with no text and rendered as empty bubbles throughout the conversation. ([#301](https://github.com/ewanc26/cobalt/issues/301))

### Added

- The Feeds screen now manages feeds, not just opens them: X opens Discover feeds, a list of suggested generators where A inspects one, and Y on a saved feed opens its detail. The detail screen shows the generator's avatar, description and like count, and offers A to open the feed, Y to save, R to pin/unpin and X twice to remove; saved feeds are starred in the picker. Feed mutations refresh both saved-feeds lists, and the v2 read parses the raw preferences so pinned flags and unknown preference types survive. Host e2e covers discovery, detail, the saved-feeds list and save/pin/remove round-trips including failures; snapshots cover the picker, discovery and detail screens on both displays. ([#273](https://github.com/ewanc26/cobalt/issues/273))

## [0.16.0] - 2026-11-11

### Added

- Feed discovery and management: suggested feed generators, the saved-feeds list with names, and save/remove/pin writes through putPreferences (reads go through Wolfram's `wf_agent_get_saved_feeds`). ([#273](https://github.com/ewanc26/cobalt/issues/273))

## [0.15.0] - 2026-11-07

### Added

- Lists can now be created and edited from the Lists screen. X starts a new list, Y edits the selected one, and the inline editor changes the name, description and purpose (Curation or Moderation); a name is required and the rest may be cleared. List writes use Wolfram's `wf_agent_graph_create_list`, `wf_agent_graph_update_list` and `wf_agent_get_record_typed`, replacing the full record so `createdAt` and unknown fields survive. On a list's member screen, Y adds an account by handle or DID and X twice removes the selected member, with a clear working/failure line and a refetch only after success. Browsing and paging are unchanged. Host tests cover purpose mapping and editor validation, and snapshots cover the editor, list, member and add-member screens on both displays. ([#272](https://github.com/ewanc26/cobalt/issues/272))

- Starter packs can be opened from a recognized pack link in a post's More menu. The pack screen shows its name, creator, description and counts, lists the suggested accounts and included feeds in one bounded list, pages the members from the pack's underlying list, and opens a profile or feed from its row; B returns to the screen the pack was opened from, and a failed member page leaves the pack header and a retryable message. Read/use only: creating or sharing a pack remains deferred. Host tests cover link normalization and row bounds, and snapshots cover both displays. ([#271](https://github.com/ewanc26/cobalt/issues/271))

- Posts and accounts can be reported from More. A report chooses its target (the post's AT-URI and CID, or the account's DID), one of the standard reason types, and then asks again on a Send report/Cancel confirmation; B or Cancel sends nothing, and the success notice appears only after Wolfram confirms `com.atproto.moderation.createReport`. The action is hidden on your own post and your own account, and a request already in flight refuses a second one. Host tests cover the target/reason mapping and malformed or unknown values, and snapshots cover the menu, reason picker and confirmation on both screens. ([#269](https://github.com/ewanc26/cobalt/issues/269))

- Compositions can be saved as drafts instead of being posted or queued. Save draft in the confirmation list keeps the text, reply gate and reply/quote context in a separate versioned `drafts.dat`; the new Drafts entry on the home menu lists up to eight, A resumes one, and X twice deletes it. Drafts survive restart, a resumed draft is replaced rather than duplicated when saved or posted, and an image or multi-post thread is refused with a message rather than partly saved. The file is written atomically and a truncated or incompatible one is set aside. Host tests cover the codec, the list and the compose conversions; snapshots cover the list and a resumed draft. ([#276](https://github.com/ewanc26/cobalt/issues/276))

- Posts can be bookmarked from their More menu, which names the current state (Bookmark or Remove bookmark). Bookmarks are private to the account and have their own paged screen, reached from the Home menu; opening one opens its thread, and the Home timeline is left as it was. The calls are Wolfram's `wf_agent_create_bookmark`, `wf_agent_delete_bookmark` and `wf_agent_get_bookmarks_typed`, with `wf_agent_get_posts_typed` for the views; the page keeps the service's bookmark order and skips a post that has since been deleted. A failed toggle leaves the last confirmed state in place. Host tests cover the state, page order and cursor; snapshots cover the list and its menu on both screens. ([#267](https://github.com/ewanc26/cobalt/issues/267))

- Your own profile can be edited from its More menu. The editor starts with the current display name and bio, checks both against the service's byte limits before anything is sent, and only replaces the profile on screen once Wolfram reports the update succeeded. A failed write keeps the editor and its text open so it can be retried. Text fields only: avatar and banner uploads are follow-up work. Host tests cover the limits, empty fields and the editor's state, and snapshot cases cover the editor on both screens. ([#270](https://github.com/ewanc26/cobalt/issues/270))

- A thread can be muted or unmuted from its More menu. The entry names the conversation's root rather than the reply the cursor is on and calls `app.bsky.graph.muteThread`/`unmuteThread` through Wolfram, reporting the result on the status line; a failure leaves the open thread and its selection untouched. The protocol has no read for muted threads, so the menu reflects the roots this run muted and sign-out clears that record rather than claiming to know the account's full list. Snapshots cover the menu entry and host tests cover the root choice and the refused arguments. ([#274](https://github.com/ewanc26/cobalt/issues/274))

- Groups are in. R on Messages starts one: a name, then a comma-separated list of handles or DIDs, which Wolfram resolves, de-duplicates and checks. R on a group conversation opens its settings, where A renames it, Y adds members, X removes the selected one and R creates or enables/disables its join link, shown as `https://bsky.app/chat/<code>`. The inbox recognises a group from the conversation's `kind` rather than its member count, and the group's details are read through Wolfram's typed `getConvo`/`getConvoMembers`. ([#107](https://github.com/ewanc26/cobalt/issues/107))
- A Credits screen, reached from the home menu, lists the repositories behind the stack: Cobalt, Indigo, Wolfram, Platinum and Channel Blue. Each `https://github.com/ewanc26/...` address is printed in full and the screen is passive, because the console cannot open a browser; B or the Back pill leaves it. The home menu gained a fourteenth entry.
- A link whose external view carries `associatedRefs` is hydrated through the public AppView into the card its record describes: an article with its publication and reading time, a gallery with up to four pictures, or a livestream marked live or ended. The request runs once, only when the card is first drawn, and is cached for the session; a link without a usable record, or a failed request, keeps the plain card. ([#102](https://github.com/ewanc26/cobalt/issues/102))

### Changed

- The host frame benchmark has a layout-only mode (`tests/bench_main ... --layout`): it still walks every layout, text-measurement and wrapping path but issues no SDL draw calls, so a scenario reports app-side microseconds instead of milliseconds that include the host's software blitter. In the measured run the steady timeline spends about 24 µs on layout against 1.5 ms for a drawn frame, and scrolling rises to about 120 µs as rows re-measure; normal mode and its output are unchanged. Host instrumentation only, with no Wii U timing implied. ([#289](https://github.com/ewanc26/cobalt/pull/289))

- Text measurements are cached until the post scale changes, so an idle screen no longer calls `TTF_SizeUTF8` for the same labels, names and counters every frame. In the host frame benchmark the steady timeline falls from 121 measurements and 109 µs per frame to none; scrolling re-measures only the rows it reveals. Host-tested; the Wii U was not re-checked. ([#289](https://github.com/ewanc26/cobalt/pull/289))

- Wolfram is pinned to v0.44.2. The host and console CI jobs check out the same tag, so development, emulator and release builds use one Wolfram version. ([#289](https://github.com/ewanc26/cobalt/pull/289))

- Every screen outside Home now names itself in the title band instead of leading with the Cobalt wordmark and version. Settings, Account, Feeds, Credits, Diagnostics, Set up and Edit profile use the same page-title header as Notifications, Messages and Profiles, with a short note for context (what Settings controls, how many feeds are saved, the account handle); the version stays in Diagnostics' build line. On both screens the page's own name is now the largest line in the band. ([#289](https://github.com/ewanc26/cobalt/pull/289))

- Home uses one four-column grid on both screens instead of a four-column TV grid and a two-column GamePad list. Every entry keeps the same position on either screen, Down and Up move a full row everywhere (the TV previously moved two entries), and the GamePad's tiles grow from 40 px strips to 64 px finger targets with the focused entry's hint beneath the grid. ([#289](https://github.com/ewanc26/cobalt/pull/289))

- Profiles show their tabs as a visible Posts / Replies / Media strip under the page title, plus Likes on your own profile. The active tab is marked with an accent underline as well as colour, the left and right shoulders cycle the strip, GamePad taps pick a tab directly, and the tab name is no longer repeated in the title note. The More menu keeps its tab command. On TV the header is now one horizontal band — avatar, then name, handle, bio and counts, with Follow at the right edge — instead of a 266 px stack that pushed every post off the screen. Snapshots cover the Posts, Replies and Media states on both displays. ([#289](https://github.com/ewanc26/cobalt/pull/289))

- Notifications group the way the official client groups them: adjacent likes or reposts about the same post, within 48 hours of each other, draw as one row ("Ewan Croft and 2 others liked your post") using the newest actor's avatar and the row's subject. The "N new" badge still counts notifications rather than rows, and follows, replies and different posts keep their own rows. Unit tests cover the window, subject and reason boundaries and repeated grouping. ([#289](https://github.com/ewanc26/cobalt/pull/289))

- Release tag checks call Wolfram's reusable release-check workflow, pinned to v0.44.1. Cobalt still reads `COBALT_VERSION` itself, but the tag/version/changelog, on-main and `CI gate` checks are now shared rather than a second implementation. ([wolfram#232](https://github.com/ewanc26/wolfram/pull/232))

- Wolfram is pinned to v0.43.2. The follower and following lists are populated again, because the typed calls now read the arrays the endpoints send, and its public headers compile under `-Wpedantic -Werror` on Clang 16 and older. ([wolfram#226](https://github.com/ewanc26/wolfram/pull/226))

### Fixed

- A name no longer runs underneath what is drawn beside it. Notification rows fit the actor to the room the age leaves; message, member and join-request rows fit the name to the room their handle, "Group" or "You" leaves; and the profile, graph, credits, popup, quote and repost labels are fitted to their card. A page title now shares its band with the note, fitted to what each leaves, and drops the note rather than run past the edge. Host tests, snapshots and the Wii U build pass; Cemu was not re-checked for this. ([#289](https://github.com/ewanc26/cobalt/pull/289))

- Dynamic names and labels stay inside their rows. Post and quote authors, search and list rows, starter-pack members, menu items, saved-feed addresses and sign-in values now use one measured single-line fitter, which cuts at a UTF-8 boundary and counts its ellipsis in the width. A long display name no longer runs under a post's age or leaves its tile. Host tests, snapshots and the Wii U build pass; Cemu did not leave its boot pattern, so this was not re-checked there. ([#289](https://github.com/ewanc26/cobalt/pull/289))


## [0.14.0] - 2026-10-28

### Added

- Gallery posts draw their first four pictures in the same row as an image post, and a link card names the publication and reading time when the external view supplies them (`source.title`/`readingTime`), falling back to the bare host otherwise. Both are read through Wolfram's embed-view parser, including the media half of a quote post; video posters and their duration are unchanged. ([#102](https://github.com/ewanc26/cobalt/issues/102))
- A Settings screen, reached from the home menu, with a Light/Dark theme switch, three post-text sizes (100%, 115% and 130%), a high-contrast palette and a Reset to defaults row. Theme and contrast apply immediately on both screens -- including the baked background gradient and header band, which are rebuilt when the palette changes -- and text scale reopens the post face and drops the renderer's text and wrap caches, so long posts re-wrap at the new size on the next frame. All three are saved in `settings.dat`, so they survive closing Cobalt; reset restores and saves the defaults in one action. The screen moved to `src/app/settings_view.c` rather than growing `app_home.c`. The audit behind it also fixed the surfaces that had been hard-coded white: control-prompt pills and popups now follow the theme, prompt key chips choose a readable ink over the accent, page titles use a header colour that stays white rather than the card surface (which turns dark), and the TV home grid shrinks its fourth row to fit the thirteenth entry. Host tests enforce WCAG AA contrast for the palette roles in all three modes, and snapshot cases cover high contrast on the popup, image viewer and chat screen. ([compare](https://github.com/ewanc26/cobalt/compare/v0.13.0...main))

## [0.13.0] - 2026-10-28

### Added

- A post's draft can hold line breaks. The keyboard a post is typed on now has a **Ret** key, which it did not before — the only way to start a new line was missing, so every draft came out as one paragraph. Ret is paid for out of the space bar rather than out of every key, so the rest of the grid is the size it was and a handle, password or search box (one-line fields) is unchanged. Cards, the compose box, the TV's draft panel and the confirm preview already broke on `\n`; only getting one into the buffer was missing. ([#256](https://github.com/ewanc26/cobalt/pull/256))
- A group conversation has its join requests. On the conversation, X opens the group's pending requests; A approves the highlighted one, which lets that person in, and X rejects it. B returns to the conversation. Only a group's owner can list them, nothing is approved or rejected until a button is pressed, and a failure is shown and not retried. ([#107](https://github.com/ewanc26/cobalt/issues/107))

### Changed

- The GamePad's control prompts — the footer pills and the Back pill in the corner — are fingertip sized: body type in a 44-pixel-tall pill, up from a 33-pixel caption, which was the smallest touch target left on the pad and the one the actions now live in. The TV keeps its caption pills, because nothing on a TV is touched. Content stops at a computed `cobalt_content_bottom()` rather than a literal 28 pixels from the bottom, so no screen's last row can end up under a taller pill, and the header band only takes half the prompts when a row of them fits there — with fingers, it does not, so they all sit along the bottom. ([#256](https://github.com/ewanc26/cobalt/pull/256))
- In split play the GamePad's profile header is the handle and the counts, with the posts under it, instead of a full card with the bio, the big avatar and the follow button: those are reading, the TV has them, and on a 480-line screen they cost the posts the room they need to be a list. Following is still on the footer with the rest of the actions, and mute or block now show beside the counts instead of on the status line the compact header does not have. ([#256](https://github.com/ewanc26/cobalt/pull/256))
- The GamePad's home screen says what the pad is doing — "Remote for the TV" or "Off-TV play" — rather than "Off-TV ready" while it is paired with the TV. ([#256](https://github.com/ewanc26/cobalt/pull/256))
- With both screens on, the TV and the GamePad now divide the work instead of showing the same picture twice. The TV keeps the full reading layout — every line of a post, its pictures and its quoted post — and the GamePad is the remote: the same items as a compact touch list, one line of text and no media each, with the actions on its footer. While a keyboard is up the TV shows the draft at reading size rather than a second copy of the keys, passwords still masked. Off-TV Play is unchanged and still gives the GamePad every line and every picture, because the split is a display mode and not a cut-down view: one role flag decides which of the two a surface is drawing, and `FULL` is the same screens with nothing trimmed. ([#256](https://github.com/ewanc26/cobalt/pull/256))
- The GamePad's keyboard has 44-pixel keys, up from 36: about 7 mm on the 480-line panel, a jump of a fifth in the one control the on-screen keyboard is used through. The compose box gives up one line to pay for it, and now shows the last lines of the draft rather than the first, so the line being typed stays in view. ([#256](https://github.com/ewanc26/cobalt/pull/256))
- The GamePad's Home menu, saved-feeds list and message conversations scroll by dragging, a row per row of finger travel, instead of only by D-pad. Half the twelve Home entries sat below the fold with no way to reach them by touch. ([#256](https://github.com/ewanc26/cobalt/pull/256))
- The account screen's four action rows are 44 pixels tall on the GamePad instead of 34, the smallest touch targets in the app; its panel now carries two lines (handle, then the DID and server) rather than three, which is what pays for them. ([#256](https://github.com/ewanc26/cobalt/pull/256))
- The TV's Home menu is four columns of tiles in three rows rather than six and two. Six columns fitted the height but not the words: "Notifications" and "Queued posts" had to drop to the caption face while the rest stayed body-sized, so one row read at a different size from the other. Every label is now body-sized and centred in its tile, and a tile that cannot be opened is dimmed rather than captioned "Sign in first" seven times over — the strip below the grid already says why the focused tile is unavailable. ([#256](https://github.com/ewanc26/cobalt/pull/256))
- A profile's footer names what its buttons do on the row that is selected: follow or unfollow, mute and block on the account, like and repost on a post, and only the More menu on your own profile, where the other three are refused. The tab being shown (Posts, Replies) moved from a non-button pill in the footer to the header beside the handle. ([#256](https://github.com/ewanc26/cobalt/pull/256))
- A control prompt — the pills along the bottom of every screen — is one draw per shape instead of seven. Each pill's body and its accent key chip are kept as tinted masks at the size they are drawn, so a footer of five prompts asks the renderer for ten commands where it asked for seventy, and the pill's antialiased ends are drawn at their own radius rather than a stretched tile. A screen's prompts cost a few kilobytes of texture between them. ([#256](https://github.com/ewanc26/cobalt/pull/256))
- A tile draws only what shows. Its shadow is filled where the body does not cover it rather than across the whole card, a focused tile's accent ring is drawn as the border it is instead of a whole card of accent, the glassy sheen is composited into the body first and skipped where that leaves the body's own colour — which, on a white tile, it always does — and opaque fills are written instead of blended, the background gradient included. On the development machine the timeline's TV frame fell from 2.3 ms to 1.9 ms and a thread's from 2.2 ms to 1.9 ms, most of what is left being the software renderer presenting the frame. ([#256](https://github.com/ewanc26/cobalt/pull/256))
- Text is laid out once and remembered. The renderer keeps where each string broke into lines at the width it was drawn, so a card no longer wraps its own text twice a frame, and the walk that finds the breaks goes word by word rather than byte by byte, so it no longer costs the square of the line's length. On the development machine a timeline frame's text work fell from about 2.7 ms to 2.3 ms and a thread's from 3.2 ms to 2.2 ms; `make -C tests bench` measures it. ([#256](https://github.com/ewanc26/cobalt/pull/256))

### Fixed

- `tools/check-parity.sh` works on a Mac. Its state regex used `\b`, which is a GNU extension BSD `regexec` does not implement, so every cell in `docs/PARITY.md` failed on macOS while Linux CI stayed green — the check was silently only running in one place. It now matches a word end with a trailing group instead, and the selftest that proves it still catches a bad state word passes on both. ([#256](https://github.com/ewanc26/cobalt/pull/256))
- A menu's rows on the GamePad are 44 pixels tall rather than 40, and their text is centred in the row instead of sitting at its top — both were just short of a fingertip, and the rows are tapped. The compose screen's confirm buttons are 44 too, up from 42. ([#256](https://github.com/ewanc26/cobalt/pull/256))
- A conversation's reply has a field. The draft was drawn straight onto the background, so an empty one was a lone caret under the last message; it now gets the same rounded box the compose screen gives its text. ([#256](https://github.com/ewanc26/cobalt/pull/256))
- The GamePad's conversation screen no longer stacks two B pills in its header. The footer's "B: back" duplicated the header's Back button and the hint splitter moved it into the band beside it; conversations now name only reply, older/newer and refresh. ([#256](https://github.com/ewanc26/cobalt/pull/256))
- Search and the new-conversation screen show their placeholders. Both chose between the typed text and "Search accounts..." / "Handle or DID..." by testing the display string, which always ends in a caret and so was never empty — an empty field showed a bare underscore instead. ([#256](https://github.com/ewanc26/cobalt/pull/256))
- The thread's text scrollbar sits inside the card's padding instead of on its edge, where it read as a second border beside the tile's own and a focused card's accent ring ran two pixels from it. ([#256](https://github.com/ewanc26/cobalt/pull/256))
- An unread notification or conversation is marked with the accent bar down the left of its row that the code always claimed to draw, rather than a single dot stranded in the row's bottom-right corner. ([#256](https://github.com/ewanc26/cobalt/pull/256))
- Messages and Queued posts no longer repeat "B: back" in the footer under the header's Back pill. ([#256](https://github.com/ewanc26/cobalt/pull/256))

### Removed

- Cobalt no longer updates itself. The Updates entry is gone from the Home menu, and with it the in-app download, the signature check and the replacement of the running `.wuhb` on quit; the screenshots and the entry indices that pointed at it are gone too. Updates come from the Homebrew App Store, which carries each release's file, or from a `.wuhb` you copy across yourself. ([#252](https://github.com/ewanc26/cobalt/pull/252))
- Releases no longer carry an `update.json` manifest or its `update.json.sig` signature, and the job that signed it is gone with them; `tools/publish.sh` attaches the `.wuhb` and its checksum only. Releases published before this keep their manifest on GitHub. ([#253](https://github.com/ewanc26/cobalt/pull/253))

## [0.12.0] - 2026-10-22

### Added

- A video whose playlist is a master playlist shows the length of one variant (the lowest bandwidth), followed once, at most two playlist fetches per video. ([#102](https://github.com/ewanc26/cobalt/issues/102))
- Message requests can be accepted or declined. On Messages, Y lists the requests; A accepts the highlighted one, which joins the inbox and opens, and X declines it, which removes it from the list. Each is one press and one request, nothing is sent on entry, and a failure is shown and not retried. Groups are still open. (#107)
- A video's poster shows its length, read from the video's HLS playlist with Wolfram's `wf_embed_video_playlist_duration`. The playlist is fetched off the frame loop, only when the poster is drawn, and once per playlist. A master or live playlist, or a failed fetch, shows no duration. Needs Wolfram's unreleased `wf_embed_video_playlist_duration` (on Wolfram main, PR #217); it is not in the pinned v0.41.0. (#102)

### Changed

- On the TV, the selected post in the timeline and thread shows as much of its text as fits in the right-hand column. A longer post ends in a "More below" line, and L and R scroll its text one line at a time. The list selection does not move while scrolling, and moving to another post starts its text at the top. The GamePad layout is unchanged. (#111)

### Fixed

- Going back to a thread fetches its conversation again. The return stack remembers which thread each screen showed, so after a nested unwind the outer thread no longer shows the inner conversation. (#110)
- Backing out of a thread opened from a profile that was itself opened from a thread no longer bounces between the profile and the outer thread. Each screen returns to the one it came from, down to the timeline, through a return stack in place of the single return slots. The snapshot suite now walks that chain. (#110)

## [0.11.1] - 2026-10-16

### Fixed

- Reply controls on a post are set with Wolfram v0.40.0's `wf_agent_set_reply_gate`, which writes the gate under the post's own record key, so the AppView links it to that post and the controls apply. ([#203](https://github.com/ewanc26/wolfram/issues/203))

## [0.11.0] - 2026-10-15

### Added

- Messages on the home menu opens a read-only direct message inbox: each conversation shows who it is with (groups say "Group"), the last message and how many are unread, and the list pages. Confirm opens a conversation as bubbles, newest at the bottom, with Up and Down to reach older messages (the newest 50 are held). A writes a reply on the keyboard, Y sends it, and a reply that fails to send stays as the draft ([#107](https://github.com/ewanc26/cobalt/issues/107)).
- Messages can start a new conversation: X on the inbox opens the keyboard for a handle or DID, and the conversation opens once the service has found or created it. A refusal or failure keeps what was typed to correct. ([#227](https://github.com/ewanc26/cobalt/pull/227))
- Save a new post for later, with Save for later in the confirm list. Queued posts are kept on the SD card (up to 16), and a Queued posts screen on the home menu sends or discards each one. Nothing is sent without you choosing it; a failed send stays queued with the reason shown. ([#233](https://github.com/ewanc26/cobalt/pull/233))
- Direct messages `COBALT_SCREEN_DMS` and a Messages entry on the home menu, listing conversations, fetching messages, and sending new messages via `chat.bsky.convo.*` through Wolfram. ([#107](https://github.com/ewanc26/cobalt/issues/107))
- Added a `duration` field to `cobalt_post_link` and display code for video poster frames, ready for Wolfram to expose video length. ([#102](https://github.com/ewanc26/cobalt/issues/102))

### Changed

- On the TV the timeline uses the width: the list takes two-fifths on the left, and the selected post is drawn in full on the right, so a long post no longer has to be cut to fit a card. The GamePad keeps the single column. ([#111](https://github.com/ewanc26/cobalt/issues/111))

### Fixed

- The Updater can put the new build in place on a real console. Aroma holds the running `.wuhb`'s content mounted for the life of the process and refuses to rename the file while it is, so a downloaded update was verified and staged but never installed. Cobalt now releases the mount through Aroma's RPXLoadingModule immediately before the replacement, on the quit path. ([#139](https://github.com/ewanc26/cobalt/issues/139))

### Fixed

- The Account screen's error line no longer runs under the button hints, and the Home menu's Notifications tile no longer breaks the word in two on the TV. ([#111](https://github.com/ewanc26/cobalt/issues/111))

## [0.10.0] - 2026-10-12

### Changed

- Keep C modules under `src/` and discover C++ translation units only under `cpp/`, with separate Makefile source lists. ([#218](https://github.com/ewanc26/cobalt/pull/218))

- Signing in needs only the handle and password: the account's PDS is discovered from its DID document (Wolfram's `wf_agent_login_discovered`), so the host the account lives on no longer has to be typed. An empty Server field starts from the default host. ([#201](https://github.com/ewanc26/cobalt/pull/201))
- Merge the v0.9.1 release into main. ([#213](https://github.com/ewanc26/cobalt/pull/213))

### Added

- Releasing now refuses to publish without a fresh TLS trust store. `tools/fetch_cacert.sh --check` validates an existing bundle (present, enough certificates, not older than 30 days) and `tools/publish.sh` re-fetches and re-checks before a release is tagged, so a build cannot ship a stale trust store that fails on a console as a network bug. ([#215](https://github.com/ewanc26/cobalt/pull/215))
- The sign-in screen has a Show app password toggle, off by default. Turned on, the app password is drawn in plain text on the form and in the keyboard; it hides again when the screen is left. ([#PR](https://github.com/ewanc26/cobalt/pull/209))
- The image picker on a new post also lists the console's camera folder, `sd:/DCIM`, with photos one folder down, next to Cobalt's own images folder. Each row says where it came from. Needs Wolfram v0.39.0's `wf_attach_scan_images_tree`. ([#PR](https://github.com/ewanc26/cobalt/pull/206))
- The user guide now shows a profile screenshot, generated from the snapshot harness's `profile` frame. ([#166](https://github.com/ewanc26/cobalt/issues/166))

### Fixed

- The Updates screen now says why a check or download failed. `net/http.c` records a reason for every failed fetch, classified with Wolfram's `wf_failure_classify`, so a stale or missing TLS trust store, an unseeded entropy store, DNS/connect, a timeout, a rate limit and an HTTP status are told apart instead of all reading "Could not reach GitHub". The diagnostics screen shows the fetch client's state alongside the trust store. ([#215](https://github.com/ewanc26/cobalt/pull/215))
- Browser sign-in now reports its failure on the sign-in screen. A failed OAuth begin that left no message now says why: an unreachable node says to check the Server field and network; any other transport failure points at app-password sign-in as an alternative. A missing `COBALT_JOB_OAUTH` case in `handle_job_result` also meant the failure was never shown at all — fixed. ([#211](https://github.com/ewanc26/cobalt/pull/211), closes [#208](https://github.com/ewanc26/cobalt/issues/208))
- On the TV home screen, a long tile label such as "Notifications" no longer breaks mid-word. The label uses half the tile padding on each side. ([#210](https://github.com/ewanc26/cobalt/pull/210))
- The snapshot harness's `profile` frame showed Feeds: each menu step now returns to the timeline, picks its card by index and its row by popup kind, and checks the screen and popup before pressing. ([#204](https://github.com/ewanc26/cobalt/pull/204))
- Backing out of a profile's followers or following list keeps the profile's selection and scroll, rather than rewinding it to the header. The rule is `cobalt_listnav_restore`. Checked on the host; not on a Wii U ([#203](https://github.com/ewanc26/cobalt/pull/203), [#110](https://github.com/ewanc26/cobalt/issues/110)).

## [0.9.1] - 2026-10-08

### Fixed

- Fix OAuth sign-in failure (#212); wire COBALT_JOB_OAUTH; improve error message.
- Fix build environment for Wii U (build-wiiu/libwolfram.a v0.39.0).
- Fix version string (0.9.1 from src/util/version.h).
- Browser sign-in reports failure with HTTP status. (closes #208)

### Added

- Diagnostics include Wolfram build info in app_diag.c.

### Changed

- Cobalt version: 0.9.1 (linear from 0.9.0).

## [0.9.0] - 2026-10-07

### Added

- A video in a post shows its poster frame on the card, decoded at the thumbnail size (320 px), with a line saying it cannot play on the Wii U. The poster and its alt text come from Wolfram v0.37.0's `wf_post_embed`. ([#200](https://github.com/ewanc26/cobalt/pull/200))

## [0.8.1] - 2026-10-07

### Changed

- The profile tabs' names, filters and cycle come from Wolfram v0.36's `wolfram/profile_tab.h`; Cobalt's copies are deleted. ([#197](https://github.com/ewanc26/cobalt/pull/197))

## [0.8.0] - 2026-10-07

### Added

- A new post can be extended into a thread: "Add to thread" on the confirmation row keeps the text and starts the next post, up to eight, and Post publishes them as one thread through Wolfram's `wf_agent_post_thread`. Text only, no images, and not for replies or quotes. If a later post fails the earlier ones stay published and the notice says how many. ([#103](https://github.com/ewanc26/cobalt/issues/103))
- A link's page in the More menu now also shows the address as a QR code, so it can be scanned from a phone. ([#101](https://github.com/ewanc26/cobalt/issues/101))

### Changed

- The feed picker reads the saved feeds through Wolfram v0.35.0's `wf_agent_get_saved_feeds`; Cobalt's own preferences walk is deleted. A feed beyond the first 25 now gets its name too (the server takes 25 per call). ([#195](https://github.com/ewanc26/cobalt/pull/195))
- Reply gates are set with Wolfram v0.34.0's `wf_agent_set_reply_gate`; Cobalt's copy of the threadgate rules is deleted. ([#191](https://github.com/ewanc26/cobalt/pull/191))
- Attaching an image uses Wolfram v0.33.0's `wolfram/attach.h` for the type and size filter, the folder scan and the upload; Cobalt's copies are deleted. This also stops leaking the uploaded blob's strings on every attach. ([#190](https://github.com/ewanc26/cobalt/pull/190))
- Timestamps, muted-word matching and failure classification now come from Wolfram v0.31.0 (`wf_time_*`, `wf_muted_list`, `wf_failure_classify`); Cobalt's own copies are deleted. A server-side failure now says the server had a problem instead of reporting a refused request. ([#186](https://github.com/ewanc26/cobalt/pull/186))

## [0.7.0] - 2026-10-07

### Changed

- Cobalt now builds against Wolfram v0.30.0 (was v0.28.0). ([#181](https://github.com/ewanc26/cobalt/pull/181))

### Added

- Lists scroll by dragging a finger up or down the GamePad screen, a row for every row's height dragged, on the timeline, threads, profiles, notifications, search, lists and their members, and the followers and following lists. A drag no longer also counts as a tap when it ends on a row. Wolfram's `wf_drag` does the tap-versus-drag work. Checked on the host; not on a Wii U ([#181](https://github.com/ewanc26/cobalt/pull/181)).

## [0.6.0] - 2026-10-06

### Changed

- Cobalt now builds against Wolfram v0.28.0 (was v0.27.0). ([#179](https://github.com/ewanc26/cobalt/pull/179))

### Added

- Updates are signed. Each release's `update.json` gets a detached Ed25519 signature, `update.json.sig`, made by a GitHub Actions job with a key that exists only as a repository secret. Cobalt checks it against the public key built in before it reads the manifest, and refuses a release that has no signature or the wrong one, so a replaced release no longer passes on its SHA-256 alone. Wolfram's `wf_update_verify_signature` does the check. Releases up to 0.5.0 are unsigned ([#138](https://github.com/ewanc26/cobalt/issues/138)).

## [0.5.0] - 2026-10-06

### Changed
- The More menu (Y) now works on notifications and on profiles, not only on the timeline and a thread. On a profile it replaces X, Y and +, so followers, following and the next tab are menu entries and the footer is shorter; on a post it also has the post's own entries. On a notification it offers the profile, the post and refresh ([#173](https://github.com/ewanc26/cobalt/pull/173)).
- Cobalt now builds against Wolfram v0.27.0 instead of its main branch, and the updater uses Wolfram's `wolfram/update.h` for the manifest, version comparison and SHA-256. My own copies of those are deleted, and a CI guard fails if they grow back. Behaviour is the same ([#172](https://github.com/ewanc26/cobalt/pull/172)).
- Notifications now have a host test that the cursor and scroll survive opening a thread or profile and backing out, next to the timeline one. I could not reproduce the rewind in #110 on the host, so it stays open until it is confirmed on a console ([#169](https://github.com/ewanc26/cobalt/pull/169)).

### Fixed
- OAuth sign-in through a node can actually finish. The very last step, handing the node's session to Wolfram, was refused for every valid account by a Wolfram bug (wolfram#124), so Cobalt said "The OAuth node returned an unusable session." every time. I found it with the end-to-end test this change adds ([#162](https://github.com/ewanc26/cobalt/pull/162)).

### Added
- A user guide: what each screen does and which button does it, with screenshots from the host renderer. `tools/check-guide.py` fails CI if it names an image that isn't there or forgets a Home entry ([#165](https://github.com/ewanc26/cobalt/pull/165)).
- A Homebrew App Store listing, generated from the release: metadata, changelog, icon, banner and screenshots, checked in CI, with one command (`tools/submit-hbas.sh`) that opens the pull request on `fortheusers/wiiu-hbas-repo` in my name. Not submitted yet ([#164](https://github.com/ewanc26/cobalt/pull/164)).
- A first-run seed. If there is no `entropy.bin` (a `.wuhb` installed without `make bundle`), Cobalt asks me to scribble on the GamePad, builds a seed from the touches, saves it and asks for a restart, instead of silently refusing to go online ([#156](https://github.com/ewanc26/cobalt/pull/156)).
- Updates, from the Home menu. Cobalt checks this repository's latest release, shows the version and notes, and downloads only when you press A. The file is checked against the SHA-256 in the release, replaces `cobalt.wuhb` when you quit, and the old build is kept until the new one has started; an interrupted update is repaired on the next launch. `tools/publish.sh` now attaches the `.sha256` and an `update.json` manifest to each release. ([#140](https://github.com/ewanc26/cobalt/pull/140))
- The footer prompts are tappable. Tapping a hint pill on the GamePad presses the button it names, so "A: thread" opens the thread and "Y: more" opens the post menu without reaching for the pad. A prompt naming a range or a chord (`Up/Down: choose`) stays inert rather than half-applying, and an overlay that covers the footer — the post menu, the image viewer — keeps the tap. ([#129](https://github.com/ewanc26/cobalt/pull/129))
- A full-size image viewer. The post menu grows a "View image" entry when the selected post carries pictures, and the picture opens contain-fitted to the whole surface, centred, on both the TV and the GamePad. The author's alt text is drawn beneath the image when there is one, a post of several photographs says "2 of 4" in the corner and cycles with Left/Right, and B, A or a tap closes back to the screen it was opened from. The viewer holds copies of the post's image list, so a background refresh cannot rewrite the pictures out from under the person looking at them. ([#132](https://github.com/ewanc26/cobalt/pull/132))
- Who liked or reposted a post. The post menu grows "Liked by (N)" and "Reposted by (N)" entries when the post has either, opening the same avatar-row list the followers screen uses — A opens a profile, B returns to the screen the menu was opened from. Likes and reposts share one list (only one is on screen at a time), fetched through Wolfram's `getLikes`/`getRepostedBy` with the same paging as the other actor lists. ([#132](https://github.com/ewanc26/cobalt/pull/132))
- Browser-based AT Protocol OAuth sign-in through the hosted Wolfram OAuth node, with a short-lived pairing link that can be opened on another device. The PDS handles the account password and MFA; Cobalt never sees them. ([#128](https://github.com/ewanc26/cobalt/pull/128))

### Changed
- The OAuth pairing (begin, poll, the waiting loop) is Wolfram's `wf_oauth_pair_run` now, not Cobalt's own copy. A node that forgets the pairing ends the attempt at once instead of being polled for nine minutes, and quitting while it waits stops it ([#162](https://github.com/ewanc26/cobalt/pull/162)).
- The README has a Using section with the controls, the build requirements now sit under Building, and the storage section no longer says app passwords are the only way to sign in. ([#153](https://github.com/ewanc26/cobalt/pull/153))
- A new mark: a cut stone replaces the ring-C on the icon and both splash screens, and the README has a logo and badges to match the other repositories. Both come from one generator, `tools/gen_assets.py`. ([#144](https://github.com/ewanc26/cobalt/pull/144))
- The docs no longer say OAuth is not planned. Cobalt has had browser OAuth sign-in through a Wolfram OAuth node since the OAuth sign-in change (#128, never released on its own); the README, AGENTS.md and the sign-in header comment now say so, and `docs/PARITY.md` records both sign-in flows as separate rows next to Indigo and Platinum. ([#137](https://github.com/ewanc26/cobalt/pull/137))
- The right stick navigates like the left: both sticks drive the D-pad directions, and letting go of one does not release a direction the other is still holding. ([#132](https://github.com/ewanc26/cobalt/pull/132))
- The change flow is the stack's shared one, adopted from Wolfram: a PR template, the `flow` workflow (branch, title, description and commit checks, a drift check and the README style check), a `CI gate` job, and rebase-merge-only. Cobalt adds a check that code changes carry a changelog line and a doc change, a guard that turns a push to `main` without a PR red, and release gating: a `v*` tag must be on `main` with green CI, and `tools/publish.sh` refuses a commit whose CI is not green. ([#149](https://github.com/ewanc26/cobalt/pull/149))
- Muted-word matching is Wolfram's now (`wf_mod_match_mute_words`) instead of a Cobalt copy. It follows the official client's rules: a single word matches whole words with punctuation trimmed ("cat." matches "cat", "cat's" no longer does), a phrase matches as a substring. `tools/check-shared-logic.sh` stops the copy coming back. ([#152](https://github.com/ewanc26/cobalt/pull/152))
- AGENTS.md no longer says Cobalt has one hardcoded custom feed. It reads the account's saved feeds, as it has for a while ([#154](https://github.com/ewanc26/cobalt/pull/154)).
- The image cache takes its slot and loader counts at creation (`cobalt_imagecache_create_sized`) rather than fixing them at compile time. The viewer's caches are two slots and one loader each — a person looks at one picture at a time — decoded at the surface's own height (720 on the TV, 480 on the GamePad), where a card thumbnail stays capped at 320. ([#132](https://github.com/ewanc26/cobalt/pull/132))
- OAuth-node sessions use Wolfram's DPoP-backed upstream session instead of storing PDS refresh credentials on the Wii U. ([#128](https://github.com/ewanc26/cobalt/pull/128))
- A unified hosted OAuth node was added to the Wolfram SDK, and Cobalt is wired to it as a thin console client. ([#128](https://github.com/ewanc26/cobalt/pull/128))

## [0.4.0] - 2026-10-03

### Added
- Opening a follow notification now opens the new follower's profile instead of doing nothing.
- Your account's muted words (content and tags, expired ones skipped) and "hide reposts" for the home timeline are now honoured.

### Changed
- Image and avatar downloads go through Wolfram's generic GET instead of Cobalt's own libcurl client; https-only, redirect cap, timeout, size ceiling, CA bundle and TLS RNG are now Wolfram client settings. Needs a Wolfram with the fetch-policy setters (`wf_xrpc_client_set_https_only` and friends).

### Fixed
- After opening a hashtag or post search, going Home and choosing Timeline no longer shows the search results in place of your home timeline.

### Internal
- CI builds the host tests, e2e and snapshots, and bundles the .wuhb in a devkitPro container.
- A snapshot check that backing out of a thread or profile keeps the timeline selection and scroll.

## [0.3.2] - 2026-10-03

### Fixed
- Removed the duplicate "B: back" footer hint on the diagnostics and list-member screens.

## [0.3.1] - 2026-10-03

### Fixed
- Pills no longer touch: wider gaps, and the GamePad header hint row clears the Back pill.
- Timeline cards are sized to their real text, so a one-line post no longer reserves two lines.

## [0.3.0] - 2026-10-03

### Added
- A "More" menu (Y on a post) that opens a mention's profile, searches a tag, shows a link's URL, and holds quote, delete, new post and refresh.

### Changed
- Footers are shorter and drop the duplicate "B: back" hint.

## [0.2.0] - 2026-10-03

### Added
- Rich text: links, mentions and tags are drawn in the accent colour (links underlined).
- The app version is shown in the header and on the diagnostics screen.

## [0.1.5] - 2026-10-03

### Added
- Synthesised UI sounds, and build number, commit and date on the diagnostics screen.
- Thread view shows the selected post in full and scrolls long text with Up/Down.
- Phosphor icons on post counts; one pill style for header and footer.

## [0.1.4] - 2026-10-03

### Changed
- Wii U / Miiverse look, then the cobalt-blue accent palette; avatar outside the card, header Back pill, uncramped control pills.
- Performance: shared curl connections, fonts read once, header band baked to one texture, curated CA set, worker threads off the render core.
- Emoji and CJK glyph fallback, emoji keyboard layer, live two-window host simulator.

## [0.1.3] - 2026-10-02

### Added
- Delete your own posts, quoted posts as nested cards, followers/following lists, profile tabs, pinned posts.
- Compose quote posts, attach one image with alt text (also on replies), post-language setting, post search.
- Host end-to-end test against Wolfram's mock PDS.

## [0.1.2] - 2026-08-19

### Added
- Actor search, custom feeds, browse-only curated lists, and reply gates on new top-level posts.

## [0.1.1] - 2026-08-11

### Added
- Post images, link cards and alt text; mute and block from a profile, with muted and blocked account screens.

## [0.1.0] - 2026-07-29

### Added
- First working client: app-password sign-in, timeline, threads, likes, reposts, composing, notifications, profiles and avatars.

[Unreleased]: https://github.com/ewanc26/cobalt/compare/v0.23.0...HEAD
[0.23.0]: https://github.com/ewanc26/cobalt/compare/v0.22.1...v0.23.0
[0.22.1]: https://github.com/ewanc26/cobalt/compare/v0.22.0...v0.22.1
[0.22.0]: https://github.com/ewanc26/cobalt/compare/v0.21.0...v0.22.0
[0.21.0]: https://github.com/ewanc26/cobalt/compare/v0.20.1...v0.21.0
[0.20.1]: https://github.com/ewanc26/cobalt/compare/v0.20.0...v0.20.1
[0.20.0]: https://github.com/ewanc26/cobalt/compare/v0.19.0...v0.20.0
[0.19.0]: https://github.com/ewanc26/cobalt/compare/v0.18.1...v0.19.0
[0.18.1]: https://github.com/ewanc26/cobalt/compare/v0.18.0...v0.18.1
[0.18.0]: https://github.com/ewanc26/cobalt/compare/v0.17.0...v0.18.0
[0.17.0]: https://github.com/ewanc26/cobalt/compare/v0.16.0...v0.17.0
[0.16.0]: https://github.com/ewanc26/cobalt/compare/v0.15.0...v0.16.0
[0.15.0]: https://github.com/ewanc26/cobalt/compare/v0.14.0...v0.15.0
[0.14.0]: https://github.com/ewanc26/cobalt/compare/v0.13.0...v0.14.0
[0.13.0]: https://github.com/ewanc26/cobalt/compare/v0.12.0...v0.13.0
[0.12.0]: https://github.com/ewanc26/cobalt/compare/v0.11.1...v0.12.0
[0.10.0]: https://github.com/ewanc26/cobalt/compare/v0.9.1...v0.10.0
[0.9.0]: https://github.com/ewanc26/cobalt/compare/v0.8.1...v0.9.0
[0.9.1]: https://github.com/ewanc26/cobalt/compare/v0.9.0...v0.9.1
[0.8.1]: https://github.com/ewanc26/cobalt/compare/v0.8.0...v0.8.1
[0.8.0]: https://github.com/ewanc26/cobalt/compare/v0.7.0...v0.8.0
[0.7.0]: https://github.com/ewanc26/cobalt/compare/v0.6.0...v0.7.0
[0.6.0]: https://github.com/ewanc26/cobalt/compare/v0.5.0...v0.6.0
[0.5.0]: https://github.com/ewanc26/cobalt/compare/v0.4.0...v0.5.0
[0.4.0]: https://github.com/ewanc26/cobalt/compare/v0.3.2...v0.4.0
[0.3.2]: https://github.com/ewanc26/cobalt/compare/v0.3.1...v0.3.2
[0.3.1]: https://github.com/ewanc26/cobalt/compare/v0.3.0...v0.3.1
[0.3.0]: https://github.com/ewanc26/cobalt/compare/v0.2.0...v0.3.0
[0.2.0]: https://github.com/ewanc26/cobalt/compare/v0.1.5...v0.2.0
[0.1.5]: https://github.com/ewanc26/cobalt/compare/v0.1.4...v0.1.5
[0.1.4]: https://github.com/ewanc26/cobalt/compare/v0.1.3...v0.1.4
[0.1.3]: https://github.com/ewanc26/cobalt/compare/v0.1.2...v0.1.3
[0.1.2]: https://github.com/ewanc26/cobalt/compare/v0.1.1...v0.1.2
[0.1.1]: https://github.com/ewanc26/cobalt/compare/v0.1.0...v0.1.1
[0.1.0]: https://github.com/ewanc26/cobalt/commits/v0.1.0
