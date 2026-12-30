.SUFFIXES:
ifeq ($(strip $(DEVKITPRO)),)
$(error "DEVKITPRO is not set")
endif
TOPDIR ?= $(CURDIR)
include $(DEVKITPRO)/libnx/switch_rules

TARGET      := NXRec
BUILD       := build
APP_TITLE   := NXRec Gallery
APP_AUTHOR  := MZee
APP_VERSION := 0.7.3

PKGS     := sdl2 SDL2_ttf libavformat libavcodec libavutil
PKGCONF  := PKG_CONFIG_PATH=$(PORTLIBS)/lib/pkgconfig pkg-config
ARCH     := -march=armv8-a+crc+crypto -mtune=cortex-a57 -mtp=soft -fPIE
CFLAGS   := -Wall -O2 -ffunction-sections $(ARCH) $(INCLUDE) -D__SWITCH__ $(shell $(PKGCONF) --cflags $(PKGS))
ASFLAGS  := $(ARCH)
LDFLAGS   = -specs=$(DEVKITPRO)/libnx/switch.specs $(ARCH) -Wl,--gc-sections -Wl,--wrap=pthread_create -Wl,-Map,$(notdir $*.map)
LIBS     := $(shell $(PKGCONF) --libs --static $(PKGS)) -lnx -lm
LIBDIRS  := $(PORTLIBS) $(LIBNX)

ifneq ($(BUILD),$(notdir $(CURDIR)))
export OUTPUT   := $(CURDIR)/$(TARGET)
export TOPDIR   := $(CURDIR)
export VPATH    := $(CURDIR)/source
export DEPSDIR  := $(CURDIR)/$(BUILD)
export OFILES   := main.o qrcodegen.o threads.o
export LD       := $(CXX)
export INCLUDE  := $(foreach d,$(LIBDIRS),-I$(d)/include)
export LIBPATHS := $(foreach d,$(LIBDIRS),-L$(d)/lib)

.PHONY: all clean
all: $(BUILD)
	@$(MAKE) --no-print-directory -C $(BUILD) -f $(CURDIR)/Makefile
$(BUILD):
	@mkdir -p $@
clean:
	@rm -rf $(BUILD) $(TARGET).elf $(TARGET).nro $(TARGET).nacp
else
all: $(OUTPUT).nro
$(OUTPUT).nro: $(OUTPUT).elf $(OUTPUT).nacp $(TOPDIR)/icon.jpg
	@elf2nro $< $@ --nacp=$(OUTPUT).nacp --icon=$(TOPDIR)/icon.jpg
$(OUTPUT).elf: $(OFILES)
-include $(DEPSDIR)/*.d
endif
