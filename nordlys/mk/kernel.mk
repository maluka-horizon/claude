# Kernel build rules.
KDIR := $(ROOT)/kernel
KBUILD := $(BUILD)/kernel
KERNEL_ELF := $(BUILD)/nordlys.elf
KGEN := $(KBUILD)/gen

KSRCS := $(shell find $(KDIR) -name '*.cpp' -o -name '*.S' | sort) \
         $(ROOT)/lib/common/string.cpp $(ROOT)/lib/common/format.cpp
KOBJS := $(patsubst $(ROOT)/%,$(KBUILD)/%.o,$(KSRCS))

KCXXFLAGS := --target=x86_64-unknown-none-elf -std=c++23 -ffreestanding -nostdinc -isystem $(CLANG_RESDIR)/include \
	-fno-exceptions -fno-rtti -fno-stack-protector -fno-stack-check -fno-pic -fno-pie \
	-mno-red-zone -mcmodel=kernel -mgeneral-regs-only -fno-omit-frame-pointer -fcheck-new \
	-fno-threadsafe-statics -fno-strict-aliasing -fno-use-cxa-atexit \
	$(OPT) -g $(WARN) $(REPRO) -MMD -MP \
	-I$(KDIR)/include -I$(ROOT)/lib -I$(ROOT)/third_party/limine -I$(KGEN) -I$(ROOT)/abi \
	-DNORDLYS_BUILD_ID=\"$(BUILD_ID)\" -D__NORDLYS_KERNEL__
KASFLAGS := --target=x86_64-unknown-none-elf -MMD -MP $(REPRO)

CONSOLE_FONT := $(DEPS)/fonts/JetBrainsMono-Regular.ttf
CONSOLE_FONT_PX ?= 18
MKFONT := $(BUILD)/host/mkfont

$(MKFONT): $(ROOT)/tools/mkfont.cpp
	@mkdir -p $(dir $@)
	$(Q)$(HOSTCXX) -O2 -o $@ $< -lm

$(KGEN)/font_console.h: $(MKFONT) $(CONSOLE_FONT)
	@mkdir -p $(dir $@)
	$(Q)$(MKFONT) $(CONSOLE_FONT) $(CONSOLE_FONT_PX) $@

$(KBUILD)/%.cpp.o: $(ROOT)/%.cpp | $(KGEN)/font_console.h
	@mkdir -p $(dir $@)
	@echo "  CXX     $(patsubst $(ROOT)/%,%,$<)"
	$(Q)$(CXX) $(KCXXFLAGS) -c $< -o $@

$(KBUILD)/%.S.o: $(ROOT)/%.S
	@mkdir -p $(dir $@)
	@echo "  AS      $(patsubst $(ROOT)/%,%,$<)"
	$(Q)$(CC) $(KASFLAGS) -c $< -o $@

$(KERNEL_ELF): $(KOBJS) $(KDIR)/linker.ld
	@echo "  LD      $(patsubst $(ROOT)/%,%,$@)"
	$(Q)$(LD) -nostdlib -static -T $(KDIR)/linker.ld -z max-page-size=0x1000 --build-id=none -o $@ $(KOBJS)
	@size=$$(stat -c %s $@); echo "  kernel image: $$size bytes"; \
	  if [ $$size -gt 16777216 ]; then echo "error: kernel image exceeds 16 MiB budget" >&2; exit 1; fi

-include $(KOBJS:.o=.d)
