CC      ?= cc
PREFIX  ?= /usr/local
CFLAGS  += -std=c99 -Wall -Wextra -Wno-missing-field-initializers -Os

# Раздельные вызовы важны: если отсутствует один .pc-файл, остальные флаги
# всё равно будут получены корректно.
INCS    = $(shell pkg-config --cflags x11 2>/dev/null) \
          $(shell pkg-config --cflags xft 2>/dev/null) \
          $(shell pkg-config --cflags xinerama 2>/dev/null)
LIBS    = $(shell pkg-config --libs x11 2>/dev/null || echo -lX11) \
          $(shell pkg-config --libs xft 2>/dev/null || echo -lXft) \
          $(shell pkg-config --libs xinerama 2>/dev/null || echo -lXinerama) \
          $(shell pkg-config --libs fontconfig 2>/dev/null || echo -lfontconfig)

kwm: kwm.c config.h
	$(CC) $(CFLAGS) $(INCS) -o $@ kwm.c $(LDFLAGS) $(LIBS)

install: kwm
	install -Dm755 kwm $(DESTDIR)$(PREFIX)/bin/kwm

clean:
	rm -f kwm

.PHONY: install clean
