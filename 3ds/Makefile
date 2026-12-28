# Needs devkitARM, libctru, citro3d, citro2d, 3ds-libjpeg-turbo, makerom and bannertool.
ifeq ($(strip $(DEVKITARM)),)
$(error Set DEVKITPRO and DEVKITARM first. See docs/BUILDING.md)
endif
CC      := $(DEVKITARM)/bin/arm-none-eabi-gcc
CTRU    := $(DEVKITPRO)/libctru
PORT    := $(DEVKITPRO)/portlibs/3ds
TOOLS   := $(DEVKITPRO)/tools/bin
MAKEROM ?= makerom
BANNER  ?= bannertool
ARCH    := -march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft
CFLAGS  := -std=gnu11 -g -O3 -Wall -Wextra -mword-relocations -ffunction-sections -fdata-sections -ffast-math $(ARCH) \
           -D__3DS__ -I$(CTRU)/include -I$(PORT)/include
SRC     := $(wildcard source/*.c) ../core/dv_proto.c ../core/dv_wire.c ../core/dv_view.c ../core/dv_http.c ../core/dv_image.c ../core/dv_audio.c ../core/dv_server.c ../core/vendor/monocypher.c ../core/vendor/qrcodegen.c
OBJ     := $(patsubst %.c,build/%.o,$(notdir $(SRC)))
VPATH   := source:../core:../core/vendor
TITLE   := DualView
DESC    := See your iPhone or iPad screen
AUTHOR  := DualView

all: DualView.cia DualView.3dsx
build/%.o: %.c $(wildcard source/*.h ../core/*.h) | build
	$(CC) $(CFLAGS) -c $< -o $@
build: ; mkdir -p $@
build/DualView.elf: $(OBJ)
	$(CC) -specs=3dsx.specs -g $(ARCH) -Wl,--gc-sections $^ -L$(CTRU)/lib -L$(PORT)/lib -ljpeg -lcitro2d -lcitro3d -lctru -lm -o $@
build/icon.smdh: meta/icon.png
	$(BANNER) makesmdh -s "$(TITLE)" -l "$(DESC)" -p "$(AUTHOR)" -i $< -o $@
build/banner.bnr: meta/banner.png meta/banner.wav
	$(BANNER) makebanner -i meta/banner.png -a meta/banner.wav -o $@
DualView.3dsx: build/DualView.elf build/icon.smdh
	$(TOOLS)/3dsxtool $< $@ --smdh=build/icon.smdh
DualView.cia: build/DualView.elf build/icon.smdh build/banner.bnr meta/dualview.rsf
	$(MAKEROM) -f cia -o $@ -elf $< -rsf meta/dualview.rsf -icon build/icon.smdh -banner build/banner.bnr -target t -exefslogo
clean: ; rm -rf build DualView.cia DualView.3dsx
.PHONY: all clean
