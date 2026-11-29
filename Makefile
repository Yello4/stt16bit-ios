# STT16 iOS loader -- builds an unsigned (or ad-hoc signed) STT16.ipa
#
#   make            -> build/STT16.ipa
#   make check      -> syntax-check every source against the iOS SDK
#   make test       -> Linux/arm64 host unit tests (tests/Makefile)
#
# On macOS this uses `xcrun -sdk iphoneos clang`. Elsewhere set SDK and CC:
#   make SDK=/path/to/iPhoneOS16.5.sdk CC=clang LD_FLAGS_EXTRA=-fuse-ld=lld
# Signing (optional): if `ldid` is installed it adds get-task-allow
# (Resources/entitlements.plist); on macOS without ldid, `codesign -s -` is
# used. SideStore re-signs the app on install either way.

APP      := STT16
VERSION  ?= 0.1.0
BUILD_NO ?= $(shell git rev-list --count HEAD 2>/dev/null || echo 1)
MIN_IOS  := 15.0

UNAME := $(shell uname -s)
ifeq ($(UNAME),Darwin)
  SDK ?= $(shell xcrun -sdk iphoneos --show-sdk-path)
  CC  ?= xcrun -sdk iphoneos clang
  ifeq ($(origin CC),default)
    CC := xcrun -sdk iphoneos clang
  endif
else
  SDK ?= $(firstword $(wildcard toolchain/*.sdk ../toolchain/sdks/iPhoneOS*.sdk))
  ifeq ($(origin CC),default)
    CC := clang
  endif
  LD_FLAGS_EXTRA ?= -fuse-ld=lld
endif

TARGET   := -target arm64-apple-ios$(MIN_IOS)
COMMON   := $(TARGET) -isysroot $(SDK) -O2 -g -Wall -Wextra -Wno-unused-parameter \
            -DGLES_SILENCE_DEPRECATION -fno-strict-aliasing
CFLAGS   := $(COMMON) -std=gnu11
OBJCFLAGS:= $(COMMON) -fobjc-arc -fmodules -Wno-deprecated-declarations
LDFLAGS  := $(TARGET) -isysroot $(SDK) $(LD_FLAGS_EXTRA) \
            -framework UIKit -framework Foundation -framework QuartzCore -framework OpenGLES \
            -framework AudioToolbox -framework AVFoundation -framework GameController \
            -framework UniformTypeIdentifiers -framework CoreFoundation -framework Security -lz

B        := build
OBJDIR   := $(B)/obj
APPDIR   := $(B)/Payload/$(APP).app

C_SRC    := $(wildcard src/*.c)
M_SRC    := $(wildcard src/*.m)
S_SRC    := $(wildcard src/*.S)
OBJS     := $(C_SRC:src/%.c=$(OBJDIR)/%.o) $(M_SRC:src/%.m=$(OBJDIR)/%.o) \
            $(S_SRC:src/%.S=$(OBJDIR)/%.S.o) $(OBJDIR)/miniz.o

all: $(B)/$(APP).ipa

$(OBJDIR):
	@mkdir -p $@

$(OBJDIR)/%.o: src/%.c | $(OBJDIR)
	$(CC) $(CFLAGS) -c $< -o $@
$(OBJDIR)/%.o: src/%.m | $(OBJDIR)
	$(CC) $(OBJCFLAGS) -c $< -o $@
$(OBJDIR)/%.S.o: src/%.S | $(OBJDIR)
	$(CC) $(TARGET) -isysroot $(SDK) -c $< -o $@
$(OBJDIR)/miniz.o: third_party/miniz/miniz.c | $(OBJDIR)
	$(CC) $(TARGET) -isysroot $(SDK) -O2 -w -c $< -o $@

$(APPDIR)/$(APP): $(OBJS)
	@mkdir -p $(APPDIR)
	$(CC) $(LDFLAGS) -o $@ $(OBJS)

$(APPDIR)/Info.plist: Resources/Info.plist
	@mkdir -p $(APPDIR)
	sed -e 's/@VERSION@/$(VERSION)/' -e 's/@BUILD@/$(BUILD_NO)/' $< > $@
	printf 'APPL????' > $(APPDIR)/PkgInfo

sign: $(APPDIR)/$(APP) $(APPDIR)/Info.plist
	@if command -v ldid >/dev/null 2>&1; then \
	  echo "signing with ldid (get-task-allow)"; ldid -SResources/entitlements.plist $(APPDIR)/$(APP); \
	elif [ "$(UNAME)" = "Darwin" ] && command -v codesign >/dev/null 2>&1; then \
	  echo "ad-hoc signing with codesign (get-task-allow)"; \
	  codesign -f -s - --entitlements Resources/entitlements.plist $(APPDIR); \
	else \
	  echo "no ldid/codesign: leaving the app unsigned (SideStore signs it on install)"; \
	fi

$(B)/$(APP).ipa: sign
	cd $(B) && rm -f $(APP).ipa && zip -qry $(APP).ipa Payload
	@echo "built $(B)/$(APP).ipa"

check:
	@for f in $(C_SRC); do echo "check $$f"; $(CC) $(CFLAGS) -fsyntax-only $$f || exit 1; done
	@for f in $(M_SRC); do echo "check $$f"; $(CC) $(OBJCFLAGS) -fsyntax-only $$f || exit 1; done
	@for f in $(S_SRC); do echo "assemble $$f"; $(CC) $(TARGET) -isysroot $(SDK) -c $$f -o /dev/null || exit 1; done

test:
	$(MAKE) -C tests

clean:
	rm -rf $(B)
	$(MAKE) -C tests clean

.PHONY: all sign check test clean
