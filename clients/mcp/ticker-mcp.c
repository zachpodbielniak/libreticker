/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-mcp.c - the registry's commands as MCP tools (see ticker-mcp.h).
 *
 * Tools are deferred (mcp_server_add_deferred_tool()): a call starts the
 * command and returns; the answer is sent when the command completes, so
 * the main loop keeps serving while a backtest or a provider request runs,
 * and a client's cancellation reaches the command through the call's
 * cancellable.
 *
 * Errors of the command (a bad argument, nothing found, a provider
 * refusing) are tool results marked as errors, with the message, as MCP
 * asks; JSON-RPC errors are left for the protocol itself.
 */

#include <string.h>

#include "ticker-mcp.h"

#define INSTRUCTIONS \
	"libreticker tracks stocks, their dividends and fundamentals, brokerage accounts, portfolios, " \
	"watchlists and investment strategies. Every libreticker command is a tool here, named after it " \
	"(quote.get is quote_get). Start with quote_get, dividends_list or dividends_summary for a symbol; " \
	"holdings_list and income_received for accounts; portfolio_drift, strategy_compare and " \
	"forecast_run for planning. query_run runs any LQL query over the same data (sources: quotes, " \
	"history, dividends, dividend_stats, holdings, portfolio_drift, backtest, ...); widget_show shows " \
	"the LQL of a dashboard widget to start from. Tools that cannot be undone take confirm: true. " \
	"Answers are JSON."

typedef struct
{
	TickerContext *context;   /* owned */
	GHashTable    *commands;  /* tool name -> command name */
} Server;

static void
server_free(
	gpointer data
){
	Server *server = data;

	g_clear_object(&server->context);
	g_hash_table_unref(server->commands);
	g_free(server);
}

/**
 * ticker_mcp_tool_name:
 * @command: a command's name ("quote.get")
 *
 * Returns: (transfer full): its tool's name ("quote_get")
 */
gchar *
ticker_mcp_tool_name(
	const gchar *command
){
	return g_strdelimit(g_strdup(command), ".", '_');
}

/* ---------------------------------------------------------------------------
 * Arguments
 * ------------------------------------------------------------------------- */

/* a JSON value as an LQL value; NULL (with an error) for an object */
static LqlValue *
lql_of_json(
	JsonNode  *node,
	GError   **error
){
	switch (json_node_get_node_type(node)) {
	case JSON_NODE_NULL:
		return lql_value_new_null();
	case JSON_NODE_VALUE: {
		GType type = json_node_get_value_type(node);

		if (type == G_TYPE_BOOLEAN)
			return lql_value_new_boolean(json_node_get_boolean(node));
		if (type == G_TYPE_INT64 || type == G_TYPE_INT)
			return lql_value_new_int(json_node_get_int(node));
		if (type == G_TYPE_DOUBLE || type == G_TYPE_FLOAT)
			return lql_value_new_double(json_node_get_double(node));
		return lql_value_new_string(json_node_get_string(node));
	}
	case JSON_NODE_ARRAY: {
		JsonArray *array = json_node_get_array(node);
		g_autoptr(GPtrArray) items = g_ptr_array_new_with_free_func((GDestroyNotify)lql_value_unref);
		guint i;

		for (i = 0; i < json_array_get_length(array); i++) {
			LqlValue *item = lql_of_json(json_array_get_element(array, i), error);

			if (item == NULL)
				return NULL;
			g_ptr_array_add(items, item);
		}
		/* the array value references the items; ours go with the array */
		return lql_value_new_array(items);
	}
	case JSON_NODE_OBJECT:
	default:
		g_set_error_literal(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT,
			"arguments are strings, numbers, booleans or lists of them, not objects");
		return NULL;
	}
}

/**
 * ticker_mcp_arguments:
 * @arguments: (nullable): a tool call's arguments
 * @confirmed: (out): whether confirm: true was among them
 * @error: return location for a %TICKER_ERROR_INVALID_ARGUMENT error
 *
 * The arguments as a record for ticker_command_request_set_from_record(),
 * confirm taken out.
 *
 * Returns: (transfer full) (nullable): the record
 */
LqlRecord *
ticker_mcp_arguments(
	JsonObject  *arguments,
	gboolean    *confirmed,
	GError     **error
){
	g_autoptr(LqlRecord) record = lql_record_new();
	g_autoptr(GList) members = NULL;
	GList *l;

	*confirmed = FALSE;
	if (arguments == NULL)
		return g_steal_pointer(&record);
	members = json_object_get_members(arguments);
	for (l = members; l != NULL; l = l->next) {
		const gchar *name = l->data;
		JsonNode *node = json_object_get_member(arguments, name);
		LqlValue *value;

		if (g_strcmp0(name, "confirm") == 0) {
			*confirmed = JSON_NODE_HOLDS_VALUE(node) && json_node_get_value_type(node) == G_TYPE_BOOLEAN &&
				json_node_get_boolean(node);
			continue;
		}
		value = lql_of_json(node, error);
		if (value == NULL) {
			g_prefix_error(error, "%s: ", name);
			return NULL;
		}
		lql_record_take(record, name, value);
	}
	return g_steal_pointer(&record);
}

/* ---------------------------------------------------------------------------
 * Calls
 * ------------------------------------------------------------------------- */

static void
answer_error(
	McpToolCall *call,
	const gchar *message
){
	g_autoptr(McpToolResult) result = mcp_tool_result_new(TRUE);

	mcp_tool_result_add_text(result, message);
	mcp_tool_call_return_result(call, result);
}

static void
command_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(McpToolCall) call = user_data;
	g_autoptr(TickerCommandResult) answer = NULL;
	g_autoptr(McpToolResult) reply = NULL;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *json = NULL;
	const gchar * const *warnings;
	guint i;

	answer = ticker_context_invoke_finish(TICKER_CONTEXT(source), result, &error);
	if (mcp_tool_call_is_completed(call))
		return;
	if (answer == NULL) {
		answer_error(call, error->message);
		return;
	}
	reply = mcp_tool_result_new(FALSE);
	json = ticker_command_result_format(answer, TICKER_OUTPUT_FORMAT_JSON);
	mcp_tool_result_add_text(reply, json);
	/* what the command noted on the way (a provider without data, an
	 * unpriced holding): its own block, so the JSON stays parseable */
	warnings = ticker_command_result_get_warnings(answer);
	for (i = 0; warnings != NULL && warnings[i] != NULL; i++) {
		g_autofree gchar *note = g_strdup_printf("warning: %s", warnings[i]);

		mcp_tool_result_add_text(reply, note);
	}
	mcp_tool_call_return_result(call, reply);
}

static void
on_tool_call(
	McpServer   *mcp,
	McpToolCall *call,
	gpointer     user_data
){
	Server *server = user_data;
	const gchar *command = g_hash_table_lookup(server->commands, mcp_tool_call_get_name(call));
	g_autoptr(TickerCommandRequest) request = NULL;
	g_autoptr(LqlRecord) record = NULL;
	g_autoptr(GError) error = NULL;
	gboolean confirmed;

	(void)mcp;
	if (command == NULL) {
		g_autofree gchar *message = g_strdup_printf("there is no tool '%s'", mcp_tool_call_get_name(call));

		answer_error(call, message);
		return;
	}
	record = ticker_mcp_arguments(mcp_tool_call_get_arguments(call), &confirmed, &error);
	if (record == NULL) {
		answer_error(call, error->message);
		return;
	}
	request = ticker_command_request_new(command);
	ticker_command_request_set_origin(request, "mcp");
	ticker_command_request_set_confirmed(request, confirmed);
	if (!ticker_command_request_set_from_record(request, record, &error)) {
		answer_error(call, error->message);
		return;
	}
	ticker_context_invoke_async(server->context, request, mcp_tool_call_get_cancellable(call), command_done,
		g_object_ref(call));
}

/* ---------------------------------------------------------------------------
 * Tools
 * ------------------------------------------------------------------------- */

/* the command's parameters' JSON Schema, with confirm for a destructive one */
static JsonNode *
input_schema(
	TickerCommand  *command,
	GError        **error
){
	g_autofree gchar *text = ticker_command_dup_json_schema(command);
	JsonNode *schema = json_from_string(text, error);
	JsonObject *properties;
	JsonObject *confirm;

	if (schema == NULL)
		return NULL;
	if ((ticker_command_get_flags(command) & TICKER_COMMAND_FLAG_DESTRUCTIVE) == 0)
		return schema;
	properties = json_object_get_object_member(json_node_get_object(schema), "properties");
	confirm = json_object_new();
	json_object_set_string_member(confirm, "type", "boolean");
	json_object_set_string_member(confirm, "description",
		"true to do it: this cannot be undone (the command refuses without it)");
	json_object_set_object_member(properties, "confirm", confirm);
	return schema;
}

/* the summary, the description and the examples */
static gchar *
tool_description(
	TickerCommand *command
){
	GString *out = g_string_new(ticker_command_get_summary(command));
	const gchar * const *examples = ticker_command_get_examples(command);
	guint i;

	if (ticker_command_get_description(command) != NULL)
		g_string_append_printf(out, ".\n\n%s", ticker_command_get_description(command));
	if (examples != NULL && examples[0] != NULL) {
		g_string_append(out, "\n\nAs a command line:");
		for (i = 0; examples[i] != NULL; i++)
			g_string_append_printf(out, "\n  %s", examples[i]);
	}
	return g_string_free(out, FALSE);
}

/**
 * ticker_mcp_command_allowed:
 * @command: a command
 * @allow: what the server may offer
 *
 * Whether @command is a tool at @allow: read offers read-only commands,
 * changes adds those that change what can be undone, all offers every
 * one. The chat's own commands are never tools: an agent does not start
 * chats.
 *
 * Returns: whether it is offered
 */
gboolean
ticker_mcp_command_allowed(
	TickerCommand        *command,
	TickerChatPermission  allow
){
	TickerCommandFlags flags = ticker_command_get_flags(command);

	if (g_str_has_prefix(ticker_command_get_name(command), "chat."))
		return FALSE;
	switch (allow) {
	case TICKER_CHAT_PERMISSION_READ:
		return (flags & TICKER_COMMAND_FLAG_READ_ONLY) != 0;
	case TICKER_CHAT_PERMISSION_CHANGES:
		return (flags & TICKER_COMMAND_FLAG_DESTRUCTIVE) == 0;
	case TICKER_CHAT_PERMISSION_ALL:
		return TRUE;
	}
	return FALSE;
}

/**
 * ticker_mcp_server_new:
 * @context: the context the commands run in
 *
 * Returns: (transfer full): an MCP server with a tool per command (but the
 *   chat's), no transport yet
 */
McpServer *
ticker_mcp_server_new(
	TickerContext *context
){
	return ticker_mcp_server_new_full(context, TICKER_CHAT_PERMISSION_ALL);
}

/**
 * ticker_mcp_server_new_full:
 * @context: the context the commands run in
 * @allow: which commands become tools (ticker_mcp_command_allowed())
 *
 * Returns: (transfer full): an MCP server, no transport yet; a tool left
 *   out cannot be called
 */
McpServer *
ticker_mcp_server_new_full(
	TickerContext        *context,
	TickerChatPermission  allow
){
	g_autoptr(GPtrArray) commands = NULL;
	McpServer *mcp;
	Server *server;
	guint i;

	g_return_val_if_fail(TICKER_IS_CONTEXT(context), NULL);

	mcp = mcp_server_new("libreticker", ticker_version_string());
	mcp_server_set_instructions(mcp, INSTRUCTIONS);
	server = g_new0(Server, 1);
	server->context = g_object_ref(context);
	server->commands = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	/* the server data lives as long as the server */
	g_object_set_data_full(G_OBJECT(mcp), "ticker-mcp", server, server_free);

	commands = ticker_command_registry_list(ticker_context_get_commands(context));
	for (i = 0; i < commands->len; i++) {
		TickerCommand *command = g_ptr_array_index(commands, i);
		TickerCommandFlags flags = ticker_command_get_flags(command);
		g_autofree gchar *name = ticker_mcp_tool_name(ticker_command_get_name(command));
		g_autofree gchar *description = tool_description(command);
		g_autoptr(McpTool) tool = mcp_tool_new(name, description);
		g_autoptr(GError) error = NULL;
		JsonNode *schema;

		if (!ticker_mcp_command_allowed(command, allow))
			continue;
		schema = input_schema(command, &error);
		if (schema == NULL) {
			g_warning("%s: no input schema: %s", name, error->message);
			continue;
		}
		mcp_tool_set_input_schema(tool, schema);
		json_node_unref(schema);
		mcp_tool_set_title(tool, ticker_command_get_summary(command));
		mcp_tool_set_read_only_hint(tool, (flags & TICKER_COMMAND_FLAG_READ_ONLY) != 0);
		mcp_tool_set_destructive_hint(tool, (flags & TICKER_COMMAND_FLAG_DESTRUCTIVE) != 0);
		mcp_tool_set_idempotent_hint(tool, (flags & TICKER_COMMAND_FLAG_READ_ONLY) != 0);
		mcp_tool_set_open_world_hint(tool, (flags & TICKER_COMMAND_FLAG_NETWORK) != 0);
		g_hash_table_insert(server->commands, g_strdup(name), g_strdup(ticker_command_get_name(command)));
		mcp_server_add_deferred_tool(mcp, tool, on_tool_call, server, NULL);
	}
	return mcp;
}
