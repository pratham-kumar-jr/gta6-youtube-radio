# ytradio: one source tree, two builds.
#   make host   -> build/host/ytradio      (macOS / Linux, to test on a computer)
#   make ps5    -> build/ps5/ytradio.elf   (needs the PS5 Payload SDK: PS5_PAYLOAD_SDK=~/ps5-payload-sdk)
#   make send PS5_IP=192.168.1.50          (send the ELF to the console's ELF loader on port 9021)
# Run sh tools/deps.sh once first (third-party sources).

TP      := third_party
BEARSSL := $(TP)/bearssl-0.6
OPUS    := $(TP)/opus-1.5.2
YYJSON  := $(TP)/yyjson-0.10.0
SHINE   := $(TP)/shine-3.1.1
QRGEN   := $(TP)/QR-Code-generator-1.8.0/c

ifeq ($(wildcard $(OPUS)/opus_sources.mk),)
$(error third-party sources missing: run  sh tools/deps.sh)
endif
include $(OPUS)/celt_sources.mk $(OPUS)/silk_sources.mk $(OPUS)/opus_sources.mk

TARGET ?= host
OBJ    := build/$(TARGET)
GEN    := build/gen

ifeq ($(TARGET),ps5)
  PS5_PAYLOAD_SDK ?= $(HOME)/ps5-payload-sdk
  LLVM_CONFIG     ?= $(firstword $(wildcard /opt/homebrew/opt/llvm@18/bin/llvm-config /opt/homebrew/opt/llvm/bin/llvm-config /usr/local/opt/llvm/bin/llvm-config))
  export LLVM_CONFIG
  CC      := $(PS5_PAYLOAD_SDK)/bin/prospero-clang
  OUT     := $(OBJ)/ytradio.elf
  TFLAGS  := -DYTR_PS5
  # BearSSL: we give it the time and the entropy ourselves; plain C (no CPU-specific code paths)
  BRFLAGS := -DBR_USE_URANDOM=0 -DBR_USE_GETENTROPY=0 -DBR_USE_UNIX_TIME=0 -DBR_USE_WIN32_RAND=0 \
             -DBR_USE_WIN32_TIME=0 -DBR_RDRAND=0 -DBR_AES_X86NI=0 -DBR_SSE2=0 -DBR_POWER8=0 -DBR_INT128=0 -DBR_UMUL128=0
  LDLIBS  := -lkernel_sys -lSceNotification -lSceSystemService -lpthread
else
  CC      ?= cc
  OUT     := $(OBJ)/ytradio
  TFLAGS  :=
  BRFLAGS :=
  LDLIBS  := -lpthread -lm
endif

CFLAGS  := -O2 -std=gnu11 -ffunction-sections -fdata-sections $(TFLAGS)
WARN    := -Wall -Wextra -Wno-unused-parameter

OPUS_SRC   := $(addprefix $(OPUS)/,$(CELT_SOURCES) $(SILK_SOURCES) $(SILK_SOURCES_FLOAT) $(OPUS_SOURCES) $(OPUS_SOURCES_FLOAT))
BEARSSL_SRC:= $(wildcard $(BEARSSL)/src/*.c $(BEARSSL)/src/*/*.c)
SHINE_SRC  := $(wildcard $(SHINE)/src/lib/*.c)
APP_SRC    := $(wildcard src/*.c)

OBJS := $(patsubst $(TP)/%.c,$(OBJ)/tp/%.o,$(OPUS_SRC) $(BEARSSL_SRC) $(SHINE_SRC)) \
        $(OBJ)/tp/yyjson.o $(OBJ)/tp/qrcodegen.o $(patsubst src/%.c,$(OBJ)/app/%.o,$(APP_SRC))

# The embedded speaker-service ELF (PS5 only): see the rules further down.
ifeq ($(TARGET),ps5)
  OBJS += build/ps5/svc_embed.o
endif

OPUS_CFLAGS := -DOPUS_BUILD -DVAR_ARRAYS -DHAVE_LRINTF -DHAVE_LRINT -I$(OPUS)/include -I$(OPUS)/celt -I$(OPUS)/silk -I$(OPUS)/silk/float -I$(OPUS)
APP_CFLAGS  := $(WARN) -I$(BEARSSL)/inc -I$(OPUS)/include -I$(YYJSON)/src -I$(SHINE)/src/lib -I$(QRGEN) -I$(TP)/stb -I$(GEN) -Isrc

# The GTA VI code caves are assembled from src/asm/*.asm, which also proves the port
# against GTA6-FM's shipped blobs. Regenerated whenever a cave source or the address
# map changes. Requires nasm (brew install nasm).
ASM_SRC := $(wildcard src/asm/*.asm) $(wildcard src/asm/addrs.inc) src/asm/build_caves.sh
src/caves_gen.h: $(ASM_SRC)
	sh src/asm/build_caves.sh

# Proves every game address we claim sits in a range VI-Patch reports as free, so the
# fused payload coexists with a separately installed VI-Patch. Needs the VI-Patch
# checkout; skips cleanly (and says so) when it is not there.
.PHONY: coexist
coexist:
	@sh src/asm/check_coexist.sh

.PHONY: all host ps5 send clean
all: host

host:
	@$(MAKE) --no-print-directory TARGET=host build/host/ytradio
ps5:
	@$(MAKE) --no-print-directory TARGET=ps5 build/ps5/ytradio.elf

$(OUT): $(OBJS)
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS) $(if $(filter ps5,$(TARGET)),-Wl$(,)--gc-sections,$(if $(filter Darwin,$(shell uname)),-Wl$(,)-dead_strip,-Wl$(,)--gc-sections))
	@echo "built $@ ($$(wc -c < $@) bytes)"

, := ,

$(OBJ)/tp/opus-1.5.2/%.o: $(OPUS)/%.c
	@mkdir -p $(dir $@)
	@$(CC) $(CFLAGS) $(OPUS_CFLAGS) -c $< -o $@
$(OBJ)/tp/bearssl-0.6/%.o: $(BEARSSL)/%.c
	@mkdir -p $(dir $@)
	@$(CC) $(CFLAGS) $(BRFLAGS) -I$(BEARSSL)/inc -I$(BEARSSL)/src -c $< -o $@
$(OBJ)/tp/shine-3.1.1/%.o: $(SHINE)/%.c
	@mkdir -p $(dir $@)
	@$(CC) $(CFLAGS) -w -Icompat -c $< -o $@
$(OBJ)/tp/yyjson.o: $(YYJSON)/src/yyjson.c
	@mkdir -p $(dir $@)
	@$(CC) $(CFLAGS) -c $< -o $@
$(OBJ)/tp/qrcodegen.o: $(QRGEN)/qrcodegen.c
	@mkdir -p $(dir $@)
	@$(CC) $(CFLAGS) -c $< -o $@
# src/caves_gen.h is generated (see the rule above), so it is listed explicitly: $(wildcard
# src/*.h) is expanded when the Makefile is read, when a clean tree has no such file yet.
$(OBJ)/app/%.o: src/%.c $(wildcard src/*.h) src/caves_gen.h $(GEN)/remote_html.h $(GEN)/icon0_png.h $(if $(filter ps5,$(TARGET)),$(GEN)/tile_elf.h)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(APP_CFLAGS) -c $< -o $@

$(GEN)/remote_html.h: src/remote.html
	@mkdir -p $(GEN)
	cd src && xxd -i remote.html > ../$@

# the home-tile helper (PS5 only), embedded in ytradio.elf
build/ps5/ytradio-tile.elf: src/tile/tile_main.c
	@mkdir -p build/ps5
	$(PS5_PAYLOAD_SDK)/bin/prospero-clang -O2 -Wall -o $@ $< -lSceIpmi -lSceAppInstUtil -lSceUserService -lSceSystemService
$(GEN)/tile_elf.h: build/ps5/ytradio-tile.elf
	@mkdir -p $(GEN)
	cd build/ps5 && xxd -i -n tile_elf ytradio-tile.elf > ../gen/tile_elf.h

$(GEN)/icon0_png.h: assets/icon0.png
	@mkdir -p $(GEN)
	cd assets && xxd -i icon0.png > ../$@

# --- the speaker service, embedded in ytradio.elf -------------------------------
# SceShellUI holds the console's audio-output budget that a payload does not have, so
# the PCM our clock thread produces is played by a service injected into it. The service
# ELF is built here and incbin'd (src/svc/svc_embed.S), the same way GTA6-FM did it.
# NO_OVERLAY: the Mono overlay only drew the title in the wheel; the fused build writes
# the station name through the game's own text object instead (see gta_game.c).
SVC_ELF := build/ps5/radio_svc.elf

$(SVC_ELF): src/svc/radio_svc.c src/svc/shellui_inject.c src/svc/shellui_inject.h src/svc/shellui_overlay.h
	@mkdir -p build/ps5
	$(PS5_PAYLOAD_SDK)/bin/prospero-clang -O2 -Wall -DNO_OVERLAY -Isrc/svc -o $@ \
		src/svc/radio_svc.c src/svc/shellui_inject.c -lkernel_sys -lpthread

# The service ELF is embedded with .incbin, so it must not be text-relocated; the
# assembler rule records it as data in the payload's rodata.
build/ps5/svc_embed.o: src/svc/svc_embed.S $(SVC_ELF)
	$(PS5_PAYLOAD_SDK)/bin/prospero-clang -c -o $@ $<

PS5_IP   ?=
PS5_PORT ?= 9021
send: ps5
	@test -n "$(PS5_IP)" || (echo "set PS5_IP=<console address>"; exit 1)
	nc -w 3 $(PS5_IP) $(PS5_PORT) < build/ps5/ytradio.elf && echo "sent to $(PS5_IP):$(PS5_PORT)"

clean:
	rm -rf build
