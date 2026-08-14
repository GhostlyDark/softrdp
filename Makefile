ifeq ($(origin CC),default)
CC := gcc
endif
ifeq ($(origin RM),default)
RM := del /Q
endif

# 32-bit MinGW cross toolchain (Project64 target)
PJ64_CC  ?= i686-w64-mingw32-gcc

# build   = 64-bit objects + mupen64plus DLL
# build32 = 32-bit objects + Project64 DLL
BUILD_DIR   := build
BUILD32_DIR := build32

# ---- Flags -----------------------------------------------------------------
SOFTRDP_LOG ?= 0

CFLAGS ?= -O3 -g -flto
CFLAGS += -mavx2 -std=c17 -Wall -Wextra -Wpedantic -MMD -MP -Isrc \
	-DSOFTRDP_ENABLE_LOG=$(SOFTRDP_LOG)

# One core copy per scale: the scale as a literal, and every exported symbol
# renamed so both copies can be linked into one binary (see sr_namespace.h).
SCALE1_FLAGS := -DSOFTRDP_SCALE=1 -DSR_SCALE_SUFFIX=_s1 -include src/core/sr_namespace.h
SCALE2_FLAGS := -DSOFTRDP_SCALE=2 -DSR_SCALE_SUFFIX=_s2 -include src/core/sr_namespace.h

LDFLAGS ?= -flto
PLUGIN_LIBS := -lopengl32 -lgdi32 -luser32

# Platform layer: the only core sources tied to an OS. A port swaps this list
# for its own <name>_<platform>.c files and leaves the other lists untouched.
PLATFORM_SRCS := \
	src/core/sr_threads_win32.c

# Compiled once per scale, then namespaced.
SCALED_SRCS := \
	src/core/sr.c \
	src/core/rdp_commands.c \
	src/core/rdp_memory.c \
	src/core/framebuffer.c \
	src/core/combiner.c \
	src/core/blender.c \
	src/core/fragment.c \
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
	$(PLATFORM_SRCS)

PJ64_SRCS := \
	src/plugin/pj64/pj64_gfx.c \
	src/plugin/pj64/pj64_dump.c \
	src/plugin/pj64/pj64_log.c

M64P_SRCS := \
	src/plugin/mupen64plus/mupen64plus_gfx.c

PRESENT_SRCS := \
	src/present/sr_present_gl_win32.c

# ---- Objects ---------------------------------------------------------------
# 64-bit set (mupen64plus): core + present + m64p
CORE_OBJS    := $(patsubst src/core/%.c,$(BUILD_DIR)/core_s1_%.o,$(SCALED_SRCS)) \
	$(patsubst src/core/%.c,$(BUILD_DIR)/core_s2_%.o,$(SCALED_SRCS)) \
	$(patsubst src/core/%.c,$(BUILD_DIR)/core_%.o,$(SHARED_CORE_SRCS))
PRESENT_OBJS := $(patsubst src/present/%.c,$(BUILD_DIR)/present_%.o,$(PRESENT_SRCS))
M64P_OBJS    := $(patsubst src/plugin/mupen64plus/%.c,$(BUILD_DIR)/m64p_%.o,$(M64P_SRCS))

# 32-bit set (Project64): core + present + pj64
CORE32_OBJS    := $(patsubst src/core/%.c,$(BUILD32_DIR)/core_s1_%.o,$(SCALED_SRCS)) \
	$(patsubst src/core/%.c,$(BUILD32_DIR)/core_s2_%.o,$(SCALED_SRCS)) \
	$(patsubst src/core/%.c,$(BUILD32_DIR)/core_%.o,$(SHARED_CORE_SRCS))
PRESENT32_OBJS := $(patsubst src/present/%.c,$(BUILD32_DIR)/present_%.o,$(PRESENT_SRCS))
PJ64_OBJS      := $(patsubst src/plugin/pj64/%.c,$(BUILD32_DIR)/pj64_%.o,$(PJ64_SRCS))

PJ64_DLL := $(BUILD32_DIR)/softrdp-pj64.dll
M64P_DLL := $(BUILD_DIR)/mupen64plus-video-softrdp.dll

# ---- Top-level targets -----------------------------------------------------
.PHONY: all pj64 mupen64plus clean

all: pj64 mupen64plus
pj64: $(PJ64_DLL)
mupen64plus: $(M64P_DLL)

# ---- Directory creation (order-only, never triggers a rebuild) -------------
$(BUILD_DIR) $(BUILD32_DIR):
	@if not exist $@ mkdir $@

# ---- Compile: 64-bit (host) ------------------------------------------------
# Make prefers the shortest stem, so core_s1_sr.o takes the s1 rule below
# rather than core_%.o with the stem "s1_sr".
$(BUILD_DIR)/core_s1_%.o: src/core/%.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) $(SCALE1_FLAGS) -c $< -o $@
$(BUILD_DIR)/core_s2_%.o: src/core/%.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) $(SCALE2_FLAGS) -c $< -o $@
$(BUILD_DIR)/core_%.o: src/core/%.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/m64p_%.o: src/plugin/mupen64plus/%.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@
$(BUILD_DIR)/present_%.o: src/present/%.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

# ---- Compile: 32-bit (MinGW cross) -----------------------------------------
$(BUILD32_DIR)/core_s1_%.o: src/core/%.c | $(BUILD32_DIR)
	$(PJ64_CC) $(CFLAGS) $(SCALE1_FLAGS) -c $< -o $@
$(BUILD32_DIR)/core_s2_%.o: src/core/%.c | $(BUILD32_DIR)
	$(PJ64_CC) $(CFLAGS) $(SCALE2_FLAGS) -c $< -o $@
$(BUILD32_DIR)/core_%.o: src/core/%.c | $(BUILD32_DIR)
	$(PJ64_CC) $(CFLAGS) -c $< -o $@

$(BUILD32_DIR)/pj64_%.o: src/plugin/pj64/%.c | $(BUILD32_DIR)
	$(PJ64_CC) $(CFLAGS) -c $< -o $@
$(BUILD32_DIR)/present_%.o: src/present/%.c | $(BUILD32_DIR)
	$(PJ64_CC) $(CFLAGS) -c $< -o $@

# ---- Link ------------------------------------------------------------------
$(M64P_DLL): $(CORE_OBJS) $(PRESENT_OBJS) $(M64P_OBJS)
	$(CC) -shared $^ -o $@ $(LDFLAGS) $(PLUGIN_LIBS)

$(PJ64_DLL): $(CORE32_OBJS) $(PRESENT32_OBJS) $(PJ64_OBJS)
	$(PJ64_CC) -shared $^ -o $@ $(LDFLAGS) $(PLUGIN_LIBS)

# ---- Clean -----------------------------------------------------------------
clean:
	@if exist $(BUILD_DIR) $(RM) $(BUILD_DIR)\*.o $(BUILD_DIR)\*.d $(BUILD_DIR)\*.dll
	@if exist $(BUILD32_DIR) $(RM) $(BUILD32_DIR)\*.o $(BUILD32_DIR)\*.d $(BUILD32_DIR)\*.dll

# ---- Auto-generated header dependencies ------------------------------------
# This is what makes incremental builds correct: touching a header now
# recompiles exactly the translation units that include it (and nothing else),
# instead of forcing a full clean rebuild.
DEPS := $(wildcard $(BUILD_DIR)/*.d $(BUILD32_DIR)/*.d)
-include $(DEPS)
