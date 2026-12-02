/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-commands-query.c - query.run: any LQL query over libreticker's
 * data, the same language every widget, screener and dashboard uses.
 */

#include <string.h>

#include "ticker-commands-private.h"

static void
query_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(TickerCommandInvocation) invocation = user_data;
	g_autoptr(LqlTable) table = NULL;
	GError *error;

	error = NULL;
	table = ticker_lql_run_finish(TICKER_CONTEXT(source), result, &error);
	if (table == NULL) {
		ticker_command_invocation_return_error(invocation, error);
		return;
	}
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_table(table));
}

static void
query_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autoptr(LqlRecord) params = NULL;
	const gchar * const *given;
	guint i;

	(void)user_data;
	params = lql_record_new();
	given = ticker_command_invocation_get_strv(invocation, "param");
	for (i = 0; given[i] != NULL; i++) {
		const gchar *equals = strchr(given[i], '=');
		g_autofree gchar *name = NULL;

		if (equals == NULL || equals == given[i]) {
			ticker_command_invocation_return_new_error(invocation, TICKER_ERROR_INVALID_ARGUMENT,
				"--param takes NAME=VALUE, not '%s'", given[i]);
			return;
		}
		name = g_strndup(given[i], (gsize)(equals - given[i]));
		lql_record_take(params, name, ticker_lql_value_from_text(equals + 1));
	}
	ticker_lql_run_async(ticker_command_invocation_get_context(invocation),
		ticker_command_invocation_get_string(invocation, "query"), params,
		ticker_command_invocation_get_cancellable(invocation),
		query_done, g_object_ref(invocation));
}

void
ticker_commands_register_query(
	TickerCommandRegistry *registry
){
	TickerCommand *command;

	command = ticker_command_new("query.run", "Run an LQL query over libreticker's data",
		TICKER_COMMAND_FLAG_READ_ONLY | TICKER_COMMAND_FLAG_NETWORK, query_run, NULL, NULL);
	ticker_command_set_description(command,
		"Runs a query in LQL, the pipeline language every widget, screener and dashboard is "
		"written in. libreticker's sources are quotes, history, dividends, splits, fundamentals, "
		"profiles, metrics and universe; every LQL command and function is available, including "
		"forecast and chart. Parameters ($name in the query) are bound as values with --param.");
	ticker_command_add_string(command, "query", "The LQL query",
		TICKER_PARAM_KIND_QUERY, TICKER_PARAM_FLAG_REQUIRED | TICKER_PARAM_FLAG_POSITIONAL, NULL);
	/* parameters are split by the query command itself, not on commas */
	ticker_command_add_param(command,
		g_param_spec_boxed("param", NULL, "A query parameter, NAME=VALUE (repeatable)", G_TYPE_STRV,
			G_PARAM_READWRITE),
		TICKER_PARAM_KIND_PLAIN, TICKER_PARAM_FLAG_VERBATIM);
	ticker_command_add_example(command,
		"libreticker query run 'dividends \"O\", from: \"-1y\" | summarize total = sum(amount)'");
	ticker_command_add_example(command,
		"libreticker query run 'universe | filter kind == \"fund\" | fields symbol, name'");
	ticker_command_add_example(command,
		"libreticker query run 'history $s, from: \"-2y\" | fields date, close' --param s=KO");
	ticker_commands_add(registry, command);
}
