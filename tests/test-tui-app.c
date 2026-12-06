/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * test-tui-app.c - libreticker-tui without a terminal: the grid, drawing
 * results, the app's keys, pages and ':' commands, every page at every
 * size, and the binary's --snapshot and options.
 *
 * The app draws into a TickerTuiGrid; the tests read the grid as text.
 */

#include <string.h>
#include <sys/wait.h>

#include <glib/gstdio.h>

#include "../clients/tui/ticker-tui.h"
#include "support/ticker-test-support.h"

typedef struct
{
	gchar         *dir;
	TickerContext *context;
	TickerTuiApp  *app;
} Fixture;

static void
setup(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(TickerConfig) config = NULL;
	g_autofree gchar *path = NULL;

	(void)data;
	g_setenv("LIBRETICKER_DEMO_ANCHOR", "2026-12-02", TRUE);
	fixture->dir = g_dir_make_tmp("ticker-tui-XXXXXX", NULL);
	path = g_build_filename(fixture->dir, "config.yaml", NULL);
	config = ticker_config_load(path, NULL);
	ticker_config_set_database(config, ":memory:");
	ticker_config_set_demo(config, TRUE);
	fixture->context = ticker_context_new(config, NULL);
	g_assert_nonnull(fixture->context);
	fixture->app = ticker_tui_app_new(fixture->context, TRUE);
}

static void
teardown(
	Fixture       *fixture,
	gconstpointer  data
){
	(void)data;
	ticker_tui_app_free(fixture->app);
	g_clear_object(&fixture->context);
	/* nothing was written in it: the database is in memory */
	g_rmdir(fixture->dir);
	g_free(fixture->dir);
}

/* runs the loop until nothing is loading (or ten seconds) */
static void
settle(
	TickerTuiApp *app
){
	gint64 deadline = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;

	/* polled, never blocking: a card that never finishes fails, not hangs */
	while (ticker_tui_app_count_loading(app) > 0 && g_get_monotonic_time() < deadline)
		if (!g_main_context_iteration(NULL, FALSE))
			g_usleep(2000);
	while (g_main_context_iteration(NULL, FALSE))
		;
	g_assert_cmpuint(ticker_tui_app_count_loading(app), ==, 0);
}

/* the frame as text */
static gchar *
frame(
	TickerTuiApp *app,
	guint         width,
	guint         height
){
	g_autoptr(TickerTuiGrid) grid = ticker_tui_grid_new(width, height);

	ticker_tui_app_draw(app, grid);
	return ticker_tui_grid_to_text(grid);
}

static void
keys(
	TickerTuiApp *app,
	const gchar  *typed
){
	const gchar *p;

	for (p = typed; *p != '\0'; p = g_utf8_next_char(p))
		ticker_tui_app_key(app, g_utf8_get_char(p));
}

/* the fake Claude Code answers turns (make tests points the others at nothing) */
static void
use_fake_agent(
	Fixture *fixture
){
	g_autofree gchar *claude = g_build_filename(TICKER_TEST_SRCDIR, "fixtures", "chat", "fake-claude", NULL);
	g_autofree gchar *state = g_build_filename(fixture->dir, "state", NULL);

	g_setenv("LIBRETICKER_CHAT_CLAUDE_CODE", claude, TRUE);
	g_setenv("XDG_STATE_HOME", state, TRUE);
	if (g_getenv("TICKER_MCP") != NULL)
		g_setenv("LIBRETICKER_MCP", g_getenv("TICKER_MCP"), TRUE);
	g_unsetenv("FAKE_CLAUDE_LOG");
	g_unsetenv("FAKE_CLAUDE_MODE");
	g_unsetenv("FAKE_CLAUDE_TEXT");
}

/* ---------------------------------------------------------------------------
 * The grid
 * ------------------------------------------------------------------------- */

static void
test_grid(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(TickerTuiGrid) grid = ticker_tui_grid_new(10, 3);
	g_autofree gchar *text = NULL;
	g_autofree gchar *ansi = NULL;
	g_autofree gchar *fitted = NULL;
	g_autoptr(TickerTheme) theme = NULL;
	guint used;

	(void)data;
	/* clipped to the width given and to the grid */
	used = ticker_tui_grid_text(grid, 0, 0, 4, "abcdefgh", TICKER_TUI_STYLE_NORMAL, FALSE);
	g_assert_cmpuint(used, ==, 4);
	used = ticker_tui_grid_text(grid, 7, 1, -1, "abcdefgh", TICKER_TUI_STYLE_NORMAL, FALSE);
	g_assert_cmpuint(used, ==, 8);   /* counted, but only 3 cells exist */
	g_assert_cmpuint(ticker_tui_grid_text(grid, 0, 9, -1, "x", TICKER_TUI_STYLE_NORMAL, FALSE), ==, 0);
	g_assert_null(ticker_tui_grid_cell(grid, -1, 0));
	g_assert_null(ticker_tui_grid_cell(grid, 10, 0));
	/* a wide character takes two cells; one that does not fit is left out */
	used = ticker_tui_grid_text(grid, 0, 2, 3, "\xe6\x97\xa5\xe6\x9c\xac", TICKER_TUI_STYLE_NORMAL, FALSE);
	g_assert_cmpuint(used, ==, 2);
	g_assert_cmpuint(ticker_tui_grid_cell(grid, 1, 2)->glyph, ==, 0);
	text = ticker_tui_grid_to_text(grid);
	g_assert_cmpstr(text, ==, "abcd\n       abc\n\xe6\x97\xa5\n");

	g_assert_cmpuint(ticker_tui_text_width("a\xe6\x97\xa5" "b"), ==, 4);
	fitted = ticker_tui_fit("dividends", 5, TRUE);
	g_assert_cmpstr(fitted, ==, "divi\xe2\x80\xa6");
	g_clear_pointer(&fitted, g_free);
	fitted = ticker_tui_fit("KO", 5, TRUE);
	g_assert_cmpstr(fitted, ==, "KO");
	g_clear_pointer(&fitted, g_free);
	fitted = ticker_tui_fit("KO", 0, TRUE);
	g_assert_cmpstr(fitted, ==, "");
	g_clear_pointer(&fitted, g_free);
	fitted = ticker_tui_fit("dividends", 6, FALSE);
	g_assert_cmpstr(fitted, ==, "div...");
	g_clear_pointer(&fitted, g_free);
	fitted = ticker_tui_fit("dividends", 3, FALSE);
	g_assert_cmpstr(fitted, ==, "div");

	/* a box in ASCII; a box too small is nothing */
	ticker_tui_grid_clear(grid);
	ticker_tui_grid_box(grid, 0, 0, 4, 3, TICKER_TUI_STYLE_BORDER, FALSE);
	ticker_tui_grid_box(grid, 6, 0, 1, 1, TICKER_TUI_STYLE_BORDER, FALSE);
	g_clear_pointer(&text, g_free);
	text = ticker_tui_grid_to_text(grid);
	g_assert_cmpstr(text, ==, "+--+\n|  |\n+--+\n");

	theme = ticker_context_get_theme(fixture->context);
	ansi = ticker_tui_grid_to_ansi(grid, theme);
	g_assert_nonnull(strstr(ansi, "\033[0;38;2;"));
	g_assert_true(g_str_has_suffix(ansi, "\033[0m\n"));
}

/* ---------------------------------------------------------------------------
 * Drawing results
 * ------------------------------------------------------------------------- */

static LqlTable *
sample_table(
	void
){
	LqlTable *table = lql_table_new();
	const gchar *symbols[] = { "KO", "O", "MAIN" };
	const gdouble prices[] = { 70.2, 57.31, 58.7 };
	const gdouble changes[] = { -0.68, 1.5, 0 };
	guint i;

	lql_table_add_column(table, "symbol", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "price", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "change_pct", LQL_VALUE_TYPE_DOUBLE);
	for (i = 0; i < 3; i++) {
		LqlRecord *row = lql_record_new();

		lql_record_take(row, "symbol", lql_value_new_string(symbols[i]));
		lql_record_take(row, "price", lql_value_new_double(prices[i]));
		lql_record_take(row, "change_pct", lql_value_new_double(changes[i]));
		lql_table_take_row(table, row);
	}
	return table;
}

static void
test_draw_results(
	void
){
	g_autoptr(TickerTuiGrid) grid = ticker_tui_grid_new(60, 8);
	g_autoptr(LqlTable) table = sample_table();
	g_autoptr(TickerWidget) widget = ticker_widget_new("t.w", TICKER_WIDGET_KIND_TABLE, "x");
	g_autofree gchar *text = NULL;
	gchar **lines;

	/* a table: headings humanized, numbers right-aligned and formatted,
	 * changes coloured by sign */
	lql_record_take(widget->formats, "price", lql_value_new_string("money"));
	lql_record_take(widget->formats, "change_pct", lql_value_new_string("percent"));
	ticker_tui_draw_result(grid, 0, 0, 60, 8, table, TICKER_WIDGET_KIND_TABLE, widget, 0, TRUE);
	text = ticker_tui_grid_to_text(grid);
	lines = g_strsplit(text, "\n", -1);
	g_assert_nonnull(strstr(lines[0], "Symbol"));
	g_assert_nonnull(strstr(lines[0], "Change %"));
	g_assert_nonnull(strstr(lines[1], "$70.20"));
	g_assert_nonnull(strstr(lines[1], "-0.68%"));
	g_assert_cmpuint(ticker_tui_grid_cell(grid, (gint)(strstr(lines[1], "-0.68%") - lines[1]), 1)->style, ==,
		TICKER_TUI_STYLE_LOSS);
	g_assert_cmpuint(ticker_tui_grid_cell(grid, (gint)(strstr(lines[2], "1.50%") - lines[2]), 2)->style, ==,
		TICKER_TUI_STYLE_GAIN);
	g_strfreev(lines);

	/* scrolled past the first row: a position marker */
	ticker_tui_grid_clear(grid);
	ticker_tui_draw_result(grid, 0, 0, 60, 2, table, TICKER_WIDGET_KIND_TABLE, widget, 1, TRUE);
	g_clear_pointer(&text, g_free);
	text = ticker_tui_grid_to_text(grid);
	g_assert_nonnull(strstr(text, "2-2 of 3"));
	g_assert_nonnull(strstr(text, "O"));

	/* a stat: a tile a field */
	ticker_tui_grid_clear(grid);
	ticker_tui_draw_result(grid, 0, 0, 60, 6, table, TICKER_WIDGET_KIND_STAT, widget, 0, TRUE);
	g_clear_pointer(&text, g_free);
	text = ticker_tui_grid_to_text(grid);
	g_assert_nonnull(strstr(text, "Price"));
	g_assert_nonnull(strstr(text, "$70.20"));

	/* a chart without a chart stage says so; nothing when empty or tiny */
	ticker_tui_grid_clear(grid);
	ticker_tui_draw_result(grid, 0, 0, 60, 6, table, TICKER_WIDGET_KIND_CHART, widget, 0, TRUE);
	g_clear_pointer(&text, g_free);
	text = ticker_tui_grid_to_text(grid);
	g_assert_nonnull(strstr(text, "no chart stage"));
	ticker_tui_draw_result(grid, 0, 0, 0, 0, table, TICKER_WIDGET_KIND_TABLE, widget, 0, TRUE);
	ticker_tui_draw_result(grid, 58, 7, 60, 8, table, TICKER_WIDGET_KIND_TABLE, widget, 0, TRUE);

	/* an empty table */
	{
		g_autoptr(LqlTable) empty = lql_table_new();

		lql_table_add_column(empty, "symbol", LQL_VALUE_TYPE_STRING);
		ticker_tui_grid_clear(grid);
		ticker_tui_draw_result(grid, 0, 0, 60, 4, empty, TICKER_WIDGET_KIND_TABLE, NULL, 0, TRUE);
		g_clear_pointer(&text, g_free);
		text = ticker_tui_grid_to_text(grid);
		g_assert_nonnull(strstr(text, "nothing to show"));
	}

	/* a message wraps by words */
	ticker_tui_grid_clear(grid);
	ticker_tui_draw_message(grid, 0, 0, 12, 3, "one two three four five", TICKER_TUI_STYLE_NORMAL);
	g_clear_pointer(&text, g_free);
	text = ticker_tui_grid_to_text(grid);
	g_assert_true(g_str_has_prefix(text, "one two\nthree four\nfive\n"));
}

/* ---------------------------------------------------------------------------
 * The app
 * ------------------------------------------------------------------------- */

static void
test_pages(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autofree gchar *text = NULL;

	(void)data;
	/* the market overview first, its cards loaded */
	g_assert_cmpstr(ticker_tui_app_get_page(fixture->app), ==, "dashboard:overview");
	settle(fixture->app);
	text = frame(fixture->app, 160, 60);
	g_assert_nonnull(strstr(text, "Market pulse"));
	g_assert_nonnull(strstr(text, "Watchlist"));
	g_assert_nonnull(strstr(text, "SCHD, VYM"));   /* a list parameter, as typed */
	g_assert_null(strstr(text, "loading"));

	/* every page shows; an unknown one does not change it */
	g_assert_false(ticker_tui_app_show_page(fixture->app, "dashboard:nope"));
	g_assert_false(ticker_tui_app_show_page(fixture->app, "nope"));
	g_assert_cmpstr(ticker_tui_app_get_page(fixture->app), ==, "dashboard:overview");
	g_assert_true(ticker_tui_app_show_page(fixture->app, "dashboard:strategy-lab"));
	settle(fixture->app);
	g_clear_pointer(&text, g_free);
	text = frame(fixture->app, 160, 80);
	g_assert_nonnull(strstr(text, "Side by side"));
	g_assert_nonnull(strstr(text, "dividend-core"));

	/* keys: ] and [ step through pages, a digit opens one */
	keys(fixture->app, "]");
	g_assert_cmpstr(ticker_tui_app_get_page(fixture->app), !=, "dashboard:strategy-lab");
	keys(fixture->app, "1");
	g_assert_cmpstr(ticker_tui_app_get_page(fixture->app), ==, "dashboard:overview");
	keys(fixture->app, "?");
	g_assert_cmpstr(ticker_tui_app_get_page(fixture->app), ==, "help");
	g_clear_pointer(&text, g_free);
	text = frame(fixture->app, 100, 40);
	g_assert_nonnull(strstr(text, "The ':' line"));
	ticker_tui_app_key(fixture->app, TICKER_TUI_KEY_ESCAPE);
	g_assert_cmpstr(ticker_tui_app_get_page(fixture->app), ==, "dashboard:overview");
}

static void
test_cards(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autofree gchar *text = NULL;

	(void)data;
	settle(fixture->app);
	/* Enter zooms the focused card; l shows its LQL; Esc closes each */
	ticker_tui_app_key(fixture->app, TICKER_TUI_KEY_TAB);
	ticker_tui_app_key(fixture->app, TICKER_TUI_KEY_ENTER);
	text = frame(fixture->app, 120, 40);
	g_assert_nonnull(strstr(text, "Quote"));
	g_assert_null(strstr(text, "Market pulse"));
	ticker_tui_app_key(fixture->app, TICKER_TUI_KEY_ESCAPE);
	keys(fixture->app, "l");
	g_clear_pointer(&text, g_free);
	text = frame(fixture->app, 120, 40);
	g_assert_nonnull(strstr(text, "LQL (Esc closes)"));
	g_assert_nonnull(strstr(text, "quotes $symbol"));
	ticker_tui_app_key(fixture->app, TICKER_TUI_KEY_ESCAPE);
	g_clear_pointer(&text, g_free);
	text = frame(fixture->app, 120, 40);
	g_assert_null(strstr(text, "LQL (Esc closes)"));

	/* scrolling down and back; Shift+Tab wraps to the last card */
	keys(fixture->app, "jjjj");
	keys(fixture->app, "g");
	ticker_tui_app_key(fixture->app, TICKER_TUI_KEY_BACKTAB);
	ticker_tui_app_key(fixture->app, TICKER_TUI_KEY_BACKTAB);
	g_clear_pointer(&text, g_free);
	text = frame(fixture->app, 120, 40);
	g_assert_nonnull(text);

	/* a parameter changes what the cards show */
	ticker_tui_app_set_param(fixture->app, "symbols", "KO");
	settle(fixture->app);
	g_clear_pointer(&text, g_free);
	text = frame(fixture->app, 160, 60);
	g_assert_nonnull(strstr(text, "symbols: KO"));
	g_assert_null(strstr(text, "SCHD, VYM"));
	ticker_tui_app_set_param(fixture->app, "nope", "1");
	g_assert_nonnull(strstr(ticker_tui_app_get_status(fixture->app), "no parameter 'nope'"));

	/* themes cycle; a named one is taken, an unknown one is not */
	keys(fixture->app, "t");
	g_assert_true(ticker_tui_app_set_theme(fixture->app, "nord"));
	g_assert_cmpstr(ticker_tui_app_get_theme(fixture->app)->name, ==, "nord");
	g_assert_false(ticker_tui_app_set_theme(fixture->app, "nope"));
}

static void
test_command_line(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autofree gchar *text = NULL;

	(void)data;
	settle(fixture->app);
	/* ':' then a command: its table on the result page */
	keys(fixture->app, ":quote get KO O");
	text = frame(fixture->app, 100, 30);
	g_assert_nonnull(strstr(text, ":quote get KO O"));
	ticker_tui_app_key(fixture->app, TICKER_TUI_KEY_ENTER);
	settle(fixture->app);
	g_assert_cmpstr(ticker_tui_app_get_page(fixture->app), ==, "result");
	g_clear_pointer(&text, g_free);
	text = frame(fixture->app, 120, 30);
	g_assert_nonnull(strstr(text, "quote get KO O"));
	/* a command's table has no widget formats: plain numbers */
	g_assert_nonnull(strstr(text, "70.2"));
	/* Esc goes back */
	ticker_tui_app_key(fixture->app, TICKER_TUI_KEY_ESCAPE);
	g_assert_cmpstr(ticker_tui_app_get_page(fixture->app), ==, "dashboard:overview");

	/* the TUI's own: page, param, theme */
	ticker_tui_app_run_command(fixture->app, "page dashboard:income");
	g_assert_cmpstr(ticker_tui_app_get_page(fixture->app), ==, "dashboard:income");
	ticker_tui_app_run_command(fixture->app, "page nowhere");
	g_assert_nonnull(strstr(ticker_tui_app_get_status(fixture->app), "no page 'nowhere'"));
	ticker_tui_app_run_command(fixture->app, "theme dracula");
	g_assert_cmpstr(ticker_tui_app_get_theme(fixture->app)->name, ==, "dracula");
	ticker_tui_app_run_command(fixture->app, "param symbols");
	g_assert_nonnull(strstr(ticker_tui_app_get_status(fixture->app), "NAME=VALUE"));

	/* help: the overview, a command's arguments */
	ticker_tui_app_run_command(fixture->app, "help quote get");
	g_assert_cmpstr(ticker_tui_app_get_page(fixture->app), ==, "result");
	g_clear_pointer(&text, g_free);
	text = frame(fixture->app, 120, 40);
	g_assert_nonnull(strstr(text, "Usage: libreticker quote get"));
	ticker_tui_app_run_command(fixture->app, "dividends");
	g_assert_cmpstr(ticker_tui_app_get_page(fixture->app), ==, "result");
	g_clear_pointer(&text, g_free);
	text = frame(fixture->app, 120, 40);
	g_assert_nonnull(strstr(text, "Usage: libreticker dividends COMMAND"));

	/* mistakes go to the status line */
	ticker_tui_app_run_command(fixture->app, "nonsense words");
	g_assert_nonnull(strstr(ticker_tui_app_get_status(fixture->app), "not a command"));
	ticker_tui_app_run_command(fixture->app, "quote get 'unclosed");
	g_assert_nonnull(strstr(ticker_tui_app_get_status(fixture->app), "cannot read"));
	ticker_tui_app_run_command(fixture->app, "watchlist delete Nope");
	settle(fixture->app);
	g_assert_nonnull(ticker_tui_app_get_status(fixture->app));
	/* a one-line answer is a status: --yes confirms */
	ticker_tui_app_run_command(fixture->app, "watchlist add Mine KO");
	settle(fixture->app);
	g_assert_nonnull(strstr(ticker_tui_app_get_status(fixture->app), "watching 1 symbol"));
	ticker_tui_app_run_command(fixture->app, "watchlist delete Mine");
	settle(fixture->app);
	g_assert_nonnull(strstr(ticker_tui_app_get_status(fixture->app), "--yes"));
	ticker_tui_app_run_command(fixture->app, "watchlist delete Mine --yes");
	settle(fixture->app);
	g_assert_nonnull(strstr(ticker_tui_app_get_status(fixture->app), "deleted"));

	/* editing: history (what was typed on the ':' line), Ctrl+W, Esc
	 * cancels; blank does nothing */
	keys(fixture->app, ":");
	ticker_tui_app_key(fixture->app, TICKER_TUI_KEY_UP);
	g_clear_pointer(&text, g_free);
	text = frame(fixture->app, 120, 30);
	g_assert_nonnull(strstr(text, ":quote get KO O"));
	ticker_tui_app_key(fixture->app, TICKER_TUI_KEY_UP);
	ticker_tui_app_key(fixture->app, TICKER_TUI_KEY_DOWN);
	ticker_tui_app_key(fixture->app, TICKER_TUI_KEY_DOWN);
	ticker_tui_app_key(fixture->app, TICKER_TUI_KEY_CTRL_W);
	ticker_tui_app_key(fixture->app, TICKER_TUI_KEY_ESCAPE);
	keys(fixture->app, ":   ");
	ticker_tui_app_key(fixture->app, TICKER_TUI_KEY_ENTER);

	/* :q quits */
	g_assert_false(ticker_tui_app_wants_quit(fixture->app));
	ticker_tui_app_run_command(fixture->app, "q");
	g_assert_true(ticker_tui_app_wants_quit(fixture->app));
}

static void
test_query_page(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autofree gchar *text = NULL;
	guint i;

	(void)data;
	keys(fixture->app, "/");
	g_assert_cmpstr(ticker_tui_app_get_page(fixture->app), ==, "query");
	/* typed keys edit the query: replace it with a chart */
	ticker_tui_app_key(fixture->app, TICKER_TUI_KEY_END);
	ticker_tui_app_key(fixture->app, TICKER_TUI_KEY_CTRL_U);
	keys(fixture->app, "history \"KO\", from: \"-1y\" | chart line, x: date, y: close");
	ticker_tui_app_key(fixture->app, TICKER_TUI_KEY_ENTER);
	settle(fixture->app);
	text = frame(fixture->app, 120, 30);
	g_assert_nonnull(strstr(text, "> history"));
	/* a chart is drawn: axis characters below the editor */
	g_assert_nonnull(strstr(text, "\xe2\x94\x82") != NULL ? text : NULL);
	/* a bad query shows its error */
	ticker_tui_app_key(fixture->app, TICKER_TUI_KEY_CTRL_U);
	keys(fixture->app, "nosuchsource");
	ticker_tui_app_key(fixture->app, TICKER_TUI_KEY_ENTER);
	settle(fixture->app);
	g_clear_pointer(&text, g_free);
	text = frame(fixture->app, 120, 30);
	g_assert_nonnull(strstr(text, "nosuchsource"));
	/* backspace and arrows edit, never crash at the ends */
	for (i = 0; i < 40; i++)
		ticker_tui_app_key(fixture->app, TICKER_TUI_KEY_BACKSPACE);
	ticker_tui_app_key(fixture->app, TICKER_TUI_KEY_LEFT);
	ticker_tui_app_key(fixture->app, TICKER_TUI_KEY_DELETE);
	ticker_tui_app_key(fixture->app, TICKER_TUI_KEY_RIGHT);
	ticker_tui_app_key(fixture->app, TICKER_TUI_KEY_ESCAPE);
	g_assert_cmpstr(ticker_tui_app_get_page(fixture->app), ==, "dashboard:overview");
}

/* the size in a PNG file's IHDR chunk */
static void
png_file_size(
	const gchar *path,
	guint       *width,
	guint       *height
){
	g_autofree guint8 *data = NULL;
	gsize length;

	g_assert_true(g_file_get_contents(path, (gchar **)&data, &length, NULL));
	g_assert_cmpuint(length, >, 24);
	g_assert_cmpmem(data, 8, "\x89PNG\r\n\x1a\n", 8);
	*width = ((guint)data[16] << 24) | ((guint)data[17] << 16) | ((guint)data[18] << 8) | data[19];
	*height = ((guint)data[20] << 24) | ((guint)data[21] << 16) | ((guint)data[22] << 8) | data[23];
}

/* runs ':export ARGS', FILE being NAME in the fixture's directory */
static void
export(
	Fixture     *fixture,
	const gchar *name,
	const gchar *options
){
	g_autofree gchar *path = g_build_filename(fixture->dir, name, NULL);
	g_autofree gchar *line = g_strdup_printf("export '%s' %s", path, options != NULL ? options : "");

	ticker_tui_app_run_command(fixture->app, line);
}

/* ':export': what is shown, as PNG or SVG */
static void
test_export(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autofree gchar *png = g_build_filename(fixture->dir, "shown.png", NULL);
	g_autofree gchar *svg = g_build_filename(fixture->dir, "shown.svg", NULL);
	g_autofree gchar *text = NULL;
	guint width;
	guint height;

	(void)data;
	/* cards still loading are not drawn half done */
	export(fixture, "shown.png", NULL);
	if (strstr(ticker_tui_app_get_status(fixture->app), "built without charts") != NULL) {
		g_test_skip("built with CHARTS=no");
		return;
	}
	g_assert_nonnull(strstr(ticker_tui_app_get_status(fixture->app), "still loading"));
	g_assert_false(g_file_test(png, G_FILE_TEST_EXISTS));
	settle(fixture->app);

	/* the dashboard from its loaded cards: 1600 wide by default */
	export(fixture, "shown.png", NULL);
	g_assert_nonnull(strstr(ticker_tui_app_get_status(fixture->app), "wrote "));
	png_file_size(png, &width, &height);
	g_assert_cmpuint(width, ==, 1600);
	g_assert_cmpuint(height, >, 500);
	/* --size and --theme, both spellings; the theme is the one shown by default */
	export(fixture, "shown.png", "--size 1000x1400");
	png_file_size(png, &width, &height);
	g_assert_cmpuint(width, ==, 1000);
	g_assert_cmpuint(height, ==, 1400);
	ticker_tui_app_run_command(fixture->app, "theme catppuccin-latte");
	export(fixture, "shown.svg", NULL);
	g_assert_true(g_file_get_contents(svg, &text, NULL, NULL));
	g_assert_nonnull(strstr(text, ">Market</text>"));
	g_assert_nonnull(strstr(text, "#eff1f5"));
	g_clear_pointer(&text, g_free);
	export(fixture, "shown.svg", "--theme=nord");
	g_assert_true(g_file_get_contents(svg, &text, NULL, NULL));
	g_assert_null(strstr(text, "#eff1f5"));
	g_clear_pointer(&text, g_free);

	/* a zoomed card alone */
	ticker_tui_app_key(fixture->app, TICKER_TUI_KEY_ENTER);
	export(fixture, "shown.svg", NULL);
	g_assert_nonnull(strstr(ticker_tui_app_get_status(fixture->app), "wrote "));
	g_assert_true(g_file_get_contents(svg, &text, NULL, NULL));
	g_assert_null(strstr(text, ">Market</text>"));
	g_clear_pointer(&text, g_free);
	ticker_tui_app_key(fixture->app, TICKER_TUI_KEY_ESCAPE);

	/* mistakes say what export takes, and write nothing */
	ticker_tui_app_run_command(fixture->app, "export");
	g_assert_nonnull(strstr(ticker_tui_app_get_status(fixture->app), ".png or .svg"));
	export(fixture, "shown.txt", NULL);
	g_assert_nonnull(strstr(ticker_tui_app_get_status(fixture->app), ".png or .svg"));
	export(fixture, "a.png", "b.png");
	g_assert_nonnull(strstr(ticker_tui_app_get_status(fixture->app), "one FILE"));
	export(fixture, "a.png", "--size 10x10");
	g_assert_nonnull(strstr(ticker_tui_app_get_status(fixture->app), "--size"));
	export(fixture, "a.png", "--size");
	g_assert_nonnull(strstr(ticker_tui_app_get_status(fixture->app), "export takes"));
	export(fixture, "a.png", "--sizes 800x600");
	g_assert_nonnull(strstr(ticker_tui_app_get_status(fixture->app), "export takes"));
	export(fixture, "a.png", "--theme no-such-theme");
	g_assert_nonnull(strstr(ticker_tui_app_get_status(fixture->app), "no theme 'no-such-theme'"));
	ticker_tui_app_run_command(fixture->app, "export /nonexistent-dir/x.png");
	g_assert_nonnull(ticker_tui_app_get_status(fixture->app));
	g_assert_null(strstr(ticker_tui_app_get_status(fixture->app), "wrote"));

	/* the Query page's chart, once run */
	keys(fixture->app, "/");
	ticker_tui_app_key(fixture->app, TICKER_TUI_KEY_END);
	ticker_tui_app_key(fixture->app, TICKER_TUI_KEY_CTRL_U);
	export(fixture, "q.svg", NULL);
	g_assert_nonnull(strstr(ticker_tui_app_get_status(fixture->app), "run the query first"));
	keys(fixture->app, "history \"KO\", from: \"-1y\" | chart line, x: date, y: close");
	ticker_tui_app_key(fixture->app, TICKER_TUI_KEY_ENTER);
	settle(fixture->app);
	export(fixture, "shown.svg", NULL);
	g_assert_true(g_file_get_contents(svg, &text, NULL, NULL));
	g_assert_nonnull(strstr(text, "lql-chart"));
	g_clear_pointer(&text, g_free);
	ticker_tui_app_key(fixture->app, TICKER_TUI_KEY_ESCAPE);

	/* a ':' answer: a dashboard run draws, a table without a chart says so */
	ticker_tui_app_run_command(fixture->app, "dashboard run income");
	settle(fixture->app);
	g_assert_cmpstr(ticker_tui_app_get_page(fixture->app), ==, "result");
	export(fixture, "shown.png", NULL);
	g_assert_nonnull(strstr(ticker_tui_app_get_status(fixture->app), "wrote "));
	png_file_size(png, &width, &height);
	g_assert_cmpuint(width, ==, 1600);
	ticker_tui_app_run_command(fixture->app, "quote get KO");
	settle(fixture->app);
	export(fixture, "shown.png", NULL);
	g_assert_nonnull(strstr(ticker_tui_app_get_status(fixture->app), "no chart"));

	/* pages with nothing to draw */
	ticker_tui_app_run_command(fixture->app, "page help");
	export(fixture, "shown.png", NULL);
	g_assert_nonnull(strstr(ticker_tui_app_get_status(fixture->app), "nothing to export"));

	g_assert_cmpint(g_remove(png), ==, 0);
	g_assert_cmpint(g_remove(svg), ==, 0);
}

/* every page at tiny, odd and huge sizes, in Unicode and ASCII */
static void
test_sizes(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autoptr(GPtrArray) dashboards = ticker_context_list_dashboards(fixture->context);
	const guint sizes[][2] = { { 1, 1 }, { 20, 5 }, { 37, 11 }, { 80, 24 }, { 200, 70 }, { 400, 120 } };
	g_autoptr(GPtrArray) pages = g_ptr_array_new_with_free_func(g_free);
	TickerTuiApp *ascii;
	guint p;
	guint s;

	(void)data;
	for (p = 0; p < dashboards->len; p++)
		g_ptr_array_add(pages, g_strdup_printf("dashboard:%s", ((TickerDashboard *)g_ptr_array_index(dashboards, p))->id));
	g_ptr_array_add(pages, g_strdup("query"));
	g_ptr_array_add(pages, g_strdup("help"));
	ascii = ticker_tui_app_new(fixture->context, FALSE);
	for (p = 0; p < pages->len; p++) {
		g_assert_true(ticker_tui_app_show_page(fixture->app, g_ptr_array_index(pages, p)));
		g_assert_true(ticker_tui_app_show_page(ascii, g_ptr_array_index(pages, p)));
		settle(fixture->app);
		settle(ascii);
		for (s = 0; s < G_N_ELEMENTS(sizes); s++) {
			g_autofree gchar *text = frame(fixture->app, sizes[s][0], sizes[s][1]);
			g_autofree gchar *plain = frame(ascii, sizes[s][0], sizes[s][1]);
			const gchar *c;

			g_assert_nonnull(text);
			/* ASCII mode draws nothing but ASCII (the data aside, which is ASCII here) */
			for (c = plain; *c != '\0'; c++)
				if ((guchar)*c >= 0x80)
					g_error("page %s at %ux%u: a non-ASCII character in ASCII mode: %s",
						(gchar *)g_ptr_array_index(pages, p), sizes[s][0], sizes[s][1], c);
		}
	}
	ticker_tui_app_free(ascii);
}

/* answers arriving after the app is gone are dropped */
static void
test_late_answers(
	Fixture       *fixture,
	gconstpointer  data
){
	TickerTuiApp *app;
	guint i;

	(void)data;
	app = ticker_tui_app_new(fixture->context, TRUE);
	ticker_tui_app_show_page(app, "dashboard:income");
	ticker_tui_app_run_command(app, "quote get KO");
	ticker_tui_app_free(app);
	for (i = 0; i < 200 && g_main_context_iteration(NULL, FALSE); i++)
		;
	/* still alive: run the loop a while longer */
	for (i = 0; i < 50; i++)
		g_main_context_iteration(NULL, FALSE);
}

/* ---------------------------------------------------------------------------
 * The binary
 * ------------------------------------------------------------------------- */

typedef struct
{
	gchar *out;
	gchar *err;
	gint   status;
} Run;

static Run
tui(
	const gchar *first,
	...
){
	const gchar *binary = g_getenv("TICKER_TUI");
	g_autoptr(GPtrArray) argv = g_ptr_array_new();
	g_auto(GStrv) env = g_get_environ();
	g_autoptr(GError) error = NULL;
	va_list args;
	const gchar *arg;
	gint wait_status;
	Run run = { NULL, NULL, -1 };

	g_ptr_array_add(argv, (gpointer)binary);
	g_ptr_array_add(argv, (gpointer)"--database");
	g_ptr_array_add(argv, (gpointer)":memory:");
	va_start(args, first);
	for (arg = first; arg != NULL; arg = va_arg(args, const gchar *))
		g_ptr_array_add(argv, (gpointer)arg);
	va_end(args);
	g_ptr_array_add(argv, NULL);
	env = g_environ_setenv(env, "LIBRETICKER_DEMO_ANCHOR", "2026-12-02", TRUE);
	g_assert_true(g_spawn_sync(NULL, (gchar **)argv->pdata, env, G_SPAWN_STDIN_FROM_DEV_NULL, NULL, NULL, &run.out,
		&run.err, &wait_status, &error));
	g_assert_no_error(error);
	run.status = WIFEXITED(wait_status) ? WEXITSTATUS(wait_status) : -1;
	return run;
}

static void
run_clear(
	Run *run
){
	g_free(run->out);
	g_free(run->err);
}

static void
test_binary(
	void
){
	Run run;

	if (g_getenv("TICKER_TUI") == NULL || !g_file_test(g_getenv("TICKER_TUI"), G_FILE_TEST_IS_EXECUTABLE)) {
		g_test_skip("libreticker-tui was not built (TICKER_TUI)");
		return;
	}
	run = tui("--help", NULL);
	g_assert_cmpint(run.status, ==, 0);
	g_assert_nonnull(strstr(run.out, "Examples:"));
	run_clear(&run);
	run = tui("--version", NULL);
	g_assert_true(g_str_has_prefix(run.out, "libreticker-tui "));
	run_clear(&run);
	run = tui("--license", NULL);
	g_assert_nonnull(strstr(run.out, "Affero"));
	run_clear(&run);
	run = tui("--bogus", NULL);
	g_assert_cmpint(run.status, ==, 2);
	run_clear(&run);
	run = tui("extra", NULL);
	g_assert_cmpint(run.status, ==, 2);
	run_clear(&run);
	/* without a terminal and without --snapshot: refused, not hung */
	run = tui("--demo", NULL);
	g_assert_cmpint(run.status, ==, 2);
	g_assert_nonnull(strstr(run.err, "needs a terminal"));
	run_clear(&run);
	run = tui("--demo", "--snapshot", "-", "--size", "5x5", NULL);
	g_assert_cmpint(run.status, ==, 2);
	run_clear(&run);

	/* a snapshot to standard output, as text and in colour */
	run = tui("--demo", "--page", "dashboard:instrument", "--param", "symbol=KO", "--snapshot", "-", "--size",
		"160x50", NULL);
	g_assert_cmpint(run.status, ==, 0);
	g_assert_nonnull(strstr(run.out, "Instrument"));
	g_assert_nonnull(strstr(run.out, "symbol: KO"));
	g_assert_cmpstr(run.err, ==, "");
	run_clear(&run);
	run = tui("--demo", "--ansi", "--ascii", "--theme", "nord", "--snapshot", "-", "--size", "100x30", NULL);
	g_assert_cmpint(run.status, ==, 0);
	g_assert_nonnull(strstr(run.out, "\033["));
	run_clear(&run);
	/* a ':' command first; an unknown page and theme are warned about */
	run = tui("--demo", "--command", "quote get KO", "--snapshot", "-", NULL);
	g_assert_cmpint(run.status, ==, 0);
	g_assert_nonnull(strstr(run.out, "quote get KO"));
	run_clear(&run);
	run = tui("--demo", "--page", "nowhere", "--theme", "nope", "--snapshot", "-", NULL);
	g_assert_cmpint(run.status, ==, 0);
	g_assert_nonnull(strstr(run.err, "no page 'nowhere'"));
	g_assert_nonnull(strstr(run.err, "no theme 'nope'"));
	run_clear(&run);
}

#define ADD(path, func) g_test_add(path, Fixture, NULL, setup, func, teardown)

/* the chat page: typing, sending, the answer, ':chat' lines, sessions */
static void
test_chat_page(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autofree gchar *text = NULL;

	(void)data;
	use_fake_agent(fixture);
	g_assert_true(ticker_tui_app_show_page(fixture->app, "dashboard:overview"));
	settle(fixture->app);
	g_assert_true(ticker_tui_app_show_page(fixture->app, "chat"));
	text = frame(fixture->app, 120, 40);
	g_assert_nonnull(strstr(text, "No messages yet"));
	g_assert_nonnull(strstr(text, " Chat"));
	g_clear_pointer(&text, g_free);

	/* typed letters (q, ':' and all) go to the input; Esc clears it */
	keys(fixture->app, "q: and more");
	g_assert_false(ticker_tui_app_wants_quit(fixture->app));
	text = frame(fixture->app, 120, 40);
	g_assert_nonnull(strstr(text, "> q: and more"));
	g_clear_pointer(&text, g_free);
	ticker_tui_app_key(fixture->app, TICKER_TUI_KEY_ESCAPE);
	text = frame(fixture->app, 120, 40);
	g_assert_null(strstr(text, "q: and more"));
	g_assert_true(g_strcmp0(ticker_tui_app_get_page(fixture->app), "chat") == 0);
	g_clear_pointer(&text, g_free);

	/* the first message makes its session; the answer comes back */
	keys(fixture->app, "What does KO yield?");
	ticker_tui_app_key(fixture->app, TICKER_TUI_KEY_ENTER);
	settle(fixture->app);
	text = frame(fixture->app, 120, 40);
	g_assert_nonnull(strstr(text, "What does KO yield?"));
	g_assert_nonnull(strstr(text, "KO yields 2.9%."));
	g_assert_nonnull(strstr(text, "dividends_summary"));
	g_assert_nonnull(strstr(text, "$0.0123"));
	g_assert_nonnull(strstr(text, "may read"));
	g_clear_pointer(&text, g_free);

	/* ':chat' lines act on the session shown */
	ticker_tui_app_run_command(fixture->app, "chat permission changes");
	settle(fixture->app);
	text = frame(fixture->app, 120, 40);
	g_assert_nonnull(strstr(text, "may changes"));
	g_clear_pointer(&text, g_free);
	ticker_tui_app_run_command(fixture->app, "chat permission root");
	settle(fixture->app);
	g_assert_nonnull(strstr(ticker_tui_app_get_status(fixture->app), "read, changes or all"));
	ticker_tui_app_run_command(fixture->app, "chat attach /nonexistent/pic.png");
	g_assert_nonnull(ticker_tui_app_get_status(fixture->app));
	ticker_tui_app_run_command(fixture->app, "chat delete");
	g_assert_nonnull(strstr(ticker_tui_app_get_status(fixture->app), "--yes"));
	ticker_tui_app_run_command(fixture->app, "chat rename Income ideas");
	settle(fixture->app);
	text = frame(fixture->app, 120, 40);
	g_assert_nonnull(strstr(text, "Income ideas"));
	g_clear_pointer(&text, g_free);

	/* another session; Up and Down move between them */
	ticker_tui_app_run_command(fixture->app, "chat new");
	settle(fixture->app);
	text = frame(fixture->app, 120, 40);
	g_assert_nonnull(strstr(text, "New chat"));
	g_assert_nonnull(strstr(text, "No messages yet"));
	g_clear_pointer(&text, g_free);
	ticker_tui_app_key(fixture->app, TICKER_TUI_KEY_DOWN);
	text = frame(fixture->app, 120, 40);
	g_assert_nonnull(strstr(text, "KO yields 2.9%."));
	g_clear_pointer(&text, g_free);

	/* narrow: no session list; plain characters; very long text wraps */
	{
		g_autofree gchar *long_text = g_strnfill(900, 'x');
		g_autofree gchar *line = g_strdup_printf("send=%s", long_text);

		g_setenv("FAKE_CLAUDE_TEXT", long_text, TRUE);
		ticker_tui_app_set_param(fixture->app, "send", long_text);
		settle(fixture->app);
		g_unsetenv("FAKE_CLAUDE_TEXT");
		text = frame(fixture->app, 60, 30);
		g_assert_null(strstr(text, "CHATS"));
		g_assert_nonnull(strstr(text, "xxxxxxxxxx"));
		(void)line;
	}

	/* Esc with nothing typed and nothing running: back to the dashboard */
	ticker_tui_app_key(fixture->app, TICKER_TUI_KEY_ESCAPE);
	g_assert_cmpstr(ticker_tui_app_get_page(fixture->app), ==, "dashboard:overview");
}

/* a turn caught answering, stopped with Esc */
static void
test_chat_stop(
	Fixture       *fixture,
	gconstpointer  data
){
	g_autofree gchar *text = NULL;
	gint64 deadline;

	(void)data;
	use_fake_agent(fixture);
	g_setenv("FAKE_CLAUDE_MODE", "slow", TRUE);
	g_setenv("FAKE_CLAUDE_SLEEP", "20", TRUE);
	g_assert_true(ticker_tui_app_show_page(fixture->app, "chat"));
	ticker_tui_app_set_param(fixture->app, "send", "How far has Bridge drifted?");
	/* until the tool's answer has streamed in */
	deadline = g_get_monotonic_time() + 15 * G_USEC_PER_SEC;
	do {
		g_main_context_iteration(NULL, FALSE);
		g_usleep(5000);
		g_free(text);
		text = frame(fixture->app, 120, 40);
	} while (strstr(text, "drift +6.2") == NULL && g_get_monotonic_time() < deadline);
	g_assert_nonnull(strstr(text, "answering"));
	g_assert_nonnull(strstr(text, "portfolio_drift"));
	g_assert_cmpuint(ticker_tui_app_count_loading(fixture->app), >=, 1);
	ticker_tui_app_key(fixture->app, TICKER_TUI_KEY_ESCAPE);
	g_unsetenv("FAKE_CLAUDE_MODE");
	g_unsetenv("FAKE_CLAUDE_SLEEP");
	settle(fixture->app);
	g_free(text);
	text = frame(fixture->app, 120, 40);
	g_assert_nonnull(strstr(text, "Stopped."));
	g_assert_cmpstr(ticker_tui_app_get_page(fixture->app), ==, "chat");
}

int
main(
	int    argc,
	char **argv
){
	g_test_init(&argc, &argv, NULL);

	ADD("/tui/grid", test_grid);
	g_test_add_func("/tui/draw-results", test_draw_results);
	ADD("/tui/pages", test_pages);
	ADD("/tui/cards", test_cards);
	ADD("/tui/command-line", test_command_line);
	ADD("/tui/query-page", test_query_page);
	ADD("/tui/export", test_export);
	ADD("/tui/sizes", test_sizes);
	ADD("/tui/late-answers", test_late_answers);
	g_test_add_func("/tui/binary", test_binary);
	g_test_add("/tui/chat", Fixture, NULL, setup, test_chat_page, teardown);
	g_test_add("/tui/chat-stop", Fixture, NULL, setup, test_chat_stop, teardown);
	return g_test_run();
}
