# macload: сборка загрузчика (Windows .exe) и тестовых macOS-программ (Mach-O)

WINCC   ?= x86_64-w64-mingw32-gcc
WINFLAGS = -O2 -g -Wall -Wextra -std=gnu11 -Wno-unused-parameter
VERSION := $(shell cat VERSION)
WINLIBS  = -static -lwinhttp -lbcrypt

MACCC    ?= clang
MACLD    ?= ld64.lld-18
MACFLAGS  = -target x86_64-apple-macos11 -O1 -g0 -ffreestanding -nostdlibinc -isystem sdk/include
MACLDFLAGS = -arch x86_64 -platform_version macos 11.0 11.0 -L build -lSystem

B = build
SRC = src/main.c src/loader.c src/libsystem.c src/pthread.c src/libc_extra.c src/posixfs.c src/update.c src/mac_printf.c src/thunks.S
TESTS = $(basename $(notdir $(wildcard tests/*.c)))

all: $(B)/macload.exe tests

$(B)/macload.exe: $(SRC) src/*.h VERSION | $(B)
	$(WINCC) $(WINFLAGS) -DMACLOAD_VERSION='"$(VERSION)"' -o $@ $(SRC) $(WINLIBS)

$(B)/libSystem.tbd: src/libsystem.c src/pthread.c src/libc_extra.c src/posixfs.c tools/gen_tbd.sh | $(B)
	tools/gen_tbd.sh "src/libsystem.c src/pthread.c src/libc_extra.c src/posixfs.c" _fork > $@

# Каждый тест — в двух форматах фиксапов: классический LC_DYLD_INFO и chained fixups
tests: $(foreach t,$(TESTS),$(B)/tests/$(t).macho $(B)/tests/$(t).chained.macho)

$(B)/tests/%.o: tests/%.c $(wildcard sdk/include/*.h) | $(B)/tests
	$(MACCC) $(MACFLAGS) -c $< -o $@

$(B)/tests/%.macho: $(B)/tests/%.o $(B)/libSystem.tbd
	$(MACLD) $(MACLDFLAGS) -o $@ $<

$(B)/tests/%.chained.macho: $(B)/tests/%.o $(B)/libSystem.tbd
	$(MACLD) $(MACLDFLAGS) -fixup_chains -o $@ $<

check: all
	tests/run.sh

$(B) $(B)/tests:
	mkdir -p $@

clean:
	rm -rf $(B)

.PHONY: all tests check clean
.PRECIOUS: $(B)/tests/%.o
