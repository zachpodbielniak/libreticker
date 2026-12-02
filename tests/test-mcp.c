/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * test-mcp.c - libreticker-mcp: the tools it builds from the registry, its
 * arguments, and the built binary spoken to over stdio by mcp-glib's own
 * client, as an AI client would.
 */

#include <string.h>

#include <glib/gstdio.h>

#include "ticker-mcp.h"
#include "support/ticker-test-support.h"

/* ---------------------------------------------------------------------------
 * In process
 * ------------------------------------------------------------------------- */

static TickerContext *
demo_context(
	gchar **dir
){
	g_autoptr(TickerConfig) config = NULL;
	g_autofree gchar *path = NULL;

	g_setenv("LIBRETICKER_DEMO_ANCHOR", "2026-12-02", TRUE);
	*dir = g_dir_make_tmp("ticker-mcp-XXXXXX", NULL);
	path = g_build_filename(*dir, "config.yaml", NULL);
	config = ticker_config_load(path, NULL);
	ticker_config_set_database(config, ":memory:");
	ticker_config_set_demo(config, TRUE);
	return ticker_context_new(config, NULL);
}

static void
test_tools(
	void
){
	g_autofree gchar *dir = NULL;
	g_autoptr(TickerContext) context = demo_context(&dir);
	g_autoptr(McpServer) server = ticker_mcp_server_new(context);
	g_autoptr(GPtrArray) commands = ticker_command_registry_list(ticker_context_get_commands(context));
	GList *tools = mcp_server_list_tools(server);
	GList *l;
	gboolean seen_quote = FALSE;
	gboolean seen_delete = FALSE;

	/* a tool a command but the chat's, named with '_' */
	{
		guint offered = 0;
		guint i;

		for (i = 0; i < commands->len; i++)
			if (!g_str_has_prefix(ticker_command_get_name(g_ptr_array_index(commands, i)), "chat."))
				offered++;
		g_assert_cmpuint(g_list_length(tools), ==, offered);
	}
	for (l = tools; l != NULL; l = l->next) {
		McpTool *tool = l->data;
		JsonObject *schema = json_node_get_object(mcp_tool_get_input_schema(tool));
		JsonObject *properties = json_object_get_object_member(schema, "properties");

		g_assert_null(strchr(mcp_tool_get_name(tool), '.'));
		g_assert_cmpstr(json_object_get_string_member(schema, "type"), ==, "object");
		if (g_strcmp0(mcp_tool_get_name(tool), "quote_get") == 0) {
			seen_quote = TRUE;
			g_assert_true(mcp_tool_get_read_only_hint(tool));
			g_assert_false(mcp_tool_get_destructive_hint(tool));
			g_assert_true(mcp_tool_get_open_world_hint(tool));
			g_assert_true(json_object_has_member(properties, "symbols"));
			g_assert_false(json_object_has_member(properties, "confirm"));
			g_assert_nonnull(strstr(mcp_tool_get_description(tool), "As a command line:"));
		}
		/* a destructive tool takes confirm */
		if (g_strcmp0(mcp_tool_get_name(tool), "watchlist_delete") == 0) {
			seen_delete = TRUE;
			g_assert_true(mcp_tool_get_destructive_hint(tool));
			g_assert_false(mcp_tool_get_read_only_hint(tool));
			g_assert_true(json_object_has_member(properties, "confirm"));
		}
	}
	g_assert_true(seen_quote);
	g_assert_true(seen_delete);
	g_list_free_full(tools, g_object_unref);
	g_assert_cmpstr(mcp_server_get_instructions(server), !=, NULL);
	g_rmdir(dir);
}

static void
test_arguments(
	void
){
	g_autoptr(JsonNode) node = NULL;
	g_autoptr(LqlRecord) record = NULL;
	g_autoptr(GError) error = NULL;
	gboolean confirmed = TRUE;
	g_autofree gchar *name = ticker_mcp_tool_name("portfolio.drift");

	g_assert_cmpstr(name, ==, "portfolio_drift");
	node = json_from_string("{\"symbols\": [\"KO\", \"O\"], \"band\": 2.5, \"count\": 3, \"flag\": true, "
		"\"note\": null, \"confirm\": false}", &error);
	g_assert_no_error(error);
	record = ticker_mcp_arguments(json_node_get_object(node), &confirmed, &error);
	g_assert_no_error(error);
	g_assert_false(confirmed);
	g_assert_null(lql_record_get(record, "confirm"));
	g_assert_cmpint(lql_value_get_value_type(lql_record_get(record, "symbols")), ==, LQL_VALUE_TYPE_ARRAY);
	g_assert_cmpfloat(lql_value_get_double(lql_record_get(record, "band")), ==, 2.5);
	g_assert_cmpint(lql_value_get_int(lql_record_get(record, "count")), ==, 3);
	g_assert_true(lql_value_get_boolean(lql_record_get(record, "flag")));
	g_assert_true(lql_value_is_null(lql_record_get(record, "note")));
	g_clear_pointer(&record, lql_record_unref);
	g_clear_pointer(&node, json_node_unref);

	/* confirm: true, and only a boolean true confirms */
	node = json_from_string("{\"confirm\": true}", NULL);
	record = ticker_mcp_arguments(json_node_get_object(node), &confirmed, &error);
	g_assert_true(confirmed);
	g_clear_pointer(&record, lql_record_unref);
	g_clear_pointer(&node, json_node_unref);
	node = json_from_string("{\"confirm\": \"yes\"}", NULL);
	record = ticker_mcp_arguments(json_node_get_object(node), &confirmed, &error);
	g_assert_false(confirmed);
	g_clear_pointer(&record, lql_record_unref);
	g_clear_pointer(&node, json_node_unref);

	/* objects are refused, nested ones too, naming the argument */
	node = json_from_string("{\"symbols\": [\"KO\", {\"a\": 1}]}", NULL);
	g_assert_null(ticker_mcp_arguments(json_node_get_object(node), &confirmed, &error));
	g_assert_error(error, TICKER_ERROR, TICKER_ERROR_INVALID_ARGUMENT);
	g_assert_true(g_str_has_prefix(error->message, "symbols: "));
	g_clear_error(&error);

	/* no arguments at all */
	record = ticker_mcp_arguments(NULL, &confirmed, &error);
	g_assert_cmpuint(lql_record_get_n_fields(record), ==, 0);
}

/* ---------------------------------------------------------------------------
 * Over stdio
 * ------------------------------------------------------------------------- */

static gpointer
await(
	TickerTestWait *wait
){
	return ticker_test_wait_run(wait);
}

/* the first text of a tool's answer */
static const gchar *
first_text(
	McpToolResult *result
){
	JsonArray *content = mcp_tool_result_get_content(result);

	g_assert_cmpuint(json_array_get_length(content), >=, 1);
	return json_object_get_string_member(json_array_get_object_element(content, 0), "text");
}

static McpToolResult *
call(
	McpClient   *client,
	const gchar *tool,
	const gchar *arguments
){
	g_autoptr(JsonNode) node = json_from_string(arguments, NULL);
	g_autoptr(GError) error = NULL;
	McpToolResult *result;
	TickerTestWait wait;

	ticker_test_wait_init(&wait);
	mcp_client_call_tool_async(client, tool, json_node_get_object(node), NULL, ticker_test_wait_callback, &wait);
	result = mcp_client_call_tool_finish(client, await(&wait), &error);
	ticker_test_wait_clear(&wait);
	g_assert_no_error(error);
	return result;
}

static void
test_stdio(
	void
){
	const gchar *binary = g_getenv("TICKER_MCP");
	g_autoptr(McpStdioTransport) transport = NULL;
	g_autoptr(McpClient) client = NULL;
	g_autoptr(GError) error = NULL;
	g_autoptr(McpToolResult) result = NULL;
	g_autoptr(JsonNode) answer = NULL;
	GList *tools;
	TickerTestWait wait;
	const gchar *argv[] = { NULL, "--demo", "--database", ":memory:", NULL };

	if (binary == NULL || !g_file_test(binary, G_FILE_TEST_IS_EXECUTABLE)) {
		g_test_skip("libreticker-mcp was not built (TICKER_MCP)");
		return;
	}
	argv[0] = binary;
	g_setenv("LIBRETICKER_DEMO_ANCHOR", "2026-12-02", TRUE);
	transport = mcp_stdio_transport_new_subprocess(argv, &error);
	g_assert_no_error(error);
	client = mcp_client_new("test-mcp", "1");
	mcp_client_set_transport(client, MCP_TRANSPORT(transport));

	/* the handshake */
	ticker_test_wait_init(&wait);
	mcp_client_connect_async(client, NULL, ticker_test_wait_callback, &wait);
	g_assert_true(mcp_client_connect_finish(client, await(&wait), &error));
	ticker_test_wait_clear(&wait);
	g_assert_no_error(error);
	g_assert_nonnull(strstr(mcp_client_get_server_instructions(client), "query_run"));

	/* the tools */
	ticker_test_wait_init(&wait);
	mcp_client_list_tools_async(client, NULL, ticker_test_wait_callback, &wait);
	tools = mcp_client_list_tools_finish(client, await(&wait), &error);
	ticker_test_wait_clear(&wait);
	g_assert_no_error(error);
	g_assert_cmpuint(g_list_length(tools), >, 50);
	g_list_free_full(tools, g_object_unref);

	/* a quote, as JSON, numbers as written */
	result = call(client, "quote_get", "{\"symbols\": [\"KO\", \"O\"]}");
	g_assert_false(mcp_tool_result_get_is_error(result));
	answer = json_from_string(first_text(result), &error);
	g_assert_no_error(error);
	g_assert_cmpuint(json_array_get_length(json_node_get_array(answer)), ==, 2);
	g_assert_nonnull(strstr(first_text(result), "\"price\":70.2,"));
	g_clear_pointer(&result, mcp_tool_result_unref);

	/* an LQL query */
	result = call(client, "query_run", "{\"query\": \"quotes \\\"KO\\\" | fields symbol, price\"}");
	g_assert_false(mcp_tool_result_get_is_error(result));
	g_assert_nonnull(strstr(first_text(result), "\"symbol\":\"KO\""));
	g_clear_pointer(&result, mcp_tool_result_unref);

	/* a write, then a destructive one: refused without confirm, done with */
	result = call(client, "watchlist_add", "{\"watchlist\": \"Mine\", \"symbols\": [\"KO\"]}");
	g_assert_false(mcp_tool_result_get_is_error(result));
	g_clear_pointer(&result, mcp_tool_result_unref);
	result = call(client, "watchlist_delete", "{\"watchlist\": \"Mine\"}");
	g_assert_true(mcp_tool_result_get_is_error(result));
	g_assert_nonnull(strstr(first_text(result), "confirm"));
	g_clear_pointer(&result, mcp_tool_result_unref);
	result = call(client, "watchlist_delete", "{\"watchlist\": \"Mine\", \"confirm\": true}");
	g_assert_false(mcp_tool_result_get_is_error(result));
	g_clear_pointer(&result, mcp_tool_result_unref);

	/* mistakes are tool errors with a message, not protocol failures */
	result = call(client, "quote_get", "{}");
	g_assert_true(mcp_tool_result_get_is_error(result));
	g_clear_pointer(&result, mcp_tool_result_unref);
	result = call(client, "quote_get", "{\"symbols\": [\"KO\"], \"nonsense\": 1}");
	g_assert_true(mcp_tool_result_get_is_error(result));
	g_clear_pointer(&result, mcp_tool_result_unref);
	result = call(client, "portfolio_show", "{\"portfolio\": \"Nope\"}");
	g_assert_true(mcp_tool_result_get_is_error(result));
	g_assert_nonnull(strstr(first_text(result), "Nope"));
	g_clear_pointer(&result, mcp_tool_result_unref);

	/* goodbye */
	ticker_test_wait_init(&wait);
	mcp_client_disconnect_async(client, NULL, ticker_test_wait_callback, &wait);
	mcp_client_disconnect_finish(client, await(&wait), NULL);
	ticker_test_wait_clear(&wait);
}

/* the binary's own options */
static void
test_options(
	void
){
	const gchar *binary = g_getenv("TICKER_MCP");
	g_autofree gchar *out = NULL;
	g_autofree gchar *err = NULL;
	g_autoptr(GError) error = NULL;
	gint status;
	const gchar *help[] = { NULL, "--help", NULL };
	const gchar *list[] = { NULL, "--demo", "--database", ":memory:", "--list-tools", NULL };
	const gchar *bad[] = { NULL, "extra", NULL };
	const gchar *read_only[] = { NULL, "--demo", "--database", ":memory:", "--allow", "read", "--list-tools", NULL };
	const gchar *bad_level[] = { NULL, "--allow", "root", NULL };

	if (binary == NULL || !g_file_test(binary, G_FILE_TEST_IS_EXECUTABLE)) {
		g_test_skip("libreticker-mcp was not built (TICKER_MCP)");
		return;
	}
	help[0] = list[0] = bad[0] = read_only[0] = bad_level[0] = binary;
	g_assert_true(g_spawn_sync(NULL, (gchar **)help, NULL, G_SPAWN_DEFAULT, NULL, NULL, &out, &err, &status, &error));
	g_assert_true(g_spawn_check_wait_status(status, NULL));
	g_assert_nonnull(strstr(out, "mcpServers"));
	g_clear_pointer(&out, g_free);
	g_clear_pointer(&err, g_free);
	g_assert_true(g_spawn_sync(NULL, (gchar **)list, NULL, G_SPAWN_DEFAULT, NULL, NULL, &out, &err, &status, &error));
	g_assert_true(g_spawn_check_wait_status(status, NULL));
	g_assert_nonnull(strstr(out, "quote_get"));
	g_assert_nonnull(strstr(out, "strategy_compare"));
	g_clear_pointer(&out, g_free);
	g_clear_pointer(&err, g_free);
	g_assert_true(g_spawn_sync(NULL, (gchar **)bad, NULL, G_SPAWN_DEFAULT, NULL, NULL, &out, &err, &status, &error));
	g_assert_false(g_spawn_check_wait_status(status, NULL));
	g_assert_nonnull(strstr(err, "unexpected argument"));
	g_clear_pointer(&out, g_free);
	g_clear_pointer(&err, g_free);
	g_assert_true(g_spawn_sync(NULL, (gchar **)read_only, NULL, G_SPAWN_DEFAULT, NULL, NULL, &out, &err, &status, &error));
	g_assert_true(g_spawn_check_wait_status(status, NULL));
	g_assert_nonnull(strstr(out, "quote_get"));
	g_assert_null(strstr(out, "watchlist_add"));
	g_clear_pointer(&out, g_free);
	g_clear_pointer(&err, g_free);
	g_assert_true(g_spawn_sync(NULL, (gchar **)bad_level, NULL, G_SPAWN_DEFAULT, NULL, NULL, &out, &err, &status, &error));
	g_assert_false(g_spawn_check_wait_status(status, NULL));
	g_assert_nonnull(strstr(err, "--allow is read, changes or all"));
}

static gboolean
has_tool(
	McpServer   *server,
	const gchar *name
){
	GList *tools = mcp_server_list_tools(server);
	GList *l;
	gboolean found = FALSE;

	for (l = tools; l != NULL; l = l->next)
		found |= g_strcmp0(mcp_tool_get_name(l->data), name) == 0;
	g_list_free_full(tools, g_object_unref);
	return found;
}

/* --allow: read-only tools, then no deletes, then all; never the chat's */
static void
test_allow(
	void
){
	g_autofree gchar *dir = NULL;
	g_autoptr(TickerContext) context = demo_context(&dir);
	g_autoptr(McpServer) read = ticker_mcp_server_new_full(context, TICKER_CHAT_PERMISSION_READ);
	g_autoptr(McpServer) changes = ticker_mcp_server_new_full(context, TICKER_CHAT_PERMISSION_CHANGES);
	g_autoptr(McpServer) all = ticker_mcp_server_new(context);

	g_assert_true(has_tool(read, "quote_get"));
	g_assert_true(has_tool(read, "query_run"));
	g_assert_false(has_tool(read, "watchlist_add"));
	g_assert_false(has_tool(read, "watchlist_delete"));
	g_assert_true(has_tool(changes, "watchlist_add"));
	g_assert_true(has_tool(changes, "alert_add"));
	g_assert_false(has_tool(changes, "watchlist_delete"));
	g_assert_true(has_tool(all, "watchlist_delete"));
	g_assert_false(has_tool(read, "chat_send"));
	g_assert_false(has_tool(changes, "chat_new"));
	g_assert_false(has_tool(all, "chat_send"));
	g_assert_false(has_tool(all, "chat_sessions"));
	g_rmdir(dir);
}

int
main(
	int    argc,
	char **argv
){
	g_test_init(&argc, &argv, NULL);

	g_test_add_func("/mcp/tools", test_tools);
	g_test_add_func("/mcp/arguments", test_arguments);
	g_test_add_func("/mcp/allow", test_allow);
	g_test_add_func("/mcp/stdio", test_stdio);
	g_test_add_func("/mcp/options", test_options);
	return g_test_run();
}
