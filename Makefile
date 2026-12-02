# ddb_misc_randomspot -- build with: make && make install
CC      ?= clang
PREFIX  ?= /usr/local
# DeaDBeeF headers (deadbeef/deadbeef.h) from your source build
DDB_INC ?= $(PREFIX)/include
CFLAGS  ?= -O2 -march=x86-64-v3
CFLAGS  += -std=gnu11 -fPIC -Wall -Wextra -Wno-unused-parameter -I$(DDB_INC)
LDFLAGS += -shared

PLUGIN  = ddb_misc_randomspot.so
DESTDIR_PLUGIN ?= $(HOME)/.local/lib/deadbeef

all: $(PLUGIN)

$(PLUGIN): randomspot.c
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $<

install: $(PLUGIN)
	install -d $(DESTDIR_PLUGIN)
	install -m 644 $(PLUGIN) $(DESTDIR_PLUGIN)/

uninstall:
	rm -f $(DESTDIR_PLUGIN)/$(PLUGIN)

clean:
	rm -f $(PLUGIN)

.PHONY: all install uninstall clean
