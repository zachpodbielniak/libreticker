/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * main.c - libreticker-tui: dashboards, queries and every command in a
 * terminal.
 *
 *   libreticker-tui [--page PAGE] [--param NAME=VALUE ...] [--theme NAME]
 *   libreticker-tui --snapshot FILE [--size 120x40] [--ansi] ...
 *
 * With --snapshot it draws one frame -- once every card has finished --
 * into FILE ("-": standard output) as text, with --ansi in colour, and
 * exits: no terminal needed.
 */

#include <locale.h>
#include <stdio.h>
#include <string.h>

#include "ticker-tui.h"
#include "ticker-tui-term.h"
#include "chart/lql-chart-text.h"

#define LICENSE_TEXT \
	"libreticker-tui is part of libreticker.\n" \
	"\n" \
	"This program is free software: you can redistribute it and/or modify it under the\n" \
	"terms of the GNU Affero General Public License as published by the Free Software\n" \
	"Foundation, either version 3 of the License, or (at your option) any later version.\n" \
	"\n" \
	"This program is distributed in the hope that it will be useful, but WITHOUT ANY\n" \
	"WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A\n" \
	"PARTICULAR PURPOSE. See the GNU Affero General Public License for more details.\n" \
	"\n" \
	"You should have received a copy of the GNU Affero General Public License along with this\n" \
	"program. If not, see <https://www.gnu.org/licenses/>.\n"

#define EXAMPLES \
	"Examples:\n" \
	"  libreticker-tui\n" \
	"  libreticker-tui --page dashboard:income --theme nord\n" \
	"  libreticker-tui --page dashboard:instrument --param symbol=VICI\n" \
	"  libreticker-tui --demo --page dashboard:strategy-lab --snapshot - --size 160x50\n" \
	"  libreticker-tui --demo --snapshot market.txt --ansi\n" \
	"\n" \
	"In the TUI: ? help, : a command line (any libreticker command), / the Query page, q quit.\n"

static gboolean opt_version = FALSE;
static gboolean opt_license = FALSE;
static gboolean opt_demo = FALSE;
static gboolean opt_no_demo = FALSE;
static gboolean opt_ansi = FALSE;
static gboolean opt_ascii = FALSE;
static gchar *opt_page = NULL;
static gchar *opt_theme = NULL;
static gchar *opt_database = NULL;
static gchar *opt_config = NULL;
static gchar *opt_snapshot = NULL;
static gchar *opt_size = NULL;
static gchar **opt_params = NULL;
static gchar **opt_commands = NULL;

static GOptionEntry option_entries[] = {
	{ "version", 'V', 0, G_OPTION_ARG_NONE, &opt_version, "Print the version and exit", NULL },
	{ "license", 0, 0, G_OPTION_ARG_NONE, &opt_license, "Print the license (AGPL-3.0-or-later) and exit", NULL },
	{ "page", 0, 0, G_OPTION_ARG_STRING, &opt_page, "Open this page: dashboard:ID, query or help", "PAGE" },
	{ "param", 0, 0, G_OPTION_ARG_STRING_ARRAY, &opt_params,
	  "Set a parameter of the dashboard opened (repeatable)", "NAME=VALUE" },
	{ "command", 0, 0, G_OPTION_ARG_STRING_ARRAY, &opt_commands,
	  "Run a ':' command first, e.g. \"quote get KO\" (repeatable)", "LINE" },
	{ "theme", 0, 0, G_OPTION_ARG_STRING, &opt_theme, "Use this colour theme", "NAME" },
	{ "database", 0, 0, G_OPTION_ARG_FILENAME, &opt_database, "Use this database", "FILE" },
	{ "config", 0, 0, G_OPTION_ARG_FILENAME, &opt_config, "Read this configuration file", "FILE" },
	{ "demo", 0, 0, G_OPTION_ARG_NONE, &opt_demo, "Serve the synthetic demo market first", NULL },
	{ "no-demo", 0, 0, G_OPTION_ARG_NONE, &opt_no_demo, "Do not serve the demo market", NULL },
	{ "snapshot", 0, 0, G_OPTION_ARG_FILENAME, &opt_snapshot,
	  "Draw one frame into FILE ('-': standard output) once loaded, and exit", "FILE" },
	{ "size", 0, 0, G_OPTION_ARG_STRING, &opt_size, "The snapshot's size, COLUMNSxROWS (default 120x40)", "SIZE" },
	{ "ansi", 0, 0, G_OPTION_ARG_NONE, &opt_ansi, "Write the snapshot in colour (ANSI escapes)", NULL },
	{ "ascii", 0, 0, G_OPTION_ARG_NONE, &opt_ascii, "Draw with ASCII only (no box or block characters)", NULL },
	{ NULL, 0, 0, 0, NULL, NULL, NULL }
};

typedef struct
{
	TickerTuiApp *app;
	GMainLoop    *loop;
	guint         settled;
	guint         checks;
} Snapshot;

/* waits until nothing is loading, twice in a row, or a minute */
static gboolean
check_loaded(
	gpointer user_data
){
	Snapshot *shot = user_data;

	shot->checks++;
	if (ticker_tui_app_count_loading(shot->app) == 0)
		shot->settled++;
	else
		shot->settled = 0;
	if (shot->settled >= 2 || shot->checks >= 600) {
		if (shot->checks >= 600)
			g_printerr("libreticker-tui: some cards did not finish loading in a minute\n");
		g_main_loop_quit(shot->loop);
		return G_SOURCE_REMOVE;
	}
	return G_SOURCE_CONTINUE;
}

static gint
snapshot(
	TickerTuiApp *app
){
	g_autoptr(TickerTuiGrid) grid = NULL;
	g_autofree gchar *text = NULL;
	g_autoptr(GError) error = NULL;
	Snapshot shot;
	gint width = 120;
	gint height = 40;

	if (opt_size != NULL && (sscanf(opt_size, "%dx%d", &width, &height) != 2 || width < 20 || height < 5 ||
	                         width > 1000 || height > 500)) {
		g_printerr("libreticker-tui: --size takes COLUMNSxROWS, from 20x5 to 1000x500, not '%s'\n", opt_size);
		return 2;
	}
	shot.app = app;
	shot.loop = g_main_loop_new(NULL, FALSE);
	shot.settled = 0;
	shot.checks = 0;
	g_timeout_add(100, check_loaded, &shot);
	g_main_loop_run(shot.loop);
	g_main_loop_unref(shot.loop);

	grid = ticker_tui_grid_new((guint)width, (guint)height);
	ticker_tui_app_draw(app, grid);
	text = opt_ansi ? ticker_tui_grid_to_ansi(grid, ticker_tui_app_get_theme(app)) : ticker_tui_grid_to_text(grid);
	if (g_strcmp0(opt_snapshot, "-") == 0) {
		fputs(text, stdout);
		return 0;
	}
	if (!g_file_set_contents(opt_snapshot, text, -1, &error)) {
		g_printerr("libreticker-tui: %s\n", error->message);
		return 1;
	}
	return 0;
}

int
main(
	int    argc,
	char **argv
){
	g_autoptr(GOptionContext) options = NULL;
	g_autoptr(GError) error = NULL;
	g_autoptr(TickerConfig) config = NULL;
	TickerContext *context;
	TickerTuiApp *app;
	gboolean unicode;
	gint status;
	guint i;

	setlocale(LC_ALL, "");
	options = g_option_context_new("- track stocks, dividends and portfolios in a terminal");
	g_option_context_add_main_entries(options, option_entries, NULL);
	g_option_context_set_description(options, EXAMPLES);
	if (!g_option_context_parse(options, &argc, &argv, &error)) {
		g_printerr("libreticker-tui: %s\n", error->message);
		return 2;
	}
	if (opt_version) {
		g_print("libreticker-tui %s (%s)\n", ticker_version_string(), ticker_version_git_sha());
		return 0;
	}
	if (opt_license) {
		fputs(LICENSE_TEXT, stdout);
		return 0;
	}
	if (argc > 1) {
		g_printerr("libreticker-tui: unexpected argument '%s' (see --help)\n", argv[1]);
		return 2;
	}

	config = opt_config != NULL ? ticker_config_load(opt_config, &error) : ticker_config_load_default(&error);
	if (config == NULL) {
		g_printerr("libreticker-tui: %s\n", error->message);
		return 6;
	}
	if (opt_database != NULL)
		ticker_config_set_database(config, opt_database);
	if (opt_demo)
		ticker_config_set_demo(config, TRUE);
	if (opt_no_demo)
		ticker_config_set_demo(config, FALSE);
	context = ticker_context_new(config, &error);
	if (context == NULL) {
		g_printerr("libreticker-tui: %s\n", error->message);
		return 6;
	}

	/* a snapshot is UTF-8 unless --ascii; a terminal follows its locale */
	unicode = !opt_ascii && (opt_snapshot != NULL || lql_chart_unicode_locale());
	app = ticker_tui_app_new(context, unicode);
	if (opt_theme != NULL && !ticker_tui_app_set_theme(app, opt_theme))
		g_printerr("libreticker-tui: there is no theme '%s'\n", opt_theme);
	if (opt_page != NULL && !ticker_tui_app_show_page(app, opt_page))
		g_printerr("libreticker-tui: there is no page '%s'\n", opt_page);
	for (i = 0; opt_params != NULL && opt_params[i] != NULL; i++) {
		g_auto(GStrv) parts = g_strsplit(opt_params[i], "=", 2);

		if (parts[1] == NULL)
			g_printerr("libreticker-tui: --param takes NAME=VALUE, not '%s'\n", opt_params[i]);
		else
			ticker_tui_app_set_param(app, parts[0], parts[1]);
	}
	for (i = 0; opt_commands != NULL && opt_commands[i] != NULL; i++)
		ticker_tui_app_run_command(app, opt_commands[i]);

	status = opt_snapshot != NULL ? snapshot(app) : ticker_tui_term_run(app);
	ticker_tui_app_free(app);
	g_object_unref(context);
	return status;
}
