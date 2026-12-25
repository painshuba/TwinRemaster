# Tests and command-line tools for a PC (Linux). The app itself is built from android/ (see README.md).
CC = cc
CFLAGS = -O2 -g -std=gnu11 -w
CORE = $(wildcard aot/*.c) runtime/interp.c runtime/cpu.c
ALL = $(wildcard aot/*.c runtime/*.c)
GL = -l:libEGL.so.1 -l:libGLESv2.so.2
HDR = $(wildcard aot/*.h runtime/*.h tests/*.h)
CASES ?= 300000

tools: build/compile build/headless
build/compile: tools/compile.c $(ALL) $(HDR) | build
	$(CC) $(CFLAGS) -o $@ tools/compile.c $(ALL) -lpthread -lm -lz $(GL)
build/headless: tools/headless.c tests/a64sim.c $(ALL) $(HDR) | build
	$(CC) $(CFLAGS) -o $@ tools/headless.c tests/a64sim.c $(ALL) -lpthread -lm -lz $(GL)
build/difftest build/test_overlay: build/%: tests/%.c tests/a64sim.c $(CORE) $(HDR) | build
	$(CC) $(CFLAGS) -o $@ $< tests/a64sim.c $(CORE)
build/test_save: tests/test_save.c $(ALL) $(HDR) | build
	$(CC) $(CFLAGS) -o $@ $< $(ALL) -lpthread -lm -lz $(GL)
build/test_hd build/test_scene: build/%: tests/%.c $(ALL) $(HDR) | build
	$(CC) $(CFLAGS) -o $@ $< $(ALL) -lpthread -lm -lz $(GL)
build/fuzz: tests/fuzz_rom.c tests/a64sim.c $(CORE) $(HDR) | build
	$(CC) $(CFLAGS) -O1 -fsanitize=address,undefined -fno-sanitize=shift -o $@ $< tests/a64sim.c $(CORE)
build/rom/test.nds: tests/rom/build.py $(wildcard tests/rom/*) | build
	python3 tests/rom/build.py build/rom
build:
	mkdir -p build

# clang, lld and llvm (for the test ROM and the encoding check), python3 with Pillow
test: tools build/difftest build/test_overlay build/test_save build/test_hd build/test_scene build/fuzz build/rom/test.nds
	build/difftest $(CASES) 1
	build/difftest 20000 2 build/code.bin && python3 tests/check_encoding.py build/code.bin
	build/test_overlay build/rom/arm9.bin
	build/test_save 2>/dev/null
	build/test_hd
	build/test_hd chip
	build/test_scene
	ASAN_OPTIONS=detect_leaks=0 build/fuzz build/rom/test.nds 200 2>/dev/null
	python3 tests/test_machine.py
clean:
	rm -rf build
.PHONY: tools test clean
