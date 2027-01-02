#---------------------------------------------------------------------------------
# SeedFusion standalone overlay PoC (libultrahand / Switch 2 kaiHEN nx-ovlloader)
#---------------------------------------------------------------------------------
ifeq ($(strip $(DEVKITPRO)),)
$(error "Please set DEVKITPRO in your environment. export DEVKITPRO=<path to>/devkitpro")
endif

TOPDIR ?= $(CURDIR)
# NX2-Cheat only targets Switch 2 (kaiHEN nx-ovlloader / libounce). Force the
# ounce build even if "make" is invoked without the explicit "ounce" goal;
# a Switch 1 build gets an "ULTR" signature and is rejected as incompatible on Switch 2.
SWITCH2 := 1
include ${TOPDIR}/lib/libultrahand/ultrahand_rules.mk

TARGET      := sf-cheat
BUILD       := build
SOURCES     := source
KAIHEN_SRC  ?= ../kaihen_1.0.0_src/kaihen-1.0.0
INCLUDES    := source $(KAIHEN_SRC)/libkaihen/include
NO_ICON     := 1
APP_TITLE   := NX2-Cheat
APP_AUTHOR  := Yunwo
APP_VERSION := 1.2.0

include ${TOPDIR}/lib/libultrahand/ultrahand.mk

ARCH := -march=armv8-a+simd+crc+crypto -mtune=cortex-a57 -mtp=soft -fPIE

CFLAGS := -g -Wall -O2 -ffunction-sections -fdata-sections \
          -fomit-frame-pointer -fno-strict-aliasing $(ARCH) $(DEFINES)
CFLAGS += $(INCLUDE) -D__SWITCH__ -DAPP_VERSION="\"$(APP_VERSION)\""
CFLAGS += -DUI_OVERRIDE_PATH="\"/config/sf-cheat/\""

CXXFLAGS := $(CFLAGS) -std=c++23 -Wno-dangling-else -fno-exceptions -fno-rtti \
            -fno-unwind-tables -fno-asynchronous-unwind-tables
ASFLAGS := $(ARCH)

LDFLAGS := -specs=$(DEVKITPRO)/libnx/switch.specs $(ARCH) -Wl,-Map,$(notdir $*.map) -Wl,--gc-sections
LIBS := -lcurl -lz -lminizip -lmbedtls -lmbedx509 -lmbedcrypto -lnx

include ${TOPDIR}/lib/libultrahand/ultrahand_switch2.mk

LIBDIRS := $(PORTLIBS) $(LIBNX)

include ${TOPDIR}/lib/libultrahand/ultrahand_overlay.mk

