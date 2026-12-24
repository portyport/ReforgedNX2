ZIP_URL  := https://archive.org/download/warcraft-iii-installer-enus/Warcraft-III-1.29.2-enUS.zip
ZIP_FILE := Warcraft-III-1.29.2-enUS.zip
DATA_DIR := data

WC3DATA  := data/Warcraft\ III
DEMODATA := data/Warcraft3demo
MPQ      := $(WC3DATA)/War3.mpq
MAP      := Maps/Campaign/Human02.w3m

WC3_DIR := games/warcraft-3
WC3_JASS_DIR := $(WC3_DIR)/jass
WC3_LUA_DIR := $(WC3_DIR)/lua
WC3_SHEET_DIR := $(WC3_DIR)/sheet
WC3_TEST_DIR := $(WC3_DIR)/tests
WC3_GAME_DIR := $(WC3_DIR)/game

WC3_CFLAGS := $(CFLAGS) -I$(WC3_DIR) -I$(WC3_DIR)/common -I$(WC3_DIR)/game -I$(WC3_DIR)/game/api -I$(WC3_DIR)/game/skills -DWC3 -DUSE_FOGOFWAR -DBZ_GAME=\"warcraft-3\"

# EOS is proprietary and supplied by the developer; SDK-free builds remain supported.
EOS ?= 0
ifeq ($(filter $(EOS),0 1),)
$(error EOS must be 0 or 1)
endif
EOS_SDK_ROOT ?= data/eos/SDK
WC3_EOS_CFLAGS :=
WC3_EOS_LIBS :=
WC3_EOS_RUNTIME :=
EOS_CONFIG_FILE ?=
EOS_CODESIGN_IDENTITY ?= -
EOS_RUNTIME_SIGN :=
ifeq ($(EOS),1)
ifeq ($(wildcard $(EOS_SDK_ROOT)/Include/eos_sdk.h),)
$(error EOS=1 requires the C SDK at EOS_SDK_ROOT=$(EOS_SDK_ROOT))
endif
WC3_EOS_CFLAGS := -DBZ_EOS -I$(EOS_SDK_ROOT)/Include
ifeq ($(OS),Windows_NT)
EOS_RUNTIME_NAME := EOSSDK-Win64-Shipping.dll
EOS_RUNTIME_DIR := $(BIN_DIR)
WC3_EOS_LIBS := -L$(EOS_SDK_ROOT)/Bin -l:$(EOS_RUNTIME_NAME)
else ifeq ($(UNAME_S),Darwin)
EOS_RUNTIME_NAME := libEOSSDK-Mac-Shipping.dylib
EOS_RUNTIME_DIR := $(LIB_DIR)
WC3_EOS_LIBS := -L$(EOS_SDK_ROOT)/Bin -lEOSSDK-Mac-Shipping
WC3_EOS_LIBS += -framework CoreFoundation
# Sign the build copy; preserve the SDK archive and its original library.
EOS_RUNTIME_SIGN := codesign --force --sign '$(EOS_CODESIGN_IDENTITY)'
else ifeq ($(UNAME_S),Linux)
EOS_RUNTIME_DIR := $(LIB_DIR)
ifeq ($(shell uname -m),aarch64)
EOS_RUNTIME_NAME := libEOSSDK-LinuxArm64-Shipping.so
WC3_EOS_LIBS := -L$(EOS_SDK_ROOT)/Bin -lEOSSDK-LinuxArm64-Shipping
else
EOS_RUNTIME_NAME := libEOSSDK-Linux-Shipping.so
WC3_EOS_LIBS := -L$(EOS_SDK_ROOT)/Bin -lEOSSDK-Linux-Shipping
endif
else
$(error EOS=1 is supported on macOS, Linux and Windows x64)
endif
WC3_EOS_RUNTIME := $(EOS_RUNTIME_DIR)/$(EOS_RUNTIME_NAME)
$(WC3_EOS_RUNTIME): $(EOS_SDK_ROOT)/Bin/$(EOS_RUNTIME_NAME) | $(EOS_RUNTIME_DIR)
	@rm -f $@
	@$(if $(EOS_RUNTIME_SIGN),cat $< > $@,cp $< $@)
	@$(if $(EOS_RUNTIME_SIGN),$(EOS_RUNTIME_SIGN) $@,true)
endif

# Bundle a restricted player credential only when explicitly supplied by packaging.
.PHONY: install-eos-config
install-eos-config: install-share
ifeq ($(EOS),1)
ifneq ($(EOS_CONFIG_FILE),)
	@test -f '$(EOS_CONFIG_FILE)' || { echo 'EOS_CONFIG_FILE does not exist' >&2; exit 1; }
	@cp '$(EOS_CONFIG_FILE)' $(SHARE_INSTALL)/warcraft-3/eos.cfg
endif
endif

# Rebuild executables when changing SDK mode even when source timestamps are unchanged.
EOS_BUILD_CONFIG := $(BIN_DIR)/.eos-build-config
.PHONY: eos-build-config-force
$(EOS_BUILD_CONFIG): eos-build-config-force | $(BIN_DIR)
	@echo '$(EOS) $(abspath $(EOS_SDK_ROOT)) $(EOS_CODESIGN_IDENTITY)' > $@.tmp
	@cmp -s $@.tmp $@ || cp $@.tmp $@
	@rm -f $@.tmp
ifeq ($(EOS),1)
$(WC3_EOS_RUNTIME): $(EOS_BUILD_CONFIG)
endif

# A new OWW_VERSION rebuilds the executables that report it, even when no source changed.
VERSION_BUILD_CONFIG := $(BIN_DIR)/.version
.PHONY: version-build-config-force
$(VERSION_BUILD_CONFIG): version-build-config-force | $(BIN_DIR)
	@echo '$(OWW_VERSION)' > $@.tmp
	@cmp -s $@.tmp $@ || cp $@.tmp $@
	@rm -f $@.tmp

# Changing optional module flags must invalidate both normal and test libraries.
WC3_SC2API_BUILD_CONFIG := $(LIB_DIR)/.wc3-sc2api-build-config
.PHONY: wc3-sc2api-build-config-force
$(WC3_SC2API_BUILD_CONFIG): wc3-sc2api-build-config-force | $(LIB_DIR)
	@echo '$(SC2API) $(PROTOBUF) $(WC3_SC2API_CFLAGS) $(WC3_PROTOBUF_LIBS)' > $@.tmp
	@cmp -s $@.tmp $@ || cp $@.tmp $@
	@rm -f $@.tmp

# Optional long-form media support (pre-rendered movies and background music).
# Keep the dependency surface to the five FFmpeg libraries required for container
# demux, decode, pixel conversion and audio resampling.
# Windows builds enable it by default when the MSYS2 FFmpeg packages are present,
# so local builds keep movie/music playback; pass FFMPEG=0 to build without it.
FFMPEG_PKGS := libavformat libavcodec libavutil libswscale libswresample
ifeq ($(OS),Windows_NT)
FFMPEG ?= $(shell pkg-config --exists $(FFMPEG_PKGS) 2>/dev/null && echo 1 || echo 0)
else
FFMPEG ?= 0
endif
WC3_FFMPEG_LIBS :=
ifeq ($(FFMPEG),1)
ifeq ($(shell pkg-config --exists $(FFMPEG_PKGS) && echo yes),)
$(error FFMPEG=1 requires pkg-config packages: $(FFMPEG_PKGS). On MSYS2 install mingw-w64-x86_64-ffmpeg and mingw-w64-x86_64-pkgconf, or pass FFMPEG=0)
endif
WC3_CFLAGS += -DBZ_FFMPEG $(shell pkg-config --cflags $(FFMPEG_PKGS))
WC3_FFMPEG_LIBS := $(shell pkg-config --libs $(FFMPEG_PKGS))
else
# Without FFmpeg the menus' and the launcher's MP3 music streams through the vendored minimp3 (cl_music.c, as Android
# builds it; docs/games/warcraft-3/music.md). Movies still need FFmpeg.
WC3_CFLAGS += -DBZ_MUSIC_MP3
endif

# Optional SC2API compatibility core. This remains game-module-owned: enabling
# it must not add Warcraft-specific branches to the generic engine/server.
# Protobuf is an independent opt-in dependency: SC2API=1 builds the internal
# compatibility/adaptation and wire layers without requiring libprotobuf-c,
# while PROTOBUF=1 enables optional protobuf tooling/linkage.
# Default builds probe for neither feature nor dependency.
SC2API ?= 0
PROTOBUF ?= 0
SC2API_PROTO_DIR ?=
SC2API_PROTO_GEN_DIR := build/generated/wc3-sc2api/protocol
SC2API_C_GEN_DIR := build/generated/wc3-sc2api/c
PROTOC_C ?= protoc-c
WC3_SC2API_CFLAGS :=
WC3_PROTOBUF_LIBS :=

ifeq ($(filter $(SC2API),0 1),)
$(error SC2API must be 0 or 1)
endif
ifeq ($(filter $(PROTOBUF),0 1),)
$(error PROTOBUF must be 0 or 1)
endif
ifeq ($(SC2API),1)
WC3_SC2API_CFLAGS += -DWC3_SC2API
endif
ifeq ($(PROTOBUF),1)
PROTOBUF_PKG := libprotobuf-c
ifeq ($(shell pkg-config --exists $(PROTOBUF_PKG) && echo yes),)
$(error PROTOBUF=1 requires pkg-config package: $(PROTOBUF_PKG))
endif
WC3_SC2API_CFLAGS += -DWC3_PROTOBUF $(shell pkg-config --cflags $(PROTOBUF_PKG))
WC3_PROTOBUF_LIBS := $(shell pkg-config --libs $(PROTOBUF_PKG))
endif

ifeq ($(WC3_FOW_PACKED_MASK),1)
WC3_CFLAGS += -DWC3_FOW_PACKED_MASK
endif
ifeq ($(WC3_DEBUG_GLUE),1)
	WC3_CFLAGS += -DWC3_DEBUG_GLUE
endif
ifeq ($(WC3_DEBUG_ROUTING),1)
	WC3_CFLAGS += -DWC3_DEBUG_ROUTING
endif
ifeq ($(WC3_DEBUG_AI),1)
	WC3_CFLAGS += -DWC3_DEBUG_AI
endif
ifeq ($(WC3_TRACE_AI),1)
	WC3_CFLAGS += -DWC3_TRACE_AI
endif
ifeq ($(WC3_DEBUG_BUILD),1)
	WC3_CFLAGS += -DWC3_DEBUG_BUILD
endif
ifeq ($(WC3_DEBUG_BLIGHT),1)
	WC3_CFLAGS += -DWC3_DEBUG_BLIGHT
endif
ifeq ($(WC3_DEBUG_CANNIBALIZE),1)
	WC3_CFLAGS += -DWC3_DEBUG_CANNIBALIZE
endif
ifeq ($(WC3_DEBUG_TIMERDIALOG),1)
	WC3_CFLAGS += -DWC3_DEBUG_TIMERDIALOG
endif
WC3_FDF_CFLAGS := $(WC3_CFLAGS) -DSTB_FDF_IMPLEMENTATION -DSTB_FDF_GLOBALS
# A module's parallel shards compile stb_fdf's implementation in one unit of their own (Makefile, unity_shards).
UNITY_ONCE_DEFINES := -DSTB_FDF_IMPLEMENTATION -DSTB_FDF_GLOBALS
UNITY_ONCE_HEADER := $(WC3_DIR)/common/stb_fdf.h
# The executable includes no stb_fdf (its client draws what the modules author), so it builds with WC3_CFLAGS.
WC3_GAME_CFLAGS := $(WC3_FDF_CFLAGS) $(WC3_SC2API_CFLAGS)

JASS_LIB     := $(LIB_DIR)/libjass$(LIB_EXT)
SHEET_LIB    := $(LIB_DIR)/libsheet$(LIB_EXT)
RENDERER_LIB := $(LIB_DIR)/librenderer$(LIB_EXT)
GAME_LIB     := $(LIB_DIR)/libgame$(LIB_EXT)
MENU_LIB       := $(LIB_DIR)/libmenu$(LIB_EXT)
# The map editor (docs/editor.md): its own sources, Nuklear, and the map-file codecs libgame and libmenu also compile.
# It draws with desktop GL calls GLES lacks (glMapBuffer), so a GL_BACKEND=gles3 build has no editor.
EDITOR_LIB      := $(LIB_DIR)/libeditor$(LIB_EXT)
WC3_MAPDOC_SRCS := $(WC3_DIR)/common/w3_codec.c $(WC3_DIR)/common/w3_mapfiles.c $(WC3_DIR)/common/w3_mapdoc.c $(WC3_DIR)/common/w3_pathing.c \
                   $(WC3_DIR)/common/w3_placing.c $(WC3_DIR)/common/w3_props.c $(WC3_DIR)/common/w3_units.c \
                   $(WC3_DIR)/common/w3_regions.c $(WC3_DIR)/common/w3_shadow.c $(WC3_DIR)/common/w3_blp.c $(WC3_DIR)/common/w3_minimap.c \
                   $(WC3_DIR)/common/w3_models.c $(WC3_DIR)/common/w3_newmap.c $(WC3_DIR)/common/w3_objects.c \
                   $(WC3_DIR)/common/w3_jassgen.c $(WC3_DIR)/common/w3_scenario.c $(WC3_DIR)/common/w3_melee.c \
                   $(WC3_DIR)/common/w3_jassdata.c \
                   $(WC3_DIR)/common/w3_jassgen_places.c $(WC3_DIR)/common/w3_jassgen_units.c \
                   $(WC3_DIR)/common/w3_jassgen_tables.c $(WC3_DIR)/common/w3_jassgen_whole.c \
                   $(WC3_DIR)/common/w3_jassgen_nest.c \
                   $(WC3_DIR)/common/w3_triggers.c $(WC3_DIR)/common/w3_resize.c $(WC3_DIR)/common/w3_misc.c \
                   $(WC3_DIR)/common/w3_imports.c $(WC3_DIR)/common/w3_sounds.c $(WC3_DIR)/common/w3_jassgen_trig.c \
                   $(WC3_DIR)/common/w3_trigtext.c
BINARY       := $(BIN_DIR)/openwarcraft3$(EXE_EXT)
MPQ_TEST     := $(BIN_DIR)/test_mpq_compat$(EXE_EXT)

# Windows: the exe's icon (also the window's and the taskbar's) and the name Windows shows for it
# (dist-scripts/windows/openwarcraft3.rc). The app link pipes C from stdin, so `-x none` lets gcc see an object again.
APP_RES :=
ifeq ($(OS),Windows_NT)
WINDRES ?= windres
APP_RES := $(BIN_DIR)/openwarcraft3-res.o
APP_RES_NUMS := $(shell printf '%s' '$(OWW_VERSION)' | sed -E 's/^([0-9]+)\.([0-9]+)\.([0-9]+).*/\1,\2,\3,0/;t;s/.*/0,0,0,0/')
$(APP_RES): dist-scripts/windows/openwarcraft3.rc dist-scripts/windows/open-work-work.ico \
            dist-scripts/windows/openwarcraft3.manifest $(VERSION_BUILD_CONFIG) | $(BIN_DIR)
	$(WINDRES) -I dist-scripts/windows -DBZ_VERSION_TOKEN=$(OWW_VERSION) -DBZ_VERSION_NUMS=$(APP_RES_NUMS) -O coff -i $< -o $@
endif

JASS_BIN := $(BIN_DIR)/jass$(EXE_EXT)

build: wc3-build
wc3-build: shared jass sheet renderer game menu openwarcraft3 tools jass-tool
jass-tool: $(JASS_BIN)
jass:        $(JASS_LIB)
sheet:       $(SHEET_LIB)
renderer:    $(RENDERER_LIB)
game:        $(GAME_LIB)
menu:          $(MENU_LIB)
openwarcraft3: $(BINARY) install-eos-config

run: $(BINARY) install-share
	$(BINARY) -data $(WC3DATA) -tft

run-roc: $(BINARY) install-share
	$(BINARY) -data $(WC3DATA)

run-demo: $(BINARY) install-share
	$(BINARY) -data $(DEMODATA)

run-map: $(BINARY) install-share
	$(BINARY) -data $(WC3DATA) +map "$(MAP)"

$(JASS_BIN): tools/jass.c | $(BIN_DIR) $(SHARED_LIB) $(JASS_LIB) $(SHEET_LIB)
	@echo "[jass-tool]"
	@$(CC) $(WC3_CFLAGS) $(TOOL_DEPFLAGS) -DTOOL_COMMON_NO_MPQ -o $@ tools/jass.c \
		$(RPATH) $(LDFLAGS) -lsheet -lshared -ljass -lm

# The compiler tracks transitive includes per object, including JASS edict offsets, the menu's video option
# rows and the renderer's embedded shaders. Keep generated files explicit so parallel first builds see them.
# The Lua library (lua_vendor.c) and the files that know its structures (lua_image_*.c) are units of their own: its
# macros would reach the bridge files beside them.
WC3_LUA_UNITS := $(sort $(WC3_LUA_DIR)/lua_vendor.c $(wildcard $(WC3_LUA_DIR)/lua_image_*.c))
$(eval $(call unity_lib_schema,$(JASS_LIB),$(SHARED_LIB),jass,$(WC3_JASS_DIR) $(WC3_LUA_DIR),! -name lua_vendor.c ! -name "lua_image_*.c",$(WC3_CFLAGS),$(WC3_LUA_UNITS),-lshared -lm))
$(eval $(call src_lib_schema,$(SHEET_LIB),,sheet,$(CFLAGS),$(WC3_SHEET_DIR)/parser.c $(WC3_SHEET_DIR)/sheet.c,))
include renderer/hdr.mk
include renderer/vk.mk
$(eval $(call unity_lib_schema,$(RENDERER_LIB),$(SHARED_LIB) $(FONT_HEADER) $(HDR_BINDINGS) $(VK_SHADERS) $(SHEET_LIB),renderer,renderer $(WC3_DIR)/renderer,! -name r_hdr_wayland.c,$(WC3_CFLAGS) $(HDR_CFLAGS) $(VK_CFLAGS),common/mpq.c renderer/r_hdr_wayland.c,$(RENDERER_SHARED_LIBS) -lsheet $(HDR_LIBS)))
# Test-only helpers can be unguarded. Only libgame-wc3-test below includes game/tests/.
WC3_NO_GAME_TESTS := ! -path '*/game/tests/*'
GAME_DEPS := $(WC3_SC2API_BUILD_CONFIG) $(SHARED_LIB) $(JASS_LIB) $(SHEET_LIB)
$(eval $(call unity_lib_schema,$(GAME_LIB),$(GAME_DEPS),game,$(WC3_GAME_DIR) $(WC3_DIR)/common,! -name 'world_w3.c' $(WC3_NO_GAME_TESTS),$(WC3_GAME_CFLAGS),common/mpq.c,-lsheet -lshared -ljass $(LIBS) $(WC3_PROTOBUF_LIBS) -lm -lz))
$(eval $(call unity_lib_schema,$(MENU_LIB),$(SHARED_LIB),menu,$(WC3_DIR)/menu $(WC3_DIR)/common,! -name 'world_w3.c',$(WC3_FDF_CFLAGS),common/mpq.c,-lshared -lsheet -lm -lz))
# The remote client loads collision data before any game imports exist; compile its format reader into the engine.
$(eval $(call app_schema,$(BINARY),$(SHARED_LIB) $(JASS_LIB) $(SHEET_LIB) $(GAME_LIB) $(RENDERER_LIB) $(MENU_LIB) $(WC3_EOS_RUNTIME) $(EOS_BUILD_CONFIG) $(VERSION_BUILD_CONFIG) $(APP_RES),openwarcraft3,$(WC3_CFLAGS) $(WC3_EOS_CFLAGS) $(VERSION_CFLAGS) -DBZ_CLIENT_WORLD,$(if $(APP_RES),-x none $(APP_RES)) -lsheet -lshared -ljass -lgame -lrenderer -lmenu $(LIBS) $(WC3_FFMPEG_LIBS) $(WC3_EOS_LIBS) -lz,,$(WC3_DIR)/common/world_w3.c))

$(RENDERER_LIB): $(wildcard $(WC3_DIR)/renderer/w3m/*.h) renderer/r_cliff.h $(WC3_DIR)/common/wc3_coords.h renderer/r_game.h
