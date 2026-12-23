# Boot image assembly: initrd, ISO (BIOS+UEFI hybrid) and raw disk image.
ISO := $(BUILD)/nordlys.iso
IMG := $(BUILD)/nordlys.img
INITRD := $(BUILD)/initrd.img
SYSROOT := $(BUILD)/sysroot
LIMINE_DIR := $(DEPS)/limine
LIMINE_CONF := $(ROOT)/boot/limine.conf

.PHONY: iso img initrd sysroot

iso: $(ISO)
img: $(IMG)
initrd: $(INITRD)

# The sysroot is (re)populated from the userland build and static files.
sysroot: $(USER_TARGETS)
	$(Q)$(ROOT)/tools/mksysroot.sh $(ROOT) $(BUILD) $(SYSROOT)

$(INITRD): sysroot $(ROOT)/tools/mkinitrd.py
	@echo "  INITRD  $(patsubst $(ROOT)/%,%,$@)"
	$(Q)$(PYTHON) $(ROOT)/tools/mkinitrd.py $(SYSROOT) $@

$(ISO): $(KERNEL_ELF) $(INITRD) $(LIMINE_CONF) $(ROOT)/tools/mkiso.sh
	@echo "  ISO     $(patsubst $(ROOT)/%,%,$@)"
	$(Q)$(ROOT)/tools/mkiso.sh $(LIMINE_DIR) $(LIMINE_CONF) $(KERNEL_ELF) $(INITRD) $@

$(IMG): $(KERNEL_ELF) $(INITRD) $(LIMINE_CONF) $(ROOT)/tools/mkimg.sh
	@echo "  IMG     $(patsubst $(ROOT)/%,%,$@)"
	$(Q)$(ROOT)/tools/mkimg.sh $(LIMINE_DIR) $(LIMINE_CONF) $(KERNEL_ELF) $(INITRD) $@
