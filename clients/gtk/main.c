/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * main.c - libreticker-gtk, the GTK 4 client.
 *
 *   libreticker-gtk [--page PAGE] [--param NAME=VALUE] [--theme NAME]
 *   libreticker-gtk --screenshot FILE [--size 1600x1000] [--page PAGE] ...
 *
 * With --screenshot the window renders itself once every card on the
 * page has loaded, writes a PNG and quits: repeatable pictures of a
 * dashboard, used for the documentation (set LIBRETICKER_DEMO_ANCHOR for
 * identical data on every run).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ticker-gtk.h"

#define LICENSE_TEXT \
	"libreticker-gtk - track stocks, dividends, accounts and portfolios\n" \
	"Copyright (C) 2026 Zach Podbielniak\n\n" \
	"This program is free software: you can redistribute it and/or modify it under the terms of\n" \
	"the GNU Affero General Public License as published by the Free Software Foundation, either\n" \
	"version 3 of the License, or (at your option) any later version.\n\n" \
	"This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;\n" \
	"without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.\n" \
	"See the GNU Affero General Public License for more details.\n\n" \
	"You should have received a copy of the GNU Affero General Public License along with this\n" \
	"program. If not, see <https://www.gnu.org/licenses/>.\n"

#define EXAMPLES \
	"Examples:\n" \
	"  libreticker-gtk\n" \
	"  libreticker-gtk --page dashboard:income --theme nord\n" \
	"  libreticker-gtk --page dashboard:instrument --param symbol=VICI\n" \
	"  libreticker-gtk --search \"realty income\"\n" \
	"  libreticker-gtk --screenshot market.png --size 1600x1000 --page dashboard:overview\n"

/* the options */
static gboolean opt_version = FALSE;
static gboolean opt_license = FALSE;
static gboolean opt_demo = FALSE;
static gboolean opt_no_demo = FALSE;
static gchar *opt_page = NULL;
static gchar *opt_theme = NULL;
static gchar *opt_database = NULL;
static gchar *opt_config = NULL;
static gchar *opt_screenshot = NULL;
static gchar *opt_size = NULL;
static gchar **opt_params = NULL;
static gchar *opt_search = NULL;
static gchar *opt_import = NULL;

static GOptionEntry option_entries[] = {
	{ "version", 'V', 0, G_OPTION_ARG_NONE, &opt_version, "Print the version and exit", NULL },
	{ "license", 0, 0, G_OPTION_ARG_NONE, &opt_license, "Print the license (AGPL-3.0-or-later) and exit", NULL },
	{ "page", 0, 0, G_OPTION_ARG_STRING, &opt_page,
	  "Open this page: dashboard:ID, lookup, import, widgets, screens[:NAME], query, appearance, "
	  "new-widget, edit-widget:ID, new-dashboard or edit-dashboard:ID", "PAGE" },
	{ "param", 0, 0, G_OPTION_ARG_STRING_ARRAY, &opt_params,
	  "Set a parameter of the dashboard opened (repeatable)", "NAME=VALUE" },
	{ "search", 0, 0, G_OPTION_ARG_STRING, &opt_search, "Open the Lookup page searching for this", "TEXT" },
	{ "import", 0, 0, G_OPTION_ARG_FILENAME, &opt_import,
	  "Open the Import page showing what importing this file would do", "FILE" },
	{ "theme", 0, 0, G_OPTION_ARG_STRING, &opt_theme, "Use this colour theme", "NAME" },
	{ "database", 0, 0, G_OPTION_ARG_FILENAME, &opt_database, "Use this database", "FILE" },
	{ "config", 0, 0, G_OPTION_ARG_FILENAME, &opt_config, "Read this configuration file", "FILE" },
	{ "demo", 0, 0, G_OPTION_ARG_NONE, &opt_demo, "Serve the synthetic demo market first", NULL },
	{ "no-demo", 0, 0, G_OPTION_ARG_NONE, &opt_no_demo, "Do not serve the demo market", NULL },
	{ "screenshot", 0, 0, G_OPTION_ARG_FILENAME, &opt_screenshot,
	  "Write a PNG of the window once the page has loaded, then quit", "FILE" },
	{ "size", 0, 0, G_OPTION_ARG_STRING, &opt_size, "The window size, WIDTHxHEIGHT", "SIZE" },
	{ NULL, 0, 0, G_OPTION_ARG_NONE, NULL, NULL, NULL, }
};

typedef struct
{
	AdwApplication  *app;
	TickerContext   *context;
	TickerGtkWindow *window;
	guint            settled;    /* consecutive checks with nothing loading */
	guint            checks;
	gint             status;
	gint             shot_width;  /* --size, for a screenshot; 0: the window's */
	gint             shot_height;
} App;

/* the theme the GTK client last used, from gtk.yaml beside config.yaml */
static gchar *
saved_theme(
	TickerConfig *config
){
	g_autofree gchar *dir = g_path_get_dirname(ticker_config_get_path(config));
	g_autofree gchar *path = g_build_filename(dir, "gtk.yaml", NULL);
	g_autofree gchar *text = NULL;
	g_auto(GStrv) lines = NULL;
	guint i;

	if (!g_file_get_contents(path, &text, NULL, NULL))
		return NULL;
	lines = g_strsplit(text, "\n", -1);
	for (i = 0; lines[i] != NULL; i++)
		if (g_str_has_prefix(lines[i], "theme:"))
			return g_strstrip(g_strdup(lines[i] + 6));
	return NULL;
}

/* renders the window to @path */
static gboolean
write_screenshot(
	App          *app,
	const gchar  *path,
	GError      **error
){
	g_autoptr(GskRenderNode) node = NULL;
	g_autoptr(GdkTexture) texture = NULL;
	GtkSnapshot *snapshot;
	GskRenderer *renderer;
	GtkWidget *content;
	gint width;
	gint height;

	/* the window's content, drawn the way its parent draws it (a widget
	 * paintable can come back empty after the page changed) */
	content = adw_application_window_get_content(ADW_APPLICATION_WINDOW(app->window));
	/* lay the window out now: a window the compositor is not showing gets
	 * no frames, so a page that changed since it was mapped is unallocated */
	gtk_widget_allocate(GTK_WIDGET(app->window),
		app->shot_width > 0 ? app->shot_width : gtk_widget_get_width(GTK_WIDGET(app->window)),
		app->shot_height > 0 ? app->shot_height : gtk_widget_get_height(GTK_WIDGET(app->window)), -1, NULL);
	width = gtk_widget_get_width(content);
	height = gtk_widget_get_height(content);
	snapshot = gtk_snapshot_new();
	/* the window paints the background under its content: do the same */
	{
		g_autoptr(TickerTheme) theme = ticker_context_get_theme(app->context);
		GdkRGBA background;

		ticker_gtk_rgba(theme != NULL ? theme->background : 0x1e1e2e, 1.0, &background);
		gtk_snapshot_append_color(snapshot, &background, &GRAPHENE_RECT_INIT(0, 0, (float)width, (float)height));
	}
	gtk_widget_snapshot_child(gtk_widget_get_parent(content), content, snapshot);
	node = gtk_snapshot_free_to_node(snapshot);
	if (node == NULL) {
		g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, "the window drew nothing");
		return FALSE;
	}
	renderer = gtk_native_get_renderer(GTK_NATIVE(app->window));
	texture = gsk_renderer_render_texture(renderer, node, &GRAPHENE_RECT_INIT(0, 0, (float)width, (float)height));
	if (!gdk_texture_save_to_png(texture, path)) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED, "cannot write %s", path);
		return FALSE;
	}
	return TRUE;
}

/* waits until nothing is loading (twice in a row), then shoots */
static gboolean
check_screenshot(
	gpointer user_data
){
	App *app = user_data;
	g_autoptr(GError) error = NULL;

	app->checks++;
	if (ticker_gtk_window_count_loading(app->window) == 0 && app->checks > 3)
		app->settled++;
	else
		app->settled = 0;
	if (app->settled < 3 && app->checks < 300)
		return G_SOURCE_CONTINUE;
	if (app->checks >= 300)
		g_printerr("libreticker-gtk: the page did not finish loading; taking the picture anyway\n");
	if (!write_screenshot(app, opt_screenshot, &error)) {
		g_printerr("libreticker-gtk: %s\n", error->message);
		app->status = 1;
	} else {
		g_print("%s\n", opt_screenshot);
	}
	g_application_quit(G_APPLICATION(app->app));
	return G_SOURCE_REMOVE;
}

static void
on_activate(
	GApplication *application,
	gpointer      user_data
){
	App *app = user_data;
	gint width;
	gint height;
	guint i;

	if (app->window != NULL) {
		gtk_window_present(GTK_WINDOW(app->window));
		return;
	}
	/* a screenshot's window may get no frames from the compositor (it can
	 * sit on a hidden workspace): no animation may wait on one */
	if (opt_screenshot != NULL)
		g_object_set(gtk_settings_get_default(), "gtk-enable-animations", FALSE, NULL);
	app->window = ticker_gtk_window_new(ADW_APPLICATION(application), app->context);
	if (opt_theme != NULL)
		ticker_gtk_window_set_theme(app->window, opt_theme);
	if (opt_page != NULL && !ticker_gtk_window_show_page(app->window, opt_page))
		g_printerr("libreticker-gtk: there is no page '%s'\n", opt_page);
	for (i = 0; opt_params != NULL && opt_params[i] != NULL; i++) {
		g_auto(GStrv) parts = g_strsplit(opt_params[i], "=", 2);

		if (parts[1] != NULL)
			ticker_gtk_window_set_page_param(app->window, parts[0], parts[1]);
	}
	if (opt_size != NULL && sscanf(opt_size, "%dx%d", &width, &height) == 2 && width > 200 && height > 200) {
		gtk_window_set_default_size(GTK_WINDOW(app->window), width, height);
		/* a screenshot is laid out at the size asked for, whatever size the
		 * compositor gives the window (a headless one may give less) */
		if (opt_screenshot != NULL) {
			app->shot_width = width;
			app->shot_height = height;
		}
	}
	gtk_window_present(GTK_WINDOW(app->window));
	/* no entry starts focused: a focused entry selects its whole text */
	gtk_window_set_focus(GTK_WINDOW(app->window), NULL);
	if (opt_search != NULL)
		ticker_gtk_window_lookup(app->window, opt_search);
	if (opt_import != NULL)
		ticker_gtk_window_import(app->window, opt_import);
	if (opt_screenshot != NULL)
		g_timeout_add(200, check_screenshot, app);
}

int
main(
	int    argc,
	char **argv
){
	g_autoptr(GOptionContext) options = NULL;
	g_autoptr(GError) error = NULL;
	g_autoptr(TickerConfig) config = NULL;
	g_autofree gchar *theme = NULL;
	App app = { NULL, NULL, NULL, 0, 0, 0, 0, 0 };
	gchar *no_args[] = { argv[0], NULL };
	const gchar *palette_accels[] = { "<Control>k", NULL };
	const gchar *refresh_accels[] = { "<Control>r", "F5", NULL };
	const gchar *sidebar_accels[] = { "F9", NULL };

	options = g_option_context_new("- track stocks, dividends and portfolios");
	g_option_context_add_main_entries(options, option_entries, NULL);
	g_option_context_set_description(options, EXAMPLES);
	if (!g_option_context_parse(options, &argc, &argv, &error)) {
		g_printerr("libreticker-gtk: %s\n", error->message);
		return 2;
	}
	if (opt_version) {
		g_print("libreticker-gtk %s (%s)\n", ticker_version_string(), ticker_version_git_sha());
		return 0;
	}
	if (opt_license) {
		fputs(LICENSE_TEXT, stdout);
		return 0;
	}

	config = opt_config != NULL ? ticker_config_load(opt_config, &error) : ticker_config_load_default(&error);
	if (config == NULL) {
		g_printerr("libreticker-gtk: %s\n", error->message);
		return 6;
	}
	if (opt_database != NULL)
		ticker_config_set_database(config, opt_database);
	if (opt_demo)
		ticker_config_set_demo(config, TRUE);
	if (opt_no_demo)
		ticker_config_set_demo(config, FALSE);
	theme = saved_theme(config);
	if (theme != NULL && opt_theme == NULL)
		ticker_config_set_theme(config, theme);
	app.context = ticker_context_new(config, &error);
	if (app.context == NULL) {
		g_printerr("libreticker-gtk: %s\n", error->message);
		return 6;
	}

	/* a screenshot is its own instance, never handed to a running window */
	app.app = adw_application_new("org.libreticker.Gtk",
		opt_screenshot != NULL ? G_APPLICATION_NON_UNIQUE : G_APPLICATION_DEFAULT_FLAGS);
	gtk_application_set_accels_for_action(GTK_APPLICATION(app.app), "win.palette", palette_accels);
	gtk_application_set_accels_for_action(GTK_APPLICATION(app.app), "win.refresh", refresh_accels);
	gtk_application_set_accels_for_action(GTK_APPLICATION(app.app), "win.sidebar", sidebar_accels);
	g_signal_connect(app.app, "activate", G_CALLBACK(on_activate), &app);
	g_application_run(G_APPLICATION(app.app), 1, no_args);

	g_object_unref(app.app);
	g_object_unref(app.context);
	return app.status;
}
