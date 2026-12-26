#---------------------------------------------------------------------------------
.SUFFIXES:
#---------------------------------------------------------------------------------

TOPDIR ?= $(CURDIR)

#---------------------------------------------------------------------------------
# `make test` runs on the build machine and must work on a checkout with no
# devkitPro installed, so the toolchain requirement is scoped to the goals that
# actually need it. An empty goal list means the default target, which does.
#---------------------------------------------------------------------------------
HOST_ONLY_GOALS	:=	test
REQUESTED_GOALS	:=	$(if $(MAKECMDGOALS),$(MAKECMDGOALS),all)

ifneq ($(filter-out $(HOST_ONLY_GOALS),$(REQUESTED_GOALS)),)

ifeq ($(strip $(DEVKITPRO)),)
$(error "Please set DEVKITPRO in your environment. export DEVKITPRO=<path to>devkitPro")
endif

ifeq ($(strip $(DEVKITPPC)),)
$(error "Please set DEVKITPPC in your environment. export DEVKITPPC=<path to>devkitPPC")
endif

include $(DEVKITPRO)/wut/share/wut_rules

endif

#---------------------------------------------------------------------------------
# TARGET is the name of the output
# BUILD is the directory where object files & intermediate files will be placed
# SOURCES is a list of directories containing source code
# DATA is a list of directories containing data files to embed
# INCLUDES is a list of directories containing extra header files
# CONTENT is the directory bundled into the WUHB as /vol/content
#---------------------------------------------------------------------------------
TARGET		:=	cobalt
BUILD		:=	build
SOURCES		:=	src src/app src/audio src/ui src/input src/net src/atproto src/cache src/update src/util
CPPSOURCES	:=	cpp
DATA		:=
INCLUDES	:=	src
CONTENT		:=	romfs

#---------------------------------------------------------------------------------
# WUHB packaging metadata
#---------------------------------------------------------------------------------
APP_NAME	:=	Cobalt
APP_SHORT_NAME	:=	Cobalt
APP_AUTHOR	:=	Ewan C
ICON		:=	assets/icon.png
TV_SPLASH	:=	assets/tv_splash.png
DRC_SPLASH	:=	assets/drc_splash.png

WIIU_PORTLIBS	:=	$(PORTLIBS_PATH)/wiiu

#---------------------------------------------------------------------------------
# Wolfram — Ewan's C AT Protocol SDK, built for Wii U as a sibling checkout.
#
# AGENTS.md §8: use Wolfram rather than growing a second ATProto implementation
# inside Cobalt. It is optional at build time so the app still compiles without
# a Wolfram checkout; COBALT_HAS_WOLFRAM gates the code that uses it.
#
# Build the dependency first with:
#   cd ../wolfram && DEVKITPRO=/opt/devkitpro cmake -S . -B build-wiiu \
#       -DCMAKE_TOOLCHAIN_FILE=$PWD/.devdeps/wiiu.cmake -DWOLFRAM_BUILD_WIIU=ON \
#       -DWOLFRAM_BUILD_TESTS=OFF -DWOLFRAM_BUILD_EXAMPLES=OFF
#   cmake --build build-wiiu -j8 --target wolfram
#---------------------------------------------------------------------------------
# $(TOPDIR), not $(CURDIR): this file is re-parsed by the sub-make running
# inside $(BUILD), where CURDIR is the build directory and the sibling path
# would silently miss — leaving Wolfram quietly un-linked.
WOLFRAM_ROOT	?=	$(TOPDIR)/../wolfram
WOLFRAM_BUILD	?=	$(WOLFRAM_ROOT)/build-wiiu
WOLFRAM_LIB	:=	$(WOLFRAM_BUILD)/libwolfram.a

# The version of the Wolfram checkout being linked, read from its CMake project()
# line. Wolfram exposes no version header to a plain Makefile build, so this is the
# only place the number can come from. wolfram.ref is the pin; a mismatch is a
# warning, not an error, so a developer can build against a newer checkout.
WOLFRAM_VERSION	:=	$(shell sed -n 's/^  VERSION \([0-9.]*\).*/\1/p' $(WOLFRAM_ROOT)/CMakeLists.txt 2>/dev/null | head -1)
WOLFRAM_PIN	:=	$(shell tr -d '[:space:]' < $(TOPDIR)/wolfram.ref 2>/dev/null | sed 's/^v//')
ifneq ($(WOLFRAM_VERSION),$(WOLFRAM_PIN))
$(warning *** Wolfram checkout is $(or $(WOLFRAM_VERSION),unknown), but wolfram.ref pins $(or $(WOLFRAM_PIN),nothing). ***)
endif

ifneq ($(wildcard $(WOLFRAM_LIB)),)
	WOLFRAM_CFLAGS	:=	-DCOBALT_HAS_WOLFRAM=1 \
				-DCOBALT_WOLFRAM_VERSION=\"$(or $(WOLFRAM_VERSION),unknown)\" \
				-I$(WOLFRAM_ROOT)/include \
				-I$(WOLFRAM_BUILD)/_deps/cjson-src
	WOLFRAM_LIBS	:=	$(WOLFRAM_LIB) \
				$(WOLFRAM_BUILD)/_deps/cjson-build/libcjson.a \
				$(WOLFRAM_BUILD)/_deps/libcbor-build/src/libcbor.a
else
	# The entropy seed includes wolfram/update.h either way, so the headers are
	# found even when the library is not built.
	WOLFRAM_CFLAGS	:=	-I$(WOLFRAM_ROOT)/include
	WOLFRAM_LIBS	:=
endif

ifeq ($(wildcard $(WOLFRAM_LIB)),)
$(warning *** Wolfram is not built at $(WOLFRAM_LIB) -- building WITHOUT protocol support. Every ATProto call will fail at runtime, and the entropy seed will not link (it uses wolfram/update.h). To fix: build Wolfram for Wii U first (see the comment above WOLFRAM_ROOT), then re-run make. ***)
endif

#---------------------------------------------------------------------------------
# options for code generation
#---------------------------------------------------------------------------------
CFLAGS	=	-g -Wall -Wextra -O2 -ffunction-sections -fdata-sections \
			$(MACHDEP) \
			$(INCLUDE) \
			-D__WIIU__ -DESPRESSO -DCURL_STATICLIB \
			-I$(WIIU_PORTLIBS)/include/SDL2 \
			$(WOLFRAM_CFLAGS)

CXXFLAGS	=	$(CFLAGS) -std=gnu++17 -fno-exceptions -fno-rtti

ASFLAGS	:=	-g $(MACHDEP)
LDFLAGS	=	$(RPXSPECS) -g $(MACHDEP) -Wl,-Map,$(notdir $*.map)

#---------------------------------------------------------------------------------
# any extra libraries we wish to link with the project
# Order matters: dependers first, dependees last
#---------------------------------------------------------------------------------
# SDL2_image is statically linked against its decoders (devkitPro builds it
# --disable-*-shared, which is required: there is no dynamic loader here), so
# libjpeg/libpng/libwebp have to appear explicitly and after it.
LIBS	:=	-lSDL2_ttf -lSDL2_image -lSDL2 \
			$(WOLFRAM_LIBS) \
			-lcurl -lmbedtls -lmbedx509 -lmbedcrypto \
			-lharfbuzz -lfreetype -ljpeg -lwebp -lpng16 -lbz2 \
			-lbrotlidec -lbrotlicommon -lz \
			-lwut -lm

#---------------------------------------------------------------------------------
# list of directories containing libraries, this must be the top level containing
# include and lib
#---------------------------------------------------------------------------------
LIBDIRS	:=	$(WIIU_PORTLIBS) $(PORTLIBS_PATH)/ppc $(WUT_ROOT)

#---------------------------------------------------------------------------------
# no real need to edit anything past this point unless you need to add additional
# rules for different file extensions
#---------------------------------------------------------------------------------
ifneq ($(BUILD),$(notdir $(CURDIR)))
#---------------------------------------------------------------------------------

export OUTPUT	:=	$(CURDIR)/$(TARGET)
export TOPDIR	:=	$(CURDIR)

export VPATH	:=	$(foreach dir,$(SOURCES),$(CURDIR)/$(dir)) \
					$(foreach dir,$(CPPSOURCES),$(CURDIR)/$(dir)) \
					$(foreach dir,$(DATA),$(CURDIR)/$(dir))

export DEPSDIR	:=	$(CURDIR)/$(BUILD)

CFILES		:=	$(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.c)))
CPPFILES	:=	$(foreach dir,$(CPPSOURCES),$(notdir $(wildcard $(dir)/*.cpp)))
SFILES		:=	$(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.s)))
BINFILES	:=	$(foreach dir,$(DATA),$(notdir $(wildcard $(dir)/*.*)))

#---------------------------------------------------------------------------------
# use CXX for linking C++ projects, CC for standard C
#---------------------------------------------------------------------------------
# Wolfram is partly C++ (richtext), so linking it needs the C++ driver even
# though every Cobalt source is C.
ifeq ($(strip $(CPPFILES))$(strip $(WOLFRAM_LIBS)),)
	export LD	:=	$(CC)
else
	export LD	:=	$(CXX)
endif

export OFILES_BIN		:=	$(addsuffix .o,$(BINFILES))
export OFILES_SOURCES	:=	$(CPPFILES:.cpp=.o) $(CFILES:.c=.o) $(SFILES:.s=.o)
export OFILES			:=	$(OFILES_BIN) $(OFILES_SOURCES)

export HFILES_BIN	:=	$(addsuffix .h,$(subst .,_,$(BINFILES)))

export INCLUDE	:=	$(foreach dir,$(INCLUDES),-I$(CURDIR)/$(dir)) \
					$(foreach dir,$(LIBDIRS),-I$(dir)/include) \
					-I$(CURDIR)/$(BUILD)

export LIBPATHS	:=	$(foreach dir,$(LIBDIRS),-L$(dir)/lib)

#---------------------------------------------------------------------------------
# WUHB metadata is consumed by wut_rules inside the build directory, so the paths
# it references have to be absolute and exported into that sub-make's environment.
#---------------------------------------------------------------------------------
ifneq ($(strip $(CONTENT)),)
	export APP_CONTENT := $(TOPDIR)/$(CONTENT)
endif

ifneq ($(strip $(ICON)),)
	export APP_ICON := $(TOPDIR)/$(ICON)
else ifneq ($(wildcard $(TOPDIR)/$(TARGET).png),)
	export APP_ICON := $(TOPDIR)/$(TARGET).png
endif

ifneq ($(strip $(TV_SPLASH)),)
	export APP_TV_SPLASH := $(TOPDIR)/$(TV_SPLASH)
endif

ifneq ($(strip $(DRC_SPLASH)),)
	export APP_DRC_SPLASH := $(TOPDIR)/$(DRC_SPLASH)
endif

export APP_NAME
export APP_SHORTNAME := $(APP_SHORT_NAME)
export APP_AUTHOR

#---------------------------------------------------------------------------------
# TLS trust store.
#
# devkitPro's wiiu-curl is built against mbedTLS and the Wii U has no system
# certificate store behind it, so without an explicit CA bundle every HTTPS
# request fails verification. Cobalt ships one in its romfs and points Wolfram
# at it (see src/atproto/session.c).
#
# It is fetched rather than committed: the Mozilla set expires, and a stale
# bundle fails in a way that reads as a network bug rather than an out-of-date
# trust store. Run `make cacert` to force a refresh.
#---------------------------------------------------------------------------------
CACERT	:=	$(TOPDIR)/$(CONTENT)/cacert.pem

.PHONY: $(BUILD) all clean run bundle cacert tidy-cacert stash-bundle test buildinfo

#---------------------------------------------------------------------------------
all: $(BUILD)

# Stamp the commit and build number into a generated header, rewriting it only
# when it changes so an unchanged tree does not recompile.
BUILDINFO	:=	$(TOPDIR)/src/util/buildinfo_gen.h

buildinfo:
	@c=$$(git -C $(TOPDIR) describe --tags --always --dirty 2>/dev/null || echo unknown); \
	n=$$(git -C $(TOPDIR) rev-list --count HEAD 2>/dev/null || echo 0); \
	d=$$(date +%Y-%m-%d); \
	printf '#pragma once\n#define COBALT_BUILD_COMMIT "%s"\n#define COBALT_BUILD_NUMBER %s\n#define COBALT_BUILD_DATE "%s"\n' "$$c" "$$n" "$$d" > $(BUILDINFO).tmp; \
	if cmp -s $(BUILDINFO).tmp $(BUILDINFO); then rm $(BUILDINFO).tmp; else mv $(BUILDINFO).tmp $(BUILDINFO); echo "buildinfo ... $$n $$c"; fi

$(BUILD): $(CACERT) buildinfo tidy-cacert
	@[ -d $@ ] || mkdir -p $@
	@$(MAKE) --no-print-directory -C $(BUILD) -f $(CURDIR)/Makefile

# Deliberately not a hard failure. An offline build still produces a working
# RPX; it just cannot reach a PDS, and the diagnostics screen says so rather
# than the app failing mysteriously at the first request.
$(CACERT):
	@echo cacert ...
	@$(TOPDIR)/tools/fetch_cacert.sh $@ || \
		echo "cacert ... WARNING: no trust store bundled — HTTPS will fail on console"

# romfs/ is packaged whole, and older versions of the fetch script left a killed
# fetch's files there. Order-only, so it never runs beside the fetch above.
tidy-cacert: | $(CACERT)
	@rm -f $(CACERT).tmp.*

# Asked for by name, so a failed fetch is an error. The script only replaces the
# bundle once the new one has passed its checks.
cacert:
	@$(TOPDIR)/tools/fetch_cacert.sh $(CACERT)

#---------------------------------------------------------------------------------
clean:
	@echo clean ...
	@rm -fr $(BUILD) dist $(OUTPUT).elf $(OUTPUT).rpx $(OUTPUT).wuhb
	@$(MAKE) --no-print-directory -C tests clean

#---------------------------------------------------------------------------------
# Host-side checks. Builds nothing for the console — it exists so a typo or a
# changed Wolfram signature is caught before an SD-card round trip, since there
# is no emulator in this workflow (AGENTS.md §10). See tests/README.md.
test:
	@$(MAKE) --no-print-directory -C tests

#---------------------------------------------------------------------------------
run: all
	@echo "Copy $(OUTPUT).wuhb to sd:/wiiu/apps/ or push it over Aroma's FTP server"

#---------------------------------------------------------------------------------
# The bundle carries a per-installation entropy seed alongside the WUHB. It is
# generated here, never committed, and must not be shared between consoles:
# Wolfram's DRBG is deterministic, so a common seed would give every install
# identical key material. Cobalt reads it from sd:/wiiu/apps/cobalt/entropy.bin
# (see src/util/entropy.h) and rotates it on every boot.
stash-bundle:
	@# Move an earlier package out of dist/ first, so a failed build or a refusal
	@# cannot leave it looking like the new one. The entropy seed stays.
	@if [ -f dist/wiiu/apps/$(TARGET).wuhb ]; then \
		mkdir -p $(BUILD) && mv -f dist/wiiu/apps/$(TARGET).wuhb $(BUILD)/$(TARGET).wuhb.previous && \
		echo "bundle ... moved the earlier package to $(BUILD)/$(TARGET).wuhb.previous"; \
	fi

bundle: stash-bundle all
	@if [ -z "$(WOLFRAM_LIBS)" ]; then \
		echo "bundle ... REFUSED: Wolfram is not linked — every ATProto call in this build would fail." >&2; \
		echo "bundle ... Build it first (see the Wolfram comment in the Makefile), then re-run make bundle." >&2; \
		exit 1; \
	fi
	@MAX_CA_AGE_DAYS=36500 $(TOPDIR)/tools/fetch_cacert.sh --check $(CACERT) || { \
		echo "bundle ... REFUSED: no usable trust store, so the app could not connect." >&2; \
		echo "bundle ... Run make cacert, then make bundle again." >&2; \
		exit 1; \
	}
	@# Pack again: the check above is of romfs/, and an existing .wuhb may
	@# predate the trust store whatever the file dates say.
	@$(MAKE) --no-print-directory -C $(BUILD) -f $(CURDIR)/Makefile -W $(OUTPUT).rpx
	@mkdir -p dist/wiiu/apps/$(TARGET)
	@# Written outside dist/ and moved in only when whole: an existing seed is
	@# kept, so a failed openssl must not leave one behind.
	@if [ ! -e "dist/wiiu/apps/$(TARGET)/entropy.bin" ]; then \
		mkdir -p $(BUILD) && \
		openssl rand 64 > $(BUILD)/entropy.bin.tmp && \
		{ [ $$(wc -c < $(BUILD)/entropy.bin.tmp) -eq 64 ] || \
			{ echo "bundle ... openssl did not write a whole entropy seed" >&2; false; }; } && \
		mv $(BUILD)/entropy.bin.tmp "dist/wiiu/apps/$(TARGET)/entropy.bin" && \
		echo bundle ... generated a fresh per-installation entropy seed; \
	fi
	@# The app takes a seed of exactly 64 bytes. One that is not is left for its
	@# owner to delete, and nothing is packaged beside it.
	@if [ ! -f "dist/wiiu/apps/$(TARGET)/entropy.bin" ] || \
		[ "$$(wc -c < "dist/wiiu/apps/$(TARGET)/entropy.bin" | tr -d ' ')" != 64 ]; then \
		echo "bundle ... REFUSED: dist/wiiu/apps/$(TARGET)/entropy.bin is not a 64-byte entropy seed." >&2; \
		echo "bundle ... Delete dist/wiiu/apps/$(TARGET)/entropy.bin, then run make bundle again." >&2; \
		exit 1; \
	fi
	@cp $(OUTPUT).wuhb dist/wiiu/apps/
	@echo bundle ... dist/wiiu/apps/$(TARGET).wuhb

#---------------------------------------------------------------------------------
else
.PHONY:	all

DEPENDS	:=	$(OFILES:.o=.d)

#---------------------------------------------------------------------------------
# main targets
#---------------------------------------------------------------------------------
all		:	$(OUTPUT).wuhb

# wut packages everything in romfs/ but watches only the icon and splash images,
# so a refreshed trust store has to be named for the .wuhb to be repacked.
$(OUTPUT).wuhb	:	$(wildcard $(APP_CONTENT)/cacert.pem)

$(OUTPUT).wuhb	:	$(OUTPUT).rpx
$(OUTPUT).rpx	:	$(OUTPUT).elf
$(OUTPUT).elf	:	$(OFILES)

$(OFILES_SOURCES) : $(HFILES_BIN)

#---------------------------------------------------------------------------------
# rule for embedding raw binary data into the executable
#---------------------------------------------------------------------------------
%.bin.o	%_bin.h :	%.bin
	@echo $(notdir $<)
	@$(bin2o)

-include $(DEPENDS)

#---------------------------------------------------------------------------------
endif
#---------------------------------------------------------------------------------
