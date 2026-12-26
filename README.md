<p align="center">
  <img src="docs/logo.svg" alt="Cobalt" width="420">
</p>

<p align="center">
  <a href="https://github.com/ewanc26/cobalt/actions/workflows/ci.yml"><img src="https://github.com/ewanc26/cobalt/actions/workflows/ci.yml/badge.svg" alt="CI"></a>
  <a href="https://github.com/ewanc26/cobalt/releases/latest"><img src="https://img.shields.io/github/v/release/ewanc26/cobalt?sort=semver" alt="Latest release"></a>
  <a href="LICENSE"><img src="https://img.shields.io/github/license/ewanc26/cobalt?label=licence" alt="AGPL-3.0"></a>
  <a href="https://github.com/sponsors/ewanc26"><img src="https://img.shields.io/github/sponsors/ewanc26?logo=githubsponsors&logoColor=white&label=sponsors" alt="Sponsor"></a>
  <a href="https://liberapay.com/ewanc26/"><img src="https://img.shields.io/badge/Liberapay-A60000?logo=liberapay&logoColor=white" alt="Liberapay"></a>
</p>

# Cobalt

A native AT Protocol / Bluesky client for the Nintendo Wii U, built as Aroma
homebrew with devkitPro/WUT and SDL2.

**Version 0.23.0**

Cobalt exists because I looked at a Wii U's weak little PowerPC tri-core and
decided that, somehow, it was going to post to Bluesky.

That is not a metaphor for the project. I deliberately wanted to make AT
Protocol work on hardware that was never designed for it, and I wanted to do
it properly rather than turning the Wii U into a thin browser target.

Cobalt treats the Wii U as the platform it is rather than as a browser target:
the TV and GamePad are both first-class displays. With both on they divide the
work — the TV reads, the GamePad is the remote — and Off-TV Play gives the
GamePad the whole interface on its own.

Cobalt uses [Wolfram](https://github.com/ewanc26/wolfram), my C AT Protocol
SDK, for its AT Protocol implementation. The project sits alongside the rest
of my mineral and material-named projects and deliberately echoes
[Channel Blue](https://github.com/ewanc26), the Wii counterpart.

## Status

**Usable on real hardware.**

Cobalt is installed and running on a Wii U, and the core Bluesky workflow is
usable end-to-end. Host-side compilation, unit tests, link checks, mock-PDS
tests and the desktop simulator provide additional coverage, but they do not
replace testing on the console.

### Implemented

- TV + GamePad and Off-TV Play
- Light and dark themes, three post-text sizes and a high-contrast mode, set in Settings and saved on the SD card, with one row to reset all of them
- A Credits screen with the full repository address for every project in the stack
- Diagnostics covering paths, networking, TLS, Wolfram, session state and memory use
- App-password sign-in with an on-screen keyboard
- Browser-based OAuth sign-in through the shared hosted Wolfram OAuth node at [https://oauth.croft.click](https://oauth.croft.click): Cobalt shows a pairing link, you open it on a phone or computer, and the PDS handles your password and MFA. Platinum and Indigo use the same node.
- Persistent encrypted sessions and sign-out
- Updates through the Homebrew App Store, which Cobalt is published in
- Home timeline with paging, reposts and threads
- Posting, replies, quote posts and reply gates
- Threads: write up to eight posts in a row and publish them as one thread
- Likes and reposts, including undo
- Private bookmarks, listed on their own paged screen and toggled from a post's More menu
- Saved composer drafts, separate from the queue: text and reply/quote context are kept on the SD card and resumed from a Drafts screen
- Notifications and mark-as-seen
- Profiles, follows and unfollows, and editing your own display name and bio
- Followers, following and profile tabs
- Pinned posts
- Links shown as a QR code (Wolfram's encoder), so a phone can open what the console cannot
- Avatars
- Post, reply, quote and gallery images with alt text (the first four of a gallery)
- A full-size image viewer, from the post menu, on both screens
- Who liked or reposted a post, from the post menu
- Link-card previews, including hydrated article, gallery and livestream cards from the AppView
- Actor search
- Custom feed browsing
- Lists and list members, with create/edit and add/remove actions
- Starter packs opened from a post link: bounded members and included feeds, with profiles and feeds one press away (read/use only)
- Mute and block, including browsable lists
- Content labels: warned posts behind a cover that A lifts, hidden posts dropped, by the account's own label preferences
- Report a post or account with a reason, with a confirmation before anything is sent
- Mute or unmute a conversation from its Thread window menu, with the server's answer on the status line
- Post search

### Deliberately not planned

Some Bluesky features do not currently fit Cobalt's Wii U target:

- **Video and GIFs** — there is no suitable decoder in the current dependency
  and performance budget.
- **Push notifications** — there is no modern push service available to a Wii U
  homebrew application.

These are platform constraints rather than features merely waiting in the
backlog. What is done and what is open, next to Indigo and Platinum, is in
[docs/PARITY.md](docs/PARITY.md).

## Requirements

Cobalt requires a Wii U with [Aroma](https://aroma.foryour.cafe/) installed.
It does not install or facilitate the exploit required to run Aroma.

For networked AT Protocol features, you need one of two ways to sign in:

- A Bluesky **app password** (legacy, still supported). Cobalt does not use
  your normal account password.
- An OAuth sign-in through a hosted
  [Wolfram OAuth node](https://github.com/ewanc26/wolfram/blob/main/docs/oauth-node.md).
  Put the node's URL in the service field, leave the app password empty, and
  open the pairing link Cobalt shows on another device. The shared node runs at
  [https://oauth.croft.click](https://oauth.croft.click) in the croft stack
  behind cloudflared; Platinum and Indigo use the same one. The node, not the
  console, holds the OAuth session.

OAuth on the console itself (scan a QR code, approve on your phone, the console
keeps its own tokens) is being built in
[#335](https://github.com/ewanc26/cobalt/issues/335) and **does not work yet**:
Cobalt has the screens and the storage, but no build includes the protocol code
behind them, so the button for it is not shown.

## Installing

**Recommended:** Download Cobalt from the [Homebrew App Store](https://hb-app.store/) (HBAS)
using the `hb-appstore` client on your Wii U. Search for "Cobalt" and install it
directly — this is the easiest and safest way to get updates.

If Cobalt is not yet visible in the store in your region, you can install it
manually from a GitHub release.

### Manual installation

Download `cobalt-<version>.wuhb` from the
[latest GitHub release](https://github.com/ewanc26/cobalt/releases/latest) and
place it at:

```
sd:/wiiu/apps/cobalt.wuhb
```

### Complete bundle (recommended for first-time manual installs)

For a complete bundle with a pre-generated entropy seed, `make bundle` creates:

```
dist/wiiu/
└── apps/
    ├── cobalt.wuhb
    └── cobalt/
        └── entropy.bin
```

The entropy seed is generated for that installation and must not be shared
between consoles. Copy both to your SD card as above.

### Entropy seed note

If you install only the `.wuhb` (from HBAS or from a GitHub release) there is no
seed, and Cobalt will not go online without one. The first time it starts it
asks you to scribble on the GamePad screen until a bar fills, builds a seed
from that, saves it, and asks you to start it again. I have not measured how
much randomness a scribble carries, so treat that as better than nothing rather
than as a proof; `make bundle` is still the better way. I have only run this on
the host, not on a console.

Cobalt is listed in the store already: `packages/Cobalt` in
`fortheusers/wiiu-hbas-repo` carries version 0.12.0, and a later release updates
it with `tools/submit-hbas.sh`. [docs/homebrew-app-store.md](docs/homebrew-app-store.md)
covers the package and what there was no way to check from here.

Cobalt can also be loaded in Cemu for development. Cemu is useful for broad
application and UI checks, but it does not reproduce every GamePad, networking,
TLS or hardware condition of a real Wii U.

## Updating

Cobalt has no updater of its own. Updates come from the Homebrew App Store: the
package there carries each release's `.wuhb`, and a newer `version` is what tells
`hb-appstore` to offer it. Nothing is downloaded or replaced from inside Cobalt,
and Cobalt never restarts itself — you update it from the store, or by putting a
new `.wuhb` over the old one by hand as above.

The store's package is generated by `tools/make-hbas-listing.py` and never
carries `entropy.bin`, so a store install asks for a scribble on first run like
any other `.wuhb`-only install. [docs/homebrew-app-store.md](docs/homebrew-app-store.md)
has the rest.

## Using

Cobalt starts on the Home menu. Sign in from there; [Requirements](#requirements)
covers the two ways in. Every screen names its own controls in the footer, and on
the GamePad each of those prompts is also a button you can tap. The ones that mean
the same thing everywhere:

| Control | Does |
|---|---|
| D-pad up and down | move the selection |
| D-pad left | like the selected post |
| D-pad right | repost the selected post |
| A | open or confirm |
| B | back |
| Y | the selected post's menu: the author's profile, its images, quote, who liked or reposted it |
| X | write a new post from the timeline |
| + | reload the timeline |
| Touch | select a row, or press a footer prompt; drag a finger up or down a list to scroll it, a row for every row's height dragged |

Aroma keeps the HOME button for itself, so Cobalt never sees it. Quit from
Cobalt's own Home menu instead. The same menu switches between TV + GamePad and
Off-TV Play.

The [user guide](docs/guide.md) goes through each screen with screenshots.

## Authentication and storage

Cobalt signs in with a Bluesky app password, through
`com.atproto.server.createSession`, or through OAuth on a Wolfram OAuth node,
as described under [Requirements](#requirements). Either way, the session it
gets back is stored the same way.

**Anyone who has your SD card has your session.** The session file is encrypted
so that tokens are not sitting there as readable text, but the key is on the
same card, and the Wii U offers homebrew nowhere safer to put it. The same will
be true of the access and refresh tokens and DPoP private key of an OAuth sign-in on the
console. If a card is lost, revoke the app password, or remove the connected app,
from your account settings.

Each Wii U user on a console has their own sign-in, settings, drafts, send
queue and post language. Persistent state is kept under
`sd:/wiiu/apps/cobalt/`:

| File | Contents |
|---|---|
| `users/<n>/session.dat` | That user's encrypted PDS session |
| `users/<n>/device.key` | That user's encryption key |
| `users/<n>/settings.dat`, `drafts.dat`, `queue.dat`, `postlang.txt` | That user's settings, drafts, queued posts and post language |
| `entropy.bin` | Per-installation entropy seed, shared by all users |
| `cobalt.log` | Debug log, rewritten on each start |

`<n>` is a number Cobalt picks; it is not the console's user ID. The first user
to start a version with per-user storage takes over the files an earlier version
kept directly in `sd:/wiiu/apps/cobalt/`, so whoever was signed in stays signed
in as long as they are the one who starts it first. If Cobalt cannot tell which
user is playing, it says so and neither loads nor saves any of the per-user
files.

Cobalt records on the SD card which user takes over those older files. If it
cannot read or write that record, it does not guess: the older files stay where
they are, nobody is signed in with the older sign-in, and signing out leaves it
alone. The older settings, drafts and queued posts stay behind with it.
Diagnostics shows `older sign-in held` on the Profile row. The same applies if
the claim cannot be read or written while Cobalt is recording who takes the
older files over, or if, before anyone has been recorded, the card will not say
whether the take-over has already finished, and a later start does not try again
by itself, unless the card would not take the mark that records this either.
That goes for drafts, a queue or settings with no sign-in beside them too: the
Profile row then shows `older files held`, and the steps below bring them back.
Once someone has been recorded, that second check failing holds the files only
until a start on which the card answers.

Cobalt also holds them if a sign-in file has been written since it noted who
takes the older files over, for example by someone using an earlier version
before the take-over finished. It cannot tell whose they are, so it neither uses
nor wipes the sign-in, and leaves the older drafts, queued posts and settings
where they are: someone else's queue must never be sent as you. It records this
as `users/legacy-changed`. If only drafts, a queue or settings are left,
Diagnostics shows `older files held` on the Profile row.

Drafts, queued posts, settings and the post language are checked the same way,
each on its own: one that has been written or added since, or that the card
would not read at the first take-over or since, stays on the card,
and the Profile row says so.

#### Getting held files back

Do this only if you are sure the files are yours. Before changing anything, turn
the console off and copy the whole `sd:/wiiu/apps/cobalt/` folder somewhere off
the card.

1. Note `<n>`, the number on the Profile row in Diagnostics, then turn the
   console off. Do not sign out in Cobalt first: that can erase the older sign-in
   you are trying to get back.
2. What is already in `sd:/wiiu/apps/cobalt/users/<n>/` wins over the older
   files. If you have signed in since, delete `session.dat` and `session.dat.tmp`
   from that folder, but leave its `device.key`. Move any settings, drafts or
   queue saved there out of the way if you want the older ones back.
3. From `sd:/wiiu/apps/cobalt/users/`, delete whichever of these exist: the
   `legacy-changed` folder, the `legacy-quarantine` folder, the
   `<n>/legacy-refused` folder, and `legacy-claim`.
4. Start Cobalt as the user the files belong to.

If they are held again straight away, the card may not be able to read
`users/legacy-done`. Check the card on a computer before trying again.

If Cobalt then says the saved session could not be read, it picked up a key that
does not match. Do not put the whole copy back: that would reuse an old entropy
seed (`entropy.bin`). Turn the console off and, from your copy, put these into
`sd:/wiiu/apps/cobalt/users/<n>/` on the card:

- `session.dat` and any `session.dat.tmp`, from the top of your copy;
- `device.key` from `users/<n>/` in your copy.

Delete any `session.dat.tmp` there that did not come from your copy,
then start Cobalt again. If it still cannot be read, do the same with the
`device.key` from the top of your copy.

When no saved session can be read, Cobalt does not erase what is there or write
over it, unless you sign out. It moves it, with its key, into a `kept-<number>` folder inside
`users/<n>/`; a key it has to set aside goes there too. That includes an
unfinished save (`session.dat.tmp`), and on a card that will not rename, the
files are copied there and the originals removed, not written over. Signing out leaves those
folders alone and says so while one holds a session, unless it has another
warning to give. Delete them by hand once you
no longer need them. If power is lost while files are being moved, a key and its
session can end up in two different folders, so keep them all. There is room for eight; after that Cobalt will not save a
new sign-in over an unreadable one until you have deleted some.

To discard the older files instead of recovering them, delete these from `sd:/wiiu/apps/cobalt/`, where they
exist: `session.dat`, `session.dat.tmp`, `device.key`, `settings.dat`,
`queue.dat`, `queue.dat.bad`, `drafts.dat`, `drafts.dat.bad` and `postlang.txt`.

Removing those marks also brings back an older sign-in that you have since
replaced or signed out of, if it is still on the card. Leave
`legacy-signin-over` where it is.

If signing out says a sign-in could not be erased, turn the console off and
delete `session.dat`, `session.dat.tmp` and `device.key` from
`sd:/wiiu/apps/cobalt/users/<n>/`, where `<n>` is the number on the Profile row in
Diagnostics. Delete them from `sd:/wiiu/apps/cobalt/` too, unless someone has used
an older version since the upgrade, because those files may then be theirs.

Once the take-over has finished, a sign-in that an earlier version writes, for
example after going back to it, is not moved or wiped by later versions. Delete
those files by hand if you no longer want them. If the take-over was interrupted
and someone else then used an earlier version, drafts, queued posts or settings
they saved can still move to the first user, unless Cobalt has seen that the
sign-in files changed.

This keeps users out of each other's way inside Cobalt. It is not protection
against someone who reads the SD card, and the console's user IDs are only
unique on one console, so do not treat a card moved between consoles as keeping
people apart.

Signing out overwrites your session and key before removing them. The key
stays only if an older sign-in still waiting on the card may need it, and Cobalt
then says that something is held. It erases the session even if the session cannot be read or all eight `kept-` folders
are full: a sign-out that kept it would not be one. Folders kept earlier are left
alone.

The session encryption is deliberately limited by the Wii U's security model:
the homebrew environment provides no application-accessible keystore, so the
key lives alongside the encrypted session. It protects against incidental
exposure of the session file, not someone who has the whole SD card.

### Entropy

The Wii U's available mbedTLS entropy source is not suitable for Cobalt's
cryptographic needs. Cobalt therefore provisions 64 bytes of entropy per
installation and uses its own deterministic generator for subsequent draws,
while also providing the required entropy to Wolfram and its TLS transport.

The seed is rotated on boot. A missing seed prevents network authentication
rather than silently falling back to weaker randomness. So does a seed that
cannot be set up fully, for example because the card cannot be written:
Cobalt then says `seed setup failed`. Check that the SD card is writable and
start Cobalt again.

## Building

### Requirements

- devkitPro with devkitPPC and the WUT SDK
- the Wii U SDL2, SDL2_ttf and SDL2_image portlibs
- Wii U curl and mbedTLS
- a sibling checkout of [Wolfram](https://github.com/ewanc26/wolfram)
- OpenSSL for generating the per-installation entropy seed

### Building Wolfram and Cobalt

Build Wolfram for Wii U first, then build Cobalt:

```sh
git clone https://github.com/ewanc26/wolfram ../wolfram

cd ../wolfram
cmake -S . -B build-wiiu \
  -DCMAKE_TOOLCHAIN_FILE=$PWD/.devdeps/wiiu.cmake \
  -DWOLFRAM_BUILD_WIIU=ON \
  -DWOLFRAM_BUILD_TESTS=OFF \
  -DWOLFRAM_BUILD_EXAMPLES=OFF
cmake --build build-wiiu -j8 --target wolfram

cd ../cobalt
make
```

Cobalt looks for Wolfram at `../wolfram/build-wiiu` by default. Set
`WOLFRAM_ROOT` and `WOLFRAM_BUILD` to override those paths.

A Cobalt build can technically be produced without Wolfram, but the
AT Protocol functionality is then omitted. A normal networked build should
therefore have Wolfram available.

### Build targets

| Command | Purpose |
|---|---|
| `make` | Build the Wii U application |
| `make bundle` | Build the application and write a new entropy seed; refuses without a usable trust store, or with a damaged seed |
| `make test` | Run the host-side test suite |
| `make cacert` | Refresh the bundled TLS trust store |
| `make run` | Print the expected installation/push location |
| `make clean` | Remove generated build and test output |

## TLS trust store

The Wii U curl port does not provide a system certificate store that Cobalt
can rely on. The build therefore fetches a Mozilla CA bundle into
`romfs/cacert.pem`.

The bundle is generated rather than committed, so it can be refreshed as the
Mozilla trust set changes:

```sh
make cacert
```

If the download fails or what arrives is refused, `make cacert` fails and the
bundle you had is left as it was.

By default the build keeps only the roots listed in
[`tools/fetch_cacert.sh`](tools/fetch_cacert.sh), because parsing the whole set
on every connection is slow on a Wii U. A listed root that Mozilla has dropped
is left out, and the script names it when it fetches the set.

`COBALT_CACERT_SOURCE=system` copies this machine's store instead of downloading,
and keeps all of it, which is slower to parse. Later builds reuse that bundle,
so before building anything to share, run `make clean && make cacert && make`
without that variable set.

For a server whose certificates come from somewhere else, keep Mozilla's whole
set. A bundle already fetched is reused, so fetch it again and then rebuild:

```sh
make clean && COBALT_CACERT_FULL=1 make cacert && make
```

HTTPS goes over TLS 1.2, using devkitPro's curl and mbedTLS (2.28.8 when last
checked, 25 December 2026). That mbedTLS build has P-384, SHA-384 and RSA
enabled, so it has what certificate authorities moving off P-256 need.

**Known limit:** it has no TLS 1.3 and no post-quantum (ML-KEM) key exchange, so
neither does Cobalt. A server that required either could not be reached.

An offline build can still complete without the bundle, but HTTPS requests
will fail certificate verification on the console.
`make bundle` refuses to package such a build.

## Testing

There is no complete Wii U emulator in Cobalt's workflow, so the repository
keeps platform-independent checks on the build machine and uses the real
console for hardware-specific behaviour.

```sh
make test
```

This runs the host compile sweep, Wolfram link check when a host Wolfram build
is available, and the unit tests.

The test suite covers platform-independent logic including credential storage,
service URL handling, keyboard text handling, feed and notification parsing,
post layout, image-cache behaviour and other application logic. The Wolfram
configuration is also syntax-checked when a sibling Wolfram checkout is
available.

Additional checks are available when the corresponding Wolfram host build is
present:

```sh
make -C tests e2e
make -C tests snapshot
make -C tests sim
```

The live simulator runs the real application and renderer in two Wii U-sized
windows against a mock PDS. It is useful for UI work without a console, but
complements rather than replaces hardware testing.

See [tests/README.md](tests/README.md) for the host-test requirements and
individual targets.

## Repository layout

```
src/
├── main.c        entry point and frame loop
├── app/          screens and application state
├── ui/           rendering, theme and on-screen keyboard
├── input/        VPAD and controller input
├── net/          Wii U network status and HTTP
├── atproto/      Wolfram-backed session and protocol integration
├── cache/        credential storage
└── util/         logging, paths, entropy and time handling
tools/             asset generation and trust-store fetching
tests/             host checks, unit tests and simulator
romfs/             bundled application data and fonts
```

[AGENTS.md](AGENTS.md) contains the deeper architectural notes and platform
constraints behind the implementation.

## Accessibility

The GamePad is a first-class display and input surface, including touch input
and a dedicated on-screen keyboard. With both screens on it holds the compact
list of what is on the TV, the actions and the keyboard, so a post can be read
at TV size while it is chosen and answered on the pad.

The footer prompts are controls rather than captions: on the GamePad, tapping a
hint pill presses the button it names. That is what makes them readable by
someone holding the pad instead of memorised by someone using a Pro Controller
with the GamePad out of view.

Image alt text is surfaced directly in the UI because Wii U homebrew does not
provide Cobalt with a usable system screen reader. Images with alt text are
marked with an explicit **ALT** badge, and the focused post can display the
first image's alt text as a caption.

The post menu's "View image" opens a picture contain-fitted to the whole
surface — the TV's 720p where the card thumbnail was a fraction of that —
with the alt text beneath and Left/Right cycling when a post carries several.

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md) before making changes. Keep changes
focused, preserve the existing platform architecture, and run the relevant
host-side checks before opening a pull request.

## Licence

Cobalt is licensed under the GNU Affero General Public License v3.0. See
[LICENSE](LICENSE).

Bundled fonts and icon assets have their own licences where applicable; see
[romfs/FONTS.md](romfs/FONTS.md) for attribution and licence details.

Copyright (C) 2026 Ewan Croft (ewanc26).
