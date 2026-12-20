# Nordlys OS — top-level build.
#   make deps      fetch pinned third-party dependencies (Limine, fonts, test binaries)
#   make           build kernel, userland, initrd and the bootable ISO/IMG
#   make run       boot the ISO in QEMU (BIOS);  make run-uefi  (OVMF)
#   make test      run the automated QEMU test suite
.DEFAULT_GOAL := all
SHELL := /bin/bash

ROOT := $(abspath $(dir $(lastword $(MAKEFILE_LIST))))
BUILD ?= $(ROOT)/build
DEPS ?= $(ROOT)/deps

include $(ROOT)/mk/toolchain.mk
include $(ROOT)/mk/kernel.mk
include $(ROOT)/mk/user.mk
include $(ROOT)/mk/image.mk

.PHONY: all deps clean distclean run run-uefi test kernel

all: iso img

deps:
	$(ROOT)/tools/fetch-deps.sh

kernel: $(KERNEL_ELF)

run: $(ISO)
	$(ROOT)/tools/run-qemu.sh --iso $(ISO) $(QEMU_ARGS)

run-uefi: $(ISO)
	$(ROOT)/tools/run-qemu.sh --uefi --iso $(ISO) $(QEMU_ARGS)

test: $(ISO) $(IMG)
	$(PYTHON) $(ROOT)/tests/run_tests.py --iso $(ISO) --img $(IMG) $(TEST_ARGS)

clean:
	rm -rf $(BUILD)

distclean: clean
	rm -rf $(DEPS)
