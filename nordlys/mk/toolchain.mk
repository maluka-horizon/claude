# Toolchain configuration (LLVM/Clang is the primary compiler).
CC := clang
CXX := clang++
LD := ld.lld
AR := llvm-ar
OBJCOPY := llvm-objcopy
STRIP := llvm-strip
HOSTCXX ?= c++
HOSTCC ?= cc
PYTHON ?= python3
MINGW64 ?= x86_64-w64-mingw32
MINGW32 ?= i686-w64-mingw32

CLANG_RESDIR := $(shell $(CC) -print-resource-dir)
BUILD_ID ?= $(shell git -C $(ROOT) rev-parse --short=12 HEAD 2>/dev/null || echo local)
OPT ?= -O2
WARN := -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -Wno-unused-function

# Make compiled output independent of the checkout location.
REPRO := -ffile-prefix-map=$(ROOT)=. -fno-ident

Q := @
ifeq ($(V),1)
Q :=
endif
