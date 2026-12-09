# SPDX-License-Identifier: MIT
# mount(8)'s helper for the Diptyx's card (the Python tool needs no building).
CFLAGS ?= -O2 -g
CFLAGS += -Wall -Wextra

all: mount.diptyx

mount.diptyx: mount.diptyx.c
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $< $(LDLIBS)

clean:
	rm -f mount.diptyx

.PHONY: all clean
