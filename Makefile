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

build build/wl:
	mkdir -p $@

# ---- Wayland 版。ウィンドウマネージャのソースは X 版と同じものを使い、Xlib の代わりに wayland/xlib.c をリンクする
WL_WM = client config desktop drag draw ewmh frame icons keys main menu power session volume
WL_OBJ = $(WL_WM:%=build/wl/%.o) $(patsubst wayland/%.c,build/wl/wl-%.o,$(wildcard wayland/*.c))
WL_PKGS = wlroots-0.19 wayland-server xkbcommon libinput pixman-1 libdrm xcb xcb-ewmh xcb-icccm
WL_XML = $(shell pkg-config --variable=pkgdatadir wayland-protocols)
WL_PROTO = $(addprefix build/wl/,xdg-shell-protocol.h cursor-shape-v1-protocol.h content-type-v1-protocol.h \
	ext-image-copy-capture-v1-protocol.h wlr-layer-shell-unstable-v1-protocol.h \
	wlr-output-power-management-unstable-v1-protocol.h)
# Xlib と同じ名前の関数を、後から読み込まれる本物の libX11 に使わせない
WL_CPPFLAGS = -Ibuild -Ibuild/wl $(shell pkg-config --cflags $(WL_PKGS) $(PKGS)) -DWLR_USE_UNSTABLE -DSXW_WAYLAND -fvisibility=hidden

wayland: build/s-x-window build/s-x-window-wayland

build/s-x-window-wayland: $(WL_OBJ)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $^ $(shell pkg-config --libs $(WL_PKGS)) -lm

build/wl/%.o: src/%.c src/sxw.h | build/wl
	$(CC) $(CPPFLAGS) $(WL_CPPFLAGS) $(CFLAGS) -c -o $@ $<

build/wl/wl-%.o: wayland/%.c wayland/wl.h src/sxw.h $(WL_PROTO) | build/wl
	$(CC) $(CPPFLAGS) $(WL_CPPFLAGS) $(CFLAGS) -c -o $@ $<

build/wl/draw.o: build/font12.inc

build/wl/%-protocol.h: wayland/protocol/%.xml | build/wl
	wayland-scanner server-header $< $@

build/wl/xdg-shell-protocol.h: | build/wl
	wayland-scanner server-header $(WL_XML)/stable/xdg-shell/xdg-shell.xml $@
build/wl/cursor-shape-v1-protocol.h: | build/wl
	wayland-scanner server-header $(WL_XML)/staging/cursor-shape/cursor-shape-v1.xml $@
build/wl/content-type-v1-protocol.h: | build/wl
	wayland-scanner server-header $(WL_XML)/staging/content-type/content-type-v1.xml $@
build/wl/ext-image-copy-capture-v1-protocol.h: | build/wl
	wayland-scanner server-header $(WL_XML)/staging/ext-image-copy-capture/ext-image-copy-capture-v1.xml $@

# 試験で使う、操作を送るプログラム
build/wl-input: tests/wl-input.c wayland/protocol/virtual-keyboard-unstable-v1.xml wayland/protocol/wlr-virtual-pointer-unstable-v1.xml | build/wl
	for p in virtual-keyboard wlr-virtual-pointer; do \
		wayland-scanner client-header wayland/protocol/$$p-unstable-v1.xml build/wl/$$p-unstable-v1-client.h && \
		wayland-scanner private-code wayland/protocol/$$p-unstable-v1.xml build/wl/$$p-unstable-v1.c || exit 1; done
	$(CC) $(CFLAGS) -Ibuild/wl $(LDFLAGS) -o $@ $< build/wl/virtual-keyboard-unstable-v1.c build/wl/wlr-virtual-pointer-unstable-v1.c \
		$(shell pkg-config --cflags --libs wayland-client xkbcommon)

check-wayland: wayland build/wl-input
	python3 tests/wayland.py build/s-x-window-wayland build/wl-input

install-wayland: install build/s-x-window-wayland
	install -D -m755 build/s-x-window-wayland $(DESTDIR)$(PREFIX)/bin/s-x-window-wayland
	install -D -m644 data/s-x-window-wayland.desktop $(DESTDIR)$(PREFIX)/share/wayland-sessions/s-x-window-wayland.desktop

check: build/s-x-window
	python3 tests/run.py build/s-x-window

install: build/s-x-window
	install -D -m755 build/s-x-window $(DESTDIR)$(PREFIX)/bin/s-x-window
	install -D -m644 data/s-x-window.desktop $(DESTDIR)$(PREFIX)/share/xsessions/s-x-window.desktop
	install -D -m644 docs/s-x-window.1 $(DESTDIR)$(PREFIX)/share/man/man1/s-x-window.1
	install -D -m644 docs/s-x-window.ja.1 $(DESTDIR)$(PREFIX)/share/man/ja/man1/s-x-window.1

clean:
	rm -rf build

.PHONY: check install clean wayland check-wayland install-wayland
