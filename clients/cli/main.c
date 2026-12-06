/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * main.c - libreticker, the command-line client.
 *
 *   libreticker [GLOBAL OPTIONS] COMMAND WORDS [ARGUMENTS]
 *
 * Global options come first and are parsed by GOptionContext; the rest is
 * a command from the registry, parsed by ticker-cli.c. Results go to
 * stdout in the chosen format (text on a terminal, YAML otherwise);
 * warnings and errors go to stderr; the exit status says what failed.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "ticker-cli.h"
#include "ticker-client-image.h"

#define LIBRETICKER_LICENSE_TEXT \
	"libreticker - track stocks, dividends, accounts and portfolios\n" \
	"Copyright (C) 2026 Zach Podbielniak\n" \
	"\n" \
	"This program is free software: you can redistribute it and/or modify\n" \
	"it under the terms of the GNU Affero General Public License as published\n" \
	"by the Free Software Foundation, either version 3 of the License, or\n" \
	"(at your option) any later version.\n" \
	"\n" \
	"This program is distributed in the hope that it will be useful,\n" \
	"but WITHOUT ANY WARRANTY; without even the implied warranty of\n" \
	"MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the\n" \
	"GNU Affero General Public License for more details.\n" \
	"\n" \
	"You should have received a copy of the GNU Affero General Public License\n" \
	"along with this program.  If not, see <https://www.gnu.org/licenses/>.\n"

/* global option values, filled by GOptionContext */
static gboolean opt_version = FALSE;
static gboolean opt_license = FALSE;
static gboolean opt_yes = FALSE;
static gboolean opt_quiet = FALSE;
static gboolean opt_demo = FALSE;
static gboolean opt_no_demo = FALSE;
static gboolean opt_remote = FALSE;
static gchar *opt_format = NULL;
static gchar *opt_database = NULL;
static gchar *opt_config = NULL;
static gchar *opt_output = NULL;
static gchar *opt_size = NULL;
static gchar *opt_theme = NULL;

static GOptionEntry option_entries[] = {
	{ "version", 'V', 0, G_OPTION_ARG_NONE, &opt_version,
	  "Print the version and exit", NULL },
	{ "license", 0, 0, G_OPTION_ARG_NONE, &opt_license,
	  "Print the license (AGPL-3.0-or-later) and exit", NULL },
	{ "format", 'f', 0, G_OPTION_ARG_STRING, &opt_format,
	  "Output format: text, yaml, json or csv (default: text on a terminal, yaml otherwise); "
	  "svg or png draws the result's chart",
	  "FORMAT" },
	{ "output", 'o', 0, G_OPTION_ARG_FILENAME, &opt_output,
	  "Write the output to FILE instead of standard output", "FILE" },
	{ "size", 0, 0, G_OPTION_ARG_STRING, &opt_size,
	  "A chart's size in pixels (svg, png; default: 960x540)", "WxH" },
	{ "theme", 0, 0, G_OPTION_ARG_STRING, &opt_theme,
	  "A chart's colours (svg, png; default: the configured theme)", "THEME" },
	{ "database", 0, 0, G_OPTION_ARG_FILENAME, &opt_database,
	  "Use this database instead of the configured one", "FILE" },
	{ "config", 0, 0, G_OPTION_ARG_FILENAME, &opt_config,
	  "Read this configuration file", "FILE" },
	{ "demo", 0, 0, G_OPTION_ARG_NONE, &opt_demo,
	  "Serve the synthetic demo market first", NULL },
	{ "no-demo", 0, 0, G_OPTION_ARG_NONE, &opt_no_demo,
	  "Do not serve the demo market", NULL },
	{ "yes", 'y', 0, G_OPTION_ARG_NONE, &opt_yes,
	  "Confirm a command that deletes or overwrites data", NULL },
	{ "quiet", 'q', 0, G_OPTION_ARG_NONE, &opt_quiet,
	  "Do not print warnings", NULL },
	{ "remote", 'r', 0, G_OPTION_ARG_NONE, &opt_remote,
	  "Run the command in libretickerd, over the session bus", NULL },
	{ NULL, 0, 0, G_OPTION_ARG_NONE, NULL, NULL, NULL }
};

/* global options that take a value, to find where the command starts */
static gboolean
takes_value(
	const gchar *word
){
	static const gchar *with_value[] = {
		"--format", "-f", "--database", "--config", "--output", "-o", "--size", "--theme", NULL
	};

	return g_strv_contains(with_value, word);
}

/*
 * split_argv:
 * The leading global options (with argv[0]) in @globals, the command
 * words and arguments in @words.
 */
static void
split_argv(
	gint        argc,
	gchar     **argv,
	GPtrArray  *globals,
	GPtrArray  *words
){
	gint i;

	g_ptr_array_add(globals, g_strdup(argv[0]));
	for (i = 1; i < argc && argv[i][0] == '-' && strcmp(argv[i], "--") != 0; i++) {
		g_ptr_array_add(globals, g_strdup(argv[i]));
		if (takes_value(argv[i]) && i + 1 < argc)
			g_ptr_array_add(globals, g_strdup(argv[++i]));
	}
	if (i < argc && strcmp(argv[i], "--") == 0)
		i++;
	for (; i < argc; i++)
		g_ptr_array_add(words, g_strdup(argv[i]));
	g_ptr_array_add(globals, NULL);
	g_ptr_array_add(words, NULL);
}

/*
 * choose_format:
 * The output format: the option, else text on a terminal, YAML
 * otherwise. svg and png are images of the result's chart: @image is set
 * and @chart says which.
 */
static gboolean
choose_format(
	TickerOutputFormat    *format,
	gboolean              *image,
	TickerClientImageFormat  *chart,
	GError               **error
){
	*image = FALSE;
	if (opt_format != NULL && ticker_client_image_format_from_string(opt_format, chart)) {
		*image = TRUE;
		*format = TICKER_OUTPUT_FORMAT_TEXT;
		return TRUE;
	}
	if (opt_format == NULL) {
		*format = isatty(STDOUT_FILENO) ? TICKER_OUTPUT_FORMAT_TEXT : TICKER_OUTPUT_FORMAT_YAML;
		return TRUE;
	}
	if (!ticker_output_format_from_string(opt_format, format)) {
		g_set_error(error, G_OPTION_ERROR, G_OPTION_ERROR_BAD_VALUE,
			"--format must be text, yaml, json, csv, svg or png, not '%s'", opt_format);
		return FALSE;
	}
	return TRUE;
}

/*
 * write_output:
 * Writes @data to --output (replacing the file, atomically) or to
 * standard output.
 */
static gboolean
write_output(
	gconstpointer   data,
	gsize           length,
	GError        **error
){
	if (opt_output != NULL)
		return g_file_set_contents(opt_output, data, (gssize)length, error);
	if (length > 0 && fwrite(data, 1, length, stdout) != length) {
		g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_IO, "could not write to standard output");
		return FALSE;
	}
	return TRUE;
}

/* prints an error the way every failure is printed */
static gint
fail(
	const GError *error
){
	g_printerr("libreticker: %s\n", error->message);
	return ticker_cli_exit_code(error);
}

/*
 * terminal_width:
 * The width of the terminal standard output is, in columns: what the
 * terminal reports, else $COLUMNS. 0 when standard output is not a
 * terminal, so a pipe or a file gets one line per row.
 */
static guint
terminal_width(
	void
){
	struct winsize size;
	const gchar *columns;
	gint64 n;

	if (!isatty(STDOUT_FILENO))
		return 0;
	if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &size) == 0 && size.ws_col > 0)
		return size.ws_col;
	columns = g_getenv("COLUMNS");
	n = columns != NULL ? g_ascii_strtoll(columns, NULL, 10) : 0;
	return n > 0 && n < 100000 ? (guint)n : 0;
}

/*
 * run_remote:
 * Sends the command words to libretickerd (ticker_dbus_run_sync()) and
 * prints what it answers, as a local run would; the daemon's own
 * configuration and database apply.
 */
static gint
run_remote(
	const gchar * const  *words,
	TickerOutputFormat    format,
	GError              **error
){
	g_autoptr(GDBusConnection) bus = NULL;
	g_autofree gchar *output = NULL;
	g_autofree gchar *format_name = NULL;
	g_auto(GStrv) warnings = NULL;
	GEnumClass *formats;
	guint i;

	if (opt_database != NULL || opt_config != NULL || opt_demo || opt_no_demo) {
		g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"--remote runs on the daemon's configuration: --database, --config, --demo and --no-demo do not apply");
		return fail(*error);
	}
	bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, error);
	if (bus == NULL)
		return fail(*error);
	/* text is fitted to this terminal: the daemon is told its width */
	formats = g_type_class_ref(TICKER_TYPE_OUTPUT_FORMAT);
	format_name = format == TICKER_OUTPUT_FORMAT_TEXT && terminal_width() > 0 ?
		g_strdup_printf("text:%u", terminal_width()) :
		g_strdup(g_enum_get_value(formats, (gint)format)->value_nick);
	g_type_class_unref(formats);
	output = ticker_dbus_run_sync(bus, words, opt_yes, format_name, &warnings, NULL, error);
	if (output == NULL) {
		if ((*error)->domain != TICKER_ERROR)
			g_prefix_error(error, "is libretickerd running? ");
		return fail(*error);
	}
	for (i = 0; !opt_quiet && warnings != NULL && warnings[i] != NULL; i++)
		g_printerr("warning: %s\n", warnings[i]);
	if (!write_output(output, strlen(output), error))
		return fail(*error);
	return TICKER_CLI_EXIT_OK;
}

/*
 * write_chart:
 * The chart of @result as an image, in --size and --theme (the
 * configured theme by default), to --output or standard output. PNG is
 * not written to a terminal.
 */
static gint
write_chart(
	TickerContext         *context,
	TickerCommandResult   *result,
	TickerClientImageFormat   chart,
	guint                  width,
	guint                  height,
	GError               **error
){
	g_autoptr(TickerTheme) theme = NULL;
	g_autoptr(GBytes) image = NULL;
	gconstpointer data;
	gsize length;

	if (opt_theme != NULL) {
		theme = ticker_context_lookup_theme(context, opt_theme);
		if (theme == NULL) {
			g_set_error(error, TICKER_ERROR, TICKER_ERROR_NOT_FOUND,
				"there is no theme '%s' (libreticker theme list)", opt_theme);
			return fail(*error);
		}
	} else
		theme = ticker_context_get_theme(context);
	image = ticker_client_image_render(result, chart, width, height, theme, error);
	if (image == NULL)
		return fail(*error);
	data = g_bytes_get_data(image, &length);
	if (!write_output(data, length, error))
		return fail(*error);
	return TICKER_CLI_EXIT_OK;
}

int
main(
	int    argc,
	char **argv
){
	g_autoptr(GOptionContext) options = NULL;
	g_autoptr(GPtrArray) globals = NULL;
	g_autoptr(GPtrArray) words = NULL;
	g_autoptr(GError) error = NULL;
	g_autoptr(TickerConfig) config = NULL;
	g_autoptr(TickerContext) context = NULL;
	g_autoptr(TickerCommandRegistry) registry = NULL;
	g_autoptr(TickerCommandResult) result = NULL;
	g_autofree gchar *overview = NULL;
	g_autofree gchar *output = NULL;
	TickerCommandLine parse;
	TickerOutputFormat format;
	TickerClientImageFormat chart;
	gboolean image;
	guint width;
	guint height;
	const gchar * const *warnings;
	gchar **global_argv;
	gint global_argc;
	guint i;

	/* the command catalogue does not need a database: build it alone for
	 * help, so --help works without configuration */
	registry = ticker_command_registry_new();
	ticker_command_registry_add_builtin(registry);

	globals = g_ptr_array_new_with_free_func(g_free);
	words = g_ptr_array_new_with_free_func(g_free);
	split_argv(argc, argv, globals, words);

	overview = ticker_command_line_overview(registry);
	options = g_option_context_new("COMMAND [ARGUMENTS] - track stocks, dividends and portfolios");
	g_option_context_add_main_entries(options, option_entries, NULL);
	g_option_context_set_description(options, overview);
	/* GOptionContext removes what it parses from the array it is given;
	 * give it a copy of the pointers so @globals still owns every string */
	global_argv = g_memdup2(globals->pdata, globals->len * sizeof(gchar *));
	global_argc = (gint)globals->len - 1;
	if (!g_option_context_parse(options, &global_argc, &global_argv, &error)) {
		g_free(global_argv);
		return fail(error);
	}
	if (global_argc > 1) {
		g_set_error(&error, G_OPTION_ERROR, G_OPTION_ERROR_FAILED,
			"unexpected '%s' among the global options", global_argv[1]);
		g_free(global_argv);
		return fail(error);
	}
	g_free(global_argv);

	if (opt_version) {
		g_print("libreticker %s (%s)\n", ticker_version_string(), ticker_version_git_sha());
		return TICKER_CLI_EXIT_OK;
	}
	if (opt_license) {
		fputs(LIBRETICKER_LICENSE_TEXT, stdout);
		return TICKER_CLI_EXIT_OK;
	}
	if (!choose_format(&format, &image, &chart, &error))
		return fail(error);
	/* 0: the default for what is drawn (a chart's or a dashboard's) */
	width = 0;
	height = 0;
	if ((opt_size != NULL || opt_theme != NULL) && !image) {
		g_set_error_literal(&error, G_OPTION_ERROR, G_OPTION_ERROR_BAD_VALUE,
			"--size and --theme are for charts: give --format svg or --format png");
		return fail(error);
	}
	if (opt_size != NULL && !ticker_client_image_parse_size(opt_size, &width, &height, &error))
		return fail(error);
	/* a PNG is binary: never onto a terminal */
	if (image && chart == TICKER_CLIENT_IMAGE_PNG && opt_output == NULL && isatty(STDOUT_FILENO)) {
		g_set_error_literal(&error, G_OPTION_ERROR, G_OPTION_ERROR_BAD_VALUE,
			"a PNG does not go to a terminal: give --output FILE or redirect standard output");
		return fail(error);
	}

	/* the command, or help */
	if (!ticker_command_line_parse(registry, (const gchar * const *)words->pdata, "cli", &parse, &error))
		return fail(error);
	if (parse.help_command != NULL || parse.help_group != NULL) {
		g_autofree gchar *help = parse.help_command != NULL ? ticker_command_line_help(parse.help_command) :
			ticker_command_line_group_help(registry, parse.help_group);

		fputs(help, stdout);
		ticker_command_line_clear(&parse);
		return TICKER_CLI_EXIT_OK;
	}
	if (parse.request == NULL) {
		g_autofree gchar *help = g_option_context_get_help(options, TRUE, NULL);

		fputs(help, stdout);
		return TICKER_CLI_EXIT_OK;
	}

	/* --remote: the daemon runs it, on its own database */
	if (opt_remote) {
		ticker_command_line_clear(&parse);
		if (image) {
			g_set_error_literal(&error, G_OPTION_ERROR, G_OPTION_ERROR_BAD_VALUE,
				"--format svg and png draw here, not in libretickerd: drop --remote");
			return fail(error);
		}
		return run_remote((const gchar * const *)words->pdata, format, &error);
	}

	/* configuration, then the context, then the command */
	config = opt_config != NULL ? ticker_config_load(opt_config, &error) :
		ticker_config_load_default(&error);
	if (config == NULL) {
		ticker_command_line_clear(&parse);
		return fail(error);
	}
	if (opt_database != NULL)
		ticker_config_set_database(config, opt_database);
	if (opt_demo)
		ticker_config_set_demo(config, TRUE);
	if (opt_no_demo)
		ticker_config_set_demo(config, FALSE);
	context = ticker_context_new(config, &error);
	if (context == NULL) {
		ticker_command_line_clear(&parse);
		return fail(error);
	}

	ticker_command_request_set_confirmed(parse.request, opt_yes);
	result = ticker_context_invoke_sync(context, parse.request, NULL, &error);
	ticker_command_line_clear(&parse);
	if (result == NULL)
		return fail(error);

	warnings = ticker_command_result_get_warnings(result);
	for (i = 0; !opt_quiet && warnings[i] != NULL; i++)
		g_printerr("warning: %s\n", warnings[i]);
	if (image)
		return write_chart(context, result, chart, width, height, &error);
	/* text (a query, a rendered dashboard) goes out as it is, piped or
	 * not, unless a format was asked for: `widget show --query | ...` */
	if (opt_format == NULL && ticker_command_result_get_shape(result) == TICKER_RESULT_SHAPE_TEXT)
		format = TICKER_OUTPUT_FORMAT_TEXT;
	/* tables fit the terminal, wrapping their long cells */
	output = ticker_command_result_format_width(result, format, opt_output != NULL ? 0 : terminal_width());
	if (!write_output(output, strlen(output), &error))
		return fail(error);
	return TICKER_CLI_EXIT_OK;
}
