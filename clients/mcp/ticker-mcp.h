/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-mcp.h - libreticker's commands as MCP tools (mcp-glib).
 *
 * Every command of the registry becomes a tool: its name with '_' for '.'
 * ("quote_get"), its summary, description and examples as the
 * description, its parameters' JSON Schema as the input schema, and its
 * flags as hints (read-only, destructive, open-world). A call becomes a
 * TickerCommandRequest (origin "mcp") invoked through the context; the
 * answer comes back as JSON text. A destructive command takes one more
 * argument, confirm: true, without which it is refused -- what --yes is
 * on the command line.
 */

#ifndef TICKER_MCP_H
#define TICKER_MCP_H

#include <mcp.h>
#include <ticker.h>

G_BEGIN_DECLS

McpServer *
ticker_mcp_server_new(
	TickerContext *context
);

McpServer *
ticker_mcp_server_new_full(
	TickerContext        *context,
	TickerChatPermission  allow
);

gboolean
ticker_mcp_command_allowed(
	TickerCommand        *command,
	TickerChatPermission  allow
);

gchar *
ticker_mcp_tool_name(
	const gchar *command
);

LqlRecord *
ticker_mcp_arguments(
	JsonObject  *arguments,
	gboolean    *confirmed,
	GError     **error
);

G_END_DECLS

#endif /* TICKER_MCP_H */
