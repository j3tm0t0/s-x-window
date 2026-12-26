PREFIX ?= /usr/local
CFLAGS ?= -O2 -g
PKGS = x11 xext xrandr xres
CPPFLAGS += -Ibuild $(shell pkg-config --cflags $(PKGS))
override CFLAGS += -std=gnu11 -Wall -Wextra
LDLIBS += $(shell pkg-config --libs $(PKGS)) -lm
OBJ = $(patsubst src/%.c,build/%.o,$(wildcard src/*.c))

build/s-x-window: $(OBJ)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $^ $(LDLIBS)

build/%.o: src/%.c src/sxw.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c -o $@ $<

build/draw.o: build/font12.inc

build/font12.inc: fonts/mkfont.py $(wildcard fonts/*.bdf) fonts/symbols.txt | build
	python3 fonts/mkfont.py fonts > $@.tmp && mv $@.tmp $@

build:
	mkdir -p $@

check: build/s-x-window
	python3 tests/run.py build/s-x-window

install: build/s-x-window
	install -D -m755 build/s-x-window $(DESTDIR)$(PREFIX)/bin/s-x-window
	install -D -m644 data/s-x-window.desktop $(DESTDIR)$(PREFIX)/share/xsessions/s-x-window.desktop
	install -D -m644 docs/s-x-window.1 $(DESTDIR)$(PREFIX)/share/man/man1/s-x-window.1
	install -D -m644 docs/s-x-window.ja.1 $(DESTDIR)$(PREFIX)/share/man/ja/man1/s-x-window.1

clean:
	rm -rf build

.PHONY: check install clean
