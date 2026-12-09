# SPDX-License-Identifier: MIT
# mount(8)'s helper for the Diptyx's card, and the program that mounts it when a Diptyx is
# plugged in (the Python tool needs no building).
CFLAGS ?= -O2 -g
CFLAGS += -Wall -Wextra
PKG_CONFIG ?= pkg-config
# Where diptyx-automount finds mount.diptyx
MOUNT_HELPER ?= /usr/sbin/mount.diptyx

all: mount.diptyx diptyx-automount

mount.diptyx: mount.diptyx.c
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $< $(LDLIBS)

diptyx-automount: diptyx-automount.c
	$(CC) $(CPPFLAGS) -DMOUNT_HELPER='"$(MOUNT_HELPER)"' $(shell $(PKG_CONFIG) --cflags libsystemd) \
		$(CFLAGS) $(LDFLAGS) -o $@ $< $(LDLIBS) $(shell $(PKG_CONFIG) --libs libsystemd)

clean:
	rm -f mount.diptyx diptyx-automount

.PHONY: all clean
