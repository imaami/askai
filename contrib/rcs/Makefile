.RECIPEPREFIX := >
CC ?= cc
CFLAGS ?= -O2 -g
PKG_CONFIG ?= pkg-config
CSTD ?= -std=gnu17

.PHONY: all check clean
all: build/stitch build/overlap

build:
>mkdir -p $@

build/overlap: CPPFLAGS += $(shell $(PKG_CONFIG) --cflags sqlite3)
build/overlap: LDLIBS += $(shell $(PKG_CONFIG) --libs sqlite3)

build/%: %.c common.c common.h | build
>$(CC) $(CPPFLAGS) $(CSTD) $(CFLAGS) -Wall -Wextra $(LDFLAGS) -o $@ $< common.c $(LDLIBS)

check: all
>./test.sh

clean:
>$(RM) -r build
