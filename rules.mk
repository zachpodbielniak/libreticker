# SPDX-License-Identifier: AGPL-3.0-or-later
#
# rules.mk - reusable compile, link, test and install recipes.

# ---------------------------------------------------------------------------
# Generated headers and resources
# ---------------------------------------------------------------------------

$(VERSION_H): src/ticker-version.h.in config.mk
	@$(MKDIR_P) $(dir $@)
	@echo "  GEN     $@"
	$(Q)sed -e 's|@VERSION_MAJOR@|$(VERSION_MAJOR)|g' \
	        -e 's|@VERSION_MINOR@|$(VERSION_MINOR)|g' \
	        -e 's|@VERSION_MICRO@|$(VERSION_MICRO)|g' \
	        -e 's|@VERSION@|$(VERSION)|g' \
	        -e 's|@API_VERSION@|$(API_VERSION)|g' $< > $@

# The commit hash is compiled into ticker-version.c (TICKER_GIT_SHA). The
# stamp is rewritten only when HEAD moves, so that file rebuilds after a
# commit instead of keeping the hash of the build before it.
$(GIT_SHA_STAMP): FORCE
	@$(MKDIR_P) $(dir $@)
	$(Q)if [ "$$(cat $@ 2>/dev/null)" != "$(GIT_SHA)" ]; then echo "$(GIT_SHA)" > $@; fi

$(OBJDIR)/src/ticker-version.o: $(GIT_SHA_STAMP)

.PHONY: FORCE
FORCE:

# The resource manifest is generated from the file list, so adding a
# widget, dashboard or theme is a matter of dropping a YAML file into data/.
$(LIB_RES_XML): $(LIB_RES_FILES) Makefile
	@$(MKDIR_P) $(dir $@)
	@echo "  GEN     $@"
	$(Q){ echo '<?xml version="1.0" encoding="UTF-8"?>'; \
	     echo '<gresources><gresource prefix="/org/libreticker">'; \
	     for f in $(LIB_RES_FILES); do echo "<file alias=\"$${f#data/}\">$(CURDIR)/$$f</file>"; done; \
	     echo '</gresource></gresources>'; } > $@

$(LIB_RES_C): $(LIB_RES_XML) $(LIB_RES_FILES)
	@echo "  GEN     $@"
	$(Q)$(GLIB_COMPILE_RESOURCES) --generate-source --c-name ticker_data --target=$@ $<

# Generated C cannot follow our prototype rules, so it gets the base
# warnings only; it is still compiled warning-free.
$(OBJDIR)/ticker-resources.o: $(LIB_RES_C)
	@$(MKDIR_P) $(dir $@)
	@echo "  CC      $<"
	$(Q)$(CC) -std=gnu89 -fPIC -Wall -O2 $(CFLAGS_BUILD) $(CFLAGS_DEPS) -c $< -o $@

# ---------------------------------------------------------------------------
# Vendored dependencies
#
# Each archive is built with its own Makefile when missing; `make deps`
# forces a rebuild after a submodule bump. liblql is also rebuilt when its
# sources change, so the headers we compile against match the archive.
# ---------------------------------------------------------------------------

.PHONY: dep-yaml-glib dep-orm-glib dep-lql dep-mcp-glib dep-ai-glib

AI_GLIB_MAKE := $(MAKE) --no-print-directory -C $(AI_GLIB_DIR) MCP_GLIB_DIR=$(MCP_GLIB_DIR) \
                YAML_GLIB_DIR=$(YAML_GLIB_DIR) HAVE_ONNXRUNTIME=0 DEBUG=0

LQL_MAKE := $(MAKE) --no-print-directory -C $(LQL_DIR) DEBUG=$(DEBUG) SANITIZE=$(SANITIZE) \
            YAML_GLIB_DIR=$(YAML_GLIB_DIR)

dep-yaml-glib:
	$(Q)$(MAKE) --no-print-directory -C $(YAML_GLIB_DIR) DEBUG=$(DEBUG) lib
dep-orm-glib:
	$(Q)$(MAKE) --no-print-directory -C $(ORM_GLIB_DIR) DEBUG=$(DEBUG) ENABLE_SQLITE=1 lib
dep-lql:
	$(Q)$(LQL_MAKE) lib
dep-mcp-glib:
	$(Q)$(MAKE) --no-print-directory -C $(MCP_GLIB_DIR) build/libmcp-glib-1.0.a
dep-ai-glib: dep-mcp-glib
	$(Q)$(AI_GLIB_MAKE) static

$(MCP_GLIB_LIB):
	@test -f $(MCP_GLIB_DIR)/Makefile || { echo "deps/mcp-glib missing: run 'git submodule update --init'"; exit 1; }
	$(Q)$(MAKE) --no-print-directory -C $(MCP_GLIB_DIR) build/libmcp-glib-1.0.a

AI_GLIB_SOURCES := $(wildcard $(AI_GLIB_DIR)/src/*/*.[ch] $(AI_GLIB_DIR)/config.mk)
$(AI_GLIB_LIB): $(AI_GLIB_SOURCES) | $(MCP_GLIB_LIB) $(YAML_GLIB_LIB)
	@test -f $(AI_GLIB_DIR)/Makefile || { echo "deps/ai-glib missing: run 'git submodule update --init'"; exit 1; }
	$(Q)$(AI_GLIB_MAKE) static

$(YAML_GLIB_LIB):
	@test -f $(YAML_GLIB_DIR)/Makefile || { echo "deps/yaml-glib missing: run 'git submodule update --init'"; exit 1; }
	$(Q)$(MAKE) --no-print-directory -C $(YAML_GLIB_DIR) DEBUG=$(DEBUG) lib

$(ORM_GLIB_LIB):
	@test -f $(ORM_GLIB_DIR)/Makefile || { echo "deps/orm-glib missing: run 'git submodule update --init'"; exit 1; }
	$(Q)$(MAKE) --no-print-directory -C $(ORM_GLIB_DIR) DEBUG=$(DEBUG) ENABLE_SQLITE=1 lib

LQL_SOURCES := $(wildcard $(LQL_DIR)/src/*.[ch] $(LQL_DIR)/src/*/*.[ch] $(LQL_DIR)/config.mk)
$(LQL_LIB): $(LQL_SOURCES)
	@test -f $(LQL_DIR)/Makefile || { echo "deps/libre-query-language missing: run 'git submodule update --init'"; exit 1; }
	$(Q)$(LQL_MAKE) lib

# The tools archive (charts, TUI, output formats) is only for the TUI, the
# GTK client and the CLI's charts; the library never links it.
LQL_TOOLS_SOURCES := $(wildcard $(LQL_DIR)/tools/common/*.[ch] $(LQL_DIR)/tools/common/*/*.[ch] \
                                $(LQL_DIR)/tools/lql/*.[ch])
$(LQL_TOOLS): $(LQL_LIB) $(LQL_TOOLS_SOURCES) | $(YAML_GLIB_LIB)
	$(Q)$(LQL_MAKE) TUI=$(TUI) $(patsubst $(LQL_DIR)/%,%,$(LQL_TOOLS))

# ---------------------------------------------------------------------------
# Objects
# ---------------------------------------------------------------------------

$(OBJDIR)/src/%.o: src/%.c $(VERSION_H) | $(DEP_LIBS)
	@$(MKDIR_P) $(dir $@)
	@echo "  CC      $<"
	$(Q)$(CC) $(CFLAGS) -DTICKER_COMPILATION -DTICKER_PLUGIN_DIR='"$(PLUGINDIR)"' -DTICKER_BINDIR='"$(BINDIR)"' -c $< -o $@

$(OBJDIR)/clients/common/%.o: clients/common/%.c $(VERSION_H) | $(DEP_LIBS) $(IMAGE_LQL_TOOLS)
	@$(MKDIR_P) $(dir $@)
	@echo "  CC      $<"
	$(Q)$(CC) $(CFLAGS) $(if $(IMAGE_LQL_TOOLS),$(patsubst -I%,-isystem %,$(CFLAGS_LQL_TOOLS))) $(CFLAGS_IMAGE_DEPS) \
	    -Iclients/common -c $< -o $@

$(OBJDIR)/clients/cli/%.o: clients/cli/%.c $(VERSION_H) | $(DEP_LIBS)
	@$(MKDIR_P) $(dir $@)
	@echo "  CC      $<"
	$(Q)$(CC) $(CFLAGS) -Iclients/common -Iclients/cli -c $< -o $@

$(OBJDIR)/clients/tui/%.o: clients/tui/%.c $(VERSION_H) | $(DEP_LIBS) $(LQL_TOOLS)
	@$(MKDIR_P) $(dir $@)
	@echo "  CC      $<"
	$(Q)$(CC) $(CFLAGS) $(patsubst -I%,-isystem %,$(CFLAGS_LQL_TOOLS)) $(CFLAGS_TUI_DEPS) \
	    -Iclients/common -Iclients/tui -c $< -o $@

$(OBJDIR)/clients/daemon/%.o: clients/daemon/%.c $(VERSION_H) | $(DEP_LIBS)
	@$(MKDIR_P) $(dir $@)
	@echo "  CC      $<"
	$(Q)$(CC) $(CFLAGS) -Iclients/daemon -c $< -o $@

$(OBJDIR)/clients/mcp/%.o: clients/mcp/%.c $(VERSION_H) | $(DEP_LIBS)
	@$(MKDIR_P) $(dir $@)
	@echo "  CC      $<"
	$(Q)$(CC) $(CFLAGS) $(CFLAGS_MCP_DEPS) -Iclients/mcp -c $< -o $@

$(OBJDIR)/clients/gtk/%.o: clients/gtk/%.c $(VERSION_H) | $(DEP_LIBS) $(LQL_TOOLS)
	@$(MKDIR_P) $(dir $@)
	@echo "  CC      $<"
	$(Q)$(CC) $(CFLAGS) $(patsubst -I%,-isystem %,$(CFLAGS_LQL_TOOLS)) $(CFLAGS_GTK_DEPS) \
	    -Iclients/gtk -c $< -o $@

$(OBJDIR)/tests/support/%.o: tests/support/%.c $(VERSION_H) | $(DEP_LIBS)
	@$(MKDIR_P) $(dir $@)
	@echo "  CC      $<"
	$(Q)$(CC) $(CFLAGS) -Itests -DTICKER_TEST_SRCDIR=\"$(CURDIR)/tests\" -c $< -o $@

# ---------------------------------------------------------------------------
# Library
# ---------------------------------------------------------------------------

$(STATIC_LIB): $(LIB_OBJS) $(LIB_RES_OBJ)
	@echo "  AR      $@"
	$(Q)rm -f $@
	$(Q)$(AR) rcs $@ $^

$(SHARED_LIB): $(LIB_OBJS) $(LIB_RES_OBJ) $(DEP_LIBS)
	@echo "  LD      $@"
	$(Q)$(CC) -shared -Wl,-soname,$(LIB_NAME).so.$(VERSION_MAJOR) -o $@ \
	    $(HOST_LINK) $(LDFLAGS_SAN) $(LDFLAGS_DEPS)
	$(Q)ln -sf $(LIB_NAME).so $(OUTDIR)/$(LIB_NAME).so.$(VERSION_MAJOR)

$(PC_FILE): ticker.pc.in config.mk
	@echo "  GEN     $@"
	$(Q)sed -e 's|@PREFIX@|$(PREFIX)|g' -e 's|@LIBDIR@|$(LIBDIR)|g' \
	        -e 's|@INCLUDEDIR@|$(INCLUDEDIR)|g' -e 's|@VERSION@|$(VERSION)|g' \
	        -e 's|@API_VERSION@|$(API_VERSION)|g' -e 's|@DEPS@|$(DEPS_LIB)|g' $< > $@

# ---------------------------------------------------------------------------
# Executables
# ---------------------------------------------------------------------------

$(CLI_BIN): $(CLI_OBJS) $(COMMON_OBJS) $(LIB_OBJS) $(LIB_RES_OBJ) $(DEP_LIBS) $(IMAGE_LQL_TOOLS)
	@echo "  LD      $@"
	$(Q)$(CC) -o $@ $(CLI_OBJS) $(COMMON_OBJS) $(IMAGE_LQL_TOOLS) $(HOST_LINK) $(LDFLAGS) $(LDFLAGS_IMAGE_DEPS) \
	    $(LDFLAGS_DEPS)

$(TUI_BIN): $(TUI_OBJS) $(COMMON_OBJS) $(LIB_OBJS) $(LIB_RES_OBJ) $(DEP_LIBS) $(LQL_TOOLS)
	@echo "  LD      $@"
	$(Q)$(CC) -o $@ $(TUI_OBJS) $(COMMON_OBJS) $(LQL_TOOLS) $(HOST_LINK) $(LDFLAGS) $(LDFLAGS_TUI_DEPS) \
	    $(LDFLAGS_IMAGE_DEPS) $(LDFLAGS_DEPS)

# Plugins: one shared object per plugins/NAME/, linked against nothing of
# libreticker's -- the host program exports the library (HOST_LINK).
$(OBJDIR)/plugins/%.o: plugins/%.c $(VERSION_H) | $(DEP_LIBS)
	@$(MKDIR_P) $(dir $@)
	@echo "  CC      $<"
	$(Q)$(CC) $(CFLAGS) -c $< -o $@

.SECONDEXPANSION:
$(OUTDIR)/plugins/%.so: $$(addprefix $(OBJDIR)/,$$(subst .c,.o,$$(wildcard plugins/$$*/*.c)))
	@$(MKDIR_P) $(dir $@)
	@echo "  LD      $@"
	$(Q)$(CC) -shared -o $@ $^ $(LDFLAGS) $(shell $(PKG_CONFIG) --libs gobject-2.0 gio-2.0)

$(DAEMON_BIN): $(DAEMON_OBJS) $(LIB_OBJS) $(LIB_RES_OBJ) $(DEP_LIBS)
	@echo "  LD      $@"
	$(Q)$(CC) -o $@ $(DAEMON_OBJS) $(HOST_LINK) $(LDFLAGS) $(LDFLAGS_DEPS)

$(MCP_BIN): $(MCP_OBJS) $(LIB_OBJS) $(LIB_RES_OBJ) $(DEP_LIBS)
	@echo "  LD      $@"
	$(Q)$(CC) -o $@ $(MCP_OBJS) $(HOST_LINK) $(LDFLAGS) $(LDFLAGS_MCP_DEPS) $(LDFLAGS_DEPS)

$(GTK_BIN): $(GTK_OBJS) $(LIB_OBJS) $(LIB_RES_OBJ) $(DEP_LIBS) $(LQL_TOOLS)
	@echo "  LD      $@"
	$(Q)$(CC) -o $@ $(GTK_OBJS) $(LQL_TOOLS) $(HOST_LINK) $(LDFLAGS) $(LDFLAGS_GTK_DEPS) $(LDFLAGS_DEPS)

# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------

TEST_CFLAGS := $(CFLAGS) -Itests -Iclients/cli \
               -DTICKER_TEST_SRCDIR=\"$(CURDIR)/tests\" \
               -DTICKER_TEST_DATADIR=\"$(CURDIR)/data\" \
               -DTICKER_TEST_BUILDDIR=\"$(CURDIR)/$(OUTDIR)\"

$(OBJDIR)/tests/test-gtk-%.o: tests/test-gtk-%.c $(VERSION_H) | $(DEP_LIBS) $(LQL_TOOLS)
	@$(MKDIR_P) $(dir $@)
	@echo "  CC      $<"
	$(Q)$(CC) $(TEST_CFLAGS) $(patsubst -I%,-isystem %,$(CFLAGS_LQL_TOOLS)) $(CFLAGS_GTK_DEPS) \
	    -Iclients/gtk -c $< -o $@

$(OBJDIR)/tests/test-mcp.o: tests/test-mcp.c $(VERSION_H) | $(DEP_LIBS)
	@$(MKDIR_P) $(dir $@)
	@echo "  CC      $<"
	$(Q)$(CC) $(TEST_CFLAGS) $(CFLAGS_MCP_DEPS) -Iclients/mcp -c $< -o $@

$(OBJDIR)/tests/test-tui-%.o: tests/test-tui-%.c $(VERSION_H) | $(DEP_LIBS) $(LQL_TOOLS)
	@$(MKDIR_P) $(dir $@)
	@echo "  CC      $<"
	$(Q)$(CC) $(TEST_CFLAGS) $(patsubst -I%,-isystem %,$(CFLAGS_LQL_TOOLS)) $(CFLAGS_TUI_DEPS) \
	    -Iclients/common -Iclients/tui -c $< -o $@

# the test plugins: one file each, each a plugin gone wrong in its own way
$(OUTDIR)/tests/plugins/%.so: tests/plugins/%.c $(VERSION_H) | $(DEP_LIBS)
	@$(MKDIR_P) $(dir $@)
	@echo "  CC      $<"
	$(Q)$(CC) $(CFLAGS) -shared -o $@ $< $(LDFLAGS)

$(OBJDIR)/tests/%.o: tests/%.c $(VERSION_H) | $(DEP_LIBS)
	@$(MKDIR_P) $(dir $@)
	@echo "  CC      $<"
	$(Q)$(CC) $(TEST_CFLAGS) -c $< -o $@

# GTK and TUI tests link that client's objects (minus main.c) so they test
# exactly the code that ships.
TUI_LIB_OBJS := $(filter-out $(OBJDIR)/clients/tui/main.o,$(TUI_OBJS))

$(OUTDIR)/tests/test-gtk-%: $(OBJDIR)/tests/test-gtk-%.o $(TEST_SUPPORT_OBJS) $(GTK_LIB_OBJS) \
                            $(LIB_OBJS) $(LIB_RES_OBJ) $(DEP_LIBS) $(LQL_TOOLS)
	@$(MKDIR_P) $(dir $@)
	@echo "  LD      $@"
	$(Q)$(CC) -o $@ $< $(TEST_SUPPORT_OBJS) $(GTK_LIB_OBJS) $(LQL_TOOLS) $(HOST_LINK) \
	    $(LDFLAGS) $(LDFLAGS_GTK_DEPS) $(LDFLAGS_DEPS)

$(OUTDIR)/tests/test-mcp: $(OBJDIR)/tests/test-mcp.o $(TEST_SUPPORT_OBJS) $(MCP_LIB_OBJS) \
                          $(LIB_OBJS) $(LIB_RES_OBJ) $(DEP_LIBS)
	@$(MKDIR_P) $(dir $@)
	@echo "  LD      $@"
	$(Q)$(CC) -o $@ $< $(TEST_SUPPORT_OBJS) $(MCP_LIB_OBJS) $(HOST_LINK) $(LDFLAGS) $(LDFLAGS_MCP_DEPS) $(LDFLAGS_DEPS)

$(OUTDIR)/tests/test-tui-%: $(OBJDIR)/tests/test-tui-%.o $(TEST_SUPPORT_OBJS) $(TUI_LIB_OBJS) $(COMMON_OBJS) \
                            $(LIB_OBJS) $(LIB_RES_OBJ) $(DEP_LIBS) $(LQL_TOOLS)
	@$(MKDIR_P) $(dir $@)
	@echo "  LD      $@"
	$(Q)$(CC) -o $@ $< $(TEST_SUPPORT_OBJS) $(TUI_LIB_OBJS) $(COMMON_OBJS) $(LQL_TOOLS) $(HOST_LINK) \
	    $(LDFLAGS) $(LDFLAGS_TUI_DEPS) $(LDFLAGS_IMAGE_DEPS) $(LDFLAGS_DEPS)

$(OUTDIR)/tests/test-%: $(OBJDIR)/tests/test-%.o $(TEST_SUPPORT_OBJS) $(CLI_LIB_OBJS) \
                        $(LIB_OBJS) $(LIB_RES_OBJ) $(DEP_LIBS)
	@$(MKDIR_P) $(dir $@)
	@echo "  LD      $@"
	$(Q)$(CC) -o $@ $< $(TEST_SUPPORT_OBJS) $(CLI_LIB_OBJS) $(HOST_LINK) $(LDFLAGS) $(LDFLAGS_DEPS)

# `make tests` builds and runs the hermetic suite: no network, no user
# configuration (HOME and the XDG directories point into the build tree).
# It depends on every client so the CLI tests never pass by skipping a
# missing binary. GTK tests open windows: they run inside a private
# headless compositor (tools/headless.sh, when gowl is installed) and
# otherwise skip their rendering cases; never on the desktop.
HEADLESS := $(if $(shell command -v gowl 2>/dev/null),$(CURDIR)/tools/headless.sh)

tests: $(TEST_BINS) $(CLIENT_BINS) $(PLUGIN_SOS) $(TEST_PLUGIN_SOS)
	@pass=0; fail=0; failed=""; \
	home=$(CURDIR)/$(OUTDIR)/tests/home; rm -rf $$home; $(MKDIR_P) $$home; \
	for t in $(TEST_BINS); do \
		case "$$(basename $$t)" in test-gtk*) run="$(HEADLESS)";; *) run="";; esac; \
		if HOME=$$home XDG_CONFIG_HOME=$$home/config XDG_DATA_HOME=$$home/data \
		   XDG_CACHE_HOME=$$home/cache TICKER_TEST_LIVE=0 GSETTINGS_BACKEND=memory LIBRETICKER_NO_NETWORK=1 \
		   LSAN_OPTIONS=suppressions=$(CURDIR)/tests/lsan.supp:print_suppressions=0 \
		   $(CHAT_TEST_ENV) LIBRETICKER_PLUGIN_SYSTEM_DIR=$$home/no-plugins TICKER_PLUGINS=$(CURDIR)/$(OUTDIR)/plugins \
		   TICKER_TEST_PLUGINS=$(CURDIR)/$(OUTDIR)/tests/plugins \
		   TICKER_CLI=$(CURDIR)/$(CLI_BIN) TICKER_DAEMON=$(CURDIR)/$(DAEMON_BIN) $(if $(filter yes,$(GTK)),TICKER_GTK=$(CURDIR)/$(GTK_BIN)) \
		   $(if $(filter yes,$(TUI)),TICKER_TUI=$(CURDIR)/$(TUI_BIN)) \
		   $(if $(filter yes,$(MCP)),TICKER_MCP=$(CURDIR)/$(MCP_BIN)) \
		   $$run $$t $(TEST_ARGS) > $$t.log 2>&1; then \
			pass=$$((pass + 1)); echo "  PASS    $$(basename $$t)"; \
		else \
			fail=$$((fail + 1)); failed="$$failed $$(basename $$t)"; \
			echo "  FAIL    $$(basename $$t) (log: $$t.log)"; \
		fi; \
	done; \
	echo ""; echo "  $$pass passed, $$fail failed"; \
	test $$fail -eq 0 || { echo "  failed:$$failed"; exit 1; }

test: tests

# Pictures of every page on the demo market, drawn in a private headless
# compositor: build/<type>/screenshots/*.png.
SCREENSHOT_PAGES := dashboard:overview dashboard:income dashboard:instrument dashboard:accounts \
	dashboard:portfolio dashboard:watchlist dashboard:strategy-lab widgets screens lookup query chat import \
	appearance new-widget edit-widget:income.monthly new-dashboard edit-dashboard:income

# No test or screenshot ever runs a real AI agent: Claude Code is the fake
# in tests/fixtures/chat, every other agent is "not installed".
CHAT_TEST_ENV := LIBRETICKER_CHAT_CLAUDE_CODE=$(CURDIR)/tests/fixtures/chat/fake-claude \
	LIBRETICKER_CHAT_CODEX_CLI=/nonexistent/agent LIBRETICKER_CHAT_OPENCODE=/nonexistent/agent \
	LIBRETICKER_CHAT_GEMINI=/nonexistent/agent LIBRETICKER_CHAT_GROK_BUILD=/nonexistent/agent \
	LIBRETICKER_CHAT_CURSOR=/nonexistent/agent LIBRETICKER_CHAT_ANTIGRAVITY=/nonexistent/agent

screenshots: $(CLIENT_BINS)
	@test -n "$(HEADLESS)" || { echo "screenshots need gowl, to draw in a headless compositor"; exit 1; }
	@$(MKDIR_P) $(OUTDIR)/screenshots/home
	$(Q)home=$(CURDIR)/$(OUTDIR)/screenshots/home; \
	for p in $(SCREENSHOT_PAGES); do \
		f=$(OUTDIR)/screenshots/$$(echo $$p | tr ':' '_').png; \
		HOME=$$home XDG_CONFIG_HOME=$$home/config XDG_DATA_HOME=$$home/data XDG_CACHE_HOME=$$home/cache \
		LIBRETICKER_NO_NETWORK=1 LIBRETICKER_DEMO_ANCHOR=2026-12-02 $(CHAT_TEST_ENV) \
		$(HEADLESS) $(CURDIR)/$(GTK_BIN) --database :memory: --demo --page $$p --size 1600x1000 \
			--screenshot $(CURDIR)/$$f > /dev/null || exit 1; \
		echo "  SHOT    $$f"; \
	done
	$(Q)home=$(CURDIR)/$(OUTDIR)/screenshots/home; db=$$home/chat-$$$$.db; \
	export HOME=$$home XDG_CONFIG_HOME=$$home/config XDG_DATA_HOME=$$home/data XDG_CACHE_HOME=$$home/cache \
		LIBRETICKER_NO_NETWORK=1 LIBRETICKER_DEMO_ANCHOR=2026-12-02 $(CHAT_TEST_ENV); \
	$(CURDIR)/$(CLI_BIN) --demo --database $$db --quiet chat new --title "Dividend check-in" > /dev/null && \
	FAKE_CLAUDE_TEXT="$$(cat tests/fixtures/chat/answer.md)" $(CURDIR)/$(CLI_BIN) --demo --database $$db --quiet \
		chat send 1 "What does KO yield, and when is it next ex-dividend?" > /dev/null && \
	FAKE_CLAUDE_TEXT="That is the Income dashboard: dividends received each month, stacked by symbol." \
		$(CURDIR)/$(CLI_BIN) --demo --database $$db --quiet chat send 1 "What am I looking at here?" \
		--image $(CURDIR)/$(OUTDIR)/screenshots/dashboard_income.png > /dev/null && \
	$(HEADLESS) $(CURDIR)/$(GTK_BIN) --database $$db --demo --page chat:1 --size 1600x1000 \
		--screenshot $(CURDIR)/$(OUTDIR)/screenshots/chat_conversation.png > /dev/null || exit 1; \
	echo "  SHOT    $(OUTDIR)/screenshots/chat_conversation.png"; \
	$(if $(filter yes,$(TUI)),$(CURDIR)/$(TUI_BIN) --database $$db --demo --page chat:1 --size 140x46 \
		--snapshot $(CURDIR)/$(OUTDIR)/screenshots/tui_chat_conversation.txt || exit 1; \
	echo "  SHOT    $(OUTDIR)/screenshots/tui_chat_conversation.txt";) \
	FAKE_CLAUDE_MODE=slow FAKE_CLAUDE_SLEEP=20 $(HEADLESS) $(CURDIR)/$(GTK_BIN) --database $$db --demo \
		--page chat:1 --param "send=How far has my Bridge portfolio drifted from 30-30-30-10?" --size 1600x1000 \
		--screenshot $(CURDIR)/$(OUTDIR)/screenshots/chat_answering.png > /dev/null || exit 1; \
	echo "  SHOT    $(OUTDIR)/screenshots/chat_answering.png"
	$(if $(filter yes,$(TUI)),$(Q)home=$(CURDIR)/$(OUTDIR)/screenshots/home; \
	for p in $(TUI_SNAPSHOT_PAGES); do \
		f=$(OUTDIR)/screenshots/tui_$$(echo $$p | tr ':' '_'); \
		for kind in txt ansi; do \
			HOME=$$home XDG_CONFIG_HOME=$$home/config XDG_DATA_HOME=$$home/data XDG_CACHE_HOME=$$home/cache \
			LIBRETICKER_NO_NETWORK=1 LIBRETICKER_DEMO_ANCHOR=2026-12-02 \
			$(CURDIR)/$(TUI_BIN) --database :memory: --demo --page $$p --size 160x50 \
				$$(test $$kind = ansi && echo --ansi) --snapshot $(CURDIR)/$$f.$$kind || exit 1; \
		done; \
		echo "  SHOT    $$f.txt"; \
	done)

# The TUI's snapshots need no display: plain text and ANSI colour.
TUI_SNAPSHOT_PAGES := dashboard:overview dashboard:income dashboard:instrument dashboard:accounts \
	dashboard:portfolio dashboard:watchlist dashboard:strategy-lab query chat help

# Live tests reach the real providers. They are never part of `tests`:
# every test that needs the network checks TICKER_TEST_LIVE and skips
# itself otherwise.
test-live: $(TEST_BINS)
	$(Q)for t in $(TEST_BINS); do \
		echo "  LIVE    $$(basename $$t)"; TICKER_TEST_LIVE=1 $$t || exit 1; \
	done

# ---------------------------------------------------------------------------
# Generated documentation
#
# docs/reference/ is generated from the running library; a test compares
# it with what the library generates now and fails when it is stale.
# ---------------------------------------------------------------------------

.PHONY: docs-reference

docs-reference: $(CLI_BIN)
	@echo "  GEN     docs/reference/commands.org"
	$(Q)$(CLI_BIN) --database :memory: --format text docs reference > docs/reference/commands.org

# ---------------------------------------------------------------------------
# GObject introspection (opt-in: make GIR=1 gir)
# ---------------------------------------------------------------------------

GIR_FILE     := $(OUTDIR)/$(GIR_NAMESPACE)-$(API_VERSION).gir
TYPELIB_FILE := $(OUTDIR)/$(GIR_NAMESPACE)-$(API_VERSION).typelib
GIR_HDRS     := $(filter-out $(LIB_PRIVATE_HDRS),$(LIB_HDRS))
LQL_GIR      := $(LQL_OUT)/Lql-1.0.gir

gir: $(TYPELIB_FILE)

$(LQL_GIR): $(LQL_LIB)
	$(Q)$(LQL_MAKE) GIR=1 gir

$(GIR_FILE): $(SHARED_LIB) $(LIB_HDRS) $(LQL_GIR)
	@echo "  GIR     $@"
	$(Q)LD_LIBRARY_PATH=$(CURDIR)/$(OUTDIR) $(GIR_SCANNER) --quiet --warn-all --warn-error \
	    --namespace=$(GIR_NAMESPACE) --nsversion=$(API_VERSION) \
	    --identifier-prefix=Ticker --symbol-prefix=ticker \
	    --library=ticker-$(API_VERSION) --library-path=$(OUTDIR) \
	    --include=GObject-2.0 --include=Gio-2.0 \
	    --include-uninstalled=$(LQL_GIR) \
	    --pkg=glib-2.0 --pkg=gobject-2.0 --pkg=gio-2.0 \
	    --c-include=ticker.h -DTICKER_COMPILATION \
	    -Isrc -I$(OUTDIR)/include $(CFLAGS_LQL) $(CFLAGS_YAML_GLIB) $(CFLAGS_ORM_GLIB) \
	    --output=$@ $(GIR_HDRS) $(VERSION_H) $(LIB_SRCS)

$(TYPELIB_FILE): $(GIR_FILE)
	@echo "  TYPELIB $@"
	$(Q)$(GIR_COMPILER) --includedir=$(LQL_OUT) --output=$@ $<

# ---------------------------------------------------------------------------
# Install
# ---------------------------------------------------------------------------

install: all
	$(INSTALL) -d $(DESTDIR)$(BINDIR) $(DESTDIR)$(LIBDIR) $(DESTDIR)$(PKGCONFIGDIR) \
	    $(DESTDIR)$(INCLUDEDIR)/$(LIB_NAME) $(DESTDIR)$(DATADIR)/doc/libreticker
	for b in $(CLIENT_BINS); do \
		$(INSTALL) -m 755 $$b $(DESTDIR)$(BINDIR)/; done
	$(INSTALL) -m 644 $(STATIC_LIB) $(DESTDIR)$(LIBDIR)/
	$(INSTALL) -m 755 $(SHARED_LIB) $(DESTDIR)$(LIBDIR)/$(LIB_NAME).so.$(VERSION)
	ln -sf $(LIB_NAME).so.$(VERSION) $(DESTDIR)$(LIBDIR)/$(LIB_NAME).so.$(VERSION_MAJOR)
	ln -sf $(LIB_NAME).so.$(VERSION_MAJOR) $(DESTDIR)$(LIBDIR)/$(LIB_NAME).so
	$(INSTALL) -m 644 $(PC_FILE) $(DESTDIR)$(PKGCONFIGDIR)/
	cd src && for h in $(patsubst src/%,%,$(GIR_HDRS)); do \
		$(INSTALL) -D -m 644 $$h $(DESTDIR)$(INCLUDEDIR)/$(LIB_NAME)/$$h; done
	$(INSTALL) -m 644 $(VERSION_H) $(DESTDIR)$(INCLUDEDIR)/$(LIB_NAME)/
	sed 's|@BINDIR@|$(BINDIR)|g' data/systemd/libretickerd.service.in | \
		$(INSTALL) -D -m 644 /dev/stdin $(DESTDIR)$(PREFIX)/lib/systemd/user/libretickerd.service
	sed 's|@BINDIR@|$(BINDIR)|g' data/dbus/org.libreticker.Ticker1.service.in | \
		$(INSTALL) -D -m 644 /dev/stdin $(DESTDIR)$(DATADIR)/dbus-1/services/org.libreticker.Ticker1.service
	for p in $(PLUGIN_SOS); do \
		$(INSTALL) -D -m 755 $$p $(DESTDIR)$(PLUGINDIR)/$$(basename $$p); done
	cd docs && find . -name '*.org' -exec $(INSTALL) -D -m 644 {} $(DESTDIR)$(DATADIR)/doc/libreticker/{} \;
	@if [ -f $(TYPELIB_FILE) ]; then \
		$(INSTALL) -D -m 644 $(GIR_FILE) $(DESTDIR)$(GIRDIR)/$(notdir $(GIR_FILE)); \
		$(INSTALL) -D -m 644 $(TYPELIB_FILE) $(DESTDIR)$(TYPELIBDIR)/$(notdir $(TYPELIB_FILE)); \
	fi

uninstall:
	rm -f $(DESTDIR)$(BINDIR)/libreticker $(DESTDIR)$(BINDIR)/libreticker-tui $(DESTDIR)$(BINDIR)/libreticker-gtk \
	    $(DESTDIR)$(BINDIR)/libreticker-mcp $(DESTDIR)$(BINDIR)/libretickerd
	rm -f $(DESTDIR)$(PREFIX)/lib/systemd/user/libretickerd.service \
	    $(DESTDIR)$(DATADIR)/dbus-1/services/org.libreticker.Ticker1.service
	rm -f $(DESTDIR)$(LIBDIR)/$(LIB_NAME).a $(DESTDIR)$(LIBDIR)/$(LIB_NAME).so*
	rm -f $(DESTDIR)$(PKGCONFIGDIR)/$(PC_NAME).pc
	rm -rf $(DESTDIR)$(INCLUDEDIR)/$(LIB_NAME) $(DESTDIR)$(DATADIR)/doc/libreticker
	rm -f $(DESTDIR)$(GIRDIR)/$(notdir $(GIR_FILE)) $(DESTDIR)$(TYPELIBDIR)/$(notdir $(TYPELIB_FILE))

# ---------------------------------------------------------------------------
# Housekeeping
# ---------------------------------------------------------------------------

clean:
	rm -rf build

# distclean also cleans the vendored dependencies' build trees.
distclean: clean
	-$(MAKE) --no-print-directory -C $(LQL_DIR) clean
	-$(MAKE) --no-print-directory -C $(YAML_GLIB_DIR) clean
	-$(MAKE) --no-print-directory -C $(ORM_GLIB_DIR) clean
	-$(MAKE) --no-print-directory -C $(MCP_GLIB_DIR) clean
	-$(MAKE) --no-print-directory -C $(AI_GLIB_DIR) clean

list-packages:
	@echo $(FEDORA_PACKAGES)

show-config:
	@echo "version:     $(VERSION) ($(GIT_SHA))"
	@echo "build type:  $(BUILD_TYPE)$(if $(filter 1,$(SANITIZE)), + sanitizers)"
	@echo "output:      $(OUTDIR)"
	@echo "clients:     $(CLIENTS)"
	@echo "tui:         $(TUI)"
	@echo "gtk:         $(GTK)"
	@echo "charts:      $(CHARTS) (libreticker --format svg|png, the TUI's :export)"
	@echo "mcp:         $(MCP) (vendored mcp-glib)"
	@echo "chat:        yes (vendored ai-glib, CLI agents)"

help:
	@echo "libreticker $(VERSION)"
	@echo ""
	@echo "  make                 library and every client it can build ($(CLIENTS))"
	@echo "  make lib             $(LIB_NAME) (.a, .so) and $(PC_NAME).pc"
	@echo "  make cli|tui|gtk     one client"
	@echo "  make tests           build and run the hermetic test suite"
	@echo "  make test-live       opt-in tests against the real providers"
	@echo "  make GIR=1 gir       $(GIR_NAMESPACE)-$(API_VERSION).gir / .typelib"
	@echo "  make deps            rebuild the vendored dependencies"
	@echo "  make install         install (PREFIX=$(PREFIX))"
	@echo "  make list-packages   Fedora packages needed to build"
	@echo "  make show-config     the selected configuration"
	@echo "  make clean|distclean remove build trees"
	@echo ""
	@echo "  DEBUG=1 SANITIZE=1 V=1 TUI=auto|yes|no GTK=auto|yes|no"
