# SPDX-License-Identifier: AGPL-3.0-or-later
#
# config.mk - feature, dependency and flag selection for libreticker.
#
# This file only decides *what* gets built and *how* it is compiled. The
# reusable recipes live in rules.mk and the target/source orchestration in
# the Makefile.

PROJECT_NAME  := libreticker
VERSION_MAJOR := 0
VERSION_MINOR := 12
VERSION_MICRO := 9
VERSION       := $(VERSION_MAJOR).$(VERSION_MINOR).$(VERSION_MICRO)
API_VERSION   := 1.0
LIB_NAME      := libticker-$(API_VERSION)
PC_NAME       := ticker-$(API_VERSION)
GIR_NAMESPACE := Ticker

GIT_SHA := $(shell git rev-parse --short HEAD 2>/dev/null || echo unknown)

# ---------------------------------------------------------------------------
# Install layout
# ---------------------------------------------------------------------------

PREFIX        ?= /usr/local
BINDIR        ?= $(PREFIX)/bin
LIBDIR_SUFFIX := $(shell if [ -d /usr/lib64 ]; then echo lib64; else echo lib; fi)
LIBDIR        ?= $(PREFIX)/$(LIBDIR_SUFFIX)
PLUGINDIR     ?= $(LIBDIR)/libreticker/plugins
INCLUDEDIR    ?= $(PREFIX)/include
DATADIR       ?= $(PREFIX)/share
PKGDATADIR    ?= $(DATADIR)/libreticker
PKGCONFIGDIR  ?= $(LIBDIR)/pkgconfig
GIRDIR        ?= $(DATADIR)/gir-1.0
TYPELIBDIR    ?= $(LIBDIR)/girepository-1.0

# ---------------------------------------------------------------------------
# Build type
# ---------------------------------------------------------------------------

DEBUG    ?= 0
SANITIZE ?= 0
GIR      ?= 0
V        ?= 0

ifeq ($(DEBUG),1)
    BUILD_TYPE := debug
else
    BUILD_TYPE := release
endif

ifeq ($(V),1)
    Q :=
else
    Q := @
endif

# Sanitized builds get their own tree so plain and instrumented objects are
# never mixed.
OUTDIR := build/$(BUILD_TYPE)$(if $(filter 1,$(SANITIZE)),-sanitize)
OBJDIR := $(OUTDIR)/obj

CC                     := gcc
AR                     := ar
PKG_CONFIG             ?= pkg-config
GIR_SCANNER            ?= g-ir-scanner
GIR_COMPILER           ?= g-ir-compiler
GLIB_COMPILE_RESOURCES ?= glib-compile-resources
INSTALL                := install
MKDIR_P                := mkdir -p

# ---------------------------------------------------------------------------
# System dependencies (pkg-config names)
#
# The library needs GLib, libsoup (providers), json-glib (provider
# payloads), libyaml (through the vendored yaml-glib) and sqlite3 (through
# the vendored orm-glib). The TUI adds ncursesw and the GTK client gtk4 and
# libadwaita; both also link liblql-tools, which needs libxml2, zstd, xz and
# bzip2.
#
# Fedora packages (make list-packages):
#   gcc make pkgconf-pkg-config glib2-devel libsoup3-devel json-glib-devel
#   libyaml-devel sqlite-devel ncurses-devel gtk4-devel libadwaita-devel
#   libxml2-devel libzstd-devel xz-devel bzip2-devel
#   gobject-introspection-devel (make GIR=1 gir)
#   dbus-daemon (make tests: private buses for test-daemon)
# ---------------------------------------------------------------------------

FEDORA_PACKAGES := gcc make pkgconf-pkg-config glib2-devel libsoup3-devel \
                   json-glib-devel libyaml-devel sqlite-devel ncurses-devel \
                   gtk4-devel libadwaita-devel libxml2-devel libzstd-devel \
                   xz-devel bzip2-devel gobject-introspection-devel dbus-daemon \
                   libdex-devel gstreamer1-devel gstreamer1-plugins-base-devel cmark-devel \
                   cairo-devel librsvg2-devel

# the chat (ai-glib, vendored) adds gio-unix, libdex, libxml2 and gstreamer;
# cmark renders the agent's markdown
DEPS_LIB := glib-2.0 gobject-2.0 gio-2.0 gio-unix-2.0 gmodule-2.0 libsoup-3.0 json-glib-1.0 yaml-0.1 sqlite3 \
            libxml-2.0 libdex-1 gstreamer-1.0 gstreamer-app-1.0 libcmark
DEPS_TOOLS := libxml-2.0 libzstd liblzma
DEPS_TUI := ncursesw
DEPS_GTK := gtk4 libadwaita-1

HAVE_BZIP2_PC := $(shell $(PKG_CONFIG) --exists bzip2 && echo yes)
ifeq ($(HAVE_BZIP2_PC),yes)
    DEPS_TOOLS += bzip2
else
    LDFLAGS_BZIP2 := -lbz2
endif

# Optional clients: auto builds each one when its libraries are found.
TUI ?= auto
ifeq ($(TUI),auto)
    TUI := $(if $(shell $(PKG_CONFIG) --exists $(DEPS_TUI) && echo yes),yes,no)
endif
GTK ?= auto
ifeq ($(GTK),auto)
    GTK := $(if $(shell $(PKG_CONFIG) --exists $(DEPS_GTK) && echo yes),yes,no)
endif
# Images (the CLI's --format svg|png, the TUI's :export): LQL's SVG
# renderer (liblql-tools) and librsvg on cairo for PNG; auto when cairo
# and librsvg are found
DEPS_CHART := cairo librsvg-2.0
CHARTS ?= auto
ifeq ($(CHARTS),auto)
    CHARTS := $(if $(shell $(PKG_CONFIG) --exists $(DEPS_CHART) $(DEPS_TOOLS) && echo yes),yes,no)
endif
# the MCP server is always built: mcp-glib is vendored (deps/mcp-glib)
MCP := yes

define check_dep
$(if $(shell $(PKG_CONFIG) --exists $(1) && echo yes),,$(error Missing pkg-config module '$(1)'; see docs/dev/building.org for the Fedora package))
endef

SKIP_DEP_CHECK_GOALS := clean distclean help list-packages show-config
ifneq ($(filter-out $(SKIP_DEP_CHECK_GOALS),$(or $(MAKECMDGOALS),all)),)
    $(foreach dep,$(DEPS_LIB),$(call check_dep,$(dep)))
endif

CFLAGS_DEPS  := $(shell $(PKG_CONFIG) --cflags $(DEPS_LIB) 2>/dev/null)
LDFLAGS_DEPS := $(shell $(PKG_CONFIG) --libs $(DEPS_LIB) 2>/dev/null) -lm

ifeq ($(TUI),yes)
    CFLAGS_TUI_DEPS  := $(shell $(PKG_CONFIG) --cflags $(DEPS_TUI) $(DEPS_TOOLS) 2>/dev/null)
    LDFLAGS_TUI_DEPS := $(shell $(PKG_CONFIG) --libs $(DEPS_TUI) $(DEPS_TOOLS) 2>/dev/null) $(LDFLAGS_BZIP2)
endif
ifeq ($(GTK),yes)
    CFLAGS_GTK_DEPS  := $(shell $(PKG_CONFIG) --cflags $(DEPS_GTK) $(DEPS_TOOLS) 2>/dev/null)
    LDFLAGS_GTK_DEPS := $(shell $(PKG_CONFIG) --libs $(DEPS_GTK) $(DEPS_TOOLS) 2>/dev/null) $(LDFLAGS_BZIP2)
endif
ifeq ($(CHARTS),yes)
    CFLAGS_IMAGE_DEPS  := -DTICKER_CLIENT_IMAGES $(patsubst -I%,-isystem %,$(shell $(PKG_CONFIG) --cflags $(DEPS_CHART) $(DEPS_TOOLS) 2>/dev/null))
    LDFLAGS_IMAGE_DEPS := $(shell $(PKG_CONFIG) --libs $(DEPS_CHART) $(DEPS_TOOLS) 2>/dev/null) $(LDFLAGS_BZIP2)
endif

# ---------------------------------------------------------------------------
# Vendored dependencies (git submodules, statically linked)
#
# yaml-glib is shared with libre-query-language's tools archive: LQL is told
# to use this checkout (YAML_GLIB_DIR) so exactly one copy is linked.
# ---------------------------------------------------------------------------

DEPS_DIR := $(CURDIR)/deps

LQL_DIR    := $(DEPS_DIR)/libre-query-language
LQL_OUT    := $(LQL_DIR)/build/$(BUILD_TYPE)$(if $(filter 1,$(SANITIZE)),-sanitize)
LQL_LIB    := $(LQL_OUT)/liblql-1.0.a
LQL_TOOLS  := $(LQL_OUT)/liblql-tools.a
CFLAGS_LQL := -I$(LQL_DIR)/src -I$(LQL_OUT)/include
CFLAGS_LQL_TOOLS := -I$(LQL_DIR)/tools/common -I$(LQL_DIR)/tools/lql
IMAGE_LQL_TOOLS  := $(if $(filter yes,$(CHARTS)),$(LQL_TOOLS))

YAML_GLIB_DIR    := $(DEPS_DIR)/yaml-glib
YAML_GLIB_LIB    := $(YAML_GLIB_DIR)/build/$(BUILD_TYPE)/libyaml-glib-1.0.a
CFLAGS_YAML_GLIB := -I$(YAML_GLIB_DIR)/src

# ai-glib drives the chat's CLI agents; it is built against our mcp-glib
# (its own pin predates the deferred tools libreticker-mcp uses) and our
# yaml-glib, without onnxruntime (voice), always as a release archive.
MCP_GLIB_DIR    := $(DEPS_DIR)/mcp-glib
MCP_GLIB_LIB    := $(MCP_GLIB_DIR)/build/libmcp-glib-1.0.a
CFLAGS_MCP_DEPS := -isystem $(MCP_GLIB_DIR)/src
AI_GLIB_DIR     := $(DEPS_DIR)/ai-glib
AI_GLIB_LIB     := $(AI_GLIB_DIR)/build/release/libai-glib-1.0.a
CFLAGS_AI_GLIB  := -I$(AI_GLIB_DIR)/src -I$(AI_GLIB_DIR)/build/release

ORM_GLIB_DIR    := $(DEPS_DIR)/orm-glib
ORM_GLIB_LIB    := $(ORM_GLIB_DIR)/build/$(BUILD_TYPE)/liborm-glib-0.2.a
CFLAGS_ORM_GLIB := -I$(ORM_GLIB_DIR)/src -DORM_ENABLE_SQLITE

# ---------------------------------------------------------------------------
# Compiler flags
# ---------------------------------------------------------------------------

WARNINGS := -Wall -Wextra -Wshadow -Wformat=2 -Wpointer-arith \
            -Wmissing-prototypes -Wstrict-prototypes -Wdeclaration-after-statement \
            -Wundef -Wwrite-strings

CFLAGS_BASE := -std=gnu89 $(WARNINGS) -fPIC -MMD -MP \
               -DTICKER_GIT_SHA=\"$(GIT_SHA)\" \
               -DGLIB_VERSION_MIN_REQUIRED=GLIB_VERSION_2_80

ifeq ($(DEBUG),1)
    CFLAGS_BUILD := -g -O0
else
    CFLAGS_BUILD := -O2 -g
endif

ifeq ($(SANITIZE),1)
    CFLAGS_BUILD += -fsanitize=address,undefined -fno-omit-frame-pointer
    LDFLAGS_SAN  := -fsanitize=address,undefined
endif

# Dependency headers are system headers: their warnings are not ours, and
# -isystem keeps our warning set pointed at our own code.
CFLAGS_INC := -Isrc -I$(OUTDIR)/include \
              $(patsubst -I%,-isystem %,$(CFLAGS_LQL) $(CFLAGS_YAML_GLIB) $(CFLAGS_ORM_GLIB) $(CFLAGS_AI_GLIB))

CFLAGS  := $(CFLAGS_BASE) $(CFLAGS_BUILD) $(CFLAGS_INC) $(CFLAGS_DEPS)
LDFLAGS := $(LDFLAGS_SAN)
