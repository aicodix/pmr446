
# PMR446 scanner
# Copyright 2019 Ahmet Inan <inan@aicodix.de>

DSP ?= $(HOME)/dsp

CXXFLAGS = -ffreestanding -fvisibility=hidden --target=wasm32 -mbulk-memory
LDFLAGS = -nostdlib -Wl,--export-dynamic,--export=__wasm_call_ctors

CXXFLAGS += -std=c++17 -W -Wall -O3 -ffast-math -fno-exceptions -fno-rtti
CXXFLAGS += -I$(DSP)

pmr446.wasm: pmr446.cc pmr446.hh quirks.hh
	clang++ $(CXXFLAGS) $(LDFLAGS) -o pmr446.wasm pmr446.cc

.PHONY: check

check:
	node check_version.mjs
	node check_channels.mjs
