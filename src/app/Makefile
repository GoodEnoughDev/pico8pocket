APP          := pico8pocket
PROJECT_ROOT ?= $(abspath ../..)
SDK_ROOT     ?= $(PROJECT_ROOT)/.deps/openfpgaos-sdk
FAKE08_ROOT  ?= $(PROJECT_ROOT)/.deps/fake-08
SDK_DIR      := $(SDK_ROOT)/src/sdk
OBJ_DIR      := $(PROJECT_ROOT)/.obj/$(APP)
BUILD_DIR    := $(OBJ_DIR)
SDK_CONTAINER := $(PROJECT_ROOT)/tools/sdk-container.sh
Z8LUA_ROOT := $(FAKE08_ROOT)/libs/z8lua
Z8LUA_GENERATED_DIR := $(PROJECT_ROOT)/build/generated/z8lua

include $(PROJECT_ROOT)/mk/z8lua.mk

Z8LUA_GENERATED := $(addprefix $(Z8LUA_GENERATED_DIR)/,$(addsuffix .cpp,$(Z8LUA_NAMES)))

SRCS := \
	$(PROJECT_ROOT)/src/app/main.c \
	$(PROJECT_ROOT)/src/app/state_store.c \
	$(PROJECT_ROOT)/src/app/settings.c \
	$(PROJECT_ROOT)/src/app/menu.c \
	$(PROJECT_ROOT)/src/app/multicart.c \
	$(PROJECT_ROOT)/src/app/system_input.c \
	$(PROJECT_ROOT)/src/app/scheduler.c \
	$(PROJECT_ROOT)/src/app/perf_log.c \
	$(PROJECT_ROOT)/src/runtime/cart.c \
	$(PROJECT_ROOT)/src/runtime/cart_png.c \
	$(PROJECT_ROOT)/src/runtime/bbs.c \
	$(PROJECT_ROOT)/src/runtime/audio.c \
	$(PROJECT_ROOT)/src/runtime/audio_coproc.c \
	$(PROJECT_ROOT)/src/runtime/display.c \
	$(PROJECT_ROOT)/src/platform/openfpgaos/platform.c \
	$(PROJECT_ROOT)/src/platform/openfpgaos/slot_read.c \
	$(PROJECT_ROOT)/src/platform/openfpgaos/coproc_blob.c \
	$(FAKE08_ROOT)/libs/miniz/miniz.c
SRCS_CXX := \
	$(PROJECT_ROOT)/src/runtime/runtime.cpp \
	$(PROJECT_ROOT)/src/runtime/palette_fast.cpp \
	$(PROJECT_ROOT)/src/runtime/vm_delegate.cpp \
	$(PROJECT_ROOT)/src/runtime/vm_inline.cpp \
	$(PROJECT_ROOT)/src/runtime/vm_native.cpp \
	$(SDK_DIR)/of_cxxabi.cpp \
	$(Z8LUA_GENERATED)

# Test builds: make package PERF_LOG=1 logs timings to save slot 9.
ifeq ($(PERF_LOG),1)
CFLAGS += -DP8P_PERF_LOG
endif
# Experimental native code for hot Lua functions (vm_native.cpp).  Switching
# it needs a full rebuild of the VM objects (touch include/p8p/vm_fasttext.h).
ifeq ($(NATIVE),1)
CXXFLAGS += -DP8P_ENABLE_NATIVE
endif
# Hardware performance counters in the perf log (needs openfpgaCore's p8
# CPU built with --performance-counters; traps on other bitstreams).
ifeq ($(PERF_COUNTERS),1)
CFLAGS += -DP8P_PERF_COUNTERS
endif
ifeq ($(NO_COPROC),1)
CFLAGS += -DP8P_NO_COPROC
endif
CFLAGS += -D_GNU_SOURCE -std=c11 -I$(PROJECT_ROOT)/include -I$(FAKE08_ROOT)/libs/miniz
CXXFLAGS += -D_GNU_SOURCE -DLUA_USE_LONGJMP -std=c++17 \
	-include stdlib.h \
	-include $(PROJECT_ROOT)/include/p8p/vm_fasttext.h \
	-I$(PROJECT_ROOT)/include \
	-I$(Z8LUA_ROOT) \
	-I$(PROJECT_ROOT)/src/compat/cxx

# z8lua is the dominant cost on the Pocket's small RISC-V CPU.  The later
# -O3 intentionally overrides sdk.mk's -O2, and LTO lets the compiler fold
# the many tiny VM/fixed-point helpers across translation units.
CFLAGS += -O3 -flto -fomit-frame-pointer
CXXFLAGS += -O3 -flto -fomit-frame-pointer -fwrapv
# Keep the interpreter's per-handler dispatch jumps separate
# (patches/z8lua-threaded-dispatch.patch).
CXXFLAGS += -fno-crossjumping
# LTO's final code-generation step also needs per-function sections so the
# project linker policy can select individual functions.
LDFLAGS += -flto -ffunction-sections -fdata-sections

.DEFAULT_GOAL := all

include $(SDK_DIR)/sdk.mk

# The SDK does not emit dependency files for application includes. A registry
# update must invalidate the object that contains the compiled list.
$(call sdk_app_object,$(PROJECT_ROOT)/src/runtime/cart.c): \
	$(PROJECT_ROOT)/include/p8p/cart.h $(PROJECT_ROOT)/include/p8p/incompatible_carts.inc
$(call sdk_app_object,$(PROJECT_ROOT)/src/runtime/bbs.c): \
	$(PROJECT_ROOT)/include/p8p/bbs.h $(PROJECT_ROOT)/include/p8p/bbs_catalog.inc

# The shared app/runtime interfaces also affect incremental Pocket builds.
$(foreach source,$(SRCS) $(PROJECT_ROOT)/src/runtime/runtime.cpp,$(call sdk_app_object,$(source))): \
	$(wildcard $(PROJECT_ROOT)/include/p8p/*.h)

# Audio coprocessor firmware (src/coproc), embedded by coproc_blob.c.
COPROC_OUT := $(OBJ_DIR)/coproc
COPROC_BIN := $(COPROC_OUT)/coproc.bin
$(COPROC_BIN): $(wildcard $(PROJECT_ROOT)/src/coproc/*) \
		$(wildcard $(PROJECT_ROOT)/src/coproc/include/*) \
		$(PROJECT_ROOT)/src/runtime/audio.c $(wildcard $(PROJECT_ROOT)/include/p8p/*.h)
	$(PROJECT_ROOT)/src/coproc/build.sh $(CC) $(COPROC_OUT) $(PROJECT_ROOT)
$(call sdk_app_object,$(PROJECT_ROOT)/src/platform/openfpgaos/coproc_blob.c): $(COPROC_BIN)
$(call sdk_app_object,$(PROJECT_ROOT)/src/platform/openfpgaos/coproc_blob.c): \
	CFLAGS += -fno-lto -DP8P_COPROC_BIN='"$(COPROC_BIN)"'

# Every z8lua and C++ runtime object (they use z8lua internals) depends on
# every z8lua header: patches change struct
# layouts (Proto, global_State), and an object left on the old layout reads
# the wrong fields (the save-state crash of 2026-12-07).
$(foreach source,$(Z8LUA_GENERATED) $(filter %.cpp,$(SRCS_CXX)),$(call sdk_app_object,$(source))): \
	$(wildcard $(Z8LUA_ROOT)/*.h) $(PROJECT_ROOT)/include/p8p/vm_fasttext.h

$(Z8LUA_GENERATED_DIR)/%.cpp: $(Z8LUA_ROOT)/%.c
	@mkdir -p $(dir $@)
	cp $< $@

all: $(OBJ_DIR)/app.elf
	@$(SIZE) $< 2>/dev/null || true

clean: sdk-clean

.PHONY: all clean

# Keep the small palette leaves out of the whole-program inline budget.
$(call sdk_app_object,$(PROJECT_ROOT)/src/runtime/palette_fast.cpp): CXXFLAGS += -fno-lto
$(call sdk_app_object,$(PROJECT_ROOT)/src/runtime/palette_fast.cpp) $(call sdk_app_object,$(PROJECT_ROOT)/src/runtime/runtime.cpp): $(PROJECT_ROOT)/src/runtime/runtime_internal.h

# Keep the guarded delegate helper outside whole-program IPA.
$(call sdk_app_object,$(PROJECT_ROOT)/src/runtime/vm_delegate.cpp): CXXFLAGS += -fno-lto
LDFLAGS += -Wl,-T,$(PROJECT_ROOT)/mk/vm-cold.ld
# Read the collecting augmentation before the SDK's broad .text wildcard.
# INSERT controls output order; input matching still follows script read order.
ALL_LDFLAGS = -Wl,-T,$(PROJECT_ROOT)/mk/vm-hot.ld $(SDK_LDFLAGS) $(LDFLAGS)

$(OBJ_DIR)/app.elf: $(PROJECT_ROOT)/mk/vm-cold.ld $(PROJECT_ROOT)/mk/vm-hot.ld
