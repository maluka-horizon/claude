# Native userland: musl/clang toolchain, BusyBox, init and the guest tests.
# Sources come from deps/ (run `make deps` first).
TOOLCHAIN := $(BUILD)/toolchain
KHDR := $(DEPS)/kernel-headers
MUSL_TARBALL := $(DEPS)/cache/musl-1.2.6.tar.gz
BUSYBOX_TARBALL := $(DEPS)/cache/busybox-1.37.0.tar.bz2
USER_OUT := $(BUILD)/user/out
TESTS_OUT := $(BUILD)/tests/out
LIBGCC64 := $(shell gcc -print-libgcc-file-name)
LIBGCC32 := $(shell gcc -m32 -print-libgcc-file-name)

# $(1) = musl arch, $(2) = clang triple, $(3) = libgcc.a
define musl_toolchain
$(TOOLCHAIN)/musl-$(1)/.stamp: $(MUSL_TARBALL) $(ROOT)/tools/build-musl.sh
	@echo "  MUSL    $(1)"
	$(Q)$(ROOT)/tools/build-musl.sh $(1) $(MUSL_TARBALL) $(TOOLCHAIN)/musl-src-$(1) $(TOOLCHAIN)/musl-$(1)
	$(Q)touch $$@

$(TOOLCHAIN)/$(1)/note.o: $(ROOT)/userland/lib/note.S
	@mkdir -p $$(dir $$@)
	$(Q)$(CC) --target=$(2) -c $$< -o $$@

$(TOOLCHAIN)/bin/$(1)-nordlys-cc: $(ROOT)/tools/nordlys-cc.in $(TOOLCHAIN)/musl-$(1)/.stamp $(TOOLCHAIN)/$(1)/note.o
	@mkdir -p $$(dir $$@)
	$(Q)sed -e 's|@SYSROOT@|$(TOOLCHAIN)/musl-$(1)|' -e 's|@TRIPLE@|$(2)|' -e 's|@LIBGCC@|$(3)|' \
	    -e 's|@NOTE@|$(TOOLCHAIN)/$(1)/note.o|' -e 's|@KHDR@|$(KHDR)|' -e 's|@RES@|$(CLANG_RESDIR)|' \
	    $$< >$$@.tmp
	$(Q)chmod +x $$@.tmp && mv $$@.tmp $$@
endef
$(eval $(call musl_toolchain,x86_64,x86_64-linux-musl,$(LIBGCC64)))
$(eval $(call musl_toolchain,i386,i386-linux-musl,$(LIBGCC32)))
NCC := $(TOOLCHAIN)/bin/x86_64-nordlys-cc
NCC32 := $(TOOLCHAIN)/bin/i386-nordlys-cc

USER_CFLAGS := -O2 -std=gnu17 -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare $(REPRO)

.PHONY: toolchain userland guest-tests
toolchain: $(NCC) $(NCC32)

# ---- BusyBox (GPL-2.0) -------------------------------------------------------------------
BUSYBOX := $(BUILD)/user/busybox/busybox
$(BUSYBOX): $(BUSYBOX_TARBALL) $(NCC) $(ROOT)/userland/busybox/config.frag $(ROOT)/tools/build-busybox.sh
	@echo "  BUSYBOX"
	$(Q)$(ROOT)/tools/build-busybox.sh $(BUSYBOX_TARBALL) $(BUILD)/user/busybox-src $(NCC) \
	    $(ROOT)/userland/busybox/config.frag $@

# Installs the binary and one symlink per applet (init is Nordlys' own).
$(USER_OUT)/bin/busybox: $(BUSYBOX)
	@echo "  INSTALL busybox"
	$(Q)mkdir -p $(USER_OUT)/bin
	$(Q)cp $< $@
	$(Q)for a in $$($< --list-full); do \
	    case "$$a" in sbin/init|linuxrc|bin/busybox) continue ;; esac; \
	    mkdir -p $(USER_OUT)/$$(dirname $$a); ln -sf /bin/busybox $(USER_OUT)/$$a; \
	done

# ---- Nordlys programs ----------------------------------------------------------------------
$(USER_OUT)/sbin/init: $(ROOT)/userland/init/init.c $(NCC)
	@echo "  NCC     $(patsubst $(ROOT)/%,%,$<)"
	@mkdir -p $(dir $@)
	$(Q)$(NCC) $(USER_CFLAGS) -o $@ $<

# ---- guest tests (run inside Nordlys by /system/tests/runner) ---------------------------
GUEST_TEST_SRCS := $(wildcard $(ROOT)/tests/guest/t_*.c)
GUEST_TEST_SCRIPTS := $(wildcard $(ROOT)/tests/guest/t_*.sh)
GUEST_TESTS := $(patsubst $(ROOT)/tests/guest/%.c,$(TESTS_OUT)/%,$(GUEST_TEST_SRCS)) \
    $(patsubst $(ROOT)/tests/guest/%.c,$(TESTS_OUT)/%32,$(GUEST_TEST_SRCS)) \
    $(patsubst $(ROOT)/tests/guest/%.sh,$(TESTS_OUT)/%,$(GUEST_TEST_SCRIPTS)) $(TESTS_OUT)/runner

# Shell-script tests are installed without the .sh suffix.
$(TESTS_OUT)/%: $(ROOT)/tests/guest/%.sh
	@echo "  INSTALL $(patsubst $(ROOT)/%,%,$<)"
	@mkdir -p $(dir $@)
	$(Q)install -m 0755 $< $@

$(TESTS_OUT)/%: $(ROOT)/tests/guest/%.c $(ROOT)/tests/guest/t.h $(NCC)
	@echo "  NCC     $(patsubst $(ROOT)/%,%,$<)"
	@mkdir -p $(dir $@)
	$(Q)$(NCC) $(USER_CFLAGS) -o $@ $< -lpthread

# The same tests as i386 programs (int 0x80 system call layer).
$(TESTS_OUT)/%32: $(ROOT)/tests/guest/%.c $(ROOT)/tests/guest/t.h $(NCC32)
	@echo "  NCC32   $(patsubst $(ROOT)/%,%,$<)"
	@mkdir -p $(dir $@)
	$(Q)$(NCC32) $(USER_CFLAGS) -o $@ $< -lpthread

# a.out test programs: one freestanding i386 program in all four Linux a.out
# formats (tools/mkaout.py), run by t_aout.sh.
AOUT_KINDS := qmagic zmagic nmagic omagic
AOUT_TESTS := $(patsubst %,$(TESTS_OUT)/aout/hello.%,$(AOUT_KINDS))
AOUT_CFLAGS := --target=i386-linux-gnu -march=i386 -O2 -ffreestanding -fno-pic -fno-pie -fno-stack-protector \
    -fno-builtin -fno-asynchronous-unwind-tables -fno-unwind-tables -Wall -Wextra $(REPRO)
$(BUILD)/tests/aout/hello.o: $(ROOT)/tests/guest/aout/hello.c
	@echo "  CC      $(patsubst $(ROOT)/%,%,$<)"
	@mkdir -p $(dir $@)
	$(Q)$(CC) $(AOUT_CFLAGS) -c $< -o $@
$(BUILD)/tests/aout/hello-%.elf: $(BUILD)/tests/aout/hello.o $(ROOT)/tests/guest/aout/aout.ld
	$(Q)$(LD) -m elf_i386 -static -nostdlib --build-id=none --defsym=BASE=$(if $(filter qmagic,$*),0x1020,0) \
	    -T $(ROOT)/tests/guest/aout/aout.ld $< -o $@
$(TESTS_OUT)/aout/hello.%: $(BUILD)/tests/aout/hello-%.elf $(ROOT)/tools/mkaout.py
	@echo "  AOUT    $(patsubst $(BUILD)/%,%,$@)"
	@mkdir -p $(dir $@)
	$(Q)python3 -I $(ROOT)/tools/mkaout.py $* $< $@ && chmod 0755 $@
GUEST_TESTS += $(AOUT_TESTS)

guest-tests: $(GUEST_TESTS)
userland: $(USER_OUT)/sbin/init $(USER_OUT)/bin/busybox

USER_TARGETS := $(USER_OUT)/sbin/init $(USER_OUT)/bin/busybox $(GUEST_TESTS)
