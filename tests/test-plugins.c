/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * test-plugins.c - provider plugins: loading the shipped stable-nav plugin,
 * every way a plugin can go wrong (tests/plugins/), disabling, settings,
 * discovery and shadowing, the context's provider order, the plugin
 * commands, and a plugin loaded by the real CLI binary (which must export
 * the library for it).
 *
 * The plugins come from the build tree (TICKER_PLUGINS, TICKER_TEST_PLUGINS);
 * the user's and the system plugin directories are pointed at nothing.
 */

#include <string.h>

#include <glib/gstdio.h>

#include <ticker.h>

#include "support/ticker-test-support.h"

static const gchar *
plugins_dir(
	void
){
	return g_getenv("TICKER_PLUGINS");
}

static const gchar *
test_plugins_dir(
	void
){
	return g_getenv("TICKER_TEST_PLUGINS");
}

/* both directories built, or the test skips */
static gboolean
have_plugins(
	void
){
	if (plugins_dir() == NULL || test_plugins_dir() == NULL ||
	    !g_file_test(plugins_dir(), G_FILE_TEST_IS_DIR) || !g_file_test(test_plugins_dir(), G_FILE_TEST_IS_DIR)) {
		g_test_skip("the plugins were not built (TICKER_PLUGINS, TICKER_TEST_PLUGINS)");
		return FALSE;
	}
	return TRUE;
}

static gchar *
plugin_file(
	const gchar *dir,
	const gchar *name
){
	g_autofree gchar *file = g_strconcat(name, ".", G_MODULE_SUFFIX, NULL);

	return g_build_filename(dir, file, NULL);
}

static TickerConfig *
new_config(
	void
){
	TickerConfig *config = ticker_config_new();

	ticker_config_set_database(config, ":memory:");
	return config;
}

static TickerPlugin *
load(
	TickerConfig *config,
	const gchar  *dir,
	const gchar  *name
){
	g_autofree gchar *path = plugin_file(dir, name);

	return ticker_plugin_load(path, config);
}

static GPtrArray *
fetch_quotes(
	TickerContext        *context,
	const gchar * const  *symbols,
	GError              **error
){
	TickerTestWait wait;
	GPtrArray *quotes;

	ticker_test_wait_init(&wait);
	ticker_market_service_quotes_async(ticker_context_get_market(context), symbols, TICKER_FETCH_REFRESH, NULL,
		ticker_test_wait_callback, &wait);
	quotes = ticker_market_service_quotes_finish(ticker_context_get_market(context), ticker_test_wait_run(&wait),
		NULL, error);
	ticker_test_wait_clear(&wait);
	return quotes;
}

/* ---------------------------------------------------------------------------
 * One plugin
 * ------------------------------------------------------------------------- */

static void
test_load(
	void
){
	g_autoptr(TickerConfig) config = new_config();
	g_autoptr(TickerPlugin) plugin = NULL;
	TickerProvider *provider;

	if (!have_plugins())
		return;
	plugin = load(config, plugins_dir(), "stable-nav");
	g_assert_cmpint(ticker_plugin_get_state(plugin), ==, TICKER_PLUGIN_LOADED);
	g_assert_cmpstr(ticker_plugin_get_name(plugin), ==, "stable-nav");
	g_assert_cmpstr(ticker_plugin_get_version(plugin), ==, "1.0.0");
	g_assert_nonnull(strstr(ticker_plugin_get_description(plugin), "$1.00"));
	g_assert_true(g_str_has_suffix(ticker_plugin_get_path(plugin), "stable-nav." G_MODULE_SUFFIX));
	g_assert_cmpstr(ticker_plugin_get_message(plugin), ==, "1 provider");
	g_assert_true(ticker_plugin_get_config(plugin) == config);
	g_assert_cmpuint(ticker_plugin_get_providers(plugin)->len, ==, 1);
	provider = g_ptr_array_index(ticker_plugin_get_providers(plugin), 0);
	g_assert_cmpstr(ticker_provider_get_name(provider), ==, "stable-nav");
	g_assert_cmpint(ticker_provider_get_capabilities(provider), ==, TICKER_PROVIDER_CAPABILITY_QUOTE);

	/* loading it twice is harmless: its type is registered once */
	{
		g_autoptr(TickerPlugin) again = load(config, plugins_dir(), "stable-nav");

		g_assert_cmpint(ticker_plugin_get_state(again), ==, TICKER_PLUGIN_LOADED);
	}
}

static void
test_failures(
	void
){
	struct
	{
		const gchar *file;
		const gchar *name;
		const gchar *says;
	} cases[] = {
		{ "bad-api", "bad-api.so", "built for plugin API 999" },
		{ "no-info", "no-info.so", "exports no ticker_plugin_info" },
		{ "refuses", "refuses", "did not register: no API key in secrets.yaml" },
		{ "empty", "empty", "registered no provider" },
		{ "bad-name", "bad-name.so", "its info is incomplete" },
	};
	g_autoptr(TickerConfig) config = new_config();
	guint i;

	if (!have_plugins())
		return;
	for (i = 0; i < G_N_ELEMENTS(cases); i++) {
		g_autoptr(TickerPlugin) plugin = load(config, test_plugins_dir(), cases[i].file);

		g_assert_cmpint(ticker_plugin_get_state(plugin), ==, TICKER_PLUGIN_FAILED);
		g_assert_cmpstr(ticker_plugin_get_name(plugin), ==, cases[i].name);
		g_assert_nonnull(strstr(ticker_plugin_get_message(plugin), cases[i].says));
		g_assert_cmpuint(ticker_plugin_get_providers(plugin)->len, ==, 0);
	}

	/* no file; a file that is no shared object */
	{
		g_autofree gchar *dir = g_dir_make_tmp("ticker-plugins-XXXXXX", NULL);
		g_autofree gchar *junk = g_build_filename(dir, "junk.so", NULL);
		g_autoptr(TickerPlugin) missing = ticker_plugin_load("/nonexistent/libreticker-plugin.so", config);
		g_autoptr(TickerPlugin) garbage = NULL;

		g_assert_cmpint(ticker_plugin_get_state(missing), ==, TICKER_PLUGIN_FAILED);
		g_assert_nonnull(ticker_plugin_get_message(missing));
		g_assert_true(g_file_set_contents(junk, "not an ELF file", -1, NULL));
		garbage = ticker_plugin_load(junk, config);
		g_assert_cmpint(ticker_plugin_get_state(garbage), ==, TICKER_PLUGIN_FAILED);
		g_unlink(junk);
		g_rmdir(dir);
	}
}

static void
test_disabled(
	void
){
	g_autoptr(TickerConfig) config = NULL;
	g_autoptr(TickerPlugin) plugin = NULL;
	g_autofree gchar *dir = NULL;
	g_autofree gchar *path = NULL;
	g_autoptr(GError) error = NULL;

	if (!have_plugins())
		return;
	/* plugins.disabled, as a user writes it */
	dir = g_dir_make_tmp("ticker-plugins-XXXXXX", NULL);
	path = g_build_filename(dir, "config.yaml", NULL);
	g_assert_true(g_file_set_contents(path, "plugins:\n  disabled: [stable-nav]\n", -1, NULL));
	config = ticker_config_load(path, &error);
	g_assert_no_error(error);
	g_assert_true(ticker_config_plugin_is_disabled(config, "stable-nav"));
	g_assert_false(ticker_config_plugin_is_disabled(config, "other"));
	plugin = load(config, plugins_dir(), "stable-nav");
	g_assert_cmpint(ticker_plugin_get_state(plugin), ==, TICKER_PLUGIN_DISABLED);
	g_assert_cmpstr(ticker_plugin_get_name(plugin), ==, "stable-nav");
	g_assert_cmpuint(ticker_plugin_get_providers(plugin)->len, ==, 0);
	g_unlink(path);
	g_rmdir(dir);
}

/* plugins.settings.stable-nav: symbols replaces the list, extra adds */
static void
test_settings(
	void
){
	g_autofree gchar *dir = NULL;
	g_autofree gchar *path = NULL;
	g_autoptr(GError) error = NULL;
	g_autoptr(TickerConfig) config = NULL;
	g_autoptr(TickerContext) context = NULL;
	g_autoptr(GPtrArray) quotes = NULL;
	g_auto(GStrv) symbols = NULL;
	g_autofree gchar *yaml = NULL;
	const gchar *mine[] = { "MYMMF", "OTHER", NULL };
	const gchar *spaxx[] = { "SPAXX", NULL };
	const gchar *order[] = { "stable-nav", NULL };

	if (!have_plugins())
		return;
	dir = g_dir_make_tmp("ticker-plugins-XXXXXX", NULL);
	path = g_build_filename(dir, "config.yaml", NULL);
	yaml = g_strdup_printf("database: ':memory:'\nplugins:\n  directories: [%s]\n  settings:\n"
		"    stable-nav:\n      symbols: [mymmf]\n      extra: OTHER\n", plugins_dir());
	g_assert_true(g_file_set_contents(path, yaml, -1, NULL));
	config = ticker_config_load(path, &error);
	g_assert_no_error(error);
	symbols = ticker_config_dup_plugin_setting_strv(config, "stable-nav", "extra");
	g_assert_cmpuint(g_strv_length(symbols), ==, 1);
	g_assert_null(ticker_config_dup_plugin_setting_strv(config, "stable-nav", "absent"));
	g_assert_null(ticker_config_dup_plugin_setting(config, "nobody", "symbols"));
	{
		g_autofree gchar *shown = ticker_config_to_yaml(config);

		g_assert_nonnull(strstr(shown, "plugins:\n  enabled: true\n"));
		g_assert_nonnull(strstr(shown, "    stable-nav:\n      symbols: [mymmf]\n      extra: \"OTHER\"\n"));
	}

	context = ticker_context_new(config, &error);
	g_assert_no_error(error);
	ticker_config_set_provider_order(config, TICKER_PROVIDER_CAPABILITY_NONE, order);
	quotes = fetch_quotes(context, mine, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(quotes->len, ==, 2);
	g_assert_cmpstr(((TickerQuote *)g_ptr_array_index(quotes, 0))->provider, ==, "stable-nav");
	g_clear_pointer(&quotes, g_ptr_array_unref);

	/* SPAXX is no longer on its list */
	quotes = fetch_quotes(context, spaxx, &error);
	g_assert_true(quotes == NULL || quotes->len == 0);
	g_clear_error(&error);

	/* a setting that is not a symbol fails the plugin, saying which */
	{
		g_autoptr(TickerConfig) bad = new_config();
		g_autoptr(TickerPlugin) plugin = NULL;

		ticker_config_set_plugin_setting(bad, "stable-nav", "extra", "NOT A SYMBOL!");
		plugin = load(bad, plugins_dir(), "stable-nav");
		g_assert_cmpint(ticker_plugin_get_state(plugin), ==, TICKER_PLUGIN_FAILED);
		g_assert_nonnull(strstr(ticker_plugin_get_message(plugin), "'NOT A SYMBOL!' is not a symbol"));
		ticker_config_set_plugin_setting(bad, "stable-nav", "extra", NULL);
		g_clear_object(&plugin);
		plugin = load(bad, plugins_dir(), "stable-nav");
		g_assert_cmpint(ticker_plugin_get_state(plugin), ==, TICKER_PLUGIN_LOADED);
	}

	/* a malformed plugins section is a configuration error */
	{
		g_autoptr(TickerConfig) broken = NULL;

		g_assert_true(g_file_set_contents(path, "plugins:\n  directorys: [x]\n", -1, NULL));
		broken = ticker_config_load(path, &error);
		g_assert_null(broken);
		g_assert_error(error, TICKER_ERROR, TICKER_ERROR_CONFIG);
		g_assert_nonnull(strstr(error->message, "directorys"));
		g_clear_error(&error);
		g_assert_true(g_file_set_contents(path, "plugins:\n  settings:\n    stable-nav: [a]\n", -1, NULL));
		broken = ticker_config_load(path, &error);
		g_assert_null(broken);
		g_assert_error(error, TICKER_ERROR, TICKER_ERROR_CONFIG);
	}
	g_unlink(path);
	g_rmdir(dir);
}

/* ---------------------------------------------------------------------------
 * Discovery
 * ------------------------------------------------------------------------- */

static TickerPlugin *
find(
	GPtrArray   *plugins,
	const gchar *name,
	guint        nth
){
	guint i;

	for (i = 0; i < plugins->len; i++) {
		TickerPlugin *plugin = g_ptr_array_index(plugins, i);

		if (g_strcmp0(ticker_plugin_get_name(plugin), name) == 0 && nth-- == 0)
			return plugin;
	}
	return NULL;
}

/* the warnings discovery logs for the five test plugins that fail, in file order */
static void
expect_failure_warnings(
	void
){
	static const gchar * const failing[] = { "bad-api", "bad-name", "empty", "no-info", "refuses" };
	guint i;

	for (i = 0; i < G_N_ELEMENTS(failing); i++) {
		g_autofree gchar *pattern = g_strdup_printf("plugin */%s.so: *", failing[i]);

		g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, pattern);
	}
}

static void
test_discover(
	void
){
	g_autoptr(TickerConfig) config = new_config();
	g_autoptr(GPtrArray) plugins = NULL;
	g_auto(GStrv) path = NULL;
	const gchar *dirs[] = { NULL, NULL, NULL, NULL };

	if (!have_plugins())
		return;
	g_unsetenv("LIBRETICKER_PLUGIN_PATH");
	dirs[0] = plugins_dir();
	dirs[1] = test_plugins_dir();
	dirs[2] = plugins_dir();
	ticker_config_set_plugin_directories(config, dirs);

	/* the search path: the configured directories, the user's, the system's */
	path = ticker_plugin_dup_search_path(config);
	g_assert_cmpuint(g_strv_length(path), ==, 5);
	g_assert_cmpstr(path[0], ==, plugins_dir());
	g_assert_true(g_str_has_suffix(path[3], "libreticker/plugins"));
	g_assert_cmpstr(path[4], ==, g_getenv("LIBRETICKER_PLUGIN_SYSTEM_DIR"));

	expect_failure_warnings();
	plugins = ticker_plugin_discover(config);
	g_test_assert_expected_messages();

	/* stable-nav, then the seven test plugins, then stable-nav's file again */
	g_assert_cmpuint(plugins->len, ==, 9);
	g_assert_cmpint(ticker_plugin_get_state(find(plugins, "stable-nav", 0)), ==, TICKER_PLUGIN_LOADED);
	g_assert_cmpint(ticker_plugin_get_state(find(plugins, "clash", 0)), ==, TICKER_PLUGIN_LOADED);
	/* twin.so calls itself stable-nav: the name is taken */
	g_assert_cmpint(ticker_plugin_get_state(find(plugins, "stable-nav", 1)), ==, TICKER_PLUGIN_SHADOWED);
	g_assert_true(g_str_has_suffix(ticker_plugin_get_path(find(plugins, "stable-nav", 1)), "twin.so"));
	g_assert_cmpuint(ticker_plugin_get_providers(find(plugins, "stable-nav", 1))->len, ==, 0);
	/* the same file in a later directory is not opened */
	g_assert_cmpint(ticker_plugin_get_state(find(plugins, "stable-nav.so", 0)), ==, TICKER_PLUGIN_SHADOWED);
	g_assert_cmpint(ticker_plugin_get_state(find(plugins, "refuses", 0)), ==, TICKER_PLUGIN_FAILED);
	g_clear_pointer(&plugins, g_ptr_array_unref);

	/* off: nothing is even looked for */
	ticker_config_set_plugins_enabled(config, FALSE);
	g_assert_false(ticker_config_get_plugins_enabled(config));
	plugins = ticker_plugin_discover(config);
	g_assert_cmpuint(plugins->len, ==, 0);
	g_clear_pointer(&plugins, g_ptr_array_unref);

	/* $LIBRETICKER_PLUGIN_PATH comes first */
	ticker_config_set_plugins_enabled(config, TRUE);
	ticker_config_set_plugin_directories(config, NULL);
	g_setenv("LIBRETICKER_PLUGIN_PATH", plugins_dir(), TRUE);
	g_clear_pointer(&path, g_strfreev);
	path = ticker_plugin_dup_search_path(config);
	g_assert_cmpstr(path[0], ==, plugins_dir());
	plugins = ticker_plugin_discover(config);
	g_assert_cmpuint(plugins->len, ==, 1);
	g_unsetenv("LIBRETICKER_PLUGIN_PATH");
}

/* ---------------------------------------------------------------------------
 * In a context
 * ------------------------------------------------------------------------- */

static TickerCommandResult *
run_line(
	TickerContext *context,
	const gchar   *line
){
	g_auto(GStrv) words = ticker_command_line_split(line, NULL);
	g_autoptr(GError) error = NULL;
	TickerCommandLine parse = { NULL, NULL, NULL };
	TickerCommandResult *result;

	g_assert_true(ticker_command_line_parse(ticker_context_get_commands(context), (const gchar * const *)words,
		"test", &parse, &error));
	result = ticker_context_invoke_sync(context, parse.request, NULL, &error);
	ticker_command_line_clear(&parse);
	g_assert_no_error(error);
	return result;
}

static void
test_context(
	void
){
	g_autoptr(TickerConfig) config = new_config();
	g_autoptr(TickerContext) context = NULL;
	g_autoptr(GPtrArray) quotes = NULL;
	g_autoptr(GError) error = NULL;
	g_autoptr(TickerCommandResult) result = NULL;
	g_auto(GStrv) order = NULL;
	const gchar *dirs[] = { NULL, NULL, NULL };
	const gchar *symbols[] = { "SPAXX", "KO", "VMFXX", NULL };
	const gchar *explicit[] = { "stable-nav", "demo", NULL };
	LqlTable *table;

	if (!have_plugins())
		return;
	dirs[0] = plugins_dir();
	dirs[1] = test_plugins_dir();
	ticker_config_set_plugin_directories(config, dirs);
	g_setenv("LIBRETICKER_DEMO_ANCHOR", "2026-12-02", TRUE);

	/* the failures, and clash's provider named like the built-in demo one */
	expect_failure_warnings();
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "plugin clash: a provider named 'demo' already exists*");
	context = ticker_context_new(config, &error);
	g_test_assert_expected_messages();
	g_assert_no_error(error);
	g_assert_cmpuint(ticker_context_list_plugins(context)->len, ==, 8);
	g_assert_nonnull(ticker_market_service_get_provider(ticker_context_get_market(context), "stable-nav"));

	/* the plugin's provider leads the default order */
	order = ticker_config_get_provider_order(config, TICKER_PROVIDER_CAPABILITY_QUOTE);
	g_assert_cmpstr(order[0], ==, "stable-nav");
	g_assert_cmpstr(order[1], ==, "yahoo");

	/* it answers for its funds; the rest fall through */
	ticker_config_set_provider_order(config, TICKER_PROVIDER_CAPABILITY_NONE, explicit);
	quotes = fetch_quotes(context, symbols, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(quotes->len, ==, 3);
	g_assert_cmpstr(((TickerQuote *)g_ptr_array_index(quotes, 0))->provider, ==, "stable-nav");
	g_assert_cmpstr(((TickerQuote *)g_ptr_array_index(quotes, 1))->provider, ==, "demo");
	g_assert_cmpstr(((TickerQuote *)g_ptr_array_index(quotes, 2))->provider, ==, "stable-nav");
	g_assert_cmpint(((TickerQuote *)g_ptr_array_index(quotes, 0))->price.units, ==, TICKER_DECIMAL_SCALE);

	/* the commands */
	result = run_line(context, "plugin list");
	table = ticker_command_result_get_table(result);
	g_assert_cmpuint(lql_table_get_n_rows(table), ==, 8);
	g_assert_cmpstr(lql_value_get_string(lql_record_get(lql_table_get_row(table, 0), "plugin")), ==, "stable-nav");
	g_assert_cmpstr(lql_value_get_string(lql_record_get(lql_table_get_row(table, 0), "state")), ==, "loaded");
	g_assert_cmpstr(lql_value_get_string(lql_record_get(lql_table_get_row(table, 0), "providers")), ==,
		"stable-nav");
	g_clear_pointer(&result, ticker_command_result_unref);
	result = run_line(context, "plugin path");
	table = ticker_command_result_get_table(result);
	g_assert_cmpuint(lql_table_get_n_rows(table), ==, 4);
	g_assert_true(lql_value_get_boolean(lql_record_get(lql_table_get_row(table, 0), "exists")));
}

/* the CLI binary exports the library, so a plugin loads in it */
static void
test_cli(
	void
){
	const gchar *cli = g_getenv("TICKER_CLI");
	g_autofree gchar *out = NULL;
	g_autofree gchar *err = NULL;
	g_autoptr(GError) error = NULL;
	g_auto(GStrv) env = NULL;
	gint status;
	const gchar *argv[] = { NULL, "--format", "csv", "--database", ":memory:", "quote", "get", "VMFXX", NULL };

	if (!have_plugins())
		return;
	if (cli == NULL || !g_file_test(cli, G_FILE_TEST_IS_EXECUTABLE)) {
		g_test_skip("libreticker was not built (TICKER_CLI)");
		return;
	}
	argv[0] = cli;
	env = g_environ_setenv(g_get_environ(), "LIBRETICKER_PLUGIN_PATH", plugins_dir(), TRUE);
	g_assert_true(g_spawn_sync(NULL, (gchar **)argv, env, G_SPAWN_DEFAULT, NULL, NULL, &out, &err, &status, &error));
	g_assert_no_error(error);
	g_assert_true(g_spawn_check_wait_status(status, NULL));
	g_assert_nonnull(strstr(out, "\nVMFXX,1,0,0,1,"));
	g_assert_true(g_str_has_suffix(out, ",stable-nav\n"));
}

int
main(
	int    argc,
	char **argv
){
	g_test_init(&argc, &argv, NULL);

	/* nothing but what the tests name */
	if (g_getenv("LIBRETICKER_PLUGIN_SYSTEM_DIR") == NULL)
		g_setenv("LIBRETICKER_PLUGIN_SYSTEM_DIR", "/nonexistent/libreticker-plugins", TRUE);
	g_unsetenv("LIBRETICKER_PLUGIN_PATH");

	g_test_add_func("/plugins/load", test_load);
	g_test_add_func("/plugins/failures", test_failures);
	g_test_add_func("/plugins/disabled", test_disabled);
	g_test_add_func("/plugins/settings", test_settings);
	g_test_add_func("/plugins/discover", test_discover);
	g_test_add_func("/plugins/context", test_context);
	g_test_add_func("/plugins/cli", test_cli);
	return g_test_run();
}
