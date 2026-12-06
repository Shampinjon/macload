# macload: сборка загрузчика (Windows .exe) и тестовых macOS-программ (Mach-O)

WINCC   ?= x86_64-w64-mingw32-gcc
WINFLAGS = -O2 -g -Wall -Wextra -std=gnu11 -Wno-unused-parameter
VERSION := $(shell cat VERSION)
# Сборка для разработки (GitHub Actions): BUILD_NUMBER и BUILD_COMMIT из окружения
BUILD_DEFS = $(if $(BUILD_NUMBER),-DMACLOAD_BUILD='"$(BUILD_NUMBER)"' -DMACLOAD_COMMIT='"$(BUILD_COMMIT)"')
WINLIBS  = -static -lwinhttp -lbcrypt -lws2_32 -lpsapi

MACCC    ?= clang
MACLD    ?= ld64.lld-18
MACFLAGS  = -target x86_64-apple-macos11 -O1 -g0 -ffreestanding -nostdlibinc -isystem sdk/include
MACLDFLAGS = -arch x86_64 -platform_version macos 11.0 11.0 -L build -lSystem

B = build
CSRC = src/main.c src/loader.c src/libsystem.c src/pthread.c src/libc_extra.c src/posixfs.c src/dyld.c \
       src/process.c src/vmem.c src/signals.c src/tty.c src/unix.c src/wchar.c src/regex.c \
       src/iconv.c src/sock.c src/atfuncs.c src/macfile.c src/getopt.c src/more.c src/memprof.c src/bzip2.c src/trace.c src/brew.c src/update.c src/mac_printf.c
SRC = $(CSRC) src/thunks.S
OBJCOPY ?= x86_64-w64-mingw32-objcopy
OBJS = $(patsubst src/%.c,$(B)/obj/%.o,$(CSRC)) $(B)/obj/thunks.o $(B)/obj/sudo_bin.o $(B)/obj/sysctl_bin.o $(B)/obj/sw_vers_bin.o $(B)/obj/sysutils_bin.o $(B)/obj/sdk_bin.o
TESTS = $(basename $(notdir $(wildcard tests/*.c)))

all: $(B)/vdk.exe tests

# Глобальные переменные наших файлов — в отдельных секциях .mldata/.mlbss:
# fork() копирует их в потомка (vmem.c). Адрес .exe фиксирован (без ASLR),
# иначе у потомка переменные оказались бы в другом месте.
$(B)/obj/%.o: src/%.c src/*.h VERSION | $(B)/obj
	$(WINCC) $(WINFLAGS) -DMACLOAD_VERSION='"$(VERSION)"' $(BUILD_DEFS) -c -o $@ $<
	$(OBJCOPY) --rename-section .data=.mldata --rename-section .bss=.mlbss,alloc $@
$(B)/obj/thunks.o: src/thunks.S | $(B)/obj
	$(WINCC) -c -o $@ $<
$(B)/obj:
	mkdir -p $@

# sudo песочницы — программа macOS, встроенная в macload.exe (ставится в /usr/bin/sudo)
$(B)/sudo.macho: tools/sudo.c $(wildcard sdk/include/*.h) $(B)/libSystem.tbd
	$(MACCC) $(MACFLAGS) -c tools/sudo.c -o $(B)/sudo.o
	$(MACLD) $(MACLDFLAGS) -o $@ $(B)/sudo.o
$(B)/sudo_bin.c: $(B)/sudo.macho tools/bin2c.sh
	tools/bin2c.sh $< sudo_macho > $@
$(B)/obj/sudo_bin.o: $(B)/sudo_bin.c | $(B)/obj
	$(WINCC) -c -o $@ $<

# sysctl песочницы — так же (ставится в /usr/sbin/sysctl)
$(B)/sysctl.macho: tools/sysctl.c $(wildcard sdk/include/*.h) $(B)/libSystem.tbd
	$(MACCC) $(MACFLAGS) -c tools/sysctl.c -o $(B)/sysctl.o
	$(MACLD) $(MACLDFLAGS) -o $@ $(B)/sysctl.o
$(B)/sysctl_bin.c: $(B)/sysctl.macho tools/bin2c.sh
	tools/bin2c.sh $< sysctl_macho > $@
$(B)/sw_vers.macho: tools/sw_vers.c $(wildcard sdk/include/*.h) $(B)/libSystem.tbd
	$(MACCC) $(MACFLAGS) -c tools/sw_vers.c -o $(B)/sw_vers.o
	$(MACLD) $(MACLDFLAGS) -o $@ $(B)/sw_vers.o
$(B)/sw_vers_bin.c: $(B)/sw_vers.macho tools/bin2c.sh
	tools/bin2c.sh $< sw_vers_macho > $@
$(B)/obj/sw_vers_bin.o: $(B)/sw_vers_bin.c | $(B)/obj
	$(WINCC) -c -o $@ $<
$(B)/sysutils.macho: tools/sysutils.c $(wildcard sdk/include/*.h) $(B)/libSystem.tbd
	$(MACCC) $(MACFLAGS) -c tools/sysutils.c -o $(B)/sysutils.o
	$(MACLD) $(MACLDFLAGS) -o $@ $(B)/sysutils.o
$(B)/sysutils_bin.c: $(B)/sysutils.macho tools/bin2c.sh
	tools/bin2c.sh $< sysutils_macho > $@
$(B)/obj/sysutils_bin.o: $(B)/sysutils_bin.c | $(B)/obj
	$(WINCC) -c -o $@ $<
# «SDK» для компилятора в песочнице: наши заголовки и libSystem.tbd
$(B)/sdk.blob: tools/mksdk.py $(B)/libSystem.tbd $(shell find sdk/include -type f)
	python3 tools/mksdk.py sdk/include $(B)/libSystem.tbd $@
$(B)/sdk_bin.c: $(B)/sdk.blob tools/bin2c.sh
	tools/bin2c.sh $< sdk_blob > $@
$(B)/obj/sdk_bin.o: $(B)/sdk_bin.c | $(B)/obj
	$(WINCC) -c -o $@ $<
$(B)/obj/sysctl_bin.o: $(B)/sysctl_bin.c | $(B)/obj
	$(WINCC) -c -o $@ $<

$(B)/vdk.exe: $(OBJS) | $(B)
	$(WINCC) -o $@ $(OBJS) $(WINLIBS) -Wl,--disable-dynamicbase,--disable-high-entropy-va

TBD_SRC = src/more.c src/libsystem.c src/pthread.c src/libc_extra.c src/posixfs.c src/dyld.c src/process.c \
          src/signals.c src/tty.c src/unix.c src/wchar.c src/regex.c src/iconv.c src/sock.c src/atfuncs.c src/getopt.c
$(B)/libSystem.tbd: $(TBD_SRC) tools/gen_tbd.sh | $(B)
	tools/gen_tbd.sh "$(TBD_SRC)" _swapon > $@

# Каждый тест — в двух форматах фиксапов: классический LC_DYLD_INFO и chained fixups
tests: $(foreach t,$(TESTS),$(B)/tests/$(t).macho $(B)/tests/$(t).chained.macho) dylib-tests

# --- Тест библиотек: программа в build/tests, библиотеки в build/tests/lib (rpath @executable_path/lib)
L = $(B)/tests/lib
DYLD_LD = $(MACLD) -arch x86_64 -platform_version macos 11.0 11.0 -L $(B) -lSystem
dylib-tests: $(B)/tests/dyltest.macho $(B)/tests/dyltest.chained.macho $(L)/plugin.dylib

$(L)/%.o: tests/dylib/%.c $(wildcard sdk/include/*.h) | $(L)
	$(MACCC) $(MACFLAGS) -c $< -o $@
$(L)/libbase.dylib: $(L)/libbase.o $(B)/libSystem.tbd
	$(DYLD_LD) -dylib -install_name @rpath/libbase.dylib -fixup_chains -o $@ $<
$(L)/libmid.dylib: $(L)/libmid.o $(L)/libbase.dylib tests/dylib/libghost.tbd
	$(DYLD_LD) -dylib -install_name @rpath/libmid.dylib -L $(L) -lbase -L tests/dylib -weak-lghost -o $@ $<
$(L)/libre.dylib: $(L)/libre.o $(L)/libbase.dylib
	$(DYLD_LD) -dylib -install_name @rpath/libre.dylib -fixup_chains -L $(L) -reexport-lbase -o $@ $<
$(L)/plugin.dylib: $(L)/plugin.o $(B)/libSystem.tbd
	$(DYLD_LD) -dylib -install_name @rpath/plugin.dylib -undefined dynamic_lookup -o $@ $<
$(B)/tests/dyltest.macho: $(L)/dyltest.o $(L)/libmid.dylib $(L)/libre.dylib
	$(DYLD_LD) -L $(L) -lmid -lre -rpath @executable_path/lib -export_dynamic -o $@ $<
$(B)/tests/dyltest.chained.macho: $(L)/dyltest.o $(L)/libmid.dylib $(L)/libre.dylib
	$(DYLD_LD) -L $(L) -lmid -lre -rpath @executable_path/lib -export_dynamic -fixup_chains -o $@ $<
$(L):
	mkdir -p $@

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

.PHONY: all tests dylib-tests check clean
.PRECIOUS: $(B)/tests/%.o
