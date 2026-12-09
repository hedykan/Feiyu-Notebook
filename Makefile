# 肥鱼笔记本: the desktop harness and the Cardputer firmware. The core under firmware/notebook/src/core is
# the notebook's own (D22: started from FEIYU-8's core at feiyu-game 18abc11, changed here from then on).
# Only third-party libraries come from outside: M5GFX (the desktop's SDL panel) and the ESP32 SDK.
SKETCH := firmware/notebook
CORE := $(SKETCH)/src/core
CXX ?= c++
CC ?= cc
CXXFLAGS ?= -std=c++17 -O1 -Wall -Wextra -Wno-unused-parameter -pthread
FQBN ?= m5stack:esp32:m5stack_cardputer:FlashSize=8M,PartitionScheme=default_8MB,PSRAM=disabled
PORT ?= /dev/ttyACM0
ESP32_LIBS ?= $(HOME)/Develope/feiyu-libs/esp32-arduino-libs
FW_FLAGS := --build-property 'compiler.sdk.path=$(ESP32_LIBS)/esp32s3'
M5GFX ?= $(HOME)/Develope/feiyu-libs/M5GFX/src
SDL_CFLAGS := $(shell pkg-config --cflags sdl2)
SDL_LIBS := $(shell pkg-config --libs sdl2)

# Lua (part of the core) and M5GFX for the desktop
LUA_SRC := $(wildcard $(CORE)/lua/*.c)
LUA_OBJ := $(patsubst $(CORE)/lua/%.c,build/lua/%.o,$(LUA_SRC))
build/lua/%.o: $(CORE)/lua/%.c $(CORE)/lua/luaconf.h
	@mkdir -p build/lua
	$(CC) -std=gnu99 -O2 -Wall -c -o $@ $<
build/liblua.a: $(LUA_OBJ)
	ar rcs $@ $^
M5GFX_SRC := $(wildcard $(M5GFX)/lgfx/v1/*.cpp $(M5GFX)/lgfx/v1/misc/*.cpp $(M5GFX)/lgfx/v1/panel/*.cpp \
	$(M5GFX)/lgfx/v1/platforms/sdl/*.cpp $(M5GFX)/lgfx/utility/*.c $(M5GFX)/lgfx/utility/*.cpp \
	) $(shell find $(M5GFX)/lgfx/Fonts -name '*.c' -o -name '*.cpp') $(M5GFX)/M5GFX.cpp
M5GFX_OBJ := $(patsubst $(M5GFX)/%,build/m5gfx/%.o,$(M5GFX_SRC))
build/m5gfx/%.o: $(M5GFX)/%
	@mkdir -p $(dir $@)
	$(CXX) -std=c++17 -O2 -w $(SDL_CFLAGS) -I$(M5GFX) -x c++ -c -o $@ $<
build/libm5gfx.a: $(M5GFX_OBJ)
	ar rcs $@ $^
LIBS := build/liblua.a build/libm5gfx.a

SRC := $(shell find $(SKETCH)/src -name '*.cpp') tools/desktop/main.cpp tools/desktop/hal_desktop.cpp tools/desktop/os_desktop.cpp
HDR := $(shell find $(SKETCH)/src -name '*.h')

desktop: build/notebook-desktop
build/notebook-desktop: $(SRC) $(HDR) $(LIBS)
	$(CXX) $(CXXFLAGS) -isystem $(M5GFX) $(SDL_CFLAGS) -I$(SKETCH)/src -o $@ $(SRC) $(LIBS) $(SDL_LIBS) -lz

# desktop scenarios (scripted replies, no network) and the layer check: after every change
test: desktop
	python3 tools/test/check_layers.py
	python3 tools/test/run.py

# the acceptance (G-11): every key of every page answers, every feature done with keys alone
accept: desktop
	python3 tools/test/run.py --accept

firmware:
	arduino-cli compile -b '$(FQBN)' $(FW_FLAGS) --build-path build/fw $(SKETCH)

flash: firmware
	arduino-cli upload -b '$(FQBN)' -p $(PORT) --input-dir build/fw $(SKETCH)

# A release (docs/RELEASE.md): built without the machine's paths in it, cut into one image for 0x0 and checked
# (gitleaks, $$PUBLISH_DENYLIST, $$HOME).  make release VERSION=v0.1.0
PREFIX_MAP := -fmacro-prefix-map=$(HOME)/=~/ -fmacro-prefix-map=$(CURDIR)/=./ -ffile-prefix-map=$(HOME)/=~/ -ffile-prefix-map=$(CURDIR)/=./
release:
	@test -n '$(VERSION)' || { echo 'make release VERSION=vX.Y.Z'; exit 1; }
	arduino-cli compile -b '$(FQBN)' $(FW_FLAGS) --build-path build/release/build \
		--build-property 'compiler.c.extra_flags=$(PREFIX_MAP)' \
		--build-property 'compiler.cpp.extra_flags=$(PREFIX_MAP)' $(SKETCH)
	tools/release_images.sh build/release/build 'build/release/$(VERSION)' '$(VERSION)'

# the M5Burner listing's cover (tools/m5burner.json is the listing)
m5burner-cover:
	python3 tools/cover/make_cover.py --photo assets/photo/device.png --m5burner

# the device's screen as a PNG: make shot OUT=x.png
shot:
	python3 tools/screenshot.py $(OUT) --scale 3 --port $(PORT)

# the device corpus (G-12): speech made with Qwen TTS, put on the card, run on the device, scored
corpus:
	python3 tools/corpus/corpus.py all --port $(PORT)

.PHONY: desktop test accept firmware flash shot corpus
