#---------------------------------------------------------------------------------
# Host tests and compile sweep. See README.md in this directory.
#
# This builds with the *host* compiler, not devkitPPC. It produces nothing that
# runs on a Wii U — it exists so that a typo or a changed Wolfram signature is
# caught in a second rather than after a card swap and a boot (AGENTS.md §10).
#---------------------------------------------------------------------------------
CC      ?= cc
ROOT    := ..
SRC     := $(ROOT)/src
OUT     := build
SCRATCH := $(OUT)/scratch

SOEXT := $(if $(filter Darwin,$(shell uname -s)),dylib,so)
PKGCONFIG := $(shell command -v pkg-config 2>/dev/null)

ifeq ($(PKGCONFIG),)
   SDL_CFLAGS   := -I/usr/include/SDL2
   SDL_LIBS     := -lSDL2 -lSDL2_ttf
   CJSON_CFLAGS := -I/usr/include/cjson
   CJSON_LIBS   := -lcjson
   CURL_CFLAGS  :=
   CURL_LIBS    := -lcurl
else
   SDL_CFLAGS   := $(shell pkg-config --cflags sdl2 SDL2_ttf)
   SDL_LIBS     := $(shell pkg-config --libs sdl2 SDL2_ttf)
   CJSON_CFLAGS := $(shell pkg-config --cflags libcjson 2>/dev/null || echo -I/usr/include/cjson)
   CJSON_LIBS   := $(shell pkg-config --libs libcjson 2>/dev/null || echo -lcjson)
   CURL_CFLAGS  := $(shell pkg-config --cflags libcurl 2>/dev/null)
   CURL_LIBS    := $(shell pkg-config --libs libcurl 2>/dev/null || echo -lcurl)
endif

# A pkg-config that exists but cannot resolve SDL2 is worse than none: the flags come
# back empty, and the sweep then fails on `SDL_version.h' with a message that points at
# host_sdl_compat.h rather than at the missing package. common causes are SDL2 not
# installed, and a devkitPro pkg-config earlier on PATH than Homebrew's, whose SDL2_ttf
# needs a keg-only zlib.pc. Fail here, where the cause is obvious.
ifeq ($(strip $(SDL_CFLAGS)),)
   ifeq ($(wildcard /usr/include/SDL2/SDL_version.h),)
$(error SDL2 development files were not found (pkg-config gave no --cflags for sdl2/SDL2_ttf). Install the SDL2 and SDL2_ttf headers, or point PKG_CONFIG_PATH at their .pc files — on macOS put Homebrew's pkg-config first on PATH and include /opt/homebrew/opt/zlib/lib/pkgconfig)
   endif
endif

# SDL2_image is how ui/imagecache.c decodes. Without it the module still builds
# and is still swept and tested — decoding compiles out and every load reports
# failure — so a checkout that lacks the package loses coverage of one call
# rather than of the threading and eviction logic around it.
HAVE_SDL_IMAGE := $(shell pkg-config --exists SDL2_image 2>/dev/null && echo yes)
ifeq ($(HAVE_SDL_IMAGE),yes)
   IMAGE_CFLAGS := $(shell pkg-config --cflags SDL2_image) -DCOBALT_FORCE_SDL_IMAGE=1
   IMAGE_LIBS   := $(shell pkg-config --libs SDL2_image)
else
   IMAGE_CFLAGS :=
   IMAGE_LIBS   :=
endif

# Matches the main Makefile's convention: Wolfram is a sibling checkout and is
# optional. Present, it lets the sweep check Cobalt's calls against the real SDK
# signatures instead of only the no-Wolfram configuration.
WOLFRAM_ROOT ?= $(ROOT)/../wolfram
HAVE_WOLFRAM := $(wildcard $(WOLFRAM_ROOT)/include/wolfram/session.h)

# A *host* build of Wolfram, if one exists, additionally enables the link check
# below. Build it with:
#   cmake -S ../wolfram -B ../wolfram/build-host -DWOLFRAM_BUILD_EXAMPLES=OFF
#   cmake --build ../wolfram/build-host -j8 --target wolfram
WOLFRAM_HOST_BUILD ?= $(WOLFRAM_ROOT)/build-host
# .dylib alongside .so/.a: CMake names the shared library after the host's
# convention, and a macOS checkout building Wolfram for this same link check
# gets a .dylib rather than a .so.
HAVE_WOLFRAM_LIB := $(firstword $(wildcard $(WOLFRAM_HOST_BUILD)/libwolfram.so \
                                           $(WOLFRAM_HOST_BUILD)/libwolfram.$(SOEXT) \
                                           $(WOLFRAM_HOST_BUILD)/libwolfram.a))
# Wolfram pulls cJSON in through FetchContent, so the host build carries its own
# copy rather than using a system one.
WOLFRAM_CJSON := $(firstword $(wildcard \
   $(WOLFRAM_HOST_BUILD)/_deps/cjson-build/libcjson.so \
   $(WOLFRAM_HOST_BUILD)/_deps/cjson-build/libcjson.$(SOEXT) \
   $(WOLFRAM_HOST_BUILD)/_deps/cjson-build/libcjson.a))

# The entropy seed uses wolfram/update.h for SHA-256, and the touch input uses
# wolfram/drag.h, so the unit tests need a Wolfram checkout (at least v0.37.0).
# They compile those sources directly rather than linking the whole library.
ifeq ($(HAVE_WOLFRAM),)
$(error No Wolfram checkout at $(WOLFRAM_ROOT). Clone ewanc26/wolfram there, or set WOLFRAM_ROOT)
endif
WOLFRAM_SOURCES := $(WOLFRAM_ROOT)/src/update/update_core.c \
                   $(WOLFRAM_ROOT)/src/drag.c $(WOLFRAM_ROOT)/src/failure.c \
                   $(WOLFRAM_ROOT)/src/time.c $(WOLFRAM_ROOT)/src/agent/muted_words.c \
                   $(WOLFRAM_ROOT)/src/agent/moderation.c $(WOLFRAM_ROOT)/src/qr.c $(WOLFRAM_ROOT)/src/attach.c $(WOLFRAM_ROOT)/src/agent/profile_tab.c $(WOLFRAM_ROOT)/src/util.c
# time.c's datetime check is C++, so it is built apart and the link needs the C++ runtime.
WOLFRAM_CXX_OBJ := $(OUT)/wf_syntax.o
CXXRT := $(if $(filter Darwin,$(shell uname -s)),-lc++,-lstdc++)

CFLAGS  := -std=gnu11 -g -O1 -Wall -Wextra -I$(SRC) -I$(WOLFRAM_ROOT)/include $(SDL_CFLAGS) $(CJSON_CFLAGS) $(CURL_CFLAGS) \
           $(IMAGE_CFLAGS) -include $(CURDIR)/host_sdl_compat.h
LDLIBS  := $(SDL_LIBS) $(IMAGE_LIBS) $(CURL_LIBS) -lmbedcrypto -lm -lpthread

#---------------------------------------------------------------------------------
# Unit tests.
#
# Only modules that are platform-independent by construction are linked; the two
# that are not (util/paths.c, util/log.c) are replaced by host_stubs.c.
#---------------------------------------------------------------------------------
UNIT_SOURCES := \
	test_main.c \
	host_stubs.c \
	$(SRC)/cache/session_store.c \
	$(SRC)/atproto/atproto.c \
	$(SRC)/atproto/session.c \
	$(SRC)/atproto/session_auth.c \
	$(SRC)/atproto/session_read.c \
	$(SRC)/atproto/session_profile.c \
	$(SRC)/atproto/report.c \
	$(SRC)/atproto/starter_packs.c \
	$(SRC)/atproto/curated_lists.c \
	$(SRC)/atproto/session_lists.c \
	$(SRC)/atproto/session_post.c \
	$(SRC)/app/signin.c \
	$(SRC)/net/http.c \
	$(SRC)/ui/imagecache.c \
	$(SRC)/ui/videoduration.c \
	$(SRC)/ui/keyboard.c \
	$(SRC)/ui/popup.c \
	$(SRC)/ui/qrview.c \
	$(SRC)/atproto/oauth_scope.c \
	$(SRC)/ui/imageview.c \
	$(SRC)/util/rng.c \
	$(SRC)/util/clock.c \
	$(SRC)/util/userdata.c \
	$(SRC)/util/memreport.c \
	$(SRC)/atproto/feed.c \
	$(SRC)/atproto/live.c \
	$(SRC)/atproto/live_stream.c \
	$(SRC)/app/live_sync.c \
	$(SRC)/atproto/external_card.c \
	$(SRC)/atproto/prefs.c \
	$(SRC)/atproto/labels.c \
	$(WOLFRAM_SOURCES) \
	$(SRC)/app/entropyview.c \
	$(SRC)/util/entropy_gather.c \
	$(SRC)/util/entropy.c \
	$(SRC)/app/timeline.c \
	$(SRC)/app/post_queue.c \
	$(SRC)/app/queue_store.c \
	$(SRC)/app/drafts.c \
	$(SRC)/app/draft_store.c \
	$(SRC)/app/draft_view.c \
	$(SRC)/app/settings_store.c \
	$(SRC)/app/thread.c \
	$(SRC)/app/compose.c \
	$(SRC)/app/notify.c \
	$(SRC)/app/chat_thread.c \
	$(SRC)/app/messages.c \
	$(SRC)/atproto/notifications.c \
	$(SRC)/atproto/chat.c \
	$(SRC)/atproto/actor_profile.c \
	$(SRC)/app/profile.c \
	$(SRC)/atproto/actors.c \
	$(SRC)/app/graph.c \
	$(SRC)/app/search.c \
	$(SRC)/app/starter_pack.c \
	$(SRC)/ui/postcard.c \
	$(SRC)/ui/render.c \
	$(SRC)/ui/theme.c \
	$(SRC)/input/input.c \
	$(SRC)/ui/listnav.c

TEST_BIN := $(OUT)/cobalt-tests

#---------------------------------------------------------------------------------
# Compile sweep.
#
# Everything except the translation units that reach for devkitPro headers:
#   net/net.c     - <nn/ac.h>
#   util/log.c    - <coreinit/debug.h>, Aroma's logging module
#   util/paths.c  - <whb/sdcard.h>
#   util/heap.c   - <coreinit/memheap.h>
# Those are covered by the hardware pass, which is the only place they can be.
#
# main.c is swept, and matters: it owns the startup and shutdown ordering, which
# is exactly the code a hardware pass is slowest to tell you about. The Wii U
# window flags it needs are stubbed in host_sdl_compat.h. It is kept out of the
# link check below only because linkcheck_main.c supplies that binary's main().
#---------------------------------------------------------------------------------
SWEEP_SOURCES := $(filter-out \
	$(SRC)/net/net.c $(SRC)/util/log.c $(SRC)/util/paths.c $(SRC)/util/heap.c, \
	$(wildcard $(SRC)/*.c $(SRC)/*/*.c))

LINK_SOURCES := $(filter-out $(SRC)/main.c, $(SWEEP_SOURCES))

.PHONY: all check sweep linkcheck e2e snapshot sim bench clean

all: sweep linkcheck check

#---------------------------------------------------------------------------------
sweep:
	@echo "sweep ... $(words $(SWEEP_SOURCES)) files (no Wolfram)"
	@for f in $(SWEEP_SOURCES); do \
		$(CC) -fsyntax-only $(CFLAGS) -Werror $$f || exit 1; \
	done
ifeq ($(HAVE_WOLFRAM),)
	@echo "sweep ... skipping the Wolfram configuration ($(WOLFRAM_ROOT) not found)"
else
	@echo "sweep ... same files against $(WOLFRAM_ROOT)"
	@for f in $(SWEEP_SOURCES); do \
		$(CC) -fsyntax-only $(CFLAGS) -Werror -DCOBALT_HAS_WOLFRAM=1 \
			-I$(WOLFRAM_ROOT)/include $(CJSON_CFLAGS) $$f || exit 1; \
	done
endif
	@echo "sweep ... ok"

#---------------------------------------------------------------------------------
# Link check.
#
# The sweep above is -fsyntax-only and therefore never resolves a symbol: a
# function deleted while callers remained compiles clean and fails only at link
# time. The unit-test binary catches that, but only for the without-Wolfram
# configuration — so the halves of feed.c, notifications.c and session.c behind
# COBALT_HAS_WOLFRAM had no link coverage at all. This gives them some.
#
# Needs a host build of Wolfram and is skipped without one, so a checkout with
# only the headers still gets the sweep and the unit tests.
#---------------------------------------------------------------------------------
LINK_BIN := $(OUT)/cobalt-linkcheck

linkcheck:
ifeq ($(HAVE_WOLFRAM_LIB),)
	@echo "linkcheck ... skipped (no host Wolfram build at $(WOLFRAM_HOST_BUILD))"
else
	@echo "linkcheck ... linking the Wolfram configuration"
	@mkdir -p $(OUT)
	@$(CC) $(CFLAGS) -DCOBALT_HAS_WOLFRAM=1 -I$(WOLFRAM_ROOT)/include \
		$(CJSON_CFLAGS) -o $(LINK_BIN) \
		linkcheck_main.c linkcheck_stubs.c host_stubs.c $(LINK_SOURCES) \
		$(HAVE_WOLFRAM_LIB) $(WOLFRAM_CJSON) $(LDLIBS) \
		-Wl,-rpath,$(abspath $(WOLFRAM_HOST_BUILD)) \
		-Wl,-rpath,$(abspath $(dir $(WOLFRAM_CJSON)))
	@echo "linkcheck ... ok"
endif

#---------------------------------------------------------------------------------
# End-to-end and snapshot runs against Wolfram's mock PDS. They use the same
# host build the link check does — the checkout's own build-host directory:
#   cmake -S ../wolfram -B ../wolfram/build-host -DWOLFRAM_BUILD_TEST_HTTPD=ON
#   cmake --build ../wolfram/build-host -j8 --target wolfram
# (E2E_BUILD overrides the path) and libmicrohttpd.
#---------------------------------------------------------------------------------
E2E_BUILD ?= $(WOLFRAM_ROOT)/build-host
E2E_BIN   := $(OUT)/cobalt-e2e
E2E_SOURCES := $(filter-out $(SRC)/main.c, $(SWEEP_SOURCES))
MHD_LIBS  := $(shell pkg-config --libs libmicrohttpd 2>/dev/null || echo -L/opt/homebrew/lib -lmicrohttpd)

e2e:
	@mkdir -p $(OUT)/e2e-data
	@$(CC) $(CFLAGS) -DCOBALT_HAS_WOLFRAM=1 -DCOBALT_E2E_HOST=1 -D_GNU_SOURCE -I$(WOLFRAM_ROOT)/include $(CJSON_CFLAGS) \
		-o $(E2E_BIN) e2e_main.c linkcheck_stubs.c host_stubs.c $(WOLFRAM_ROOT)/test/mock_pds.c \
		$(E2E_SOURCES) $(E2E_BUILD)/libwolfram.$(SOEXT) $(E2E_BUILD)/_deps/cjson-build/libcjson.$(SOEXT) \
		$(MHD_LIBS) $(LDLIBS) -ldl -Wl,-rpath,$(abspath $(E2E_BUILD)) \
		-Wl,-rpath,$(abspath $(E2E_BUILD))/_deps/cjson-build
	@./$(E2E_BIN) $(OUT)/e2e-data

SNAP_BIN := $(OUT)/cobalt-snapshot

snapshot:
	@mkdir -p $(OUT)/snapshot
	@$(CC) $(CFLAGS) -DCOBALT_HAS_WOLFRAM=1 -DCOBALT_E2E_HOST=1 -I$(WOLFRAM_ROOT)/include $(CJSON_CFLAGS) \
		-o $(SNAP_BIN) snapshot_main.c linkcheck_stubs.c host_stubs.c $(WOLFRAM_ROOT)/test/mock_pds.c $(E2E_SOURCES) \
		$(E2E_BUILD)/libwolfram.$(SOEXT) $(E2E_BUILD)/_deps/cjson-build/libcjson.$(SOEXT) \
		$(MHD_LIBS) $(LDLIBS) -Wl,-rpath,$(abspath $(E2E_BUILD)) -Wl,-rpath,$(abspath $(E2E_BUILD))/_deps/cjson-build
	@./$(SNAP_BIN) $(OUT)/snapshot ../romfs/font.ttf

BENCH_BIN := $(OUT)/cobalt-bench
BENCH_FRAMES ?= 300

# Frame benchmark: the real app and renderer on the dummy video driver, timing
# each phase and counting the text work behind it. Needs the same host Wolfram
# build as the simulator (E2E_BUILD) because it drives the app against the mock
# PDS. Compares a before against an after on one machine; a console number still
# has to come from a console. `bench-layout` skips SDL draw calls so the same
# scenarios time the app's own layout work instead of the host software blitter.
BENCH_BUILD = $(CC) $(CFLAGS) -DCOBALT_HAS_WOLFRAM=1 -DCOBALT_E2E_HOST=1 -I$(WOLFRAM_ROOT)/include $(CJSON_CFLAGS) \
		-o $(BENCH_BIN) bench_main.c linkcheck_stubs.c host_stubs.c $(WOLFRAM_ROOT)/test/mock_pds.c $(E2E_SOURCES) \
		$(E2E_BUILD)/libwolfram.$(SOEXT) $(E2E_BUILD)/_deps/cjson-build/libcjson.$(SOEXT) \
		$(MHD_LIBS) $(LDLIBS) -Wl,-rpath,$(abspath $(E2E_BUILD)) -Wl,-rpath,$(abspath $(E2E_BUILD))/_deps/cjson-build
BENCH_ARGS = $(OUT)/bench-data ../romfs/font.ttf $(BENCH_FRAMES)

bench:
	@mkdir -p $(OUT)/bench-data
	@$(BENCH_BUILD)
	@./$(BENCH_BIN) $(BENCH_ARGS)

bench-layout:
	@mkdir -p $(OUT)/bench-data
	@$(BENCH_BUILD)
	@./$(BENCH_BIN) $(BENCH_ARGS) --layout

SIM_BIN := $(OUT)/cobalt-sim

# Live two-window simulator: the real app/renderer on a real SDL video driver.
# Extra flags go through SIM_ARGS, e.g. `make -C tests sim SIM_ARGS=--live`.
sim:
	@mkdir -p $(OUT)
	@$(CC) $(CFLAGS) -DCOBALT_HAS_WOLFRAM=1 -DCOBALT_E2E_HOST=1 -I$(WOLFRAM_ROOT)/include $(CJSON_CFLAGS) \
		-o $(SIM_BIN) sim_main.c linkcheck_stubs.c host_stubs.c $(WOLFRAM_ROOT)/test/mock_pds.c $(E2E_SOURCES) \
		$(E2E_BUILD)/libwolfram.$(SOEXT) $(E2E_BUILD)/_deps/cjson-build/libcjson.$(SOEXT) \
		$(MHD_LIBS) $(LDLIBS) -Wl,-rpath,$(abspath $(E2E_BUILD)) -Wl,-rpath,$(abspath $(E2E_BUILD))/_deps/cjson-build
	@cd .. && ./tests/$(SIM_BIN) $(SIM_ARGS)

check: $(TEST_BIN)
	@mkdir -p $(SCRATCH)
	@./$(TEST_BIN) $(SCRATCH)

$(WOLFRAM_CXX_OBJ): $(WOLFRAM_ROOT)/cpp/wolfram/syntax.cpp
	@mkdir -p $(OUT)
	@$(CXX) -std=c++17 -O1 -I$(WOLFRAM_ROOT)/include -c -o $@ $<

$(TEST_BIN): $(UNIT_SOURCES) $(WOLFRAM_CXX_OBJ)
	@mkdir -p $(OUT)
	@$(CC) $(CFLAGS) -o $@ $(UNIT_SOURCES) $(WOLFRAM_CXX_OBJ) $(LDLIBS) $(CXXRT) $(CJSON_LIBS)

#---------------------------------------------------------------------------------
clean:
	@rm -rf $(OUT)
