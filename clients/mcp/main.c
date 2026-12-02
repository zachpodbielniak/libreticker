/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * main.c - libreticker-mcp: every libreticker command as an MCP tool, over
 * stdio.
 *
 * Standard output carries the protocol only: every log line goes to
 * standard error, whatever its level.
 */

#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "ticker-mcp.h"

#define LICENSE_TEXT \
	"libreticker-mcp is part of libreticker.\n" \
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
	"  libreticker-mcp                        # serve on stdio, for an MCP client\n" \
	"  libreticker-mcp --demo                 # on the synthetic demo market\n" \
	"  libreticker-mcp --list-tools           # the tools it offers, and exit\n" \
	"  libreticker-mcp --allow read           # read-only tools only (what the chat starts with)\n" \
	"\n" \
	"An MCP client's configuration:\n" \
	"  { \"mcpServers\": { \"libreticker\": { \"command\": \"libreticker-mcp\" } } }\n"

static gboolean opt_version = FALSE;
static gboolean opt_license = FALSE;
static gboolean opt_demo = FALSE;
static gboolean opt_no_demo = FALSE;
static gboolean opt_list_tools = FALSE;
static gchar *opt_allow = NULL;
static gchar *opt_database = NULL;
static gchar *opt_config = NULL;

static GOptionEntry option_entries[] = {
	{ "version", 'V', 0, G_OPTION_ARG_NONE, &opt_version, "Print the version and exit", NULL },
	{ "license", 0, 0, G_OPTION_ARG_NONE, &opt_license, "Print the license (AGPL-3.0-or-later) and exit", NULL },
	{ "list-tools", 0, 0, G_OPTION_ARG_NONE, &opt_list_tools, "Print the tools offered and exit", NULL },
	{ "allow", 0, 0, G_OPTION_ARG_STRING, &opt_allow,
		"Which commands are tools: read (read-only), changes (no deletes) or all (the default)", "LEVEL" },
	{ "database", 0, 0, G_OPTION_ARG_FILENAME, &opt_database, "Use this database", "FILE" },
	{ "config", 0, 0, G_OPTION_ARG_FILENAME, &opt_config, "Read this configuration file", "FILE" },
	{ "demo", 0, 0, G_OPTION_ARG_NONE, &opt_demo, "Serve the synthetic demo market first", NULL },
	{ "no-demo", 0, 0, G_OPTION_ARG_NONE, &opt_no_demo, "Do not serve the demo market", NULL },
	{ NULL, 0, 0, 0, NULL, NULL, NULL }
};

/* every log line to standard error: standard output is the protocol's */
static GLogWriterOutput
log_to_stderr(
	GLogLevelFlags   level,
	const GLogField *fields,
	gsize            n_fields,
	gpointer         user_data
){
	g_autofree gchar *line = NULL;

	(void)user_data;
	if ((level & (G_LOG_LEVEL_DEBUG | G_LOG_LEVEL_INFO)) != 0 && g_getenv("G_MESSAGES_DEBUG") == NULL)
		return G_LOG_WRITER_HANDLED;
	line = g_log_writer_format_fields(level, fields, n_fields, FALSE);
	fprintf(stderr, "%s\n", line);
	return G_LOG_WRITER_HANDLED;
}

int
main(
	int    argc,
	char **argv
){
	g_autoptr(GOptionContext) options = NULL;
	g_autoptr(GError) error = NULL;
	g_autoptr(TickerConfig) config = NULL;
	g_autoptr(TickerContext) context = NULL;
	g_autoptr(McpServer) server = NULL;
	g_autoptr(McpStdioTransport) transport = NULL;
	TickerChatPermission allow = TICKER_CHAT_PERMISSION_ALL;

	g_log_set_writer_func(log_to_stderr, NULL, NULL);
	options = g_option_context_new("- libreticker's commands as MCP tools, over stdio");
	g_option_context_add_main_entries(options, option_entries, NULL);
	g_option_context_set_description(options, EXAMPLES);
	if (!g_option_context_parse(options, &argc, &argv, &error)) {
		g_printerr("libreticker-mcp: %s\n", error->message);
		return 2;
	}
	if (opt_version) {
		g_print("libreticker-mcp %s (%s)\n", ticker_version_string(), ticker_version_git_sha());
		return 0;
	}
	if (opt_license) {
		fputs(LICENSE_TEXT, stdout);
		return 0;
	}
	if (argc > 1) {
		g_printerr("libreticker-mcp: unexpected argument '%s' (see --help)\n", argv[1]);
		return 2;
	}
	if (opt_allow != NULL) {
		GEnumClass *levels = g_type_class_ref(TICKER_TYPE_CHAT_PERMISSION);
		GEnumValue *level = g_enum_get_value_by_nick(levels, opt_allow);

		allow = level != NULL ? (TickerChatPermission)level->value : (TickerChatPermission)-1;
		g_type_class_unref(levels);
		if (level == NULL) {
			g_printerr("libreticker-mcp: --allow is read, changes or all, not '%s'\n", opt_allow);
			return 2;
		}
	}

	config = opt_config != NULL ? ticker_config_load(opt_config, &error) : ticker_config_load_default(&error);
	if (config == NULL) {
		g_printerr("libreticker-mcp: %s\n", error->message);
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
		g_printerr("libreticker-mcp: %s\n", error->message);
		return 6;
	}
	server = ticker_mcp_server_new_full(context, allow);

	/* --list-tools: the names and titles, one a line */
	if (opt_list_tools) {
		GList *tools = mcp_server_list_tools(server);
		GList *l;

		for (l = tools; l != NULL; l = l->next)
			g_print("%-28s %s\n", mcp_tool_get_name(l->data), mcp_tool_get_title(l->data));
		g_list_free_full(tools, g_object_unref);
		return 0;
	}

	transport = mcp_stdio_transport_new();
	mcp_server_set_transport(server, MCP_TRANSPORT(transport));
	/* the client closing the connection is the normal end */
	if (!mcp_server_run(server, &error) && !g_error_matches(error, MCP_ERROR, MCP_ERROR_CONNECTION_CLOSED)) {
		g_printerr("libreticker-mcp: %s\n", error->message);
		return 1;
	}
	return 0;
}
