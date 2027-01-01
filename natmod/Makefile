# Build pngio as a native .mpy: make MPY_DIR=<micropython checkout> ARCH=x64
# SPDX-License-Identifier: MIT

# `make clean` needs MPY_DIR too: the build rules come from MicroPython.
ifeq ($(strip $(MPY_DIR)),)
$(error Set MPY_DIR to a MicroPython v1.29.0 checkout: make MPY_DIR=/path/to/micropython ARCH=x64)
endif

ARCH ?= x64
MOD = pngio
SRC = pngio_natmod.c pngio_core.c
vpath pngio_core.c ../src

# The shared build kit, cloned here at the pinned tag on the first build.
# Set NATMOD_DIR to use a checkout of your own.
NATMOD_KIT_REF ?= v0.2.1
NATMOD_DIR ?= $(CURDIR)/.natmod-$(NATMOD_KIT_REF)/natmod
NATMOD_CONFIG = pngio_config.h
NATMOD_BINDINGS = ../src/mod_pngio.c
NATMOD_BINDING_OBJ = pngio_natmod.o

PNGIO_REVISION := $(shell git -C .. describe --always --dirty --abbrev=7 2>/dev/null || echo unknown)
CFLAGS += -I../src -DPNGIO_REVISION='"$(PNGIO_REVISION)"'
CFLAGS += -Wno-unused-function -Wno-sign-compare

# The clone rule below must not become the default goal.
.DEFAULT_GOAL := all

$(NATMOD_DIR)/natmod.mk:
	git clone --quiet --depth 1 --branch $(NATMOD_KIT_REF) https://github.com/PyDevices/micropython-natmod $(dir $(NATMOD_DIR))
include $(NATMOD_DIR)/natmod.mk
