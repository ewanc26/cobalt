# AGENTS.md

Guidance for AI coding agents working in **cobalt**.

— Cobalt

**Cobalt** is a native Wii U homebrew client for the AT Protocol / Bluesky. It's related to [Channel Blue](https://github.com/ewanc26) (the Wii homebrew Bluesky client) in spirit and naming, but Channel Blue is pre-alpha — it isn't really working yet. Cobalt isn't picking up where a finished Channel Blue left off; it's a parallel attempt on hardware with a noticeably easier development flow than the original Wii. It targets the Aroma homebrew environment and is built with devkitPro/WUT.

This file exists to orient an AI coding agent working on this repository. Read it in full before making changes. If something here conflicts with what you observe in the code, the code wins — update this file to match reality rather than silently diverging from it.

---

## 1. Project Intent

- Give Wii U owners with homebrew installed a native, responsive way to read and post to Bluesky/ATProto, without relying on the Wii U's aging WebKit-based Internet Browser.
- Take advantage of Wii U-specific hardware the Wii didn't have: a second screen (GamePad), a faster CPU/GPU, and more RAM — and a generally friendlier homebrew dev flow than the Wii's, which is a real factor given Channel Blue stalled at pre-alpha.
- Preserve the naming convention used across Ewan's other projects (Wolfram, Malachite, Tourmaline, Inkwell, Bismuth) — this one is **Cobalt**, a blue mineral, deliberately echoing "Channel *Blue*" while fitting the gemstone/mineral pattern.
- Ship something that actually works on real hardware. **Ewan develops/tests against a real Wii U with Aroma installed, and now also has Cemu available** as a fast pre-check — Cemu catches obvious crashes/layout/logic mistakes cheaply, but it is not a substitute for the real thing: every milestone's *acceptance* test is still "it works on the actual console." Treat a clean Cemu run as "safe to attempt a hardware pass," not as "done."

## 2. Relationship to Channel Blue

Channel Blue is **pre-alpha** — it doesn't really work yet. So this isn't a "port a working app to new hardware" situation; it's closer to taking a second run at the same idea on hardware and tooling that's much less painful to develop for. Treat Channel Blue as a source of *concepts and lessons*, not working code to build on.

Some platform-level reasoning still applies regardless of Channel Blue's state: the Wii (PowerPC "Broadway" CPU, 88 MB RAM, GX for graphics, no second screen) and Wii U (Espresso CPU, larger RAM pool, GX2, GamePad) are different enough that:

- UI layout logic should be rewritten around a **two-mode model**: TV+GamePad together (TV for the primary feed/thread view, GamePad for compose/notifications/navigation) *and* GamePad-only, self-sufficient Off-TV Play — see §5 for details — rather than ported as-is.
- Networking code should be built fresh against WUT's `nsysnet`/socket layer and a modern TLS library (see §6), since the Wii U's transport is curl-over-mbedTLS while the Wii's is a hand-rolled socket/TLS stack on libogc.
- Shared *concepts* (feed rendering approach, ATProto record caching strategy, offline queue for posts made without connectivity) are worth porting; shared *code* mostly isn't, given how different the two platforms' SDKs are.

If you find yourself tempted to reuse or adapt something from Channel Blue, verify carefully rather than assuming it is a solid foundation, and ask Ewan before sinking significant effort into adapting Wii-specific code.

**Correction (see also §13):** the "pre-alpha, doesn't really work" framing above is out of date in one respect that matters. Channel Blue is not a desktop mock — it is a linked MVP candidate that cross-builds to a booting DOL, has a host test suite, and **already uses Wolfram** for XRPC, auth and Wii HTTPS over mbedTLS. What its own AGENTS.md and README leave unverified is the *real-hardware* path (login, TLS, session refresh, live social flows), not whether the code exists.

The practical consequence: Channel Blue's Wii networking is worth reading, not dismissing. Cobalt's entropy provisioning was taken directly from it rather than invented — same load/rotate/save/commit discipline, same file format — precisely so the two projects do not diverge on a security-sensitive detail. Check what Channel Blue already solved before solving it again here.

## 3. Target Platform & Toolchain

- **Hardware:** Nintendo Wii U (Espresso tri-core PowerPC CPU, Latte GPU).
- **Homebrew environment:** [Aroma](https://aroma.foryour.cafe/) — the current, actively maintained Wii U CFW/homebrew environment (successor to Tiramisu). Do not target the old Homebrew Launcher/ELF flow; Aroma + RPX/WUHB is the supported path.
- **Toolchain:** devkitPro + **WUT** (Wii U Toolchain), installed via devkitPro's `pacman`. Executables are built as `.rpx` (native Wii U executable format, a modified ELF) and packaged as `.wuhb` for distribution via the Homebrew App Store / Aroma's Wii U Menu integration.
- **Build system:** devkitPro Makefiles (the de facto standard for WUT projects) with `wut_create_rpx`/`wuhbtool` for packaging. CMake is an acceptable alternative if it simplifies dependency management, but don't mix build systems within the repo.
- **Iteration target:** Cemu for fast local iteration and screenshot/UI validation, real hardware for acceptance. Cemu's networking, timing, and GX2 behavior diverge from a real console's — don't treat "works in Cemu" as "works on console" for anything networking-, threading-, or GamePad-timing-sensitive; those still need a real-hardware pass before a milestone is considered done. Expect the hardware deploy loop (build → copy to SD or push via Aroma's FTP server → run on console) to be slower than Cemu's; budget for that. Lean on liberal logging (see §9) so each hardware run still counts even with Cemu catching the obvious mistakes first.
- **Key WUT headers/subsystems you'll touch:**
  - `coreinit` — core OS functions, threading, memory.
  - `proc_ui`/`ProcUI` — process lifecycle; **must** be handled correctly or the app won't back out to the Wii U Menu cleanly.
  - `vpad` — GamePad input (buttons, touch screen, stylus).
  - `padscore` — Wii Remote/Pro Controller input, if supported as a secondary input method.
  - `nsysnet` / BSD-style sockets — networking.
  - `nn::ac` — network/account configuration status (confirm the console actually has a network connection before making requests).
  - `sysapp` — for launching system applications/returning to the menu if needed.
  - `gx2` — graphics; likely used indirectly via SDL2 rather than directly (see §6).

**Important platform quirk:** Aroma intercepts the HOME button before it reaches homebrew applications — `VPAD_BUTTON_HOME` will not arrive in Cobalt's input handling. Do not build exit/pause flows that assume you can catch HOME; use `ProcUI`'s foreground/background/exit callbacks instead, and provide an in-app way to quit (e.g. a menu option or dedicated button combo).

## 4. Repository Structure

```
cobalt/
├── AGENTS.md                 # this file
├── README.md                 # human-facing project overview
├── Makefile                  # devkitPro build entry point
├── src/
│   ├── main.c / main.cpp     # entry point, ProcUI lifecycle
│   ├── app/                  # application state machine, screen management
│   ├── ui/                   # rendering, layout, TV + GamePad screen composition
│   ├── input/                # VPAD/padscore input handling
│   ├── net/                  # HTTP/TLS client, XRPC request plumbing
│   ├── atproto/              # ATProto lexicon types, session/auth, record (de)serialisation
│   ├── cache/                # local feed/thread/session cache (SD card storage)
│   └── util/                 # logging, error handling, shared helpers
├── assets/                   # fonts, icons, WUHB metadata (icon.png, meta.xml equivalent)
├── romfs/                    # bundled assets shipped inside the RPX/WUHB
├── tools/                    # helper scripts (packaging, deployment to SD/FTP)
├── tests/                    # host compile sweep + unit tests (see §10 and §13)
└── third_party/              # vendored or portlib-pinned dependencies
```

Keep `atproto/` platform-agnostic where realistically possible — it's the part most likely to be useful if a future project needs ATProto logic outside of Cobalt's UI/rendering layer.

## 5. UI & Interaction Model

- **Native look, not a web app in a window.** This is the point of building Cobalt as SDL2/WUT homebrew rather than the browser-applet approach `juxtaposition` takes (see §8): Cobalt should look and feel like it belongs on the Wii U, not like a website rendered on a TV. Concretely, that means matching the Wii U Menu's visual language rather than reaching for flat, web-influenced UI conventions:
  - **Rounded, glassy, slightly skeuomorphic tiles** rather than flat rectangles — the Wii U Menu's whole visual identity is soft-edged tile icons with subtle gradients/highlights and gentle drop shadows, not flat-color cards.
  - **Depth and motion over flatness:** tiles that scale/bounce slightly on focus, smooth slide transitions between screens, and a general sense of tactile responsiveness — closer to the Wii U Menu or Miiverse's native applet feel than to a typical flat mobile-app aesthetic.
  - **Typography:** the system uses Fontworks' Pop Happiness/Pop Joy typeface family for most in-OS UI text. Bundling a close-enough rounded, friendly sans font (rather than a generic system/web sans) will do more for "this feels native" than almost anything else — check licensing before bundling any Fontworks font itself, and have a fallback plan (see the Unicode note below) either way.
  - **Colour:** lean on the Wii U's characteristic blues/whites/light-grey palette as a baseline rather than importing Bluesky's own butterfly-blue web branding wholesale — Cobalt should read as "a Wii U app that happens to show Bluesky content," not "the Bluesky website with a Wii U wrapper."
  - This is a design *direction*, not a mandate to pixel-match the system UI exactly — deliberate departures for readability or the two-screen layout are fine, but they should read as intentional choices within a native aesthetic, not as leftover web-UI defaults.
- **TV screen (primary, when in use):** feed/timeline, thread view, profile view. This is what most users will be looking at during a TV-based session — optimise for readability at typical TV viewing distance, not phone-screen information density.
- **GamePad screen (secondary, or standalone):** best suited to compose (typing via GamePad's own on-screen or the Wii U's software keyboard swkbd), notifications, and quick navigation when paired with the TV, since it's held close and touch-capable. But the GamePad must also work as **the only screen** — Cobalt should support Off-TV Play the way many retail Wii U titles do (Nintendo's own term for this exact "whole game/app playable on the GamePad alone" feature), with a complete, self-sufficient UI on the GamePad for users who want to play with the TV off entirely. Technical specifics worth designing around from the start:
  - The GamePad's screen is a fixed 854×480 (FWVGA, 16:9), notably lower-resolution and a different aspect ratio's worth of usable pixel density than a typical 720p/1080p TV output — GamePad-only layouts need their own type scale and spacing, not the TV layout scaled down, or text will be uncomfortably small or UI elements uncomfortably cramped.
  - This is standard GX2 functionality, not a hack: GX2 supports separate render targets for the TV output and the DRC (GamePad) output in the same frame, so Cobalt can legitimately render two different layouts — full TV view and full GamePad view — from the same app state simultaneously, rather than mirroring one buffer to both screens. Community tools like SwapDRC exploit this same TV/DRC buffer separation from the outside (for games that didn't build in Off-TV Play); Cobalt should support both outputs properly at the source instead of relying on a buffer swap.
  - Practically: don't design any critical function as TV-screen-exclusive; every screen/view needs a real GamePad-native layout built for FWVGA, not just a cropped or scaled-down copy of the TV layout.
  - Treat the TV+GamePad dual-screen layout described above as one *mode*, and GamePad-only as a second, equally-supported mode — not a fallback or an afterthought bolted on later. Worth deciding early whether this is autodetected (e.g. no meaningful TV output present) or user-toggled, since it affects how the render/layout code is structured from the start — a toggle is simpler to build first and still lets a user choose GamePad-only even with a TV connected, which autodetection alone wouldn't cover.
- Support both GamePad touch input and a D-pad/button-based navigation path in every mode — some users play with a Pro Controller and no GamePad screen in view, others play GamePad-only with no separate controller at all.
- Lists scroll by touch drag as well as by D-pad: `cobalt_input_drag_list` (`src/input/input.c`, on Wolfram's `wf_drag` from `wolfram/drag.h`) moves a list's selection by the rows a finger has dragged, and every list screen calls it once after `cobalt_list_clamp`. `cobalt_input_tapped` is false for a drag, so a drag that ends on a row does not also select it. Do not write another tap-versus-drag test.
- Font rendering and text layout need to handle Unicode reasonably (display names, bios, and post content will include emoji and non-Latin scripts) — plan for this early rather than retrofitting; neither the Wii U's system font nor a bundled Pop-style font is guaranteed to cover every codepoint an ATProto post might contain, so plan a fallback/tofu strategy rather than assuming full coverage.

## 6. Networking & Rendering Stack

- **Rendering:** use the **SDL2 port for Wii U** (built on top of WUT, designed to be close to the Switch/PC SDL2 API) rather than hand-rolling GX2 calls, unless there's a specific, justified performance reason not to. This keeps the codebase more approachable and closer to patterns used in Channel Blue's contemporaries.
- **Networking:** the Wii U's native TLS support is dated and should not be trusted for talking to modern ATProto PDS/AppView endpoints over HTTPS. `devkitPro/wut-packages` confirms both **curl** and **mbedtls** are packaged for Wii U (`wiiu-curl`, `wiiu-mbedtls` via pacman) — use those rather than sourcing/porting TLS from scratch. curl-over-mbedtls is a reasonable default HTTP+TLS stack; confirm current package versions when setting up, since pinned versions in devkitPro's repo can lag upstream CVE fixes.
- **HTTP:** `curl` (confirmed packaged for Wii U, see above) is the sane default rather than hand-rolling HTTP framing on top of raw sockets.
- **JSON:** two real options, both plain ANSI C with no exotic dependencies, so both should build fine under devkitPPC:
  - **cJSON** — a full DOM-style parser/serialiser (parse into a tree, walk it, build responses the same way). Easier to work with for XRPC's fairly deep/nested response shapes, at the cost of allocating a full tree per response.
  - **jsmn** — a single-header, allocation-free tokenizer designed specifically for resource-limited/embedded targets. It doesn't build a tree; it hands back token boundaries into the original buffer, which suits the Wii U's more limited memory budget better, at the cost of writing more manual token-walking code yourself.
  - Given the Wii U isn't as memory-constrained as jsmn's typical microcontroller use case, cJSON's ergonomics are probably worth the extra allocation for a first pass — but if profiling later shows JSON parsing is a real memory/perf cost during feed scrolling, jsmn is the natural fallback. Don't commit to one without at least trying a representative XRPC response (e.g. `getTimeline`) through both.
  - Keep payload parsing defensive either way — a PDS or AppView response should never be able to crash the client.
- **XRPC basics to implement early:**
  - `com.atproto.server.createSession` / session refresh via app password (see §7 on auth, including the state of console OAuth).
  - `app.bsky.feed.getTimeline`, `app.bsky.feed.getPostThread` for reading.
  - `com.atproto.repo.createRecord` for posting (`app.bsky.feed.post`).
  - `app.bsky.notification.listNotifications`.
- Always check `nn::ac` network connection status before firing off requests, and fail gracefully (clear on-screen message, not a hang or crash) if the console has no network access.

## 7. Authentication

Cobalt supports two sign-in flows, and is gaining a third. They are separate parity rows (`docs/PARITY.md`); keep all working and none may regress another.

- **App password (legacy).** `com.atproto.server.createSession` through `wf_agent_login`, identifier and app password typed on Cobalt's own keyboard (§13). The session is stored encrypted on the SD card; "sign out" wipes it.
- **OAuth, through a hosted Wolfram OAuth node.** An empty password selects it (`src/app/signin.c`, `cobalt_session_run_oauth()` in `src/atproto/session_auth.c`). The service field then holds the node's URL. `run_oauth()` calls Wolfram's `wf_oauth_pair_run` (`wolfram/oauth_pairing.h`), which owns the begin/poll contract, the parsing and the loop; Cobalt supplies hooks that show the pairing URL and code, stop polling when the app quits, and sleep, then turns the node's bearer into a session and wipes the poll result. The node holds the OAuth session and DPoP key; the console keeps only the node's bearer token. The contract is Wolfram's `docs/oauth-node.md`.

- **OAuth on the console (cobalt#335, not yet working).** Handle only; the console makes the PKCE verifier and DPoP key, shows a QR code, takes the response from a relay or typed by hand, and keeps its own refresh token. Cobalt has the screens (`draw_waiting()` in `src/app/signin.c`), the worker flow (`src/atproto/session_auth.c`), the storage (session file version 2: the identity fields and the OAuth core's serialised session as one opaque `session_json`) and the scope list (`src/atproto/oauth_scope.c`, `docs/oauth-scopes.md`). **The integration point is `src/atproto/oauth_ops.h`**: the protocol is Wolfram's, nothing installs that table yet, and until something does the button is not shown. Only tests install it (a mock). Do not write PKCE, PAR, DPoP or token code in Cobalt to fill it.
- Start-up resume clears a saved sign-in only when the server refuses it. Keep it for no answer, 429, 408 and 5xx. `WF_ERR_HTTP` alone does not say which: read `wf_agent_session_http_status()` before tearing the agent down.
- A refresh token works once. It is saved through the persist callback before anything issued with it is used; `cobalt_session_publish()` must not overwrite an OAuth session. Sign-out revokes while the credentials are still on the card, then deletes them even if revoking failed.

Rules for all:

- Tokens, passwords, pairing URLs and pairing codes never reach the log, a screen other than the pairing screen, or a commit.
- Do not hand-write any of the pairing protocol in Cobalt. The method names must not appear in `src/`; `tools/check-shared-logic.sh` fails if they do.
- Do not describe OAuth as impossible or not planned anywhere. `tools/check-parity.sh` fails CI if the README or §12 does.

## 8. Templates & Reference Repos to Build On

**First and most obviously: evaluate Wolfram before building `atproto/` from scratch.** Wolfram is Ewan's own C SDK for AT Protocol — if its lexicon/session/record handling is portable C without hard dependencies on a desktop OS (POSIX threads, glibc-only APIs, dynamic linking assumptions that don't hold under devkitPPC's static-linking PowerPC toolchain), it may be a faster and more consistent path than reimplementing session handling, record types, and XRPC request shaping again from zero. Concretely, check early:
- What networking/TLS layer Wolfram assumes — if it's written against a desktop libcurl or a specific TLS library, confirm the same (or an equivalent) is available under WUT (see the curl/mbedtls note in §6) before assuming a clean drop-in.
- Whether it does any dynamic allocation patterns or threading assumptions that don't map cleanly onto the Wii U's more constrained environment.
- Whether it's tied to a JSON library that isn't portable to devkitPPC, in which case the JSON evaluation in §6 still applies to whatever glue code sits between Wolfram and Cobalt's UI layer.

If Wolfram turns out to need real adaptation work to build under devkitPPC, that's still likely worth doing rather than starting the ATProto logic fresh — it keeps lexicon/session logic consistent with the rest of Ewan's ATProto tooling rather than forking a third implementation. Don't assume either way without actually trying to compile it under the toolchain first.

**If Wolfram turns out to be incomplete for what Cobalt needs (missing lexicons, gaps in session/OAuth handling, etc.), the right move is to develop Wolfram itself alongside Cobalt, not fork or duplicate ATProto logic inside Cobalt's own tree.** Extending the shared SDK keeps Wolfram useful for other projects and avoids ending up with two divergent, half-correct ATProto implementations across Ewan's own codebase. When extending Wolfram, validate new lexicon/record/session handling against other established ATProto SDKs rather than working from the spec alone or guessing at edge cases — the lexicon docs don't always cover every real-world quirk (optional fields, error response shapes, pagination cursors) that a mature client implementation has already had to work out in practice:
- **`bluesky-social/atproto`** (TypeScript) — the canonical, Bluesky-PBC-maintained reference implementation, listed as the leading implementation on `atproto.com/sdks`. When in doubt about correct behaviour for a given lexicon or endpoint, this is the first place to check, even though it's a different language entirely — its type definitions and request/response handling reflect what the real network actually does, not just what the spec says it should do.
- **`ATProtoKit`** (Swift) — arguably the closest validation target to Wolfram in spirit: also a from-scratch, non-JS, native-platform client SDK (built for iOS/macOS) rather than a JS runtime wrapper. Worth comparing its approach to session handling, XRPC request shaping, and record types specifically, since it's already solved a lot of the "not the reference TS implementation, on a constrained-ish native platform" problems Wolfram will run into.
- **`bluesky-social/indigo`** (Go) and **`atrium`** (Rust) — both Bluesky/community-maintained implementations in compiled, statically-typed languages closer to C's own constraints than TypeScript is. Useful for cross-checking how a non-JS implementation handles things like CBOR/CAR encoding, DID resolution, or the repo/MST side of the protocol if Wolfram needs to go beyond basic XRPC read/write.
- When any of these disagree on behaviour not fully pinned down by the lexicon spec, treat the official TypeScript implementation as the tiebreaker, since it's the one the actual PDS/AppView implementations are built and tested against.

Beyond that, don't start the rest of the project from a blank Makefile either — there's enough of an ecosystem here to build on real starting points instead of reinventing the toolchain setup:

- **`devkitPro/wut`'s own `samples/` directory** — canonical, always-current "hello world" examples for both Makefile- and CMake-based WUT projects (`samples/cmake/helloworld` is the minimal CMake starting point referenced in WUT's own docs). This is the right base for getting a bare RPX booting and exiting cleanly before anything else is added.
- **SDL2 for Wii U** — note this has moved. `wiiu-sdl2` is **no longer** GaryOderNichts/SDL_mirror, whose newest Wii U branch (`wiiu-2.0.12`) was last touched in early 2021. devkitPro's package now builds **upstream SDL 2.32.10 plus a ~7,400-line Wii U patch** adding `src/video/wiiu`, `src/render/wiiu`, `src/thread/wiiu` and `src/audio/wiiu`. So Cobalt is on SDL 2.32, with a full GX2 render backend and real SDL threads — not 2.0.x.
- **`KarvinJ/wii-u-tetris`** — a small, complete SDL2 starter template for Wii U (requires WUT + SDL2 + `libromfs-wiiu`). Worth cloning and reading through even if none of its code is reused directly — it's a working example of the exact stack (WUT + SDL2 + romfs assets) Cobalt is planning to use, at a scale small enough to actually read end-to-end in one sitting.
- **`yawut/libromfs-wiiu`** — romfs implementation for bundling assets (fonts, icons) into the RPX/WUHB, referenced in §4's `romfs/` directory. Use this rather than hand-rolling asset loading from SD card paths.
- **`devkitPro/wut-packages`** — the actual package definitions for `SDL2`, `SDL2_image`, `SDL2_ttf`, `curl`, `mbedtls`, `physfs`, and more. Useful both as documentation of what's available via pacman and, if a package needs a patch or a newer version than what's currently released, as a reference for how these are built for the WUT toolchain.
- **`wiiu-fling`** (community pacman repo) — supplementary packages (`libiosuhax`, `libutils`, etc.) not yet upstreamed into devkitPro's own repos. Only reach for this if something's genuinely missing from the official devkitPro packages; prefer official packages where both exist, since fling occasionally ships "transitional" stopgap versions that get silently superseded.
- **hb-appstore, Fireplace-WiiU, WiiU-Shell** — cited by the WiiUBrew wiki as real-world apps built on WUT + SDL2. Useful as examples of a *shipped* app's project structure and packaging (WUHB metadata, icon conventions) rather than as code to lift from directly.
- **`PretendoNetwork/juxtaposition`** — worth knowing about, but it's a different kind of thing than the rest of this list, not a native-homebrew template. It's Pretendo's Miiverse server (Node/TypeScript, `apps/miiverse-api` + `apps/juxtaposition-ui`), built to be talked to by the Wii U's built-in browser applet over the console's old XML/AJAX-based web API — not code that runs as a native RPX on-console. It doesn't fit alongside SDL_mirror or wut samples as something to build Cobalt's client on top of. What it *is* useful for:
  - A concrete example of the alternative architecture Cobalt isn't taking: driving the Wii U's system browser against a custom backend, rather than a native homebrew app. Worth a skim if the native-SDL2 approach ever hits a wall serious enough to reconsider that tradeoff, but not a reason to switch given the goals in §1.
  - A real example of designing a modern backend that has to accommodate a genuinely old, fixed client-side web API it can't change — a constraint-shaped-by-legacy-console problem, which is at least thematically close to what Cobalt's `atproto/` and `net/` layers deal with (working within XRPC as specified, not free to invent a nicer protocol).
  - Its monorepo shape (`apps/`, `packages/`, `migrations/`) is a reasonable reference if Cobalt ever grows a companion server component, but that's speculative — nothing in the current plan calls for one.

When setting up the initial project skeleton, start from the WUT sample's CMake/Makefile structure, then layer in SDL2 (SDL_mirror) and romfs (libromfs-wiiu) the way `wii-u-tetris` demonstrates, rather than assembling the build system from scratch by trial and error.

## 9. Coding Conventions

- Language: C-first, with C++ acceptable where it meaningfully reduces boilerplate (especially RAII for WUT resource cleanup). Keep C translation units under the existing `src/` module tree and place new C++ translation units only in top-level `cpp/`; the Makefile keeps `SOURCES` and `CPPSOURCES` separate. Don't mix idioms gratuitously within a single file.
- Match the WUT ecosystem's general style: snake_case for functions/variables, explicit resource cleanup (`OSScreen`/GX2/SDL objects freed on every exit path, including error paths — the Wii U does not forgive a leaked GX2 context the way a desktop OS forgives a leaked file handle).
- Every `ProcUI` foreground/background transition must be handled — don't assume the app stays foregrounded for its whole lifetime; the OS can background it (e.g. HOME menu overlays even though the button press itself isn't delivered to the app the same way).
- Log liberally during development (to console via any available debug output, or to a log file on SD) since on-device debugging is much harder than on a desktop target. Strip or gate verbose logging behind a debug build flag before release builds.
- No dynamic memory allocation inside per-frame render/input loops where avoidable — allocate once, reuse buffers. The Wii U's memory model is more forgiving than the Wii's but still nowhere near desktop-class.

### Commits

Cobalt follows the same commit conventions as Wolfram (see that repo's `CONTRIBUTING.md`), so the two read as one body of work rather than two houses' styles:

- **`type(scope): description`.** Types in use across both repos: `feat`, `fix`, `docs`, `test`, `refactor`, `style`, `build`, `chore`. The scope is the module — `atproto`, `ui`, `app`, `net`, `cache`, `util`, `input`, `build`, `tests` — and is dropped when a change genuinely spans the repo (`docs: …`, `chore: …`). Description in lowercase, imperative, no trailing full stop.
- **Keep each commit to one module or concern**, on a feature branch.
- **Honest attribution.** Commit trailers must accurately reflect who/what did the work — a `Co-Authored-By:`, `Claude-Session:`, or `Generated with …` trailer is fine when an AI agent materially contributed, and human co-authors get the standard `Co-authored-by:` trailer too. Don't add trailers for contributors who weren't involved, and don't strip real ones — check the message reflects reality before committing.

## 10. Testing & Verification

- **Cemu first, real hardware for acceptance.** Cemu is available and should be used to catch crashes/hangs/layout mistakes and to take UI screenshots cheaply before a hardware pass — but a milestone isn't done until it's confirmed on Ewan's real Wii U via SD card or Aroma's FTP server: no crashes/hangs on launch, feed load, thread view, and compose directly on console.
- Cemu is a real net-positive over "no emulator," but its GX2/timing/networking emulation is not 1:1 with hardware — treat a Cemu pass as raising confidence, not as proof, for anything console-timing- or networking-sensitive. Favour smaller, more frequent real-hardware passes over large batches of Cemu-only-verified changes.
- Networking behaviour must still be verified on real hardware as a matter of course — Cemu's `nsysnet`/curl/mbedTLS emulation is not guaranteed to match the console's.
- **Cemu without `otp.bin`/`seeprom.bin` cannot go online at all** ("No otp.bin found. Online mode cannot be used" in Cemu's log — confirmed by actually launching `cobalt.wuhb` in Cemu, which hung indefinitely on the loading screen: `nn::ac`'s network-connection check per §6/§9 has nothing to observe and never resolves). Without those console-key dumps configured in Cemu, expect Cobalt to hang at the network-availability gate before rendering anything — this is not a Cobalt bug, and is not on its own evidence that a change broke something. Anything past that gate (feed load, thread view, compose, notifications) needs either those keys configured in Cemu, or a real-hardware pass.
- There is no unit-testing framework standard to this ecosystem; prioritise integration-level manual test passes over trying to force a desktop-style test suite onto platform-specific code. Pure-logic code (ATProto record parsing, cache logic) *can* reasonably be unit tested if extracted into platform-independent files — do this where practical, since it's the one part of the codebase that can be tested off-console.
- **A `wuhb` job failing with `403` from `pkg.devkitpro.org` is infrastructure, not code.** That job's "Install extra dependencies" step used to run `dkp-pacman -Sy`, which fetches the devkitPro package databases (`dkp-libs.db`, `dkp-linux.db`), before any Cobalt source is compiled. When that fetch 403s, the job fails having built nothing, after exhausting the retries added in #123. `host-tests` passing in the same run is the tell. Re-run the failed job (`gh run rerun <id> --failed`) instead of changing code — seen 2026-10-03 on #118 while #117 and #119 packaged normally in the same window.

  **The 403 is now survived rather than retried.** It was hit three times in four runs on 2026-10-05, so the step no longer treats a failed *refresh* as fatal: pacman installs from the database files already in the image, so it falls back to a no-refresh install and then **verifies** every package is present, failing with a named list if one is not. Three properties matter and should be preserved if that step is ever rewritten:

  - **A failed refresh is not a failed install.** Only `pacman -Q` knows whether the build's dependencies are actually there. pacman's own exit status conflates "could not reach the mirror" with "the package you asked for does not exist", and those need opposite responses.
  - **The verification is not optional.** Treated as belt-and-braces, it is the reason this cannot silently repeat the v0.4.0 failure, where a missing library compiled the whole protocol layer out. It is the same discipline as the `Verify Wolfram is linked` step.
  - **More retries would not have helped.** The loop added in #123 was already spending ~2 minutes on backoff to fail a failure that resolves in two seconds; the 403 is not transient enough within a job to be worth retrying, and it is upstream of this repo entirely.

## 11. Known Constraints & Risks

- **Legal/distribution grey area:** Wii U homebrew requires the end user to have already exploited their own console; Cobalt itself doesn't need to (and must not) include or facilitate that exploit. Keep the README's setup instructions scoped to "assuming you already have Aroma installed."
- **TLS/crypto library availability:** confirm early which TLS portlib is realistically usable, since this gates all networking work. Don't build extensive networking code against an assumed library without confirming it builds and actually completes a TLS handshake against a real ATProto endpoint first.
- **OAuth needs a node (see §7):** accounts that cannot use an app password can sign in only through a hosted Wolfram OAuth node, which someone has to run. Say so in the README rather than implying the console does OAuth itself.
- **Text input ergonomics:** composing a post via the Wii U software keyboard is slow. Consider whether a companion approach (e.g. drafting via GamePad touch keyboard, which is generally faster than the swkbd overlay) is worth prioritising early.
- **Small homebrew community:** fewer reference implementations to lean on than, say, 3DS homebrew. Budget extra time for reverse-engineering-adjacent debugging against WiiUBrew wiki documentation, which is itself community-maintained and occasionally incomplete.

## 12. Suggested Build Order

1. Bare WUT + SDL2 "hello world" that boots on the real Wii U, handles ProcUI lifecycle correctly, and exits cleanly.
2. Networking spike: confirm TLS handshake + a successful `com.atproto.server.createSession` call against a real PDS, logged to screen/SD — before any UI work depends on it.
3. Minimal timeline view: fetch and render a plain-text timeline (no images, no rich formatting) on the TV screen.
4. GamePad integration: build both the TV+GamePad paired layout and the standalone GamePad-only (Off-TV Play) layout together, since neither should be an afterthought bolted onto the other — see §5.
5. Session persistence, sign-out, error states (no network, expired session, rate limiting).
6. Rich rendering: avatars/embedded images, link cards, thread view.
7. Notifications.
8. Packaging polish: WUHB icon/metadata, README, release build flags.

Treat steps 1–2 as blocking for everything else — if networking doesn't reliably work on real hardware, nothing downstream matters yet.

**Where this stands:** Ewan reports Cobalt installed and running on his Wii U with the core Bluesky workflow usable end to end (README "Status", his commit 1727b3c, 2026-10-05). That owner report is the hardware status; it wins over anything older in this file. It is a statement about the core workflow as of that commit, not a per-feature acceptance record: features added since (the updater, the first-run seed screen, and anything later) have only host and CI coverage until Ewan says otherwise, and every PR must keep saying exactly which it is. Hardware results arrive from Ewan only; open console checks are tracked in issues labelled `needs-owner` (#24, #139).

Step 4 (the GamePad/Off-TV split) was satisfied structurally from the start rather than as a later step: every screen lays itself out per surface.

The two-screen *division of work* is one flag, not a second set of screens. `cobalt_render_set_role()` marks the surface it is drawing for — `READER` on the TV, `REMOTE` on the GamePad in TV + GamePad play, `FULL` on a GamePad that is the whole app — and screens ask `cobalt_render_reader()` / `cobalt_render_remote()`. In split play the TV keeps the full reading layout and the GamePad is the remote: postcards lose their media and keep one line (`src/ui/postcard.c`), conversation bubbles are one line, and a screen with a keyboard shows its draft on the TV at reading size (`cobalt_draw_typing_panel()`) since the keys are on the pad. Off-TV play sets `FULL`, which is the same code with nothing trimmed — that is why there is no cut-down GamePad mode to keep in step.

### What the toolchain actually offers

Checked against the `wut-packages` and `pacman-packages` PKGBUILDs rather than assumed. Anything outside `wiiu-*` ∪ `ppc-*` has to be vendored as source that builds for `-mcpu=750` newlib with no dynamic loader.

- **Images are viable.** `wiiu-sdl2_image` 2.6.3 links libjpeg-turbo, libpng, libwebp and giflib statically (`--disable-*-shared`, which is required — there is no `dlopen`). `IMG_Load_RW(SDL_RWFromMem(...))` decodes straight from a downloaded buffer, which is exactly what `fortheusers/chesto` does on this platform in production. TIFF, JPEG-XL and AVIF are off. Prefer this over vendoring stb_image: libjpeg-turbo is faster and far more robust on truncated or hostile input, which matters when decoding bytes off the network.
- **No `sqlite3` portlib exists**, for Wii U or ppc. A local cache means vendoring the amalgamation and supplying a VFS.
- **No `libxml2`** either; `ppc-libexpat`, `ppc-mxml` and `ppc-tinyxml2` are there.
- **`wiiu-curl` is built `--disable-ipv6 --disable-threaded-resolver --disable-pthreads`.** So: no IPv6, and DNS resolution is synchronous inside the request — another reason network calls belong on the worker thread.

**C++ is fully available**, and the constraints Cobalt assumed are not real ones. devkitPPC r50 ships gcc 16.1.0 configured `--enable-languages=c,c++ --enable-threads=posix --enable-libstdcxx-time=yes`, with no exception or RTTI disabling; `wut.ld` explicitly keeps `.eh_frame` and `.gcc_except_table`. `std::thread`/`std::mutex` are real, not stubs — devkitPro's newlib routes `pthread_create` to a hook that wut implements on `OSCreateThread`. The `-fno-exceptions -fno-rtti` in the Makefile is a legitimate *binary size* choice, not a correctness one; decide it deliberately. Two things to know: `--disable-libstdcxx-verbose` means an uncaught exception terminates without a useful message, and `--disable-__cxa_atexit` weakens cross-TU static destruction order, so avoid non-trivial global destructors.

**C# / .NET is not possible.** Mono's PowerPC support covers Wii and PS3, never Wii U; modern .NET has never supported 32-bit big-endian PowerPC at all. Do not spend time on it.

**Text shaping is better than assumed, with three real gaps.** `wiiu-sdl2_ttf` *is* built against `ppc-harfbuzz` (the PKGBUILD passes `--disable-harfbuzz-builtin`, not `--disable-harfbuzz`), so intra-run GSUB/GPOS shaping works. But SDL_ttf sets one script and direction for a whole string, does no BiDi (`ppc-libfribidi` is available if needed), and does no font fallback — one `TTF_Font` is one face, so a missing glyph is `.notdef`. Mixed CJK/Latin/emoji therefore needs a run-segmenter in Cobalt. Colour emoji via a CBDT font works, with the catch that such faces are non-scalable and `ptsize` becomes a strike *index*; COLRv1 does not, since SDL_ttf never walks the paint graph.

### Parity with `bluesky-social/social-app`

The stated goal is to go as far as the hardware allows. The full matrix, with what is done and what has an issue, is `docs/PARITY.md`. These rows are declined and should not be attempted without new evidence:

| Declined | Why |
|---|---|
| Video | No decoder, and no realistic path to one at Espresso's clock |
| Push notifications | No service the console can register with |
| GIFs / animated media | Same decode problem as video, plus per-frame budget |

Reachable, in rough order of value: ~~images and avatars~~ (done — see §13), ~~profiles~~ (done), ~~post images and link cards~~ (done — see §13), ~~mutes and blocks~~ (done — see §13), ~~search~~ (done, actor search only — see §13), ~~custom feeds~~ (done, one hardcoded feed only — see §13), ~~lists~~ (done, browse-only — see §13), ~~threadgates~~ (done, following/mentioned/nobody only — see §13). Everything protocol-shaped for these already exists in Wolfram; the work is Cobalt-side. This completes the roadmap list this section originally set out — see §13 for what to reach for next.

**Language policy.** Cobalt may use C++ where it earns its place — RAII around a resource with a manual free/close (mbedTLS contexts, SDL surfaces/textures, file handles), and state-management code where it meaningfully cuts boilerplate over the equivalent hand-rolled C. It is not a rewrite target: existing C modules that work and are tested stay C unless a specific change is touching them anyway, since a wholesale port is a large, separate undertaking with its own review burden, not something to fold into an unrelated feature commit. Wolfram itself stays **C only** — it is the shared SDK across Ewan's ATProto work and its portability is the point (§9 there is explicit about this) — but consuming Wolfram from C++ is exactly what its `wolfram-cpp` layer (`cpp/wolfram-cpp/`, `WOLFRAM_BUILD_CPP=ON`) is for: header-only RAII handles (`unique_handle<T, Free>`) generated from Wolfram's own `wf_*_free` ownership contracts, plus `wf_status` → `std::error_code`. Cobalt does not consume it today — every `wf_agent_*`/`wf_*_free` call site in `atproto/` is hand-paired C — but it is the natural place to reach for it in new Wolfram-facing code, rather than another hand-rolled cleanup path.

C# was considered and ruled out; see "C# / .NET is not possible" above.

**External C++ libraries.** Checked against `devkitPro/pacman-packages`'s `ppc/` tree (devkitPPC, so Wii/Wii U/GameCube-wide) and `devkitPro/wut-packages` (Wii U-specific overlays: `SDL2*`, `curl`, `mbedtls`, `physfs`, `wut`) rather than assumed, the same standard §12 already holds "What the toolchain actually offers" to. Nothing in either list earns its place against Cobalt's current or near-term roadmap (search, custom feeds, lists, mutes/blocks, threadgates — all protocol-plus-UI work against Wolfram and SDL, needing no new library) enough to justify the binary size and packaging cost of an additional static dependency:

- `glm` (header-only vector/matrix math, C++) is the one worth remembering if a future screen needs real 2D transforms (rotation, scaling animations) beyond the axis-aligned rects everything currently draws — not worth pulling in speculatively.
- `libfribidi` (C) was already flagged in §12 for the BiDi gap SDL_ttf doesn't cover; still un-vendored, still the right answer when mixed-direction script text is tackled.
- `json-cpp`, `jansson`, `yaml_cpp`, `libzip`, `box2d`, `ode`, `lua51` were checked and don't fit anything on the roadmap: JSON is already cJSON via Wolfram, there is no YAML config, no archive format to unpack, and no physics or scripting surface in a Bluesky client.

---

## 13. Decisions Already Made (keep this current)

Findings and choices settled in the code. Where these contradict an earlier section, these win — the earlier text describes the plan, this describes what was actually built.

### SDL2 owns ProcUI — do not drive it yourself

The Wii U SDL2 port drives ProcUI internally: `WIIU_VideoInit` calls `ProcUIInitEx` and registers the save/acquire/release callbacks, `WIIU_PumpEvents` calls `ProcUIProcessMessages` and turns the result into `SDL_QUIT` and the `SDL_APP_*` lifecycle events, and `WIIU_VideoQuit` calls `ProcUIShutdown`. (Verified against the symbols in `libSDL2.a`'s `SDL_wiiuvideo.o`.)

So Cobalt must **not** call `ProcUIInit`/`ProcUIProcessMessages`/`ProcUIShutdown`. Two consumers of one message queue means whichever loop runs first eats the foreground-release notifications the other needs — a fast route to an app that will not return to the Wii U Menu. §9's "handle every foreground/background transition" is satisfied by handling `SDL_APP_WILLENTERBACKGROUND` / `SDL_APP_DIDENTERFOREGROUND` in `src/main.c`. Textures do not survive a foreground release, so the text caches are flushed on re-acquire.

### wut owns nn::ac — do not initialise or finalise it

`__init_wut_socket` (linked in as soon as anything references sockets, which curl does) runs `socket_lib_init()`, `AddDevice()`, `ACInitialize()` and `ACConnectAsync()`. `__fini_wut_socket` calls `ACClose()` and `ACFinalize()` at exit.

`src/net/net.c` therefore only *queries* AC and uses synchronous `ACConnect()` as a fallback for wut's async connect not having landed yet. Calling `ACInitialize`/`ACFinalize` here would double-finalize against wut's own teardown.

### Wolfram is in, and its Wii U support was built out here

§8's question is settled: Wolfram is used, not reimplemented. Its Wii U support was a stub and has been filled in (in the Wolfram repo, not forked into Cobalt):

- `src/platform/wiiu_platform.c` returned `WF_ERR_NOT_IMPLEMENTED`, a NULL mutex allocator and a clock stuck at 0. Now implemented against `coreinit` `OSMutex` and `OSGetTime`.
- Wolfram lumped every console into one "embedded" bucket and routed the Wii U through the hand-rolled socket/TLS transport, which depends on libogc's `net_*` API. The Wii U has a real libcurl portlib, so it now uses the same curl transport as desktop — which is also what §6 already called for.
- `.devdeps/wiiu.cmake` passed `-mwiiu`, which devkitPPC's gcc does not accept; it now delegates to devkitPro's own `WiiU.cmake`.

Build Wolfram before Cobalt; the Makefile picks it up automatically from `../wolfram/build-wiiu` and defines `COBALT_HAS_WOLFRAM`. Without it Cobalt still builds and boots, and the diagnostics screen says the SDK is absent. Everything protocol-shaped goes behind `src/atproto/`.

### Build numbers and version stamping

Every Cobalt build carries three stamped values: `COBALT_BUILD_COMMIT` (the git describe string, falling back to the short SHA), `COBALT_BUILD_NUMBER` (the sequential commit count from `git rev-list --count HEAD`), and `COBALT_BUILD_DATE` (ISO date). These are generated by `make buildinfo` into `src/util/buildinfo_gen.h` (gitignored) and displayed on the diagnostics screen.

A release must never ship without these values present. The build number is the primary build identifier alongside the semantic version — if the commit SHAs are not being recorded (e.g. a CI that discards them), the 6-character short SHA in `COBALT_BUILD_COMMIT` is the fallback.

### Wolfram is required for release builds

Cobalt's Makefile emits a loud  on plain `make` when Wolfram is absent, but `make bundle` hard-fails. A release build without Wolfram is not a supported configuration: every ATProto call fails silently at runtime, and the resulting `.wuhb` is indistinguishable from a working build until a user tries to sign in. `tools/publish.sh` and CI both verify `libwolfram.a` in the linker map before publishing. Do not bypass these checks.

### The Wii U has no usable CSPRNG — everything unpredictable fails closed

devkitPro's mbedTLS for Wii U does define `mbedtls_hardware_poll`, so seeding a DRBG from it compiles and runs. The package source (`wut-packages/mbedtls/mbedtls-2.28.8.patch`) shows it is, per byte:

```c
srand(OSGetSystemTick());
output[i] = rand() & 0xff;
```

and the `PKGBUILD` enables `MBEDTLS_NO_PLATFORM_ENTROPY`, so that is the **only** source in the pool — nothing sits behind it. Every draw from `mbedtls_entropy_func()` on this console is a function of the tick counter.

It also cannot be replaced at link time. The patch puts the function in `library/entropy.c`, the same translation unit that registers it in `mbedtls_entropy_init()`, so a competing definition collides and `ld --wrap` does not redirect an intra-unit reference. This was checked before designing around it.

Three consumers were affected, and all three now fail closed:

- **Wolfram's P-256 signing and key generation.** Wolfram already refuses this class of entropy on the Wii; `src/crypto/wiiu_random.c` does the same on Wii U until the application provisions 64 real bytes via `wf_wiiu_set_entropy_seed()`.
- **libcurl's TLS handshake** — client randoms and ephemeral key agreement for every HTTPS request. curl holds its own mbedTLS entropy context, so Wolfram's seed did not reach it. Fixed via `wf_xrpc_client_set_tls_rng()` (added to Wolfram for this), which installs `CURLOPT_SSL_CTX_FUNCTION` and calls `mbedtls_ssl_conf_rng()` on the config curl hands the callback. curl runs that callback after its own `mbedtls_ssl_conf_rng()` and before `mbedtls_ssl_setup()`, so ours covers the whole handshake — verified against curl 8.7.1, which is what `wiiu-curl` ships.
- **The credential store's device key and CTR nonces** (`src/cache/session_store.c`). A device key drawn from the tick counter is recoverable from the console's uptime when the file was created, and a repeated CTR nonce leaks the XOR of two saved sessions.

All three draw from one seed file. `src/util/rng.c` is Cobalt's own CTR-DRBG, seeded from it and never from `mbedtls_entropy_func()`; `provision_entropy()` in `src/atproto/atproto.c` seeds both it and Wolfram, then rotates.

**First-run seed from touch input.** A `.wuhb` installed from a GitHub release or the Homebrew App Store has no `entropy.bin`, and a seed inside the download would be the same for every console. So when the file is absent, `cobalt_app_create` opens the Set up screen (`src/app/entropyview.c`) and the person scribbles on the GamePad. `src/util/entropy_gather.c` hashes touch positions and tick timing, credits a sample only per 4 pixels of movement, and needs 400 samples across 48 distinct 32x32 panel cells, so one-spot scribbling does not count. Device bytes (tick counter, time) are mixed in but earn no credit. It then saves the seed and asks for a restart, rather than starting the generators a second time mid-run. Rules: never log seed bytes; never replace a damaged (wrong-size) file silently, only create one when the file is absent; do not claim an entropy figure, because the amount a stroke carries on this panel has not been measured, and `make bundle` stays the preferred way. A seed file that already exists is never touched by this path.

Consequences to design around:
- **A missing seed disables networking.** This is a deliberate change from the earlier "not fatal" position, which was written believing curl's TLS was independent of the seed — it is not. `cobalt_session_init()` reports a `no entropy seed` blocker and the sign-in screen refuses. If a seed loads but provisioning does not finish, the app's generator is shut down and the blocker is `seed setup failed`. Cobalt could complete a handshake in that state and it would look entirely normal to the user, which is exactly why it must not.
- **Seed provisioning follows Channel Blue** rather than inventing a second scheme. `make bundle` writes a new 64-byte seed with `openssl rand`, each time it runs, into `dist/wiiu/apps/cobalt/entropy.bin`; the app reads it from `sd:/wiiu/apps/cobalt/entropy.bin` and on every boot does load → seed both DRBGs → rotate → save → commit. The load hashes the file with the console's clock and tick counter (`cobalt_entropy_seed_begin`), so each start has its own working seed (this does not replace rotation); the clock adds no entropy and never stands in for a missing file. The ordering is load-bearing: both DRBGs are deterministic, so booting twice on one seed regenerates identical key material *and* identical TLS client randoms, and the commit is withheld unless the replacement actually reached the card.
- The seed is **not distributable**. One per installation; `.gitignore` blocks `entropy.bin` and `dist/`.
- **Cobalt now requires a Wolfram with `wf_xrpc_client_set_tls_rng()`.** An older checkout will fail to compile rather than silently building without the fix, which is the right way round.
- **Worth reporting upstream.** The poll affects every Wii U homebrew using mbedTLS, not just Cobalt. No devkitPro issue for it was found. An honest upstream fix may have to be "fail" rather than "return tick bytes", since no PowerPC-reachable hardware RNG is documented for this console — IOSU gatekeeps the crypto hardware. Note that is *not found*, not *proven absent*; the WiiUBrew `/dev/crypto` page could not be read while checking.

### Updates: the store's job, not Cobalt's

Cobalt has no updater, and Home has no Updates entry. `src/app/update.c`, `src/update/selfupdate.c` and `src/util/wuhb.c` are deleted; the last of those existed only to release the running bundle's mount so a new file could be renamed over it. Aroma holds a running `.wuhb`'s content mounted for the life of the process (V10lator/NUSspli#24), so replacing the running file was always the awkward half of the feature, and the store does the same job from a `version` bump.

- Updates are the Homebrew App Store's, and routine releases need nothing from this repository: the store's own automation keeps `packages/Cobalt` in step with each release (on 2026-10-23 it bumped it from 0.11.1 to 0.12.0 by itself, setting `version`, the versioned `update` URL and the `changelog` from the release notes). It copies `info.details` forward unchanged, so the store still advertises the Updates screen this repository no longer has; only a re-submission changes that. docs/homebrew-app-store.md has the commit-level detail.
- Do not wire an in-app updater back up without the owner deciding to. It was removed on purpose, and hardware issue #139, which asked for a console pass of the replacement, is closed because the path it tested is gone.
- No release manifest either. `update.json`, the `update.json.sig` detached signature, the `sign-release` workflow that made it, `tools/make-update-manifest.sh` and the `src/update/update_key.h` public key it was verified against are all deleted; `tools/publish.sh` attaches the `.wuhb` and its `.sha256` and nothing else. Older releases still carry a manifest and a signature on GitHub — leave them, they are history. The `UPDATE_SIGNING_KEY` repository secret has no user now and can be removed in repository settings.
- `src/util/entropy_gather.c` still uses Wolfram's SHA-256 from `wolfram/update.h`, so `tests/Makefile` still compiles `wolfram/src/update/update_core.c`. The manifest, Ed25519 and signature sources went with the updater.
- The unit tests no longer take a release manifest on the command line, so `make -C tests check` runs the binary with the scratch directory alone.

### Shared logic lives in Wolfram

Protocol, OAuth, moderation, parsing, muted words, pagination of protocol results and the update manifest belong in Wolfram. Cobalt keeps platform UI, input and storage. The audit is cobalt#142; what it found and where each item stands:

- **Muted words.** `cobalt_prefs_text_is_muted` calls `wf_mod_match_mute_words`. Do not reintroduce a matcher. Matching tests live in `tests/e2e_main.c`, because the unit binary has no SDK; without Wolfram the function returns false (there is no network to filter either).
- **OAuth pairing.** Wolfram's `wf_oauth_pair_run`; Cobalt keeps only the hooks and the session hand-off (cobalt#136).
- **Update manifest, semver, SHA-256.** `wolfram/update.h` (wolfram#106, Wolfram v0.27.0). Cobalt's copy is deleted; the guard fails if SHA-256 or semver comparison grows back.
- **Time formatting.** `wolfram/time.h` (`wf_time_parse_rfc3339`, `wf_time_format_rfc3339`, `wf_time_relative`). Cobalt keeps only the clock, in `src/util/clock.c`; the guard fails if a civil-date conversion grows back.
- **Muted words.** `wolfram/muted_words.h` (`wf_muted_list`, v0.31.0). `src/atproto/prefs.c` holds the list and the hide-reposts rule and applies both to a feed. A word can spare followed accounts, so pass the post's `following_author` to `wf_muted_list_match`; a new path that builds a post for a filtered feed must set it.
- **List navigation.** Not Wolfram's (it is input and drawing), but shared by every scrolling screen in `src/ui/listnav.c`: selection, scroll, the follow-the-selection rule and the touch hit rectangles. A list screen embeds a `cobalt_listnav`, calls `cobalt_listnav_move` first and `cobalt_listnav_follow` last in its update, and brackets its draw loop with `cobalt_listnav_draw_*`. Do not copy that block into a new screen (cobalt#185).
- **Image attachments.** `wolfram/attach.h` (v0.33.0): the type and size filter, the folder scan and the upload to an image embed. `src/app/compose.c` only draws the picker; the guard fails if the MIME mapping grows back.
- **Reply gates.** `wf_agent_set_reply_gate` (`wolfram/threadgate_postgate.h`, v0.34.0); `apply_reply_gate` in `session_post.c` only logs a failure.
- **Saved feeds.** `wf_agent_get_saved_feeds` (`wolfram/saved_feeds.h`, v0.35.0); `cobalt_session_run_saved_feeds` only copies the result.
- **Profile tabs.** `wolfram/profile_tab.h` (v0.37.0): names, filters, cycle and the fetch.
- **Groups.** `wolfram/chat_group.h` decides whether a convo is a group, builds a join link's `https://bsky.app/chat/<code>` URL and names its enabled state; `wf_agent_chat_resolve_member_list` (`wolfram/chat_typed.h`) splits, validates, resolves and de-duplicates the member list a person types. `src/atproto/chat.c` only copies their results into the fixed buffers a screen draws, so do not re-derive the group kind, the URL or the member list locally.
- **Failure kinds.** `wolfram/failure.h`; `cobalt_session_describe_failure` in `session.c` only chooses the wording.

`tools/check-shared-logic.sh` (CI job `shared-logic`) fails if the old matcher grows back or the pairing method names appear in `src/` at all. Its self-test has a deliberate violation per rule. When Wolfram takes something over, delete the local copy and tighten the allow-list in the same PR.

### Homebrew App Store listing

The listing is `tools/make-hbas-listing.py` output, validated by `tools/check-hbas-listing.py` (self-test breaks each rule), built by the `host-tests` job and uploaded as the `hbas-listing` artifact. It is not what keeps the store current: the store's own automation does that from each release, so `tools/make-hbas-listing.py` output is only pushed by a submission. Everything about it is in `docs/homebrew-app-store.md`, including what could not be verified (upstream's `pkgbuild.json` format is a documented TODO, categories and image sizes were taken from an existing package).

- Never submit it. The pull request is made in the owner's name on `fortheusers/wiiu-hbas-repo`; the owner runs `tools/submit-hbas.sh` (needs-owner issue). Do not edit that script to push anywhere else, and never run it.
- The `update` asset URL and `dest` are fixed by the check to the release layout and `/wiiu/apps/cobalt.wuhb`. If `tools/publish.sh`'s asset names change, change the generator, the check and its self-test together: the store downloads `.../v<version>/cobalt-<version>.wuhb`, so any other name makes a store install 404. `tools/check-release-layout.py` (CI job `host-tests`, its own self-test breaks each rule) fails when the four files that name that asset stop agreeing.
- The package never carries `entropy.bin`: a shipped seed is identical on every console. First-run seeding (section 13) is what makes a store install usable, so it must keep working.
- The store's automation is what moves a release onto the store; do not add a step to the release process for it, and do not run `tools/submit-hbas.sh` for a routine release. It is for the first listing and for changing the metadata the automation copies forward (`details`, the icon, the banner, the screenshots).

### The user guide

`docs/guide.md` is written from the code (`src/app/*.c`), one section per screen. Its screenshots come from `tools/make-guide-images.py` (host snapshot renderer, fixture data, TV frames); regenerate them with `make -C tests snapshot` then the script when a screen changes visibly. `tools/check-guide.py` (with a self-test) fails CI if an image is missing or a Home menu entry is not mentioned. When you change a button binding, change the guide in the same PR; nothing checks the binding text. The snapshot harness registers `getProfile`/`getAuthorFeed` on the mock and asserts `cobalt_app_screen(g_app) == COBALT_SCREEN_PROFILE` before `shoot("profile")`, so the `profile` frame is a real profile and the guide shows one (cobalt#166).

### Assets and font

`assets/` artwork is generated, not hand-drawn: `python3 tools/gen_assets.py` writes the 128×128 icon and both splash screens from a palette defined in that script (stdlib only — no Pillow or ImageMagick needed). Regenerate after a palette change rather than editing the PNGs.

**One mark, one generator.** The mark is a cut stone (cobalt is a mineral), defined once as outlines and facet lines in `tools/gen_assets.py` and rasterised on a grid of 3×5-unit cells. The same script writes `docs/logo.svg` (the README logo, in the stack's shared style: 294 units wide, `<rect>` runs, one `.logo` class, `#15803d` light and `#4ade80` dark, `role="img"`, `aria-label`) and draws the icon and both splashes from that grid. Do not edit `docs/logo.svg` or the PNGs by hand, and do not draw a second mark. `assets/icon.png` and the splash screens stay as separate files because wuhbtool needs those exact PNG sizes and they use the Wii U blue palette, not the README's green; the decision is to keep them as platform assets that carry the same shape. The subject is deliberately not an animal or a computer: Wolfram is a wolf, MetalBear a bear, Indigo a bunting, Platinum a Macintosh.

`romfs/font.ttf` is **M PLUS Rounded 1c Medium** (OFL-1.1, text in `romfs/OFL.txt`): a rounded face close to the Wii U menu's, with Japanese built in. Cobalt uses bundled fonts only, never the console's system fonts. `romfs/fallback.ttf` is Noto Emoji (monochrome, OFL-1.1) and covers codepoints it lacks (emoji); see `romfs/FONTS.md`.

### Asset paths are probed, not assumed

`src/util/paths.c` probes candidate content roots for a `content.marker` sentinel and logs every probe, so a failure to find assets on hardware shows up as an explicit list of what was tried rather than a bare "font load failed". `/vol/content` (WUHB) and the SD app directory (bare RPX) are both covered.

### Logging

`src/util/log.c` fans out to every sink wut offers — Cafe OS, UDP on port 4405, Aroma's LoggingModule, and `sd:/wiiu/apps/cobalt/cobalt.log` (flushed per line so it survives a hang). Given there is no emulator, `nc -ul 4405` from a PC on the same LAN is the fastest debug loop available.

### The trust store is fetched at build time, not committed

devkitPro's `wiiu-curl` is built against mbedTLS and the Wii U has no system certificate store behind it, so without an explicit `CURLOPT_CAINFO` every HTTPS request fails verification. This is the first thing that blocks §12's step 2, and it is not obvious from the failure: curl reports it as a connection error, which reads as a network problem.

`make` therefore runs `tools/fetch_cacert.sh` into `romfs/cacert.pem`, and `src/atproto/session.c` hands that path to `wf_xrpc_client_set_ca_bundle()`. The bundle is git-ignored on purpose — the Mozilla set expires, and a stale copy committed to the repo would fail on console months later looking like a network bug. `make cacert` forces a refresh. An offline build is not a hard failure: it produces a working RPX that simply cannot reach a PDS, and the diagnostics screen reports the trust store as missing.

`tools/publish.sh` always fetches the store from curl.se before it makes the tag, so a failed fetch stops the release before the tag is pushed, and after `make bundle` it checks `romfs/cacert.pem` with `tools/fetch_cacert.sh --check` (present, at least 20 certificates, not older than 30 days) — so a release cannot ship a bundle that fails on a console as a network bug. The diagnostics screen also prints the fetch client's own state (`cobalt_http_reason()`), which names a missing store, a missing handshake RNG or a not-initialised client next to the trust-store line.

A trust store fixes certificate *verification* only. Handshake *randomness* is a separate problem on this platform and is dealt with in the entropy section above — both have to be right before the transport is worth trusting.

### Network I/O runs on a worker thread

Wolfram's transport is blocking libcurl. A sign-in against a cold PDS is several seconds of DNS, TLS handshake and server-side password hashing. Doing that on the frame loop would stop the app pumping SDL events — and since SDL owns ProcUI here, a stalled event pump is a stalled ProcUI message queue, i.e. a console sitting on a frozen frame that will not return to the Wii U Menu.

`src/atproto/session.c` therefore owns an SDL worker thread (the jobs themselves are in `session_auth.c`, `session_read.c`, `session_profile.c`, `session_lists.c` and `session_post.c`, sharing `session_internal.h`) with a one-job-at-a-time handoff: the UI submits a request, keeps drawing, and calls `cobalt_session_poll()` each frame for the result. If `SDL_CreateThread` fails, requests fall back to running synchronously on the caller — functional, but visibly stalling — and the diagnostics screen reports which mode is live, because "slow" and "hung" look identical from the couch otherwise.

Any future network call belongs behind the same job mechanism. Adding a synchronous one anywhere on the frame path reintroduces the freeze.

### The session layer drives `wf_agent`

It briefly did not. `wf_agent` is the ergonomic entry point but it is opaque, and on a console with no system trust store and no usable entropy source its settings were unreachable — so the first cut composed `wf_session` by hand instead. That was a workaround, and it capped the client at whatever could be rebuilt call by call.

Both gaps were closed in Wolfram rather than around it (§8: extend the shared SDK, do not fork it), so `src/atproto/session.c` now uses `wf_agent` with `wf_agent_set_ca_bundle()` and `wf_agent_set_tls_rng()`. Three things came with that and are worth knowing before changing it:

- The agent installs **its own** transparent refresh-and-retry. Cobalt's hand-rolled refresh handler is gone; do not add another.
- `wf_agent_login()` re-points the client at the account's real PDS from `didDoc#atproto_pds`. Cobalt no longer does this itself.
- Because refreshes happen inside a request, `publish_session()` reads credentials back **out of** the agent and runs after every job, not just after sign-in. A timeline fetch can rotate the tokens.

Still worth fixing in Wolfram:

- **`wf_session_login` returns a bare `wf_status`.** Fixed in part: `wf_agent_last_error` now also reports the session client's envelope, and Cobalt prepends it ("Server said: ...") to failed sign-in messages.
- **`struct wf_agent` is defined twice**, in `agent.c` and `_internal.h`, hand-synced. If they drift, translation units disagree about field offsets with no diagnostic.

### The feed is flattened once, not walked per frame

Wolfram returns `wf_agent_feed_list`, which keeps `record`, `embed` and `reason` as owned cJSON subtrees so it stays bounded whatever a PDS sends. That is right for an SDK and wrong for a render loop — the UI would be parsing JSON every frame, against §9's no-allocation-on-the-frame-path rule.

So `src/atproto/feed.c` flattens a fetch into fixed-size structs with everything pre-formatted: relative age, counts line, repost attribution, embed marker. Drawing then touches nothing but `char` arrays. Fixed sizes rather than heap strings are also a bound on hostile input — a display name cannot make the client allocate.

Two consequences to keep in mind:
- The window is 60 posts (`COBALT_FEED_MAX_POSTS`). Paging past it drops the tail rather than growing.
- Embeds are **markers**, not content: `[image]`, `[link]`, `[quote]`. Nothing is downloaded or drawn. An unrecognised embed type renders as nothing rather than a guess, so a new lexicon shows as absent rather than as the wrong thing.

Timestamps go through Wolfram's `wolfram/time.h`, which does the civil-date conversion arithmetically rather than via `timegm` (not portable to devkitPPC) or `mktime` (drags in local time, and the console's timezone is not worth trusting). Cobalt reads the clock with `cobalt_time_now` (`src/util/clock.c`). The parser only accepts the UTC form — a numeric offset read as if it were Zulu would put posts hours out of order, which is worse than showing no timestamp.

### Credentials are stored encrypted, and that is worth less than it sounds

`src/cache/session_store.c` persists the session as AES-256-CTR under a 32-byte `device.key` generated per console user (see "Personal files are per Wii U user" below), satisfying §7's "encrypted or at minimum not in plaintext". Sign-out overwrites both files before unlinking so the tokens are not left in free clusters on the card.

Do not oversell it in the README or anywhere else. The key lives beside the file it protects, because the Wii U gives homebrew no keystore and no per-title secret to bind to. It defends against incidental exposure — a log, a screenshot, a stray copy of `session.dat` — and against nothing at all once someone has the whole card. If a future decision depends on this being real at-rest encryption, that decision is wrong.

### Memory is measured through newlib, not the system heap

WUT takes what is allocatable in MEM2 as one block at start-up (`wut_sbrk`) and newlib's `malloc` works inside it. Three consequences:

- The MEM2 base heap's free size says nothing about what Cobalt can still allocate. Do not report it.
- `mallinfo()` is newlib's and works here. WUT's `wutmalloc` variant has a stub that returns zeros; if the linker ever pulls that in, check the map.
- The arena's size is not published. `src/util/heap.c` asks for it with `MEMGetSizeForMBlockExpHeap(__malloc_sbrk_base)`, after `MEMFindContainHeap` says that address is in an expanded heap, and reports unknown if not or if the answer exceeds MEM2.
- A sample can be taken after the app has left the foreground (shutdown, a worker's failed allocation). Do not add MEM1 or foreground-bucket reads to it: they are only there in the foreground.

`src/util/heap.c` is the only Wii U code; `src/util/memreport.c` is host-tested. Sampling walks malloc's free lists under its lock, so never do it per frame: it runs at start-up, shutdown, once a minute, once a second while Diagnostics is open (`cobalt_mem_sample_cached`) and after a failure. "block" is a lower bound: the larger of the free run at the end of the claimed part and the unclaimed arena, never their sum, because newlib asks `sbrk` for a whole request. newlib does not give the largest freed hole.

Where an allocation can fail, call `cobalt_mem_alloc_failed("purpose", bytes)` with a string literal. It allocates nothing and is safe from any thread. SDL surface and texture failures are counted whatever their cause, so read the SDL error in the log line before calling one a memory ceiling.

**Verification:** host tests and a Wii U link only. Whether that gives the arena's size has not been checked on a console or in Cemu.

### Personal files are per Wii U user

`src/util/userdata.c` owns the choice of directory. Anything personal is reached through `cobalt_user_path()`: `session.dat`, `device.key`, `settings.dat`, `queue.dat`, `drafts.dat` and `postlang.txt`. A new file that holds something of one person's uses it too, and joins `PERSONAL_FILES` if an earlier build could have written it. `cobalt_data_path()` is for what belongs to the installation: `entropy.bin`, `cobalt.log` and the images folder. Never copy the entropy seed per user: two generators seeded alike produce the same output.

- The identity is `nn::act::GetPersistentId()`, read once at startup by `cpp/console_user.cpp` (the public header is C++ only). Not the slot number, which is reused.
- Directories are `users/<n>/` with Cobalt's own number. The ID is written only into `users/<n>/owner` and the two legacy claim files. Do not put it in a path, a log line or a screen; that is why the number exists.
- No user means no directory: `cobalt_user_path()` fails and nothing personal is read, written or adopted. Do not add a shared fallback directory.
- A directory with a damaged owner file, or files and no owner, is never taken.
- Older files are adopted once, by the first identified user (`users/legacy-claim`, then `users/legacy-done`). Only that user resumes an interrupted adoption. `device.key` moves before `session.dat`, and the session stays behind if the key does: Cobalt clears a session it cannot decrypt. If the claim cannot be read or written, or there is none and the card will not say whether `legacy-done` exists, the older files are held (`users/legacy-quarantine`, `users/<n>/legacy-refused`) until removed by hand. `cobalt_session_store_clear()` removes only the profile's own files and is what automatic failures use; only an explicit sign-out calls `cobalt_session_store_sign_out()`, which wipes root sign-in files when the claim read at that moment names this user. `users/legacy-claim` also records the length and a hash of the root `session.dat`, `session.dat.tmp` and `device.key`; a file that is there but does not match, or a claim without that record, is held: neither adopted nor wiped, and no other older file moves while it is. A change once seen is remembered (`users/legacy-changed`) until removed by hand. A file that has gone is fine, since a take-over moves them one at a time. Drafts, queue, settings and post language are recorded the same way in `users/legacy-claim-files`, written before the claim; one that differs, was not there, or could not be read is left in place on its own, unless the profile already has that file. A sign-in proven to be the user's is still wiped when a mark cannot be written, since keeping it would let it be adopted again. Reading a sign-in never creates a key. `cobalt_session_store_clear()` does not erase a session it cannot read, and adoption does not remove a key it replaces: both go to `users/<n>/kept-<k>/` (`cobalt_userdata_keep_aside()`), and a kept session makes sign-out report something left. A sign-in that is kept marks the profile refused while an older one is still waiting (`cobalt_userdata_supersede_legacy()`, called when a job ends signed in, and again at start-up when the profile has its own session), as does an owned sign-out before it wipes, root first and key first. `users/legacy-signin-over` records that the older sign-in was taken over or wiped; root sign-in files appearing later are left alone. An unreadable `legacy-done` holds rather than skips. A profile key is replaced by the older one only when no `session.dat` or `session.dat.tmp` sits beside it.
- `cobalt_userdata_init()` runs before `cobalt_session_init()` and `cobalt_app_create()`, and before any other thread. Host harnesses call it with a made-up ID.

**Verification:** host only (unit tests in `tests/test_main.c`, `test_userdata`). `nn::act`, directory creation and rename on the SD card have not run on a console.

### Text entry is Cobalt's own keyboard, not swkbd

`src/ui/keyboard.c` draws a QWERTY grid rather than calling the system software keyboard. swkbd is a C++ `nn::` API that composites itself into the app's GX2 render passes, and Cobalt only reaches GX2 through SDL2 — driving it would mean punching through the abstraction everything else is built on. §11 already flagged the swkbd overlay as slow and a GamePad touch keyboard as the faster option, so this is that.

It obeys §5's two-input rule by construction: touch on the GamePad, and a focus moved by D-pad or stick for someone on a Pro Controller. B is backspace; leaving a field is the Cancel key.

A field that takes line breaks passes `multiline` to `cobalt_keyboard_open()`: the function row then carries **Ret**, paid for by a narrower space bar so both rows span the same 19 grid units and no other key changes size. Only a post's text is multiline — a handle, password, search query, chat message and image description are one line. The text renderer breaks on `\n` everywhere (cards, compose box, confirm preview, TV draft panel), so a break needs no other support once it is in the buffer; `cobalt_text_wrapped_lines()` counts a blank line as a line, which is what keeps card heights right.

### Interactions are applied locally, then reconciled

A like or repost updates the post in place — count moved, marker shown — instead of refetching the feed for one changed number. That is what every other client does, and on a console the alternative is a visible stall for a button press.

Two rules keep it honest, and both are tested:
- The count only moves when the state actually **changed**. A duplicate confirmation (a retry after the agent's refresh handler fired mid-request) must not double-count.
- A count already at zero never goes negative.

The same post is frequently on screen in the feed *and* a loaded thread, so both copies are updated together — `cobalt_feed_apply_*` and `cobalt_thread_apply_*` share one post-level implementation.

The direction of a toggle is decided inside `session_post.c` from the post's own viewer state, not passed in by the screen. A screen that passed its own idea of "liked" could disagree with what was last fetched and send the wrong verb.

### A reply must name its root, and Cobalt refuses to guess

An ATProto reply record names both its parent and the thread root. Naming the wrong root does not fail — it publishes, and lands in the wrong conversation for every other client, which is the kind of bug that looks like someone else's.

So the root is carried on every `cobalt_post` from the moment it is parsed: from the feed item's `reply` ref, or from the record's own `reply` for a thread node. A post that is not a reply records **itself** as its root, so there is no special case at the call site and no path that sends an empty ref. `cobalt_session_begin_post()` refuses a reply with a partial ref set rather than filling in a plausible value, and `wf_agent_reply_refs` is used rather than `wf_agent_reply` — the latter uses the parent as its own root, which is correct only for a reply to a top-level post.

### Composing asks before it posts

Posting is public and irreversible, and OK on a games-console keyboard is one D-pad slip from a key someone was aiming at. So the compose screen commits to a confirmation row (Post / Keep editing / Discard) rather than straight to the network, and B from there returns to editing rather than discarding — losing a post typed on a D-pad would be a genuinely bad outcome.

The character count is codepoints, not bytes: Bluesky's limit is 300 graphemes, and counting bytes would make a post of CJK or accented text appear to blow the limit at a third of its real length. Codepoints disagree with graphemes only on emoji sequences and combining marks, and erring towards refusing a post the server would have taken is the safer direction.

### Notification rows are not posts

A like carries no text of its own and a follow has nothing to open, so notifications get their own compact row rather than a cut-down post card — drawing them as posts would leave a column of near-empty tiles.

Two things are resolved at parse time rather than left to the screen:
- **Wording.** `like` becomes "liked your post". An unrecognised reason is shown **verbatim** rather than mapped to something generic: Bluesky adds reasons over time, and a row reading "did something" says less than the raw lexicon word does.
- **What to open.** A reply, mention or quote *is* a post and is its own subject; a like or repost points at what the *viewer* wrote, which lives in `reasonSubject`. Getting that backwards opens a plausible-looking wrong post, so it is a tested function rather than a condition inside a draw call.

`updateSeen` fires only on a top-of-list fetch. Doing it while paging backwards through history would mark things read that the user has not reached yet. Its failure is logged, not surfaced — the notifications arrived, and an error about a badge would be noise.

### Shared list state is the worker's, and needs the lock

The feed, thread, notification list and profile are the worker's own buffers, handed to screens by pointer rather than copied. That is deliberate — copying 50 KB per frame to draw it is the alternative — but it means the UI must hold `cobalt_session_lock()` across the *whole* of update and draw, which `app.c` does.

The reason is sharper than general tidiness. The worker edits these in place while a screen is on it: a like rewrites a counts line, a refresh clears and refills the list. A torn read of a counts line is not a one-frame flicker, because `ui/render.c`'s text cache keys on **string contents** — it renders the texture, then copies the key. A string that changes between those two steps gets its texture stored under the wrong key and draws wrongly until it is evicted, up to 128 lookups later.

SDL mutexes are reentrant, so accessors that take the lock internally are safe to call while it is held.

### Two rules every list screen shares

Both were bugs before they were rules, and both are now single tested functions rather than repeated logic:

- **`cobalt_list_clamp()`** — a list can shrink under the cursor (replying re-roots a thread on its parent, which is usually much shorter). The scroll maths only ever raises `scroll` to meet `selected`, so it cannot recover from a cursor past the end: the screen draws nothing and takes one press of UP per row to escape.
- **`cobalt_feed_can_page()`** — not simply `has_more`. The window is fixed, so once full, every further page appends nothing while the server still returns a cursor. A screen that auto-pages on reaching the last row would request forever, holding `busy` true so no interaction ever ran, and earning a rate limit.

### Theme and accessibility settings are runtime state, not compile-time choices

`ui/theme.c` owns the palette as mutable `SDL_Color` globals. `cobalt_theme_apply()` swaps every role between the light Wii U look and a dark one; `cobalt_theme_set_high_contrast()` overlays a third palette with a black ground, white text and brighter accents, and takes precedence over the theme. `cobalt_theme_current()` says which theme is selected and `cobalt_theme_high_contrast()` whether the override is on. Drawing code already went through those globals, so a screen needs no theme parameter. Surfaces that used to hard-code white (the control-prompt pill, the popup paper) were the audit's real finding: they are now `COBALT_COLOUR_PILL` and `COBALT_COLOUR_TILE`, and a colour that sits over a photograph stays deliberately fixed. Page titles use `COBALT_COLOUR_HEADER_TEXT`, not `COBALT_COLOUR_TILE`: the band stays dark in every palette, while the tile role is the card surface and turns nearly black in dark and high-contrast modes.

`cobalt_app_create()` loads `settings.dat` and applies the theme, contrast and post-text scale before the first frame, so a dark-theme console never flashes light. The Settings screen (`ACTION_SETTINGS`, `COBALT_SCREEN_SETTINGS`) lives in its own `app/settings_view.c`/`.h`, separate from the home menu in `app_home.c`. It has five rows: Theme, Text scale, High contrast, Live updates and Reset to defaults. Live updates is a `live_updates=` key (default on) in the same v1 file: a file written before the key existed loads with it on. Up/Down move, A or a tap changes the row, each change applies immediately, and the file is written atomically through `app/settings_store.c`; a failed save is reported on the screen but does not undo the change. Reset restores light, normal post text and contrast off in one action and saves that state. Text scale uses percentages (100/115/130) because the two surfaces have different body sizes; NORMAL is the size the cards already used. It reaches only `COBALT_FONT_POST`, so `cobalt_render_set_text_scale()` reopens that one face and drops the text and wrap caches — they are keyed by font id, not by the face's point size, so leaving them would keep the old glyphs and line breaks. The renderer bakes the background gradient and header band from the palette, so every palette change bumps a generation counter and `cobalt_render_begin()` rebuilds both textures when it changes; without that, the text and tiles would switch and the background would not. `COBALT_HOME_MENU_COUNT` is 14, and the TV grid shrinks its tiles to fit the fourth row rather than running the detail strip off the screen. The file is versioned, unknown keys are skipped and missing keys take their defaults, so a newer Cobalt's settings still load what this build understands and an older file gains the new rows without losing its theme.

### Credits is a printed list, not a set of links

`ACTION_CREDITS` opens `COBALT_SCREEN_CREDITS`, drawn by `src/app/credits_view.c`. Its five rows are the stack's repositories (Cobalt, Indigo, Wolfram, Platinum and Channel Blue), each with the full `https://github.com/ewanc26/...` address. There is no URL opener and no QR code here on purpose: the console cannot browse, and the useful thing is the address itself, readable at couch distance and typeable elsewhere. The screen holds no state, fetches nothing and saves nothing; B or the header's Back pill leaves it. `COBALT_HOME_MENU_COUNT` includes the entry, so the home menu and its TV grid grew by one row.

### Avatars are fetched, decoded and scaled off the frame loop — textures are not

Images were the biggest visible gap against `social-app`, and the whole of the work is in getting the threading right.

SDL's Wii U backends — `src/render/wiiu/` and `src/video/wiiu/` — contain **no locking of any kind**. No mutex, no spinlock, nothing. Creating a texture from a worker thread would be writing into the same GX2 command buffer the frame is being built in: corruption, not tearing. So the split in `ui/imagecache.c` is not caution, it is the only correct arrangement:

- **Loader threads** (three per cache, because each image is its own TLS handshake and the cost is almost all round-trip latency) do the HTTPS GET, the decode and the downscale. All three are pure CPU work on an `SDL_Surface` and touch no renderer.
- **The main thread** turns finished surfaces into textures, in `cobalt_imagecache_pump()`, and is the only thread that ever destroys one.

Consequences worth keeping:

- **A cache belongs to one renderer.** A texture cannot be shared between the TV and GamePad, so there is one cache per surface, hanging off the render context (`cobalt_render_set_images()`) rather than threaded through every drawing call. Asking a cache with the wrong context is refused, not silently wrong.

  **This costs a duplicate fetch, and that is a known, accepted cost — not an oversight.** Both surfaces draw the same screen, so every avatar is downloaded and decoded twice, once per cache. The fix is to share the *fetch* while keeping textures per-renderer: a URL-keyed staging store that the second requester waits on rather than re-requesting. That needs a second condition variable and a "someone else is already loading this" state, and writing that blind — for a pipeline that has never run on hardware once — is how you get a deadlock that only appears on the console. Do the simple version first, confirm it works, then dedupe. Do not skip the confirmation.
- **Slots carry a generation counter.** A loader captures it before releasing the lock and re-checks it after. A result for a request nobody wants any more — evicted, or flushed by a foreground release — is discarded rather than written into whatever took the slot.
- **Eviction skips anything in flight.** Only `READY` and `FAILED` slots are reusable. Taking a loading one would throw away a request already paid for, and a fast scroll would then never settle.
- **`cobalt_imagecache_flush()` on `SDL_APP_DIDENTERFOREGROUND`**, next to the text cache flush, for the same reason: textures do not survive a GX2 context release.
- **Scaling is a real box filter, not `SDL_BlitScaled`.** That is nearest-neighbour here, and a 1000×1000 avatar down to 64 by nearest discards 99.6% of the pixels — a shimmering mess. Averaging costs a few milliseconds on a thread that has them. It averages *premultiplied*, or transparent pixels bleed their colour into the edges.
- **Downscaling bounds the texture budget by construction.** Twenty-four full-size avatars would be 96 MB as ARGB8888.
- **Everything degrades to a placeholder.** No SDL2_image, no trust store, a loader that will not start, a fetch that fails: the card draws a disc tinted from a hash of the handle with the author's first codepoint on it. That is deliberately not a grey circle — a column of identical grey reads as one voice.

`net/http.c` fetches image URLs through Wolfram's generic GET (`wf_http_get_limited`) and contains no transport code. Cobalt owns two things there: its settings — a client of its own with no bearer token (so account credentials cannot reach an image host), https-only (redirects included), a 5-redirect cap, a 30 s deadline, the `cobalt (Wii U)` user agent, the bundled CA bundle and the application DRBG (§13's RNG note) — and the short-lived body cache that lets the TV and GamePad image caches share one download. The https-only/redirect/timeout/user-agent settings are Wolfram client options (`wf_xrpc_client_set_https_only` and friends); the per-response byte cap aborts the download rather than discarding an oversized result afterwards, because the URL comes from a PDS response and a hostile one could point at an endless stream. Wolfram snapshots its settings per request and keeps no shared handle, so the image workers need neither a lock nor a client each. Unlike the old libcurl share handle there is no connection/TLS-session reuse between avatar fetches; whether that matters on the console is unmeasured.

Avatar counts are on the diagnostics screen. Without them there is no way to tell "nobody has set one" from "every fetch is failing", which are very different problems and look identical.

### On-screen prompts are themselves buttons, and only when they name exactly one

The footer pills are not decoration. `cobalt_draw_hints` records where the
GamePad drew each keyed pill (`s_hint_hit`/`s_hint_keys`), and
`cobalt_hints_tapped()` turns a tap on one into the button press it names — so
a Pro Controller user can read the prompts off the GamePad screen while holding
the pad, which is the whole point of drawing them there.

Three things about it are easy to get wrong, and all three have been wrong here
at least once:

- **A pill is only tappable if it names one specific button.** The key is
  looked up in `hint_key_button()`; `Up/Down`, `A/Left/Right` and `+` name
  ranges or chords, and half-applying one is worse than ignoring the tap. A
  spec with no `": "` at all (`"Working..."`, home's `"TV + GamePad"` status
  word) names nothing and is correctly inert.
- **Segments and pills are not one-to-one.** A spec may mix a bare word with
  keyed prompts (`profile.c`'s `"[Public]  +: tab   X: followers…"`), so rects
  are stored through `hint_seg.pill` — the index assigned when the key was
  parsed — never through the segment index. Indexing both by segment
  desynchronises them and a tap lands on the wrong button.
- **The overlays take the frame first.** `cobalt_app_update` routes hint taps
  *after* the imageview and popup gates, not before. Both are drawn over the
  screen's own footer, so a tap on a pill while one is up belongs to the
  overlay; pressing the button as well would dismiss the popup and act on
  whatever was underneath it.

A pill is sized by the surface it is drawn for (`pill_font()`): the GamePad's
are body type and at least 44 px tall, because they are touched, and the TV's
are a caption, because nothing on it is. Screens lay their content out against
`cobalt_content_bottom()` — the footer's own top edge — rather than a literal
`height - pad_edge - 28`, which is what keeps the last row out from under a
pill that grew. The header band only takes half the prompts when a row of them
fits there; with finger-sized pills it does not, so the whole row goes along
the bottom instead.

A pill is sized by the surface it is drawn for (`pill_font()`): the GamePad's
are body type and at least 44 px tall, because they are touched, and the TV's
are a caption, because nothing on it is. Screens lay their content out against
`cobalt_content_bottom()` — the footer's own top edge — rather than a literal
`height - pad_edge - 28`, which is what keeps the last row out from under a
pill that grew. The header band only takes half the prompts when a row of them
fits there; with finger-sized pills it does not, so the whole row goes along
the bottom instead.

### Post images and link cards reuse the avatar pipeline, through a second cache

Images embedded in a post (`app.bsky.embed.images`) and link-card previews
(`app.bsky.embed.external`, plus the media half of `recordWithMedia`) draw
through the same off-frame-loop fetch/decode/upload split as avatars — see the
section above — rather than a parallel implementation. What's different is the
fit: an avatar is decoded CIRCLE at a small fixed size, a thumbnail is decoded
CONTAIN (aspect-preserving, no crop) at a larger one, and `cobalt_imagecache`
bakes both the fit and the decode size into the cache instance itself. One
cache cannot serve both, so there are now two per surface — `cobalt_render`
carries a second borrowed pointer (`cobalt_render_set_thumbs()` /
`cobalt_render_thumbs()`) alongside the avatar one, created, pumped, flushed
and destroyed in lockstep with it in `main.c`. `COBALT_THUMB_TEXTURE_MAX`
(320px) is deliberately smaller than a CDN thumbnail can arrive at, for the
same texture-budget reasoning §13's avatar section gives for 64px avatars.

The full-size viewer (`ui/imageview.c`) adds a third per surface
(`cobalt_render_set_viewer()`), decoded CONTAIN at the surface's own height —
720 on the TV, 480 on the GamePad — because a viewer picture is the whole
screen and a 320px decode would be an enlargement. Its caches are two slots
and one loader (`cobalt_imagecache_create_sized`, which takes the counts at
creation where `cobalt_imagecache_create` fixes them at compile time): a
person looks at one picture at a time, and two slots cover paging left and
right through a post's images without a refetch. The viewer is an overlay
over whichever screen opened it — `cobalt_app_update` gates on it before the
popup, and `cobalt_app_draw` draws it instead of the screen — and it holds
copies of the post's image list, not pointers into the feed buffer, for the
same reason the popup copies its items.

Card height is a fixed budget per embed shape (one image, a 2-4 image row, a
link card), not something computed from the source image's aspect ratio.
This wasn't a shortcut: `cobalt_postcard_height()` has no rect to measure
against in the first place — every caller draws at the same fixed width
regardless of list indent (thread.c passes indent to *draw*, never to
height), so there was already no way for it to do pixel-exact layout even for
the post text above the embed, and `text_lines` is a fixed line count for the
same reason. Matching that convention rather than being the one part of the
card that's an exception keeps `cobalt_postcard_height()` and
`cobalt_postcard_draw()` unable to disagree about a card's size — both call
the same `embed_block_height()` — which is worth more than a height that
happens to track a particular photo's aspect ratio.

`app.bsky.embed.gallery#view` is a separate shape from `images#view`: its
items use `thumbnail`, not `thumb`. The first four draw in the same image row,
so the card has one media path rather than a second gallery layout. An enriched
`external#view` can carry `source.title` and `readingTime`; the card's bottom
line names the publication and the reading time when present, adding the
minutes to a publication name and falling back to the bare host otherwise.
Both shapes are read through Wolfram's `wf_embed_parse_view` and
`wf_embed_parse_external_embed_view`, not a second cJSON reader: they are not
in the older `wf_post_embed` result, and the media half of a `recordWithMedia`
is the same shape one level down. The parser needs JSON text, so `fill_embed`
serialises the open cJSON subtree once per post — a fetch-time cost, not a
frame-loop one — and only for a gallery or external media type.

A link whose `external#view` carries `associatedRefs` gets a richer card from
`app.bsky.embed.getEmbedExternalView`: `viewArticle` (publication and reading
time), `viewGallery` (up to four pictures) or `viewLivestream` (live or ended).
The first ref is kept as `link.canonical_uri`; the card's height is reserved
from that field before any fetch so the list does not jump when the answer
arrives. `atproto/external_card.c` asks the public AppView directly — the PDS
proxy requires auth, and the image HTTP client deliberately has no token —
with a loader thread shaped like `ui/videoduration.c`: one request per
(url, canonical uri), started only by a draw, with both a card and a failed
answer cached for the life of the process. The plain link card is what shows
until it resolves, and stays if the record is unsupported. Wolfram's
external-view wrapper only models the legacy `view`, not this `data` union, so
the response's small display struct is parsed here with cJSON; feed embed
shapes still go through Wolfram above.

The pure geometry — contain-fit sizing, and the link card's host fallback
(`cobalt_feed_link_domain`, "bsky.app" rather than the full URI) — is
exposed and unit tested (`tests/test_main.c`), per §10's carve-out for
platform-independent logic. The embed-JSON parsing that feeds it
(`fill_embed` in `atproto/feed.c`) is behind `COBALT_HAS_WOLFRAM` like the rest
of the view-flattening code, so it gets sweep and link coverage but not a unit
test run — same situation as `fill_from_view` already was. The gallery and
enriched-external cases are covered by the snapshot fixtures, which check the
flattened fields and shoot both cards.

Alt text landed alongside this rather than in the same pass, initially dropped
for scope. `cobalt_post_image.alt` is captured the same way `thumb` is; every
image with one gets a small "ALT" corner badge (`draw_alt_badge()`, a
translucent dark chip so it reads over arbitrary photo content rather than
just the theme's own colours), and the *focused* card additionally draws the
first image's alt text as a wrapped caption below the media
(`draw_embed_media()`'s `focused` branch). Only the focused card, and only the
first image of however many the post carries: this is the accessibility
affordance actually available on a platform with no screen reader for
homebrew, but there is no per-image selection in a list-based UI to show more
than one at a time yet — a real gap, not a silent one, and worth closing if a
later pass gives posts per-image navigation. `cobalt_postcard_height()` grew a
`focused` parameter so it can reserve the caption's extra height only where
`cobalt_postcard_draw()` is about to spend it, rather than on every card in
the list — the same reasoning as everything else in this section's "fixed
budget, not width-derived" convention, just gated on focus instead of width.

### Mute and block: a profile action, and two list screens sharing one view

Left/Right on the profile header row mute/unmute and block/unblock the
viewed account — same input language as a post row's Left/Right =
like/repost, different target. `cobalt_profile` gained `viewer_blocking`
(a record URI, same undo shape as `viewer_following`) and `viewer_muted`
(a plain flag; `muteActor`/`unmuteActor` have no record to hand back).

Browsing the *full* muted/blocked lists needed more than that single
account's viewer state, so this pulled in two Wolfram-side extensions
alongside the Cobalt work:

- `wf_agent_profile` (used for a single fetched profile) already carried
  `viewer.following`; it was missing `viewer.blocking`/`viewer.muted`
  entirely, so a profile screen had no way to show current mute/block state
  at all until that was added.
- `wf_agent_profile_view` (the lighter per-row type behind `getBlocks`,
  `getMutes`, `getFollowers`, `getFollows`, and others, via one shared
  parser) had the same gap — and mattered more here, since unblocking a row
  needs *that row's own* block record URI, and there was no way to get it
  without a redundant per-row `getProfile` call. Both were fixed in Wolfram
  the same way: parse `viewer.blocking`/`viewer.muted` when present, leave
  them NULL/false when the source view carries no viewer subtree at all
  (most `profileView` items don't). Purely additive — no existing caller's
  behaviour changed.

`atproto/actors.c` (`cobalt_actor_list`) is the flattened-row type this
produces on the Cobalt side — same "Wolfram hands back owned heap strings,
the render loop wants fixed buffers" reasoning as `feed.h`/`notifications.h`.
It's deliberately not `mutes.c`/`blocks.c` split apart: a muted-account row
and a blocked-account row are the same shape (avatar, name, handle, one
action), and `app/graph.c`'s `cobalt_graph_view` draws both from one
implementation parameterised by `cobalt_graph_kind`, reachable from two new
rows on what used to be the account screen's single sign-out button (now a
small three-row menu). Unmuting/unblocking from a list row removes it
locally (`cobalt_actor_list_remove`) rather than waiting on a refetch, the
same "apply locally, reconcile on the next real fetch" rule interactions
already follow elsewhere in this file.

The followers/following and likes/reposts screens are the same view with
four more kinds (`COBALT_GRAPH_FOLLOWERS/FOLLOWING/LIKES/REPOSTED`), all
row-opens-a-profile. Likes and reposts share one `cobalt_actor_list` in the
session (`s.likes`) because only one is on screen at a time and every open
fetches fresh; `getLikes` does not ride `run_actor_list` because Wolfram
returns `wf_agent_actor_like_list` (actor one level down), so it has its own
`run_likes` with the same locking/reset/paging shape.

This is the concrete home for the `wolfram-cpp` adoption the language-policy
entry above talks about — RAII handles wrapping `wf_agent_actor_list`/
`wf_agent_profile`'s owned members instead of the hand-paired
`memset`/`_free` this code actually uses today. Not done as part of this
change: the C version needed shipping first, and the two are not
entangled enough to justify blocking one on the other.

### `atproto.c` no longer includes a `wolfram/version.h` that was never shipped

Found while validating the images/link-card work above, against a sibling
Wolfram checkout for the first time in a while: `#include <wolfram/version.h>`
in `atproto.c` names a header Wolfram has never produced. `WOLFRAM_VERSION_STRING`
is a CMake `PUBLIC` compile definition on Wolfram's own target, propagated to
consumers through `target_link_libraries` — which only works inside a CMake
build graph. Cobalt links Wolfram from a plain Makefile (`-I`/`-l`), outside
that graph entirely, so it was never getting the macro either way; the include
simply doesn't resolve to anything Wolfram produces. This had never been
caught because `COBALT_HAS_WOLFRAM` code only gets sweep/link coverage with a
sibling Wolfram checkout present, and there is no CI here to force that
combination. Fixed by dropping the include and returning a fixed
`"wolfram (linked)"` string instead of fabricating a version number Cobalt has
no build-time path to. Getting a real version onto the diagnostics screen
again would need either a real exported header from Wolfram or a runtime
accessor function — neither exists today — not a Cobalt-side fix.

### Search is actor search only, and reuses the mute/block row shape wholesale

`app.bsky.actor.searchActors` is what's implemented — Cobalt has no post
search, since there's no `app.bsky.feed.searchPosts` call anywhere in this
pass and no UI for it. `wf_agent_search_actors_typed` already existed in
Wolfram (`actor_typed.h`), unlike mutes/blocks which needed Wolfram-side
additions first — no SDK work was needed here.

The result rows are literally `cobalt_actor_list` (`atproto/actors.c`), the
same flattened avatar/name/handle type the mute/block lists use — a search
result and a muted-account row are the same shape for the same reason those
two are the same shape as each other. `app/search.c` draws its own row (not
`app/graph.c`'s, which is a static function local to that file) rather than
exporting one, since the two files' rows differ enough at the edges — no
Left/Right undo action on a search result, a query keyboard instead of a
fixed title — that a shared draw function would need its own
what-mode-am-I-in branching, which is what `cobalt_graph_kind` already exists
to avoid *within* one screen, not something worth extending *across* two.

New job kind `COBALT_JOB_SEARCH_ACTORS` reuses `job_input.text` (already sized
for compose, comfortably larger than a search query needs) rather than adding
a dedicated query field. It is not routed through the `run_actor_list` helper
`run_muted_list`/`run_blocked_list` share, because `wf_agent_search_actors_typed`
takes a query string ahead of limit/cursor and that helper's function-pointer
parameter has no slot for one — `run_search_actors` duplicates the fetch/flatten/
paginate shape by hand instead of reshaping a helper two other call sites
depend on for one new caller.

`app/search.c` is a new screen (`COBALT_SCREEN_SEARCH`), reachable from a new
"Search" row on the home menu between "New post" and "Notifications", gated on
`signed_in()` the same as those two. It has two sub-modes on one screen, the
same shape `compose.c` already uses for "edit, then something else": typing
owns the screen via the existing on-screen keyboard (`ui/keyboard.c`) until OK
is pressed, then browsing takes over with the muted/blocked lists' up/down +
touch + paging behaviour. B from browsing returns to typing rather than
leaving the screen, so revising a query doesn't mean re-opening search from
the menu.

**Update:** selecting a result now opens that account's profile (`COBALT_SEARCH_VIEW_OPEN_PROFILE`). The paragraph below is historical.

**(Historical) Not done:** selecting a result doesn't
open that account's profile yet. `app/profile.c` has no "open by DID from an
arbitrary list screen" entry point today — `app.c`'s `profile_return` field
tracks one fixed origin screen, and adding a second caller without checking
how that interacts with the existing timeline/thread-originated profile
navigation felt like the wrong thing to do inside a feature commit whose
actual subject is search. A search result is currently a dead end past
reading the name and handle, which is a real gap, not a silent one.

**Verification note:** this was written and built without hardware or a
console-adjacent devkitPro image available in the dev environment — only
`wiiu-sdl2`, `wiiu-sdl2_ttf`, `wiiu-curl`, `wiiu-mbedtls` and similar were
already installed, not `wiiu-sdl2_image`, so a full `make` link fails on
`imagecache.c`'s `#include <SDL_image.h>` — a pre-existing environment gap
unrelated to this change (confirmed: `make` fails identically on a clean
checkout with no changes). The devkitPPC compiler was used directly to compile
`search.o` and `app.o` in isolation and both succeeded with no errors or
warnings; the touched Wolfram-side header (`actor_typed.h`) was not modified.
The host test harness (`make -C tests`) also could not run — no host SDL2
dev package in this environment either. At the time of writing, **none of this had been run on the
actual console** (§12 records the later hardware status).

*(Update, later pass: `wiiu-sdl2_image` was installed into this dev
environment and a `src/app/profile.c` / `src/atproto/profile.c` object-name
collision under the Makefile's flat VPATH — unrelated to search, present since
before it — was fixed, so `make` now links end-to-end here. Still not a
hardware pass; see the custom-feeds entry below for what that build actually
covered.)*

### Custom feeds: the account's saved feeds, reusing the timeline wholesale

The picker lists the account's own saved feeds, not a compiled-in table. `run_saved_feeds` in `atproto/session_lists.c` reads the raw `getPreferences` array and takes `savedFeedsPrefV2` items of type `feed` (falling back to the older `savedFeedsPref.saved` list), then resolves display names with `getFeedGenerators`; a generator that cannot be resolved shows its record key rather than vanishing. It reads the raw JSON on purpose: a single preference type the strict typed parse rejects (status 5 on a real account) must not take the whole picker down. `FALLBACK_FEED` in `app/app.c` (Bluesky's "What's Hot") is shown only when the account has none or the fetch failed. The list is capped at `COBALT_SAVED_FEEDS_MAX`.

Viewing a feed adds nothing new: `wf_agent_get_feed_typed` returns the same `wf_agent_feed_list` `getTimeline`/`getAuthorFeed` return, so a custom feed is "the timeline, sourced elsewhere". `COBALT_JOB_FEED`/`run_feed` write into the same `s.feed` storage; opening a feed calls `cobalt_session_begin_feed(uri, false)` and switches to `COBALT_SCREEN_TIMELINE`, and reopening Timeline from the home menu re-fetches the home timeline over it. The picker (`update_feeds`/`draw_feeds` in `app.c`) is modelled on the account screen's inline menu rather than getting its own file.

**Not done:** B from the timeline while viewing a custom feed goes to Home, not back to the picker, because `timeline.c` hardcodes its BACK target to `COBALT_SCREEN_HOME`; giving it a second return target is the same change the search section declined to make for `profile_return`.

(An earlier version of this entry said Cobalt carried one hardcoded feed. That stopped being true when saved feeds landed; it was stale for a while, and cobalt#135 asked for work that was already done.)

### Lists: read-only, own lists and their members only

Wolfram's `list_typed.h` exposes `wf_agent_get_lists_typed`
(`app.bsky.graph.getLists`) and `wf_agent_get_list_typed`
(`app.bsky.graph.getList`) — no create/edit/delete wrapper — so this is
browsing only: the signed-in account's own lists, and one list's members at a
time. Creating or editing a list from Cobalt is out of scope until Wolfram
grows that surface.

New `atproto/curated_lists.{c,h}` (named to avoid `app/lists.c`'s basename —
see the `profile.c`/`actor_profile.c` collision entry above; the same
devkitPro flat-VPATH issue would have reproduced here) holds
`cobalt_list_summary_list` (name/description/avatar/uri per list) and reuses
`cobalt_actor_list` wholesale for a list's members, via a small adapter
(`cobalt_actor_list_append_from_wolfram_list_items`) that flattens
`wf_agent_list_item_list`'s items — each one's `subject` is a
`wf_agent_profile_view`, the exact type `cobalt_actor_list_append_from_wolfram`
already consumes for mutes/blocks/search, so a list member is, again, the same
row shape as everything else in `actors.h`.

`app/lists.c` is one screen with two sub-modes (`browsing_members`), the same
"pick one thing, then look at what it opens onto" shape `search.c` uses:
false shows the list-of-lists menu, true shows the selected list's members
with `search.c`/`graph.c`'s row drawing duplicated rather than shared (this
codebase's standing convention — see §"Language policy" on not forcing shared
abstractions prematurely). A "Lists" entry sits on the home menu between Feeds
and Notifications.

**Update:** A / tap on a member now opens their profile (`COBALT_LISTS_VIEW_OPEN_PROFILE`).

**(Historical) Not done:** tapping a member doesn't open
their profile — the same DID-forwarding `search.c` does for its results would
need the same `COBALT_LISTS_VIEW_OPEN_PROFILE`-style action `search.c` already
has, just not wired here yet. List creation/editing, described above, is the
other open item.

**Verification note:** `make -j4` succeeds end-to-end from a clean worktree —
`cobalt.elf`/`.rpx`/`.wuhb`, no errors or warnings. Still no hardware pass.

`tests/` does two things with the build machine's own compiler. It runs a `-fsyntax-only -Werror` sweep over every translation unit that does not need devkitPro headers — including `main.c`, which owns the startup and shutdown ordering and is exactly the code a hardware pass is slowest to tell you about — in both the with-Wolfram and without-Wolfram configurations, so a changed SDK signature is caught in a second rather than after a card swap. And it unit tests the genuinely platform-independent logic §10 carves out: the credential store's round trip and its refusal of damaged or foreign files, the service-URL normaliser, the keyboard's text model, and the async request handshake.

`make test` runs both. It is a filter on the obvious failures, not evidence anything works — every milestone's acceptance test is still the console.

There is a **third** step for the same reason. The sweep is `-fsyntax-only`, so it never resolves a symbol: a function deleted while callers remained compiles perfectly and fails only at link time — which has already happened here once. The unit-test binary catches that, but links only the *without-Wolfram* configuration, leaving the halves of `feed.c`, `notifications.c` and `session.c` behind `COBALT_HAS_WOLFRAM` with no link coverage at all.

`make -C tests linkcheck` links exactly those, against a host build of Wolfram, into a binary that is never run. It needs `../wolfram/build-host` and is skipped without one, so a checkout with only the headers still gets the sweep and the unit tests. Two small stub sets make it possible (`tests/linkcheck_stubs.c`): `net/net.c` is excluded from the sweep because it needs `<nn/ac.h>`, and `wf_wiiu_*` exist only in Wolfram's Wii U build by design.

Verified to work by deleting a function that only the Wolfram-side code calls: the sweep passed, the link check failed.

### Direct messages: inbox, replies, requests, and a group's join requests

`src/app/messages.c` is the inbox and `src/app/chat_thread.c` one conversation;
each is a single screen with a second sub-mode rather than two more screens.
`src/atproto/chat.{c,h}` flattens Wolfram's owned `chat.bsky.convo` types into
fixed rows — the same split `feed.c`/`notifications.h`/`actors.c` use — and the
job runners live in `session_read.c`.

Routing is Wolfram's: `chat.bsky.*` is proxied through the account's PDS by
`wf_agent`'s chat client, so no `atproto-proxy` header or chat-DID resolution is
written here. Under OAuth the console talks to the node instead, and the node
does not forward `chat.bsky.*` yet, so DMs need an app-password session; that is
a Wolfram node-side gap, not something to paper over in Cobalt.

Five rules the DM screens share with the rest of the client, worth knowing
before adding to them:

- **A decision is one press and one job, never on entry.** Accepting or
declining a message request, and approving or rejecting a join request, each
begins only from a button press; opening the list sends nothing, and a refused
begin (one job already in flight) changes nothing.
- **A successful decision is applied locally.** An accepted request moves to
the front of the inbox, and a settled join request leaves the loaded list,
without a refetch.
- **A group is what its `kind` says.** `wf_chat_convo_is_group` decides it for
the inbox and the thread screen, with more than one other member only as the
fallback for a server that sends no kind. The same kind carries the group's
name, member counts and join link, and a group is created from the list
`wf_agent_chat_resolve_member_list` resolves; no screen or parser re-derives the
kind or splits a member list itself.
- **A group edit is one press, one job, then the group is read back.** R opens
the settings, A renames, Y adds members, X removes the selected one and R
creates or enables/disables the join link. Each success answers with the convo
and the screen refetches `getConvo`/`getConvoMembers`, so the server is the state
drawn. A refused begin changes nothing and sends nothing, and a failed edit
keeps the last known group state.
- **Join requests are reachable only from a conversation.**
`chat.bsky.group.listJoinRequests` takes a conversation id and only a group's
owner may call it, so `chat_thread.c`'s X offers them only for a group, and a
one-to-one leaves X inert rather than offering a list that can only be refused.

**Verification note:** host sweep (both configurations), `linkcheck`, the unit
tests, `make -C tests e2e` (a new `test_group_join_requests`: fetch, approve,
reject, a one-to-one X being inert, and a failed approve keeping the request and
not retrying; `test_group_create_and_join_link`: a refused member list sending
nothing, the resolved list carrying DIDs rather than what was typed, the join
link created and toggled one request per press, and a failed toggle kept and not
retried; `test_group_management`: reading a group, rename/add/remove each as one
request with the group read back afterwards, and a refused edit sending nothing)
and the snapshot suite all pass, and `make -j4` builds
`cobalt.elf`/`.rpx`/`.wuhb` with no warnings. Still no hardware pass: nothing
here has run on a console, so the console flow remains a `needs-owner` check.

### Live timeline updates: one Jetstream stream on its own thread, and a pill rather than an insert (cobalt#299)

Three decisions shape the code, and changing any of them changes the console behaviour:

- **Jetstream, not the firehose, and only the follows.** The PDS firehose carries every account on the network, which a console cannot take. `COBALT_LIVE_JETSTREAM_URL` (`src/atproto/live_stream.h`) is Bluesky's own Jetstream instance. The stream is told the account's follows after it connects (`require_hello`, then `wf_jetstream_update_options`), capped at `COBALT_LIVE_DIDS_MAX` (100) by `COBALT_JOB_LIVE_FOLLOWS`. Accounts beyond the cap are not watched, and the guide says so. Do not put the DIDs in the URL.
- **The stream thread never touches the UI.** It only admits into `cobalt_live_queue` under `live_stream.c`'s lock. The UI reads the pending count, and only the timeline refreshes. Refreshes go through the normal feed job, never from the stream thread.
- **New posts never go in silently.** The timeline auto-refreshes only when the reader is at the top of the Home timeline, after `LIVE_SETTLE_MS` (5 s, because the AppView indexes after Jetstream announces) and at most once per `LIVE_REFRESH_MS` (45 s). Anywhere else the pill at the top right waits for the Menu button, so no card moves under someone reading. Custom feeds never refresh for live posts: `cobalt_session_feed_is_home()` gates both.

Lifecycle is owned by `src/app/live_sync.c`, called once a frame from `main.c`: the stream runs only while foregrounded, signed in (a DID is set) and the Live updates setting is on. `main.c` also stops it at `SDL_APP_WILLENTERBACKGROUND` and joins it before session shutdown. The follow list is fetched once per sign-in; a refused begin is retried, an empty list is not re-requested. A hard failure parks the thread as `COBALT_LIVE_PAUSED` rather than retrying in a loop, and the timeline falls back to manual refresh. Transient disconnects are Wolfram's to reconnect with its own backoff.

The stream's transport needs Wolfram's `wf_websocket_connect_with_tls` (CA bundle and handshake RNG; a console has neither a system trust store nor an entropy source of its own), so Cobalt requires Wolfram 0.50.0 or later, and CI pins it in `wolfram.ref` and both checkouts in `.github/workflows/ci.yml`.

Not verified on a console: the TLS handshake to `jetstream2.us-east.bsky.network`, reconnect after a dropped stream, and the timing of the auto-refresh against live traffic. `make -C tests check`, `linkcheck` and `snapshot` cover the logic and layout; `build-wiiu` links the RPX.

### Threadgates: reply controls on new top-level posts, via Wolfram's existing `wf_agent_create_threadgate`

`compose.c`'s confirmation screen gained a Y-cycled reply-gate choice (everyone / followed+mentioned / nobody), shown and editable only for a new top-level post — not for a reply, since Bluesky scopes a threadgate to the post it is attached to and the official client does not offer a separate choice for a reply's own replies either. `cobalt_session_begin_post` grew a `reply_gate` parameter (a plain `int`, not `compose.h`'s `cobalt_reply_gate` enum, to avoid `atproto/` — which sits below `app/` — depending on an app-layer type); `run_post` writes the `app.bsky.feed.threadgate` record right after a successful post via `wf_agent_create_threadgate`, using `followingRule`+`mentionRule` for the middle option and an empty allow array for nobody. A threadgate failure is logged but does not roll back the already-published post.

**Scoped out, not silently dropped:** list-based threadgates (allow only members of a specific list) — Wolfram's `allow_json` parameter accepts arbitrary rule JSON so it is not a Wolfram gap, just not wired into the compose UI yet, since Cobalt's lists feature (§13, above) is itself browse-only with no natural "pick a list to gate with" UI today. Editing or removing a threadgate after the fact is also not implemented — `wf_agent_delete_record_by_uri` exists for it, but there is no "my threadgated posts" screen to launch it from yet.

**Verification note:** `make -j4` succeeds end-to-end — `cobalt.elf`/`.rpx`/`.wuhb`, no errors or warnings. Still no hardware pass, and this closes the last item on §12's original roadmap list.

### The label context is guarded by the session lock

Every entry point that reads or rebuilds the label context (`src/atproto/labels.c`) takes the session lock for its whole body with `LABELS_LOCKED`, which releases through a `cleanup` attribute on every return path. The UI reads the context while it holds the lock (app.c), and the worker rebuilds it, so both sides must take the same lock. Do not add an entry point that touches the context without it.

### The content-label settings screen writes through the job, and shows the server's answer

`src/app/label_settings_view.c` is reached from Account. It never changes its own state: `cobalt_session_begin_label_pref` runs a job (`src/atproto/label_prefs.c`) that writes one `contentLabelPref` or `adultContentPref`, then `cobalt_session_refresh_label_context` re-reads the account and rebuilds the label context from the server's copy. A refused read or write leaves the context, and so the screen, unchanged. Adult labels are not writable while adult content is off, because the engine hides them whatever the setting says.

### Preference writes are read-modify-write, and never write blind

`app.bsky.actor.putPreferences` replaces the whole array. Change a preference only through `src/atproto/prefs_write.c`:
- Read with `cobalt_prefs_read`. If it returns NULL, change nothing and tell the user.
- Write with `cobalt_prefs_put_replacing`, which swaps the one `$type` and keeps every other preference verbatim.

Before 0.20.1 the feed writers fell back to an empty array when the read failed, and that wiped the account's preferences. New `savedFeed` items need an `id` (a TID from `wf_tid_now`).

### Content labels: Wolfram decides, the worker flattens, the card covers

- Decide labels only through Wolfram's moderation engine. `src/atproto/labels.c` keeps one `wf_mod_opts` for the signed-in account and gives it these definitions:
  - `wf_mod_global_label_defs`: `!hide`, `!warn`, porn, sexual, nudity, graphic-media and gore.
  - `WF_MOD_BSKY_LABELER_DID`, which is always counted.
  - The account's adult-content switch, subscribed labelers and `contentLabelPrefs`.
  - Do not keep a label table or per-label defaults in Cobalt. Fix gaps in Wolfram.
- Treat an absent adult-content preference as **off**. A visibility value Cobalt does not recognise is skipped.
- Send `atproto-accept-labelers` with `cobalt_labels_send_accept`. `new_wf_agent` sends the default (Bluesky's labeler with `;redact`), and `ensure_prefs` adds the account's subscriptions, capped at `COBALT_LABELS_ACCEPT_MAX` (20). Wolfram refuses control characters, so a hostile DID cannot inject a header.
- Load labelers' own definitions in `ensure_prefs` (`load_labeler_definitions`). It calls `wf_agent_get_labeler_services` (detailed) for every counted labeler, then `cobalt_labels_add_services`, which interprets each definition with `wf_mod_interpret_label_def`.
  - Total definitions are capped at `COBALT_LABELS_DEFS_MAX`. Duplicates and definitions without an identifier are skipped.
  - The labeler's English name (else its first) becomes the cover's reason.
  - A rebuilt context drops these definitions, so reload them after every `cobalt_labels_from_prefs`.
  - If the fetch fails, it is logged and the labels stay "unsupported".
- A profile's avatar is decided in `cobalt_labels_avatar_covered`. Wolfram splits a profile's labels: account labels (uri = the DID) go through `wf_mod_decide_account`, and profile-record labels (uri ends in `/app.bsky.actor.profile/self`) through `wf_mod_decide_profile`. Both decisions are merged, as upstream does, and the avatar context decides. The profile's labels come from `wf_agent_profile.labels` (Wolfram 0.49.0).
  - A covered avatar is passed to the drawing as "" (the placeholder), so it is never fetched, and the reason is appended to the counts line.
  - Banners are not decided: Cobalt does not draw profile banners.
- `user_did` must be the signed-in DID. `cobalt_labels_apply` sets it from `cobalt_session_did()` before every decision, and `cobalt_session_teardown_agent` clears it and resets the context. Wolfram's `!no-unauthenticated` and `is_me` rules depend on it. Without it, 0.18.0 filtered every post from accounts that opt out of logged-out viewing.
- Until `ensure_prefs` loads the account's preferences, the context is the safe default: adult content off, Bluesky's labeler only.
- `cobalt_labels_from_prefs` builds the new context before it frees the old one. If memory runs out, the previous preferences stay in place.
- Decide once, on the worker, in `fill_from_view` and `fill_from_thread_post`. They read `labels` and `author_labels`, which Wolfram's typed post and thread views keep (Wolfram 0.47.0). The result is a `cobalt_post_mod`: one action, `no_override`, a reason and an unsupported-labels line. Drawing never touches JSON or the engine.
- Each post gets one action, from the content-list context, falling back to media:
  - **`COBALT_MOD_FILTER`:** a label the account hides. Adult labels with adult content off become hide too, as upstream does. `cobalt_prefs_filter_feed` drops these posts. A list that does not filter (profile, search, bookmarks, thread) draws them under a cover that cannot be lifted.
  - **`BLUR_CONTENT`:** covers the text and media.
  - **`BLUR_MEDIA`:** keeps the text and removes images, link cards and quotes.
  - A thread uses the same action, so opening a post never uncovers it.
- `src/ui/postcard.c` applies the cover inside every entry point: height, draw, scrolled draw and text total. Height and drawing therefore always agree. The covered copy goes into one static scratch post, because the UI thread draws one card at a time.
- Reveal state is a single URI in `postcard.c`, not a field in the worker's shared list. That keeps the lock rule above intact. A on a coverable post reveals it (timeline-family screens, thread, profile), and the footer says "A: show".
- Name label values the context has no definition for, from a source it counts (the author, or a subscribed labeler), on the card: "Labelled x, which Cobalt does not support yet". Never drop them silently. Ignore labels from labelers the account does not subscribe to, as upstream does.
- **Scoped out (#275 stays open):**
  - Avatar and banner blurs. Profile-level decisions are not drawn yet.
- **Verification:** host only. `make -C tests all e2e snapshot` covers known, unknown and malformed labels, self-labels, the adult gate, preference changes and filtering (e2e `test_labels`). The `labels-covered` and `labels-revealed` snapshots cover both displays. Not run on Cemu or hardware.

---

*This file should be kept current as the project evolves. If you (the agent) make an architectural decision not reflected here — e.g. picking a specific TLS portlib, or discovering GamePad-only UI isn't viable for some reason — update the relevant section rather than leaving this file to drift out of sync with the codebase.*
---

## 14. General Working Rules

- Inspect the README, manifests, CI workflows, and nearby code before editing.
- Preserve existing architecture, naming, formatting, and error-handling conventions.
- Use project scripts for validation; never claim checks you did not run.
- Build incrementally: keep build directories and caches and rebuild only what changed. When a step fails, fix that step and resume; never restart the whole build for one failure. The `make clean` the README asks for before sharing a build still applies.
- Keep changes scoped and update tests or documentation when behavior changes.
- Treat generated files, credentials, deployment configuration, and release metadata as sensitive.

<!-- flow:begin -->
## Unified flow (canonical: ewanc26/wolfram, docs/flow.md)

This block is byte-identical in every repo of the stack and is drift-checked by CI. Do not edit a copy; change it by PR to wolfram, then copy it out.

- Branch from main as `<type>/<slug>`. Types: feat fix docs ci chore refactor test perf build ui release (titles and commits also allow revert). Slug: lowercase `a-z 0-9 . _ -`.
- Commit subjects and PR titles are Conventional Commits: `type(scope): summary`. Keep commits focused. Never push an empty commit.
- Agent commits end with the `Co-Authored-By:` and `Claude-Session:` trailers the session supplies. PR descriptions use `.github/PULL_REQUEST_TEMPLATE.md` (What this changes, Verification, Docs) and end with the session link.
- Nothing goes straight to main. Branch, open a PR, wait for green CI, merge the PR with a rebase merge (never squash, never a merge commit). Required checks: `CI gate` and `flow / conventions`.
- A rebase merge lands every commit on main as written, so each commit stands alone: a conventional subject, builds, passes tests. Write review fixes as real conventional commits (`fix(scope): ...`), never "address review".
- Never force-push, so a PR branch is never rebased locally, and never merge main into a PR branch (a merge commit breaks the rebase merge; the flow check fails it). If a PR is behind or conflicted and GitHub can still rebase-merge it cleanly, merge it once CI is green on the current head. Otherwise cut a fresh branch from main, cherry-pick the commits, open a new PR linking the old one, and close the old one with a comment.
- Never merge red. Never force-push. Never skip, disable or delete a test to get green: read the job log, reproduce, fix the root cause, wait, repeat. A red main is fixed before anything else.
- Keep `CHANGELOG.md` current in every PR: a change outside docs/, .github/, test/, tests/ and *.md adds or edits a line under `## [Unreleased]` (Added, Changed, Fixed, Removed, Security), in the owner's voice, linking its PR or issue. A change no user can see says `Changelog: none — <reason>` in the PR body instead. `flow / changelog` enforces both, and that every tag has a section. Never hand-edit a released section; `tools/release.sh prepare` moves Unreleased.
- Update AGENTS.md, README and docs/ in the same PR as the change. AGENTS.md is imperative and exact; README and docs are user-facing prose.
- File issues through the forms in `.github/ISSUE_TEMPLATE/` (bug, enhancement, documentation, refactor, test, chore, parity gap, duplication, needs-owner); blank issues are off and security reports go through the private advisory link in `config.yml`. The forms are canonical in wolfram and drift-checked; only the area options differ per repo, and `python3 tools/repo_sync.py forms apply` writes them.
- Label every issue: exactly one kind (bug, enhancement, documentation, refactor, test, chore, question) and at least one `area: <x>`. The taxonomy is `.github/labels.yml` (canonical in wolfram, drift-checked as `flow / labels and metadata`); add a label there, never ad hoc. Repository description, homepage, topics and features are `.github/repo-metadata.yml`; the owner applies it with `tools/apply-repo-metadata.sh`, because agents cannot write repository metadata.
- State exactly what was verified and where (host, emulator, hardware). Never claim hardware you did not use.
- Releases go through the repo's own release script only, and only after every consumer in the stack has been verified against the change.
- Anything only the owner can supply (credentials, hardware results, money, irreversible actions): file an issue labelled `needs-owner` and move on.
- READMEs and logos follow `docs/house-style.md` (wolfram), checked by `flow / style`.
- No secrets in the repo or its CI. No Vercel. No registry publishing.
<!-- flow:end -->

## File naming

Source files are named `<scope>/<atom>.<ext>`: the directory is the scope and the file is one atom. This applies to every language, with the language's own extension (for C, `.c` and `.h`; for C++, `.cpp` and `.hpp`).

A screen with its own selection and touch state is an atom of its own: `app/<screen>_view.c` owns that screen's update/draw pair and hit rectangles, and its `.h` declares them. `settings_view.c` and `account_view.c` follow this; `app_internal.h` keeps shared app state and helpers, not per-screen prototypes. The home menu, feed picker and sign-in still live in `app_home.c` because they share the menu lifecycle; split a screen out when it grows its own independent state, not merely to shorten a file.

<!-- allowed-agents -->
## Allowed agents

Only **Claude** (Anthropic) and **Mistral** (Mistral AI) may be used as coding agents in this repository. This rule supersedes any earlier agent-attribution guidance in this file. This limit keeps the repository's contributor list clean: every agent credited in a commit trailer appears as a contributor. It governs commit metadata only, so outside contributors may use any tool, as long as their commits credit only the agents listed here.

- Agent-assisted commits must credit only one of those agents:
  - `Co-Authored-By: Claude <noreply@anthropic.com>`
  - `Co-Authored-By: Mistral Vibe <vibe@mistral.ai>`
- Allowed agent footers are `🤖 Generated with [Claude Code](https://claude.com/claude-code)` and `🤖 Generated with [Mistral Vibe](https://mistral.ai)`.
- Do not add `Co-Authored-By:` trailers, `Generated with` footers, author names, or committer identities for any other agent or AI tool.
- Do not credit another agent in commit metadata.
