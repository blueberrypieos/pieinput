# SPDX-License-Identifier: BSD-2-Clause
# Copyright (c) 2026 The Blueberry Pie OS Authors
#
# make [PIETOOLCHAIN=DIR] [PIE_SDK=DIR] [KERNEL_DEV=DIR] [O=DIR]
# make check DTB=FILE [HOST_CC=cc]

PIETOOLCHAIN ?= /usr/lib/pietoolchain
PIE_SDK ?= $(PIETOOLCHAIN)/toolchain/sdk/MacOSX.platform/Developer/SDKs/MacOSX.sdk
KERNEL_DEV ?= /var/lib/pietoolchain/cross-root
O ?= out
override O := $(abspath $(O))
override PIE_SDK := $(abspath $(PIE_SDK))
override KERNEL_DEV := $(abspath $(KERNEL_DEV))

PIE_CC ?= $(PIETOOLCHAIN)/toolchain/bin/cc
HOST_CC ?= cc
TARGET := -arch arm64 -mcpu=generic -mmacosx-version-min=26.5
CFLAGS ?= $(TARGET) -Os -g
LDFLAGS ?= $(TARGET)
SDKDIR := $(O)/sdk
TOOL_FLAGS = $(CFLAGS) -isysroot $(SDKDIR) -std=gnu11 -Wall -Wextra -Werror
TOOLS := gamepadtest joycal
HEADERS := $(wildcard core/*.h) tools/common.h
KEXT_SOURCES := PieInput.cpp PieInputTree.cpp PieInputSARADC.cpp PieInputGPADC.cpp PieInputUART.cpp PieInputMCU.cpp PieInputLights.cpp
KEXT_WARNINGS := -Wall -Wextra -Werror -Wno-inconsistent-missing-override -Wno-unused-parameter

all: tools kext

tools: $(addprefix $(O)/tools/,$(TOOLS))

$(SDKDIR)/.stamp:
	rm -rf $(SDKDIR)
	mkdir -p $(SDKDIR)
	cp -a $(PIE_SDK)/. $(SDKDIR)/
	set -e; for d in System usr/include usr/lib; do \
		[ -d $(KERNEL_DEV)/$$d ] || continue; \
		mkdir -p $(SDKDIR)/$$d; \
		cp -a --remove-destination $(KERNEL_DEV)/$$d/. $(SDKDIR)/$$d/; \
	done
	touch $@

$(O)/tools/%.o: tools/%.c $(HEADERS) | $(SDKDIR)/.stamp
	@mkdir -p $(@D)
	PIE_SDKROOT=$(SDKDIR) $(PIE_CC) $(TOOL_FLAGS) -MMD -MP -c $< -o $@

$(addprefix $(O)/tools/,$(TOOLS)): $(O)/tools/%: $(O)/tools/%.o $(O)/tools/common.o
	PIE_SDKROOT=$(SDKDIR) $(PIE_CC) $(LDFLAGS) -isysroot $(SDKDIR) $^ -o $@

kext: | $(SDKDIR)/.stamp
	$(MAKE) -C kext -f $(PIETOOLCHAIN)/toolchain/kernel/kext.mk KEXT=pieinput \
		KEXT_SOURCES='$(KEXT_SOURCES)' KEXT_START=pieinput_start KEXT_STOP=pieinput_stop \
		KEXT_SOCS='bcm2711 bcm2712 rk3566 h700' KEXT_OBJ=$(O)/kext KEXT_SDK=$(SDKDIR) \
		KEXT_SYSTEM_DIR=$(KERNEL_DEV)/usr/lib/blueberry-pie-os/kernel \
		KEXT_LDFLAGS='-Wl,-oso_prefix,$(CURDIR)/' KEXT_CXXFLAGS='$(KEXT_WARNINGS)' all

install: all
	install -d $(DESTDIR)/usr/bin $(DESTDIR)/usr/share/man/man1 \
		$(DESTDIR)/usr/share/doc/pieinput $(DESTDIR)/usr/share/pieinput/boards \
		$(DESTDIR)/Library/Extensions $(DESTDIR)/Library/LaunchDaemons
	install -m 755 $(addprefix $(O)/tools/,$(TOOLS)) $(DESTDIR)/usr/bin/
	install -m 644 $(addsuffix .1,$(addprefix tools/,$(TOOLS))) $(DESTDIR)/usr/share/man/man1/
	install -m 644 README.md LICENSE $(DESTDIR)/usr/share/doc/pieinput/
	install -m 644 boards/*.conf $(DESTDIR)/usr/share/pieinput/boards/
	install -m 644 launchd/*.plist $(DESTDIR)/Library/LaunchDaemons/
	rm -rf $(DESTDIR)/Library/Extensions/pieinput.kext
	cp -R $(O)/kext/pieinput.kext $(DESTDIR)/Library/Extensions/

$(O)/tests/check: tests/check.c tests/fdt_reader.c tests/fdt_reader.h $(HEADERS) $(wildcard boards/*.conf)
	@mkdir -p $(@D)
	$(HOST_CC) -std=c11 -O2 -Wall -Wextra -Werror -pedantic -DSOURCE_DIR='"$(CURDIR)"' \
		tests/check.c tests/fdt_reader.c -o $@

$(O)/tests/joycal-startup: tests/joycal_startup.c tools/joycal.c $(HEADERS)
	@mkdir -p $(@D)
	$(HOST_CC) -std=c11 -O2 -Wall -Wextra -Werror -pedantic tests/joycal_startup.c -o $@

check: $(O)/tests/check $(O)/tests/joycal-startup
	@test -n "$(DTB)" || { echo 'usage: make check DTB=FILE'; exit 30; }
	$(O)/tests/check "$(DTB)"
	$(O)/tests/joycal-startup

clean:
	rm -rf $(O)

-include $(wildcard $(O)/tools/*.d)

.PHONY: all tools kext install check clean
