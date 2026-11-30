.RECIPEPREFIX := >
CC ?= cc
CFLAGS ?= -O2 -g
PKG_CONFIG ?= pkg-config
CSTD ?= -std=gnu17

.PHONY: all check clean
all: build/stitch build/overlap

build:
>mkdir -p $@

build/stitch: stitch.c | build
>$(CC) $(CPPFLAGS) $(CSTD) $(CFLAGS) -Wall -Wextra $(LDFLAGS) -o $@ $< $(LDLIBS)

build/overlap: overlap.c | build
>$(CC) $(CPPFLAGS) $(shell $(PKG_CONFIG) --cflags sqlite3) $(CSTD) $(CFLAGS) -Wall -Wextra $(LDFLAGS) -o $@ $< $(shell $(PKG_CONFIG) --libs sqlite3) $(LDLIBS)

check: all
>./test.sh

clean:
>$(RM) -r build
