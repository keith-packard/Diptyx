# SPDX-License-Identifier: MIT
#
# Copyright © 2026 Keith Packard
#
# Permission is hereby granted, free of charge, to any person obtaining a copy of this
# software and associated documentation files (the "Software"), to deal in the Software
# without restriction, including without limitation the rights to use, copy, modify, merge,
# publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons
# to whom the Software is furnished to do so, subject to the following conditions:
#
# The above copyright notice and this permission notice shall be included in all copies or
# substantial portions of the Software.
#
# THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
# INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR
# PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE
# FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
# OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
# DEALINGS IN THE SOFTWARE.

# mount(8)'s helper for the Diptyx's card, and the program that mounts it when a Diptyx is
# plugged in (the Python tool needs no building).
CFLAGS ?= -O2 -g
CFLAGS += -Wall -Wextra
PKG_CONFIG ?= pkg-config
# Where duodecimo-automount finds mount.duodecimo
MOUNT_HELPER ?= /usr/sbin/mount.duodecimo

all: mount.duodecimo duodecimo-automount

mount.duodecimo: mount.duodecimo.c
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $< $(LDLIBS)

duodecimo-automount: duodecimo-automount.c
	$(CC) $(CPPFLAGS) -DMOUNT_HELPER='"$(MOUNT_HELPER)"' $(shell $(PKG_CONFIG) --cflags libsystemd) \
		$(CFLAGS) $(LDFLAGS) -o $@ $< $(LDLIBS) $(shell $(PKG_CONFIG) --libs libsystemd)

clean:
	rm -f mount.duodecimo duodecimo-automount

.PHONY: all clean
