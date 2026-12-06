# Makefile for wpe-browser
#
# Usage:
#   make              build wpe-browser (Release)
#   make debug        build with DEBUG=1, -O0 -g
#   make install      install to $(PREFIX)/bin
#   make uninstall    remove installed binary
#   make enable       install systemd unit and enable autostart
#   make disable      disable autostart and remove unit
#   make clean        remove build artifacts
#   make distclean    clean + remove backups
#   make help         show this help

# Configuration
TARGET      := wpe-browser
SRC         := main.c
PREFIX      ?= /usr/local
BINDIR      := $(PREFIX)/bin
INSTALL_DIR := $(DESTDIR)$(BINDIR)

# systemd
SYSTEMD_DIR := /etc/systemd/system
UNIT_NAME   := wpe-browser.service
UNIT_SRC    := $(UNIT_NAME)
UNIT_DST    := $(SYSTEMD_DIR)/$(UNIT_NAME)

# Version (from VERSION file if present, else "dev")
VERSION := $(shell [ -f VERSION ] && head -n1 VERSION | tr -d '[:space:]' || echo dev)

# Compiler and flags
CC          ?= gcc
PKG_CONFIG  ?= pkg-config
PKGS        := wpe-webkit-2.0 wpe-platform-2.0

# Base flags
CFLAGS_BASE := -std=gnu11 -pthread -pipe \
               -DNDEBUG -D_FORTIFY_SOURCE=2 \
               -fstack-protector-strong -fstack-clash-protection

# Release flags (default)
CFLAGS_REL  := -O3 -static-libgcc \
               -ffast-math -fno-math-errno -fno-trapping-math \
               -fomit-frame-pointer -fno-semantic-interposition \
               -fno-plt -fvisibility=hidden

# Debug flags
CFLAGS_DBG  := -O0 -g -DDEBUG=1 -fno-omit-frame-pointer

# Warnings (same as CI, but without -Werror to avoid blocking builds)
WARNINGS    := -Wall -Wextra -Wshadow -Wconversion -Wsign-conversion \
               -Wcast-qual -Wcast-align -Wstrict-prototypes -Wmissing-prototypes \
               -Wmissing-declarations -Wold-style-definition -Wredundant-decls \
               -Wnested-externs -Wwrite-strings -Wundef -Wformat=2 -Wformat-security \
               -Wnull-dereference -Wdouble-promotion -Wpointer-arith \
               -Wbad-function-cast -Wstrict-aliasing=2 -Wswitch-enum -Wswitch-default \
               -Wunused -Wunused-result -Wvla \
               -Wstack-usage=65536 -Wframe-larger-than=65536

# pkg-config flags
PKG_CFLAGS  := $(shell $(PKG_CONFIG) --cflags $(PKGS) 2>/dev/null)
PKG_LIBS    := $(shell $(PKG_CONFIG) --libs   $(PKGS) 2>/dev/null)

# Final flags (Release by default)
CFLAGS      ?= $(CFLAGS_BASE) $(CFLAGS_REL) $(WARNINGS)
CPPFLAGS    += $(PKG_CFLAGS)
LDLIBS      += $(PKG_LIBS)

# Targets
.PHONY: all debug check-deps install uninstall enable disable clean distclean help

all: check-deps $(TARGET)

check-deps:
	@command -v $(CC) >/dev/null 2>&1 || { echo "error: $(CC) not found"; exit 1; }
	@command -v $(PKG_CONFIG) >/dev/null 2>&1 || { echo "error: $(PKG_CONFIG) not found"; exit 1; }
	@for pkg in $(PKGS); do \
		$(PKG_CONFIG) --exists $$pkg || { echo "error: missing pkg-config module '$$pkg'"; exit 1; }; \
	done

$(TARGET): $(SRC)
	@echo "  CC      $@ (Release $(VERSION))"
	@$(CC) $(CFLAGS) $(CPPFLAGS) -o $@ $< $(LDLIBS)
	@echo "  DONE    $@"

debug:
	@echo "  CC      $(TARGET) (Debug)"
	@$(CC) $(CFLAGS_BASE) $(CFLAGS_DBG) $(WARNINGS) $(CPPFLAGS) \
		-o $(TARGET) $(SRC) $(LDLIBS)
	@echo "  DONE    $(TARGET) (DEBUG=1)"

install: $(TARGET)
	@echo "  INSTALL $(INSTALL_DIR)/$(TARGET)"
	@install -d -m 755 "$(INSTALL_DIR)"
	@install -m 755 "$(TARGET)" "$(INSTALL_DIR)/$(TARGET)"
	@echo "  DONE    installed to $(INSTALL_DIR)/$(TARGET)"

uninstall:
	@echo "  REMOVE  $(INSTALL_DIR)/$(TARGET)"
	@rm -f "$(INSTALL_DIR)/$(TARGET)"
	@echo "  DONE    uninstalled"

enable:
	@if [ ! -f "$(UNIT_SRC)" ]; then \
		echo "error: $(UNIT_SRC) not found in $(CURDIR)"; exit 1; \
	fi
	@command -v systemctl >/dev/null 2>&1 || { echo "error: systemctl not found"; exit 1; }
	@echo "  UNIT    install $(UNIT_DST)"
	@install -m 644 "$(UNIT_SRC)" "$(UNIT_DST)"
	@echo "  RELOAD  systemd"
	@systemctl daemon-reload
	@echo "  ENABLE  $(UNIT_NAME)"
	@systemctl enable --now "$(UNIT_NAME)"
	@echo "  STATUS"
	@systemctl --no-pager status "$(UNIT_NAME)" || true

disable:
	@command -v systemctl >/dev/null 2>&1 || { echo "error: systemctl not found"; exit 1; }
	@echo "  DISABLE $(UNIT_NAME)"
	@systemctl disable --now "$(UNIT_NAME)" 2>/dev/null || true
	@echo "  REMOVE  $(UNIT_DST)"
	@rm -f "$(UNIT_DST)"
	@echo "  RELOAD  systemd"
	@systemctl daemon-reload
	@echo "  DONE    disabled and removed"

clean:
	@echo "  CLEAN   $(TARGET)"
	@rm -f "$(TARGET)"

distclean: clean
	@echo "  CLEAN   backups"
	@rm -f *~ *.o *.bak

help:
	@echo "Available targets:"
	@echo "  make              build $(TARGET) (Release)"
	@echo "  make debug        build with DEBUG=1, -O0 -g"
	@echo "  make install      install to $(BINDIR)"
	@echo "  make uninstall    remove from $(BINDIR)"
	@echo "  make enable       install systemd unit and enable autostart"
	@echo "  make disable      disable autostart and remove unit"
	@echo "  make clean        remove build artifacts"
	@echo "  make distclean    clean + remove backups"
	@echo "  make help         show this help"
	@echo ""
	@echo "Variables:"
	@echo "  PREFIX=$(PREFIX)   install prefix (default: /usr/local)"
	@echo "  DESTDIR=...        staging directory for packaging"
	@echo "  CC=$(CC)            compiler"
	@echo "  VERSION=$(VERSION)  version (from VERSION file)"
