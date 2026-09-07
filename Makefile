# Host detection. Windows_NT is set by cmd.exe for every Windows version, not
# just NT; anything else is assumed POSIX. This decides the recipe shell syntax,
# the default compiler, which platform sources compile, and the artefact suffix.
ifeq ($(OS),Windows_NT)
WINDOWS := 1
else
WINDOWS := 0
endif

# Only override a compiler make invented for itself; CC from the environment or
# the command line always wins.
ifeq ($(origin CC),default)
ifeq ($(WINDOWS),1)
CC := gcc
else
# make's built-in default is a bare "cc", which on a distro that ships clang
# without gcc may not exist at all - and hardcoding gcc has the same problem in
# reverse. Ask the system which one is actually there.
CC := $(shell command -v clang 2>/dev/null || command -v cc 2>/dev/null || echo gcc)
endif
endif

ifeq ($(WINDOWS),1)
ifeq ($(origin RM),default)
RM := del /Q
endif
DLL := .dll
# $(call native,path) - backslashes for cmd.exe, which rejects forward slashes
# in the argument position of its builtins.
native = $(subst /,\,$1)
MKDIR = if not exist $(call native,$1) mkdir $(call native,$1)
else
DLL := .so
native = $1
MKDIR = mkdir -p $1
endif

# 32-bit MinGW cross toolchain (Project64 target)
PJ64_CC  ?= i686-w64-mingw32-gcc

# build   = 64-bit objects + mupen64plus DLL
# build32 = 32-bit objects + Project64 DLL
BUILD_DIR   := build
BUILD32_DIR := build32

# A Windows checkout and a WSL build of it are the same directory on the same
# disk, so the two hosts must not share an object directory: make would see the
# other host's objects as up to date and link a foreign object format - or, with
# LTO, bitcode from a different toolchain. Only the non-Windows path is keyed,
# which leaves every existing Windows path exactly where it was.
ifeq ($(WINDOWS),1)
OBJ_DIR := $(BUILD_DIR)
else
OBJ_DIR := $(BUILD_DIR)/$(shell uname -s | tr '[:upper:]' '[:lower:]')
endif

# ---- Flags -----------------------------------------------------------------
SOFTRDP_LOG ?= 0

CFLAGS ?= -O3 -g -flto

SOFTRDP_FRAGMENT_FINISHERS ?= 1
CFLAGS += -DSOFTRDP_FRAGMENT_FINISHERS=$(SOFTRDP_FRAGMENT_FINISHERS)

SOFTRDP_FRAGMENT_PROFILE ?= 0
CFLAGS += -DSOFTRDP_FRAGMENT_PROFILE=$(SOFTRDP_FRAGMENT_PROFILE)

SOFTRDP_VI_GAMMA_DITHER ?= 0
CFLAGS += -DSOFTRDP_VI_GAMMA_DITHER=$(SOFTRDP_VI_GAMMA_DITHER)

CFLAGS += -std=c17 -Wall -Wextra -Wpedantic -MMD -MP -Isrc \
	-DSOFTRDP_ENABLE_LOG=$(SOFTRDP_LOG)

# Enable AVX2 for x86 compiler targets without imposing an x86-only flag on
# native ARM and other hosts. Detect the compiler target, not the machine
# running make: PJ64_CC is normally an i686 cross compiler even on an ARM host.
X86_CFLAGS ?= -mavx2
X86_TARGET_PATTERNS := i386% i486% i586% i686% x86_64% amd64%
CC_MACHINE := $(shell $(CC) -dumpmachine)
PJ64_CC_MACHINE := $(shell $(PJ64_CC) -dumpmachine)
HOST_ARCH_CFLAGS := $(if $(filter $(X86_TARGET_PATTERNS),$(CC_MACHINE)),$(X86_CFLAGS))
PJ64_ARCH_CFLAGS := $(if $(filter $(X86_TARGET_PATTERNS),$(PJ64_CC_MACHINE)),$(X86_CFLAGS))
HOST_CFLAGS = $(CFLAGS) $(HOST_ARCH_CFLAGS)
PJ64_CFLAGS = $(CFLAGS) $(PJ64_ARCH_CFLAGS)

# One core copy per scale: the scale as a literal, and every exported symbol
# renamed so both copies can be linked into one binary (see sr_namespace.h).
SCALE1_FLAGS := -DSOFTRDP_SCALE=1 -DSR_SCALE_SUFFIX=_s1 -include src/core/sr_namespace.h
SCALE2_FLAGS := -DSOFTRDP_SCALE=2 -DSR_SCALE_SUFFIX=_s2 -include src/core/sr_namespace.h

LDFLAGS ?= -flto

# -flto leaves LLVM bitcode in the objects, and binutils' bfd ld only reads that
# through the LLVMgold plugin, which ships in a separate llvm-*-dev package. lld
# reads it natively and comes with clang, so prefer it rather than making the
# build depend on a package that may not be installed.
ifneq (,$(findstring clang,$(CC)))
LDFLAGS += -fuse-ld=lld
endif

# Platform layer: the only core sources tied to an OS. A port swaps this list
# for its own <name>_<platform>.c files and leaves the other lists untouched.
ifeq ($(WINDOWS),1)
PLATFORM_SRCS := \
	src/core/sr_threads_win32.c
PLUGIN_LIBS := -lopengl32 -lgdi32 -luser32
else
PLATFORM_SRCS := \
	src/core/sr_threads_posix.c
# No -lGL: every GL entry point is resolved through the host's proc loader or
# dlopen'd from libGL.so.1 at runtime, so the build needs neither the GL headers
# nor the libGL.so symlink that only the development package installs. See
# src/present/sr_gl.h. -ldl carries both that and the plugin's own dlsym calls.
PLUGIN_LIBS := -lpthread -ldl
# Shared objects must be position independent; the Windows toolchain does this
# for DLLs implicitly, ELF does not.
CFLAGS += -fPIC
endif

# Compiled once per scale, then namespaced.
SCALED_SRCS := \
	src/core/sr.c \
	src/core/rdp_commands.c \
	src/core/rdp_memory.c \
	src/core/framebuffer.c \
	src/core/combiner.c \
	src/core/combiner_fast.c \
	src/core/blender.c \
	src/core/fragment.c \
	src/core/fragment_fast.c \
	src/core/fragment_profile.c \
	src/core/sampler_fast.c \
	src/core/raster.c \
	src/core/raster_coverage.c \
	src/core/tmem.c \
	src/core/primitive_state.c \
	src/core/span_setup.c \
	src/core/pipeline.c \
	src/core/vi.c

# Compiled once, shared by both copies: the scale selector (the public sr_* API)
# and the thread pool, which is process-wide and has no scale dependency.
SHARED_CORE_SRCS := \
	src/core/sr_dispatch.c \
	src/core/sr_threads_vi.c \
	src/core/sr_async.c \
	$(PLATFORM_SRCS)

PJ64_SRCS := \
	src/plugin/pj64/pj64_gfx.c \
	src/plugin/pj64/pj64_dump.c \
	src/plugin/pj64/pj64_log.c

M64P_SRCS := \
	src/plugin/mupen64plus/mupen64plus_gfx.c

# One presenter for every OS. Its owned-context (WGL) half compiles away off
# Windows; mupen64plus only ever uses the external-context half.
PRESENT_SRCS := \
	src/present/sr_present_gl.c

# ---- Objects ---------------------------------------------------------------
# 64-bit set (mupen64plus): core + present + m64p
CORE_OBJS    := $(patsubst src/core/%.c,$(OBJ_DIR)/core_s1_%.o,$(SCALED_SRCS)) \
	$(patsubst src/core/%.c,$(OBJ_DIR)/core_s2_%.o,$(SCALED_SRCS)) \
	$(patsubst src/core/%.c,$(OBJ_DIR)/core_%.o,$(SHARED_CORE_SRCS))
PRESENT_OBJS := $(patsubst src/present/%.c,$(OBJ_DIR)/present_%.o,$(PRESENT_SRCS))
M64P_OBJS    := $(patsubst src/plugin/mupen64plus/%.c,$(OBJ_DIR)/m64p_%.o,$(M64P_SRCS))

# 32-bit set (Project64): core + present + pj64
CORE32_OBJS    := $(patsubst src/core/%.c,$(BUILD32_DIR)/core_s1_%.o,$(SCALED_SRCS)) \
	$(patsubst src/core/%.c,$(BUILD32_DIR)/core_s2_%.o,$(SCALED_SRCS)) \
	$(patsubst src/core/%.c,$(BUILD32_DIR)/core_%.o,$(SHARED_CORE_SRCS))
PRESENT32_OBJS := $(patsubst src/present/%.c,$(BUILD32_DIR)/present_%.o,$(PRESENT_SRCS))
PJ64_OBJS      := $(patsubst src/plugin/pj64/%.c,$(BUILD32_DIR)/pj64_%.o,$(PJ64_SRCS))

PJ64_DLL := $(BUILD32_DIR)/softrdp-pj64.dll
M64P_DLL := $(OBJ_DIR)/mupen64plus-video-softrdp$(DLL)

# ---- Top-level targets -----------------------------------------------------
.PHONY: all pj64 mupen64plus clean

# The Project64 plugin is a 32-bit Windows DLL by definition, so off Windows
# "all" is the mupen64plus plugin alone.
ifeq ($(WINDOWS),1)
all: pj64 mupen64plus
else
all: mupen64plus
endif
pj64: $(PJ64_DLL)
mupen64plus: $(M64P_DLL)

# ---- Directory creation (order-only, never triggers a rebuild) -------------
# sort dedupes: OBJ_DIR is BUILD_DIR on Windows.
$(sort $(BUILD_DIR) $(BUILD32_DIR) $(OBJ_DIR)):
	@$(call MKDIR,$@)

# ---- Compile: 64-bit (host) ------------------------------------------------
# Make prefers the shortest stem, so core_s1_sr.o takes the s1 rule below
# rather than core_%.o with the stem "s1_sr".
$(OBJ_DIR)/core_s1_%.o: src/core/%.c | $(OBJ_DIR)
	$(CC) $(HOST_CFLAGS) $(SCALE1_FLAGS) -c $< -o $@
$(OBJ_DIR)/core_s2_%.o: src/core/%.c | $(OBJ_DIR)
	$(CC) $(HOST_CFLAGS) $(SCALE2_FLAGS) -c $< -o $@
$(OBJ_DIR)/core_%.o: src/core/%.c | $(OBJ_DIR)
	$(CC) $(HOST_CFLAGS) -c $< -o $@

$(OBJ_DIR)/m64p_%.o: src/plugin/mupen64plus/%.c | $(OBJ_DIR)
	$(CC) $(HOST_CFLAGS) -c $< -o $@
$(OBJ_DIR)/present_%.o: src/present/%.c | $(OBJ_DIR)
	$(CC) $(HOST_CFLAGS) -c $< -o $@

# ---- Compile: 32-bit (MinGW cross) -----------------------------------------
$(BUILD32_DIR)/core_s1_%.o: src/core/%.c | $(BUILD32_DIR)
	$(PJ64_CC) $(PJ64_CFLAGS) $(SCALE1_FLAGS) -c $< -o $@
$(BUILD32_DIR)/core_s2_%.o: src/core/%.c | $(BUILD32_DIR)
	$(PJ64_CC) $(PJ64_CFLAGS) $(SCALE2_FLAGS) -c $< -o $@
$(BUILD32_DIR)/core_%.o: src/core/%.c | $(BUILD32_DIR)
	$(PJ64_CC) $(PJ64_CFLAGS) -c $< -o $@

$(BUILD32_DIR)/pj64_%.o: src/plugin/pj64/%.c | $(BUILD32_DIR)
	$(PJ64_CC) $(PJ64_CFLAGS) -c $< -o $@
$(BUILD32_DIR)/present_%.o: src/present/%.c | $(BUILD32_DIR)
	$(PJ64_CC) $(PJ64_CFLAGS) -c $< -o $@

# ---- Link ------------------------------------------------------------------
$(M64P_DLL): $(CORE_OBJS) $(PRESENT_OBJS) $(M64P_OBJS)
	$(CC) -shared $^ -o $@ $(LDFLAGS) $(PLUGIN_LIBS)

$(PJ64_DLL): $(CORE32_OBJS) $(PRESENT32_OBJS) $(PJ64_OBJS)
	$(PJ64_CC) -shared $^ -o $@ $(LDFLAGS) $(PLUGIN_LIBS)

# ---- Clean -----------------------------------------------------------------
ifeq ($(WINDOWS),1)
clean:
	@if exist $(BUILD_DIR) $(RM) $(BUILD_DIR)\*.o $(BUILD_DIR)\*.d $(BUILD_DIR)\*.dll
	@if exist $(BUILD32_DIR) $(RM) $(BUILD32_DIR)\*.o $(BUILD32_DIR)\*.d $(BUILD32_DIR)\*.dll
else
clean:
	@rm -f $(OBJ_DIR)/*.o $(OBJ_DIR)/*.d $(OBJ_DIR)/*$(DLL)
endif

# ---- Auto-generated header dependencies ------------------------------------
# This is what makes incremental builds correct: touching a header now
# recompiles exactly the translation units that include it (and nothing else),
# instead of forcing a full clean rebuild.
DEPS := $(wildcard $(OBJ_DIR)/*.d $(BUILD32_DIR)/*.d)
-include $(DEPS)
