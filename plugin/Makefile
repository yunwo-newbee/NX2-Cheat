# SFCheat kaiHEN plugin.
# Built with kaiHEN 1.0.0's own libkaihen headers and plugin runtime
# (libkaihen_plugin.a from the 1.0.0 source tree), the recipe in
# libkaihen/include/kaihen/plugin.h: -lkaihen_plugin -lounce_core, elf2nso.
TARGET := sfcheat
BUILD := build
PREFIX := $(DEVKITPRO)/devkitA64/bin/aarch64-none-elf-
include $(DEVKITPRO)/libounce/switch2_cpu.mk
KAIHEN := /h/SeedFusion/_work/kaihen_1.0.0_src/kaihen-1.0.0
ARCH := $(SWITCH2_CPU) -mtp=soft -fPIE
CFLAGS := $(ARCH) -std=gnu11 -O2 -Wall -Wextra -Wno-unused-parameter -ffunction-sections -fdata-sections \
	-D__SWITCH__ -D__SWITCH2__ \
	-I$(KAIHEN)/libkaihen/include -I$(DEVKITPRO)/libounce/include
LDFLAGS := $(ARCH) -specs=$(DEVKITPRO)/libounce/switch.specs -Wl,--gc-sections
LIBS := -L$(KAIHEN)/libkaihen/build -L$(DEVKITPRO)/libounce/lib \
	-lkaihen_plugin -lounce_core

OBJS := $(BUILD)/main.o

.PHONY: all clean
all: $(TARGET).nso

$(BUILD):
	mkdir -p $@

$(BUILD)/%.o: source/%.c | $(BUILD)
	@echo $(notdir $<)
	@$(PREFIX)gcc $(CFLAGS) -c $< -o $@

$(TARGET).elf: $(OBJS)
	@echo linking ... $(notdir $@)
	@$(PREFIX)gcc $(LDFLAGS) $^ $(LIBS) -o $@

$(TARGET).nso: $(TARGET).elf
	@$(DEVKITPRO)/tools/bin/elf2nso $< $@

clean:
	rm -rf $(BUILD) $(TARGET).elf $(TARGET).nso
