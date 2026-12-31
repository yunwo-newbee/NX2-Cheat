# SeedFusion minimal in-game helper module (kaiHEN 1.0.0 subsdk style)
DEVKITPRO ?= /d/devkitPro
LIBOUNCE ?= $(DEVKITPRO)/libounce
include $(LIBOUNCE)/switch2_cpu.mk
PREFIX := $(DEVKITPRO)/devkitA64/bin/aarch64-none-elf-
OUT := build
ARCH := $(SWITCH2_CPU) -mtp=soft -fPIC
CFLAGS := $(ARCH) -std=gnu11 -O2 -Wall -Wextra -Wno-unused-parameter -fvisibility=hidden \
    -ffunction-sections -fno-stack-protector -MMD -MP \
    -D__SWITCH__ -D__SWITCH2__ -I$(LIBOUNCE)/include -I$(DEVKITPRO)/libnx/include \
    -I$(DEVKITPRO)/portlibs/switch2/include

all: $(OUT)/sfcheat-helper.nso

$(OUT):
	mkdir -p $@

$(OUT)/%.o: source/%.c | $(OUT)
	$(PREFIX)gcc $(CFLAGS) -c $< -o $@

$(OUT)/%.o: source/%.s | $(OUT)
	$(PREFIX)gcc $(ARCH) -c $< -o $@

$(OUT)/helper.elf: $(OUT)/crt0.o $(OUT)/helper.o attach.ld
	$(PREFIX)gcc $(ARCH) -nostartfiles -shared -Wl,-T,attach.ld -Wl,--gc-sections \
	    -Wl,-z,text -Wl,--build-id=sha1 -Wl,--hash-style=sysv -Wl,-init=SfHelperInit \
	    -Wl,-Bsymbolic -Wl,--exclude-libs=ALL \
	    $(OUT)/crt0.o $(OUT)/helper.o -L$(LIBOUNCE)/lib -lounce_core -lc -lgcc -o $@

$(OUT)/sfcheat-helper.nso: $(OUT)/helper.elf
	$(DEVKITPRO)/tools/bin/elf2nso $< $@

clean:
	rm -rf $(OUT)

-include $(OUT)/*.d
.PHONY: all clean
