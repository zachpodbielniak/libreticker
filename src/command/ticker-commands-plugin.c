/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-commands-plugin.c - provider plugins: what was found and what
 * became of each (plugin list), and where they are looked for
 * (plugin path).
 */

#include "ticker-commands-private.h"

static void
plugin_list_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	GPtrArray *plugins = ticker_context_list_plugins(ticker_command_invocation_get_context(invocation));
	g_autoptr(LqlTable) table = lql_table_new();
	guint i;
	guint j;

	(void)user_data;
	lql_table_add_column(table, "plugin", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "state", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "version", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "providers", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "description", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "message", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "path", LQL_VALUE_TYPE_STRING);
	for (i = 0; plugins != NULL && i < plugins->len; i++) {
		TickerPlugin *plugin = g_ptr_array_index(plugins, i);
		GPtrArray *providers = ticker_plugin_get_providers(plugin);
		g_autoptr(GString) names = g_string_new(NULL);
		LqlRecord *row = lql_record_new();

		for (j = 0; j < providers->len; j++)
			g_string_append_printf(names, "%s%s", j > 0 ? ", " : "",
				ticker_provider_get_name(g_ptr_array_index(providers, j)));
		lql_record_take(row, "plugin", lql_value_new_string(ticker_plugin_get_name(plugin)));
		lql_record_take(row, "state", lql_value_new_string(ticker_enum_to_nick(TICKER_TYPE_PLUGIN_STATE,
			ticker_plugin_get_state(plugin))));
		lql_record_take(row, "version", ticker_plugin_get_version(plugin) != NULL ?
			lql_value_new_string(ticker_plugin_get_version(plugin)) : lql_value_new_null());
		lql_record_take(row, "providers", lql_value_new_string(names->str));
		lql_record_take(row, "description", ticker_plugin_get_description(plugin) != NULL ?
			lql_value_new_string(ticker_plugin_get_description(plugin)) : lql_value_new_null());
		lql_record_take(row, "message", ticker_plugin_get_message(plugin) != NULL ?
			lql_value_new_string(ticker_plugin_get_message(plugin)) : lql_value_new_null());
		lql_record_take(row, "path", lql_value_new_string(ticker_plugin_get_path(plugin)));
		lql_table_take_row(table, row);
	}
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_table(table));
}

static void
plugin_path_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	TickerContext *context = ticker_command_invocation_get_context(invocation);
	g_auto(GStrv) path = ticker_plugin_dup_search_path(ticker_context_get_config(context));
	g_autoptr(LqlTable) table = lql_table_new();
	guint i;

	(void)user_data;
	lql_table_add_column(table, "directory", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "exists", LQL_VALUE_TYPE_BOOLEAN);
	for (i = 0; path[i] != NULL; i++) {
		LqlRecord *row = lql_record_new();

		lql_record_take(row, "directory", lql_value_new_string(path[i]));
		lql_record_take(row, "exists", lql_value_new_boolean(g_file_test(path[i], G_FILE_TEST_IS_DIR)));
		lql_table_take_row(table, row);
	}
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_table(table));
}

void
ticker_commands_register_plugin(
	TickerCommandRegistry *registry
){
	TickerCommand *command;

	command = ticker_command_new("plugin.list", "List the provider plugins", TICKER_COMMAND_FLAG_READ_ONLY,
		plugin_list_run, NULL, NULL);
	ticker_command_set_description(command,
		"Every provider plugin found on the plugin path and what became of it: loaded (with the providers it "
		"added), disabled by plugins.disabled, failed (and why), or shadowed by an earlier one of the same "
		"name.");
	ticker_command_add_example(command, "libreticker plugin list");
	ticker_commands_add(registry, command);

	command = ticker_command_new("plugin.path", "Show where plugins are looked for", TICKER_COMMAND_FLAG_READ_ONLY,
		plugin_path_run, NULL, NULL);
	ticker_command_set_description(command,
		"The plugin directories, in the order they are searched: $LIBRETICKER_PLUGIN_PATH, plugins.directories, "
		"the user's data directory, the system directory.");
	ticker_command_add_example(command, "libreticker plugin path");
	ticker_commands_add(registry, command);
}
