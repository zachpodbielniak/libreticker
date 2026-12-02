/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-command-line.h - commands as words: parsing a typed command into
 * a request, and the help a command line shows. Shared by the CLI's
 * arguments, the TUI's ':' line and any other client taking typed
 * commands.
 */

#ifndef TICKER_COMMAND_LINE_H
#define TICKER_COMMAND_LINE_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include <glib-object.h>

#include "../ticker-types.h"

G_BEGIN_DECLS

/**
 * TickerCommandLine:
 * @request: (nullable): the request the words make, or %NULL
 * @help_command: (nullable): the command whose help was asked for
 *   ("help quote get", "quote get --help"), or %NULL
 * @help_group: (nullable): the group of commands whose help was asked for
 *   ("dividends", "dividends --help", "help dividends"), or %NULL; see
 *   ticker_command_line_group_help()
 *
 * What a typed command asks for. With none set, the words were empty or
 * plain "help": show the overview.
 */
typedef struct
{
	TickerCommandRequest *request;
	TickerCommand        *help_command;
	gchar                *help_group;
} TickerCommandLine;

gboolean
ticker_command_line_parse(
	TickerCommandRegistry  *registry,
	const gchar * const    *words,
	const gchar            *origin,
	TickerCommandLine      *parse,
	GError                **error
);

void
ticker_command_line_clear(
	TickerCommandLine *parse
);

GStrv
ticker_command_line_split(
	const gchar  *text,
	GError      **error
);

gchar *
ticker_command_line_help(
	TickerCommand *command
);

gchar *
ticker_command_line_group_help(
	TickerCommandRegistry *registry,
	const gchar           *group
);

gchar *
ticker_command_line_overview(
	TickerCommandRegistry *registry
);

G_END_DECLS

#endif /* TICKER_COMMAND_LINE_H */
