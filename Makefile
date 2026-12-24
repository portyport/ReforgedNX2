CC      := gcc
HOST_CC ?= $(CC)
BIN_DIR := build/bin
LIB_DIR := build/lib
comma   := ,
SHARE_INSTALL := build/share
CFLAGS  := -Wall -Wmisleading-indentation -fno-common -I. -Ishared -Ishared/types
# CI builds with WERROR=1: a new warning fails the build.
WERROR  ?= 0
BUILD   ?= debug
# Keep compatibility workarounds enabled unless explicitly disabled.
COMPAT_WORKAROUNDS ?= 1
MSAA    ?= 0
GL_BACKEND ?= gl
ifneq ($(OS),Windows_NT)
	UNAME_S := $(shell uname -s)
endif
# macOS OpenGL 3.2 Core requires GLSL 150; Linux/Windows stay on GLSL 140.
GLSL      ?= $(if $(filter Darwin,$(UNAME_S)),150,140)

ifeq ($(BUILD),release)
	CFLAGS += -O2
else ifneq ($(BUILD),debug)
	$(error BUILD must be debug or release)
else
	CFLAGS += -O0 -g
endif
ifeq ($(filter $(WERROR),0 1),)
	$(error WERROR must be 0 or 1)
endif
ifeq ($(WERROR),1)
	CFLAGS += -Werror
endif
ifeq ($(filter $(COMPAT_WORKAROUNDS),0 1),)
	$(error COMPAT_WORKAROUNDS must be 0 or 1)
endif
CFLAGS += -DBZ_COMPAT_WORKAROUNDS=$(COMPAT_WORKAROUNDS)
ifeq ($(filter $(MSAA),0 2 4 8),)
	$(error MSAA must be 0, 2, 4, or 8)
endif
ifeq ($(filter $(GLSL),120 140 150),)
	$(error GLSL must be 120, 140, or 150)
endif
ifeq ($(GL_BACKEND),gles3)
	CFLAGS += -DBZ_GL_ES3
else ifeq ($(GL_BACKEND),vulkan)
	CFLAGS += -DBZ_VULKAN
	ifneq ($(MSAA)$(UNAME_S),0Linux)
		$(error GL_BACKEND=vulkan is built on Linux, for itself and for the Switch 2, without MSAA)
	endif
else ifeq ($(GL_BACKEND),gl)
	ifeq ($(GLSL),120)
		CFLAGS += -DBZ_GLSL_120
	else ifeq ($(GLSL),150)
		CFLAGS += -DBZ_GLSL_150
	endif
else
	$(error GL_BACKEND must be gl, gles3 or vulkan)
endif
CFLAGS += -DBZ_MSAA_SAMPLES=$(MSAA)
ifneq ($(MSAA),0)
	CFLAGS += -DBZ_USE_MSAA
endif

# The release version the game reports and the updater compares (docs/updates.md): X.Y.Z when HEAD is exactly at a
# tag vX.Y.Z (the release workflow passes it explicitly), else dev. A dev build never looks for updates.
OWW_VERSION ?= $(or $(patsubst v%,%,$(shell git describe --tags --exact-match --match 'v[0-9]*' HEAD 2>/dev/null)),dev)
ifneq ($(shell printf '%s' '$(OWW_VERSION)' | tr -d 'A-Za-z0-9.+-'),)
	$(error OWW_VERSION may hold only letters, digits, '.', '+' and '-')
endif
VERSION_CFLAGS := -DBZ_VERSION=\"$(OWW_VERSION)\"

ifeq ($(DIAG_OUTPUT),1)
	CFLAGS += -DDIAG_OUTPUT
endif
ifeq ($(NO_NETWORK),1)
	CFLAGS += -DBZ_NO_NETWORK
endif
ifeq ($(WC3_EARTHQUAKE_FRIENDLY_FIRE),1)
	CFLAGS += -DWC3_EARTHQUAKE_FRIENDLY_FIRE
endif
ifeq ($(WC3_DEBUG_MINING),1)
	CFLAGS += -DWC3_DEBUG_MINING
endif
ifeq ($(WC3_DEBUG_BLIGHT),1)
	CFLAGS += -DWC3_DEBUG_BLIGHT
endif
ifeq ($(WC3_DEBUG_CANNIBALIZE),1)
	CFLAGS += -DWC3_DEBUG_CANNIBALIZE
endif
ifeq ($(WC3_DEBUG_TUTORIAL_FLOW),1)
	CFLAGS += -DWC3_DEBUG_TUTORIAL_FLOW
endif
ifeq ($(DEBUG_MAP_LOAD),1)
	CFLAGS += -DDEBUG_MAP_LOAD
endif
# Include Warcraft III result/score investigation logging only when requested.
ifeq ($(WC3_DEBUG_SCORE),1)
	CFLAGS += -DBZ_WC3_DEBUG_SCORE
endif
# ---------------------------------------------------------------------------
# Platform detection
# ---------------------------------------------------------------------------
ifeq ($(OS),Windows_NT)
	ifeq ($(GL_BACKEND),gles3)
		$(error GL_BACKEND=gles3 is currently supported on Linux only)
	endif
    LIB_EXT   := .dll
    LIB_FLAGS := -shared
    EXE_EXT   := .exe
    INSTALL_NAME =
    RPATH     :=
    LIB_RPATH :=
    LDFLAGS   := -L$(LIB_DIR)
	LIBS      := -lmingw32 -mwindows -lSDL2main -lSDL2 -lm -lepoxy -lopengl32 -lgdi32 -lws2_32 -lole32 -luuid -lwinhttp
	NET_LIBS  := -lws2_32
    # Windows has no RPATH: the loader finds build/lib/*.dll only beside the .exe or on PATH. Put LIB_DIR first on
    # PATH so every recipe (test binaries, fixture tools such as mpqtool, make run) starts without copying DLLs.
    # Recursive makes inherit the exported PATH; the findstring guard keeps them from prepending it again.
    ifeq ($(findstring $(abspath $(LIB_DIR)):,$(PATH)),)
        export PATH := $(abspath $(LIB_DIR)):$(PATH)
    endif
else
    EXE_EXT :=
    ifeq ($(UNAME_S),Darwin)
		ifeq ($(GL_BACKEND),gles3)
			$(error GL_BACKEND=gles3 is currently supported on Linux only)
		endif
		ARCH ?= arm64
		MACOS_MIN ?= 13.0
		# Optional self-contained dependency prefix (dist-scripts/macos/deps.sh). When set, skip Homebrew so release
		# builds never link unbundled /opt/homebrew or /usr/local libraries.
		MACOS_DEPS ?=
		ifeq ($(ARCH),arm64)
            HOMEBREW_PREFIX := /opt/homebrew
        else
            HOMEBREW_PREFIX := /usr/local
        endif
        LIB_EXT   := .dylib
        LIB_FLAGS := -dynamiclib
        # Set the dylib install name to @rpath/<libname> so the executable
        # resolves it via the @executable_path/../lib rpath, not a build path.
        INSTALL_NAME = -Wl,-install_name,@rpath/$(notdir $@)
        RPATH     := -Wl,-rpath,@executable_path/../lib
        LIB_RPATH := -Wl,-rpath,@loader_path
		CFLAGS    += -DGL_SILENCE_DEPRECATION -arch $(ARCH) -mmacosx-version-min=$(MACOS_MIN)
		LDFLAGS   := -L$(LIB_DIR) -arch $(ARCH) -mmacosx-version-min=$(MACOS_MIN)
		ifneq ($(MACOS_DEPS),)
			CFLAGS  += -I$(MACOS_DEPS)/include
			LDFLAGS += -L$(MACOS_DEPS)/lib
		else
			CFLAGS  += -I$(HOMEBREW_PREFIX)/include
			LDFLAGS += -L$(HOMEBREW_PREFIX)/lib
		endif
		LIBS      := -lSDL2 -framework AppKit -framework OpenGL
		NET_LIBS  :=
    else ifeq ($(UNAME_S),Linux)
        LIB_EXT   := .so
        LIB_FLAGS := -shared -fPIC
        INSTALL_NAME =
        # Executables resolve direct shared-lib deps via $ORIGIN/../lib. Shared
        # libraries need their own RUNPATH ($ORIGIN == this lib's dir) because
        # glibc does NOT inherit the executable's RUNPATH when resolving a
        # library's transitive deps (e.g. libgame.so -> libjass.so).
        RPATH     := -Wl,-rpath,'$$ORIGIN/../lib'
        LIB_RPATH := -Wl,-rpath,'$$ORIGIN'
        CFLAGS    += -fPIC
        LDFLAGS   := -L$(LIB_DIR) -Wl,-z,defs
		ifeq ($(GL_BACKEND),gles3)
			LIBS      := -lSDL2 -lEGL -lGLESv2 -lm
		else ifeq ($(GL_BACKEND),vulkan)
			LIBS      := -lSDL2 -lvulkan -lm
		else
			LIBS      := -lSDL2 -lEGL -lGL -lm
		endif
		NET_LIBS  :=
    else ifeq ($(UNAME_S),OpenBSD)
		ifeq ($(GL_BACKEND),gles3)
			$(error GL_BACKEND=gles3 is currently supported on Linux only)
		endif
        # BSD (OpenBSD): /usr/X11R6 for Mesa GL, clang as default CC
        ifeq ($(filter command line environment,$(origin CC)),)
            CC := clang
        else
        endif
        LIB_EXT   := .so
        LIB_FLAGS := -shared -fPIC
        INSTALL_NAME =
        # $ORIGIN doesn't work in RPATH/RUNPATH on OpenBSD
        RPATH     := -Wl,-rpath,$(abspath $(LIB_DIR))
        LIB_RPATH := -Wl,-rpath,$(abspath $(LIB_DIR))
        CFLAGS    += -fPIC -I/usr/local/include -I/usr/X11R6/include
        LDFLAGS   := -L$(LIB_DIR) -L/usr/local/lib -L/usr/X11R6/lib
		LIBS      := -lSDL2 -lGL -lm
		NET_LIBS  :=
    endif
endif

# SANITIZE=1 builds with AddressSanitizer and UndefinedBehaviorSanitizer (docs/sanitizers.md). Use a tree of its own
# (tools/oww.py build asan): every object and library must carry the instrumentation, or the loader refuses them.
SANITIZE ?= 0
ifeq ($(filter $(SANITIZE),0 1),)
	$(error SANITIZE must be 0 or 1)
endif
ifeq ($(SANITIZE),1)
	SANITIZE_FLAGS := -fsanitize=address,undefined -fsanitize-recover=address,undefined -fno-omit-frame-pointer
	CFLAGS  += $(SANITIZE_FLAGS)
	LDFLAGS += $(SANITIZE_FLAGS)
endif

SHARED_LIB := $(LIB_DIR)/libshared$(LIB_EXT)

TOOL_SRCS := $(shell find tools -maxdepth 1 -name '*.c' ! -name 'jass.c' | sort)
TOOL_NAMES := $(patsubst tools/%.c,%,$(TOOL_SRCS))
TOOL_BINS := $(addprefix $(BIN_DIR)/,$(addsuffix $(EXE_EXT),$(TOOL_NAMES)))
TOOL_DEPS := $(shell find tools -maxdepth 1 -name '*.h' | sort) common/mpq.c common/mpq.h
FONT_SRC := renderer/conchars.pcx
FONT_HEADER := renderer/conchars_sysfont.h
FONT_SYMBOL := conchars_sysfont_pcx

# Unity-build helper: pipe all .c files in a directory tree as #include
# directives to gcc's stdin so the whole module is one translation unit.
# Note: awk with octal \043 for '#' avoids Make treating '#' in a variable
# value as a comment character, which would truncate the sed expression.
UNITY = find $1 -name '*.c' $2 | sort | awk '{printf "\043include \"%s\"\n", $$0}'
CSRC = $(shell find $(1) -name '*.c' $(2) | sort)
COMMON_GAME_SRCS := common/mpq.c vendor/blast/blast.c

# Each module also gets `check-<name>`: the same sources through the compiler's front end only (-fsyntax-only). It
# reports every error and the warnings that need no optimizer, writes nothing, and takes a fraction of the build's
# time, most of a unity build being code generation (the game module: 12 s against 70 s). `make -j check` runs all.
# A check needs the module's generated headers but none of the libraries it links.
CHECK_TARGETS :=
CHECK_DEPS = $(filter-out %$(LIB_EXT) %.res %.o,$(1))
# Only generated inputs and configuration stamps must be ready before the first compile.
# Blanket header lists rebuilt unrelated modules. Each compiler invocation records its own includes below.
OBJECT_DEPS = $(filter-out %.c %$(LIB_EXT) %.res %.o,$(1))

# Parallel unity shards (docs/build-and-renderer-platforms.md#parallel-unity-shards). tools/unity_shards.awk splits
# a unity module's sources into UNITY_SHARDS translation units under $(OBJ_DIR)/<module>/, which `make -j` compiles
# side by side; an edit recompiles only its file's shard and relinks. Every file compiles on its own
# (`make check-standalone`), so any split builds, and check-<module> still reads the module as one unit, which keeps
# two of its files from defining the same static name. UNITY_SHARDS=1 compiles each module as one unit, as before.
UNITY_SHARDS ?= 16
OBJ_DIR ?= $(patsubst %/lib,%/obj,$(LIB_DIR))
# Defines only one unit of a module may see (a header library's implementation) and that library's header; with
# more than one shard they go to a unit of their own (once.c). The game sets them.
UNITY_ONCE_DEFINES ?=
UNITY_ONCE_HEADER ?=
# Each object's dependency file, and __FILE__ without the "./" that finding a shard's #include through -I. adds.
SHARD_CFLAGS := -MMD -MP -fmacro-prefix-map=./=

# $(call unity_shards,NAME,DIRS,FIND-FILTERS,FLAGS,GROUP,EXTRA): write NAME's shards and stamps and return the
# objects. $(call flags_stamp,NAME,FLAGS,SOURCES) writes the stamps for a module of separate sources.
unity_shards = $(shell mkdir -p $(OBJ_DIR)/$(1) && find $(2) -name '*.c' $(3) | sort | awk -v dir=$(OBJ_DIR)/$(1) \
	-v n=$(UNITY_SHARDS) -v group='$(5)' -v flags='$(4)' -v extra='$(6)' \
	-v once='$(if $(and $(filter-out 1,$(UNITY_SHARDS)),$(filter $(UNITY_ONCE_DEFINES),$(4))),$(UNITY_ONCE_HEADER))' \
	-f tools/unity_shards.awk)
flags_stamp = $(shell mkdir -p $(OBJ_DIR)/$(1) && awk -v dir=$(OBJ_DIR)/$(1) -v n=0 -v flags='$(2)' -v extra='$(3)' -f tools/unity_shards.awk </dev/null)

# $(call shard_objects,NAME,FLAGS,PREREQUISITES): the rules for the objects in NAME_OBJS. Shards, the group and the
# extra sources (under x/) compile with FLAGS less the once-only defines, once.o with all of FLAGS; the dependency
# files gcc writes beside them add the headers each unit really includes, and the flags stamp rebuilds them all when
# the module's flags change.
.PHONY: missing-deps
define shard_objects
$(1)_SHARD_FLAGS := $(if $(filter %/once.o,$($(1)_OBJS)),$(filter-out $(UNITY_ONCE_DEFINES),$(2)),$(2))
$(if $(filter-out %/once.o $(OBJ_DIR)/$(1)/x/%,$($(1)_OBJS)),$(filter-out %/once.o $(OBJ_DIR)/$(1)/x/%,$($(1)_OBJS)): $(OBJ_DIR)/$(1)/%.o: $(OBJ_DIR)/$(1)/%.c $(3) $(OBJ_DIR)/$(1)/flags
	@$$(CC) $$($(1)_SHARD_FLAGS) $$(SHARD_CFLAGS) -c -o $$@ $$<)
$(if $(filter %/once.o,$($(1)_OBJS)),$(filter %/once.o,$($(1)_OBJS)): %.o: %.c $(3) $(OBJ_DIR)/$(1)/flags
	@$$(CC) $(2) $$(SHARD_CFLAGS) -c -o $$@ $$<)
$(if $(filter $(OBJ_DIR)/$(1)/x/%,$($(1)_OBJS)),$(filter $(OBJ_DIR)/$(1)/x/%,$($(1)_OBJS)): $(OBJ_DIR)/$(1)/x/%.o: %.c $(3) $(OBJ_DIR)/$(1)/flags
	@mkdir -p $$(@D)
	@$$(CC) $$($(1)_SHARD_FLAGS) $$(SHARD_CFLAGS) -c -o $$@ $$<)
# An object without its compiler dependency file cannot be trusted, even if its source is unchanged.
$(1)_DEPS := $(wildcard $(patsubst %.o,%.d,$($(1)_OBJS)))
$$(filter-out $$($(1)_DEPS:.d=.o),$($(1)_OBJS)): missing-deps
-include $$($(1)_DEPS)
endef

# $(call standalone_check,NAME,DIRS,FIND-FILTERS): `make check-standalone` compiles each of NAME's sources alone,
# with the module's shard flags and -Werror, into /dev/null. A file that leans on a declaration, macro or static of
# another file builds in the one-unit check and in any shard that happens to hold both, and breaks when the split
# moves. It compiles rather than stopping at the front end because "defined but not used" (a header's static function
# a shard does not call) is only reported with code generation; a shard of clean files is then clean too.
# The rules exist only when check-standalone is asked for, so other builds pay nothing for them.
define standalone_check
$(if $(filter check-standalone,$(MAKECMDGOALS)),
$(1)_STANDALONE := $(patsubst %.c,$(OBJ_DIR)/standalone/$(1)/%.ok,$(shell find $(2) -name '*.c' $(3)))
CHECK_STANDALONE += $$($(1)_STANDALONE)
$$($(1)_STANDALONE): $(OBJ_DIR)/standalone/$(1)/%.ok: %.c $(OBJ_DIR)/$(1)/flags | $$(CHECK_DEPS_$(1))
	@mkdir -p $$(@D)
	@$$(CC) $$($(1)_SHARD_FLAGS) -Werror -c -o /dev/null $$(SHARD_CFLAGS) -MT $$@ -MF $$(@:.ok=.d) $$< && touch $$@
$(1)_CHECK_DEPS := $$(wildcard $$($(1)_STANDALONE:.ok=.d))
$$(filter-out $$($(1)_CHECK_DEPS:.d=.ok),$$($(1)_STANDALONE)): missing-deps
-include $$($(1)_CHECK_DEPS))
endef

define unity_lib_schema
$(eval $(3)_OBJS := $(call unity_shards,$(3),$(4),$(5),$(6),,$(7)) $(patsubst %.c,$(OBJ_DIR)/$(3)/x/%.o,$(7)))
$(call shard_objects,$(3),$(6),$(call OBJECT_DEPS,$(2)))
$(1): $($(3)_OBJS) $(2) $(OBJ_DIR)/$(3)/inputs | $$(LIB_DIR)
	@echo "[$(3)]"
	@$$(CC) $(6) $$(LIB_FLAGS) $$(INSTALL_NAME) $$(LIB_RPATH) -o $$@ $($(3)_OBJS) $$(LDFLAGS) $(8)

CHECK_TARGETS += check-$(3)
CHECK_DEPS_$(3) := $(call CHECK_DEPS,$(2))
check-$(3): $$(call CHECK_DEPS,$(2))
	@$$(call UNITY,$(4),$(5)) | $$(CC) $(6) -fsyntax-only -x c - $(7)
	@echo "[check $(3)] ok"
$(call standalone_check,$(3),$(4),$(5))
endef

# Separate units already: each source compiles to its own object.
define src_lib_schema
$(eval $(3)_OBJS := $(patsubst %.c,$(OBJ_DIR)/$(3)/x/%.o,$(5))$(call flags_stamp,$(3),$(4),$(5)))
$(call shard_objects,$(3),$(4),$(call OBJECT_DEPS,$(2)))
$(1): $($(3)_OBJS) $(2) $(OBJ_DIR)/$(3)/inputs | $$(LIB_DIR)
	@echo "[$(3)]"
	@$$(CC) $(4) $$(LIB_FLAGS) $$(INSTALL_NAME) $$(LIB_RPATH) -o $$@ $($(3)_OBJS) $$(LDFLAGS) $(6)

CHECK_TARGETS += check-$(3)
check-$(3): $$(call CHECK_DEPS,$(2))
	@$$(CC) $(4) -fsyntax-only -x c $(5)
	@echo "[check $(3)] ok"
endef

# Argument 6 adds sources; argument 7 names the ones that continue common/world.c and share its unit (the game's world
# code, which uses its statics).
define app_schema
$(eval $(3)_OBJS := $(call unity_shards,$(3),client server common sound $(6),$(APP_UNITY_FILTERS) ! -path common/world.c,$(4),common/world.c $(7)))
$(call shard_objects,$(3),$(4),$(call OBJECT_DEPS,$(2)))
$(1): $($(3)_OBJS) $(2) $(OBJ_DIR)/$(3)/inputs | $$(BIN_DIR) install-share
	@echo "[$(3)]"
	@$$(CC) $(4) -o $$@ $($(3)_OBJS) $$(RPATH) $$(LDFLAGS) $(5)

CHECK_TARGETS += check-$(3)
CHECK_DEPS_$(3) := $(call CHECK_DEPS,$(2))
check-$(3): $$(call CHECK_DEPS,$(2))
	@$$(call UNITY,client server common sound $(6) $(7),$(APP_UNITY_FILTERS)) | $$(CC) $(4) -fsyntax-only -x c -
	@echo "[check $(3)] ok"
$(call standalone_check,$(3),client server common sound $(6),$(APP_UNITY_FILTERS) ! -path common/world.c)
endef
APP_UNITY_FILTERS := ! -name 'sv_routing.c'

# Arguments 2/5 are compile inputs; argument 8 contains runtime fixtures.
# Phony fixture checks must never make an otherwise current binary stale.
define test_schema

# Bootstrap dependency files for existing binaries once. Include only existing
# .deps files so unrelated make targets do not build every test's dependencies.
# -MP lists each header as a target too, so a missing one is a reason to rebuild. The printf adds the sources, which
# -MP leaves out: make stopped for want of a rule when one had moved. Older builds' .d files lack those lines and are
# not read. No pattern rule for this: one that can make any .c lets the tools' rule below remake these very files.
.PHONY: $(4)-missing-deps
$(4): $(2) $(5) Makefile $(wildcard games/*/game.mk) $(if $(wildcard $(4).deps),,$(4)-missing-deps) | $$(BIN_DIR)
	@$$(CC) $(3) -o $(4) $(5) $$(RPATH) $$(LDFLAGS) $(6)
	@{ $$(CC) $(3) -MM -MP -MT $(4) $(5) && printf '%s:\n' $(filter %.c,$(5)); } > $(4).deps.tmp && mv $(4).deps.tmp $(4).deps
-include $(wildcard $(4).deps)

$(1): $(4) $(8) | $$(TEST_JUNIT_DIR)
	@TEST_JUNIT="$$(TEST_JUNIT_DIR)/$(1).xml" TEST_JUNIT_SUITE="$(1)" $(4) $(7)
endef

# Track directories as well as files so fixture additions/removals invalidate
# archives. Depend on tool binaries, not their phony command aliases.
# Callers attach generation to the archive and validation to the phony alias.
define test_fixture_schema
.DELETE_ON_ERROR:
$(1): $(2)
$(2): $(if $(3),$(shell find $(3) -type f -o -type d | sort)) $(4) $(5)
endef

default: build
build: install-share
shared:      $(SHARED_LIB)

# Install project-owned read-only assets (engine fonts + per-game defaults) into
# the FHS-style build tree: build/bin/<exe>, build/lib/, build/share/<game>/.
# Mirrors the flat layout of a deployed portable app (share/ beside the exe).
install-share:
	@mkdir -p $(SHARE_INSTALL)
	@cp -R share/. $(SHARE_INSTALL)/
	@mkdir -p $(SHARE_INSTALL)/warcraft-3
	@cp -R games/warcraft-3/share/. $(SHARE_INSTALL)/warcraft-3/
	@cp games/warcraft-3/game/common.txt $(SHARE_INSTALL)/warcraft-3/Scripts/common.txt
	@echo "[install-share]"
tools:       $(TOOL_BINS)
	@echo "[tools]"
font:        $(FONT_HEADER)
$(TOOL_NAMES): %: $(BIN_DIR)/%$(EXE_EXT)

diag: clean
	$(MAKE) DIAG_OUTPUT=1 build
	$(MAKE) DIAG_OUTPUT=1 run

$(BIN_DIR) $(LIB_DIR):
	@mkdir -p $@

RENDERER_SHARED_LIBS := -lshared $(LIBS) -lz

$(eval $(call unity_lib_schema,$(SHARED_LIB),,shared,shared,,$(CFLAGS),vendor/blast/blast.c,-lm))

TESTS_DIR := build/tests
TEST_JUNIT_DIR ?= $(TESTS_DIR)/junit

$(TEST_JUNIT_DIR):
	@mkdir -p $@

include games/warcraft-3/game.mk

# `make -j check-standalone`: every unity module's sources one by one (standalone_check above). CI runs it.
.PHONY: check-standalone
check-standalone: $(CHECK_STANDALONE)
	@echo "[check-standalone] ok"

# The generic rule and the interpreter compile one source each. Keep their depfiles outside packaged bin/.
# Multi-source tools need separate dependencies because -MF would overwrite the preceding source's file.
TOOL_DEP_DIR := $(dir $(BIN_DIR))obj/tools
TOOL_TRACKED := $(filter-out img2sysfont isoextract wc3setup imgdiff blp2jpg,$(TOOL_NAMES)) jass
TOOL_TRACKED_BINS := $(addprefix $(BIN_DIR)/,$(addsuffix $(EXE_EXT),$(TOOL_TRACKED)))
TOOL_DEPFILES := $(wildcard $(addprefix $(TOOL_DEP_DIR)/,$(addsuffix $(EXE_EXT).d,$(TOOL_TRACKED))))
TOOL_DEPFLAGS = -MMD -MP -MF $(TOOL_DEP_DIR)/$(@F).d -MT $@
$(TOOL_DEP_DIR):
	@mkdir -p $@
$(TOOL_TRACKED_BINS): | $(TOOL_DEP_DIR)
$(filter-out $(patsubst $(TOOL_DEP_DIR)/%.d,$(BIN_DIR)/%,$(TOOL_DEPFILES)),$(TOOL_TRACKED_BINS)): missing-deps
-include $(TOOL_DEPFILES)

$(BIN_DIR)/%$(EXE_EXT): tools/%.c | $(BIN_DIR) $(SHARED_LIB) $(JASS_LIB) $(SHEET_LIB) $(RENDERER_LIB) $(GAME_LIB) $(MENU_LIB)
	@$(CC) $(CFLAGS) $(TOOL_DEPFLAGS) -o $@ $< \
		$(RPATH) $(LDFLAGS) -lsheet -lshared -ljass -lrenderer -lgame -lmenu $(LIBS) -lm -lz

$(BIN_DIR)/img2sysfont$(EXE_EXT): tools/img2sysfont.c | $(BIN_DIR)
	@$(HOST_CC) -O2 -Wall -o $@ tools/img2sysfont.c

$(BIN_DIR)/isoextract$(EXE_EXT): tools/isoextract.c | $(BIN_DIR)
	@$(CC) $(CFLAGS) -o $@ tools/isoextract.c

# Standalone native classic-WC3 Setup.mpq importer; no renderer or game libs.
$(BIN_DIR)/wc3setup$(EXE_EXT): tools/wc3setup.c common/mpq.c common/mpq.h vendor/blast/blast.c vendor/blast/blast.h | $(BIN_DIR)
	@$(CC) $(CFLAGS) -o $@ tools/wc3setup.c common/mpq.c vendor/blast/blast.c -lz

# imgdiff is standalone (stb only); it must NOT link the renderer, which also
# defines STB_IMAGE_IMPLEMENTATION (duplicate symbols otherwise).
$(BIN_DIR)/imgdiff$(EXE_EXT): tools/imgdiff.c renderer/stb/stb_image.h renderer/stb/stb_image_write.h | $(BIN_DIR)
	@echo "[imgdiff]"
	@$(CC) $(CFLAGS) -o $@ tools/imgdiff.c -lm

# blp2jpg defines stb_image with the engine's BLP1 JPEG band order, so it links no renderer either; it reads archives
# through tool_common.h, which includes common/mpq.c.
$(BIN_DIR)/blp2jpg$(EXE_EXT): tools/blp2jpg.c $(TOOL_DEPS) renderer/stb/stb_image.h renderer/stb/stb_image_write.h vendor/blast/blast.c | $(BIN_DIR)
	@$(CC) $(CFLAGS) -o $@ tools/blp2jpg.c vendor/blast/blast.c -lz -lm

$(FONT_HEADER): $(FONT_SRC) $(BIN_DIR)/img2sysfont$(EXE_EXT)
	@$(BIN_DIR)/img2sysfont$(EXE_EXT) $(FONT_SRC) $(FONT_HEADER) $(FONT_SYMBOL)

clean:
	rm -rf build

.PHONY: default build shared tools font $(TOOL_NAMES) diag clean install-share $(WC3_PHONY)

# `make -j check`: every module through the compiler's front end only (CHECK_TARGETS, above the build schemas).
.PHONY: check $(CHECK_TARGETS)
check: $(CHECK_TARGETS)

