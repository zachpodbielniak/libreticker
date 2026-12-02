/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-commands-system.c - commands about libreticker itself: version,
 * configuration, the command catalogue and the providers.
 */

#include "ticker-commands-private.h"

/* ---------------------------------------------------------------------------
 * Shared helpers
 * ------------------------------------------------------------------------- */

void
ticker_commands_add(
	TickerCommandRegistry *registry,
	TickerCommand         *command
){
	g_autoptr(GError) error = NULL;

	if (!ticker_command_registry_add(registry, command, &error))
		g_critical("built-in command: %s", error->message);
	g_object_unref(command);
}

TickerFetchPolicy
ticker_commands_policy(
	TickerCommandInvocation *invocation
){
	if (ticker_command_invocation_get_boolean(invocation, "offline"))
		return TICKER_FETCH_OFFLINE;
	if (ticker_command_invocation_get_boolean(invocation, "refresh"))
		return TICKER_FETCH_REFRESH;
	return TICKER_FETCH_CACHED;
}

void
ticker_commands_add_policy_params(
	TickerCommand *command
){
	ticker_command_add_boolean(command, "refresh",
		"Ask the providers even when cached data is still fresh", FALSE);
	ticker_command_add_boolean(command, "offline",
		"Use cached data only; never contact a provider", FALSE);
}

LqlValue *
ticker_commands_decimal_value(
	const TickerDecimal *value
){
	/* presentation only: the exact value stays in the store */
	return lql_value_new_double(ticker_decimal_to_double(value));
}

LqlValue *
ticker_commands_day_value(
	TickerDay day
){
	if (!ticker_day_is_valid(day))
		return lql_value_new_null();
	return lql_value_new_timestamp(ticker_day_to_unix_usec(day));
}

LqlValue *
ticker_commands_string_value(
	const gchar *text
){
	return text != NULL ? lql_value_new_string(text) : lql_value_new_null();
}

/* ---------------------------------------------------------------------------
 * version
 * ------------------------------------------------------------------------- */

static void
version_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autoptr(LqlRecord) record = NULL;
	TickerContext *context;
	TickerStore *store;

	(void)user_data;
	context = ticker_command_invocation_get_context(invocation);
	store = ticker_context_get_store(context);
	record = lql_record_new();
	lql_record_take(record, "version", lql_value_new_string(ticker_version_string()));
	lql_record_take(record, "commit", lql_value_new_string(ticker_version_git_sha()));
	lql_record_take(record, "api", lql_value_new_string(TICKER_API_VERSION));
	lql_record_take(record, "lql", lql_value_new_string(LQL_VERSION_STRING));
	lql_record_take(record, "database", lql_value_new_string(ticker_store_get_path(store)));
	lql_record_take(record, "schema", lql_value_new_int(ticker_store_get_schema_version(store)));
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_record(record));
}

/* ---------------------------------------------------------------------------
 * config.show
 * ------------------------------------------------------------------------- */

static void
config_show_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autofree gchar *yaml = NULL;

	(void)user_data;
	yaml = ticker_config_to_yaml(ticker_context_get_config(ticker_command_invocation_get_context(invocation)));
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_text(yaml));
}

/* ---------------------------------------------------------------------------
 * command.list and command.describe
 * ------------------------------------------------------------------------- */

static void
command_list_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autoptr(GPtrArray) commands = NULL;
	g_autoptr(LqlTable) table = NULL;
	const gchar *category;
	guint i;

	(void)user_data;
	category = ticker_command_invocation_get_string(invocation, "category");
	commands = ticker_command_registry_list(ticker_context_get_commands(
		ticker_command_invocation_get_context(invocation)));

	table = lql_table_new();
	lql_table_add_column(table, "command", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "summary", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "flags", LQL_VALUE_TYPE_STRING);
	for (i = 0; i < commands->len; i++) {
		g_autoptr(LqlRecord) row = NULL;
		g_autofree gchar *own = NULL;
		g_autoptr(GString) flags = NULL;
		TickerCommand *command;
		TickerCommandFlags f;

		command = g_ptr_array_index(commands, i);
		own = ticker_command_dup_category(command);
		if (category != NULL && *category != '\0' && g_strcmp0(own, category) != 0)
			continue;
		f = ticker_command_get_flags(command);
		flags = g_string_new(NULL);
		if (f & TICKER_COMMAND_FLAG_READ_ONLY)
			g_string_append(flags, "read-only ");
		if (f & TICKER_COMMAND_FLAG_MUTATES)
			g_string_append(flags, "mutates ");
		if (f & TICKER_COMMAND_FLAG_NETWORK)
			g_string_append(flags, "network ");
		if (f & TICKER_COMMAND_FLAG_DESTRUCTIVE)
			g_string_append(flags, "destructive ");
		if (f & TICKER_COMMAND_FLAG_LONG_RUNNING)
			g_string_append(flags, "long-running ");
		g_strchomp(flags->str);

		row = lql_record_new();
		lql_record_take(row, "command", lql_value_new_string(ticker_command_get_name(command)));
		lql_record_take(row, "summary", lql_value_new_string(ticker_command_get_summary(command)));
		lql_record_take(row, "flags", lql_value_new_string(flags->str));
		lql_table_add_row(table, row);
	}
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_table(table));
}

static void
command_describe_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autoptr(LqlRecord) record = NULL;
	TickerCommand *command;
	const gchar *name;

	(void)user_data;
	name = ticker_command_invocation_get_string(invocation, "name");
	command = ticker_command_registry_lookup(ticker_context_get_commands(
		ticker_command_invocation_get_context(invocation)), name);
	if (command == NULL) {
		ticker_command_invocation_return_new_error(invocation, TICKER_ERROR_NOT_FOUND,
			"there is no command '%s'", name);
		return;
	}
	if (ticker_command_invocation_get_boolean(invocation, "schema")) {
		g_autofree gchar *schema = ticker_command_dup_json_schema(command);
		g_autoptr(LqlValue) parsed = lql_json_parse(schema, -1, NULL);

		/* structured, so --format json prints the schema itself */
		ticker_command_invocation_return_result(invocation,
			ticker_command_result_new_record(lql_value_get_record(parsed)));
		return;
	}
	record = ticker_command_describe(command);
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_record(record));
}

/* ---------------------------------------------------------------------------
 * provider.list
 * ------------------------------------------------------------------------- */

static void
provider_list_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autoptr(GPtrArray) providers = NULL;
	g_autoptr(LqlTable) table = NULL;
	g_auto(GStrv) order = NULL;
	TickerContext *context;
	GFlagsClass *klass;
	guint i;

	(void)user_data;
	context = ticker_command_invocation_get_context(invocation);
	providers = ticker_market_service_list_providers(ticker_context_get_market(context));
	order = ticker_config_get_provider_order(ticker_context_get_config(context),
		TICKER_PROVIDER_CAPABILITY_QUOTE);
	klass = g_type_class_ref(TICKER_TYPE_PROVIDER_CAPABILITY);

	table = lql_table_new();
	lql_table_add_column(table, "provider", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "label", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "quote_rank", LQL_VALUE_TYPE_INT);
	lql_table_add_column(table, "capabilities", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "key", LQL_VALUE_TYPE_STRING);
	for (i = 0; i < providers->len; i++) {
		g_autoptr(LqlRecord) row = NULL;
		g_autoptr(GString) caps = NULL;
		TickerProvider *provider;
		TickerProviderCapability have;
		guint rank;
		guint j;

		provider = g_ptr_array_index(providers, i);
		have = ticker_provider_get_capabilities(provider);
		caps = g_string_new(NULL);
		for (j = 0; j < klass->n_values; j++)
			if (klass->values[j].value != 0 && (have & klass->values[j].value) != 0)
				g_string_append_printf(caps, "%s%s", caps->len > 0 ? " " : "",
					klass->values[j].value_nick);
		rank = 0;
		for (j = 0; order[j] != NULL; j++)
			if (g_strcmp0(order[j], ticker_provider_get_name(provider)) == 0)
				rank = j + 1;

		row = lql_record_new();
		lql_record_take(row, "provider", lql_value_new_string(ticker_provider_get_name(provider)));
		lql_record_take(row, "label", lql_value_new_string(ticker_provider_get_label(provider)));
		lql_record_take(row, "quote_rank", rank > 0 ? lql_value_new_int(rank) : lql_value_new_null());
		lql_record_take(row, "capabilities", lql_value_new_string(caps->str));
		/* whether an API key is needed, and whether one is configured */
		lql_record_take(row, "key", lql_value_new_string(
			ticker_provider_is_synthetic(provider) ? "synthetic" :
			!TICKER_IS_HTTP_PROVIDER(provider) || TICKER_IS_YAHOO_PROVIDER(provider) ||
			TICKER_IS_STOOQ_PROVIDER(provider) || TICKER_IS_SEC_PROVIDER(provider) ? "none needed" :
			ticker_http_provider_get_api_key(TICKER_HTTP_PROVIDER(provider)) != NULL ? "set" : "missing"));
		lql_table_add_row(table, row);
	}
	g_type_class_unref(klass);
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_table(table));
}

/* ---------------------------------------------------------------------------
 * docs.reference
 * ------------------------------------------------------------------------- */

static void
docs_reference_run(
	TickerCommandInvocation *invocation,
	gpointer                 user_data
){
	g_autofree gchar *org = NULL;

	(void)user_data;
	org = ticker_command_registry_to_org(ticker_context_get_commands(
		ticker_command_invocation_get_context(invocation)));
	ticker_command_invocation_return_result(invocation, ticker_command_result_new_text(org));
}

/* ---------------------------------------------------------------------------
 * Registration
 * ------------------------------------------------------------------------- */

void
ticker_commands_register_system(
	TickerCommandRegistry *registry
){
	TickerCommand *command;

	command = ticker_command_new("version.show", "Show the version, database and schema",
		TICKER_COMMAND_FLAG_READ_ONLY, version_run, NULL, NULL);
	ticker_command_add_example(command, "libreticker version show");
	ticker_commands_add(registry, command);

	command = ticker_command_new("config.show", "Show the effective configuration as YAML",
		TICKER_COMMAND_FLAG_READ_ONLY, config_show_run, NULL, NULL);
	ticker_command_set_description(command,
		"Prints every setting with its current value, defaults included, so a value can be "
		"copied into config.yaml. API keys are never shown.");
	ticker_command_add_example(command, "libreticker config show");
	ticker_commands_add(registry, command);

	command = ticker_command_new("command.list", "List every command",
		TICKER_COMMAND_FLAG_READ_ONLY, command_list_run, NULL, NULL);
	ticker_command_add_string(command, "category", "Only commands in this category (quote, dividends, ...)",
		TICKER_PARAM_KIND_PLAIN, TICKER_PARAM_FLAG_POSITIONAL, NULL);
	ticker_command_add_example(command, "libreticker command list");
	ticker_command_add_example(command, "libreticker command list dividends");
	ticker_commands_add(registry, command);

	command = ticker_command_new("command.describe", "Describe a command and its arguments",
		TICKER_COMMAND_FLAG_READ_ONLY, command_describe_run, NULL, NULL);
	ticker_command_set_description(command,
		"Shows a command's summary, flags, examples and every argument with its type, default "
		"and choices. With --schema, prints the JSON Schema of its arguments, as an MCP tool "
		"would declare it.");
	ticker_command_add_string(command, "name", "The command, e.g. quote.get",
		TICKER_PARAM_KIND_PLAIN, TICKER_PARAM_FLAG_REQUIRED | TICKER_PARAM_FLAG_POSITIONAL, NULL);
	ticker_command_add_boolean(command, "schema", "Print the JSON Schema of the arguments", FALSE);
	ticker_command_add_example(command, "libreticker command describe dividends.list");
	ticker_command_add_example(command, "libreticker command describe quote.get --schema");
	ticker_commands_add(registry, command);

	command = ticker_command_new("docs.reference", "Print the command reference as org-mode",
		TICKER_COMMAND_FLAG_READ_ONLY, docs_reference_run, NULL, NULL);
	ticker_command_set_description(command,
		"The text of docs/reference/commands.org, generated from the commands themselves.");
	ticker_command_add_example(command, "libreticker -f text docs reference > docs/reference/commands.org");
	ticker_commands_add(registry, command);

	command = ticker_command_new("provider.list", "List the market data providers",
		TICKER_COMMAND_FLAG_READ_ONLY, provider_list_run, NULL, NULL);
	ticker_command_set_description(command,
		"Every available provider, what it can supply, and its rank in the quote order "
		"(empty when not configured for quotes).");
	ticker_command_add_example(command, "libreticker provider list");
	ticker_commands_add(registry, command);
}

void
ticker_commands_register_builtin(
	TickerCommandRegistry *registry
){
	ticker_commands_register_system(registry);
	ticker_commands_register_market(registry);
	ticker_commands_register_dividends(registry);
	ticker_commands_register_ledger(registry);
	ticker_commands_register_collections(registry);
	ticker_commands_register_strategy(registry);
	ticker_commands_register_alert(registry);
	ticker_commands_register_derivatives(registry);
	ticker_commands_register_chat(registry);
	ticker_commands_register_plugin(registry);
	ticker_commands_register_query(registry);
	ticker_commands_register_dashboard(registry);
}

/**
 * ticker_command_registry_add_builtin:
 * @self: a registry
 *
 * Adds every built-in command. A context does this itself; call it to
 * list or describe the commands without opening a database (the CLI's
 * --help).
 */
void
ticker_command_registry_add_builtin(
	TickerCommandRegistry *self
){
	g_return_if_fail(TICKER_IS_COMMAND_REGISTRY(self));

	ticker_commands_register_builtin(self);
}
