/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * ticker-command-result.h - what a command returns, and how it is shown.
 *
 * A result is typed data, never pre-rendered text: a record (named fields)
 * or a table (typed columns, possibly with an LQL chart attached), or a
 * plain message. Its values are LQL values, the same model widgets and
 * screeners use, so a client can render, filter or chart any result.
 * The formatters here are shared by every client: the CLI prints them,
 * an MCP adapter returns the JSON, cmacs inserts the text.
 */

#ifndef TICKER_COMMAND_RESULT_H
#define TICKER_COMMAND_RESULT_H

#if !defined(TICKER_INSIDE) && !defined(TICKER_COMPILATION)
#error "Only <ticker.h> can be included directly."
#endif

#include <lql.h>

#include "../ticker-types.h"

G_BEGIN_DECLS

/**
 * TickerResultShape:
 * @TICKER_RESULT_SHAPE_EMPTY: nothing to show beyond an optional message
 * @TICKER_RESULT_SHAPE_TEXT: a block of text (YAML, help)
 * @TICKER_RESULT_SHAPE_RECORD: one record of named fields
 * @TICKER_RESULT_SHAPE_TABLE: rows with typed columns
 *
 * The shape of a #TickerCommandResult.
 */
typedef enum
{
	TICKER_RESULT_SHAPE_EMPTY = 0,
	TICKER_RESULT_SHAPE_TEXT,
	TICKER_RESULT_SHAPE_RECORD,
	TICKER_RESULT_SHAPE_TABLE
} TickerResultShape;

GType
ticker_result_shape_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_RESULT_SHAPE (ticker_result_shape_get_type())

/**
 * TickerOutputFormat:
 * @TICKER_OUTPUT_FORMAT_TEXT: aligned, human-readable text
 * @TICKER_OUTPUT_FORMAT_YAML: YAML
 * @TICKER_OUTPUT_FORMAT_JSON: JSON
 * @TICKER_OUTPUT_FORMAT_CSV: CSV (tables; a record becomes field,value rows)
 *
 * How a result is written out.
 */
typedef enum
{
	TICKER_OUTPUT_FORMAT_TEXT = 0,
	TICKER_OUTPUT_FORMAT_YAML,
	TICKER_OUTPUT_FORMAT_JSON,
	TICKER_OUTPUT_FORMAT_CSV
} TickerOutputFormat;

GType
ticker_output_format_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_OUTPUT_FORMAT (ticker_output_format_get_type())

gboolean
ticker_output_format_from_string(
	const gchar        *text,
	TickerOutputFormat *format
);

GType
ticker_command_result_get_type(
	void
) G_GNUC_CONST;

#define TICKER_TYPE_COMMAND_RESULT (ticker_command_result_get_type())

TickerCommandResult *
ticker_command_result_new_empty(
	const gchar *message
);

TickerCommandResult *
ticker_command_result_new_text(
	const gchar *text
);

TickerCommandResult *
ticker_command_result_new_record(
	LqlRecord *record
);

TickerCommandResult *
ticker_command_result_new_table(
	LqlTable *table
);

TickerCommandResult *
ticker_command_result_ref(
	TickerCommandResult *self
);

void
ticker_command_result_unref(
	TickerCommandResult *self
);

TickerResultShape
ticker_command_result_get_shape(
	TickerCommandResult *self
);

const gchar *
ticker_command_result_get_text(
	TickerCommandResult *self
);

LqlRecord *
ticker_command_result_get_record(
	TickerCommandResult *self
);

LqlTable *
ticker_command_result_get_table(
	TickerCommandResult *self
);

const gchar *
ticker_command_result_get_title(
	TickerCommandResult *self
);

void
ticker_command_result_set_title(
	TickerCommandResult *self,
	const gchar         *title
);

void
ticker_command_result_add_warning(
	TickerCommandResult *self,
	const gchar         *warning
);

const gchar * const *
ticker_command_result_get_warnings(
	TickerCommandResult *self
);

void
ticker_command_result_add_panel(
	TickerCommandResult  *self,
	TickerDashboardPanel *panel
);

GPtrArray *
ticker_command_result_get_panels(
	TickerCommandResult *self
);

gchar *
ticker_command_result_format(
	TickerCommandResult *self,
	TickerOutputFormat   format
);

gchar *
ticker_command_result_format_width(
	TickerCommandResult *self,
	TickerOutputFormat   format,
	guint                width
);

gchar *
ticker_format_value(
	LqlValue *value
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(TickerCommandResult, ticker_command_result_unref)

G_END_DECLS

#endif /* TICKER_COMMAND_RESULT_H */
