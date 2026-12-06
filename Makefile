# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Makefile - target and source orchestration for libreticker.
#
#   make                 build the library and every client it can
#   make lib             only libticker-1.0 (.a, .so, .pc)
#   make tests           build and run the hermetic GTest suite
#   make test-live       opt-in: exercise the real data providers
#   make GIR=1 gir       Ticker-1.0.gir and .typelib
#   make list-packages   the Fedora packages needed to build
#   make help            list every target

include config.mk

.DEFAULT_GOAL := all

# ---------------------------------------------------------------------------
# Sources
# ---------------------------------------------------------------------------

LIB_SRCS := $(sort $(wildcard src/*.c src/*/*.c))
LIB_HDRS := $(sort $(wildcard src/*.h src/*/*.h))
LIB_PRIVATE_HDRS := $(sort $(wildcard src/*-private.h src/*/*-private.h))
LIB_OBJS := $(patsubst %.c,$(OBJDIR)/%.o,$(LIB_SRCS))

# Built-in data (widgets, dashboards, themes, strategies, default config)
# is compiled into the library as a GResource under /org/libreticker.
LIB_RES_FILES := $(sort $(wildcard data/*.yaml data/*/*.yaml))
LIB_RES_XML   := $(OUTDIR)/include/ticker-resources.gresource.xml
LIB_RES_C     := $(OUTDIR)/include/ticker-resources.c
LIB_RES_OBJ   := $(if $(LIB_RES_FILES),$(OBJDIR)/ticker-resources.o)

VERSION_H     := $(OUTDIR)/include/ticker-version.h
GIT_SHA_STAMP := $(OUTDIR)/git-sha.stamp

CLI_SRCS := $(sort $(wildcard clients/cli/*.c))
CLI_OBJS := $(patsubst %.c,$(OBJDIR)/%.o,$(CLI_SRCS))
# what tests link of the CLI: its parser helpers, not main()
CLI_LIB_OBJS := $(filter-out $(OBJDIR)/clients/cli/main.o,$(CLI_OBJS))

# code clients share: the image renderer (CLI --format svg|png, TUI
# :export; librsvg, cairo, liblql-tools with CHARTS=yes)
COMMON_SRCS := $(sort $(wildcard clients/common/*.c))
COMMON_OBJS := $(patsubst %.c,$(OBJDIR)/%.o,$(COMMON_SRCS))

TUI_SRCS := $(sort $(wildcard clients/tui/*.c))
TUI_OBJS := $(patsubst %.c,$(OBJDIR)/%.o,$(TUI_SRCS))

PLUGIN_NAMES := $(notdir $(patsubst %/,%,$(sort $(dir $(wildcard plugins/*/*.c)))))
PLUGIN_SOS := $(patsubst %,$(OUTDIR)/plugins/%.so,$(PLUGIN_NAMES))
DAEMON_SRCS := $(sort $(wildcard clients/daemon/*.c))
DAEMON_OBJS := $(patsubst %.c,$(OBJDIR)/%.o,$(DAEMON_SRCS))
MCP_SRCS := $(sort $(wildcard clients/mcp/*.c))
MCP_OBJS := $(patsubst %.c,$(OBJDIR)/%.o,$(MCP_SRCS))
MCP_LIB_OBJS := $(filter-out $(OBJDIR)/clients/mcp/main.o,$(MCP_OBJS))

GTK_SRCS := $(sort $(wildcard clients/gtk/*.c))
GTK_OBJS := $(patsubst %.c,$(OBJDIR)/%.o,$(GTK_SRCS))
GTK_LIB_OBJS := $(filter-out $(OBJDIR)/clients/gtk/main.o,$(GTK_OBJS))

# A client with no sources yet is not built, whatever config.mk found.
ifeq ($(TUI_SRCS),)
    TUI := no
endif
ifeq ($(GTK_SRCS),)
    GTK := no
endif

# Tests: tests/test-*.c each become a binary. test-gtk-* link the GTK
# client objects and are only built with GTK=yes; test-tui-* likewise.
TEST_SRCS := $(sort $(wildcard tests/test-*.c))
ifneq ($(GTK),yes)
    TEST_SRCS := $(filter-out tests/test-gtk-%,$(TEST_SRCS))
endif
ifneq ($(TUI),yes)
    TEST_SRCS := $(filter-out tests/test-tui-%,$(TEST_SRCS))
endif
TEST_BINS := $(patsubst tests/%.c,$(OUTDIR)/tests/%,$(TEST_SRCS))
TEST_PLUGIN_SOS := $(patsubst tests/plugins/%.c,$(OUTDIR)/tests/plugins/%.so,$(wildcard tests/plugins/*.c))
TEST_SUPPORT_SRCS := $(sort $(wildcard tests/support/*.c))
TEST_SUPPORT_OBJS := $(patsubst %.c,$(OBJDIR)/%.o,$(TEST_SUPPORT_SRCS))

STATIC_LIB := $(OUTDIR)/$(LIB_NAME).a
SHARED_LIB := $(OUTDIR)/$(LIB_NAME).so
PC_FILE    := $(OUTDIR)/$(PC_NAME).pc
CLI_BIN    := $(OUTDIR)/libreticker
TUI_BIN    := $(OUTDIR)/libreticker-tui
GTK_BIN    := $(OUTDIR)/libreticker-gtk
MCP_BIN    := $(OUTDIR)/libreticker-mcp
DAEMON_BIN := $(OUTDIR)/libretickerd

DEP_LIBS := $(YAML_GLIB_LIB) $(ORM_GLIB_LIB) $(LQL_LIB) $(MCP_GLIB_LIB) $(AI_GLIB_LIB)

# Every object of the library and of the vendored archives is linked into
# the executables, so every GType exists exactly once in the process.
HOST_LINK := -Wl,--export-dynamic $(LIB_OBJS) $(LIB_RES_OBJ) \
             -Wl,--whole-archive $(YAML_GLIB_LIB) $(ORM_GLIB_LIB) $(LQL_LIB) -Wl,--no-whole-archive \
             $(AI_GLIB_LIB) $(MCP_GLIB_LIB)

CLIENTS := cli daemon $(if $(filter yes,$(TUI)),tui) $(if $(filter yes,$(GTK)),gtk) $(if $(filter yes,$(MCP)),mcp)
CLIENT_BINS := $(CLI_BIN) $(DAEMON_BIN) $(if $(filter yes,$(TUI)),$(TUI_BIN)) $(if $(filter yes,$(GTK)),$(GTK_BIN)) \
               $(if $(filter yes,$(MCP)),$(MCP_BIN))

.PHONY: all lib cli daemon plugins tui gtk mcp deps gir tests test test-live screenshots install uninstall \
        clean distclean help list-packages show-config docs-reference

all: lib $(CLIENTS) plugins

lib: $(STATIC_LIB) $(SHARED_LIB) $(PC_FILE)
cli: $(CLI_BIN)
tui: $(TUI_BIN)
gtk: $(GTK_BIN)
mcp: $(MCP_BIN)
daemon: $(DAEMON_BIN)
plugins: $(PLUGIN_SOS)
deps: dep-yaml-glib dep-orm-glib dep-lql dep-mcp-glib dep-ai-glib

include rules.mk

# keep intermediate objects (test objects are built by pattern rules)
.SECONDARY:

-include $(LIB_OBJS:.o=.d) $(CLI_OBJS:.o=.d) $(COMMON_OBJS:.o=.d) $(TUI_OBJS:.o=.d) $(GTK_OBJS:.o=.d) $(MCP_OBJS:.o=.d) $(DAEMON_OBJS:.o=.d) \
         $(TEST_SUPPORT_OBJS:.o=.d) \
         $(patsubst %,$(OBJDIR)/tests/%.d,$(basename $(notdir $(TEST_SRCS))))
