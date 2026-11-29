# Linux (aarch64) host tests for the parts of the loader that do not need iOS.
# Run on an arm64 Linux machine (or GitHub's ubuntu-24.04-arm runner):
#   make -C tests
# The test library is our own tiny testlib.c, built as an Android-style .so;
# no game code is involved.
CC = clang
SRC = ../src
B = build
CFLAGS = -O1 -g -Wall -Wextra -Wno-unused-parameter
LIBF = --target=aarch64-linux-android29 -fPIC -O2 -fstack-protector-all -nostdlib -shared \
       -fuse-ld=lld -Wl,-z,relro -Wl,-z,now -Wl,--allow-shlib-undefined -Wl,-z,undefs -Wl,-z,max-page-size=16384

LIBS = $(B)/testlib.so $(B)/testlib_aps2.so $(B)/testlib_relr.so $(B)/testlib_mixed.so

all: run

$(B):
	mkdir -p $(B)

$(B)/testlib.so: testlib.c | $(B)
	clang $(LIBF) -o $@ $<
$(B)/testlib_aps2.so: testlib.c | $(B)
	clang $(LIBF) -Wl,--pack-dyn-relocs=android -o $@ $<
$(B)/testlib_relr.so: testlib.c | $(B)
	clang $(LIBF) -Wl,-z,pack-relative-relocs -o $@ $<
# 4 KB-aligned segments in a tiny file: code and data share one 16 KB page
$(B)/testlib_mixed.so: testlib.c | $(B)
	clang $(LIBF) -Wl,-z,max-page-size=4096 -Wl,-z,separate-loadable-segments -o $@ $< 2>/dev/null || \
	clang $(LIBF) -Wl,-z,max-page-size=4096 -o $@ $<

$(B)/test_abi: test_abi.c tramp_stubs.c $(SRC)/aa_format.c $(SRC)/abi_tramp.S | $(B)
	$(CC) $(CFLAGS) -o $@ $^ -lm

$(B)/test_elf: test_elf.c tramp_stubs.c $(SRC)/so_util.c $(SRC)/log.c $(SRC)/aa_format.c $(SRC)/abi_tramp.S | $(B)
	$(CC) $(CFLAGS) -o $@ $^

$(B)/test_jni: test_jni.c tramp_stubs.c $(SRC)/jni_fake.c $(SRC)/log.c $(SRC)/aa_format.c $(SRC)/abi_tramp.S | $(B)
	$(CC) $(CFLAGS) -I$(SRC) -o $@ $^

$(B)/test_sles: test_sles.c $(SRC)/opensles.c $(SRC)/log.c | $(B)
	$(CC) $(CFLAGS) -o $@ $^ -lm -lpthread

$(B)/test_apk: test_apk.c $(SRC)/apk_extract.c $(SRC)/log.c ../third_party/miniz/miniz.c | $(B)
	$(CC) -O1 -g -w -o $@ $^

$(B)/test_bionic: test_bionic.c $(SRC)/bionic_compat.c | $(B)
	$(CC) $(CFLAGS) -o $@ $^

run: $(B)/test_abi $(B)/test_elf $(B)/test_bionic $(B)/test_jni $(B)/test_sles $(B)/test_apk $(LIBS)
	./$(B)/test_abi
	cd $(B) && ./test_elf testlib.so testlib_aps2.so testlib_relr.so testlib_mixed.so
	./$(B)/test_bionic
	cd $(B) && ./test_jni
	cd $(B) && ./test_sles
	cd $(B) && ./test_apk

clean:
	rm -rf $(B)

.PHONY: all run clean
